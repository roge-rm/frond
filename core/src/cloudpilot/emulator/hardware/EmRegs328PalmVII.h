/* -*- mode: C++; tab-width: 4 -*- */
/* ===================================================================== *\
	Copyright (c) 2000-2001 Palm, Inc. or its subsidiaries.
	All rights reserved.

	This file is part of the Palm OS Emulator.

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 2 of the License, or
	(at your option) any later version.
\* ===================================================================== */

#ifndef EmRegs328PalmVII_h
#define EmRegs328PalmVII_h

#include <array>
#include <deque>
#include <utility>

#include "EmMobitexLink.h"
#include "EmRegs328PalmPilot.h"
#include "EmRegsPrv.h"
#include "EmSPISlaveADS784x.h"

// The antenna's maintained switch is active low on PM4 and IRQ2.
class EmRegs328PalmVII : public EmRegs328PalmPilot {
   public:
    frondRadio::palmNet::Gateway& PalmNetGateway() { return station.PalmNetGateway(); }

    void Initialize() override {
        EmRegs328PalmPilot::Initialize();
        EmHAL::AddCycleConsumer(CycleRadio, this);
    }

    void Dispose() override {
        EmHAL::RemoveCycleConsumer(CycleRadio, this);
        EmRegs328PalmPilot::Dispose();
    }

    uint8 GetPortInputValue(int port) override {
        uint8 value = EmRegs328PalmPilot::GetPortInputValue(port);
        // PE6 is low when the radio synthesizer is locked.
        if (port == 'E' && radioPowered) return value & ~0x40;
        if (port != 'M') return value;
        value |= GetPortInternalValue(port) & 0x10;
        if (!radioPowered || !radioRequest) return value;

        // The DSP lowers PM3 after each transmitted byte and raises it for the next one.
        if (txJustClocked) {
            txJustClocked = false;
            return value & ~0x08;
        }
        return value | 0x08;
    }

    uint8 GetPortInternalValue(int port) override {
        const uint8 value = EmRegs328PalmPilot::GetPortInternalValue(port);
        return port == 'M' && !(fKeyBits & keyBitAntenna) ? value | 0x10 : value;
    }

    void Reset(Bool hardwareReset) override {
        const uint16 antenna = fKeyBits & keyBitAntenna;
        EmRegs328PalmPilot::Reset(hardwareReset);
        fKeyBits |= antenna;
        ResetRadio();
        station.Reset();
        radioClock.Reset();
    }

    void Save(Savestate<ChunkType>& savestate) override {
        EmRegs328PalmPilot::Save(savestate);
        SaveRadio(savestate);
    }

    void Save(SavestateProbe<ChunkType>& savestate) override {
        EmRegs328PalmPilot::Save(savestate);
        SaveRadio(savestate);
    }

    void Load(SavestateLoader<ChunkType>& loader) override {
        EmRegs328PalmPilot::Load(loader);
        auto* chunk = EmMobitexLink::LoadRadioChunk(loader);
        if (!chunk) {
            ResetRadio();
            station.Reset();
            radioClock.Reset();
            return;
        }
        const auto version = chunk->Get32();
        if (version < 1 || version > 6) {
            loader.NotifyError();
            return;
        }

        radioPowered = chunk->GetBool();
        radioRequest = chunk->GetBool();
        txJustClocked = chunk->GetBool();
        responseActive = chunk->GetBool();
        firstResponseAfter = version >= 2 ? chunk->Get64() : 0;
        awaitingBlock = version >= 3 && chunk->GetBool();
        nextStationPoll = version >= 4 ? chunk->Get64() : 0;
        transmitting = version >= 5 && chunk->GetBool();
        receiving = chunk->GetBool();
        monitor = chunk->GetBool();
        txLength = chunk->Get16();
        if (txLength > tx.size()) {
            loader.NotifyError();
            return;
        }
        chunk->GetBuffer(tx.data(), txLength);
        const auto receiveLength = chunk->Get16();
        if (receiveLength > 1024) {
            loader.NotifyError();
            return;
        }
        response.resize(receiveLength);
        for (auto& byte : response) byte = chunk->Get8();
        const auto frameLength = chunk->Get16();
        if (frameLength >= frondRadio::mobitexMaximumBlocks * frondRadio::mobitexBlockSize ||
            frameLength % frondRadio::mobitexBlockSize) {
            loader.NotifyError();
            return;
        }
        frameTx.resize(frameLength);
        for (auto& byte : frameTx) byte = chunk->Get8();
        if (!station.Load(*chunk) || (version >= 6 && !radioClock.Load(*chunk)) ||
            !chunk->IsAtEnd()) {
            loader.NotifyError();
            return;
        }
        if (version < 6) {
            radioClock.Reset();
            station.RearmAfterLegacyLoad();
        }
    }

    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override {
        EmRegs328PalmPilot::PortDataChanged(port, oldValue, newValue);
        if (port == 'F' && ((oldValue ^ newValue) & 0x01)) {
            ResetRadio();
            radioPowered = (newValue & 0x01) != 0;
            if (radioPowered) response.push_back(0);
        }

        if (port != 'K' || !radioPowered) return;
        if ((oldValue ^ newValue) & 0x40) {
            radioRequest = (newValue & 0x40) != 0;
            txJustClocked = false;
            if (radioRequest)
                txLength = 0;
            else
                FinishCommand();
        }
        if ((oldValue & 0x80) && !(newValue & 0x80)) DeliverByte();
    }

