/* -*- mode: C++; tab-width: 4 -*- */
/* ===================================================================== *\
        Copyright (c) 1998-2001 Palm, Inc. or its subsidiaries.
        All rights reserved.

        This file is part of the Palm OS Emulator.

        This program is free software; you can redistribute it and/or modify
        it under the terms of the GNU General Public License as published by
        the Free Software Foundation; either version 2 of the License, or
        (at your option) any later version.
\* ===================================================================== */

#include "EmBankROM.h"

#include <algorithm>
#include <memory>

#include "Am29Lv160.h"
#include "Byteswapping.h"  // ByteswapWords
#include "EmCPU68K.h"      // gCPU68K
#include "EmCommon.h"
#include "EmHAL.h"          // EmHAL
#include "EmMemory.h"       // Memory::InitializeBanks, EmMem_memset
#include "EmPalmStructs.h"  // EmProxyCardHeaderType
#include "EmSession.h"      // GetDevice, ScheduleDeferredError
#include "Miscellaneous.h"  // StWordSwapper, NextPowerOf2
#include "Platform.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"
#include "web/SpinPki.h"
#include "web/WebService.h"

// Private function declarations

class Card {
   public:
    static Bool CheckCardHeader(const EmProxyCardHeaderType& cardHdr);
    static Bool CheckChecksum(const void* p, uint32 romLength);
    static Bool Supports328(const EmAliasCardHeaderType<LAS>& cardHdr);
    static Bool SupportsEZ(const EmAliasCardHeaderType<LAS>& cardHdr);
    static Bool SupportsVZ(const EmAliasCardHeaderType<LAS>& cardHdr);
    static Bool SupportsSZ(const EmAliasCardHeaderType<LAS>& cardHdr);
};

// static member initialization

emuptr EmBankROM::gROMMemoryStart = kDefaultROMMemoryStart;

// ===========================================================================
//		� ROM Bank Accessors
// ===========================================================================
// These functions provide fetch and store access to the emulator's read only
// memory.

static EmAddressBank gROMAddressBank = {
    EmBankROM::GetLong,        EmBankROM::GetWord,      EmBankROM::GetByte,
    EmBankROM::SetLong,        EmBankROM::SetWord,      EmBankROM::SetByte,
    EmBankROM::GetRealAddress, EmBankROM::ValidAddress, nullptr,
    EmBankROM::AddOpcodeCycles};

static uint32 gROMBank_Size;
static uint32 gManagedROMSize;
static uint32 gROMImage_Size;
static uint32 gROMBank_Mask;
static uint8* gROM_Memory;
static std::unique_ptr<uint8[]> gFlashOriginal;
static Am29Lv160 gFlash;
static Mbm29Dl323 gI705Flash;
static uint32 gResetTableOffset;

template <typename Operation>
static decltype(auto) WithFlash(Operation operation) {
    if (gROMBank_Size == Mbm29Dl323::kSize) return operation(gI705Flash);
    return operation(gFlash);
}

static void WriteSyntheticMobitexCalibration(uint8* data) {
    // Stock VII EZ fallback calibration for DSP 2.1, with a synthetic radio serial number.
    constexpr uint16 defaults[] = {
        0xf400, 0, 0x0c00, 1000, 0, 0xfc18, 0xec78, 0, 5000, 96, 133, 174,
        20883, 23573, 26800, 43, 37, 33, 1280, 5632, 18, 133, 37, 23573, 0,
        0x5f59, 0x524c, 0x3c2f, 1090, 978, 867, 785, 572, 422, 3000, 1,
        1000, 0, 14, 0, 0x0e20, 0, 140, 0xffe2, 0, 0, 0x0b04, 1,
    };
    static_assert(2 * std::size(defaults) == 96);
    for (size_t i = 0; i < std::size(defaults); ++i) {
        data[2 * i] = defaults[i] >> 8;
        data[2 * i + 1] = defaults[i];
    }
}

