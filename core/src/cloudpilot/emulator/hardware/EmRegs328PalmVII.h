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

#include "EmRegs328PalmPilot.h"
#include "EmRegsPrv.h"

// The antenna's maintained switch is active low on PM4 and IRQ2.
class EmRegs328PalmVII : public EmRegs328PalmPilot {
   public:
    uint8 GetPortInputValue(int port) override {
        const uint8 value = EmRegs328PalmPilot::GetPortInputValue(port);
        if (port != 'M') return value;
        return value | (GetPortInternalValue(port) & 0x10);
    }

    uint8 GetPortInternalValue(int port) override {
        const uint8 value = EmRegs328PalmPilot::GetPortInternalValue(port);
        return port == 'M' && !(fKeyBits & keyBitAntenna) ? value | 0x10 : value;
    }

    void Reset(Bool hardwareReset) override {
        const uint16 antenna = fKeyBits & keyBitAntenna;
        EmRegs328PalmPilot::Reset(hardwareReset);
        fKeyBits |= antenna;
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
};

#endif
