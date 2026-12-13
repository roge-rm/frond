#ifndef EmMobitexLink_h
#define EmMobitexLink_h

#include <array>
#include <deque>

#include "EmCPU68K.h"
#include "EmHAL.h"
#include "EmMobitexClock.h"
#include "EmSPISlave.h"
#include "EmSession.h"
#include "net/SlirpIp.h"
#include "radio/MobitexStation.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

class EmMobitexLink : public EmSPISlave {
   public:
    enum class Board { palmVIIEZ, palmVIIx, palmI705 };

    explicit EmMobitexLink(Board board) : board(board) {}

    frondRadio::palmNet::Gateway& PalmNetGateway() { return station.PalmNetGateway(); }

    void SetPower(bool enabled) {
        powered = enabled;
        if (!powered) ResetExchange();
    }

    void SetReset(bool asserted) {
        const bool resetReleased = resetting && !asserted;
        resetting = asserted;
        if (resetting) ResetExchange();
        if (powered && resetReleased) response.push_back(1);
    }

    void SetRequest(bool asserted) {
        if (requested == asserted) return;
        requested = asserted;
        exchanged = false;
    }

    bool Ready() const { return powered && !resetting && requested && !exchanged; }
    bool ReadyPin() const {
        return powered && !resetting && (!requested || !exchanged);
    }
    bool HasByte() const { return powered && !resetting && !response.empty(); }

    void SetNiCdSense(bool enabled) { niCdSense = enabled; }
    bool NiCdSense() const { return niCdSense; }

    void SetInterruptMasked(bool masked) { interruptMasked = masked; }
    bool InterruptAsserted() const { return !interruptMasked && HasByte(); }
    bool SetInterruptLine(bool asserted) { return std::exchange(interruptLine, asserted) != asserted; }

    bool AdvancePll(uint64 cycles) {
        if (!pllAt || cycles < pllAt) return false;
        pllAt = 0;
        response.push_back(11);
        if (std::exchange(secondTransmitEvent, false)) SchedulePll(blockAirMicros);
        return true;
    }

    void CycleSlowly(bool antenna) {
        if (pllTicks && --pllTicks == 0) response.push_back(14);

        const bool airLink = powered && !resetting && antenna;
        station.Enable(airLink);
        if (!airLink || !receiving) return;
        if (!hasNetwork) {
            station.SetNetwork(std::make_unique<frondNet::SlirpIp>(
                nullptr, frondRadio::mobitexCudp::maximumRawIpSize));
            hasNetwork = true;
        }
        const auto now = radioClock.Now();
        const bool i705Monitor = board == Board::palmI705 && monitor;
        if (!i705Monitor) station.Poll(now);
        if (!response.empty() || blockBytes ||
            (board == Board::palmI705 && (pllAt || transmitState != TransmitState::idle)))
            return;
        std::vector<uint8_t> frame;
        // i705 monitor samples the signal without consuming pending packets.
        if (i705Monitor ? station.TakeMonitorSample(now) : station.Receive(frame)) {
            if (monitor) {
                // QuickScan counts only frame heads with the sync bit set.
                constexpr uint16 sync = 1 << 1;
                const uint16 rssi = board == Board::palmI705 ? i705StationRssi : uint16(ezRssiHigh) << 8;
                QueueMonitorHeader(response, 3, frondRadio::MobitexStation::headWord | sync, rssi);
            } else {
                QueueFrame(response, frame, 4, board == Board::palmI705 ? uint8(i705StationRssi >> 8) : ezRssiHigh);
            }
        }
    }

    static void QueueMonitorHeader(std::deque<uint8>& queue, uint8 type,
                                   uint16 head = frondRadio::MobitexStation::headWord,
                                   uint16 rssi = uint16(ezRssiHigh) << 8) {
        queue.insert(queue.end(), {type, uint8(head >> 8), uint8(head), 0, 0, uint8(rssi >> 8),
                                   uint8(rssi), 0});
    }

    static void QueueFrame(std::deque<uint8>& queue, const std::vector<uint8_t>& frame,
                           uint8 headerType, uint8 rssiHigh = ezRssiHigh,
                           uint16 head = frondRadio::MobitexStation::headWord) {
        queue.insert(queue.end(), {headerType, uint8(head >> 8), uint8(head), 0, 0, 0});
        for (size_t offset = 0; offset < frame.size(); offset += frondRadio::mobitexBlockSize) {
            const bool last = offset + frondRadio::mobitexBlockSize == frame.size();
            queue.push_back(headerType + (last ? 2 : 1));
            const auto begin = frame.begin() + offset;
            queue.insert(queue.end(), begin, begin + frondRadio::mobitexBlockSize);
            if (last) queue.insert(queue.end(), {rssiHigh, 0});
            queue.push_back(0);
        }
    }