static void SeedMobitexFlash(uint8* image, size_t size, uint32 offset, uint32 capacity,
                             bool legacy, bool seedCalibration) {
    const bool largeFlash = gROMBank_Size == Mbm29Dl323::kSize;
    offset &= gROMBank_Size - 1;
    const uint8 header[] = {uint8(largeFlash ? 4 : 1), uint8(largeFlash ? 0x53 : 0x49), 1, 1};
    constexpr uint8 radio[] = {
        'r', 'd', 'i', 'o', 0, 3, 0xff, 0xfe, 0, 18,
        0, 0, 0, 32, 0, 0, 0, 47,
        0, 0, 0x02, 0x0f,              // MAN for Frond's 10.0.2.15 guest.
        0, 1, 0x8a, 0xa0, 0xb4, 0x33,
    };
    constexpr uint8 earlyRadio[] = {
        'r', 'a', 'm', '_', 0, 1, 0xff, 0xfe, 0, 28,
        0, 0xff, 0, 0, 0, 32, 0, 0, 0, 47,
        0, 0, 0x02, 0x0f,
        0, 1, 0x8a, 0xa0, 0xb4, 0x33,
        0, 133, 0, 37, 0x5c, 0x15, 0, 0,
    };
    constexpr uint8 account[] = {
        'i', 'n', 'e', 't', 'U', 'N', 0xff, 0xfe, 0, 6, 'F', 'r', 'o', 'n', 'd', 0,
    };
    constexpr uint8 calibration[] = {'r', 'd', 'i', 'o', 0, 1, 0xff, 0xfe, 0, 96};
    constexpr uint8 serviceProvider[] = {
        's', 'o', 'f', 'p', 'S', 'P', 0xff, 0xfe, 0, 8,
        0, 0, 0, 0, 0, 0, 0, 1,  // Synthetic i705 Palm.Net user ID.
    };
    const auto* subscriber = legacy ? earlyRadio : radio;
    const size_t subscriberSize = legacy ? sizeof(earlyRadio) : sizeof(radio);
    const size_t manOffset = legacy ? 10 : 8;
    if (capacity < sizeof(header) + subscriberSize + sizeof(account) ||
        offset > size || capacity > size - offset) return;

    auto* begin = image + offset;
    auto* end = begin + capacity;
    const auto erased = [](const uint8* first, const uint8* last) {
        return std::all_of(first, last, [](uint8 value) { return value == 0xff; });
    };
    if (erased(begin, end))
        std::memcpy(begin, header, sizeof(header));
    else if (std::memcmp(begin, header, sizeof(header)) != 0)
        return;

    // FlashParms uses the last record matching each creator and ID.
    const uint8* identity = nullptr;
    bool hasAccount = false;
    bool hasCalibration = false;
    bool hasServiceRecord = false;
    auto* record = begin + sizeof(header);
    while (end - record >= 10) {
        if (erased(record, record + 6)) break;
        const size_t length = (size_t(record[8]) << 8) | record[9];
        const size_t padded = (length + 1) & ~size_t(1);
        if (padded > size_t(end - record) - 10) return;
        const bool live = (record[7] & 3) == 2;
        if (std::memcmp(record, subscriber, 6) == 0)
            identity = length == subscriberSize - 10 && live ? record + 10 : nullptr;
        if (std::memcmp(record, account, 6) == 0)
            hasAccount = live && length > 1 && record[10] != 0;
        if (std::memcmp(record, calibration, 6) == 0)
            hasCalibration = live && length == 96;
        if (std::memcmp(record, serviceProvider, 6) == 0) hasServiceRecord = true;
        record += 10 + padded;
    }

    bool needsSubscriber = true;
    if (identity) {
        const auto* bytes = identity + manOffset;
        const uint32 man = uint32(bytes[0]) << 24 | uint32(bytes[1]) << 16 |
                           uint32(bytes[2]) << 8 | bytes[3];
        needsSubscriber = man <= 47 || man > 0xffffff;
    }

    const bool needsAccount = needsSubscriber && !hasAccount;
    const bool needsCalibration = seedCalibration && !hasCalibration;
    const bool needsService = largeFlash && !hasServiceRecord;
    const size_t required = (needsSubscriber ? subscriberSize : 0) +
                            (needsAccount ? sizeof(account) : 0) +
                            (needsCalibration ? sizeof(calibration) + 96 : 0) +
                            (needsService ? sizeof(serviceProvider) : 0);
    if (size_t(end - record) < required || !erased(record, record + required)) return;

    if (needsSubscriber) {
        std::memcpy(record, subscriber, subscriberSize);
        record += subscriberSize;
    }
    if (needsAccount) {
        std::memcpy(record, account, sizeof(account));
        record += sizeof(account);
    }
    if (needsCalibration) {
        std::memcpy(record, calibration, sizeof(calibration));
        WriteSyntheticMobitexCalibration(record + sizeof(calibration));
        record += sizeof(calibration) + 96;
    }
    if (needsService) std::memcpy(record, serviceProvider, sizeof(serviceProvider));
}

