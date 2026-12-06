#include "device_emulator_firmware.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>
#include <vector>

#define ZLIB_CONST
#include <zlib.h>

#include "sync/Sha256.h"

namespace deviceEmulator {
namespace {

using View = std::string_view;
using Bytes = std::vector<uint8_t>;

constexpr uint32_t recordBase = 0x80040000;
constexpr uint32_t wm5Base = 0x80070000;
constexpr uint32_t flatBase = 0x88000000;
constexpr uint32_t flatXip = 0x88030000;
constexpr size_t flatSize = maxImageSize;
constexpr uint32_t norWindow = 128u << 20;
constexpr size_t maxPackage = 512u << 20;
constexpr std::string_view recordMagic = "B000FF\n";
constexpr std::string_view compoundMagic{"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8};

constexpr ImageProfile profiles[] = {
    {"ppc2003se", "Pocket PC 2003 SE (ARM, Device Emulator).bin",
     "7c4b6f77c70bd25d267300fb7975446057f700120d4df428bb6bf948bcdfd552",
     Os::pocketPc2003Se, Edition::pocketPc, Model::classic, 240, 320, 96, 64},
    // WM5 Pocket PC SDK: screen, dpi and Memory from the SDK's Properties.xml, portrait skins.
    {"wm5-qvga", "PPC_USA.bin",
     "7e5476179912538d9ce1bd4e03fadb966e4e4e3f5cf7213e98c69b487376d840",
     Os::mobile5, Edition::pocketPc, Model::classic, 240, 320, 96, 128},
    {"wm5-phone-qvga", "PPC_USA_GSM_VR.BIN",
     "aaf7a885b86a01a8de79b3afb10e8bc37525d253e5638d31709187ee52bec8db",
     Os::mobile5, Edition::pocketPc, Model::phone, 240, 320, 96, 128},
    {"wm5-vga", "PPC_USA_VGA.bin",
     "771d977faf8c6a8c9045fdde429190f65ce92f708cd2e71049a51b8b4fd86cd4",
     Os::mobile5, Edition::pocketPc, Model::classic, 480, 640, 192, 128},
    {"wm5-phone-vga", "PPC_USA_GSM_VGA_VR.BIN",
     "80687af1897df96a028687a278f49d2e37b7411e5efabd531c8a2ac603574a8b",
     Os::mobile5, Edition::pocketPc, Model::phone, 480, 640, 192, 128},
    {"wm6pro-square-320", "PPC_USA_GSM_QVGA_VR.BIN",
     "bf9fc940abc70460208cb4c27b695ff48fee454e58108145f8f12874037dfd67",
     Os::mobile6, Edition::professional, Model::phone, 320, 320, 128, 128},
    {"wm6pro-classic", "PPC_USA.BIN",
     "b6ca519070e84da0bf6886fb3bde606ce098a0cfaffff436b8faf46a9a580bf7",
     Os::mobile6, Edition::professional, Model::classic, 240, 320, 96, 128},
    {"wm6pro-square-vga", "PPC_USA_GSM_VGA_SQUARE_VR.BIN",
     "0d6492f34640a0b8f671a139b8d5e3a15233960ee2a2c7c2af8a69f4470ad449",
     Os::mobile6, Edition::professional, Model::phone, 480, 480, 192, 128},
    {"wm6pro-vga", "PPC_USA_GSM_VGA_VR.BIN",
     "a63fc18bc78ad2dcef33252eaf501e681214139b40cda5876dc77a7e754851f6",
     Os::mobile6, Edition::professional, Model::phone, 480, 640, 192, 128},
    {"wm6pro-square", "PPC_USA_GSM_SQUARE_VR.BIN",
     "a90e61b48372488dac976da11eae0f88e5f24ccdba383fc3cbb380aa63b1c2dc",
     Os::mobile6, Edition::professional, Model::phone, 240, 240, 96, 128},
    {"wm6pro-qvga", "PPC_USA_GSM_VR.BIN",
     "1ff9af8a42d852a6d2290a1872cecc5451e671872fa37f0f1d1f6c8aa482df3a",
     Os::mobile6, Edition::professional, Model::phone, 240, 320, 96, 128},
    {"wm61pro-square-320", "PPC_USA_GSM_QVGA_VR.BIN",
     "faaff4b84c1c1a8cf5e6c6fd9c73a20c578f9d8392c2d7e52862d1b5e5071882",
     Os::mobile61, Edition::professional, Model::phone, 320, 320, 128, 128},
    {"wm61pro-classic", "PPC_USA.BIN",
     "f0edb98d7c3461931ae5fdf5b3740a6178aadb22ce40010cd9ff22f85b1f1911",
     Os::mobile61, Edition::professional, Model::classic, 240, 320, 96, 128},
    {"wm61pro-square-vga", "PPC_USA_GSM_VGA_SQUARE_VR.BIN",
     "aec2586e40be4f19482a00a8558f763636e9c421a1c4d7110be6555ef0b9d94a",
     Os::mobile61, Edition::professional, Model::phone, 480, 480, 192, 128},
    {"wm61pro-wqvga", "ppc-phone-240x400.bin",
     "5b00fe0ab99137729a41a7f3273b0abe5747c40c6c211da1c3efb638b2a6cba0",
     Os::mobile61, Edition::professional, Model::phone, 240, 400, 96, 128},
    {"wm61pro-vga", "PPC_USA_GSM_VGA_VR.BIN",
     "ac065627eeefc786a3b97c885f93cbd85185d0b878e7939c3b711d820ed325c5",
     Os::mobile61, Edition::professional, Model::phone, 480, 640, 192, 128},
    {"wm61pro-wvga", "ppc-phone-480x800.bin",
     "7334f87ba0025506d5bf4900c81a6bbe56d26ad041e111a0f58de240a1fbef9b",
     Os::mobile61, Edition::professional, Model::phone, 480, 800, 192, 128},
    {"wm61pro-square", "PPC_USA_GSM_SQUARE_VR.BIN",
     "4ce97f9410742291f6d6e6a28d99bf723226b1f0f98db6a24d87305ee37784fb",
     Os::mobile61, Edition::professional, Model::phone, 240, 240, 96, 128},
    {"wm61pro-qvga", "PPC_USA_GSM_VR.BIN",
     "5ba40f9fc76c0ef8685418bb60d58c0c7491b86f05924d2260cdc637ba8e8079",
     Os::mobile61, Edition::professional, Model::phone, 240, 320, 96, 128},
    {"wm6std-qvga", "SP_USA_GSM_QVGA_VR.bin",
     "a8caba22e8f9aa4f7ad3972249a04883b39c79e03d1b975d777510f4544e07cb",
     Os::mobile6, Edition::standard, Model::phone, 240, 320, 131, 128},
    {"wm6std-qvga-landscape", "SP_USA_GSM_QVGA_LS_VR.bin",
     "8b35be3002874c5bb7c75113f78b4a5f286327cc83e071d8ed87b7ad18aafa09",
     Os::mobile6, Edition::standard, Model::phone, 320, 240, 131, 128},
    {"wm6std-176x220", "SP_USA_GSM_VR.bin",
     "292202671b0655df051d4c84d57aad5e49612eca9982e931b17b49956480e51e",
     Os::mobile6, Edition::standard, Model::phone, 176, 220, 96, 128},
    {"wm653pro-square-320", "PPC_USA_GSM_QVGA_VR.BIN",
     "861e1a453bc3f45a24038d70fb40062966a74ad80411ad7626afcd77e3434df2",
     Os::mobile653, Edition::professional, Model::phone, 320, 320, 128, 256},
    {"wm653pro-square-vga", "PPC_USA_GSM_VGA_SQUARE_VR.BIN",
     "7d5cf810de9c6f6edbfa687b0edd525f6fd0ac760f0dbc6402f79036692e9320",
     Os::mobile653, Edition::professional, Model::phone, 480, 480, 192, 256},
    {"wm653pro-wvga", "PPC_USA_GSM_WVGA_VR.BIN",
     "a29e5fcd288f3f86b45933becc23844b44e16a50a6344e71eeb9bf2fb0ad1515",
     Os::mobile653, Edition::professional, Model::phone, 480, 800, 192, 256},
    {"wm653pro-vga", "PPC_USA_GSM_VGA_VR.BIN",
     "8b2209f26a527fc13642791b3c3253fbe1f9e45e87cc437a343e05ba4077dc10",
     Os::mobile653, Edition::professional, Model::phone, 480, 640, 192, 256},
    {"wm653pro-wqvga", "PPC_USA_GSM_WQVGA_VR.BIN",
     "518efcd8b04f2fd08af8bd42ad64afa406478f69b86f150b715814612c909165",
     Os::mobile653, Edition::professional, Model::phone, 240, 400, 192, 256},
    {"wm653pro-fwvga", "PPC_USA_GSM_FWVGA_VR.BIN",
     "5cda2ad6646ad42d9e30316150158d00b0ccacb6f63de8cff3d467732fd655b6",
     Os::mobile653, Edition::professional, Model::phone, 480, 854, 192, 256},
    {"wm653pro-qvga", "PPC_USA_GSM_VR.BIN",
     "af7087ff0a2154c45acac0a2030552f0177fa8fe86abf7f60da5069ac15c4a0b",
     Os::mobile653, Edition::professional, Model::phone, 240, 320, 96, 256},
    {"wm614pro-square-320", "PPC_USA_GSM_QVGA_VR.BIN",
     "75d45b3166d4420f5f5b712e6771e90154d9c162843866b48d1c764fc65920a5",
     Os::mobile614, Edition::professional, Model::phone, 320, 320, 128, 128},
    {"wm614pro-classic", "PPC_USA.BIN",
     "58f4a7791267c5132779328483616880134ba29fd6128c4342c30925ffa0148b",
     Os::mobile614, Edition::professional, Model::classic, 240, 320, 96, 128},
    {"wm614pro-square-vga", "PPC_USA_GSM_VGA_SQUARE_VR.BIN",
     "aae0c07d7a94a629f58aef073cd7d2fa37cc04fd477be8347898a502de3d48f4",
     Os::mobile614, Edition::professional, Model::phone, 480, 480, 192, 128},
    {"wm614pro-wvga", "PPC_USA_GSM_480x800.BIN",
     "6b25b8180928c2083fa02347642a0726198c1ee02859c1dadb126f5ef8a0e787",
     Os::mobile614, Edition::professional, Model::phone, 480, 800, 192, 128},
    {"wm614pro-wqvga", "PPC_USA_GSM_240x400.BIN",
     "6c324827eeb03cba950a7468328c6e816d2d6ae6689bc737a17e53e008981d62",
     Os::mobile614, Edition::professional, Model::phone, 240, 400, 96, 128},
    {"wm614pro-vga", "PPC_USA_GSM_VGA_VR.BIN",
     "6658d05c26a2f000fd37762f12633c078f033004e9e0ec1c8388b7278d7d9799",
     Os::mobile614, Edition::professional, Model::phone, 480, 640, 192, 128},
    {"wm614pro-square", "PPC_USA_GSM_SQUARE_VR.BIN",
     "fe6a3b08ae4797121beb54a4381e98c59dad07f8ac334ee4373bc5bb2786ae60",
     Os::mobile614, Edition::professional, Model::phone, 240, 240, 96, 128},
    {"wm614pro-qvga", "PPC_USA_GSM_VR.BIN",
     "e1e4abc97d507eb513adeebc88ce6a556dc346e48eb8de090587194fbc64f98d",
     Os::mobile614, Edition::professional, Model::phone, 240, 320, 96, 128},
    {"wm65pro-square-320", "PPC_USA_GSM_320x320_VR.BIN",
     "2423865f380c82561444589ce4b463836e117f625df3da04506d4e23113324b1",
     Os::mobile65, Edition::professional, Model::phone, 320, 320, 128, 128},
    {"wm65pro-qvga", "PPC_USA_GSM_VR.BIN",
     "d11ef5e9cd21811a19c9074af4b66ebc464eb98b8304adc55280b2196660efaf",
     Os::mobile65, Edition::professional, Model::phone, 240, 320, 96, 128},
    {"wm65pro-wvga-landscape", "PPC_USA_GSM_WVGA_VR.BIN",
     "9ec1cc0b7558d9ac5ea34012a2f3bd258f48a178085de29eb581fc6922465a5f",
     Os::mobile65, Edition::professional, Model::phone, 800, 480, 192, 128},
    {"wm65pro-vga", "PPC_USA_GSM_VGA_VR.BIN",
     "de1c38c99d37fba55a106c1fa332167b65035593345522bee1a1db80076d10a1",
     Os::mobile65, Edition::professional, Model::phone, 480, 640, 192, 128},
    {"wm65pro-wqvga", "PPC_USA_GSM_WQVGA_VR.BIN",
     "c48e280fe8bedd7d78454903de59f07c920cefe3da0418f16493aab14f024848",
     Os::mobile65, Edition::professional, Model::phone, 240, 400, 96, 128},
};

#define FROND_CUSTOM(edition, name, w, h, dpi) \
    {"custom-" name "-" #w "x" #h, "", "", Os::custom, Edition::edition, Model::classic, w, h, dpi, customRamMib}
#define FROND_CUSTOM_SIZES(edition, name)                                                                           \
    FROND_CUSTOM(edition, name, 176, 220, 96), FROND_CUSTOM(edition, name, 240, 240, 96),                            \
        FROND_CUSTOM(edition, name, 240, 320, 96), FROND_CUSTOM(edition, name, 240, 400, 96),                        \
        FROND_CUSTOM(edition, name, 320, 240, 96), FROND_CUSTOM(edition, name, 320, 320, 128),                       \
        FROND_CUSTOM(edition, name, 480, 480, 192), FROND_CUSTOM(edition, name, 480, 640, 192),                      \
        FROND_CUSTOM(edition, name, 480, 800, 192), FROND_CUSTOM(edition, name, 480, 854, 192),                      \
        FROND_CUSTOM(edition, name, 800, 480, 192)
constexpr ImageProfile customProfiles[] = {
    FROND_CUSTOM_SIZES(pocketPc, "pocketpc"),
    FROND_CUSTOM_SIZES(standard, "smartphone"),
};
#undef FROND_CUSTOM_SIZES
#undef FROND_CUSTOM

struct Invalid {
    const char* message;
};

void Require(bool condition, const char* message) {
    if (!condition) throw Invalid{message};
}

constexpr auto badRom = "The input is not a supported Microsoft Device Emulator ARM image.";
constexpr auto otherBoard = "The Windows CE image does not target Microsoft Device Emulator.";
constexpr auto badMsi = "The SDK MSI has an invalid compound file or is missing sdkfiles.cab.";
constexpr auto badCab = "The SDK cabinet is damaged or uses an unsupported format.";

View AsView(const Bytes& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

uint32_t Little(View bytes, size_t offset, size_t width, const char* error) {
    Require(offset <= bytes.size() && width <= bytes.size() - offset, error);
    uint32_t result = 0;
    for (size_t i = width; i > 0; --i) result = (result << 8) | uint8_t(bytes[offset + i - 1]);
    return result;
}

struct Section {
    uint32_t address;
    View bytes;
};

class Rom {
public:
    explicit Rom(View bytes) {
        if (bytes.substr(0, recordMagic.size()) != recordMagic) {
            Require(bytes.size() >= 0x30048, badRom);
            sections.push_back({flatBase, bytes});
            xip = flatXip;
            return;
        }

        const auto start = Little(bytes, 7, 4, badRom);
        const auto length = Little(bytes, 11, 4, badRom);
        const uint64_t end = uint64_t(start) + length;
        Require(start >= 0x80000000 && length && length <= norWindow && end <= (uint64_t(1) << 32), badRom);
        xip = start;
        record = true;
        bytes.remove_prefix(15);

        while (bytes.size() >= 12) {
            const auto address = Little(bytes, 0, 4, badRom);
            const auto size = Little(bytes, 4, 4, badRom);
            const auto checksum = Little(bytes, 8, 4, badRom);
            bytes.remove_prefix(12);
            if (!address) {
                Require(!checksum && bytes.empty() && size >= start && size < end && !sections.empty(), badRom);
                std::sort(sections.begin(), sections.end(), [](const Section& a, const Section& b) {
                    return a.address < b.address;
                });
                for (size_t i = 1; i < sections.size(); ++i)
                    Require(uint64_t(sections[i - 1].address) + sections[i - 1].bytes.size() <= sections[i].address, badRom);
                Require(!(size & 3) && !Read(size, 4).empty(), badRom);
                entry = size;
                return;
            }
            Require(address >= start && address < end && size && size <= end - address &&
                    size <= bytes.size() && sections.size() < 65536, badRom);
            const auto data = bytes.substr(0, size);
            uint32_t sum = 0;
            for (unsigned char byte : data) sum += byte;
            Require(sum == checksum, "The Microsoft Device Emulator BIN record checksum is invalid.");
            sections.push_back({address, data});
            bytes.remove_prefix(size);
        }
        throw Invalid{badRom};
    }

    View Read(uint32_t address, size_t count) const {
        const auto next = std::upper_bound(sections.begin(), sections.end(), address,
                                           [](uint32_t value, const Section& s) { return value < s.address; });
        if (next == sections.begin()) return {};
        const auto& section = *std::prev(next);
        const size_t offset = address - section.address;
        if (offset > section.bytes.size() || count > section.bytes.size() - offset) return {};
        return section.bytes.substr(offset, count);
    }

    const std::vector<Section>& Sections() const { return sections; }

    bool HasBoardMarkers() const {
        constexpr char16_t oal[] = u"Microsoft DeviceEmulator";
        std::array<char, (std::size(oal) - 1) * 2> wide{};
        for (size_t i = 0; i + 1 < std::size(oal); ++i) wide[2 * i] = char(oal[i]);

        // OEMAddressTable: the ROM runs from SDRAM on 2003 SE and WM5, from NOR on WM 6.x.
        // 2003 SE maps 32 MiB of SDRAM at 0x32000000 and the bus at 0x08000000; WM5 maps 64 MiB at 0x30000000.
        std::vector<std::vector<uint32_t>> layouts;
        const std::vector<uint32_t> buses = {0x84000000, 0x10000000, 32, 0x86000000, 0x18000000, 32};
        auto layout = [&](std::vector<uint32_t> ram, std::vector<uint32_t> nor) {
            ram.insert(ram.end(), buses.begin(), buses.end());
            ram.insert(ram.end(), nor.begin(), nor.end());
            layouts.push_back(std::move(ram));
        };
        if (record) {
            layout({0x80000000, 0x32000000, 32, 0x82000000, 0x08000000, 32}, {0x88000000, 0x20000000, 32});
            layout({0x80000000, 0x30000000, 64}, {0x88000000, 0x20000000, 32});
            // CE 6 platform builds load into SDRAM and map NOR like WM 6.x.
            layout({0x80000000, 0x30000000, 64}, {0x88000000, 0, 96});
        } else {
            layout({0x80000000, 0x30000000, 64}, {0x88000000, 0, 96});
        }
        std::vector<std::string> mappings;
        for (const auto& values : layouts) {
            std::string table;
            for (auto value : values)
                for (unsigned i = 0; i < 4; ++i) table.push_back(char(value >> (8 * i)));
            mappings.push_back(std::move(table));
        }
        bool haveOal = false, haveTable = false;
        for (const auto& section : sections) {
            const uint32_t base = record ? xip : flatBase;
            if (section.address - base >= 0x400000) break;
            const auto prefix = section.bytes.substr(0, 0x400000 - (section.address - base));
            haveOal |= prefix.find(View(wide.data(), wide.size())) != View::npos ||
                       prefix.find("Microsoft DeviceEmulator") != View::npos;
            for (const auto& mapping : mappings) {
                for (auto at = prefix.find(mapping); at != View::npos && !haveTable; at = prefix.find(mapping, at + 1))
                    haveTable = (section.address + at) % 4 == 0;
            }
            if (haveOal && haveTable) return true;
        }
        return false;
    }

    uint32_t entry = 0;
    uint32_t xip = 0;
    bool record = false;

private:
    std::vector<Section> sections;
};

View ReadRomHeader(const Rom& rom) {
    Require(rom.xip <= UINT32_MAX - 0x40, badRom);
    const auto signature = rom.Read(rom.xip + 0x40, 8);
    Require(signature.substr(0, 4) == "ECEC", badRom);
    const auto headerAddress = Little(signature, 4, 4, badRom);
    const auto header = rom.Read(headerAddress, 84);
    const auto first = Little(header, 8, 4, badRom);
    const auto end = Little(header, 12, 4, badRom);
    Require(first == rom.xip && headerAddress >= first && headerAddress < end &&
            end - headerAddress >= header.size() && !rom.Read(end - 1, 1).empty(), badRom);
    return header;
}

void CheckRom(View bytes) {
    const Rom rom(bytes);
    // 2003 SE (ARMv4) loads at 0x80040000, WM5 (ARMv4I) at 0x80070000.
    const auto header = ReadRomHeader(rom);
    const auto cpu = Little(header, 68, 2, badRom);
    Require(cpu != 0x014c, "The SDK image is for x86. Microsoft Device Emulator requires ARM.");
    Require(rom.record ? (cpu == 0x01c0 && rom.xip == recordBase) || (cpu == 0x01c2 && rom.xip == wm5Base)
                       : cpu == 0x01c2, badRom);
    Require(rom.HasBoardMarkers(), otherBoard);
    if (!rom.record)
        Require(bytes.size() == flatSize && uint8_t(bytes[3]) == 0xea, badRom);
}

// A custom image: record images only, loaded at 0x80000000-0x8fffffff in a layout PlanRecordImage can place.
void CheckCustomRom(View bytes) {
    Require(bytes.substr(0, recordMagic.size()) == recordMagic, badRom);
    const Rom rom(bytes);
    const auto header = ReadRomHeader(rom);
    const auto cpu = Little(header, 68, 2, badRom);
    Require(cpu != 0x014c, "The image is for x86. Microsoft Device Emulator requires ARM.");
    Require((cpu == 0x01c0 || cpu == 0x01c2) && rom.xip >= 0x80000000 && rom.xip < 0x90000000, badRom);
    Require(rom.HasBoardMarkers(), otherBoard);
}

// The kernel module's subsystem version: nk.exe's e32 header, found through the ROM's table of contents.
std::string KernelName(View bytes) {
    const Rom rom(bytes);
    const auto header = ReadRomHeader(rom);
    const auto headerAddress = Little(rom.Read(rom.xip + 0x44, 4), 0, 4, badRom);
    const auto modules = Little(header, 16, 4, badRom);
    for (uint32_t i = 0; i < modules && i < 1024; ++i) {
        const auto entry = rom.Read(headerAddress + 84 + 32 * i, 32);
        if (entry.size() < 32) break;
        const auto name = rom.Read(Little(entry, 16, 4, badRom), 7);
        if (name.size() < 7 || name.substr(0, 7) != View("nk.exe\0", 7)) continue;
        const auto e32 = rom.Read(Little(entry, 20, 4, badRom), 16);
        if (e32.size() < 16) break;
        const auto major = Little(e32, 12, 2, badRom), minor = Little(e32, 14, 2, badRom);
        if (major < 3 || major > 9 || minor > 99) break;
        return "Windows CE " + std::to_string(major) + "." + std::to_string(minor);
    }
    return "Windows CE";
}

class CompoundFile {
public:
    explicit CompoundFile(std::ifstream& input, size_t size) : input(input) {
        std::array<char, 512> header{};
        Read(0, header.data(), header.size());
        const View bytes(header.data(), header.size());
        const auto version = Little(bytes, 26, 2, badMsi);
        const auto shift = Little(bytes, 30, 2, badMsi);
        Require(bytes.substr(0, 8) == compoundMagic && Little(bytes, 28, 2, badMsi) == 0xfffe &&
                ((version == 3 && shift == 9) || (version == 4 && shift == 12)), badMsi);
        sectorSize = size_t{1} << shift;
        Require(size >= 2 * sectorSize && size % sectorSize == 0, badMsi);
        sectors = size / sectorSize - 1;
        directory = Little(bytes, 48, 4, badMsi);

        const size_t fatCount = Little(bytes, 44, 4, badMsi);
        const size_t difatCount = Little(bytes, 72, 4, badMsi);
        const size_t entries = sectorSize / 4;
        Require(fatCount > 0 && fatCount <= (sectors + entries - 1) / entries &&
                difatCount <= (fatCount + entries - 2) / (entries - 1), badMsi);
        std::vector<uint32_t> fatSectors;
        for (size_t i = 0; i < 109 && fatSectors.size() < fatCount; ++i)
            fatSectors.push_back(Little(bytes, 76 + 4 * i, 4, badMsi));
        auto difat = Little(bytes, 68, 4, badMsi);
        Bytes buffer(sectorSize);
        for (size_t i = 0; i < difatCount; ++i) {
            Require(fatSectors.size() < fatCount, badMsi);
            ReadSector(difat, buffer.data());
            for (size_t j = 0; j + 1 < entries && fatSectors.size() < fatCount; ++j)
                fatSectors.push_back(Little(AsView(buffer), 4 * j, 4, badMsi));
            difat = Little(AsView(buffer), sectorSize - 4, 4, badMsi);
        }
        Require(fatSectors.size() == fatCount && (!difatCount || difat == endOfChain || difat == freeSector), badMsi);
        fat.reserve(fatCount * entries);
        for (const auto index : fatSectors) {
            ReadSector(index, buffer.data());
            for (size_t i = 0; i < entries; ++i)
                fat.push_back(Little(AsView(buffer), 4 * i, 4, badMsi));
        }
        Require(fat.size() >= sectors, badMsi);
        for (const auto index : fatSectors) Require(fat[index] == fatSector, badMsi);
    }

    Bytes ReadSdkCabinet() {
        Bytes buffer(sectorSize);
        auto index = directory;
        // MSI encodes pairs of [0-9A-Za-z_.] characters into UTF-16 directory names.
        constexpr std::u16string_view encodedCabinet = u"\u41f6\u426e\u43ec\u45a8\u41be\u4164"; // sdkfiles.cab
        for (size_t count = 0; index != endOfChain && count < sectors; ++count) {
            ReadSector(index, buffer.data());
            for (size_t offset = 0; offset < sectorSize; offset += 128) {
                const auto entry = AsView(buffer).substr(offset, 128);
                if (entry[66] != 2 || Little(entry, 64, 2, badMsi) != (encodedCabinet.size() + 1) * 2)
                    continue;
                bool matches = true;
                for (size_t i = 0; i < encodedCabinet.size(); ++i)
                    matches &= Little(entry, i * 2, 2, badMsi) == encodedCabinet[i];
                if (!matches) continue;
                const size_t length = Little(entry, 120, 4, badMsi);
                Require(Little(entry, 124, 4, badMsi) == 0 && length >= 4096 && length <= maxPackage &&
                        (length + sectorSize - 1) / sectorSize <= sectors, badMsi);
                return ReadStream(Little(entry, 116, 4, badMsi), length);
            }
            index = fat[index];
        }
        throw Invalid{badMsi};
    }

private:
    static constexpr uint32_t freeSector = 0xffffffff;
    static constexpr uint32_t endOfChain = 0xfffffffe;
    static constexpr uint32_t fatSector = 0xfffffffd;
    std::ifstream& input;
    size_t sectorSize = 0, sectors = 0;
    uint32_t directory = 0;
    std::vector<uint32_t> fat;

    void Read(size_t offset, void* data, size_t length) {
        Require(bool(input.seekg(offset)) && bool(input.read(static_cast<char*>(data), length)), badMsi);
    }

    void ReadSector(uint32_t index, uint8_t* buffer) {
        Require(index < sectors, badMsi);
        Read((size_t(index) + 1) * sectorSize, buffer, sectorSize);
    }

    Bytes ReadStream(uint32_t index, size_t length) {
        Bytes stream(length);
        size_t written = 0;
        while (written < length) {
            Require(index < sectors, badMsi);
            const auto first = index;
            size_t run = 1;
            while (run * sectorSize < length - written && index + 1 < sectors && fat[index] == index + 1) {
                ++index;
                ++run;
            }
            const auto bytes = std::min(length - written, run * sectorSize);
            Read((size_t(first) + 1) * sectorSize, stream.data() + written, bytes);
            written += bytes;
            index = fat[index];
        }
        Require(index == endOfChain, badMsi);
        return stream;
    }
};

struct CabinetMember {
    size_t offset, size;
};

class MsZip {
public:
    MsZip() { Require(inflateInit2(&stream, -MAX_WBITS) == Z_OK, badCab); }
    ~MsZip() { inflateEnd(&stream); }
    MsZip(const MsZip&) = delete;
    MsZip& operator=(const MsZip&) = delete;

    View Decode(View packed, size_t size) {
        Require(packed.substr(0, 2) == "CK" && size && size <= output.size(), badCab);
        Require(inflateReset(&stream) == Z_OK, badCab);
        if (historySize)
            Require(inflateSetDictionary(&stream, history.data(), historySize) == Z_OK, badCab);
        stream.next_in = reinterpret_cast<const Bytef*>(packed.data() + 2);
        stream.avail_in = packed.size() - 2;
        stream.next_out = output.data();
        stream.avail_out = size;
        Require(inflate(&stream, Z_FINISH) == Z_STREAM_END && stream.avail_in == 0 &&
                stream.total_out == size, badCab);

        const size_t keep = std::min(historySize, history.size() - size);
        std::memmove(history.data(), history.data() + historySize - keep, keep);
        std::copy_n(output.begin(), size, history.begin() + keep);
        historySize = keep + size;
        return {reinterpret_cast<const char*>(output.data()), size};
    }

private:
    z_stream stream{};
    std::array<uint8_t, 32768> output{}, history{};
    size_t historySize = 0;
};

void VisitImage(View bytes, const ImageVisitor& visit) {
    std::string error;
    const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
    const auto* profile = Identify(data, bytes.size(), error);
    if (!profile) throw error;
    Require(visit(*profile, data, bytes.size()), "Microsoft Device Emulator import was cancelled.");
}

void ImportCabinet(View cab, const ImageVisitor& visit) {
    Require(cab.substr(0, 4) == "MSCF" && Little(cab, 8, 4, badCab) == cab.size() &&
            Little(cab, 24, 2, badCab) == 0x0103 && Little(cab, 26, 2, badCab) == 1 &&
            Little(cab, 30, 2, badCab) == 0 && Little(cab, 42, 2, badCab) == 1, badCab);
    const size_t fileCount = Little(cab, 28, 2, badCab);
    const size_t blockCount = Little(cab, 40, 2, badCab);
    const size_t blockStart = Little(cab, 36, 4, badCab);
    size_t position = Little(cab, 16, 4, badCab);
    Require(position >= 44 && position <= blockStart && blockStart <= cab.size(), badCab);
    std::vector<CabinetMember> images;
    for (size_t i = 0; i < fileCount; ++i) {
        Require(position <= blockStart && blockStart - position >= 17, badCab);
        const size_t size = Little(cab, position, 4, badCab);
        const size_t offset = Little(cab, position + 4, 4, badCab);
        Require(Little(cab, position + 8, 2, badCab) == 0, badCab);
        const auto name = cab.substr(position + 16, blockStart - position - 16);
        const auto end = name.find('\0');
        Require(end != View::npos && end != 0 && end <= 255, badCab);
        position += 17 + end;
        // SDK cabinets name files by MSI keys, sometimes truncating the extension.
        // Every surveyed MSI ROM fills the 96 MiB flash and is identified by its bytes.
        if (size == flatSize) images.push_back({offset, size});
    }
    Require(!images.empty() && images.size() <= 8, "The SDK MSI contains no supported set of Microsoft Device Emulator images.");
    std::sort(images.begin(), images.end(), [](const CabinetMember& a, const CabinetMember& b) {
        return a.offset < b.offset;
    });
    const uint64_t expandedLimit = uint64_t(blockCount) * 32768;
    uint64_t end = 0;
    for (const auto& image : images) {
        Require(image.offset >= end && uint64_t(image.offset) + image.size <= expandedLimit, badCab);
        end = uint64_t(image.offset) + image.size;
    }

    MsZip inflater;
    Bytes image(flatSize);
    size_t imageIndex = 0, written = 0;
    uint64_t expanded = 0;
    position = blockStart;
    for (size_t block = 0; block < blockCount; ++block) {
        const size_t packedSize = Little(cab, position + 4, 2, badCab);
        const size_t size = Little(cab, position + 6, 2, badCab);
        position += 8;
        Require(packedSize <= cab.size() - position, badCab);
        const auto bytes = inflater.Decode(cab.substr(position, packedSize), size);
        position += packedSize;

        while (imageIndex < images.size() && images[imageIndex].offset < expanded + size) {
            const auto& member = images[imageIndex];
            const auto begin = std::max<uint64_t>(member.offset, expanded);
            const auto finish = std::min<uint64_t>(uint64_t(member.offset) + member.size, expanded + size);
            const auto part = bytes.substr(begin - expanded, finish - begin);
            std::copy(part.begin(), part.end(), image.begin() + written);
            written += part.size();
            if (written < member.size) break;
            VisitImage(AsView(image), visit);
            ++imageIndex;
            written = 0;
        }
        expanded += size;
    }
    Require(imageIndex == images.size(), badCab);
}

uint32_t RomPhysical(uint32_t address, uint32_t ramStart) {
    if (ramStart >= 0x92000000) return address + 0x6e000000u;
    if (ramStart >= 0x8c000000) return address - 0x4e000000u;

    // The addition wraps in the 32-bit address space when a VA maps to NOR.
    const uint32_t nor = address + 0x78000000u;
    return ramStart >= 0x80000000 && nor < norWindow ? nor : address - 0x50000000u;
}

bool HasVideoArgs(const Rom& rom) {
    constexpr View magic("\x34\xde\x12\xde", 4);
    for (const auto& section : rom.Sections()) {
        if (section.address - rom.xip >= 0x400000) break;
        for (auto at = section.bytes.find(magic); at != View::npos; at = section.bytes.find(magic, at + 1))
            if ((section.address + at) % 4 == 0) return true;
    }
    return false;
}

BootImage PlanRecordImage(View bytes) {
    const Rom rom(bytes);
    const auto header = ReadRomHeader(rom);
    const auto cpu = Little(header, 68, 2, badRom);
    Require(cpu == 0x01c0 || cpu == 0x01c2, badRom);
    const auto ramStart = Little(header, 20, 4, badRom);

    // 2003 SE and CE 5 builds run from SDRAM at 0x32000000 with the bus at 0x08000000 (RomPhysical).
    // Only 2003 SE's OAL reads the BOOT mailbox; the others look for the 0xde12de34 block.
    BootImage boot{RomPhysical(rom.entry, ramStart), cpu == 0x01c0 || (ramStart >= 0x8c000000 && ramStart < 0x92000000), {}};
    boot.videoArgs = !boot.record || HasVideoArgs(rom);
    boot.spans.reserve(rom.Sections().size());
    for (const auto& section : rom.Sections()) {
        const uint32_t physical = RomPhysical(section.address, ramStart);
        const uint32_t last = section.address + uint32_t(section.bytes.size() - 1);
        Require(uint64_t(physical) + section.bytes.size() - 1 == RomPhysical(last, ramStart), badRom);
        boot.spans.push_back({physical, reinterpret_cast<const uint8_t*>(section.bytes.data()), section.bytes.size()});
    }
    return boot;
}

BootImage PlanFlatImage(View bytes) {
    Require(bytes.size() >= 8 && bytes.size() <= norWindow, badRom);
    size_t entry = 0;
    while (entry < bytes.size() - 4 && bytes[entry] == 0) ++entry;
    Require((entry & 3) == 0 && uint8_t(bytes[entry + 3]) == 0xea, badRom);
    // The whole file loads at zero, including the bytes before the entry.
    return {uint32_t(entry), false, {{0, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()}}};
}

} // namespace

const ImageProfile* FindImage(std::string_view id) {
    for (const auto& profile : profiles)
        if (id == profile.id) return &profile;
    for (const auto& profile : customProfiles)
        if (id == profile.id) return &profile;
    return nullptr;
}

const ImageProfile* CustomImage(Edition edition, unsigned width, unsigned height) {
    for (const auto& profile : customProfiles)
        if (profile.edition == edition && profile.width == width && profile.height == height) return &profile;
    return nullptr;
}

const std::vector<ScreenSize>& CustomScreenSizes() {
    static const std::vector<ScreenSize> sizes = [] {
        std::vector<ScreenSize> list;
        for (const auto& profile : customProfiles)
            if (profile.edition == Edition::pocketPc) list.push_back({profile.width, profile.height});
        return list;
    }();
    return sizes;
}

bool IsCustomImage(const uint8_t* data, size_t size, std::string& error) {
    error.clear();
    try {
        Require(data && size && size <= flatSize, badRom);
        const View bytes{reinterpret_cast<const char*>(data), size};
        CheckCustomRom(bytes);
        PlanRecordImage(bytes);
        return true;
    } catch (const Invalid& invalid) {
        error = invalid.message;
    }
    return false;
}

std::string CustomImageName(const uint8_t* data, size_t size) {
    try {
        if (data && size >= recordMagic.size()) return KernelName({reinterpret_cast<const char*>(data), size});
    } catch (const Invalid&) {
    }
    return "Windows CE";
}

Os KeyboardOs(const ImageProfile& profile, const uint8_t* data, size_t size) {
    if (profile.os != Os::custom) return profile.os;
    const auto name = CustomImageName(data, size);
    constexpr std::string_view prefix = "Windows CE ";
    if (name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0 && name[prefix.size()] >= '3' &&
        name[prefix.size()] <= '4' && name.size() > prefix.size() + 1 && name[prefix.size() + 1] == '.')
        return Os::pocketPc2003Se;
    return profile.os;
}

std::string OtherImageId(const uint8_t* data, size_t size) {
    return "other-" + frondSync::Sha256Hex(data, size).substr(0, 16);
}

bool IsOtherImageId(std::string_view id) {
    constexpr std::string_view prefix = "other-";
    return id.size() == prefix.size() + 16 && id.substr(0, prefix.size()) == prefix &&
           id.find_first_not_of("0123456789abcdef", prefix.size()) == std::string_view::npos;
}

bool HasStorageVariable(const uint8_t* data, size_t size) {
    if (FindStorageSize(data, size)) return true;
    BootImage boot;
    std::string error;
    if (!data || size < recordMagic.size() || View(reinterpret_cast<const char*>(data), recordMagic.size()) != recordMagic ||
        !PlanBoot(data, size, boot, error) || boot.record)
        return false;
    // The SDRAM records the board searches (Board::create), at VA = PA + 0x50000000.
    std::vector<StorageSegment> segments;
    for (const auto& span : boot.spans) segments.push_back({span.physical + 0x50000000u, span.data, span.size});
    size_t index = 0, offset = 0;
    return !segments.empty() && FindStorageVariable(segments, index, offset);
}

const ImageProfile* FindImageByHash(std::string_view sha256) {
    for (const auto& profile : profiles)
        if (sha256 == profile.sha256) return &profile;
    return nullptr;
}

const ImageProfile* FindImageByOtherId(std::string_view id) {
    if (!IsOtherImageId(id)) return nullptr;
    const auto hash = id.substr(6);
    for (const auto& profile : profiles)
        if (View(profile.sha256).substr(0, hash.size()) == hash) return &profile;
    return nullptr;
}

const ImageProfile* FindInstalledImage(std::string_view id) {
    if (const auto* image = FindImage(id)) return image;
    return FindImageByOtherId(id);
}

bool IsCustomImageId(std::string_view id) {
    return IsOtherImageId(id) && !FindImageByOtherId(id);
}

bool IsImageCandidate(const uint8_t* prefix, size_t prefixSize, size_t imageSize) {
    if (!prefix || imageSize > flatSize || prefixSize < 4) return false;
    return (imageSize == flatSize && prefix[3] == 0xea) ||
           View(reinterpret_cast<const char*>(prefix), prefixSize).substr(0, recordMagic.size()) == recordMagic;
}

std::string ImageLabel(const ImageProfile& profile) {
    const char* version = "";
    switch (profile.os) {
        case Os::pocketPc2003Se: version = "Pocket PC 2003 SE"; break;
        case Os::mobile5: version = "Windows Mobile 5"; break;
        case Os::mobile6: version = "Windows Mobile 6"; break;
        case Os::mobile61: version = "Windows Mobile 6.1"; break;
        case Os::mobile614: version = "Windows Mobile 6.1.4"; break;
        case Os::mobile65: version = "Windows Mobile 6.5"; break;
        case Os::mobile653: version = "Windows Mobile 6.5.3"; break;
        case Os::custom:
            return std::string(profile.edition == Edition::standard ? "Other image, Smartphone keys" : "Other image") +
                   " (" + std::to_string(profile.width) + " × " + std::to_string(profile.height) + ")";
    }
    const char* edition = profile.os == Os::mobile5 ? (profile.model == Model::phone ? " Pocket PC Phone" : " Pocket PC") :
                          profile.edition == Edition::pocketPc ? "" :
                          profile.edition == Edition::standard ? " Standard" :
                          profile.model == Model::classic ? " Classic" : " Professional";
    return std::string(version) + edition + " (" + std::to_string(profile.width) + " × " +
           std::to_string(profile.height) + ")";
}

DisplayMode ImageDisplayMode(const ImageProfile& profile) {
    switch ((profile.width << 16) | profile.height) {
        case (176 << 16) | 220: return DisplayMode::mode_176x220;
        case (240 << 16) | 240: return DisplayMode::mode_240x240;
        case (240 << 16) | 400: return DisplayMode::mode_240x400;
        case (320 << 16) | 240: return DisplayMode::mode_320x240;
        case (320 << 16) | 320: return DisplayMode::mode_320x320;
        case (480 << 16) | 480: return DisplayMode::mode_480x480;
        case (480 << 16) | 640: return DisplayMode::mode_480x640;
        case (480 << 16) | 800: return DisplayMode::mode_480x800;
        case (480 << 16) | 854: return DisplayMode::mode_480x854;
        case (800 << 16) | 480: return DisplayMode::mode_800x480;
        default: return DisplayMode::mode_240x320;
    }
}

// The WM5 phone images run fakeril.dll, which never opens COM1.
bool HasCellular(const ImageProfile& profile) {
    return profile.model == Model::phone && profile.os != Os::pocketPc2003Se && profile.os != Os::mobile5 &&
           profile.os != Os::mobile653;
}

bool HasStorageSetting(const ImageProfile& profile) {
    switch (profile.os) {
        case Os::mobile5:
        case Os::mobile6:
        case Os::mobile61:
        case Os::mobile614:
        case Os::mobile65:
        case Os::mobile653: return true;
        default: return false;
    }
}

unsigned StorageReserveMib(const ImageProfile& profile) {
    return profile.os == Os::mobile5 ? 128 : 64;
}

const ImageProfile* Identify(const uint8_t* data, size_t size, std::string& error) {
    error.clear();
    try {
        Require(data && size && size <= flatSize, badRom);
        CheckRom({reinterpret_cast<const char*>(data), size});
        const auto sha256 = frondSync::Sha256Hex(data, size);
        if (const auto* profile = FindImageByHash(sha256)) return profile;
        error = "The Microsoft Device Emulator image has no known image profile.";
    } catch (const Invalid& invalid) {
        error = invalid.message;
    }
    return nullptr;
}

bool PlanBoot(const uint8_t* data, size_t size, BootImage& boot, std::string& error) {
    error.clear();
    try {
        Require(data && size >= 4 && size <= maxPackage, badRom);
        const View bytes{reinterpret_cast<const char*>(data), size};
        boot = bytes.substr(0, recordMagic.size()) == recordMagic ? PlanRecordImage(bytes) : PlanFlatImage(bytes);
        return true;
    } catch (const Invalid& invalid) {
        error = invalid.message;
    }
    return false;
}

bool Import(const std::string& path, const ImageVisitor& visit, std::string& error) {
    error.clear();
    try {
        Require(bool(visit), "No Microsoft Device Emulator import callback was provided.");
        std::ifstream input(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
        Require(bool(input), "Could not open the Microsoft Device Emulator image or SDK MSI.");
        const auto size = input.tellg();
        Require(size >= 8 && size <= std::streamoff(maxPackage), "The Microsoft Device Emulator input size is invalid.");
        std::array<char, 8> header{};
        Require(bool(input.seekg(0)) && bool(input.read(header.data(), header.size())), badRom);
        if (View(header.data(), header.size()) == compoundMagic) {
            CompoundFile msi(input, size);
            ImportCabinet(AsView(msi.ReadSdkCabinet()), visit);
        } else {
            Require(size <= std::streamoff(flatSize), badRom);
            Bytes bytes(static_cast<size_t>(size));
            Require(bool(input.seekg(0)) && bool(input.read(reinterpret_cast<char*>(bytes.data()), size)), badRom);
            VisitImage(AsView(bytes), visit);
        }
        return true;
    } catch (const Invalid& invalid) {
        error = invalid.message;
    } catch (const std::string& message) {
        error = message;
    }
    return false;
}

} // namespace deviceEmulator
