#include "rx5915_boot.h"

#include <cstring>
#include <iterator>

#include "rx5915_english.h"
#include "rx5915_image.h"
#include "s3c2442_machine.h"

namespace {
    // The region's first word branches to the entry point.
    constexpr uint32_t branchMask = 0xff000000, branchAlways = 0xea000000;

    struct Setting { uint32_t offset, value; };
    // The values nk's entry code writes, 406.4 MHz at 1:3:6 from the 16.9344 MHz crystal and 48 MHz for USB.
    // It writes them to virtual addresses with the MMU off, so they only count if the loader set them too.
    constexpr Setting clockSettings[] = {
        {0x00, 0x00ffffff}, {0x14, 0x7}, {0x18, 0}, {0x08, 0x1a041}, {0x04, 0x40040},
    };
    // The loader's memory controller table. BWSCON's low bits read back as the boot pins set them.
    constexpr Setting memorySettings[] = {
        {0x00, 0x22111112}, {0x04, 0x640}, {0x08, 0x700}, {0x0c, 0x700}, {0x10, 0x700}, {0x14, 0x700}, {0x18, 0x700},
        {0x1c, 0x18005}, {0x20, 0x18005}, {0x24, 0x9a03e4}, {0x28, 0x81}, {0x2c, 0x30}, {0x30, 0x30},
    };

    // The loader puts every EINT on both edges, clears GSTATUS2 and sets the drive strengths. nk leaves the power key's
    // EINT4 as it finds it.
    constexpr Setting pinSettings[] = {
        {0x88, 0x77777777}, {0x8c, 0x77777777}, {0x90, 0x77777777}, {0xb4, 7}, {0xc4, 0x3fffffff}, {0xc8, 0x3fffffff},
    };
    // The board's revision and the first loader's version, after the boot type, as a real unit has them.
    constexpr uint32_t boardRevision[] = {0x100002, 4};
    constexpr unsigned boardRevisionOffset = 0x4208;

    // The identity page as the loader fills it for every rx5915. iPAQUtil.dll only loads when the model name starts with
    // "HP iPAQ rx59", in either case. What belongs to one unit is left blank: the serial number (0x80), the product
    // number (0x13c) and the asset fields after the language.
    struct Text { uint32_t offset; const char* text; };
    constexpr Text identityTexts[] = {
        {0x20, "hp iPAQ rx5915"}, {0x78, "2.5"}, {0x94, "Hewlett-Packard Company"}, {0xb4, "POCKET PC"},
        {0xd4, "hp iPAQ rx5915"}, {0xe8, "1.0"}, {0xf0, "Samsung SC32442"}, {0x104, "A-Step"}, {0x114, "Toppoly"},
    };
    // The CPU in MHz, the panel's width and height, and the RAM and flash in MB.
    constexpr Setting identityNumbers[] = {{0x110, 400}, {0x128, 240u << 16 | 320}, {0x12c, 64}, {0x130, 2048}};

    // LCIDs by the OAL's language bit, 0 where it stands for more than one.
    constexpr uint16_t languages[] = {
        0x804, 0x404, 0x405, 0x406, 0x413, 0x809, 0x409, 0x40b, 0x40c, 0x407, 0x408, 0x40e, 0x410,
        0x411, 0x412, 0x414, 0x415, 0x416, 0x816, 0x418, 0x419, 0x41b, 0xc0a, 0x41d, 0x41f, 0x401,
    };
    constexpr unsigned allLanguages = 26;
}

unsigned rx5915LanguageBit(uint16_t lcid) {
    for (unsigned i = 0; i < std::size(languages); ++i)
        if (languages[i] == lcid) return i;
    return allLanguages;
}

bool rx5915ReadLoader(const uint8_t* dump, size_t size, Rx5915Loader& loader, std::string& why) {
    rx5915Image::Info info;
    if (rx5915Image::Inspect(dump, size, &info) != rx5915Image::Status::accepted) {
        why = "not the rx5915's OS disk (DSK1)";
        return false;
    }
    Rx5915Loader read;
    read.language = info.language;
    if (!rx5915Image::ReadXip(dump, size, read.xip) || read.xip.size() < 0x2000) {
        why = "the kernel region of DSK1 can't be unpacked";
        return false;
    }
    loader = std::move(read);
    return true;
}

void rx5915LoaderWake(S3c2442Machine& machine) {
    for (const auto& s : clockSettings) machine.clock.write(s.offset, s.value);
    for (const auto& s : memorySettings) machine.memory.write(s.offset, s.value);
    machine.watchdog.write(0, 0);  // off, as at 0x80021060; the chip starts with it running
    const uint32_t type = 2;  // as GSTATUS2 had it, which the loader then clears
    machine.loadRam(rx5915SharedPage + rx5915BootTypeOffset, reinterpret_cast<const uint8_t*>(&type), sizeof type);
    machine.gpio.gstatus[2] = 0;
}

bool rx5915StartKernel(S3c2442Machine& machine, const Rx5915Loader& loader, Rx5915Boot boot,
                       const std::array<uint8_t, 16>& deviceId, bool english, std::string& why) {
    std::vector<uint8_t> patched;
    if (english) {
        patched = loader.xip;
        if (!rx5915English::PatchXip(patched, why)) return false;
    }
    const auto& xip = english ? patched : loader.xip;
    uint32_t first = 0;
    if (loader.xip.size() >= sizeof first) std::memcpy(&first, loader.xip.data(), sizeof first);
    if ((first & branchMask) != branchAlways) {
        why = "the kernel region doesn't start with a branch to its entry";
        return false;
    }
    for (const auto& s : clockSettings) machine.clock.write(s.offset, s.value);
    for (const auto& s : memorySettings) machine.memory.write(s.offset, s.value);
    for (const auto& s : pinSettings) machine.gpio.write(s.offset, s.value, machine.intc);

    // The OAL clears the page, boot type included, unless it starts with the BSP arguments' signature and version.
    // ASSUMPTION "rx5915 device ID": the 16 bytes the OAL takes as the device ID are the flash chip's unique ID.
    std::vector<uint8_t> page(0x4500);
    const uint8_t header[8] = {'A', 'R', 'G', 'S', 1, 0, 1, 0};
    std::memcpy(page.data(), header, sizeof header);
    std::memcpy(page.data() + 8, deviceId.data(), deviceId.size());
    std::memcpy(page.data() + rx5915BootTypeOffset, &boot, 4);
    std::memcpy(page.data() + boardRevisionOffset, boardRevision, sizeof boardRevision);
    std::vector<uint8_t> identity(0x1c0);
    for (const auto& t : identityTexts) std::memcpy(identity.data() + t.offset, t.text, std::strlen(t.text));
    for (const auto& n : identityNumbers) std::memcpy(identity.data() + n.offset, &n.value, sizeof n.value);
    const uint32_t language = 1u << rx5915LanguageBit(loader.language);
    std::memcpy(identity.data() + rx5915LanguageOffset, &language, sizeof language);
    if (!machine.loadRam(rx5915SharedPage, page.data(), page.size()) ||
        !machine.loadRam(rx5915IdentityPage, identity.data(), identity.size()) ||
        !machine.loadRam(rx5915XipPhysical, xip.data(), xip.size())) {
        why = "the kernel doesn't fit in SDRAM";
        return false;
    }
    machine.start(rx5915XipPhysical);
    return true;
}
