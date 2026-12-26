#ifndef FROND_RX5915_BOOT_H
#define FROND_RX5915_BOOT_H

// What HP's bootloader has done by the time it starts the HP iPAQ rx5915's kernel, as loader 1.00.03 does it (it isn't in
// the user's OS disk). The kernel runs from SDRAM, copied there from the OS disk's XIP region.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

class S3c2442Machine;

constexpr uint32_t rx5915XipPhysical = 0x30200000;
// The page the loader, the OAL and the drivers share, and the boot type in it.
constexpr uint32_t rx5915SharedPage = 0x300f0000, rx5915BootTypeOffset = 0x4200;
// The loader's identity page: model name, serial numbers and the language.
constexpr uint32_t rx5915IdentityPage = 0x30064000, rx5915LanguageOffset = 0x14c;

// The loader's boot type, from GSTATUS2: 1 at power on and the reset button, 4 after the watchdog, 8 with the hard reset
// keys (rotate and Quick Launch) held or when the word after it asked for it. 8 and 0x10 have the driver format the root
// store. The loader never passes 0x10. nk says that formats the iPAQ File Store as well, but the driver doesn't.
enum class Rx5915Boot : uint32_t { powerOn = 1, watchdog = 4, formatStore = 8, formatAll = 0x10 };
// Set by whoever resets the machine through the watchdog, in the upper half of the word after the boot type.
constexpr uint32_t rx5915ResetPlain = 0x10000, rx5915ResetFormat = 0x80000;

struct Rx5915Loader {
    std::vector<uint8_t> xip;
    uint16_t language = 0;  // Windows LCID, 0 when it isn't known
    // The Language setting: the French ROM in English (rx5915_english.h), from the next format of the root store.
    bool english = false;
};

// The OAL's bit for a language, the one for all languages when it has none of its own.
unsigned rx5915LanguageBit(uint16_t lcid);

// The kernel region of a DSK1 dump. False, with why, when it isn't one this board can start.
bool rx5915ReadLoader(const uint8_t* dump, size_t size, Rx5915Loader& loader, std::string& why);

// The loader's clocks and memory controller after sleep, with the boot type as a wake. The pins were kept.
void rx5915LoaderWake(S3c2442Machine& machine);

// Clocks, memory controller, shared pages and the kernel in SDRAM, then the CPU at its first instruction. english
// starts it with the English kernel region, and leaves loader.xip as it is.
bool rx5915StartKernel(S3c2442Machine& machine, const Rx5915Loader& loader, Rx5915Boot boot,
                       const std::array<uint8_t, 16>& deviceId, bool english, std::string& why);

#endif
