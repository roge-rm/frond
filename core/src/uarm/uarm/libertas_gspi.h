#ifndef FROND_LIBERTAS_GSPI_H
#define FROND_LIBERTAS_GSPI_H

// A Marvell 88W8385 Wi-Fi chip on an SPI bus (G-SPI): the registers, the helper and firmware downloads, the command,
// data and event ports and the interrupt line. The commands are the ones every libertas chip in Frond uses
// (LibertasFirmware.h), with the scans and received frames laid out as firmware 5 has them. The owner gives it its
// pins and takes its Ethernet frames. Runs on the machine's thread.

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>
#include <vector>

#include "s3c2442_blocks.h"
#include "LibertasSecurity.h"

class LibertasGspi final : public S3cSpiDevice {
   public:
    // Halfwords clocked between the address and the first data after power on. The host can change them by command.
    struct Bus {
        uint16_t registerDelay, portDelay;
    };
    // The firmware's version as GET_HW_SPEC gives it: patch, minor, major, build.
    using Version = std::array<uint8_t, 4>;
    // The clock is the guest's, in ns.
    LibertasGspi(Bus bus, Version version, std::function<uint64_t()> clock);

    // Power on, out of reset (nRESET high) and selected (chip select low). Losing power or reset forgets everything.
    void pins(bool powered, bool running, bool selected);
    bool live() const { return chip.live; }
    uint8_t exchange(uint8_t out) override;

    // When tick() has something to do: the answer to a command.
    uint64_t wake() const { return chip.answerAt; }
    void tick(uint64_t now);

    // Whether Frond's network is on the air. Taking it off drops the link.
    void setNetwork(bool on);
    void dropLink();
    void attachSecurity(libertas::Security& ap) { security = &ap; }
    void pollSecurity(uint64_t now);
    bool networkOn() const { return network; }
    bool associated() const { return chip.associated; }
    // A frame from the network, taken while associated.
    void ethernetIn(const uint8_t* frame, size_t size);
    std::function<void(const uint8_t*, size_t)> ethernetOut;
    // The interrupt line, low while it asks.
    bool interruptLine() const { return !(chip.live && chip.registers[hostStatus / 2] & chip.registers[hostMask / 2]); }

    template <class A> void state(A& a) {
        a.DoBool(network);
        chip.state(a);
    }
    bool stateValid() const;
    // Another chip's saved state, keeping this one's owner.
    void take(const LibertasGspi& other) {
        chip = other.chip;
        network = other.network;
    }

   private:
    static constexpr unsigned cardId = 0x02, commandPort = 0x18, dataPort = 0x24, scratch1 = 0x28, scratch2 = 0x2c,
                              scratch3 = 0x30, scratch4 = 0x34, cardCause = 0x44, hostStatus = 0x5c, hostMask = 0x64;
    // Host interrupt status bits.
    static constexpr uint16_t txReady = 1, rxReady = 2, commandReady = 4, eventReady = 8, replyReady = 0x10;
    // ASSUMPTION "Wi-Fi command time": 1 ms for every command. The driver changes its bus timing right after it sends
    // GSPI_BUS_CONFIG, so an answer at once would find it still on the old one.
    static constexpr uint64_t commandNs = 1000000;
    static constexpr size_t maxTransfer = 4096, maxQueue = 64;

    enum class Phase : uint8_t { rom, helper, firmware };
    enum class Transfer : uint8_t { address, read, write };
    struct Chip {
        bool live = false, selected = false, associated = false, header = true;
        Phase phase = Phase::rom;
        Transfer transfer = Transfer::address;
        Bus delays{};
        // The register the transfer is at, and the bytes since it was selected.
        uint16_t address = 0;
        uint32_t clocked = 0;
        uint8_t half = 0;
        std::array<uint16_t, 64> registers{};
        // What the host wrote to the command and data ports, the last reply and the frames for the host.
        std::vector<uint8_t> command, data, reply;
        // The command being worked on and when it's done.
        std::vector<uint8_t> running;
        uint64_t answerAt = UINT64_MAX;
        std::deque<std::vector<uint8_t>> received;

        template <class A> void state(A& a) {
            a.DoBool(live).DoBool(selected).DoBool(associated).DoBool(header);
            uint8_t p = uint8_t(phase), t = uint8_t(transfer);
            a.Do8(p).Do8(t);
            phase = Phase(p);
            transfer = Transfer(t);
            a.Do16(delays.registerDelay).Do16(delays.portDelay);
            a.Do16(address).Do32(clocked).Do8(half).DoBuffer16(registers.data(), registers.size());
            a.DoVector(command, maxTransfer);
            a.DoVector(data, maxTransfer);
            a.DoVector(reply, maxTransfer);
            a.DoVector(running, maxTransfer);
            a.Do64(answerAt);
            uint32_t frames = uint32_t(received.size());
            a.Do32(frames);
            a.Require(frames <= maxQueue, "Wi-Fi frames");
            received.resize(std::min<size_t>(frames, maxQueue));
            for (auto& frame : received) a.DoVector(frame, maxTransfer);
        }
    };

    uint16_t& reg(unsigned address) { return chip.registers[address / 2]; }
    void raise(uint16_t bits) {
        reg(hostStatus) |= bits;
        libertas::Lab().Trace("Libertas G-SPI interrupt", bits);
    }
    uint8_t readByte(uint32_t at);
    void writeHalf(uint16_t value);
    void hostDone(uint16_t cause);
    void download();
    void takeCommand();
    void send();
    void offerFrame();

    Bus bus;
    Version version;
    std::function<uint64_t()> clock;
    bool network = false, trace;
    Chip chip;
    libertas::Security* security{};
};

#endif
