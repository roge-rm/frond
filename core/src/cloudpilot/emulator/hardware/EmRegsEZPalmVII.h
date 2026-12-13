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

#ifndef EmRegsEZPalmVII_h
#define EmRegsEZPalmVII_h

#include "EmRegsEZPalmV.h"
#include "EmRegsPrv.h"

// Both EZ boards use PD5 for the active-low antenna switch and IRQ2.
template <typename Board>
class EmPalmVIIEZAntenna : public Board {
   public:
    uint8 GetPortInternalValue(int port) override {
        const uint8 value = Board::GetPortInternalValue(port);
        if (port != 'D') return value;
        return this->fKeyBits & keyBitAntenna ? value & ~0x20 : value | 0x20;
    }

    void Reset(Bool hardwareReset) override {
        const uint16 antenna = this->fKeyBits & keyBitAntenna;
        Board::Reset(hardwareReset);
        this->fKeyBits |= antenna;
    }

    void DispatchButtonEvent(ButtonEvent event) override {
        if (event.GetButton() != ButtonEvent::Button::antenna) {
            Board::DispatchButtonEvent(event);
            return;
        }
        if (event.GetType() != ButtonEvent::Type::press) return;

        this->fKeyBits ^= keyBitAntenna;
        if (_get_reg(&this->f68EZ328Regs.portDSelect) & 0x20) return;
        const bool high = !(this->fKeyBits & keyBitAntenna);
        const uint16 control = _get_reg(&this->f68EZ328Regs.intControl);
        const uint16 pending = _get_reg(&this->f68EZ328Regs.intPendingHi);
        constexpr uint16 irq = hwrEZ328IntHiIRQ2;
        if (high == bool(control & hwrEZ328IntCtlPol2))
            _put_reg(&this->f68EZ328Regs.intPendingHi, pending | irq);
        else if (!(control & hwrEZ328IntCtlEdge2))
            _put_reg(&this->f68EZ328Regs.intPendingHi, pending & ~irq);
        this->UpdateInterrupts();
    }
};

class EmRegsEZPalmVII : public EmRegsEZPalmV {
   public:
    virtual Bool GetLineDriverState(EmUARTDeviceType type);
};

#endif /* EmRegsEZPalmVII_h */
