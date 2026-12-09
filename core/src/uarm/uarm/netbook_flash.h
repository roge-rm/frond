#ifndef FROND_NETBOOK_FLASH_H
#define FROND_NETBOOK_FLASH_H

#include <cstdint>

class NetBookFlash {
   public:
    bool arrayMode() const { return mode == Mode::array; }
    void reset() { mode = Mode::array; }

    bool write(uint8_t command) {
        switch (command) {
            case 0xff: mode = Mode::array; return true;
            case 0x50: return true;
            case 0x70: mode = Mode::status; return true;
            case 0x90: mode = Mode::identifier; return true;
            default: return false;
        }
    }

    void read(uint32_t offset, unsigned size, uint8_t* data) const {
        for (unsigned i = 0; i < size; ++i) {
            const auto at = offset + i;
            data[i] = at & 1 ? 0 : mode == Mode::status ? 0x80 : at == 0 ? 0xb0 : at == 2 ? 0xd0 : 0;
        }
    }

    template <class A> void state(A& a) { a.DoEnum(mode, 3); }

   private:
    enum class Mode : uint8_t { array, status, identifier };
    Mode mode = Mode::array;
};

#endif