static void SeedLegacyMobitexCalibration(uint8* image, size_t size, uint32 offset) {
    offset &= gROMBank_Size - 1;
    constexpr uint8 header[] = {
        // The ROM only scans the factory token table when it begins with a serial number.
        's', 'n', 'u', 'm', 0, 12, 'F', 'R', 'O', 'N', 'D', '0', '0', '0', '0', '0', '1', 0,
        'm', 'b', 't', 'x', 0, 96,
    };
    constexpr size_t tokenLength = sizeof(header) + 96;
    if (offset > size || size - offset < tokenLength + 4) return;
    auto* token = image + offset;
    if (!std::all_of(token, token + tokenLength + 4, [](uint8 b) { return b == 0xff; })) return;

    std::memcpy(token, header, sizeof(header));

    // The VII EZ ROM's DSP 2.1 fallback is the matching calibration layout. Use its
    // fixed scale and timing values with a synthetic serial number for blank VII cards.
    WriteSyntheticMobitexCalibration(token + sizeof(header));
}

/***********************************************************************
 *
 * FUNCTION:	EmBankROM::Initialize
 *
 * DESCRIPTION: Standard initialization function.  Responsible for
 *				initializing this sub-system when a new session is
 *				created.  Will be followed by at least one call to
 *				Reset or Load.
 *
 * PARAMETERS:	None.
 *
 * RETURNED:	Nothing.
 *
 ***********************************************************************/

bool EmBankROM::Initialize(size_t len, const uint8* buffer) {
    // When creating a new session, Initialize is called followed by
    // Reset.  When loading a session, Initialize is called by Load.
    // So it makes sense to load the ROM image here.  However, when
    // reloading a session as part of a Gremlin Horde, only Load is
    // called, so it is critical that all parts of a horde use the
    // same ROM image.

    return EmBankROM::LoadROM(len, buffer);
}

/***********************************************************************
 *
 * FUNCTION:	EmBankROM::Reset
 *
 * DESCRIPTION: Standard reset function.  Sets the sub-system to a
 *				default state.	This occurs not only on a Reset (as
 *				from the menu item), but also when the sub-system
 *				is first initialized (Reset is called after Initialize)
 *				as well as when the system is re-loaded from an
 *				insufficient session file.
 *
 * PARAMETERS:	None.
 *
 * RETURNED:	Nothing.
 *
 ***********************************************************************/

void EmBankROM::Reset(Bool /*hardwareReset*/) {
    WithFlash([](auto& flash) { flash.state = decltype(flash.state)::array; });
}

template <typename T>
void EmBankROM::Save(T& savestate) {
    if (!gFlashOriginal) return;

    auto* chunk = savestate.GetChunk(ChunkType::pilotFlash);
    if (!chunk) return;
    WithFlash([chunk](auto& flash) {
        chunk->Put32(1);
        chunk->Put8(static_cast<uint8>(flash.state));
        chunk->Put16(flash.errorData);
        chunk->PutBool(flash.dirty);
        if (flash.dirty)
            chunk->PutBuffer16(reinterpret_cast<uint16*>(gROM_Memory), gROMBank_Size / 2);
    });
}

template void EmBankROM::Save(Savestate<ChunkType>& savestate);
template void EmBankROM::Save(SavestateProbe<ChunkType>& savestate);

void EmBankROM::Load(SavestateLoader<ChunkType>& loader) {
    if (!gFlashOriginal) return;

    WithFlash([&loader](auto& flash) {
        if (!loader.HasChunk(ChunkType::pilotFlash)) {
            if (flash.dirty) std::memcpy(gROM_Memory, gFlashOriginal.get(), gROMBank_Size);
            flash = {};
            return;
        }

        auto* chunk = loader.GetChunk(ChunkType::pilotFlash);
        const uint32 version = chunk->Get32();
        const uint8 mode = chunk->Get8();
        const uint16 errorData = chunk->Get16();
        const bool dirty = chunk->GetBool();
        std::unique_ptr<uint16[]> image;
        if (dirty) {
            image = std::make_unique<uint16[]>(gROMBank_Size / 2);
            chunk->GetBuffer16(image.get(), gROMBank_Size / 2);
        }
        using State = decltype(flash.state);
        if (version != 1 || mode > static_cast<uint8>(State::bypassError) || !chunk->IsAtEnd()) {
            loader.NotifyError();
            return;
        }
        if (dirty || flash.dirty)
            std::memcpy(gROM_Memory, dirty ? static_cast<const void*>(image.get()) : gFlashOriginal.get(),
                        gROMBank_Size);
        flash.state = static_cast<State>(mode);
        flash.errorData = errorData;
        flash.dirty = dirty;
    });
}

