#ifndef FROND_PALM_ORIENTATION_H
#define FROND_PALM_ORIENTATION_H

#include <cstdint>
#include <string>

#include "CPU.h"
#include "device_type5.h"

namespace frondNative {

// Reads the TX, Tungsten T5 and LifeDrive display driver's rotation in degrees, the value SysGetOrientation
// converts, without running guest code. The driver's globals are at [[root + 0x248] + 0x3c] on the TX 5.4,
// T5 1.1 and LifeDrive 2.0 ROMs; the getter's code is checked first so another ROM gives "" (unknown).
inline std::string palmOrientation(DeviceType5 device, ArmCpu* cpu) {
    const auto word = [cpu](uint32_t address, uint32_t& value) {
        return cpuMemOpExternal(cpu, &value, address, 4, false);
    };
    const bool t5 = device == DeviceType5::deviceTypePalmTungstenT5;
    const bool lifeDrive = device == DeviceType5::deviceTypePalmLifeDrive;
    const uint32_t code = t5 ? 0x205eaa58 : lifeDrive ? 0x203bded8 : 0x2033a4a4;
    const uint32_t literal = t5 ? 0x205eb03c : lifeDrive ? 0x203be4bc : 0x2033aa5c;
    const uint32_t root = t5 ? 0x1ff00cf8 : lifeDrive ? 0x1ff00ff4 : 0x1ff00ffc;
    const uint32_t getter[] = {0xe5999000, 0xe5999248, t5 || lifeDrive ? 0xe59f05d4u : 0xe59f05a8u, 0xe0800009, 0xe1d000b0};
    uint32_t value = 0;
    for (unsigned i = 0; i < 5; ++i)
        if (!word(code + 4 * i, value) || value != getter[i]) return "";
    uint32_t offset = 0, base = 0;
    if (!word(literal, offset) || offset != 0x3c || !word(root + 0x248, base) || !base || (base & 3))
        return "";
    uint16_t degrees = 0;
    if (!cpuMemOpExternal(cpu, &degrees, base + offset, 2, false)) return "";
    switch (degrees) {
        case 0: return "portrait";
        case 90: return "landscape";
        case 180: return "reverse-portrait";
        case 270: return "reverse-landscape";
        default: return "";
    }
}

}  // namespace frondNative

#endif