    void DispatchButtonEvent(ButtonEvent event) override {
        if (event.GetButton() != ButtonEvent::Button::antenna) {
            EmRegs328PalmPilot::DispatchButtonEvent(event);
            return;
        }
        if (event.GetType() != ButtonEvent::Type::press) return;

        fKeyBits ^= keyBitAntenna;
        if (_get_reg(&f68328Regs.portMSelect) & 0x10) return;
        const bool high = !(fKeyBits & keyBitAntenna);
        const uint16 control = _get_reg(&f68328Regs.intControl);
        const uint16 pending = _get_reg(&f68328Regs.intPendingHi);
        constexpr uint16 irq = hwr328IntHiIRQ2;
        if (high == bool(control & hwr328IntCtlPol2))
            _put_reg(&f68328Regs.intPendingHi, pending | irq);
        else if (!(control & hwr328IntCtlEdge2))
            _put_reg(&f68328Regs.intPendingHi, pending & ~irq);
        UpdateInterrupts();
    }

   protected:
    EmSPISlave* GetSPISlave() override {
        if (radioPowered && radioRequest) return &radioTx;
        auto* adc = static_cast<EmSPISlaveADS784x*>(EmRegs328PalmPilot::GetSPISlave());
        if (adc) {
            // PF3 routes the 5.3 V transmitter reading to the ADC's auxiliary input.
            adc->SetDockLevel((_get_reg(&f68328Regs.portFData) & 0x08) ? 2888 : 0);
        }
        return adc;
    }

   private:
    static void CycleRadio(void* context, uint64 systemCycles, bool) {
        static_cast<EmRegs328PalmVII*>(context)->CycleRadio(systemCycles);
    }

    void PollRadio() {
        const bool airLink = radioPowered && (fKeyBits & keyBitAntenna);
        station.Enable(airLink);
        if (airLink && receiving) {
            if (!hasNetwork) {
                station.SetNetwork(std::make_unique<frondNet::SlirpIp>(
                    nullptr, frondRadio::mobitexCudp::maximumRawIpSize));
                hasNetwork = true;
            }
            station.Poll(radioClock.Now());
            if (response.empty() && !radioRequest) {
                std::vector<uint8_t> frame;
                if (station.Receive(frame)) {
                    if (monitor) {
                        EmMobitexLink::QueueMonitorHeader(response, 4);
                    } else {
                        EmMobitexLink::QueueLegacyFrame(response, frame);
                    }
                }
            }
        }
    }

    void CycleRadio(uint64 systemCycles) {
        if (radioPowered && systemCycles >= nextStationPoll) {
            nextStationPoll = systemCycles + gSession->GetClocksPerSecond() / 1000;
            PollRadio();
        }
        if (response.empty() || responseActive || radioRequest) return;
        if (!ReceiverArmed()) {
            firstResponseAfter = 0;
            return;
        }

        // The ROM arms the slave and reads its data register before waiting for the DSP.
        if (!firstResponseAfter) {
            firstResponseAfter = systemCycles + 64;
            EmHAL::WakeAt(firstResponseAfter, systemCycles);
        } else if (systemCycles >= firstResponseAfter) {
            firstResponseAfter = 0;
            DeliverByte();
        }
    }

    class RadioTx : public EmSPISlave {
       public:
        explicit RadioTx(EmRegs328PalmVII& board) : owner(board) {}

        uint16 DoExchange(uint16 control, uint16 data) override {
            if ((control & 0x000f) == 7) {
                if (owner.txLength < owner.tx.size())
                    owner.tx[owner.txLength++] = uint8(~data);
                owner.txJustClocked = true;
            }
            return 0;
        }

       private:
        EmRegs328PalmVII& owner;
    };

