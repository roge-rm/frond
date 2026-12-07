#ifndef H4350_DOC_H
#define H4350_DOC_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "h4350_firmware.h"

struct MemoryBuffer;
struct NAND;
struct Reschedule;
class CardBacking;

namespace H4350Doc {
constexpr unsigned windowBytes = 0x2000;
constexpr unsigned bootloaderBytes = 256 << 10;
constexpr unsigned osBytes = 0x01bf4000;

using Ecc = std::array<uint8_t, 6>;
Ecc EncodeEcc(const uint8_t* sector);
Ecc ReadSyndrome(const uint8_t* sector, const uint8_t* stored);

// Each dual page stores 1,024 data bytes followed by the two 16-byte spare areas.
// Inputs have the sizes above. With null IPL and bootloader, leaves them erased.
std::vector<uint8_t> MakeImage(const uint8_t* os, const uint8_t* ipl, const uint8_t* bootloader);

// Returns a diagnostic when the image cannot be booted with this board.
const char* InspectImage(const uint8_t* raw, size_t size, ImageLayout& layout);
const char* InspectStoredImage(const CardBacking& backing, ImageLayout& layout);

// The SoC owns this NAND. The session writer can save its backing.
NAND* InitNand(uint8_t* raw, size_t size, const MemoryBuffer* pageBuffer, Reschedule reschedule);

class Controller {
   public:
    explicit Controller(NAND* flash);
    void Reset();
    template <typename H> void State(H& helper);
    bool StateValid() const;
    // Can be passed to memRegionAdd at CS0. The 8 KiB window repeats within the select.
    static bool Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer);

   private:
    using Page = std::array<uint8_t, pageBytes>;

    void WriteRegister(unsigned offset, uint8_t value);
    uint8_t ReadRegister(unsigned offset);
    void Command(uint8_t command);
    void StartPage(bool program);
    void FeedEcc(uint8_t value, bool write);
    uint8_t ReadData();
    void WriteData(uint8_t value);

    NAND* flash;
    std::array<uint8_t, iplBytes> ipl{};
    Page page{};
    std::array<uint8_t, 3> address{};
    unsigned addressBytes{};
    unsigned row{};
    unsigned column{};
    unsigned area{};
    unsigned lastReadPrime{};
    unsigned wakeReads{};
    uint8_t command{};
    uint8_t control{};
    uint8_t pendingControl{};
    uint8_t confirmation{};
    uint8_t flashControl{};
    uint8_t flashSelect{};
    uint8_t idSelect{};
    uint8_t configuration{};
    uint8_t alias{};
    uint8_t eccControl{};
    unsigned eccBytes{};
    std::array<uint8_t, sectorBytes + Ecc{}.size()> eccInput{};
    Ecc ecc{};
    bool toggle{};
    bool failed{};
    bool pageStarted{};
};
}

#endif
