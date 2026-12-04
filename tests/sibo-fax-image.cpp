#include "sibo_fax_image.h"
#include "sibo_3fax.h"

#include <cassert>
#include <fstream>
#include <iostream>
#include <random>
#include <string_view>

namespace {

std::vector<uint8_t> pack(std::string_view bits, bool lsb) {
    std::vector<uint8_t> bytes((bits.size() + 7) / 8);
    for (size_t i = 0; i < bits.size(); ++i)
        if (bits[i] == '1') bytes[i / 8] |= uint8_t(1u << (lsb ? i % 8 : 7 - i % 8));
    return bytes;
}

uint32_t le(const std::vector<uint8_t>& bytes, size_t at, unsigned size) {
    uint32_t result = 0;
    for (unsigned i = 0; i < size; ++i) result |= uint32_t(bytes.at(at + i)) << (i * 8);
    return result;
}

uint32_t tag(const std::vector<uint8_t>& bytes, uint16_t id) {
    const auto ifd = le(bytes, 4, 4);
    const auto entries = le(bytes, ifd, 2);
    for (unsigned i = 0; i < entries; ++i) {
        const auto at = ifd + 2 + i * 12;
        if (le(bytes, at, 2) == id) return le(bytes, at + 8, 4);
    }
    assert(false);
    return 0;
}

std::vector<uint8_t> read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    assert(file);
    return {std::istreambuf_iterator<char>{file}, {}};
}

void checkTransmitClock() {
    using Frame = sibo::SerialSlave::Frame;
    std::vector<uint8_t> ram(256 * 1024), rom(2 * 1024 * 1024);
    sibo::Asic9 asic(ram, rom, ram.size());
    sibo::ThreeFax fax;
    fax.load(std::vector<uint8_t>(sibo::ThreeFax::romBytes), {});
    fax.connect(asic, 4);
    const auto select = [&](unsigned reg) {
        fax.transmit(Frame::control, 0x83);
        fax.transmit(Frame::data, (reg << 5) | 1);
    };
    const auto write = [&](unsigned reg, uint8_t value) {
        select(reg);
        fax.transmit(Frame::control, 0x80);
        fax.transmit(Frame::data, value);
    };
    const auto read = [&](unsigned reg) {
        select(reg);
        fax.transmit(Frame::control, 0xc0);
        return fax.receive();
    };

    write(3, 0x83);
    write(0, 12);
    write(1, 0);
    write(3, 0x03);
    write(2, 0x01);
    write(1, 0x02);
    assert(read(2) == 0xc2);
    write(0, 'A');
    write(0, 'T');
    assert(read(5) == 0 && read(2) == 0xc1);
    const auto twoCharacters = 20 * sibo::Asic9::oscillatorHz / 9600;
    asic.advance(twoCharacters - 1);
    assert(read(5) == 0 && read(2) == 0xc1);
    asic.advance(1);
    assert(read(5) == 0x60 && read(2) == 0xc2 && read(2) == 0xc1);
}

}

int main() {
    checkTransmitClock();
    namespace fs = std::filesystem;
    const auto root = fs::path("sibo-fax-image-" + std::to_string(std::random_device{}()));
    constexpr std::string_view eol = "000000000001";
    constexpr std::string_view white = "01001101100110101";
    constexpr std::string_view black = "0011010100000011001010000110111";
    const auto encoded = std::string(eol).append(white).append("000").append(eol).append(black);
    auto fax = encoded;
    for (int i = 0; i < 6; ++i) fax.append(eol);

    fs::path first, second, bad;
    assert(sibo::saveFaxPage(root, pack(fax, true), false, first));
    assert(sibo::saveFaxPage(root, pack(encoded, false), true, second));
    assert(first != second && first.extension() == ".tif" && second.extension() == ".tif");

    const auto check = [&](const fs::path& file, unsigned dpi) {
        const auto bytes = read(file);
        assert(le(bytes, 0, 2) == 0x4949 && le(bytes, 2, 2) == 42);
        assert(tag(bytes, 256) == 1728 && tag(bytes, 257) == 2);
        assert(tag(bytes, 258) == 1 && tag(bytes, 259) == 3 && tag(bytes, 266) == 1);
        assert(le(bytes, tag(bytes, 282), 4) == 204);
        assert(le(bytes, tag(bytes, 283), 4) == dpi);
        const auto at = tag(bytes, 273);
        const auto count = tag(bytes, 279);
        assert(at + count == bytes.size());
        assert(std::vector<uint8_t>(bytes.begin() + at, bytes.end()) == pack(encoded, false));
    };
    check(first, 98);
    check(second, 196);

    assert(!sibo::saveFaxPage(root, {}, false, bad));
    assert(!sibo::saveFaxPage(root, pack(std::string(eol).append("00110101").append(eol), true), false, bad));
    assert(!sibo::saveFaxPage(root, pack(fax + "111", false), false, bad));
    assert(!sibo::saveFaxPage(first, pack(fax, true), false, bad));
    assert(bad.empty());
    unsigned files = 0;
    for (const auto& entry : fs::directory_iterator(root)) {
        ++files;
        assert(entry.path() == first || entry.path() == second);
    }
    assert(files == 2);
    fs::remove_all(root);
    std::cout << "SIBO fax Group 3 and TIFF checks passed\n";
}
