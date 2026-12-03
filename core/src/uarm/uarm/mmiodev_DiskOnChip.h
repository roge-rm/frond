#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

struct NAND;

// One G3 floor, stored in row order including the 16 spare bytes on each page.
class DiskOnChip {
public:
    static constexpr size_t pageSize = 512;
    static constexpr size_t spareSize = 16;
    static constexpr size_t rowSize = pageSize + spareSize;
    static constexpr size_t rowsPerBlockPair = 128;
    static constexpr size_t rowCount = 131072;
    static constexpr size_t imageSize = rowCount * rowSize;

    explicit DiskOnChip(NAND* storage) : storage(storage) {}
    void SetTrace(bool value) { trace = value; }
    bool Access(uint32_t offset, uint_fast8_t size, bool write, void* data);
    void Reset();
    void InvalidateReads() { cachedRows.fill(rowCount); }

    template <typename T>
    void State(T& helper) {
        helper.DoBuffer16(registers.data(), registers.size())
            .DoBuffer(pending.data(), pending.size())
            .DoBuffer(address.data(), address.size())
            .DoBuffer32(rows.data(), rows.size()).Do16(column)
            .Do(typename T::Pack8() << addressCount << command << target << floor)
            .DoBool(upperWindow).DoBool(reliable).DoBool(failed).DoBool(programming);
    }

    bool StateValid() const { return target <= 1 && addressCount <= 4; }

private:
    bool Command(uint8_t value);
    uint8_t ReadData();
    void WriteData(uint8_t value);
    void SetAddress(uint8_t value);
    void FinishProgram();
    uint16_t ReadRegister(uint32_t offset) const;
    bool WriteRegister(uint32_t offset, uint16_t value);

    uint8_t ReadByte(uint32_t row, size_t offset);
    bool PageProgrammed(uint32_t row) const;

    NAND* storage;
    std::array<std::array<uint8_t, rowSize>, 2> cachedPages{};
    std::array<uint32_t, 2> cachedRows{rowCount, rowCount};
    std::array<uint16_t, 0x40> registers{};
    std::array<uint8_t, rowSize * 2> pending{};
    std::array<uint8_t, 3> address{};
    std::array<uint32_t, 2> rows{};
    uint16_t column = 0;
    uint8_t addressCount = 0;
    uint8_t command = 0;
    uint8_t target = 0;
    bool upperWindow = false;
    uint8_t floor = 0;
    bool reliable = false;
    bool failed = false;
    bool programming = false;
    bool trace = false;
};