/***********************************************************************
 *
 * FUNCTION:	EmBankROM::Dispose
 *
 * DESCRIPTION: Standard dispose function.	Completely release any
 *				resources acquired or allocated in Initialize and/or
 *				Load.
 *
 * PARAMETERS:	None.
 *
 * RETURNED:	Nothing.
 *
 ***********************************************************************/

void EmBankROM::Dispose(void) {
    gFlashOriginal.reset();
    gFlash = {};
    gI705Flash = {};
    gResetTableOffset = 0;
    Platform::DisposeMemory(gROM_Memory);
}

/***********************************************************************
 *
 * FUNCTION:    EmBankROM::SetBankHandlers
 *
 * DESCRIPTION: Set the bank handlers UAE uses to dispatch memory
 *				access operations.
 *
 * PARAMETERS:  None
 *
 * RETURNED:    Nothing
 *
 ***********************************************************************/

void EmBankROM::SetBankHandlers(void) {
    if (EmHAL::ChipSelectsConfigured()) {
        gROMMemoryStart = EmHAL::GetROMBaseAddress();
    }

    gManagedROMSize = EmHAL::GetROMSize();

    // Memory banks gROMMemoryStart to <mumble> are managed by the functions
    // in EmBankROM.	<mumble> is based on the amount of ROM being emulated.

    uint32 first_bank = EmMemBankIndex(EmBankROM::GetMemoryStart());
    uint32 last_bank = EmMemBankIndex(EmBankROM::GetMemoryStart() + gManagedROMSize - 1);

    Memory::InitializeBanks(gROMAddressBank, first_bank, last_bank - first_bank + 1);
}

// ---------------------------------------------------------------------------
//		� EmBankROM::GetLong
// ---------------------------------------------------------------------------

uint32 EmBankROM::GetLong(emuptr address) {
#if (CHECK_FOR_ADDRESS_ERROR)
    if ((address & 1) != 0) {
        AddressError(address, sizeof(uint32), true);
        address &= ~1;
    }
#endif

    address &= gROMBank_Mask;

    if (gFlashOriginal) return (GetWord(address) << 16) | GetWord(address + 2);
    return EmMemDoGet32(gROM_Memory + address);
}

// ---------------------------------------------------------------------------
//		� EmBankROM::GetWord
// ---------------------------------------------------------------------------

uint32 EmBankROM::GetWord(emuptr address) {
#if (CHECK_FOR_ADDRESS_ERROR)
    if ((address & 1) != 0) {
        AddressError(address, sizeof(uint16), true);
        address &= ~1;
    }
#endif

    address &= gROMBank_Mask;

    uint16 special;
    if (gFlashOriginal && WithFlash([&](auto& flash) { return flash.ReadSpecial(address, special); })) return special;
    return EmMemDoGet16(gROM_Memory + address);
}

// ---------------------------------------------------------------------------
//		� EmBankROM::GetByte
// ---------------------------------------------------------------------------

uint32 EmBankROM::GetByte(emuptr address) {
    address &= gROMBank_Mask;

    uint16 special;
    if (gFlashOriginal && WithFlash([&](auto& flash) { return flash.ReadSpecial(address, special); }))
        return address & 1 ? special & 0xff : special >> 8;
    return EmMemDoGet8(gROM_Memory + address);
}

// ---------------------------------------------------------------------------
//		� EmBankROM::SetLong
// ---------------------------------------------------------------------------

