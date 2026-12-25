#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

struct NAND;

// M-Systems mDOC H3: an ATA disk in an 8 KB window, with vendor commands for its partitions. The chip looks after its
// own flash. The sectors are the 512 data bytes of rows of 528 in the storage it's given.
class MdocH3 {
public:
    static constexpr size_t sectorBytes = 512, rowSize = 528;
    // Rows before the first sector: the disk's attributes, then each partition's. The guest keeps its file system in
    // the second partition.
    static constexpr uint32_t diskAttributes = 0, partitionAttributes = 1, firstSector = 16, partitions = 2,
                              firstPartitionSectors = 512, userSector = firstSector + firstPartitionSectors;
    static constexpr uint32_t idComplement = 0x1422;

    MdocH3(NAND* storage, uint32_t firstRow, uint32_t rowCount)
        : storage(storage), firstRow(firstRow), sectors(rowCount - firstSector) {}
    void SetTrace(bool value) { trace = value; }
    // offset is in the 8 KB window.
    bool Access(uint32_t offset, uint_fast8_t size, bool write, void* data);
    void Reset();

    template <typename T>
    void State(T& helper) {
        helper.DoBuffer(buffer.data(), buffer.size())
            .DoBuffer(task.data(), task.size())
            .DoBuffer16(registers.data(), registers.size())
            .Do32(sector).Do16(position).Do16(remaining)
            .Do(typename T::Pack8() << transfer << error << powerMode);
    }

    bool StateValid() const { return position < sectorBytes && remaining <= 256 && transfer <= out && (transfer == none || remaining); }

private:
    enum Transfer : uint8_t { none, in, out };

    static uint32_t PartitionStart(uint8_t partition) { return partition ? userSector : firstSector; }
    uint32_t PartitionSectors(uint8_t partition) const {
        return partition ? sectors - firstPartitionSectors : firstPartitionSectors;
    }
    uint16_t ReadTask(uint32_t offset) const;
    void WriteTask(uint32_t offset, uint8_t value);
    void Command(uint8_t value);
    void Start(uint8_t direction, uint32_t first, uint16_t count);
    void Fail();
    void Fill();
    void Store();
    void Identify();
    uint8_t DataIn();
    void DataOut(uint8_t value);
    bool ReadRow(uint32_t row);
    bool WriteRow(uint32_t row);

    NAND* storage;
    uint32_t firstRow, sectors;
    std::array<uint8_t, sectorBytes> buffer{};
    std::array<uint8_t, 8> task{};          // the ATA task file, by register number
    std::array<uint16_t, 0x20> registers{};
    uint32_t sector = 0;                    // the row of the transfer, from firstRow
    uint16_t position = 0;                  // in the buffer
    uint16_t remaining = 0;                 // sectors left, with the one in the buffer
    uint8_t transfer = none;
    uint8_t error = 0;
    uint8_t powerMode = 0;
    bool trace = false;
};
