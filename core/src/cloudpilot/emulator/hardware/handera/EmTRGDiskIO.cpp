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

#include "EmTRGDiskIO.h"

#include <cstring>

#include "CardImage.h"
#include "ExternalStorage.h"

#include "EmCommon.h"

/************************************************************************
 * This class handles the generic low level disk access.
 ************************************************************************/
#include <stdio.h>

#include "EmCommon.h"
#include "EmTRGDiskIO.h"

#define SECTOR_SIZE 512

EmTRGDiskIO::EmTRGDiskIO() {}

EmTRGDiskIO::~EmTRGDiskIO() {}

void EmTRGDiskIO::Initialize(int driveNo) {}

void EmTRGDiskIO::Dispose(void) {}

namespace {
CardImage* mountedCompactFlash() {
    for (const auto slot : {EmHAL::Slot::sdcard, EmHAL::Slot::sdcard2}) {
        auto* card = gExternalStorage.GetImageInSlot(slot);
        if (card && card->GetProtocol() == CardImage::Protocol::pcCard) return card;
    }
    return nullptr;
}
}

uint32 EmTRGDiskIO::SectorCount() const {
    const auto* card = mountedCompactFlash();
    return card ? card->BlocksTotal() : 0;
}

int EmTRGDiskIO::ReadSector(uint32 sectorNum, void* buffer) {
    auto* card = mountedCompactFlash();
    if (!card) {
        memset(buffer, 0, SECTOR_SIZE);
        return 0;
    }
    return card->Read(static_cast<uint8*>(buffer), sectorNum) == 1 ? 0 : 1;
}

int EmTRGDiskIO::WriteSector(uint32 sectorNum, void* buffer) {
    auto* card = mountedCompactFlash();
    return !card || card->Write(static_cast<const uint8*>(buffer), sectorNum) == 1 ? 0 : 1;
}