void EmBankROM::SetLong(emuptr address, uint32 value) {
#if (CHECK_FOR_ADDRESS_ERROR)
    if ((address & 1) != 0) {
        AddressError(address, sizeof(uint32), false);
        return;
    }
#endif

    if (gFlashOriginal) {
        SetWord(address, value >> 16);
        SetWord(address + 2, value & 0xffff);
        return;
    }
    EmAssert(ValidAddress(address, sizeof(uint32)));

    InvalidAccess(address, sizeof(uint32), false);
}

// ---------------------------------------------------------------------------
//		� EmBankROM::SetWord
// ---------------------------------------------------------------------------

void EmBankROM::SetWord(emuptr address, uint32 value) {
#if (CHECK_FOR_ADDRESS_ERROR)
    if ((address & 1) != 0) {
        AddressError(address, sizeof(uint16), false);
        return;
    }
#endif

    if (gFlashOriginal) {
        WithFlash([&](auto& flash) {
            flash.Write(address & gROMBank_Mask, static_cast<uint16>(value),
                        reinterpret_cast<uint16*>(gROM_Memory));
        });
        return;
    }
    EmAssert(ValidAddress(address, sizeof(uint16)));

    InvalidAccess(address, sizeof(uint16), false);
}

// ---------------------------------------------------------------------------
//		� EmBankROM::SetByte
// ---------------------------------------------------------------------------

void EmBankROM::SetByte(emuptr address, uint32 value) {
    EmAssert(ValidAddress(address, sizeof(uint8)));

    InvalidAccess(address, sizeof(uint8), false);
}

// ---------------------------------------------------------------------------
//		� EmBankROM::ValidAddress
// ---------------------------------------------------------------------------

int EmBankROM::ValidAddress(emuptr address, uint32 size) {
    address -= gROMMemoryStart;
    int result = (address + size) <= (gROMMemoryStart + gROMBank_Size);

    return result;
}

// ---------------------------------------------------------------------------
//		� EmBankROM::GetRealAddress
// ---------------------------------------------------------------------------

uint8* EmBankROM::GetRealAddress(emuptr address) {
    // Strip the uppermost bit of the address.

    address &= gROMBank_Mask;

    return (uint8*)&gROM_Memory[address];
}

// ---------------------------------------------------------------------------
//		� EmBankROM::AddOpcodeCycles
// ---------------------------------------------------------------------------

void EmBankROM::AddOpcodeCycles(void) {}

// ---------------------------------------------------------------------------
//		� EmBankROM::AddressError
// ---------------------------------------------------------------------------

void EmBankROM::AddressError(emuptr address, long size, Bool forRead) {
    EmAssert(gCPU68K);
    gCPU68K->AddressError(address, size, forRead);
}

// ---------------------------------------------------------------------------
//		� EmBankROM::InvalidAccess
// ---------------------------------------------------------------------------

void EmBankROM::InvalidAccess(emuptr address, long size, Bool forRead) {}

/***********************************************************************
 *
 * FUNCTION:	EmBankROM::LoadROM
 *
 * DESCRIPTION: Does the work of actually loading (and validating a ROM
 *				from a stream.
 *
 * PARAMETERS:	EmStream hROMs
 *
 * RETURNED:	Nothing
 *
 ***********************************************************************/

