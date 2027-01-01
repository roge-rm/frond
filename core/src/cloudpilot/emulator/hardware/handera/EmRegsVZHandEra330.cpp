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

#include "HardwareLab.h"
#include "EmTRGModemSocket.h"
#include "EmRegsVZHandEra330.h"

#include "EmBankRegs.h"  // EmBankRegs::DisableSubBank
#include "EmCommon.h"
#include "EmCPU68K.h"
#include "EmSession.h"
#include "EmRegs330CPLD.h"
#include "EmRegsVZPrv.h"
#include "EmSPISlave330Current.h"
#include "EmTRGCF.h"
#include "EmSPISlaveADS784x.h"  // EmSPISlaveADS784x
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

#pragma mark -

const int kNumButtonRows = 4;
const int kNumButtonCols = 4;

const uint16 kButtonMap[kNumButtonRows][kNumButtonCols] = {
    {keyBitHard1, keyBitHard2, keyBitHard3, keyBitHard4},
    {keyBitPageUp, keyBitPageDown, 0, keyBitThumbDown},
    {keyBitPower, 0, keyBitContrast, keyBitThumbPush},
    {0, 0, 0, keyBitThumbUp},
};

namespace {
    constexpr uint32 SAVESTATE_VERSION = 3;
    constexpr uint16 pwmFifoAvailable = 0x20;
    constexpr uint16 pwmEnable = hwrVZ328PWMControlEnable;
    constexpr uint16 pwmIrqEnable = hwrVZ328PWMControlEnableIRQ;
    constexpr uint16 pwmIrq = hwrVZ328PWMIRQStatus;

    class HandEraTouchAdc : public EmSPISlaveADS784x {
       public:
        explicit HandEraTouchAdc(EmRegsVZHandEra330& board)
            : EmSPISlaveADS784x(kChannelUnused, kChannelPenY, kChannelBattery7843, kChannelUnused,
                                kChannelUnused, kChannelPenX, kChannelVirtualInput, kChannelUnused),
              board(board) {}

       protected:
        uint16 ReadVirtualInput(unsigned) const override {
            const unsigned rate = board.MicrophoneRate();
            if (!rate) return 0;
            const int sample = board.pullMicrophone ? board.pullMicrophone(rate) : 0;
            return uint16((sample + 32768) >> 4);
        }