    static void QueueLegacyFrame(std::deque<uint8>& queue, const std::vector<uint8_t>& frame) {
        // QuickScan counts two frame heads with this bit set.
        constexpr uint16 sync = 1 << 1;
        QueueFrame(queue, frame, 5, ezRssiHigh, frondRadio::MobitexStation::headWord | sync);
    }

    static void TransmitBlock(frondRadio::MobitexStation& station, std::vector<uint8>& frame,
                              const uint8* block, uint64 time) {
        frame.insert(frame.end(), block, block + frondRadio::mobitexBlockSize);
        const size_t blocks = frame[5];
        if (blocks == 0 || blocks > frondRadio::mobitexMaximumBlocks) {
            frame.clear();
        } else if (frame.size() == blocks * frondRadio::mobitexBlockSize) {
            station.Transmit(frame.data(), frame.size(), time);
            frame.clear();
        }
    }

    void Reset() override {
        powered = false;
        resetting = false;
        niCdSense = false;
        interruptMasked = false;
        interruptLine = false;
        ResetExchange();
        station.Reset();
        radioClock.Reset();
    }

    void Save(Savestate<ChunkType>& savestate) override { SaveLink(savestate); }
    void Save(SavestateProbe<ChunkType>& savestate) override { SaveLink(savestate); }

    static Chunk* LoadRadioChunk(SavestateLoader<ChunkType>& loader) {
        const auto type = loader.HasChunk(ChunkType::mobitexLink) ?
                          ChunkType::mobitexLink : ChunkType::legacyMobitexLink;
        return loader.HasChunk(type) ? loader.GetChunk(type) : nullptr;
    }

    void Load(SavestateLoader<ChunkType>& loader) override {
        auto& gateway = station.PalmNetGateway();
        gateway.SetMailCursor({});
        if (board == Board::palmI705 && loader.HasChunk(ChunkType::multiMailCursor)) {
            auto* cursorChunk = loader.GetChunk(ChunkType::multiMailCursor);
            frondRadio::palmNet::MultiMailCursor cursor;
            if (!cursorChunk || cursorChunk->Get32() != 1) {
                loader.NotifyError();
                return;
            }
            cursor.account = cursorChunk->Get64();
            cursor.validity = cursorChunk->Get32();
            cursor.uid = cursorChunk->Get32();
            if (!cursor.Valid() || !cursorChunk->IsAtEnd()) {
                loader.NotifyError();
                return;
            }
            gateway.SetMailCursor(cursor);
        }
        auto* chunk = LoadRadioChunk(loader);
        if (!chunk) {
            Reset();
            return;
        }
        const auto version = chunk->Get32();
        if (version < 1 || version > 7) {
            loader.NotifyError();
            return;
        }

        powered = chunk->GetBool();
        resetting = chunk->GetBool();
        niCdSense = chunk->GetBool();
        interruptMasked = chunk->GetBool();
        interruptLine = chunk->GetBool();
        requested = chunk->GetBool();
        exchanged = chunk->GetBool();
        initialised = chunk->GetBool();
        receiving = chunk->GetBool();
        monitor = chunk->GetBool();
        receivingSetup = chunk->GetBool();
        tuneParameters = chunk->GetBool();
        parameterBytes = chunk->Get8();
        pllTicks = chunk->Get8();
        pllAt = version >= 2 ? chunk->Get64() : 0;
        blockBytes = chunk->Get8();
        ackSequence = chunk->Get8();
        receivingAck = chunk->GetBool();
        chunk->GetBuffer(block.data(), block.size());

        const auto responseBytes = chunk->Get16();
        if (parameterBytes > 31 || pllTicks > 2 || blockBytes > block.size() ||
            responseBytes > maximumResponse) {
            loader.NotifyError();
            return;
        }
        response.resize(responseBytes);
        for (auto& byte : response) byte = chunk->Get8();
        const auto frameBytes = chunk->Get16();
        if (frameBytes >= frondRadio::mobitexMaximumBlocks * frondRadio::mobitexBlockSize ||
            frameBytes % frondRadio::mobitexBlockSize) {
            loader.NotifyError();
            return;
        }
        frameTx.resize(frameBytes);
        for (auto& byte : frameTx) byte = chunk->Get8();
        if (!station.Load(*chunk)) {
            loader.NotifyError();
            return;
        }
        transmitState = version >= 3 ? TransmitState(chunk->Get8()) : TransmitState::idle;
        if (version >= 5) {
            survey = I705Survey(chunk->Get8());
            surveyChannel = chunk->Get16();
        } else {
            survey = version == 4 && chunk->GetBool() ? I705Survey::group : I705Survey::none;
            surveyChannel = 0;
        }
        secondTransmitEvent = version >= 6 && chunk->GetBool();
        if (version >= 7) {
            if (!radioClock.Load(*chunk)) {
                loader.NotifyError();
                return;
            }
        } else {
            radioClock.Reset();
            station.RearmAfterLegacyLoad();
        }
        if ((secondTransmitEvent && (board != Board::palmI705 || !pllAt)) ||
            transmitState > TransmitState::sending || survey > I705Survey::channel ||
            (survey != I705Survey::none &&
             (board != Board::palmI705 || !parameterBytes || parameterBytes > 3)) ||
            !chunk->IsAtEnd()) {
            loader.NotifyError();
            return;
        }
        if (board == Board::palmI705) {
            if (pllTicks)
                SchedulePll();
            else if (pllAt)
                EmHAL::WakeAt(pllAt, gCPU68K->CycleNow());
        }
    }

