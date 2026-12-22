#ifndef FROND_RX5915_BOOT_H
#define FROND_RX5915_BOOT_H

// What HP's bootloader has done by the time it starts the HP iPAQ rx5915's kernel, from what nk.exe reads and
// expects (it isn't in the user's dump). The kernel runs from SDRAM, copied there from the OS disk's XIP region.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

class S3c2442Machine;

constexpr uint32_t rx5915XipPhysical = 0x30200000;
// The page the loader, the OAL and the drivers share, and the boot type in it.
constexpr uint32_t rx5915SharedPage = 0x300f0000, rx5915BootTypeOffset = 0x4200;
// The loader's identity page: serial numbers and the language.
constexpr uint32_t rx5915IdentityPage = 0x30064000, rx5915LanguageOffset = 0x14c;

// Boot types the OAL and trueffs.dll read. 1, 8 and 0x10 are clean boots; 8 has the driver format the root
// store and 0x10 the iPAQ File Store as well. ASSUMPTION "rx5915 warm boot type": 0, which matches none.
enum class Rx5915Boot : uint32_t { warm = 0, clean = 1, formatStore = 8, formatAll = 0x10 };

struct Rx5915Loader {
    std::vector<uint8_t> xip;
    uint16_t language = 0;  // Windows LCID, 0 when it isn't known
};

// The OAL's bit for a language, the one for all languages when it has none of its own.
unsigned rx5915LanguageBit(uint16_t lcid);

// The kernel region of a DSK1 dump. False, with why, when it isn't one this board can start.
bool rx5915ReadLoader(const uint8_t* dump, size_t size, Rx5915Loader& loader, std::string& why);

// Clocks, memory controller, shared pages and the kernel in SDRAM, then the CPU at its first instruction.
bool rx5915StartKernel(S3c2442Machine& machine, const Rx5915Loader& loader, Rx5915Boot boot,
                       const std::array<uint8_t, 16>& deviceId, std::string& why);

#endif