bool EmBankROM::LoadROM(size_t len, const uint8* buffer) {
    // Make sure the file is big enough to have a card header.

    if (len < EmProxyCardHeaderType::GetSize()) return false;

    // Read the card header.

    EmProxyCardHeaderType cardHeader;
    memcpy(cardHeader.GetPtr(), buffer, cardHeader.GetSize());

    // Validate the card header.

    if (!Card::CheckCardHeader(cardHeader)) return false;

    // The ROM is made up of two parts: a Big ROM and a Small ROM.	ROM image
    // files can contain both parts or just the Big ROM part.  If it contains
    // both parts, then everything is just fine, and we can use it no problem.
    // If the Small ROM part is missing, we have to detect that, dummy up a
    // small ROM for correct operation, and relocate the Big ROM higher in memory.

    // Both the Big ROM and Small ROM start off with a CardHeaderType struct.
    // We just read in one of them.  Let's look at where the Big ROM _should_
    // be to see if there's another CardHeader there.  If so, we have both parts.
    // If not, we have just the Big ROM.

    int32 bigROMOffset;

    if (cardHeader.hdrVersion == 1) {
        bigROMOffset = 0x3000;
    } else {
        // Version 2 CardHeaders contain a "bigROMOffset" field that contains the
        // offset from the beginning of the card to where the ROM should
        // appear in memory.  Normally the card appears at 0x10000000 (which
        // would make bigROMOffset something like 0x00C08000), but that
        // isn't always the case.  The problem is, we don't always know
        // where the card beginning will be.  For now, we'll assume that
        // the ROM wants to live at 0x10C00000, and that the Big ROM will
        // want to begin somewhere soon after that.  This means we can get by
        // with using only the lower bits of bigROMOffset.

        bigROMOffset = cardHeader.bigROMOffset;
        bigROMOffset &= 0x000FFFFF;  // Allows for 1 Meg offset.
    }

    // This is a hack to work around a broken card header in the 330c small ROM.
    // It would be nicer to handle this generically and scan for the big ROM header,
    // but there is only one known 330c ROM in existence, so...
    if (gSession->GetDevice().GetIDString() == "HandEra330c") bigROMOffset = 0x10000;

    // Make sure the file is big enough to have a Big ROM.

    if (len < static_cast<size_t>(bigROMOffset) + EmProxyCardHeaderType::GetSize()) return false;

    // We'll use bigROMOffset for later to get to some Big ROM data.
    // But we'll also need a value when we read the ROM image into
    // memory.	This value will be used as an offset into a buffer
    // where we'll be reading the ROM image.  If we have a Small ROM,
    // the offset will be zero.  If we have only a Big ROM, the offset
    // will be the same value as bigROMOffset.

    uint32 bufferOffset = bigROMOffset;

    // See if there's a card header there, too.

    EmProxyCardHeaderType cardHeader2;
    memcpy(cardHeader2.GetPtr(), buffer + bigROMOffset, cardHeader2.GetSize());

    if (Card::CheckCardHeader(cardHeader2)) {
        // Looks like, so we don't have to relocate the ROM image.

        bufferOffset = 0;
    }

    // The ROM size is now the size of the file plus any offset for
    // any small ROM that we have to add and dummy up.

    gROMImage_Size = len + bufferOffset;
    gROMBank_Size = ::NextPowerOf2(gROMImage_Size);
    const bool gordon = gSession->GetDevice().HasGordonCard();
    const bool mobitexFlash = gSession->GetDevice().HasMobitexFlash() &&
                             (gROMBank_Size == Am29Lv160::kSize || gROMBank_Size == Mbm29Dl323::kSize);
    const bool flash = gordon || mobitexFlash;
    if (gordon && gROMBank_Size != Am29Lv160::kSize) return false;

    // Read in the ROM image.

    auto romImage = make_unique<uint8[]>(flash ? gROMBank_Size : gROMImage_Size);
    if (flash) std::memset(romImage.get() + gROMImage_Size, 0xff, gROMBank_Size - gROMImage_Size);

    memcpy(romImage.get() + bufferOffset, buffer, len);

    // See if the big ROM checksum looks OK.

    // A wrong checksum is let through, except the bogus 2.0 debug ROM's.
    if (!Card::CheckChecksum(romImage.get() + bigROMOffset, gROMImage_Size - bigROMOffset) &&
        EmAliasCardHeaderType<LAS>(romImage.get() + bigROMOffset).hdrVersion == 1)
        return false;

    // If we only had a Big ROM, dummy up the Small ROM.  All we really
    // need to do here is copy the Big ROM's card header to the Small
    // ROM area.
    //
    // Also, clear out this area to 0xFF to look like new Flash RAM.

    if (bufferOffset) {
        memset(romImage.get(), 0xFF, bigROMOffset);
        memcpy(romImage.get(), romImage.get() + bigROMOffset, EmProxyCardHeaderType::GetSize());
        if (gordon) {
            // The official big-ROM updater omits the card's factory tokens at 0x10c06000.
            constexpr uint8 tokens[] = {
                's', 'n', 'u', 'm', 0, 12, '1', '0', '0', '0', '0', '0', '0', '0', '0', '0', '0', 0,
                'i', 'r', 'd', 'a', 0, 0,
                0xff, 0xff, 0xff, 0xff,
            };
            constexpr size_t tokenOffset = 0x6000;
            if (size_t(bigROMOffset) < tokenOffset + sizeof(tokens)) return false;
            std::memcpy(romImage.get() + tokenOffset, tokens, sizeof(tokens));
        }
    } else {
        // See if the small ROM checksum looks OK.
        // Note that checksumBytes is invalid for v1 card headers,
        // but in those cases, it's not really used anyway.

        EmAliasCardHeaderType<LAS> cardHdr(romImage.get());
        uint32 smallROMSize = cardHdr.checksumBytes;
        if (!Card::CheckChecksum(romImage.get(), smallROMSize) && cardHdr.hdrVersion == 1) return false;
    }

    // Check that the ROM we just loaded can be run on this device.

    EmAliasCardHeaderType<LAS> cardHdr(romImage.get());

    EmAssert(gSession);
    if (Card::SupportsEZ(cardHdr)) {
        if (!gSession->GetDevice().Supports68EZ328()) {
            /*	Make a hack for the Prism, Platinum and Edge below since
                    Handspring seems to report the EZ bit in their ROMs. */

            if (!gSession->GetDevice().HasBogusEZFlag()) {
                return false;
            }
        }
    } else if (Card::SupportsVZ(cardHdr)) {
        if (!gSession->GetDevice().Supports68VZ328()) {
            return false;
        }
    } else if (Card::SupportsSZ(cardHdr)) {
        if (!gSession->GetDevice().Supports68SZ328()) {
            return false;
        }
    } else {
        if (!gSession->GetDevice().Supports68328()) {
            return false;
        }
    }

    if (mobitexFlash) {
        const bool legacy = gSession->GetDevice().Supports68328();
        const bool seedCalibration = gSession->GetDevice().GetIDString() == "PalmVIIEZ";
        SeedMobitexFlash(romImage.get(), gROMImage_Size, cardHdr.readWriteWorkingOffset,
                         cardHdr.readWriteWorkingSize, legacy, seedCalibration);
        if (legacy)
            SeedLegacyMobitexCalibration(romImage.get(), gROMImage_Size, cardHdr.readOnlyParmsOffset);
    }

    // Blazer's SPIN proxy root for Frond's own, in memory only, with the Web pages setting on.
    if (const auto id = gSession->GetDevice().GetIDString();
        frondWeb::WebPages().on && (id == "Treo300" || id == "Treo270" || id == "Treo180" || id == "Treo180g"))
        frondWeb::SpinPki::SwapTrustAnchor(romImage.get(), gROMImage_Size);

    // Byteswap all the words in the ROM (if necessary). Most accesses
    // are 16-bit accesses, so we optimize for that case.

    ByteswapWords(romImage.get(), gROMImage_Size);

    // Everything seems to be OK.  Save the ROM data in some global
    // variables for the CPU emulator to access.  Make sure that
    // gROMBank_Size is a power-of-2.  The EmBankROM memory routines
    // require this.

    EmAssert(gROM_Memory == NULL);

    if (flash) {
        gFlashOriginal = std::make_unique<uint8[]>(gROMBank_Size);
        std::memcpy(gFlashOriginal.get(), romImage.get(), gROMBank_Size);
        // An updater image has no small-ROM loader. Reset follows the current big-card vector.
        gResetTableOffset = bufferOffset;
    }
    gROM_Memory = (uint8*)romImage.release();
    gROMBank_Mask = gROMBank_Size - 1;

    // Guess the default ROM base address.
    // This will be used until the chip selects are set up.
    //
    // (I tried just setting this to zero, but the Palm OS 3.0
    // startup code probes at 0x10c00008 and 0x10d00008 to see if
    // it can find signatures there.  If we map the ROM to zero,
    // then we'll get bus errors when those accesses are made.)

    gROMMemoryStart = cardHeader.resetVector & 0xFFF00000;

    return true;
}