    uint16 DoExchange(uint16 control, uint16 data) override {
        if (!Ready() || (control & 0x000f) != 7) return 0;

        exchanged = true;
        uint8 next = 0;
        if (HasByte()) {
            next = response.front();
            response.pop_front();
        }
        AcceptByte(static_cast<uint8>(data));
        return next;
    }

   private:
    // The VII EZ fallback table converts this to 35 using the stock scale and offset.
    static constexpr uint8 ezRssiHigh = 0x24;

    static constexpr size_t maximumResponse = 1024;
    // A 240-bit Mobitex block at 8 kbit/s. RadioMgr allows 7 ms plus 30 ms per block, plus 50 ms.
    static constexpr uint64 blockAirMicros = 30000;

    enum class TransmitState : uint8 { idle, power, ready, sending };
    enum class I705Survey : uint8 { none, group, channel };
    static constexpr uint16 i705StationChannel = 3601;
    // The stock RSSI calibration (count / 328 - 7) gives 30 for this station.
    static constexpr uint16 i705StationRssi = 0x3000;

    template <typename State>
    void SaveLink(State& savestate) {
        auto* chunk = savestate.GetChunk(ChunkType::mobitexLink);
        if (!chunk) return;
        chunk->Put32(7);
        chunk->PutBool(powered);
        chunk->PutBool(resetting);
        chunk->PutBool(niCdSense);
        chunk->PutBool(interruptMasked);
        chunk->PutBool(interruptLine);
        chunk->PutBool(requested);
        chunk->PutBool(exchanged);
        chunk->PutBool(initialised);
        chunk->PutBool(receiving);
        chunk->PutBool(monitor);
        chunk->PutBool(receivingSetup);
        chunk->PutBool(tuneParameters);
        chunk->Put8(parameterBytes);
        chunk->Put8(pllTicks);
        chunk->Put64(pllAt);
        chunk->Put8(blockBytes);
        chunk->Put8(ackSequence);
        chunk->PutBool(receivingAck);
        chunk->PutBuffer(block.data(), block.size());
        chunk->Put16(response.size());
        for (auto byte : response) chunk->Put8(byte);
        chunk->Put16(frameTx.size());
        for (auto byte : frameTx) chunk->Put8(byte);
        station.Save(*chunk);
        chunk->Put8(uint8(transmitState));
        chunk->Put8(uint8(survey));
        chunk->Put16(surveyChannel);
        chunk->PutBool(secondTransmitEvent);
        radioClock.Save(*chunk);
        if (board == Board::palmI705) {
            const auto& cursor = station.PalmNetGateway().MailCursor();
            if (auto* cursorChunk = savestate.GetChunk(ChunkType::multiMailCursor)) {
                cursorChunk->Put32(1);
                cursorChunk->Put64(cursor.account);
                cursorChunk->Put32(cursor.validity);
                cursorChunk->Put32(cursor.uid);
            }
        }
    }

