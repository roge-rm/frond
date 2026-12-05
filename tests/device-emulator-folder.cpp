#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>

#include "device_emulator_folder.h"
#include "s3c2442_machine.h"

using namespace deviceEmulator;

namespace {

struct Scratch {
    std::filesystem::path path;
    Scratch() {
        std::random_device random;
        path = std::filesystem::temp_directory_path() / ("frond-folder-" + std::to_string(random()));
        assert(std::filesystem::create_directory(path));
    }
    ~Scratch() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

constexpr uint32_t packetAddress = 0x30010000, bufferAddress = 0x30020000;
constexpr size_t packetSize = 0x42c;

struct Request {
    std::array<uint8_t, packetSize> bytes{};
    Request() { put16(0, packetSize); }

    uint16_t get16(size_t offset) const {
        return uint16_t(bytes[offset]) | (uint16_t(bytes[offset + 1]) << 8);
    }
    uint32_t get32(size_t offset) const {
        return uint32_t(get16(offset)) | (uint32_t(get16(offset + 2)) << 16);
    }
    void put16(size_t offset, uint16_t value) {
        bytes[offset] = uint8_t(value);
        bytes[offset + 1] = uint8_t(value >> 8);
    }
    void put32(size_t offset, uint32_t value) {
        put16(offset, uint16_t(value));
        put16(offset + 2, uint16_t(value >> 16));
    }
    void putPath(std::u16string_view path, bool second = false) {
        const size_t offset = second ? 0x224 : 0x22;
        assert(path.size() <= 255);
        put16(offset, uint16_t(path.size() * 2));
        for (size_t i = 0; i < path.size(); ++i) put16(offset + 2 + i * 2, path[i]);
        put16(offset + 2 + path.size() * 2, 0);
    }
    std::u16string name() const {
        std::u16string result;
        const size_t length = get16(0x22) / 2;
        assert(length <= 255);
        for (size_t i = 0; i < length; ++i) result.push_back(get16(0x24 + i * 2));
        return result;
    }
};

}  // namespace

int main() {
    Scratch scratch;
    std::string error;
    auto machine = S3c2442Machine::create(S3c2442Options::forDeviceEmulator(), error);
    assert(machine);
    FolderSharing share;
    assert(!share.available());
    assert(share.execute(*machine, 0, 4) == 1);
    assert(share.setRoot(scratch.path, error) && share.available());
    assert(share.execute(*machine, 0, 4) == 0);
    assert(share.execute(*machine, 0, 21) == 0x10000);

    Request packet;
    const auto command = [&](uint32_t op) {
        assert(machine->loadRam(packetAddress, packet.bytes.data(), packet.bytes.size()));
        const auto result = share.execute(*machine, packetAddress, op);
        const auto* data = machine->sdramSpan(packetAddress, packet.bytes.size());
        assert(data);
        std::copy_n(data, packet.bytes.size(), packet.bytes.data());
        return result;
    };
    assert(share.execute(*machine, 0x2fffffff, 6) == 31);
    packet.put16(0, 0);
    packet.putPath(u"not-created");
    assert(command(5) == 31 && !std::filesystem::exists(scratch.path / "not-created"));

    packet = {};
    assert(command(11) == 0);
    assert(packet.get32(0x10) <= packet.get32(0x14) && packet.get32(0x14));
    packet.putPath(u"\\Documents");
    assert(command(12) == 0);
    packet.putPath(u"\\Documents\\Field note.txt");
    assert(command(5) == 0 && command(5) == 80);

    packet.putPath(u"\\DOCUMENTS\\field note.txt");
    packet.put16(0x1e, 0x42);
    assert(command(6) == 0);
    const uint8_t contents[] = {'F', 'r', 'o', 'n', 'd'};
    assert(machine->loadRam(bufferAddress, contents, sizeof contents));
    packet.put32(0x14, 0);
    packet.put32(0x18, bufferAddress);
    packet.put32(0x10, sizeof contents);
    assert(command(8) == 0 && packet.get32(0x10) == sizeof contents);
    assert(command(19) == 0 && packet.get32(0x14) == sizeof contents && packet.get32(0x10) == sizeof contents);
    assert(packet.get16(0x1e) == 0x42);
    assert(packet.name() == u"\\DOCUMENTS\\field note.txt");

    packet.put32(0x14, 2);
    packet.put32(0x10, 9);
    packet.put32(0x18, 0x20000000);
    assert(command(7) == 31);
    packet.put32(0x18, bufferAddress);
    assert(command(7) == 0 && packet.get32(0x10) == 3);
    assert(std::memcmp(machine->sdramSpan(bufferAddress, 3), "ond", 3) == 0);
    packet.put32(0x14, 4);
    assert(command(9) == 0 && packet.get32(0x10) == 4);
    assert(command(10) == 0 && command(10) == 6);

    packet.putPath(u"\\Documents\\Field note.txt");
    packet.putPath(u"\\Documents\\Renamed.txt", true);
    assert(command(15) == 0);
    packet = {};
    packet.put32(4, UINT32_MAX);
    packet.put16(8, UINT16_MAX);
    packet.putPath(u"\\Documents\\Renamed.txt");
    assert(command(17) == 0 && packet.get32(0x10) == 4);
    assert(!(packet.get16(0x1c) & 0x10));
    packet.put16(0x1c, 0x21);
    assert(command(14) == 0 && command(17) == 0 && (packet.get16(0x1c) & 1));
    packet.put16(0x1c, 0x20);
    assert(command(14) == 0);

    packet = {};
    packet.put32(4, 2);
    packet.putPath(u"\\Documents\\*.*");
    assert(command(17) == 0 && packet.name() == u"Renamed.txt");
    packet.put16(8, 1);
    assert(command(17) == 18);

    packet.putPath(u"\\Documents\\Renamed.txt");
    packet.put16(0x1e, 0x40);
    assert(command(6) == 0);
    share.reset();
    assert(share.available() && command(19) == 6);
    assert(command(16) == 0);
    packet.putPath(u"\\Documents");
    assert(command(13) == 0 && !std::filesystem::exists(scratch.path / "Documents"));
    packet = {};
    packet.putPath(u"Old.txt");
    packet.put16(0x1e, 0x42);
    assert(command(5) == 0 && command(6) == 0);
    const auto stale = packet.get16(0xa);
    assert(stale == 0);

    Scratch second;
    assert(share.setRoot(second.path, error));
    packet.putPath(u"New.txt");
    assert(command(5) == 0 && command(6) == 0);
    const auto current = packet.get16(0xa);
    assert(current == 1);
    packet.put16(0xa, stale);
    packet.put32(0x10, sizeof contents);
    packet.put32(0x18, bufferAddress);
    assert(command(7) == 6 && command(8) == 6);
    assert(std::filesystem::file_size(second.path / "New.txt") == 0);
    assert(command(10) == 0);

    assert(command(6) == 0 && packet.get16(0xa) == stale);
    const auto saved = share.liveHandles();
    assert(saved == 3);
    share.restoreHandles(saved);
    assert(share.available() && share.liveHandles() == saved);
    assert(command(19) == 6 && command(6) == 0 && packet.get16(0xa) == 2);
    packet.put16(0xa, current);
    assert(command(7) == 6 && command(8) == 6 && command(10) == 0);
    assert(command(6) == 0 && packet.get16(0xa) == current);
    share.reset();
    assert(share.liveHandles() == 0 && command(6) == 0 && packet.get16(0xa) == 0);

    assert(share.setRoot({}, error) && !share.available() && share.liveHandles() == 1);
    assert(command(7) == 1);
    packet.put16(0, 0);
    assert(command(10) == 1 && share.liveHandles() == 1);
    packet.put16(0, packetSize);
    assert(command(10) == 0 && share.liveHandles() == 0);
    assert(command(10) == 1);
    assert(share.setRoot(second.path, error) && command(6) == 0 && packet.get16(0xa) == 0);
    assert(command(10) == 0);
    std::puts("device emulator folder: ok");
}
