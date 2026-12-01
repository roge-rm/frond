#include "hplx_firmware.h"

#include <cassert>
#include <cstring>
#include <vector>

namespace {

void put32(std::vector<uint8_t>& rom, size_t at, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) rom[at + i] = uint8_t(value >> (8 * i));
}

}  // namespace

int main() {
    constexpr size_t header = 0x9066ac;
    constexpr size_t entry = header + 0x54 + 116 * 32;
    constexpr size_t name = 0x433ff3;
    constexpr char module[] = "hplib.dll";

    std::vector<uint8_t> rom(9471656);
    put32(rom, 0, 0x00090009);
    put32(rom, 4, 0x0009d001);
    put32(rom, 8, 0x0009402b);
    put32(rom, 12, 0x8000b578);
    put32(rom, header + 8, 0x80000000);
    put32(rom, header + 12, 0x809086a8);
    put32(rom, header + 16, 125);
    put32(rom, header + 48, 146);
    put32(rom, entry + 16, 0x80433ff3);
    put32(rom, entry + 20, 0x80785264);
    put32(rom, entry + 24, 0x807852c4);
    std::memcpy(rom.data() + name, module, sizeof(module));

    const auto detect = [&] { return HpLx::firmwareSize(rom.data(), rom.size()); };
    assert(!HpLx::firmwareSize(nullptr, rom.size()));
    assert(!HpLx::firmwareSize(rom.data(), rom.size() - 1));
    assert(detect() == HpLx::romBytes);

    const auto rejectsWord = [&](size_t at, uint32_t bad, uint32_t original) {
        put32(rom, at, bad);
        assert(!detect());
        put32(rom, at, original);
    };
    rejectsWord(8, 0, 0x0009402b);
    rejectsWord(header + 8, 0x0c000000, 0x80000000);
    rejectsWord(header + 12, 0xffffffff, 0x809086a8);
    rejectsWord(header + 16, 0xffffffff, 125);
    rejectsWord(entry + 16, 0x7ffffffc, 0x80433ff3);
    rejectsWord(entry + 16, 0x809086a7, 0x80433ff3);
    rejectsWord(entry + 20, 0x809086a8, 0x80785264);

    rom[name + sizeof(module) - 1] = 'x';
    assert(!detect());
    rom[name + sizeof(module) - 1] = 0;

    rom.push_back(0xff);
    assert(!detect());
    rom.resize(32u << 20, 0xff);
    assert(detect() == HpLx::romBytes);
    rom[HpLx::romBytes] = 0;
    assert(!detect());
    rom[HpLx::romBytes] = 0xff;
    rom.back() = 0;
    assert(!detect());
}
