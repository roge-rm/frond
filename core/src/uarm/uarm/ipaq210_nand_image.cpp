#include "ipaq210_nand_image.h"

#include <algorithm>
#include <cstring>

namespace {
using namespace ipaq210Nand;

constexpr size_t storePage = 14 * pagesPerBlock;
constexpr size_t eccStep = 512;

uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

bool hasTim(const uint8_t* image) {
    if (le32(image) != 0x00030101 || le32(image + 4) != 0x54494d48 || le32(image + 8) != 0 ||
        le32(image + 40) != 0x4e414e06 ||
        le32(image + 44) != 3 || le32(image + 48) != 0 || le32(image + 52) != 0)
        return false;

    // TIM 3.1 records have six image words followed by the hash algorithm and its fixed buffer.
    constexpr size_t recordBytes = 60;
    constexpr uint32_t records[3][6] = {
        {0x54494d48, 0x4f424d49, 0, 0x5c008000, 0xec, 0},         // TIMH
        {0x4f424d49, 0x4f534c4f, 0x20000, 0x5c013000, 0x10000, 0},  // OBMI
        {0x4f534c4f, 0xffffffff, 0x40000, 0x83c00000, 0x40000, 0},  // OSLO
    };
    for (size_t i = 0; i < 3; ++i)
        for (size_t word = 0; word < 6; ++word)
            if (le32(image + 56 + i * recordBytes + word * 4) != records[i][word]) return false;
    return true;
}

bool hasFlashStore(const uint8_t* image) {
    const uint8_t* mbr = image + storePage * pageSize;
    const uint8_t* header = mbr + pageSize;
    const uint8_t* mbrSpare = mbr + pageData;
    const uint8_t* headerSpare = header + pageData;
    return mbr[510] == 0x55 && mbr[511] == 0xaa && mbr[450] == 0x23 && mbr[466] == 0x25 &&
           mbrSpare[2] == 0xfd && mbrSpare[3] == 0xf9 && le32(mbrSpare + 6) == 0 &&
           headerSpare[2] == 0xfd && headerSpare[3] == 0xf9 && le32(headerSpare + 6) == 1 &&
           std::memcmp(header, "MSFLSH50", 8) == 0;
}

constexpr uint8_t nibble(uint8_t byte) {
    return (byte & 1) | ((byte >> 1) & 2) | ((byte >> 2) & 4) | ((byte >> 3) & 8);
}

unsigned parity(uint8_t value) {
    value ^= value >> 4;
    return (0x6996u >> (value & 15)) & 1;
}

struct Hamming256 {
    void add(uint8_t byte, unsigned index) {
        columns ^= byte;
        if (!parity(byte)) return;
        for (unsigned bit = 0; bit < 8; ++bit)
            lines ^= 1u << (2 * bit + ((index >> bit) & 1));
    }

    void write(uint8_t* out) const {
        constexpr uint8_t masks[] = {0x55, 0xaa, 0x33, 0xcc, 0x0f, 0xf0};
        unsigned columnBits = 0;
        for (unsigned bit = 0; bit < 6; ++bit)
            columnBits |= parity(columns & masks[bit]) << bit;
        // Inverted SmartMedia parity, in low line, high line, column order.
        out[0] = uint8_t(~lines);
        out[1] = uint8_t(~(lines >> 8));
        out[2] = uint8_t(~(columnBits << 2));
    }

    unsigned lines = 0;
    uint8_t columns = 0;
};
}

ipaq210Nand::PageEcc ipaq210Nand::calculatePageEcc(const uint8_t* data) {
    PageEcc ecc{};
    // Marvell PXA3xx Vol. II §3.7.4 splits each pair of bytes into two bit streams.
    // The manual gives the split and size. Frond uses even then odd with SmartMedia parity packing.
    for (size_t step = 0; step < pageData / eccStep; ++step) {
        Hamming256 even, odd;
        for (unsigned i = 0; i < eccStep / 2; ++i) {
            const uint8_t a = data[2 * i], b = data[2 * i + 1];
            even.add(nibble(a) | (nibble(b) << 4), i);
            odd.add(nibble(a >> 1) | (nibble(b >> 1) << 4), i);
        }
        even.write(ecc.data() + step * 6);
        odd.write(ecc.data() + step * 6 + 3);
        data += eccStep;
    }
    return ecc;
}

bool ipaq210NandImage(const uint8_t* image, size_t size, std::vector<uint8_t>& flash, std::string& error) {
    using namespace ipaq210Nand;
    if (image && size >= 6 && std::memcmp(image, "Rar!\x1a\x07", 6) == 0) {
        error = "Extract HPImage.bin from the iPAQ 210 firmware archive first";
        return false;
    }
    if (image && size != imageBytes && size >= pageData && size % pageData == 0 &&
        image[510] == 0x55 && image[511] == 0xaa) {
        error = "The iPAQ 210 needs HPImage.bin with boot blocks and NAND spare data. Logical flash captures cannot boot.";
        return false;
    }
    if (!image || size != imageBytes || !hasTim(image) || !hasFlashStore(image)) {
        error = "This isn't the iPAQ 210 HPImage.bin update";
        return false;
    }
    for (size_t offset = 0; offset < imageBytes; offset += pageSize) {
        const auto* spare = image + offset + pageData;
        if (spare[0] != 0xff || spare[1] != 0xff ||
            !std::all_of(spare + eccOffset, spare + pageSpare, [](uint8_t byte) { return byte == 0xff; })) {
            error = "HPImage.bin has unexpected NAND bad-block marks or ECC bytes";
            return false;
        }
    }

    std::vector<uint8_t> imported(flashBytes, 0xff);
    std::copy_n(image, imageBytes, imported.data());
    for (size_t offset = 0; offset < imageBytes; offset += pageSize) {
        auto* page = imported.data() + offset;
        if (std::all_of(page, page + pageData, [](uint8_t byte) { return byte == 0xff; })) continue;
        const auto ecc = calculatePageEcc(page);
        std::copy(ecc.begin(), ecc.end(), page + pageData + eccOffset);
    }
    flash.swap(imported);
    error.clear();
    return true;
}
