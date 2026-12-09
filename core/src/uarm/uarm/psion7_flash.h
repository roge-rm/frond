#ifndef FROND_PSION7_FLASH_H
#define FROND_PSION7_FLASH_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

class Psion7Flash {
   public:
    static constexpr uint32_t base = 8u << 20, size = 4u << 20;
    static constexpr bool contains(uint32_t offset) { return offset >= base && offset < base + size; }

    bool arrayMode() const { return phase == array; }
    bool overridesRom() const { return !arrayMode() || !contents.empty(); }
    uint8_t* data(uint8_t* original) { return contents.empty() ? original : contents.data(); }
    void reset() {
        phase = array;
        status = ready;
        target = count = loaded = 0;
    }

    void read(uint32_t offset, unsigned width, uint8_t* out) const {
        for (unsigned i = 0; i < width; ++i) out[i] = (offset + i) & 1 ? 0 : status;
    }

    bool write(const uint8_t* original, uint32_t offset, uint32_t value) {
        // The two x16 devices share commands on D0–7 and D16–23.
        const uint8_t command = uint8_t(value);
        const bool paired = command == uint8_t(value >> 16);
        switch (phase) {
            case word:
                if (offset != target) return fail(programError);
                program(original, offset, &value, 1);
                return true;
            case erase:
                if (!paired || command != 0xd0 || (offset ^ target) >= blockSize) return fail(eraseError);
                allocate(original);
                std::fill_n(contents.data() + (offset & ~(blockSize - 1)), blockSize, 0xff);
                phase = readStatus;
                return true;
            case loadLow:
                if ((value & 0x00ff00ff) != value || !paired || value >= 0x00800080) return fail(programError);
                count = command + 1;
                phase = loadHigh;
                return true;
            case loadHigh:
                if (value != 0) return fail(programError);
                loaded = 0;
                phase = loadData;
                return true;
            case loadData:
                buffer[loaded++] = value;
                if (loaded == count) phase = readStatus;
                return true;
            case pageLow:
                if (!paired || loaded != unsigned(command) + 1) return fail(programError);
                phase = pageHigh;
                return true;
            case pageHigh:
                if (value != 0 || offset + 4 * loaded > size || (offset & (pageSize - 1)) + 4 * loaded > pageSize)
                    return fail(programError);
                program(original, offset, buffer.data(), loaded);
                loaded = count = 0;
                return true;
            default: break;
        }
        if (!paired) return false;
        switch (command) {
            case 0xff:
                phase = array;
                target = count = loaded = 0;
                break;
            case 0x50: status = ready; phase = readStatus; break;
            case 0x70: phase = readStatus; break;
            case 0x20: target = offset; phase = erase; break;
            case 0x40: target = offset; phase = word; break;
            case 0xe0: phase = loadLow; count = loaded = 0; break;
            case 0x0c:
                if (!loaded) return fail(programError);
                phase = pageLow;
                break;
            default: return false;
        }
        return true;
    }

    template <class A> void state(A& a) {
        bool programmed = !contents.empty();
        uint8_t commandPhase = phase;
        a.DoBool(programmed).Do8(commandPhase).Do8(status).Do32(target).Do32(count).Do32(loaded)
            .DoBuffer32(buffer.data(), buffer.size());
        a.Require(commandPhase <= pageHigh && (status & ready) && target < size && (target & 3) == 0 &&
                      count <= buffer.size() && loaded <= count &&
                      (commandPhase != loadHigh || (count && !loaded)) &&
                      (commandPhase != loadData || loaded < count) &&
                      ((commandPhase != pageLow && commandPhase != pageHigh) || (loaded && loaded == count)),
                  "Series 7 flash command");
        if constexpr (A::loading) {
            if (!a.ok()) return;
            phase = Phase(commandPhase);
            contents.resize(programmed ? size : 0);
        }
        if (programmed) a.DoBuffer(contents.data(), size);
    }

   private:
    enum Phase : uint8_t { array, readStatus, word, erase, loadLow, loadHigh, loadData, pageLow, pageHigh };
    static constexpr unsigned blockSize = 128u << 10, pageSize = 512;
    static constexpr uint8_t ready = 0x80, eraseError = 0x20, programError = 0x10;
    Phase phase = array;
    uint8_t status = ready;
    uint32_t target = 0, count = 0, loaded = 0;
    std::array<uint32_t, pageSize / 4> buffer{};
    std::vector<uint8_t> contents;

    bool fail(uint8_t error) {
        status |= error;
        phase = readStatus;
        count = loaded = 0;
        return true;
    }

    void allocate(const uint8_t* original) {
        if (contents.empty()) contents.assign(original, original + size);
    }

    void program(const uint8_t* original, uint32_t offset, const uint32_t* values, unsigned words) {
        allocate(original);
        for (unsigned i = 0; i < words; ++i)
            for (unsigned byte = 0; byte < 4; ++byte) {
                auto& destination = contents[offset + 4 * i + byte];
                const uint8_t source = values[i] >> (8 * byte);
                if (source & ~destination) status |= programError;
                destination &= source;
            }
        phase = readStatus;
    }
};

#endif