uint32 EmBankROM::GetRomSize() { return gManagedROMSize; }

emuptr EmBankROM::GetResetTable() { return gROMMemoryStart + gResetTableOffset; }

// ===========================================================================
//		� Card
// ===========================================================================

// ---------------------------------------------------------------------------
//		� Card::CheckCardHeader
// ---------------------------------------------------------------------------
// Determines if the memory pointed to looks like a card header.

Bool Card::CheckCardHeader(const EmProxyCardHeaderType& cardHdr) {
    // Make sure the stack size isn't something ludicrous.

    if (cardHdr.initStack == 0 || cardHdr.initStack > 0x000FFFFF)  // 1 Meg
        return false;

    // Make sure the signature is right.

    if (cardHdr.signature != sysCardSignature) return false;

    // Make sure the header version isn't ludicrous.

    if (cardHdr.hdrVersion == 0 || cardHdr.hdrVersion > 255)  // arbitrary value
        return false;

    // Make sure this isn't a "RAM only" card.

    if (cardHdr.flags & memCardHeaderFlagRAMOnly) return false;

    return true;
}

// ---------------------------------------------------------------------------
//		� Card::CheckChecksum
// ---------------------------------------------------------------------------
// Determines if the memory pointed to looks like a card header.

Bool Card::CheckChecksum(const void* p, uint32 fileLength) {
    EmAliasCardHeaderType<LAS> cardHdr((void*)p);

    if (cardHdr.hdrVersion == 1) {
        static const UInt16 kDebug20 = 0x9BED;

        UInt16 checksumValue = Crc16CalcBigBlock((/*non-const*/ void*)p, fileLength, 0);

        // Special hack for 2.0 Debug ROMs.  The version with this checksum was
        // bogus, so let's make sure we never load it.

        return checksumValue != kDebug20;
    } else {
        // The checksum is the cumulative checksum of the ROM image before
        // the stored checksum value and the ROM image following the checksum
        // value.  First, calculate the first part.

        UInt32 chunkSize = cardHdr.offsetof_checksumValue();
        UInt16 checksumValue = Crc16CalcBigBlock((/*non-const*/ void*)p, chunkSize, 0);

        // Now calculate the second part.

        UInt32 skipSize = chunkSize + cardHdr.checksumValue.GetSize();
        checksumValue = Crc16CalcBigBlock(((char*)p) + skipSize, cardHdr.checksumBytes - skipSize,
                                          checksumValue);

        if (checksumValue == cardHdr.checksumValue) {
            return true;
        }
    }

    return false;
}

