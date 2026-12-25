#pragma once

#include "cputil.h"
#include "mem.h"
#include "mmiodev_DiskOnChip.h"

#include "savestate/savestateAll.h"

// The DiskOnChip on chip select 0 of the later palmOne PXA270 boards.
class PalmDocBoard {
public:
    PalmDocBoard(NAND* storage, unsigned floors) : flash(storage, floors) {}

    bool Attach(ArmMem* mem) {
        // The NOR fetch region at zero holds the DiskOnChip's IPL window. The chip repeats every 8 KiB.
        return memRegionAdd(mem, 0x00000800, 0x1800, FlashAccess, this) &&
               memRegionAdd(mem, 0x00200000, 0x2000, FlashAccess, this);
    }

    void Reset() {
        flash.Reset();
        failedAddress = 0;
    }

    template <typename T>
    void Save(T& state) {
        auto chunk = state.GetChunk(ChunkType::palmDocBoard, 0);
        if (!chunk) ERR("cannot allocate Palm DiskOnChip state");
        SaveChunkHelper helper(*chunk);
        flash.State(helper);
    }

    void Load(SavestateLoader<ChunkType>& loader) {
        auto chunk = loader.GetChunkOrFail(ChunkType::palmDocBoard, 0, "Palm DiskOnChip");
        if (!chunk) return;
        LoadChunkHelper helper(*chunk);
        flash.State(helper);
        if (!flash.StateValid() || chunk->HasError()) loader.NotifyError();
        flash.InvalidateReads();
        failedAddress = 0;
    }

    void SetTrace(bool value) { flash.SetTrace(value); }
    // The first address the DiskOnChip refused since the reset.
    uint32_t FailedAddress() const { return failedAddress; }

private:
    static bool FlashAccess(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& board = *static_cast<PalmDocBoard*>(context);
        if (board.flash.Access(address & 0x1fff, size, write, data)) return true;
        if (!board.failedAddress) board.failedAddress = address;
        return false;
    }

    DiskOnChip flash;
    uint32_t failedAddress = 0;
};
