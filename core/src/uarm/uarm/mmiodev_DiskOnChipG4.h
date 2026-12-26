#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

struct NAND;

// M-Systems DiskOnChip G4, 128 MB. A page is four sectors of 512 data and 16 spare bytes, stored
// in page order as rows of 528 bytes.
class DiskOnChipG4 {
public:
    static constexpr size_t dataBytes = 512, spareBytes = 16;
    static constexpr size_t rowSize = dataBytes + spareBytes;
    static constexpr unsigned rowsPerPage = 4, pagesPerBlock = 128, blockCount = 512;
    static constexpr unsigned rowsPerBlock = rowsPerPage * pagesPerBlock;
    static constexpr size_t pageBytes = rowsPerPage * rowSize;
    static constexpr size_t rowCount = size_t{blockCount} * rowsPerBlock;
    static constexpr size_t imageSize = rowCount * rowSize;

    static constexpr size_t bootBytes = 0x800;

    explicit DiskOnChipG4(NAND* storage) : storage(storage) {}
    // Copies the boot code, which is shown at the start of the window.
    void SetBootBlock(const uint8_t* value) { std::copy_n(value, bootBytes, bootBlock.begin()); }
    void SetTrace(bool value) { trace = value; }
    // offset is in the 8 KB window. Offsets with no register read as zero.
    bool Access(uint32_t offset, uint_fast8_t size, bool write, void* data);
    void Reset();
    void InvalidateReads() { cachedRow = UINT32_MAX; }

    template <typename T>
    void State(T& helper) {
        helper.DoBuffer16(registers.data(), registers.size())
            .DoBuffer(pending.data(), pending.size())
            .DoBuffer(address.data(), address.size())
            .Do32(page).Do32(nextPage).Do16(column).Do16(latch)
            .Do(typename T::Pack8() << addressCount << command)
            .DoBool(reliable).DoBool(failed).DoBool(programming);
    }

    // The column is only odd between two single bytes of a page being written.
    bool StateValid() const {
        return addressCount <= address.size() && column <= pageBytes && (programming || !(column & 1));
    }

private:
    bool Command(uint8_t value);
    void AddressByte(uint8_t value);
    uint16_t ReadRegister(uint32_t offset);
    void WriteRegister(uint32_t offset, uint16_t value);
    uint16_t NextWord();
    uint16_t DataPort();
    void Append(uint8_t value);
    void StopProgramming();
    const uint8_t* Row(uint32_t row);
    bool SectorProgrammed();
    void Program();
    void Erase();

    NAND* storage;
    std::array<uint8_t, bootBytes> bootBlock{};
    std::array<uint8_t, rowSize> cache{};
    uint32_t cachedRow = UINT32_MAX;
    std::array<uint16_t, 0x40> registers{};
    std::array<uint8_t, pageBytes> pending{};
    std::array<uint8_t, 4> address{};
    uint32_t page = 0, nextPage = 0;  // the next page is the one a cached read moves to
    uint16_t column = 0;              // in bytes
    uint16_t latch = 0;               // the word the last bus read fetched
    uint8_t addressCount = 0;
    uint8_t command = 0;
    bool reliable = false;            // only every other page is used
    bool failed = false;
    bool programming = false;
    bool trace = false;
};
