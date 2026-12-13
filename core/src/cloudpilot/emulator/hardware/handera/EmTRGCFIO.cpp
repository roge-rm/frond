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

#include "EmTRGCFIO.h"

#include <cstring>

#include "EmCommon.h"
#include "savestate/Chunk.h"

//-------------------------------------------------------------------------
//  This file implements card I/O emulation by performing read and write
//  operations on a file on the PC.  Note that this file doesn't know
//  anything about ATA registers ... it's more of a state machine for
//  a continuous series of reads and writes
//
//  These functions will create a disk file on the PC ... if one doesn't
//  exist, it will create it in a formatted state.
//
//  The code should work even if the disk file is replaced by an image
//  from a real card ... there is no additional info stored with the card
//  however, the tuple info won't agree with the card
//---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
//		� EmCFIO::EmCFIO
// ---------------------------------------------------------------------------
EmCFIO::EmCFIO(void) {}

// ---------------------------------------------------------------------------
//		� EmCFIO::~EmCFIO
// ---------------------------------------------------------------------------
EmCFIO::~EmCFIO(void) {}

// ---------------------------------------------------------------------------
//		� EmCFIO::~EmCFIO
// ---------------------------------------------------------------------------
void EmCFIO::Reset(void) {
    State = {};
}

// ---------------------------------------------------------------------------
//		� EmCFIO::Initialize
// ---------------------------------------------------------------------------
void EmCFIO::Initialize() {
    DiskIO.Initialize(CF_DRIVE);
    Reset();
}

// ---------------------------------------------------------------------------
//		� EmCFIO::Dispose
// ---------------------------------------------------------------------------
void EmCFIO::Dispose(void) { DiskIO.Dispose(); }

bool EmCFIO::Load(Chunk& chunk) {
    DiskIOState state{};
    state.Lba = chunk.Get32();
    state.NumSectorsRequested = chunk.Get32();
    state.NumSectorsCompleted = chunk.Get32();
    chunk.GetBuffer(state.Sector.Bytes, sizeof(state.Sector.Bytes));
    const uint32 index = chunk.Get32();
    const uint32 status = chunk.Get32();
    state.Error = chunk.Get8();

    if (!chunk.IsAtEnd() || state.Lba > 0x100000fe || state.NumSectorsRequested > 256 ||
        state.NumSectorsCompleted > state.NumSectorsRequested || index > SECTOR_SIZE ||
        (index == SECTOR_SIZE && state.NumSectorsCompleted < state.NumSectorsRequested) ||
        status > DIO_ERROR)
        return false;

    state.SectorIndex = index;
    state.Status = static_cast<DiskIOStatus>(status);
    State = state;
    return true;
}

// ---------------------------------------------------------------------------
//		� EmCFIO::ReadSector
// ---------------------------------------------------------------------------
DiskIOStatus EmCFIO::ReadSector(void) {
    if ((DiskIO.ReadSector(State.Lba, (char *)State.Sector.Bytes)) != 0) return DIO_ERROR;

    return DIO_SUCCESS;
}

// ---------------------------------------------------------------------------
//		� EmCFIO::WriteSector
// ---------------------------------------------------------------------------
DiskIOStatus EmCFIO::WriteSector(void) {
    if ((DiskIO.WriteSector(State.Lba, (char *)State.Sector.Bytes)) != 0) return DIO_ERROR;

    return DIO_SUCCESS;
}

// ---------------------------------------------------------------------------
//		� EmCFIO::ReadNextDataByte
// ---------------------------------------------------------------------------
void EmCFIO::ReadNextDataByte(uint8 *val) {
    // this first statement will likely not be called except when someone's
    // dumping memory at our address range
    if (State.NumSectorsCompleted >= State.NumSectorsRequested)
        *val = 0;
    else {
        *val = State.Sector.Bytes[State.SectorIndex++];
        if (State.SectorIndex >= SECTOR_SIZE) {
            if (++State.NumSectorsCompleted < State.NumSectorsRequested) {
                State.Lba++;
                State.SectorIndex = 0;
                State.Status = ReadSector();
            }
        }
    }
    if (State.Status != DIO_SUCCESS) State.Error = IDE_ERR_01_GENERAL_ERROR;
}

