#include <cassert>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string_view>

#include "device_emulator_files.h"

using namespace deviceEmulatorFiles;
using Bytes = std::vector<uint8_t>;

namespace {
void put16(Bytes& bytes, size_t offset, uint16_t value) {
    bytes.at(offset) = uint8_t(value);
    bytes.at(offset + 1) = uint8_t(value >> 8);
}

void put32(Bytes& bytes, size_t offset, uint32_t value) {
    put16(bytes, offset, uint16_t(value));
    put16(bytes, offset + 2, uint16_t(value >> 16));
}

void putName(Bytes& bytes, size_t offset, std::u16string_view name) {
    for (char16_t ch : name) {
        put16(bytes, offset, ch);
        offset += 2;
    }
}

void checkXpress() {
    const auto decode = [](const Bytes& packed, size_t size) {
        Bytes out(size);
        assert(decodeXpress(packed.data(), packed.size(), out.data(), out.size()));
        return out;
    };
    assert(decode({0, 0, 0, 0, 'a', 'b'}, 2) == Bytes({'a', 'b'}));
    assert(decode({0, 0, 0, 0x20, 'a', 'b', 9, 0}, 6) == Bytes({'a', 'b', 'a', 'b', 'a', 'b'}));

    // Two matches share the length byte. The second uses its high nibble.
    assert(decode({0, 0, 0, 0x60, 'a', 7, 0, 0xa4, 7, 0}, 35) == Bytes(35, 'a'));
    assert(decode({0, 0, 0, 0x40, 'a', 7, 0, 15, 3}, 29) == Bytes(29, 'a'));
    assert(decode({0, 0, 0, 0x40, 'a', 7, 0, 15, 255, 0x2c, 1}, 304) == Bytes(304, 'a'));
    assert(decode({0, 0, 0, 0x40, 'a', 7, 0, 15, 255, 0, 0, 0, 0, 1, 0}, 65540) ==
           Bytes(65540, 'a'));
    Bytes flags(4);
    flags.insert(flags.end(), 32, 'b');
    flags.insert(flags.end(), {0, 0, 0, 0x80, 0, 0});
    assert(decode(flags, 35) == Bytes(35, 'b'));

    Bytes output(20);
    for (const Bytes& bad : {Bytes{0}, Bytes{0, 0, 0, 0}, Bytes{0, 0, 0, 0x80, 0, 0},
                             Bytes{0, 0, 0, 0x40, 'a', 7, 0},
                             Bytes{0, 0, 0, 0x40, 'a', 7, 0, 15, 255, 12, 0}}) {
        assert(!decodeXpress(bad.data(), bad.size(), output.data(), output.size()));
    }
    const Bytes overrun{0, 0, 0, 0x40, 'a', 6, 0};
    assert(!decodeXpress(overrun.data(), overrun.size(), output.data(), 5));
}

void checkImgfs() {
    Bytes partition(0x21000);
    const Bytes header{
        0xf8, 0xac, 0x2c, 0x9d, 0xe3, 0xd4, 0x2b, 0x4d, 0xbd, 0x30, 0x91, 0x6e, 0xd8, 0x4f, 0x31, 0xdc,
        1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0x34, 0, 0, 0, 0x40, 0, 0, 0, 0, 0x10, 0, 0,
        0, 0x10, 0, 0, 'X', 'P', 'R', 0,
    };
    std::copy(header.begin(), header.end(), partition.begin());
    put32(partition, 0x1000, 0x2f5314ce);
    put32(partition, 0x1004, 0xf000);
    put32(partition, 0x10000, 0x2f5314ce);

    // The plain file crosses the NOR sector information between the erase blocks.
    const size_t entry = 0x10008;
    put32(partition, entry, 0xfffff6fe);
    put16(partition, entry + 12, 8);
    put16(partition, entry + 14, 2);
    put32(partition, entry + 20, 0x10200);
    put32(partition, entry + 24, 4);
    put32(partition, entry + 44, 0x10300);
    put32(partition, entry + 48, 8);
    put32(partition, 0x11200, 0xfffffefb);
    putName(partition, 0x11204, u"test.txt");
    put16(partition, 0x11300, 4);
    put16(partition, 0x11302, 4);
    put32(partition, 0x11304, 0x1dffe);
    partition[0x1effe] = 't';
    partition[0x1efff] = 'e';
    partition[0x20000] = 's';
    partition[0x20001] = 't';

    const size_t module = 0x1008;
    put32(partition, module, 0xfffffefe);
    put32(partition, module + 8, 0x10340);
    put16(partition, module + 12, 3);
    putName(partition, module + 16, u"mod");
    put32(partition, 0x11340, 0xfffff6fd);
    putName(partition, 0x11350, u"S000");
    put32(partition, 0x11358, 12);
    put32(partition, 0x1135c, 0x10400);
    put32(partition, 0x11360, 8);
    const Bytes packed{0, 0, 0, 0x40, 'a', 7, 0, 1};
    put16(partition, 0x11400, packed.size());
    put16(partition, 0x11402, 12);
    put32(partition, 0x11404, 0x10408);
    std::copy(packed.begin(), packed.end(), partition.begin() + 0x11408);

    const auto image = Imgfs::open(partition.data(), partition.size());
    assert(image);
    const auto entries = image->entries();
    assert(entries && entries->size() == 2);
    assert((*entries)[0].name == u"mod" && (*entries)[0].sections.size() == 1);
    assert((*entries)[0].sections[0].name == u"S000");
    assert(image->read((*entries)[0].sections[0].stream) == Bytes(12, 'a'));
    assert((*entries)[1].name == u"test.txt");
    assert(image->read((*entries)[1].stream) == Bytes({'t', 'e', 's', 't'}));
    put16(partition, entry + 14, 0);
    put32(partition, entry + 20, 0x10204);
    const auto rawNames = image->entries();
    assert(rawNames && (*rawNames)[1].name == u"test.txt");
    assert(!image->read({12, 0x10400, 9}));
    assert(!image->read({13, 0x10400, 8}));
    put32(partition, 0x11404, 0xffffffff);
    assert(!image->read((*entries)[0].sections[0].stream));
    put32(partition, 0x11348, 0x10340);
    assert(!image->entries());
    put32(partition, 0x11348, 0);
    put32(partition, 0x10004, 0x1000);
    assert(!image->entries());
    Bytes sharedNames(0x2000);
    std::copy(header.begin(), header.end(), sharedNames.begin());
    put32(sharedNames, 0x1000, 0x2f5314ce);
    putName(sharedNames, 0x80, std::u16string(260, u'a'));
    for (size_t pos = 0x1008; pos + 0x34 <= sharedNames.size(); pos += 0x34) {
        put32(sharedNames, pos, 0xfffff6fe);
        put16(sharedNames, pos + 12, 260);
        put32(sharedNames, pos + 20, 0x80);
    }
    const auto shared = Imgfs::open(sharedNames.data(), sharedNames.size());
    assert(shared && !shared->entries());

    // Keep a single entry and exceed the per-name limit.
    std::fill(sharedNames.begin() + 0x103c, sharedNames.end(), 0);
    put16(sharedNames, 0x1014, 261);
    assert(!shared->entries());
    put16(sharedNames, 0x1014, 260);
    const auto oneName = shared->entries();
    assert(oneName && oneName->size() == 1 && oneName->front().name.size() == 260);

    partition[0x2c] = 'L';
    assert(!Imgfs::open(partition.data(), partition.size()));
}

void checkCeHive() {
    Bytes bytes(0x9000);
    put32(bytes, 0, 0x400);
    put32(bytes, 8, 0x4d494b45);
    put32(bytes, 0x20, bytes.size());
    put32(bytes, 0x1004, 0x2000);
    put32(bytes, 0x5000, 0x20001004);
    put32(bytes, 0x500c, 0x1011);
    put32(bytes, 0x5010, 0x1041);
    put32(bytes, 0x5014, 0x1081);
    put32(bytes, 0x7000, 0x20001004);
    put32(bytes, 0x7008, 1);
    put32(bytes, 0x700c, 0x300d);

    put32(bytes, 0x6010, 0xb0000020);
    put32(bytes, 0x6024, 0x20000001);
    put32(bytes, 0x6040, 0xc0000020);
    put32(bytes, 0x6048, 1);
    put32(bytes, 0x6054, 0x20000400);
    put32(bytes, 0x6058, 8);
    putName(bytes, 0x605c, u"Software");

    put32(bytes, 0x6080, 0xd000001c);
    put32(bytes, 0x6088, 2);
    put16(bytes, 0x6090, 1);
    put16(bytes, 0x6092, 6);
    putName(bytes, 0x6096, u"OK");

    put32(bytes, 0x800c, 0xd000001c);
    put32(bytes, 0x8014, 1024);
    put32(bytes, 0x8018, 0x20000002);
    put16(bytes, 0x801c, 4);
    put16(bytes, 0x801e, 4);
    put16(bytes, 0x8020, 5);
    putName(bytes, 0x8022, u"Count");
    put32(bytes, 0x802c, 27);
    const auto hive = readCeHive(bytes.data(), bytes.size());
    assert(hive && hive->keys.size() == 1 && hive->values.size() == 2);
    assert(hive->roots[2] == 1 && hive->keys.at(1).name == u"Software" && hive->keys.at(1).lastValue == 1024);
    const auto& count = hive->values.at(1024);
    assert(count.name == u"Count" && count.type == 4 && count.previous == 2);
    assert(count.data == Bytes({27, 0, 0, 0}));
    assert(hive->values.at(2).name.empty() && hive->values.at(2).data == Bytes({'O', 0, 'K', 0, 0, 0}));

    assert(!readCeHive(bytes.data(), 0x800b));
    put32(bytes, 0x8018, 0x20000003);
    assert(!readCeHive(bytes.data(), bytes.size()));
    put32(bytes, 0x8018, 0x20000002);
    put16(bytes, 0x8020, 0xffff);
    assert(!readCeHive(bytes.data(), bytes.size()));
    put16(bytes, 0x8020, 5);
    put32(bytes, 0x1004, 0xfffffff0);
    assert(!readCeHive(bytes.data(), bytes.size()));

    // Each record fits alone, but overlapping payloads exceed the hive size.
    put32(bytes, 0x1004, 0x2000);
    for (uint32_t id = 3; id < 50; ++id) {
        const uint32_t offset = 0x6100 + id * 0x20;
        put32(bytes, 0x500c + id * 4, (offset - 0x5000) | 1);
        put32(bytes, offset, 0xd000040c);
        put32(bytes, offset + 8, id);
        put16(bytes, offset + 16, 3);
        put16(bytes, offset + 18, 1024);
    }
    assert(!readCeHive(bytes.data(), bytes.size()));
}

bool checkImage(const char* path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto fileSize = file.tellg();
    if (fileSize <= 0 || fileSize > 0x8000000) return false;
    Bytes bytes(static_cast<size_t>(fileSize));
    if (!file.seekg(0) || !file.read(reinterpret_cast<char*>(bytes.data()), fileSize)) return false;
    for (size_t offset = 0; offset < bytes.size(); offset += 0x10000) {
        const auto imgfs = Imgfs::open(bytes.data() + offset, bytes.size() - offset);
        if (!imgfs) continue;
        const auto entries = imgfs->entries();
        if (!entries || entries->empty()) return false;
        size_t hiveCount = 0;
        for (const auto& entry : *entries) {
            if (entry.name != u"default.hv" && entry.name != u"user.hv") continue;
            const auto data = imgfs->read(entry.stream);
            if (!data || !readCeHive(data->data(), data->size())) return false;
            ++hiveCount;
        }
        return hiveCount == 2;
    }
    return false;
}
}  // namespace

int main(int argc, char** argv) {
    checkXpress();
    checkImgfs();
    checkCeHive();
    for (int i = 1; i < argc; ++i) {
        if (checkImage(argv[i])) continue;
        std::cerr << "Could not read IMGFS or CE hives from " << argv[i] << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "Device Emulator file reader checks passed";
    if (argc > 1) std::cout << " for " << argc - 1 << " ROM fixtures";
    std::cout << '\n';
}