       private:
        EmRegsVZHandEra330& board;
    };
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::EmRegsVZHandEra330
// ---------------------------------------------------------------------------

EmRegsVZHandEra330::EmRegsVZHandEra330(HandEra330PortManager** fPortManager)
    : fSPISlaveCurrent(new EmSPISlave330Current()) {
    fSPISlaveADC = new HandEraTouchAdc(*this);

    PortD = PortD_DOCK_BTN | PortD_CD_IRQ | PortD_CF_IRQ | PortD_POWER_FAIL;
    PortF = PortF_PEN_IO | PortF_CPLD_CS_F;
    PortG = PortG_DTACK | PortG_A0 | PortG_Unused |
            // PortG_LION |
            PortG_Unused2;
    PortJ = PortJ_AD_CS;
    PortK = PortK_LED_GREEN | PortK_LED_RED | PortK_CPLD_TDO | PortK_CPLD_TCK;
    PortM = PortM_CPLD_TDI;
    *fPortManager = &PortMgr;
    PortMgr.Keys.Row[0] = 1;
    PortMgr.Keys.Row[1] = 1;
    PortMgr.Keys.Row[2] = 1;
    PortMgr.Keys.Row[3] = 1;
    PortMgr.LCDOn = false;
    PortMgr.BacklightOn = false;
    PortMgr.IRPortOn = false;
    PortMgr.SenseCurrent = false;
    PortMgr.CFBus.bEnabled = false;
    PortMgr.CFBus.Width = kCFBusWidth16;
    PortMgr.CFBus.bSwapped = false;
    PortMgr.CFInserted = false;
    PortMgr.SDInserted = false;
    PortMgr.pendingIRQ2 = false;
    PortMgr.SDChipSelect = false;
    PortMgr.PowerConnected = false;

    // make sure SPI1 fifos are empty
    rxHead = rxTail = txHead = txTail = 0;
    txFifoEmpty = true;
    rxFifoEmpty = true;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::~EmRegsVZHandEra330
// ---------------------------------------------------------------------------

EmRegsVZHandEra330::~EmRegsVZHandEra330(void) { delete fSPISlaveADC; }

void EmRegsVZHandEra330::Load(SavestateLoader<ChunkType>& loader) {
    EmRegsVZ::Load(loader);
    fSPISlaveCurrent->Load(loader);

    Chunk* chunk = loader.GetChunk(ChunkType::regsVZHandera330);
    if (!chunk) {
        logPrintf("unable to restore RegsVZHandEra330: missing savestate\n");
        loader.NotifyError();

        return;
    }

    const uint32 version = chunk->Get32();
    if (version > SAVESTATE_VERSION) {
        logPrintf("unable to restore RegsVZHandEra330: unsupported savestate version\n");
        loader.NotifyError();

        return;
    }

    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper);
    nextPwmSample = 0;
    pwmSample = 0x80;
    pwmSampleLoaded = false;
    pwmFifo.Clear();
    if (version >= 2) {
        pwmFifo.DoSaveLoad(helper);
        helper.Do64(nextPwmSample).Do8(pwmSample);
        if (version >= 3) helper.DoBool(pwmSampleLoaded);
        else pwmSampleLoaded = pwmSample != 0x80;
        if (!pwmFifo.Valid() || chunk->HasError() || !chunk->IsAtEnd() ||
            (nextPwmSample && (!(READ_REGISTER(pwmControl) & pwmEnable) ||
                               nextPwmSample > gSession->GetSystemCycles() + PwmSampleCycles()))) {
            loader.NotifyError();
            return;
        }
    }
}

void EmRegsVZHandEra330::Save(Savestate<ChunkType>& savestate) { DoSave(savestate); }

void EmRegsVZHandEra330::Save(SavestateProbe<ChunkType>& savestateProbe) { DoSave(savestateProbe); }

template <typename T>
void EmRegsVZHandEra330::DoSave(T& savestate) {
    EmRegsVZ::Save(savestate);
    fSPISlaveCurrent->Save(savestate);

    typename T::chunkT* chunk = savestate.GetChunk(ChunkType::regsVZHandera330);
    if (!chunk) return;

    chunk->Put32(SAVESTATE_VERSION);

    SaveChunkHelper helper(*chunk);
    DoSaveLoad(helper);
    pwmFifo.DoSaveLoad(helper);
    helper.Do64(nextPwmSample).Do8(pwmSample).DoBool(pwmSampleLoaded);
}

template <typename T>
void EmRegsVZHandEra330::DoSaveLoad(T& helper) {
    helper.Do(typename T::Pack16() << PortD << PortF)
        .Do(typename T::Pack16() << PortG << PortJ)
        .Do(typename T::Pack16() << PortK << PortM)
        .Do(typename T::Pack16() << PortMgr.Keys.Row[0] << PortMgr.Keys.Row[1])
        .Do(typename T::Pack16() << PortMgr.Keys.Row[2] << PortMgr.Keys.Row[3])
        .Do(typename T::BoolPack()
            << PortMgr.LCDOn << PortMgr.BacklightOn << PortMgr.IRPortOn << PortMgr.SenseCurrent
            << PortMgr.pendingIRQ2 << PortMgr.CFInserted << PortMgr.SDInserted
            << PortMgr.PowerConnected << PortMgr.SDChipSelect)
        .Do32(rxHead)
        .Do32(rxTail)
        .Do32(txHead)
        .Do32(txTail)
        .Do(typename T::BoolPack() << rxFifoEmpty << txFifoEmpty);

    for (int i = 0; i < 8; i++) helper.Do(typename T::Pack16() << rxFifo[i] << txFifo[i]);
}

void EmRegsVZHandEra330::Initialize(void) {
    EmRegsVZ::Initialize();
    frondCF::Socket::lineChanged = [this](bool low) { UpdateIRQ3(low ? PortD_CF_IRQ : 0); };
    frondCF::Socket::detectChanged = [this] { PortMgr.pendingIRQ2 = true; };
    EmHAL::AddCycleConsumer(PwmCycle, this);
}

void EmRegsVZHandEra330::Dispose(void) {
    EmHAL::RemoveCycleConsumer(PwmCycle, this);
    frondCF::Socket::detectChanged = {};
    frondCF::Socket::lineChanged = {};
    EmRegsVZ::Dispose();
}

void EmRegsVZHandEra330::Reset(Bool hardwareReset) {
    EmRegsVZ::Reset(hardwareReset);
    spiSlaveSD->Reset();
    StopPwm(gCPU68K->CycleNow());
}

void EmRegsVZHandEra330::SetSubBankHandlers() {
    EmRegsVZ::SetSubBankHandlers();
    SetHandler(static_cast<ReadFunction>(&EmRegsVZHandEra330::ReadPwmControl),
               static_cast<WriteFunction>(&EmRegsVZHandEra330::WritePwmControl), 0xfffff500, 2);
    SetHandler(&EmRegsVZHandEra330::StdRead, static_cast<WriteFunction>(&EmRegsVZHandEra330::WritePwmSample),
               0xfffff502, 2);
    SetHandler(&EmRegsVZHandEra330::StdRead, static_cast<WriteFunction>(&EmRegsVZHandEra330::WritePwmPeriod),
               0xfffff504, 1);
}

void EmRegsVZHandEra330::TurnSoundOff() {
    EmRegsVZ::TurnSoundOff();
    StopPwm(gCPU68K->CycleNow());
}

void EmRegsVZHandEra330::ScaleCycles(uint32 factor) {
    EmRegsVZ::ScaleCycles(factor);
    nextPwmSample *= factor;
}

uint32 EmRegsVZHandEra330::CyclesToNextInterrupt(uint64 cycles) {
    const uint32 base = EmRegsVZ::CyclesToNextInterrupt(cycles);
    if (!nextPwmSample || powerOffCached || !(READ_REGISTER(pwmControl) & pwmIrqEnable) ||
        (READ_REGISTER(intMaskLo) & hwrVZ328IntLoPWM)) return base;
    if (cycles >= nextPwmSample) return 1;
    return uint32(std::min<uint64>(base, nextPwmSample - cycles));
}

void EmRegsVZHandEra330::PwmCycle(void* context, uint64 cycle, bool) {
    auto& board = *static_cast<EmRegsVZHandEra330*>(context);
    if (board.nextPwmSample && cycle >= board.nextPwmSample && !board.powerOffCached)
        board.AdvancePwm(cycle);
}

uint32 EmRegsVZHandEra330::ReadPwmControl(emuptr address, int size) {
    AdvancePwm(gCPU68K->CycleNow());
    uint16 control = READ_REGISTER(pwmControl);
    control = (control & ~pwmFifoAvailable) | (pwmFifo.Free() ? pwmFifoAvailable : 0);
    WRITE_REGISTER(pwmControl, control);
    const uint32 result = StdRead(address, size);
    if (address == 0xfffff501 || size == 2) {
        WRITE_REGISTER(pwmControl, control & ~pwmIrq);
        UpdatePwmInterrupt();
    }
    return result;
}

void EmRegsVZHandEra330::WritePwmControl(emuptr address, int size, uint32 value) {
    const auto cycle = gCPU68K->CycleNow();
    AdvancePwm(cycle);
    const uint16 old = READ_REGISTER(pwmControl);
    StdWrite(address, size, value);
    const uint16 control = READ_REGISTER(pwmControl);
    if (!(control & pwmEnable)) {
        StopPwm(cycle);
    } else if (!(old & pwmEnable)) {
        WRITE_REGISTER(pwmControl, control | pwmIrq);
        nextPwmSample = cycle + PwmSampleCycles();
    } else if ((old ^ control) & 0xff0f) {
        nextPwmSample = cycle + PwmSampleCycles();
    }
    UpdatePwmInterrupt();
    if ((old ^ control) & (pwmEnable | pwmIrqEnable)) {
        if (control & pwmIrqEnable) EmHAL::onPwmChange.Dispatch(-1, -1);
        RestoreAudioOutput(cycle);
    }
}

void EmRegsVZHandEra330::WritePwmSample(emuptr address, int size, uint32 value) {
    if (!(READ_REGISTER(pwmControl) & pwmEnable) || (address == 0xfffff502 && size == 1)) return;
    AdvancePwm(gCPU68K->CycleNow());
    if (size == 2 && pwmFifo.Free()) pwmFifo.Push(uint8(value >> 8));
    if (pwmFifo.Free()) pwmFifo.Push(uint8(value));
}

void EmRegsVZHandEra330::WritePwmPeriod(emuptr address, int size, uint32 value) {
    if (!(READ_REGISTER(pwmControl) & pwmEnable)) return;
    const auto cycle = gCPU68K->CycleNow();
    AdvancePwm(cycle);
    StdWrite(address, size, value);
    nextPwmSample = cycle + PwmSampleCycles();
}

void EmRegsVZHandEra330::UpdatePwmInterrupt() {
    constexpr uint16 active = pwmEnable | pwmIrqEnable | pwmIrq;
    const bool pending = (READ_REGISTER(pwmControl) & active) == active;
    uint16 interrupts = READ_REGISTER(intPendingLo);
    const uint16 updated = (interrupts & ~hwrVZ328IntLoPWM) | (pending ? hwrVZ328IntLoPWM : 0);
    if (updated == interrupts) return;
    WRITE_REGISTER(intPendingLo, updated);
    UpdateInterrupts();
}

uint64 EmRegsVZHandEra330::PwmSampleCycles() {
    const uint16 control = READ_REGISTER(pwmControl);
    const uint64 prescaler = ((control >> 8) & 0x7f) + 1;
    const uint64 divider = 2u << (control & 3);
    const uint64 repeats = 1u << ((control >> 2) & 3);
    const uint64 period = std::min(256u, unsigned(READ_REGISTER(pwmPeriod)) + 2);
    const uint64 ticks = prescaler * divider * period * repeats;
    if (!(control & 0x8000)) return ticks;
    return std::max<uint64>(1, ticks * GetSystemClockFrequency() / 32768u);
}

void EmRegsVZHandEra330::AdvancePwm(uint64 cycle) {
    if (!nextPwmSample || cycle < nextPwmSample) return;
    const uint64 period = PwmSampleCycles();
    while (pwmFifo.Size() && cycle >= nextPwmSample) {
        pwmSample = pwmFifo.Pop();
        pwmSampleLoaded = true;
        RestoreAudioOutput(nextPwmSample);
        nextPwmSample += period;
    }
    if (cycle >= nextPwmSample)
        nextPwmSample += ((cycle - nextPwmSample) / period + 1) * period;
    if (pwmFifo.Size() <= 1) {
        WRITE_REGISTER(pwmControl, READ_REGISTER(pwmControl) | pwmIrq);
        UpdatePwmInterrupt();
    }
}

void EmRegsVZHandEra330::StopPwm(uint64 cycle) {
    WRITE_REGISTER(pwmControl, READ_REGISTER(pwmControl) & ~(pwmEnable | pwmIrq));
    nextPwmSample = 0;
    pwmFifo.Clear();
    pwmSample = 0x80;
    pwmSampleLoaded = false;
    RestoreAudioOutput(cycle);
    UpdatePwmInterrupt();
}

void EmRegsVZHandEra330::DispatchPwmChange() {
    RestoreAudioOutput(gCPU68K->CycleNow());
}

void EmRegsVZHandEra330::Pwm2Changed() { DispatchPwmChange(); }

void EmRegsVZHandEra330::RestoreAudioOutput(uint64 cycle) {
    const uint16 control = READ_REGISTER(pwmControl);
    const bool enabled = pwmSampleLoaded && (control & pwmEnable) && (READ_REGISTER(pwm2Control) & 0x10) &&
                         !(READ_REGISTER(portKSelect) & PortK_VOL_PWM);
    if (enabled && (control & pwmIrqEnable)) {
        if (onPcmSample) onPcmSample(cycle, (int(pwmSample) - 128) * 256);
        return;
    }

    if (onPcmSample) onPcmSample(cycle, 0);
    if (!enabled || !pwmSample) {
        EmHAL::onPwmChange.Dispatch(-1, -1);
        return;
    }
    const unsigned period = std::min(256u, unsigned(READ_REGISTER(pwmPeriod)) + 2);
    const double frequency = double(GetSystemClockFrequency()) / PwmSampleCycles();
    const double duty = double(pwmSample) / period;
    if (frequency <= 20000 && duty < 1) EmHAL::onPwmChange.Dispatch(frequency, duty);
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetLCDScreenOn
// ---------------------------------------------------------------------------

Bool EmRegsVZHandEra330::GetLCDScreenOn(void) {
    // TRG LCD on is determined by LCD contrast on in the CPLD
    return PortMgr.LCDOn;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetLCDBacklightOn
// ---------------------------------------------------------------------------

Bool EmRegsVZHandEra330::GetLCDBacklightOn(void) {
    // TRG CPLD controls the backlight
    return PortMgr.BacklightOn;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetLineDriverState
// ---------------------------------------------------------------------------
// Return whether or not the line drivers for the given object are open or
// closed.

Bool EmRegsVZHandEra330::GetLineDriverState(EmUARTDeviceType type) {
    if (type == kUARTSerial) return (READ_REGISTER(portBData) & PortB_RS232_ON) != 0;

    if (type == kUARTIR) return PortMgr.IRPortOn;

    return false;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetUARTDevice
// ---------------------------------------------------------------------------
// Return what sort of device is hooked up to the given UART.

EmUARTDeviceType EmRegsVZHandEra330::GetUARTDevice(int /*uartNum*/) {
    Bool serEnabled = this->GetLineDriverState(kUARTSerial);
    Bool irEnabled = this->GetLineDriverState(kUARTIR);

    // !!! Which UART are they using?

    //	if (uartNum == ???)
    {
        if (serEnabled) return kUARTSerial;

        if (irEnabled) return kUARTIR;
    }

    return kUARTNone;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetVibrateOn
// ---------------------------------------------------------------------------

Bool EmRegsVZHandEra330::GetVibrateOn(void) { return false; }

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetInterruptLevel
// ---------------------------------------------------------------------------

int32 EmRegsVZHandEra330::GetInterruptLevel(void) {
    int32 retval;

    auto* modem = frondCF::Socket::active;
    retval = EmRegsVZ::GetInterruptLevel();

    if (cardOnline != frondLab::Current().cardOnline) {
        cardOnline = frondLab::Current().cardOnline;
        if (PortMgr.CFInserted || modem) PortMgr.pendingIRQ2 = true;
    }
    if (PortMgr.pendingIRQ2 && (retval < 2)) retval = 2;

    return retval;
}

EmSPISlaveSD* EmRegsVZHandEra330::GetSPISlaveSD() { return spiSlaveSD.get(); }

unsigned EmRegsVZHandEra330::MicrophoneRate() {
    const uint16 control = READ_REGISTER(tmr2Control);
    if (!PortMgr.MicOn || !(control & hwrVZ328TmrControlEnable)) return 0;

    const unsigned source = (control >> 1) & 7;
    const unsigned hz = source & 4 ? 32768 : source == 2 ? GetSystemClockFrequency() / 16 :
                        source == 1 ? GetSystemClockFrequency() : 0;
    const unsigned prescaler = (READ_REGISTER(tmr2Prescaler) & 0xff) + 1;
    const unsigned compare = READ_REGISTER(tmr2Compare);
    return compare ? hz / prescaler / compare : 0;
}

bool EmRegsVZHandEra330::SupportsImageInSlot(EmHAL::Slot slot, uint32 blocksTotal) {
    if (slot == EmHAL::Slot::sdcard2) return !frondCF::Socket::active && blocksTotal >= 65536 && blocksTotal <= 1048576;
    return slot == EmHAL::Slot::sdcard && EmSPISlaveSD::IsSizeRepresentable(blocksTotal);
}

void EmRegsVZHandEra330::Mount(EmHAL::Slot slot, CardImage& cardImage) {
    if (slot == EmHAL::Slot::sdcard2) cfController->Reset(false);
    Remount(slot, cardImage);
    PortMgr.pendingIRQ2 = true;
}

void EmRegsVZHandEra330::Remount(EmHAL::Slot slot, CardImage& cardImage) {
    if (slot == EmHAL::Slot::sdcard2)
        PortMgr.CFInserted = cardImage.GetProtocol() == CardImage::Protocol::pcCard;
}

void EmRegsVZHandEra330::Unmount(EmHAL::Slot slot) {
    if (slot == EmHAL::Slot::sdcard2) {
        PortMgr.CFInserted = false;
        cfController->Reset(false);
    }
    PortMgr.pendingIRQ2 = true;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetLEDState
// ---------------------------------------------------------------------------

uint16 EmRegsVZHandEra330::GetLEDState(void) {
    uint16 result = kLEDOff;
    uint8 portKData = READ_REGISTER(portKData);

    if ((portKData & PortK_LED_GREEN) == 0) result |= kLEDGreen;

    if ((portKData & PortK_LED_RED) == 0) result |= kLEDRed;

    return result;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetPortD
// ---------------------------------------------------------------------------

uint8 EmRegsVZHandEra330::GetPortD(uint8 result) {
    result |= PortD_DOCK_BTN | PortD_CD_IRQ | PortD_CF_IRQ | PortD_POWER_FAIL;
    if (frondCF::Socket::active && frondCF::Socket::active->Interrupt()) result &= ~PortD_CF_IRQ;
    return result;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetPortInputValue
// ---------------------------------------------------------------------------
// Return the GPIO values for the pins on the port.  These values are used
// if the select pins are high.

uint8 EmRegsVZHandEra330::GetPortInputValue(int port) {
    uint8 result = EmRegsVZ::GetPortInputValue(port);

    switch (port) {
        case 'D':
            result = GetPortD(result);
            break;
        case 'F':
            result = PortF;
            break;
        case 'G':
            result = PortG;
            break;
        case 'J':
            result = PortJ;
            break;
        case 'K':
            result = PortK;
            break;
        case 'M':
            result = PortM;
            break;
    }

    return result;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetPortInternalValue
// ---------------------------------------------------------------------------
// Return the dedicated values for the pins on the port.  These values are
// used if the select pins are low.

uint8 EmRegsVZHandEra330::GetPortInternalValue(int port) {
    uint8 result = EmRegsVZ::GetPortInternalValue(port);

    switch (port) {
        case 'D':
            result = GetPortD(result);
            break;
        case 'F':
            result = PortF;
            break;
        case 'G':
            result = PortG;
            break;
        case 'J':
            result = PortJ;
            break;
        case 'K':
            result = PortK;
            break;
        case 'M':
            result = PortM;
            break;
    }

    return result;
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetKeyInfo
// ---------------------------------------------------------------------------

void EmRegsVZHandEra330::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = kNumButtonRows;
    *numCols = kNumButtonCols;

    memcpy(keyMap, kButtonMap, sizeof(kButtonMap));

    // Determine what row is being asked for.
    rows[0] = PortMgr.Keys.Row[0];
    rows[1] = PortMgr.Keys.Row[1];
    rows[2] = PortMgr.Keys.Row[2];
    rows[3] = PortMgr.Keys.Row[3];
}

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetSPISlave
// ---------------------------------------------------------------------------

EmSPISlave* EmRegsVZHandEra330::GetSPI2Slave(void) {
    if ((READ_REGISTER(portJData) & PortJ_AD_CS) == 0) {
        if (PortMgr.SenseCurrent)
            return fSPISlaveCurrent;
        else
            return fSPISlaveADC;
    }

    return NULL;
}

EmSPISlave* EmRegsVZHandEra330::GetSPI1Slave(void) { return spiSlaveSD.get(); }

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::GetROMSize
// ---------------------------------------------------------------------------

int32 EmRegsVZHandEra330::GetROMSize(void) { return (2 * 1024 * 1024); }

// ---------------------------------------------------------------------------
//		� EmRegsVZHandEra330::ButtonToBits
// ---------------------------------------------------------------------------

uint16 EmRegsVZHandEra330::ButtonToBits(ButtonEvent::Button btn) {
    uint16 bitNumber = 0;

    switch (btn) {
        default:
            bitNumber = EmRegsVZ::ButtonToBits(btn);
            break;

            // Borrow some skin elements from Symbol for our Thumb wheel
            // NOTE: Borrowed Palm's contrast for our aux, so above case already handles it.
        case ButtonEvent::Button::back:
            bitNumber = keyBitContrast;
            break;
        case ButtonEvent::Button::wheelUp:
            bitNumber = keyBitThumbUp;
            break;
        case ButtonEvent::Button::wheelPush:
            bitNumber = keyBitThumbPush;
            break;
        case ButtonEvent::Button::wheelDown:
            bitNumber = keyBitThumbDown;
            break;
    }

    return bitNumber;
}

uint32 EmRegsVZHandEra330::GetBootKeyHoldTime() { return 25; }