    template <typename State>
    void SaveRadio(State& savestate) {
        auto* chunk = savestate.GetChunk(ChunkType::mobitexLink);
        if (!chunk) return;
        chunk->Put32(6);
        chunk->PutBool(radioPowered);
        chunk->PutBool(radioRequest);
        chunk->PutBool(txJustClocked);
        chunk->PutBool(responseActive);
        chunk->Put64(firstResponseAfter);
        chunk->PutBool(awaitingBlock);
        chunk->Put64(nextStationPoll);
        chunk->PutBool(transmitting);
        chunk->PutBool(receiving);
        chunk->PutBool(monitor);
        chunk->Put16(txLength);
        chunk->PutBuffer(tx.data(), txLength);
        chunk->Put16(response.size());
        for (auto byte : response) chunk->Put8(byte);
        chunk->Put16(frameTx.size());
        for (auto byte : frameTx) chunk->Put8(byte);
        station.Save(*chunk);
        radioClock.Save(*chunk);
    }

    void ResetRadio() {
        radioPowered = false;
        radioRequest = false;
        txJustClocked = false;
        responseActive = false;
        firstResponseAfter = 0;
        awaitingBlock = false;
        nextStationPoll = 0;
        transmitting = false;
        txLength = 0;
        receiving = false;
        monitor = false;
        frameTx.clear();
        response.clear();
        station.Enable(false);
    }

    void TransmitBlock(const uint8_t* block) {
        EmMobitexLink::TransmitBlock(station, frameTx, block, radioClock.Now());
        if (frameTx.empty() && std::exchange(transmitting, false)) response.push_back(0);
    }

    void FinishCommand() {
        if (txLength == 0) return;
        if (std::exchange(awaitingBlock, false) && txLength == frondRadio::mobitexBlockSize) {
            TransmitBlock(tx.data());
            return;
        }

        switch (tx[0]) {
            case 0x00:
                receiving = false;
                transmitting = false;
                frameTx.clear();
                response.push_back(0);
                break;
            case 0x01:
            case 0x03:
                receiving = true;
                monitor = tx[0] == 0x03;
                break;
            case 0x02:
                // A transmit-mode request asks for one DSP completion after the frame.
                transmitting = true;
                receiving = false;
                break;
            case 0x04:
                response.insert(response.end(), {3, 0x24, 0});
                break;
            case 0x05:
                if (txLength == 3) {
                    const uint16 pending = _get_reg(&f68328Regs.intPendingHi);
                    _put_reg(&f68328Regs.intPendingHi, pending | hwr328IntHiIRQ6);
                    UpdateInterrupts();
                    // A channel scan reads the signal as soon as the tune completes.
                    if (monitor && (fKeyBits & keyBitAntenna) && response.empty()) {
                        EmMobitexLink::QueueMonitorHeader(response, 4);
                    }
                }
                break;
            case 0x07:
                // The stock radio writes the command and its 18-byte block separately.
                awaitingBlock = txLength == 1;
                if (txLength == 1 + frondRadio::mobitexBlockSize) TransmitBlock(tx.data() + 1);
                break;
            case 0x0c:
                response.insert(response.end(), {9, 0});
                break;
            case 0x0d:
                response.insert(response.end(), {10, 0});
                break;
            case 0x17:
                response.insert(response.end(), {11, 3, 0});
                break;
            case 0x43:
                // The stock transmitter reads the 5-bit calibrated IOP setting.
                if (txLength == 2 && tx[1] == 2)
                    response.insert(response.end(), {12, 1, 18});
                break;
            case 0x41:
                if (txLength == 7 && tx[1] == 0x42 && tx[6] == 0x02) {
                    station.AcknowledgeDownlink(tx[5]);
                    response.push_back(0);
                }
                break;
        }
    }

    bool ReceiverArmed() {
        constexpr uint16 receiverArmed = 0x4100;
        constexpr uint16 receiverDataReady = 0x1000;
        const uint16 reg = _get_reg(&f68328Regs.spiSlave);
        return (reg & (receiverArmed | receiverDataReady)) == receiverArmed;
    }

    void DeliverByte() {
        if (!ReceiverArmed()) return;
        if (response.empty()) {
            responseActive = false;
            return;
        }
        if (ReceiveSpiSlaveByte(response.front())) {
            response.pop_front();
            responseActive = !response.empty();
        }
    }

    bool radioPowered{false};
    bool radioRequest{false};
    bool txJustClocked{false};
    bool responseActive{false};
    uint64 firstResponseAfter{0};
    bool awaitingBlock{false};
    uint64 nextStationPoll{0};
    std::array<uint8, 256> tx{};
    size_t txLength{0};
    std::deque<uint8> response;
    frondRadio::MobitexStation station;
    EmMobitexClock radioClock;
    std::vector<uint8> frameTx;
    bool receiving{false};
    bool transmitting{false};
    bool monitor{false};
    bool hasNetwork{false};
    RadioTx radioTx{*this};
};

#endif
