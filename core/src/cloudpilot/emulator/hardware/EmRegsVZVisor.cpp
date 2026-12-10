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

#include "EmRegsVZVisor.h"

#include "EmRegsSpringboard.h"

#include "EmBattery.h"
#include "EmCommon.h"
#include "EmRegsVZPrv.h"
#include "EmSPISlaveADS784x.h"
#include "EmSession.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

namespace {
constexpr uint8 lcdEnable = 0x80;           // PC7
constexpr uint8 externalPower = 0x08;       // PD3 on Edge
constexpr uint8 platinumKeyRow2 = 0x08;     // PD3 on Platinum
constexpr uint8 dockIrq = 0x10;             // PD4
constexpr uint8 slotIrq = 0x20;             // PD5
constexpr uint8 cardInstalledIrq = 0x80;    // PD7
constexpr uint8 irShutdown = 0x04;       // PF2
constexpr uint8 serialDock = 0x80;          // PE7
constexpr uint8 backlightOff = 0x01;        // PG0
constexpr uint8 powerFail = 0x04;           // PG2
constexpr uint8 keyRow0 = 0x08;             // PG3
constexpr uint8 keyRow1 = 0x10;             // PG4
constexpr uint8 adcSelect = 0x20;           // PG5
constexpr uint8 eepromDataIn = 0x01;        // PJ0
constexpr uint8 eepromDataOut = 0x02;       // PJ1
constexpr uint8 eepromClock = 0x04;         // PJ2
constexpr uint8 eepromSelect = 0x08;        // PJ3
constexpr uint8 prismIrShutdown = 0x28; // PK3 or PK5, by board revision
constexpr uint8 prismBrightness = 0x01;    // PK0
constexpr uint8 edgePrismKeyRow2 = 0x02;    // PK1
constexpr uint8 edgeLedOff = 0x10;         // PK4
constexpr uint8 lcdEnableK = 0x20;      // PK5
constexpr uint8 edgeBacklight = 0x40;      // PK6
constexpr uint16 buttonMap[3][3] = {
    {keyBitHard1, keyBitHard2, keyBitHard3},
    {keyBitPageUp, keyBitPageDown, 0},
    {keyBitPower, keyBitHard4, 0},
};
}

EmRegsVZVisor::EmRegsVZVisor(Board board) : board(board) {
    fSPISlaveADC = new EmSPISlaveADS784x(kChannelSet2);
    eeprom.fill(0xffff);
}

EmRegsVZVisor::~EmRegsVZVisor() { delete fSPISlaveADC; }

Bool EmRegsVZVisor::GetLCDScreenOn() {
    if (board == Board::prism) return EmHALHandler::GetLCDScreenOn();
    if (board == Board::edge || board == Board::duplo2)
        return (READ_REGISTER(portKData) & lcdEnableK) != 0;
    return (READ_REGISTER(portCData) & lcdEnable) != 0;
}

Bool EmRegsVZVisor::GetLCDBacklightOn() {
    if (board == Board::prism)
        return EmHALHandler::GetLCDScreenOn() && !(READ_REGISTER(portKData) & prismBrightness);
    if (board == Board::edge) return (READ_REGISTER(portKData) & edgeBacklight) != 0;
    return (READ_REGISTER(portGData) & backlightOff) == 0;
}

Bool EmRegsVZVisor::GetLCDHasFrame() {
    return board == Board::prism ? EmHALHandler::GetLCDHasFrame() : EmRegsVZ::GetLCDHasFrame();
}

bool EmRegsVZVisor::CopyLCDFrame(Frame& frame, bool fullRefresh) {
    return board == Board::prism ? EmHALHandler::CopyLCDFrame(frame, fullRefresh)
                                 : EmRegsVZ::CopyLCDFrame(frame, fullRefresh);
}

uint16 EmRegsVZVisor::GetLCD2bitMapping() {
    return board == Board::prism ? EmHALHandler::GetLCD2bitMapping() : EmRegsVZ::GetLCD2bitMapping();
}

uint16 EmRegsVZVisor::GetLEDState() {
    if (board != Board::edge) return kLEDOff;
    return (READ_REGISTER(portKDir) & ~READ_REGISTER(portKData) & edgeLedOff) ? kLEDGreen : kLEDOff;
}

Bool EmRegsVZVisor::GetLineDriverState(EmUARTDeviceType type) {
    if (!(READ_REGISTER(uControl) & hwrVZ328UControlUARTEnable)) return false;
    const bool irMode = (READ_REGISTER(uMisc) & hwrVZ328UMiscIRDAEn) != 0;
    if (type == kUARTIR) {
        if (board == Board::prism) {
            const uint8 output = READ_REGISTER(portKDir) & READ_REGISTER(portKSelect) & prismIrShutdown;
            return irMode && !(READ_REGISTER(portKData) & output);
        }
        const uint8 output = READ_REGISTER(portFDir) & READ_REGISTER(portFSelect) & irShutdown;
        return irMode && !(READ_REGISTER(portFData) & output);
    }
    return type == kUARTSerial && !usbAttached && !irMode;
}

