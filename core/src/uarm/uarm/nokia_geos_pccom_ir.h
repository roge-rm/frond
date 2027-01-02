#pragma once

#include <cstdint>
#include <deque>
#include <string_view>
#include <vector>

#include "ir/Ias.h"
#include "ir/IrComm.h"
#include "ir/IrLap.h"
#include "ir/IrLmp.h"
#include "nokia_geos_pccom_query.h"

namespace frond::nokiaGeos {

// Wrap the stock PCCom byte stream when the guest requests robust mode.
class PcComRobustTransport {
public:
    explicit PcComRobustTransport(PcComHost& host) : host(host), hooks(host.hooks()) {}

    void Reset() {
        hooks.replaced(hooks.context);
        host.setRobustDownloads(false);
        greeting = inputSequence = outputSequence = 0;
        framed = quoted = waiting = false;
        state = State::idle;
        payload.clear();
        output.clear();
    }

    void Write(uint8_t byte) {
        // Reset a peer that keeps sending without reading its acknowledgements.
        if (output.size() >= 4096) Reset();
        if (!framed) {
            constexpr std::string_view command = "\x1b" "RB";
            hooks.write(byte, hooks.context);
            if (byte == uint8_t(command[greeting])) {
                if (++greeting == command.size()) {
                    framed = true;
                    host.setRobustDownloads(true);
                }
            } else {
                greeting = byte == 0x1b ? 1 : 0;
            }
            return;
        }
        if (!quoted && byte == marker) {
            quoted = true;
            return;
        }
        const bool control = quoted && byte != marker;
        quoted = false;
        if (control && byte < 2) {
            sequence = byte;
            running = pcComRobustCrc(0xffff, byte);
            payload.clear();
            state = State::data;
        } else if (control && byte == 2 && state == State::data) {
            running = pcComRobustCrc(running, byte);
            state = State::dataChecksum;
            checksumBytes = 0;
        } else if (control && (byte == 4 || byte == 5)) {
            sequence = byte - 4;
            running = pcComRobustCrc(0xffff, byte);
            state = State::ackChecksum;
            checksumBytes = 0;
        } else if (!control && state == State::data && payload.size() < 4096) {
            payload.push_back(byte);
            running = pcComRobustCrc(running, byte);
        } else if (!control && (state == State::dataChecksum || state == State::ackChecksum)) {
            if (!checksumBytes++) {
                checksum = byte;
                return;
            }
            const auto completed = state;
            state = State::idle;
            if ((checksum | (uint16_t(byte) << 8)) != running) return;
            if (completed == State::dataChecksum) {
                EmitControl(4 + sequence);
                EmitChecksum(pcComRobustCrc(0xffff, 4 + sequence));
                if (sequence == inputSequence) {
                    inputSequence ^= 1;
                    for (auto value : payload) hooks.write(value, hooks.context);
                }
            } else if (waiting && sequence == outputSequence) {
                outputSequence ^= 1;
                waiting = false;
            }
        } else {
            state = State::idle;
        }
    }

    size_t Read(uint8_t* bytes, size_t size) {
        if (framed && !waiting && hooks.pending(hooks.context)) {
            EmitControl(outputSequence);
            auto crc = pcComRobustCrc(0xffff, outputSequence);
            for (size_t i = 0; i < 512 && hooks.pending(hooks.context); ++i) {
                const auto byte = uint8_t(hooks.read(hooks.context));
                crc = pcComRobustCrc(crc, byte);
                Emit(byte);
            }
            EmitControl(2);
            EmitChecksum(pcComRobustCrc(crc, 2));
            waiting = true;
        }
        size_t count = 0;
        while (count < size && !output.empty()) {
            bytes[count++] = output.front();
            output.pop_front();
        }
        while (!framed && count < size && hooks.pending(hooks.context))
            bytes[count++] = uint8_t(hooks.read(hooks.context));
        return count;
    }

private:
    enum class State { idle, data, dataChecksum, ackChecksum };
    static constexpr uint8_t marker = 0x95;
    void Emit(uint8_t byte) {
        output.push_back(byte);
        if (byte == marker) output.push_back(byte);
    }
    void EmitControl(uint8_t byte) {
        output.push_back(marker);
        output.push_back(byte);
    }
    void EmitChecksum(uint16_t crc) {
        Emit(uint8_t(crc));
        Emit(uint8_t(crc >> 8));
    }

    PcComHost& host;
    SerialHostHooks hooks;
    State state = State::idle;
    bool framed = false, quoted = false, waiting = false;
    uint8_t greeting = 0, sequence = 0, inputSequence = 0, outputSequence = 0, checksumBytes = 0;
    uint16_t running = 0xffff, checksum = 0;
    std::deque<uint8_t> output;
    std::vector<uint8_t> payload;
};

// The stock File transfer app connects to a PC over IrCOMM.
class PcComInfrared final : private frondIr::IrCommPort {
public:
    PcComInfrared(Board& board, PcComHost& host)
        : board(board), lmp(lap), lap(lmp, Options()), ias(lmp), comm(lmp, ias, *this, "Frond PC"),
          transport(host) {}
    ~PcComInfrared() override { if (attached) board.SetHooks(nullptr); }

    bool Attach() {
        const SerialHostHooks hooks{
            this,
            [](void* context) -> uint_fast16_t {
                auto& self = *static_cast<PcComInfrared*>(context);
                uint8_t byte = 0;
                return self.lap.Read(&byte, 1, self.board.Time()) ? byte : hostUartNone;
            },
            [](uint_fast16_t byte, void* context) {
                auto& self = *static_cast<PcComInfrared*>(context);
                const auto value = uint8_t(byte);
                self.lap.Receive(&value, 1, self.board.Time());
            },
            [](void* context) {
                auto& self = *static_cast<PcComInfrared*>(context);
                return self.lap.Available(self.board.Time()) != 0;
            },
            [](void* context) {
                auto& self = *static_cast<PcComInfrared*>(context);
                self.lap.Drop(self.board.Time());
            },
            [](void* context) { static_cast<PcComInfrared*>(context)->UpdatePower(); }
        };
        wasPowered = board.PowerEnabled();
        attached = board.SetHooks(&hooks);
        return attached;
    }

    void Service() {
        UpdatePower();
        lap.Service(board.Time());
    }

private:
    void UpdatePower() {
        const bool powered = board.PowerEnabled();
        if (wasPowered && !powered) lap.Drop(board.Time());
        wasPowered = powered;
    }
    static frondIr::IrLap::Options Options() {
        frondIr::IrLap::Options options;
        options.hints = {{0x84, 0x04}};
        options.nickname = "Frond PC";
        options.avoidFinalDiscoverySlot = true;
        return options;
    }
    void Opened(uint64_t) override { transport.Reset(); }
    void Closed(uint64_t) override { transport.Reset(); }
    void FromGuest(const uint8_t* data, size_t size, uint64_t) override {
        for (size_t i = 0; i < size; ++i) transport.Write(data[i]);
    }
    size_t ToGuest(uint8_t* data, size_t size, uint64_t) override { return transport.Read(data, size); }
    uint8_t Lines(uint64_t) override { return cts | dsr | cd; }

    Board& board;
    frondIr::IrLmp lmp;
    frondIr::IrLap lap;
    frondIr::IasServer ias;
    frondIr::IrComm comm;
    PcComRobustTransport transport;
    bool attached = false, wasPowered = false;
};

}  // namespace frond::nokiaGeos
