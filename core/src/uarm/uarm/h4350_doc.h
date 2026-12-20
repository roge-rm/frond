#ifndef H4350_DOC_H
#define H4350_DOC_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

#include "h4350_firmware.h"

struct MemoryBuffer;
struct NAND;
struct Reschedule;
class CardBacking;
namespace frondStorage { class Blocks; }

namespace H4350Doc {
constexpr unsigned windowBytes = 0x2000;
constexpr unsigned bootloaderBytes = 256 << 10;
constexpr unsigned osBytes = 0x01bf4000;
constexpr unsigned clieDataBytes = 64u << 20;
constexpr unsigned clieUnits = clieDataBytes / (pagesPerUnit * 2 * sectorBytes);
constexpr unsigned clieRawBytes = clieUnits * pagesPerUnit * pageBytes;
enum class Geometry { h4350, clie, p910 };

// Palm BDTL image with a blank storage backup and two FAT volumes.
// The serial must be 12 bytes, as in the UX50 DAL's snum token.
std::vector<uint8_t> MakeClieImage(
    std::string_view serial, const std::function<void(frondStorage::Blocks&)>& fillInternal = {});
// P900 factory FAT sectors laid out as a single translated disk. Empty gives erased media.
constexpr unsigned p900DiskSectors = 31968;
constexpr unsigned p900FirstUnit = mediaUnit + 1;
std::vector<uint8_t> MakeP900Image(const std::vector<uint8_t>& fat);
std::vector<uint8_t> MakeP910Image(const std::vector<uint8_t>& fat);

// Add the packed BBT to sidecars from the earlier UX50 image writer.
bool UpgradeClieImage(NAND* nand);

// Shared with the on-disk migration.
constexpr unsigned earlyBbtPage = 2;
std::array<uint8_t, sectorBytes> ClieMediaHeader();
void WriteSectorEcc(const uint8_t* data, uint8_t* spare);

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
NAND* InitNand(uint8_t* raw, size_t size, const MemoryBuffer* pageBuffer, Reschedule reschedule,
               Geometry geometry = Geometry::h4350);

class Controller {
   public:
    explicit Controller(NAND* flash, Geometry geometry = Geometry::h4350);
    void Reset();
    template <typename H> void State(H& helper);
    bool StateValid() const;
    // Can be passed to memRegionAdd at CS0. The 8 KiB window repeats within the select.
    static bool Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer);
    static bool AccessClie(void* context, uint32_t offset, uint_fast8_t size, bool write, void* buffer);

   private:
    using Page = std::array<uint8_t, pageBytes>;

    void WriteRegister(unsigned offset, uint8_t value);
    uint8_t ReadRegister(unsigned offset);
    void Command(uint8_t command);
    void StartPage(bool program);
    void FeedEcc(uint8_t value, bool write);
    uint8_t ReadData();
    void WriteData(uint8_t value);

    unsigned pageCount() const;
    bool devicePresent() const;
    unsigned selectedPage(unsigned localPage) const;
    NAND* flash;
    const Geometry geometry;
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
