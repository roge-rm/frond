#pragma once

#include <array>
#include <cstdint>
#include <optional>

struct NAND;

// Low byte of the 16-bit Mobile DiskOnChip bus used by the 9210i NOR self-test.
class LindaDocBoot {
public:
    LindaDocBoot();

    // Offsets are relative to either host aperture. Odd lanes and unmodelled
    // registers are left to the caller.
    std::optional<uint8_t> ReadByte(uint32_t offset);
    bool WriteByte(uint32_t offset, uint8_t data);

private:
    friend class LindaMachine;
    std::array<uint8_t, 0x400> ipl;
    std::optional<uint8_t> pendingControl;
    uint8_t mode = 0;
    uint8_t outputControl = 1;
    uint8_t test = 0;
    unsigned wakeReads = 0;
};

// The earlier 0x30 device uses the CDSN NAND interface on the same host bus.
class LindaDocMillennium {
public:
    std::optional<uint8_t> ReadByte(uint32_t offset, NAND* nand);
    bool WriteByte(uint32_t offset, uint8_t data, NAND* nand);

private:
    friend class LindaMachine;
    bool selected() const;
    bool writeNand(NAND* nand, uint8_t data) const;
    uint8_t readNand(NAND* nand) const;

    std::optional<uint8_t> pendingByte;
    uint8_t mode = 0;
    uint8_t control = 0;
    uint8_t floor = 0;
    uint8_t device = 0;
    uint8_t ecc = 0;
    bool toggle = false;
};