// ---------------------------------------------------------------------------
//		� Card::Supports328
// ---------------------------------------------------------------------------

Bool Card::Supports328(const EmAliasCardHeaderType<LAS>& cardHdr) {
    Bool dbMode = false;

    if (cardHdr.hdrVersion < 3 || (cardHdr.flags & memCardHeaderFlag328)) {
        dbMode = true;
    }

    return dbMode;
}

// ---------------------------------------------------------------------------
//		� Card::SupportsEZ
// ---------------------------------------------------------------------------

Bool Card::SupportsEZ(const EmAliasCardHeaderType<LAS>& cardHdr) {
    if (gSession->GetDevice().Supports68SZ328()) return false;

    Bool ezMode = false;

    if (cardHdr.hdrVersion >= 3 && (cardHdr.flags & memCardHeaderFlagEZ)) {
        ezMode = true;
    }

    return ezMode;
}

// ---------------------------------------------------------------------------
//		� Card::SupportsVZ
// ---------------------------------------------------------------------------
#define memCardHeaderFlagVZ 0x0040  // ROM Supports 68VZ328 processor

Bool Card::SupportsVZ(const EmAliasCardHeaderType<LAS>& cardHdr) {
    if (gSession->GetDevice().Supports68SZ328()) return false;

    Bool vzMode = false;

    if (cardHdr.hdrVersion >= 3 && (cardHdr.flags & memCardHeaderFlagVZ)) {
        vzMode = true;
    }

    return vzMode;
}

// ---------------------------------------------------------------------------
//		� Card::SupportsSZ
// ---------------------------------------------------------------------------
#define memCardHeaderFlagSZ 0x0080  // ROM Supports 68SZ328 processor

Bool Card::SupportsSZ(const EmAliasCardHeaderType<LAS>& cardHdr) {
    if (gSession->GetDevice().Supports68SZ328()) return true;

    Bool szMode = false;

    if (cardHdr.hdrVersion >= 3 && (cardHdr.flags & memCardHeaderFlagSZ)) {
        szMode = true;
    }

    return szMode;
}

// ---------------------------------------------------------------------------
//		EmBankROM::SetWaitStates
// ---------------------------------------------------------------------------

void EmBankROM::SetWaitStates(EmBusWait wait) {
    gROMAddressBank.waitByte = wait.byte;
    gROMAddressBank.waitWord = wait.word;
    gROMAddressBank.sdram = wait.sdram;
    gROMAddressBank.busTag = 1 | (uint32(wait.dram) << 16);
}
