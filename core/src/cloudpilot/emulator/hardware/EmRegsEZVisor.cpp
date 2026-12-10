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

#include "EmRegsEZVisor.h"

#include "EmRegsSpringboard.h"

#include "EmCommon.h"
#include "EmRegsEZPrv.h"
#include "EmSession.h"
#include "EmSPISlaveADS784x.h"

namespace {
constexpr uint8 lcdEnable = 0x80;       // PC7
constexpr uint8 cardInstalledIrq = 0x80; // PD7
constexpr uint8 dockIrq = 0x10;         // PD4
constexpr uint8 usbIrq = 0x40;          // PD6
constexpr uint8 keyRow2 = 0x08;        // PD3
constexpr uint8 modelId = 0x07;        // PE0-2
constexpr uint8 irShutdown = 0x04;       // PF2
constexpr uint8 serialDock = 0x80;     // PE7
constexpr uint8 backlightOff = 0x01;   // PG0
constexpr uint8 powerFail = 0x04;      // PG2
constexpr uint8 keyRow0 = 0x08;        // PG3
constexpr uint8 keyRow1 = 0x10;        // PG4
constexpr uint8 adcSelect = 0x20;      // PG5
constexpr uint16 buttonMap[3][3] = {
    {keyBitHard1, keyBitHard2, keyBitHard3},
    {keyBitPageUp, keyBitPageDown, 0},
    {keyBitPower, keyBitHard4, 0},
};
}

EmRegsEZVisor::EmRegsEZVisor() {
    fSPISlaveADC = new EmSPISlaveADS784x(kChannelUnused, kChannelPenY, kChannelBattery7843,
        kChannelUnused, kChannelUnused, kChannelPenX, kChannelDockSerial, kChannelUnused);
}

EmRegsEZVisor::~EmRegsEZVisor() { delete fSPISlaveADC; }

Bool EmRegsEZVisor::GetLCDScreenOn() { return (READ_REGISTER(portCData) & lcdEnable) != 0; }

Bool EmRegsEZVisor::GetLCDBacklightOn() { return (READ_REGISTER(portGData) & backlightOff) == 0; }

Bool EmRegsEZVisor::GetLineDriverState(EmUARTDeviceType type) {
    if (!(READ_REGISTER(uControl) & hwrEZ328UControlUARTEnable)) return false;
    const bool irMode = (READ_REGISTER(uMisc) & hwrEZ328UMiscIRDAEn) != 0;
    if (type == kUARTIR) {
        const uint8 output = READ_REGISTER(portFDir) & READ_REGISTER(portFSelect) & irShutdown;
        return irMode && !(READ_REGISTER(portFData) & output);
    }
    return type == kUARTSerial && !usbAttached && !irMode;
}

Bool EmRegsEZVisor::GetVibrateOn() { return springboard && springboard->Vibrating(); }

void EmRegsEZVisor::Initialize() {
    EmRegsEZ::Initialize();
    fUART->SetSerialBridge([this] { return springboard ? springboard->SerialBridge() : nullptr; });
}

void EmRegsEZVisor::BindSpringboard(EmRegsSpringboard& slot) {
    springboard = &slot;
    slot.onPinsChanging = [this] { oldSpringboardPins = GetPortInternalValue('D'); };
    slot.onPinsChanged = [this] { UpdateSpringboardPins(); };
    slot.selectSize = [this] {
        const uint16 cs = READ_REGISTER(csBSelect);
        return (cs & 1) ? 0x20000u << ((cs >> 1) & 7) : EmRegsSpringboard::MaxSelectSize;
    };
}

void EmRegsEZVisor::SetExpansionBusWait(EmBusWait wait) {
    if (springboard) springboard->SetBusWait(wait);
}

void EmRegsEZVisor::UpdateSpringboardPins() {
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

void EmRegsEZVisor::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    EmRegsEZ::PortDataChanged(port, oldValue, newValue);
    if (port == 'E' && springboard && ((oldValue ^ newValue) & 0x40))
        springboard->SetReset(!(newValue & 0x40));
}

void EmRegsEZVisor::SetUsbCradle(bool attached) { usbAttached = attached; }

void EmRegsEZVisor::SetUsbIrq3Line(bool asserted) {
    const uint8 oldPins = GetPortInputValue('D');
    usbIrqAsserted = asserted;
    UpdateIRQ3(oldPins);
}

uint8 EmRegsEZVisor::GetPortInputValue(int port) {
    uint8 value = EmRegsEZ::GetPortInputValue(port);
    if (port == 'E') {
        // Driving PG2 low selects the active-low model ID on PE0-2.
        if ((READ_REGISTER(portGDir) & READ_REGISTER(portGSelect) & powerFail) &&
            !(READ_REGISTER(portGData) & powerFail))
            value |= ~gSession->GetDevice().HardwareID() & modelId;
        else if (usbAttached || !serialAttached)
            value |= serialDock;
        else
            value &= ~serialDock;
    }
    if (port == 'G') value |= powerFail;
    return value;
}

uint8 EmRegsEZVisor::GetPortInternalValue(int port) {
    uint8 value = EmRegsEZ::GetPortInternalValue(port);
    if (port == 'D') {
        value |= dockIrq;
        if (springboard && springboard->CardDetected()) value &= ~cardInstalledIrq;
        else value |= cardInstalledIrq;
        if (springboard && springboard->Irq()) value &= ~0x20;
        else value |= 0x20;
        if (usbIrqAsserted) value &= ~usbIrq;
        else value |= usbIrq;
    }
    if (port == 'G') value |= powerFail;
    return value;
}

void EmRegsEZVisor::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = 3;
    *numCols = 3;
    memcpy(keyMap, buttonMap, sizeof(buttonMap));

    const uint8 activeG = READ_REGISTER(portGDir) & ~READ_REGISTER(portGData);
    rows[0] = (activeG & keyRow0) != 0;
    rows[1] = (activeG & keyRow1) != 0;
    rows[2] = (READ_REGISTER(portDDir) & ~READ_REGISTER(portDData) & keyRow2) != 0;
}

EmSPISlave* EmRegsEZVisor::GetSPISlave() {
    return READ_REGISTER(portGData) & adcSelect ? nullptr : fSPISlaveADC;
}
