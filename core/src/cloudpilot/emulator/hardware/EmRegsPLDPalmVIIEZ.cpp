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

#include "EmRegsPLDPalmVIIEZ.h"

#include "EmCommon.h"
#include "EmHAL.h"
#include "EmMobitexLink.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

#define NON_PORTABLE
#include "EZSumo/IncsPrv/HardwareEZ.h"  // hwrJerryPldBase, hwrJerryPld232Enable
#undef NON_PORTABLE

// Given a register (specified by its field name), return its address
// in emulated space.

#define db_addressof(reg) (this->GetAddressStart() + fRegs.offsetof_##reg())

// Macro to help the installation of handlers for a register.

#define INSTALL_HANDLER(read, write, reg)                                          \
    this->SetHandler((ReadFunction)&EmRegsPLDPalmVIIEZ::read,                      \
                     (WriteFunction)&EmRegsPLDPalmVIIEZ::write, db_addressof(reg), \
                     fRegs.reg.GetSize())

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::EmRegsPLDPalmVIIEZ
// ---------------------------------------------------------------------------

EmRegsPLDPalmVIIEZ::EmRegsPLDPalmVIIEZ(EmMobitexLink& mobitex) : mobitex(mobitex) {}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::~EmRegsPLDPalmVIIEZ
// ---------------------------------------------------------------------------

EmRegsPLDPalmVIIEZ::~EmRegsPLDPalmVIIEZ(void) {}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::Initialize
// ---------------------------------------------------------------------------

void EmRegsPLDPalmVIIEZ::Initialize(void) { EmRegs::Initialize(); }

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::Reset
// ---------------------------------------------------------------------------

void EmRegsPLDPalmVIIEZ::Reset(Bool hardwareReset) {
    EmRegs::Reset(hardwareReset);

    if (hardwareReset) {
        memset(fRegs.GetPtr(), 0, fRegs.GetSize());
    }
}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::Dispose
// ---------------------------------------------------------------------------

void EmRegsPLDPalmVIIEZ::Dispose(void) { EmRegs::Dispose(); }

template <typename State>
void EmRegsPLDPalmVIIEZ::SavePld(State& savestate) {
    auto* chunk = savestate.GetChunk(ChunkType::regsPalmVIIEZPld);
    if (!chunk) return;
    chunk->Put32(1);
    chunk->PutBuffer(fRegs.GetPtr(), fRegs.GetSize());
}

void EmRegsPLDPalmVIIEZ::Save(Savestate<ChunkType>& savestate) { SavePld(savestate); }
void EmRegsPLDPalmVIIEZ::Save(SavestateProbe<ChunkType>& savestate) { SavePld(savestate); }

void EmRegsPLDPalmVIIEZ::Load(SavestateLoader<ChunkType>& loader) {
    if (!loader.HasChunk(ChunkType::regsPalmVIIEZPld)) {
        memset(fRegs.GetPtr(), 0, fRegs.GetSize());
        return;
    }
    auto* chunk = loader.GetChunk(ChunkType::regsPalmVIIEZPld);
    if (!chunk || chunk->Get32() != 1) {
        loader.NotifyError();
        return;
    }
    chunk->GetBuffer(fRegs.GetPtr(), fRegs.GetSize());
    if (!chunk->IsAtEnd()) loader.NotifyError();
}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::GetLineDriverState
// ---------------------------------------------------------------------------

Bool EmRegsPLDPalmVIIEZ::GetLineDriverState(EmUARTDeviceType type) {
    if (type != kUARTSerial) return EmHALHandler::GetLineDriverState(type);
    return (fRegs.rs232Shdn & hwrJerryPld232Enable) != 0;
}

EmUARTDeviceType EmRegsPLDPalmVIIEZ::GetUARTDevice(int uartNum) {
    if (GetLineDriverState(kUARTSerial)) return kUARTSerial;
    return EmHALHandler::GetUARTDevice(uartNum);
}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::SetSubBankHandlers
// ---------------------------------------------------------------------------

void EmRegsPLDPalmVIIEZ::SetSubBankHandlers(void) {
    // Install base handlers.

    EmRegs::SetSubBankHandlers();

    // Now add standard/specialized handers for the defined registers.

    INSTALL_HANDLER(StdReadBE, mobitexWrite, dspOn);
    INSTALL_HANDLER(StdReadBE, StdWriteBE, chargeOn);
    INSTALL_HANDLER(StdReadBE, StdWriteBE, refOn);
    INSTALL_HANDLER(StdReadBE, mobitexWrite, pipaBiasEnable);
    INSTALL_HANDLER(StdReadBE, mobitexWrite, dspReset);
    INSTALL_HANDLER(StdReadBE, mobitexWrite, ezToDsl);
    INSTALL_HANDLER(StdReadBE, rs232ShdnWrite, rs232Shdn);
    INSTALL_HANDLER(StdReadBE, StdWriteBE, spareOut);
    INSTALL_HANDLER(mobitexReadyRead, StdWriteBE, dTo3Sln);
    INSTALL_HANDLER(iXtrnl2Read, StdWriteBE, iXtrnl2);
}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::GetRealAddress
// ---------------------------------------------------------------------------

uint8* EmRegsPLDPalmVIIEZ::GetRealAddress(emuptr address) {
    return (uint8*)fRegs.GetPtr() + address - this->GetAddressStart();
}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::GetAddressStart
// ---------------------------------------------------------------------------

emuptr EmRegsPLDPalmVIIEZ::GetAddressStart(void) { return hwrJerryPldBase; }

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::GetAddressRange
// ---------------------------------------------------------------------------

uint32 EmRegsPLDPalmVIIEZ::GetAddressRange(void) { return fRegs.GetSize(); }

void EmRegsPLDPalmVIIEZ::mobitexWrite(emuptr address, int size, uint32 value) {
    StdWriteBE(address, size, value);

    if (address == db_addressof(dspOn))
        mobitex.SetPower((fRegs.dspOn & 0x80) != 0);
    else if (address == db_addressof(dspReset))
        mobitex.SetReset((fRegs.dspReset & 0x80) != 0);
    else if (address == db_addressof(ezToDsl))
        mobitex.SetRequest((fRegs.ezToDsl & 0x80) != 0);
    else if (address == db_addressof(pipaBiasEnable))
        mobitex.SetNiCdSense((fRegs.pipaBiasEnable & 0x80) != 0);
}

uint32 EmRegsPLDPalmVIIEZ::mobitexReadyRead(emuptr address, int size) {
    uint32 value = StdReadBE(address, size);
    if (size >= 2 || (address & 1)) {
        value &= ~0x80;
        if (mobitex.ReadyPin()) value |= 0x80;
    }
    return value;
}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::rs232ShdnWrite
// ---------------------------------------------------------------------------

void EmRegsPLDPalmVIIEZ::rs232ShdnWrite(emuptr address, int size, uint32 value) {
    // Take a snapshot of the line driver states.

    Bool driverStates[kUARTEnd];
    EmHAL::GetLineDriverStates(driverStates);

    StdWriteBE(address, size, value);

    // Respond to any changes in the line driver states.

    EmHAL::CompareLineDriverStates(driverStates);
}

// ---------------------------------------------------------------------------
//		� EmRegsPLDPalmVIIEZ::iXtrnl2Read
// ---------------------------------------------------------------------------

uint32 EmRegsPLDPalmVIIEZ::iXtrnl2Read(emuptr address, int size) {
    uint32 result = StdReadBE(address, size);

    // Ensure that bit 0x0080 is set.  If it's clear, HotSync
    // will sync via the modem instead of the serial port.

    result |= 0x0080;

    return result;
}
