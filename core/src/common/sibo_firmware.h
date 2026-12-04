#pragma once

#include <array>
#include <cstring>

#include "sync/Sha256.h"

#include "device_profile5.h"

namespace sibo {

struct Firmware {
    DeviceType5 type;
    std::array<uint8_t, 16> header;
    std::array<uint8_t, 16> reset;
    const char* sha256;
};

inline constexpr Firmware supported[] = {
        {deviceTypePsion3,
         {0x46, 0x4e, 0x31, 0xc5, 0x10, 0x10, 0xac, 0x80, 0x34, 0x09, 0, 0, 0xff, 0, 0x08, 0},
         {0xea, 0, 0, 0, 0xc0, 0, '1', '4', '0', '6', '9', '4', 0x1f, 0x19, 0x1f, 0x22},
         "6f0860a1186c56f57e08f37cbdaa10f71ac2f62cca76df877f07004a1c0f7cb8"},
        {deviceTypeAcornPocketBook,
         {0x46, 0x4e, 0x31, 0xc5, 0x10, 0x10, 0x1e, 0x51, 0x34, 0x09, 0, 0, 0xff, 0, 0x08, 0},
         {0xea, 0, 0, 0, 0xc0, 0, '2', '7', '0', '8', '9', '2', 0x1f, 0x19, 0xe4, 0xfd},
         "4cbfe2a3f149fe8c1ec1aa0d4492f87f868fad724b6a1cbc617015e610bd41cc"},
        {deviceTypePsion3a,
         {'I', 'm', 'a', 'g', 'e', 'F', 'i', 'l', 'e', 'T', 'y', 'p', 'e', '*', '*', 0},
         {0xea, 0, 0, 0, 0xa0, 0, '0', '1', '0', '1', '7', '0', 0x0f, 0x34, 0xad, 0x1e},
         "d53b1dfe2a96c8c5882bd81e532e050ead2f2c7d62b1ddef7d8043c8b5fdaca6"},
        {deviceTypeAcornPocketBook2,
         {0x04, 0x00, 0xce, 0x02, 0xd2, 0x02, 0x0e, 0x80, 0xe0, 0x02, 0x03, 0x00, 0xe2, 0x02, 0x1b, 0x00},
         {0xea, 0, 0, 0, 0xa0, 0, '0', '1', '0', '1', '7', '0', 0x0f, 0x13, 0x58, 0xf4},
         "0bf61f7d4786b916a570cd483f2dd4bba18bbc0d8b845d7ed29927e4e357af84"},
        {deviceTypePsion3c,
         {'I', 'm', 'a', 'g', 'e', 'F', 'i', 'l', 'e', 'T', 'y', 'p', 'e', '*', '*', 0},
         {0xea, 0x00, 0x00, 0x00, 0xa0, 0x00, 0x30, 0x31, 0x30, 0x31, 0x37, 0x30, 0x0f, 0x52, 0x7b, 0x77},
         "48c81498dcebb7054f917226e2759c8834b47433483187bcbebc4a73bc492b47"},
        {deviceTypePsion3mx,
         {'I', 'm', 'a', 'g', 'e', 'F', 'i', 'l', 'e', 'T', 'y', 'p', 'e', '*', '*', 0},
         {0xea, 0, 0, 0, 0xa0, 0, '0', '1', '0', '1', '7', '0', 0x6f, 0x61, 0x8d, 0x22},
         "2cf489ae5908ebf2e0567c8952966e2cd0f76489e5893311262c859d4c397c29"},
        {deviceTypePsionSiena,
         {'I', 'm', 'a', 'g', 'e', 'F', 'i', 'l', 'e', 'T', 'y', 'p', 'e', '*', '*', 0},
         {0xea, 0x00, 0x00, 0x00, 0xa0, 0x00, 0x30, 0x31, 0x30, 0x31, 0x37, 0x30, 0x0f, 0x42, 0xb0, 0xc2},
         "43e2456754d783334d40aaa398dd56ef37f8e5f12f0857208b6ea71796e9eb78"},
        {deviceTypePsionWorkabout,
         {0x46, 0x4e, 0x4d, 0xe1, 0x10, 0x10, 0x03, 0x00, 0x04, 0x00, 0x01, 0x00, 0x01, 0x00, 0x08, 0x00},
         {0xea, 0x00, 0x00, 0x00, 0xa0, 0x00, 0x30, 0x31, 0x30, 0x31, 0x37, 0x30, 0x0f, 0x24, 0xa4, 0xe1},
         "ba733b5a0723459352a657463a57524c545575d77d18cf150a8c8330967d2cb7"},
        {deviceTypePsionWorkaboutMx,
         {0x46, 0x4e, 0x4d, 0xe1, 0x10, 0x10, 0x03, 0x00, 0x04, 0x00, 0x01, 0x00, 0x01, 0x00, 0x08, 0x00},
         {0xea, 0x00, 0x00, 0x00, 0xa0, 0x00, 0x30, 0x31, 0x30, 0x31, 0x37, 0x30, 0x0f, 0x72, 0xa9, 0x5d},
         "94548da67e2bd74219a99ef913cf6337fff443d91e64ac579129fc74108190e0"},
};

inline const Firmware* detectFirmware(const uint8_t* data, size_t size) {
    if (!data || (size != siboRomBytes5 && size != siboRomBytes5 / 2 && size != siboRomBytes5 / 4)) return nullptr;
    for (const auto& rom : supported) {
        if (size == deviceProfile5(rom.type)->norSize &&
            !std::memcmp(data, rom.header.data(), rom.header.size()) &&
            !std::memcmp(data + size - rom.reset.size(), rom.reset.data(), rom.reset.size()) &&
            frondSync::Sha256Hex(data, size) == rom.sha256)
            return &rom;
    }
    return nullptr;
}

// What --any-firmware still asks of a ROM for a named SIBO model: the model's ROM size and a V30 far jump
// in the reset vector, 16 bytes from the end.
inline bool romLayout(DeviceType5 type, const uint8_t* data, size_t size) {
    const auto* profile = deviceProfile5(type);
    return data && profile && deviceTypeIsSibo5(type) && size == profile->norSize && size >= 16 && data[size - 16] == 0xea;
}

}
