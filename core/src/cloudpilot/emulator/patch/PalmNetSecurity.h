#ifndef FROND_PALM_NET_SECURITY_H
#define FROND_PALM_NET_SECURITY_H

#include <string_view>

#include "EmMemory.h"
#include "Miscellaneous.h"
#include "UAE.h"
#include "radio/PalmNetProtocol.h"

namespace PalmNetSecurity {

constexpr uint32 marker = frondRadio::palmNet::localSecurityMarker;
constexpr Err invalid = 0x1b01;

inline emuptr FramePointerAt(unsigned offset) {
    const auto frame = m68k_areg(regs, 6);
    return frame >= offset && EmMemCheckAddress(frame - offset, 4) ? EmMemGet32(frame - offset) : 0;
}

inline bool IsDefaultRadioProxy(unsigned configOffset = 12) {
    const auto config = FramePointerAt(configOffset);
    if (!config || !EmMemCheckAddress(config, 74) || EmMemGet8(config + 2) != 1 ||
        EmMemGet16(config + 68) != 5002 || EmMemGet8(config + 70) != 4)
        return false;
    constexpr std::string_view host = "10.1.134.165";
    for (size_t i = 0; i < host.size(); ++i)
        if (EmMemGet8(config + 3 + i) != static_cast<uint8>(host[i])) return false;
    return EmMemGet8(config + 3 + host.size()) == 0;
}

inline bool InContext(emuptr context) {
    return context && EmMemCheckAddress(context, 4) && EmMemGet32(context) == marker;
}

inline Err Copy(emuptr source, uint32 size, emuptr resultSize, emuptr destination) {
    if (!resultSize || !EmMemCheckAddress(resultSize, 4) || size > EmMemGet32(resultSize) ||
        size > 64 * 1024)
        return invalid;
    if (size) {
        if (!source || !destination || !EmMemCheckAddress(source, size) ||
            !EmMemCheckAddress(destination, size))
            return invalid;
        // DecryptBegin can copy from just after the marker into the same guest buffer.
        for (uint32 i = 0; i < size; ++i) EmMemPut8(destination + i, EmMemGet8(source + i));
    }
    EmMemPut32(resultSize, size);
    return 0;
}

inline Err SealBegin(emuptr context, emuptr resultSize, emuptr destination) {
    if (!context || !resultSize || !destination || !EmMemCheckAddress(context, 4) ||
        !EmMemCheckAddress(resultSize, 4) || !EmMemCheckAddress(destination, 4) ||
        EmMemGet32(resultSize) < 4)
        return invalid;
    EmMemPut32(context, marker);
    // The packed CTP header can end at an odd address.
    for (unsigned i = 0; i < 4; ++i)
        EmMemPut8(destination + i, static_cast<uint8>(marker >> (24 - 8 * i)));
    EmMemPut32(resultSize, 4);
    return 0;
}

inline Err UnsealBegin(emuptr stack) {
    const auto size = EmMemGet32(stack + 8);
    const auto source = EmMemGet32(stack + 12);
    if (size < 4 || !source || !EmMemCheckAddress(source, 4)) return invalid;
    uint32 packetMarker = 0;
    for (unsigned i = 0; i < 4; ++i) packetMarker = (packetMarker << 8) | EmMemGet8(source + i);
    if (packetMarker != marker) return invalid;
    return Copy(source + 4, size - 4, EmMemGet32(stack + 16), EmMemGet32(stack + 20));
}

inline bool HandleI705(const SystemCallContext& call, emuptr stack) {
    constexpr uint16 localVersion = 0;
    Err result = invalid;
    switch (call.fPC) {
        case 0x10190710: {
            if (call.fTrapWord != 0xa805 || !IsDefaultRadioProxy(16) ||
                GetLibraryName(call.fExtra) != "Security.lib") return false;
            const auto request = FramePointerAt(8);
            if (!request || !EmMemCheckAddress(request, 166) || !EmMemCheckAddress(stack, 8)) break;
            const auto size = EmMemGet32(stack + 2);
            if (!size || !EmMemCheckAddress(size, 4)) break;
            // Frond's local proxy uses its own marker and the host handles server TLS.
            EmMemPut16(request + 164, localVersion);
            EmMemPut32(size, 4);
            result = 0;
            break;
        }
        case 0x101913b8:
            if (call.fTrapWord != 0xa80a || !IsDefaultRadioProxy(16) ||
                !EmMemCheckAddress(stack, 22) || EmMemGet16(stack + 10) != localVersion) return false;
            result = SealBegin(EmMemGet32(stack + 2), EmMemGet32(stack + 14), EmMemGet32(stack + 18));
            break;
        case 0x101913f4:
        case 0x1018ee10:
            if (call.fTrapWord != (call.fPC == 0x101913f4 ? 0xa80b : 0xa80e) ||
                !EmMemCheckAddress(stack, 22) || !InContext(EmMemGet32(stack + 2))) return false;
            result = Copy(EmMemGet32(stack + 10), EmMemGet32(stack + 6),
                          EmMemGet32(stack + 14), EmMemGet32(stack + 18));
            break;
        case 0x1019142a:
        case 0x1018ee44:
            if (call.fTrapWord != (call.fPC == 0x1019142a ? 0xa80c : 0xa80f) ||
                !EmMemCheckAddress(stack, 14) || !InContext(EmMemGet32(stack + 2))) return false;
            result = Copy(0, 0, EmMemGet32(stack + 6), EmMemGet32(stack + 10));
            break;
        case 0x1018f71c:
            if (call.fTrapWord != 0xa80d ||
                !EmMemCheckAddress(stack, 30) || !InContext(EmMemGet32(stack + 2))) return false;
            result = UnsealBegin(stack);
            break;
        default: return false;
    }
    m68k_dreg(regs, 0) = result;
    return true;
}

inline bool Handle(const SystemCallContext& call) {
    // Palm VII, VII EZ and VIIx INetLib call sites. Other Security.lib clients keep the ROM implementation.
    const auto stack = m68k_areg(regs, 7);
    Err result = invalid;
    switch (call.fPC) {
        case 0x10c8a730:
        case 0x10c8cbce:
        case 0x10dcb75e: {
            if (call.fTrapWord != 0xa805 || !IsDefaultRadioProxy() ||
                GetLibraryName(call.fExtra) != "Security.lib") return false;
            if (!EmMemCheckAddress(stack, 8)) break;
            const auto size = EmMemGet32(stack + 2);
            if (!size || !EmMemCheckAddress(size, 4)) break;
            EmMemPut32(size, 4);
            result = 0;
            break;
        }
        case 0x10c8abe2:
        case 0x10c8d080:
        case 0x10dcbc52:
            if (call.fTrapWord != 0xa809 || !IsDefaultRadioProxy()) return false;
            if (EmMemCheckAddress(stack, 22))
                result = SealBegin(EmMemGet32(stack + 2), EmMemGet32(stack + 14), EmMemGet32(stack + 18));
            break;
        case 0x10c8ac1e:
        case 0x10c8d0bc:
        case 0x10dcbc90:
        case 0x10c8b44c:
        case 0x10c8d8de:
        case 0x10dcc4c2: {
            const bool seal = call.fPC == 0x10c8ac1e || call.fPC == 0x10c8d0bc || call.fPC == 0x10dcbc90;
            if (call.fTrapWord != (seal ? 0xa80a : 0xa80d) ||
                !EmMemCheckAddress(stack, 22) || !InContext(EmMemGet32(stack + 2)))
                return false;
            result = Copy(EmMemGet32(stack + 10), EmMemGet32(stack + 6),
                          EmMemGet32(stack + 14), EmMemGet32(stack + 18));
            break;
        }
        case 0x10c8ac54:
        case 0x10c8d0f2:
        case 0x10dcbcc6:
        case 0x10c8b48e:
        case 0x10c8d912:
        case 0x10dcc4f6: {
            const bool seal = call.fPC == 0x10c8ac54 || call.fPC == 0x10c8d0f2 || call.fPC == 0x10dcbcc6;
            if (call.fTrapWord != (seal ? 0xa80b : 0xa80e) ||
                !EmMemCheckAddress(stack, 14) || !InContext(EmMemGet32(stack + 2)))
                return false;
            result = Copy(0, 0, EmMemGet32(stack + 6), EmMemGet32(stack + 10));
            break;
        }
        case 0x10c8baa0:
        case 0x10c8df24:
        case 0x10dccb12: {
            if (call.fTrapWord != 0xa80c || !EmMemCheckAddress(stack, 30) ||
                !InContext(EmMemGet32(stack + 2)))
                return false;
            result = UnsealBegin(stack);
            break;
        }
        default: return HandleI705(call, stack);
    }
    m68k_dreg(regs, 0) = result;
    return true;
}

}  // namespace PalmNetSecurity

#endif
