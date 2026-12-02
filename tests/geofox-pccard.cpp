#include "geofox_pccard.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>

int main() {
    using Sector = std::array<uint8_t, CfAta::sectorBytes>;
    Sector disk{};
    for (unsigned i = 0; i < disk.size(); ++i) disk[i] = uint8_t(i);

    GeofoxPcCard socket;
    const CfAta::Bus bus{
        1, true, true, &disk,
        [](void* context, uint32_t lba, uint8_t* data) {
            assert(lba == 0);
            std::memcpy(data, static_cast<Sector*>(context)->data(), CfAta::sectorBytes);
            return true;
        },
        [](void* context, uint32_t lba, const uint8_t* data) {
            assert(lba == 0);
            std::memcpy(static_cast<Sector*>(context)->data(), data, CfAta::sectorBytes);
            return true;
        },
        [](void*) { return true; },
        nullptr
    };

    const auto read = [&](uint32_t offset, unsigned bytes = 1) {
        std::array<uint8_t, 4> data{};
        assert(socket.access(offset, bytes, false, data.data()));
        return uint32_t(data[0]) | uint32_t(data[1]) << 8 |
               uint32_t(data[2]) << 16 | uint32_t(data[3]) << 24;
    };
    const auto write = [&](uint32_t offset, uint8_t value) {
        assert(socket.access(offset, 1, true, &value));
    };
    constexpr auto common = GeofoxPcCard::windowSize;
    constexpr auto io8 = 2 * common;
    constexpr auto io16 = 3 * common;

    assert(socket.status() == 0x06);
    assert(socket.attach(bus));
    assert(!socket.attach(bus));
    assert(socket.status() == 0x10 && !socket.powered());
    assert(read(0) == 0xff);
    socket.setPins({true, true});
    assert(socket.powered() && !socket.ready());
    assert(read(0) == 0xff);
    socket.setPins({true, false});
    assert(socket.status() == 0xf0 && socket.ready());
    assert(read(0, 4) == 0xff03ff01);
    assert(read(common + 7) == 0x50 && read(io8 + 7) == 0xff);

    write(CfConfig::base, 0x41);
    assert(read(CfConfig::base) == 0x41);
    write(io8 + 2, 1);
    write(io8 + 3, 0);
    assert(read(io16 + 0x02000000, 4) == 1);
    write(io8 + 6, 0xe0);
    write(io8 + 7, 0x20);
    assert(socket.interrupt() && (socket.status() & 0x80) == 0);
    assert((read(io8 + 7) & 8) && !socket.interrupt());
    for (unsigned i = 0; i < disk.size(); i += 2) {
        assert(read(io16, 4) == (uint32_t(disk[i]) | uint32_t(disk[i + 1]) << 8));
    }
    assert(read(common + 7) == 0xff);

    write(io8 + 2, 1);
    write(io8 + 3, 0);
    write(io8 + 7, 0x30);
    for (unsigned i = 0; i < disk.size(); i += 2) {
        uint8_t data[]{uint8_t(i ^ 0xff), uint8_t((i + 1) ^ 0xff), 0xaa, 0xbb};
        assert(socket.access(io16, 4, true, data));
    }
    for (unsigned i = 0; i < disk.size(); ++i) assert(disk[i] == uint8_t(i ^ 0xff));
    write(io8 + 2, 1);
    write(io8 + 3, 0);
    write(io8 + 7, 0x30);
    socket.setWriteProtected(true);
    assert(read(io8 + 7) & 1);

    socket.setPins({false, false});
    assert(socket.status() == 0x11);
    socket.setPins({true, false});
    assert(read(CfConfig::base) == 0);
    socket.reset();
    assert(socket.present() && !socket.powered());
    socket.detach();
    assert(socket.status() == 0x06 && !socket.interrupt());
}