EmUARTDeviceType EmRegsVZVisor::GetUARTDevice(int uartNum) {
    if (uartNum != 0) return kUARTNone;
    if (GetLineDriverState(kUARTIR)) return kUARTIR;
    return GetLineDriverState(kUARTSerial) ? kUARTSerial : kUARTNone;
}

Bool EmRegsVZVisor::GetVibrateOn() { return springboard && springboard->Vibrating(); }

void EmRegsVZVisor::Initialize() {
    EmRegsVZ::Initialize();
    fUART[0]->SetSerialBridge([this] { return springboard ? springboard->SerialBridge() : nullptr; });
}

void EmRegsVZVisor::BindSpringboard(EmRegsSpringboard& slot) {
    springboard = &slot;
    slot.onPinsChanging = [this] { oldSpringboardPins = GetPortInternalValue('D'); };
    slot.onPinsChanged = [this] { UpdateSpringboardPins(); };
    slot.selectSize = [this] {
        const uint16 cs = READ_REGISTER(csBSelect);
        return (cs & 1) ? 0x20000u << ((cs >> 1) & 7) : EmRegsSpringboard::MaxSelectSize;
    };
}

void EmRegsVZVisor::SetExpansionBusWait(EmBusWait wait) {
    if (springboard) springboard->SetBusWait(wait);
}

void EmRegsVZVisor::UpdateSpringboardPins() {
    const auto pins = GetPortInternalValue('D');
    const auto control = READ_REGISTER(intControl);
    auto pending = READ_REGISTER(intPendingHi);
    const auto set = [&](uint8 pin, uint16 irq, uint16 polarity, uint16 edge) {
        if (READ_REGISTER(portDSelect) & pin) return;
        const bool level = bool(pins & pin) == bool(control & polarity);
        if (control & edge) {
            if (level && ((pins ^ oldSpringboardPins) & pin)) pending |= irq;
        } else if (level) {
            pending |= irq;
        } else {
            pending &= ~irq;
        }
    };
    set(0x80, 0x08, 0x1000, 0x0100);
    set(0x20, 0x02, 0x4000, 0x0400);
    WRITE_REGISTER(intPendingHi, pending);
    UpdateInterrupts();
}

void EmRegsVZVisor::SetUsbCradle(bool attached) { usbAttached = attached; }

uint8 EmRegsVZVisor::GetPortInputValue(int port) {
    uint8 value = EmRegsVZ::GetPortInputValue(port);
    if (port == 'E') {
        // PG2 low selects the active-low model ID on PE0-2.
        if ((READ_REGISTER(portGDir) & READ_REGISTER(portGSelect) & powerFail) &&
            !(READ_REGISTER(portGData) & powerFail))
            value |= board == Board::duplo2 ? 7 : (~gSession->GetDevice().HardwareID() & 7);
        else if (usbAttached || !serialAttached)
            value |= serialDock;
        else
            value &= ~serialDock;
    }
    if (port == 'G') value |= powerFail;
    if (port == 'J') {
        if (board == Board::prism && eepromOutput) value |= eepromDataOut;
        // Duplo2 uses the VZ base strap and extends it with PJ0-1.
        if (board == Board::duplo2) value |= gSession->GetDevice().HardwareID() & 3;
    }
    return value;
}

uint8 EmRegsVZVisor::GetPortInternalValue(int port) {
    uint8 value = EmRegsVZ::GetPortInternalValue(port);
    if (port == 'D') {
        value |= dockIrq;
        if (springboard && springboard->Irq()) value &= ~slotIrq;
        else value |= slotIrq;
        // Duplo2 reports card insertion with PD7 high.
        if ((springboard && springboard->CardDetected()) == (board == Board::duplo2))
            value |= cardInstalledIrq;
        else
            value &= ~cardInstalledIrq;
        if (board == Board::edge && gBattery.ExternalPower()) value |= externalPower;
    }
    if (port == 'G') value |= powerFail;
    return value;
}

void EmRegsVZVisor::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = 3;
    *numCols = 3;
    memcpy(keyMap, buttonMap, sizeof(buttonMap));

    const uint8 activeK = READ_REGISTER(portKDir) & ~READ_REGISTER(portKData);
    if (board == Board::duplo2) {
        rows[0] = (activeK & 1) != 0;
        rows[1] = (activeK & 2) != 0;
        rows[2] = (activeK & 4) != 0;
        return;
    }

    const uint8 activeG = READ_REGISTER(portGDir) & ~READ_REGISTER(portGData);
    rows[0] = (activeG & keyRow0) != 0;
    rows[1] = (activeG & keyRow1) != 0;
    if (board == Board::edge || board == Board::prism)
        rows[2] = (activeK & edgePrismKeyRow2) != 0;
    else
        rows[2] = (READ_REGISTER(portDDir) & ~READ_REGISTER(portDData) & platinumKeyRow2) != 0;
}