    void ResetExchange() {
        requested = false;
        exchanged = false;
        parameterBytes = 0;
        initialised = false;
        pllTicks = 0;
        pllAt = 0;
        secondTransmitEvent = false;
        receiving = false;
        monitor = false;
        blockBytes = 0;
        receivingSetup = false;
        tuneParameters = false;
        survey = I705Survey::none;
        surveyChannel = 0;
        receivingAck = false;
        transmitState = TransmitState::idle;
        frameTx.clear();
        response.clear();
        station.Enable(false);
    }

    // The default leaves time for the SPI command to return and the driver to arm its wait.
    void SchedulePll(uint64 micros = 2000) {
        if (board != Board::palmI705) {
            pllTicks = 2;
            return;
        }
        pllTicks = 0;
        const uint64 now = gCPU68K->CycleNow();
        pllAt = now + uint64(gSession->GetClocksPerSecond()) * micros / 1000000;
        EmHAL::WakeAt(pllAt, now);
    }

    void AcceptByte(uint8 data) {
        if (blockBytes) {
            block[block.size() - blockBytes] = data;
            if (--blockBytes == 0) {
                TransmitBlock(station, frameTx, block.data(), radioClock.Now());
                if (board == Board::palmI705 && transmitState != TransmitState::idle) {
                    const bool first = transmitState == TransmitState::ready;
                    const bool last = frameTx.empty();
                    transmitState = last ? TransmitState::idle : TransmitState::sending;
                    // RadioMgr waits once after the first block and again at the end. The end
                    // event follows the last block's air time. RadioMgr drops events that arrive
                    // before it arms a wait, and it arms the end wait only after waking from the
                    // first one.
                    secondTransmitEvent = first && last;
                    if (first)
                        SchedulePll();
                    else if (last)
                        SchedulePll(blockAirMicros);
                } else if (transmitState == TransmitState::sending && frameTx.empty()) {
                    response.push_back(1);
                }
            }
            return;
        }

        if (parameterBytes) {
            if (receivingAck && parameterBytes == (board == Board::palmI705 ? 1 : 2))
                ackSequence = data;
            if (survey == I705Survey::channel) surveyChannel = (surveyChannel << 8) | data;
            if (--parameterBytes == 0) {
                if (survey == I705Survey::group) {
                    // RadioMgr reports the station in the first scan group.
                    if (data == 0) {
                        response.insert(response.end(), {15, 1, uint8(i705StationChannel >> 8),
                                                         uint8(i705StationChannel), uint8(i705StationRssi >> 8),
                                                         uint8(i705StationRssi)});
                    } else {
                        response.insert(response.end(), {15, 0});
                    }
                } else if (survey == I705Survey::channel) {
                    const auto rssi = surveyChannel == i705StationChannel ? i705StationRssi : 0;
                    // The station is centred on the receiver frequency, so the AFC offset is zero.
                    response.insert(response.end(), {8, 0, 0, uint8(rssi >> 8), uint8(rssi)});
                    response.insert(response.end(), 128, 0);
                }
                survey = I705Survey::none;
                if (receivingAck) {
                    station.AcknowledgeDownlink(ackSequence);
                    if (board == Board::palmI705) {
                        secondTransmitEvent = true;
                        SchedulePll();
                    } else if (transmitState == TransmitState::ready) {
                        transmitState = TransmitState::sending;
                        response.push_back(1);
                    }
                }
                receivingAck = false;
                if (board == Board::palmI705 && transmitState == TransmitState::power) {
                    transmitState = TransmitState::ready;
                    blockBytes = block.size();
                } else if (transmitState == TransmitState::power) {
                    transmitState = TransmitState::ready;
                    response.push_back(14);
                }
                if (receivingSetup) receiving = true;
                if (receivingSetup || tuneParameters) SchedulePll();
                receivingSetup = false;
                tuneParameters = false;
            }
            return;
        }

        // The DSP's response becomes visible on the next SPI exchange.
        if (board == Board::palmI705 && !initialised) {
            switch (data) {
                case 0x05:
                case 0x08:
                    parameterBytes = 8;
                    return;
                case 0x09:
                case 0x0a:
                case 0x0b:
                case 0x0c:
                case 0x0d:
                    // Calibration writes are five words after the command byte.
                    parameterBytes = 10;
                    return;
                case 0x07:
                case 0x19:
                    parameterBytes = 24;
                    return;
                case 0x30:
                    parameterBytes = 14;
                    return;
                case 0x44:
                    initialised = true;
                    SchedulePll();
                    return;
            }
        }

        switch (data) {
            case 0x01:
                receiving = false;
                frameTx.clear();
                if (board == Board::palmI705) {
                    transmitState = TransmitState::idle;
                    pllAt = 0;
                    secondTransmitEvent = false;
                }
                response.push_back(1);
                break;
            case 0x02:
            case 0x04:
                monitor = data == 0x04;
                if (board == Board::palmI705) {
                    receivingSetup = true;
                    parameterBytes = 2;
                } else {
                    initialised = true;
                    receiving = true;
                }
                break;
            case 0x05:
                if (board != Board::palmI705 && receiving)
                    response.insert(response.end(), {2, ezRssiHigh, 0});
                break;
            case 0x07:
                if (board != Board::palmI705) parameterBytes = 31;
                break;
            case 0x08:
                // EZ initialization also clocks this value before the transmit path is armed.
                if (initialised) blockBytes = block.size();
                break;
            case 0x18:
                // The VII EZ ROM has fallback calibration tables through DSP 2.1.
                if (board == Board::palmVIIEZ)
                    response.insert(response.end(), {10, 2, 1});
                else
                    response.insert(response.end(), {10, 3, 0});
                break;
            case 0x2e:
                if (transmitState == TransmitState::ready) {
                    transmitState = TransmitState::sending;
                    if (frameTx.empty()) response.push_back(1);
                }
                break;
            case 0x42:
                if (board != Board::palmI705) {
                    parameterBytes = 5;
                    receivingAck = true;
                }
                break;
            case 0x51:
                if (board != Board::palmI705) parameterBytes = 3;
                break;
            case 0x5b:
                // Room temperature at the calibration reference used by the EZ and VIIx ROMs.
                if (board != Board::palmI705) response.insert(response.end(), {16, 18});
                break;
            case 0x5c:
                if (board != Board::palmI705) parameterBytes = 8;
                break;
            case 0x1c:
                if (board == Board::palmI705 && transmitState == TransmitState::sending)
                    blockBytes = block.size();
                break;
            case 0x1d:
                if (board == Board::palmI705) {
                    parameterBytes = 10;
                    receivingAck = true;
                }
                break;
            case 0x37:
                if (board == Board::palmI705) {
                    frameTx.clear();
                    transmitState = TransmitState::power;
                    parameterBytes = 6;
                }
                break;
            case 0x38:
            case 0x3e:
                if (board == Board::palmI705) {
                    parameterBytes = data == 0x38 ? 1 : 2;
                    tuneParameters = true;
                }
                break;
            case 0x39:
                if (board == Board::palmI705) {
                    receiving = false;
                    survey = I705Survey::channel;
                    surveyChannel = 0;
                    parameterBytes = 2;
                }
                break;
            case 0x43:
                if (board == Board::palmI705) {
                    receiving = false;
                    survey = I705Survey::group;
                    parameterBytes = 3;
                }
                break;
            case 0x4a:
            case 0x53:
            case 0x54:
            case 0x55:
                parameterBytes = 1;
                break;
            case 0x59:
                parameterBytes = 1;
                if (board != Board::palmI705) transmitState = TransmitState::power;
                break;
            case 0x5a:
                if (transmitState != TransmitState::idle) {
                    transmitState = TransmitState::idle;
                    receiving = true;
                    monitor = false;
                    response.push_back(14);
                }
                break;
            case 0x4d:
                parameterBytes = 2;
                break;
            case 0x4b:
                if (board != Board::palmI705) response.push_back(14);
                break;
            case 0x57:
                if (board != Board::palmI705) pllTicks = 2;
                break;
            case 0x58:
                if (board != Board::palmI705) {
                    parameterBytes = 3;
                    tuneParameters = true;
                }
                break;
        }
    }

    Board board;
    bool powered{false};
    bool resetting{false};
    bool niCdSense{false};
    bool interruptMasked{false};
    bool interruptLine{false};
    bool requested{false};
    bool exchanged{false};
    unsigned parameterBytes{0};
    bool initialised{false};
    unsigned pllTicks{0};
    uint64 pllAt{0};
    bool secondTransmitEvent{false};
    uint8 ackSequence{0};
    bool receivingAck{false};
    TransmitState transmitState{TransmitState::idle};
    std::deque<uint8> response;
    frondRadio::MobitexStation station;
    EmMobitexClock radioClock;
    std::vector<uint8> frameTx;
    std::array<uint8, frondRadio::mobitexBlockSize> block{};
    size_t blockBytes{0};
    bool receiving{false};
    bool monitor{false};
    bool receivingSetup{false};
    bool tuneParameters{false};
    I705Survey survey{I705Survey::none};
    uint16 surveyChannel{0};
    bool hasNetwork{false};
};

#endif
