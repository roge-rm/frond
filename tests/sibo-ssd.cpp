#include "sibo_ssd.h"

#include <cassert>
#include <iostream>
#include <optional>
#include <random>

namespace {

struct Bus {
    sibo::Ssd& pack;

    void control(uint8_t value) { pack.transmit(sibo::SerialSlave::Frame::control, value); }
    void data(uint8_t value) { pack.transmit(sibo::SerialSlave::Frame::data, value); }
    void setVpp(bool enabled) {
        control(0x87);
        data(enabled ? 0x10 : 0);
    }
    void address(uint32_t value) {
        control(0x93);
        for (unsigned i = 0; i < 4; ++i) {
            data(value & 0xff);
            value >>= 8;
        }
    }
    void write(uint32_t at, uint8_t value) {
        address(at);
        control(0x80);
        data(value);
    }
    uint8_t read(uint32_t at) {
        address(at);
        control(0xc0);
        return pack.receive();
    }
};

}

int main() {
    const auto root = std::filesystem::path("sibo-ssd-" + std::to_string(std::random_device{}()));
    assert(std::filesystem::create_directory(root));
    const auto ramFile = root / "ram.frondssd";
    const auto flash1 = root / "flash1.frondssd";
    const auto flash2 = root / "flash2.frondssd";
    std::string error;
    std::vector<uint8_t> ram(256 << 10);
    const std::vector<uint8_t> rom(1 << 20);
    sibo::Asic9 asic(ram, rom, 256 << 10);
    std::optional<sibo::Ssd> pack;
    const auto insert = [&](const auto& file) {
        pack.emplace(asic);
        assert(pack->load(file, error));
    };

    assert(!sibo::Ssd::create(ramFile, sibo::SsdType::ram, 64, error));
    assert(!sibo::Ssd::create(ramFile, sibo::SsdType::ram, 256, error));
    assert(sibo::Ssd::create(ramFile, sibo::SsdType::ram, 128, error));
    assert(!sibo::Ssd::create(ramFile, sibo::SsdType::ram, 128, error));
    assert(sibo::Ssd::create(flash1, sibo::SsdType::flash1, 256, error));
    assert(sibo::Ssd::create(flash2, sibo::SsdType::flash2, 2048, error));

    insert(ramFile);
    sibo::Ssd second(asic);
    assert(!second.load(ramFile, error));
    Bus bus{*pack};
    bus.control(0x46);
    assert(pack->receive() == 0x03);
    bus.write(0xfe, 0x57);
    bus.write(0xff, 0x80);
    bus.address(0xfe);
    bus.control(0xd0);
    assert(pack->receive() == 0x57);
    assert(pack->receive() == 0x80);
    bus.control(0x42);
    assert(pack->receive() == 0x03);
    bus.control(0x93);
    bus.data(0);
    bus.data(0);
    bus.control(0xd0);
    for (unsigned i = 0; i < 254; ++i) assert(pack->receive() == 0);
    assert(pack->receive() == 0x57);
    assert(pack->receive() == 0x80);
    assert(pack->receive() == 0);
    assert(pack->flush(error));
    const auto backupFile = ramFile.string() + ".bak";
    bus.write(0xfd, 0x77);
    assert(pack->flush(error));
    sibo::Ssd backup(asic);
    assert(backup.load(backupFile, error));
    Bus original{backup};
    assert(original.read(0xfd) == 0 && original.read(0xfe) == 0);
    insert(ramFile);
    assert(bus.read(0xfe) == 0x57);
    bus.address(0x0f);
    bus.control(0x82);
    bus.control(0x90);
    bus.data(0x10);
    bus.data(0x11);
    assert(bus.read(0x10) == 0x10 && bus.read(0x11) == 0x11);

    insert(flash1);
    bus.control(0x46);
    assert(pack->receive() == 0x2b);
    bus.write(0, 0x90);
    assert(bus.read(0) == 0x89 && bus.read(1) == 0xb4);
    bus.write(0, 0xff);
    bus.write(0, 0x40);
    bus.write(0, 0);
    assert(bus.read(0) == 0xff);
    bus.setVpp(true);
    bus.write(0, 0x40);
    bus.write(0, 0xa5);
    assert(pack->writePending());
    asic.advanceCpu(sibo::Asic9::oscillatorHz / 1000);
    bus.write(0, 0xc0);
    assert(bus.read(0) == 0xa5);
    assert(pack->receive() == 0xa5);
    bus.control(0x82);
    bus.control(0xc0);
    assert(pack->receive() == 0xff);
    bus.write(0, 0x40);
    bus.write(0, 0xff);
    asic.advanceCpu(sibo::Asic9::oscillatorHz / 1000);
    assert(bus.read(0) == 0xa5);
    bus.write(0, 0x20);
    bus.write(0, 0x20);
    asic.advanceCpu(sibo::Asic9::oscillatorHz);
    assert(bus.read(0) == 0xff);
    assert(pack->flush(error));

    insert(flash2);
    bus.control(0x46);
    assert(pack->receive() == 0x4e);
    const uint32_t secondChip = 1u << 20;
    bus.write(secondChip, 0x90);
    assert(bus.read(secondChip) == 0x89 && bus.read(secondChip | 1) == 0xa2);
    assert(bus.read(0) == 0xff);
    bus.setVpp(true);
    bus.write(secondChip, 0x40);
    bus.write(secondChip, 0x12);
    assert(bus.read(secondChip) == 0);
    asic.advanceCpu(sibo::Asic9::oscillatorHz / 1000);
    assert(bus.read(secondChip) == 0x80);
    bus.write(secondChip, 0xff);
    assert(bus.read(secondChip) == 0x12);
    bus.write(secondChip, 0x20);
    bus.write(secondChip, 0xd0);
    assert(bus.read(secondChip) == 0);
    asic.advanceCpu(sibo::Asic9::oscillatorHz);
    bus.write(secondChip, 0xff);
    assert(bus.read(secondChip) == 0xff);

    pack.reset();
    std::filesystem::remove_all(root);
    std::cout << "SIBO RAM and both flash SSD types passed\n";
}