EmSPISlave* EmRegsVZVisor::GetSPI2Slave() {
    return READ_REGISTER(portGData) & adcSelect ? nullptr : fSPISlaveADC;
}

void EmRegsVZVisor::Reset(Bool hardwareReset) {
    EmRegsVZ::Reset(hardwareReset);
    ResetEepromBus();
    eepromWritable = false;
}

void EmRegsVZVisor::ResetEepromBus() {
    eepromBits = eepromCommand = eepromAddress = eepromWord = 0;
    eepromOutput = true;
}

void EmRegsVZVisor::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    EmRegsVZ::PortDataChanged(port, oldValue, newValue);
    if (port == 'E' && springboard && ((oldValue ^ newValue) & 0x40))
        springboard->SetReset(!(newValue & 0x40));
    if (port != 'J' || board != Board::prism) return;
    if (!(newValue & eepromSelect)) ResetEepromBus();
    else if (!(oldValue & eepromClock) && (newValue & eepromClock))
        ClockEeprom((newValue & eepromDataIn) != 0);
}

void EmRegsVZVisor::ClockEeprom(bool bit) {
    constexpr unsigned commandBits = 9, wordBits = 16;
    const unsigned addressMask = eeprom.size() - 1;
    if (eepromBits < commandBits) {
        if (!eepromBits && !bit) return; // Ignore clocks until the start bit.
        eepromCommand = (eepromCommand << 1) | bit;
        if (++eepromBits != commandBits) return;

        eepromAddress = eepromCommand & addressMask;
        const unsigned opcode = (eepromCommand >> 6) & 3;
        const unsigned special = eepromAddress >> 4;
        if (opcode == 2) eepromOutput = false; // Read's dummy zero before the first data clock.
        if (opcode == 3 && eepromWritable) eeprom[eepromAddress] = 0xffff;
        if (opcode == 0) {
            if (special == 0 || special == 3) eepromWritable = special == 3;
            if (special == 2 && eepromWritable) eeprom.fill(0xffff);
        }
        return;
    }

    const unsigned opcode = (eepromCommand >> 6) & 3;
    const unsigned index = eepromBits - commandBits;
    if (opcode == 2) {
        eepromOutput = (eeprom[eepromAddress] >> (wordBits - 1 - index)) & 1;
        if (++eepromBits == commandBits + wordBits) {
            eepromAddress = (eepromAddress + 1) & addressMask;
            eepromBits = commandBits;
        }
    } else if (index < wordBits && (opcode == 1 || (opcode == 0 && eepromAddress >> 4 == 1))) {
        eepromWord = (eepromWord << 1) | bit;
        if (++eepromBits == commandBits + wordBits && eepromWritable) {
            if (opcode == 1) eeprom[eepromAddress] = eepromWord;
            else eeprom.fill(eepromWord);
        }
    }
}

void EmRegsVZVisor::Save(Savestate<ChunkType>& state) {
    EmRegsVZ::Save(state);
    SaveEeprom(state);
}

void EmRegsVZVisor::Save(SavestateProbe<ChunkType>& state) {
    EmRegsVZ::Save(state);
    SaveEeprom(state);
}

template <typename T>
void EmRegsVZVisor::SaveEeprom(T& state) {
    if (board != Board::prism) return;
    if (auto* chunk = state.GetChunk(ChunkType::prismEeprom)) {
        chunk->Put32(1);
        chunk->Put16(eepromCommand);
        chunk->Put16(eepromWord);
        chunk->Put8(eepromBits);
        chunk->Put8(eepromAddress);
        chunk->Put8(eepromOutput);
        chunk->Put8(eepromWritable);
        for (auto word : eeprom) chunk->Put16(word);
    }
}

void EmRegsVZVisor::Load(SavestateLoader<ChunkType>& state) {
    EmRegsVZ::Load(state);
    if (board != Board::prism) return;
    auto* chunk = state.GetChunk(ChunkType::prismEeprom);
    if (!chunk || chunk->Get32() != 1) {
        state.NotifyError();
        return;
    }
    eepromCommand = chunk->Get16();
    eepromWord = chunk->Get16();
    eepromBits = chunk->Get8();
    eepromAddress = chunk->Get8();
    const auto output = chunk->Get8(), writable = chunk->Get8();
    for (auto& word : eeprom) word = chunk->Get16();
    const bool read = ((eepromCommand >> 6) & 3) == 2;
    if (!chunk->IsAtEnd() || eepromAddress >= eeprom.size() || eepromCommand > 0x1ff ||
        eepromBits > (read ? 24u : 25u) || output > 1 || writable > 1) {
        state.NotifyError();
        return;
    }
    eepromOutput = output != 0;
    eepromWritable = writable != 0;
}