// ---------------------------------------------------------------------------
//		� EmCFIO::WriteNextDataByte
// ---------------------------------------------------------------------------
void EmCFIO::WriteNextDataByte(uint8 val) {
    State.Status = DIO_SUCCESS;
    if (State.NumSectorsCompleted < State.NumSectorsRequested && State.SectorIndex < SECTOR_SIZE) {
        State.Sector.Bytes[State.SectorIndex++] = val;
        if (State.SectorIndex >= SECTOR_SIZE) {
            if (WriteSector() == DIO_ERROR) {
                State.Status = DIO_ERROR;
                State.NumSectorsRequested = State.NumSectorsCompleted;
            } else if (++State.NumSectorsCompleted < State.NumSectorsRequested) {
                State.Status = DIO_SUCCESS;
                State.Lba++;
                State.SectorIndex = 0;
            }
        }
    }
    if (State.Status != DIO_SUCCESS) State.Error = IDE_ERR_01_GENERAL_ERROR;
}

// ---------------------------------------------------------------------------
//		� EmCFIO::GetSectorCount
// ---------------------------------------------------------------------------
uint32 EmCFIO::GetSectorCount(void) { return State.NumSectorsCompleted; }

// ---------------------------------------------------------------------------
//		� EmCFIO::StartDriveID
// ---------------------------------------------------------------------------
void EmCFIO::StartDriveID(void) {
    std::memset(State.Sector.Bytes, 0, sizeof(State.Sector.Bytes));
    const uint32 sectors = DiskIO.SectorCount();
    if (sectors) {
        auto word = [this](unsigned index, uint16 value) {
            State.Sector.Bytes[2 * index] = uint8(value);
            State.Sector.Bytes[2 * index + 1] = uint8(value >> 8);
        };
        word(0, 0x848a);
        word(1, sectors / (16 * 32));
        word(3, 16);
        word(6, 32);
        word(49, 1u << 9);
        word(53, 1);
        word(60, uint16(sectors));
        word(61, uint16(sectors >> 16));
    }
    State.NumSectorsRequested = 1;
    State.NumSectorsCompleted = 0;
    State.SectorIndex = 0;
    State.Status = DIO_SUCCESS;
    State.Error = 0;
}

// ---------------------------------------------------------------------------
//		� EmCFIO::StartRead
// ---------------------------------------------------------------------------
void EmCFIO::StartRead(DiskIOParams *params) {
    State.Lba = params->Lba;
    State.NumSectorsRequested = params->SectorCnt;
    State.NumSectorsCompleted = 0;
    State.SectorIndex = 0;
    State.Error = 0;
    State.Status = ReadSector();
}

// ---------------------------------------------------------------------------
//		� EmCFIO::StartWrite
// ---------------------------------------------------------------------------
void EmCFIO::StartWrite(DiskIOParams *params) {
    State.Lba = params->Lba;
    State.NumSectorsRequested = params->SectorCnt;
    State.NumSectorsCompleted = 0;
    State.SectorIndex = 0;
    State.Status = DIO_SUCCESS;
    State.Error = 0;
}

// ---------------------------------------------------------------------------
//		� EmCFIO::GetStatus
// ---------------------------------------------------------------------------
void EmCFIO::GetStatus(DiskIOStatus *status, DiskDataStatus *dataStatus) {
    *status = State.Status;
    if (State.NumSectorsCompleted == State.NumSectorsRequested)
        *dataStatus = DIO_DATA_COMPLETE;
    else
        *dataStatus = DIO_MORE_DATA;
}

// ---------------------------------------------------------------------------
//		� EmCFIO::GetError
// ---------------------------------------------------------------------------
DiskIOError EmCFIO::GetError(void) {
    if (State.Status == DIO_SUCCESS)
        return (0);
    else
        // at this point, all errors are pretty much the same ... we can't
        // create our emulation file ... we probably will need to include
        // some more refined error codes at some point
        return (State.Error);
}

void EmCFIO::SetError(DiskIOError error) {
    State.Status = DIO_ERROR;
    State.Error = error;
}

void EmCFIO::ClearError(void) {
    State.Status = DIO_SUCCESS;
    State.Error = 0;
}
