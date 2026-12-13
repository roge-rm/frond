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

#include "EmMobitexLink.h"
#include "EmRegsEZPalmV.h"
#include "EmRegsPrv.h"
#include "EmSPISlaveADS784x.h"

// Both EZ boards use PD5 for the active-low antenna switch and IRQ2.
template <typename Board>
class EmPalmVIIEZAntenna : public Board {
   public:
    explicit EmPalmVIIEZAntenna(EmMobitexLink::Board radio) : mobitex(radio) {}

    EmMobitexLink& GetMobitexLink() { return mobitex; }

    uint8 GetPortInputValue(int port) override {
        const uint8 value = Board::GetPortInputValue(port);
        return port == 'D' && mobitex.HasByte() ? value | 0x40 : value;
    }

    uint8 GetPortInternalValue(int port) override {
        uint8 value = Board::GetPortInternalValue(port);
        if (port != 'D') return value;
        if (mobitex.HasByte()) value |= 0x40;
        return this->fKeyBits & keyBitAntenna ? value & ~0x20 : value | 0x20;
    }

    void Reset(Bool hardwareReset) override {
        const uint16 antenna = this->fKeyBits & keyBitAntenna;
        Board::Reset(hardwareReset);
        mobitex.Reset();
        this->fKeyBits |= antenna;
    }

    void Save(Savestate<ChunkType>& savestate) override {
        Board::Save(savestate);
        mobitex.Save(savestate);
    }

    void Save(SavestateProbe<ChunkType>& savestate) override {
        Board::Save(savestate);
        mobitex.Save(savestate);
    }

    void Load(SavestateLoader<ChunkType>& loader) override {
        Board::Load(loader);
        mobitex.Load(loader);
    }

    void CycleSlowly(Bool sleeping) override {
        Board::CycleSlowly(sleeping);
        mobitex.CycleSlowly((this->fKeyBits & keyBitAntenna) != 0);
        const bool asserted = mobitex.HasByte() &&
                              !(_get_reg(&this->f68EZ328Regs.portDSelect) & 0x40);
        if (!mobitex.SetInterruptLine(asserted)) return;

        const uint16 control = _get_reg(&this->f68EZ328Regs.intControl);
        const uint16 pending = _get_reg(&this->f68EZ328Regs.intPendingHi);
        constexpr uint16 irq = hwrEZ328IntHiIRQ3;
        if (asserted == bool(control & hwrEZ328IntCtlPol3))
            _put_reg(&this->f68EZ328Regs.intPendingHi, pending | irq);
        else if (!(control & hwrEZ328IntCtlEdge3))
            _put_reg(&this->f68EZ328Regs.intPendingHi, pending & ~irq);
        this->UpdateInterrupts();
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

   protected:
    EmSPISlave* GetSPISlave() override {
        if (mobitex.Ready()) return &mobitex;
        auto* adc = static_cast<EmSPISlaveADS784x*>(Board::GetSPISlave());
        if (adc) {
            // The stock radio battery read switches the AUX input from the dock to the NiCd pack.
            // 3288 counts is 5.3 V at the VIIx ROM's 6602 mV full-scale calibration.
            adc->SetDockLevel(mobitex.NiCdSense() ? 3288 : 0);
        }
        return adc;
    }

   private:
    EmMobitexLink mobitex;
};

class EmRegsEZPalmVII : public EmRegsEZPalmV {
   public:
    virtual Bool GetLineDriverState(EmUARTDeviceType type);
};

#endif /* EmRegsEZPalmVII_h */
