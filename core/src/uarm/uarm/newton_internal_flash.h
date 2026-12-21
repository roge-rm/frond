#ifndef FROND_NEWTON_INTERNAL_FLASH_H
#define FROND_NEWTON_INTERNAL_FLASH_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

class NewtonInternalFlash {
  public:
    static constexpr uint32_t probeBase = 0x01200000, storeBase = 0x09200000;
    static constexpr uint32_t chipSize = 512u << 10, windowSize = 4 * chipSize;

    explicit NewtonInternalFlash(unsigned chips = 0) : media(chips * chipSize, 0xff), populated(chips) {}

    bool fitted() const { return populated != 0; }
    bool contains(uint32_t pa) const {
        return fitted() && ((pa >= probeBase && pa < probeBase + windowSize) ||
                            (pa >= storeBase && pa < storeBase + windowSize));
    }
    bool access(uint32_t pa, unsigned size, bool write, uint8_t* data) {
        if ((size != 1 && size != 2 && size != 4) || pa % size) return false;
        const uint32_t offset = pa - (pa >= storeBase ? storeBase : probeBase);
        for (unsigned i = 0; i < size; ++i) {
            const unsigned lane = (offset + i) & 3;
            if (write) {
                if (lane < populated) command(lane, (offset + i) >> 2, data[i]);
            } else {
                data[i] = lane < populated ? read(lane, (offset + i) >> 2) : 0xff;
            }
        }
        return true;
    }
    void reset() { phase.fill(array); }
    void erase() {
        reset();
        std::fill(media.begin(), media.end(), 0xff);
    }

    template <class A> void state(A& a) {
        uint8_t count = populated;
        a.Do8(count);
        a.Require(count == populated, "Newton flash geometry");
        a.DoBuffer(phase.data(), phase.size());
        for (const auto mode : phase) a.Require(mode <= eraseConfirm, "Newton flash command");
        a.DoBuffer(media.data(), media.size());
    }

  private:
    enum : uint8_t { array, unlock2, unlocked, id, program, eraseUnlock1, eraseUnlock2, eraseConfirm };
    static constexpr uint32_t unlockAddress1 = 0x5555, unlockAddress2 = 0x2aaa, sectorSize = 64u << 10;
    std::vector<uint8_t> media;
    unsigned populated;
    std::array<uint8_t, 4> phase{};

    uint8_t read(unsigned lane, uint32_t offset) const {
        if (phase[lane] == id) {
            if ((offset & 0xff) == 0) return 0x01;
            if ((offset & 0xff) == 1) return 0xa4;
            return 0;
        }
        return media[lane * chipSize + offset];
    }
    void command(unsigned lane, uint32_t offset, uint8_t value) {
        auto& mode = phase[lane];
        if (mode == program) {
            media[lane * chipSize + offset] &= value;
            mode = array;
            return;
        }
        // The larger devices ignore high address bits during unlock.
        const unsigned address = offset & 0x7fff;
        if (value == 0xf0) {
            mode = array;
            return;
        }
        switch (mode) {
            case array:
            case id:
                if (address == unlockAddress1 && value == 0xaa) mode = unlock2;
                break;
            case unlock2:
                mode = address == unlockAddress2 && value == 0x55 ? unlocked : array;
                break;
            case unlocked:
                mode = array;
                if (address != unlockAddress1) break;
                if (value == 0x90) mode = id;
                else if (value == 0xa0) mode = program;
                else if (value == 0x80) mode = eraseUnlock1;
                break;
            case eraseUnlock1:
                mode = address == unlockAddress1 && value == 0xaa ? eraseUnlock2 : array;
                break;
            case eraseUnlock2:
                mode = address == unlockAddress2 && value == 0x55 ? eraseConfirm : array;
                break;
            case eraseConfirm:
                if (value == 0x30)
                    std::fill_n(media.data() + lane * chipSize + (offset & ~(sectorSize - 1)), sectorSize, 0xff);
                else if (address == unlockAddress1 && value == 0x10)
                    std::fill_n(media.data() + lane * chipSize, chipSize, 0xff);
                mode = array;
                break;
        }
    }
};

#endif
