#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "reschedule.h"

struct MemoryBuffer;
struct NAND;

// M-Systems mDOC H1: raw MLC NAND behind an ASIC in an 8 KiB, 16 bit wide window. Two cascaded floors
// of two Toshiba dies in x8 mode, 2 GiB in all. A page is four 528 byte sectors, each 512 data bytes
// then 16 spare: 7 the driver's, 1 Hamming, 7 BCH and 1 more of the driver's.
class MdocH1 {
public:
    static constexpr size_t windowBytes = 0x2000;
    static constexpr unsigned dataBytes = 512, spareBytes = 16, sectorBytes = dataBytes + spareBytes;
    static constexpr unsigned hammingOffset = 519, bchOffset = 520, bchBytes = 7;  // in a sector
    static constexpr unsigned sectorsPerPage = 4, pageBytes = sectorsPerPage * sectorBytes;
    static constexpr unsigned pagesPerBlock = 128;
    static constexpr unsigned blocksPerPlane = 1024, planes = 2;
    static constexpr unsigned pagesPerDie = pagesPerBlock * blocksPerPlane * planes;
    static constexpr unsigned dies = 2, floors = 2;
    static constexpr unsigned pagesPerFloor = pagesPerDie * dies, pages = pagesPerFloor * floors;
    static constexpr uint64_t imageBytes = uint64_t{pages} * pageBytes;
    // In block 0 of each floor: the factory's good block bitmap, and on floor 0 the 16 byte unique ID.
    static constexpr unsigned factoryBadBlockPage = 0x10, uniqueIdPage = 0x16;

    // The driver's 512 byte sectors in a unit, block r of plane 0 followed by block r of plane 1.
    // For CnandImage's helpers, which take a raw image of whole units.
    struct Units {
        static constexpr unsigned sectorsPerUnit = 2 * pagesPerBlock * sectorsPerPage;
        static constexpr unsigned dataSize = dataBytes;
        static constexpr size_t unitBytes = size_t{2} * pagesPerBlock * pageBytes;
        static constexpr size_t offset(unsigned unit, unsigned sector) {
            const unsigned plane = sector / sectorsPerPage % planes;
            const unsigned page = plane * pagesPerBlock + sector / (sectorsPerPage * planes);
            return unit * unitBytes + size_t{page} * pageBytes + sector % sectorsPerPage * sectorBytes;
        }
    };

    // The flash behind the chip, for the SoC to own and the session writer to save. It has no contents
    // until ClearFlash or frondNand::attachFile. nand.frondnand holds the bytes inverted, so erased
    // flash is zeros and takes no room.
    static NAND* InitNand(const MemoryBuffer* pageBuffer, Reschedule reschedule);
    // Erases everything, leaving the flash in RAM and only as large as what gets written.
    static bool ClearFlash(NAND* nand);
    // A whole page in chip order, of the page numbers across every floor and die.
    static bool ReadPage(NAND* nand, unsigned page, uint8_t* bytes);
    static bool WritePage(NAND* nand, unsigned page, const uint8_t* bytes);

    explicit MdocH1(NAND* nand) : nand(nand) {}
    // As after the reset pin.
    void Reset();
    // offset is in the window. Takes 8, 16 and 32 bit accesses, false for one the bus can't make.
    bool Access(uint32_t offset, uint_fast8_t size, bool write, void* data);

    // Guest nanoseconds, for the flash's busy times. Without it every operation is done at once.
    void SetClock(std::function<uint64_t()> value) { clock = std::move(value); }
    // Whether this access needs the exact time: a flash command, or a status read while the flash is busy.
    bool Timed(uint32_t offset, unsigned size, bool write) const;
    // When the flash is ready, 0 once the guest has seen it.
    uint64_t ReadyAt() const { return readyAt; }

    // What the model doesn't do or doesn't know: a register or command, with the value written or returned.
    using Report = std::function<void(const char* what, uint32_t offset, uint16_t value, bool write)>;
    // Replaces the lines on stderr.
    void SetReport(Report value) { report = std::move(value); }

    template <typename T>
    void State(T& helper) {
        cachedPage = noPage;  // the flash may be another one after a load
        helper.DoBuffer16(registers.data(), registers.size())
            .DoBuffer(pending.data(), pending.size())
            .DoBuffer(address.data(), address.size())
            .DoBuffer32(eraseRows.data(), eraseRows.size())
            .Do32(row).Do32(nextRow).Do32(loadedPage).Do16(column)
            .Do(typename T::Pack8() << mode << command << addressCount << eraseCount)
            .Do(typename T::Pack8() << failedPlanes << idByte << eccSector << pendingControl)
            .DoBool(programming).DoBool(sequenceError);
    }
    // As with nothing under way, for a state without busy times.
    void ClearBusy() { readyAt = arrayDoneAt = 0; }
    // After a load: no operation takes near this long, so a damaged state can't leave the guest waiting.
    void LimitBusy(uint64_t now) {
        if (std::max(readyAt, arrayDoneAt) > now + 100000000) ClearBusy();
    }
    template <typename A>
    void BusyState(A& a) { a.Do64(readyAt).Do64(arrayDoneAt); }
    // Check this after loading and before the guest runs.
    bool StateValid() const;

private:
    enum Mode : uint8_t { resetMode = 0, normalMode = 1, powerDownMode = 2 };
    static constexpr unsigned maxEraseBlocks = 4;
    static constexpr uint32_t noPage = UINT32_MAX;

    uint16_t& Register(uint32_t offset) { return registers[(offset - 0x1000) / 2]; }
    uint16_t Register(uint32_t offset) const { return registers[(offset - 0x1000) / 2]; }
    uint16_t ReadRegister(uint32_t offset);
    void WriteRegister(uint32_t offset, uint16_t value);
    uint16_t EccRegister(uint32_t offset);
    void EnterMode(uint8_t value);
    void ConfirmControl(uint8_t value);
    void Command(uint8_t value);
    void AddressByte(uint8_t value);
    uint8_t ReadData();
    void WriteData(uint8_t value);
    void LoadPage(uint32_t page);
    void Program();
    // The flash works for this long, after what it still does in the background.
    void Busy(uint64_t ns);
    // It takes the next command as soon as the last operation is done, and works on for this long.
    void BusyCached(uint64_t ns);
    void Erase();
    bool Cache();
    bool SectorProgrammed(unsigned sector);
    bool FloorPresent() const { return Register(0x100a) < floors; }
    // The first page of the selected die, or noPage with none selected.
    uint32_t DieBase() const;
    void Unsupported(const char* what, uint32_t offset, uint16_t value, bool write);

    NAND* nand;
    Report report;
    std::function<uint64_t()> clock;
    // When the driver sees ready, and when the array itself is done.
    uint64_t readyAt{}, arrayDoneAt{};
    unsigned reported{};
    // The loaded page read back from the flash. Not saved.
    std::array<uint8_t, pageBytes> cache{};
    uint32_t cachedPage{noPage};

    std::array<uint16_t, 0x40> registers{};
    std::array<uint8_t, pageBytes> pending{};
    std::array<uint8_t, 5> address{};
    std::array<uint32_t, maxEraseBlocks> eraseRows{};
    uint32_t row{}, nextRow{}, loadedPage{noPage};
    uint16_t column{};
    uint8_t mode{resetMode}, command{0xff}, addressCount{}, eraseCount{};
    uint8_t failedPlanes{}, idByte{}, eccSector{}, pendingControl{};
    bool programming{}, sequenceError{};
};
