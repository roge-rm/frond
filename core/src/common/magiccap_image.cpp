#include "magiccap_image.h"

#include <cstring>
#include "device_profile5.h"
#include "sync/Sha256.h"

namespace magiccapImage {
namespace {
struct Image {
    DeviceType5 device;
    const char* tag;
    uint32_t reset;
    const char* sha256;
    Status status;
};

constexpr Image images[] = {
    {deviceTypeMagicLinkPic1000, "CEDR", 0x0e000202,
     "01d779982b47d233dbb670375663f705c9161a3c0e0a2d9c7b4feda8178efef3", Status::damagedRom},
    {deviceTypeMagicLinkPic2000, "OAK ", 0x0e00021e,
     "ad27a8f8e2c46326aa0c9ffde594708366f2b004e93f04c284162111f5653858", Status::accepted},
    {deviceTypeMotorolaEnvoy, "ALRM", 0x02400216,
     "f86001aefdf7a821a3679e54085c9cdc66629610001df04620cc150726fae8d8", Status::accepted},
    {deviceTypeMotorolaEnvoy, "ALRM", 0x02400216,
     "f0b297904813add8febbad9cccb5276a3425b6da5de2a1d03202f4fa8caf0c82", Status::otherFirmware},
    {deviceTypeMotorolaEnvoy, "ALRM", 0x02400202,
     "dc61c1b93bbb775cffec2a32ea3257f832d0813d1395ae6cea535e6facb8e9ae", Status::damagedRom},
    {deviceTypeHix300, "BBOO", 0x0e0000c2,
     "2779a88b7b3e2cf35aaf5eb1debfa742c81fd10668ee96d0cf2eb7b7344192d6", Status::damagedRom},
};

uint32_t word(const uint8_t* data) {
    return uint32_t(data[0]) << 24 | uint32_t(data[1]) << 16 | uint32_t(data[2]) << 8 | data[3];
}
}

bool IsCandidate(const uint8_t* header, size_t size) {
    if (!header || size < headerBytes || size > maxInputBytes) return false;
    return word(header) == 0x00100000 ||
           ((size == 4528151 || size == 6091544) && word(header) == 0x08f00007) ||
           (size == maxInputBytes && std::memcmp(header, "BowserLives", 11) == 0) ||
           (size == (12u << 10)) ||
           (size == 1874317 && header[0] == 0x1f && header[1] == 0x8b) ||
           ((size == 1869857 || size == 2863163) && word(header) == 0x504b0304);
}

Result Inspect(const uint8_t* data, size_t size) {
    if (!IsCandidate(data, size)) return {Status::unrelated};

    if (size == 12u << 10 &&
        frondSync::Sha256Hex(data, size) == "a1bd6f6d56818acce5200889961778ddb523c89e8ffd0340d5838c8e8d1e9155")
        return {Status::telebug};

    if ((size == 4528151 || size == 6091544) && word(data) == 0x08f00007) {
        const auto digest = frondSync::Sha256Hex(data, size);
        if (digest == "94785cb334f14eac00ed200af014c35972b4f25694103bc6a49b3afa280a6f1b" ||
            digest == "897d7320703c6ca432fb0982a7570d8c7c3ce60695b8103a947b37ec8f30e0e4")
            return {Status::mips};
    }
    if (size == 1874317 || size == 1869857 || size == 2863163) {
        const auto digest = frondSync::Sha256Hex(data, size);
        if (digest == "b2d5a3c1b99151f4fa952c65bb4d8b21e872de3dec2a0ee91730a256c070a9e2" ||
            digest == "2d41de3989227151f8a3c89a068b19fc95c48c124d47869bd53c3bcd98129f23" ||
            digest == "d103d18f2f2b016a015745119df5007b87b931fcde48ff2cd11dca5a2bd7e617")
            return {Status::mips};
    }
    if (size == maxInputBytes && std::memcmp(data, "BowserLives", 11) == 0 &&
        word(data + 0x400) == 0x08f00007)
        return {Status::mips};

    if (word(data) != 0x00100000) return {Status::unrelated};
    const auto reset = word(data + 4);
    DeviceType5 candidate = deviceTypeInvalid;
    std::string digest;
    for (const auto& image : images) {
        if (reset != image.reset || std::memcmp(data + 0x54, image.tag, 4) != 0) continue;
        candidate = image.device;
        if (size != magiccapRomBytes5) break;
        if (digest.empty()) digest = frondSync::Sha256Hex(data, size);
        if (digest == image.sha256) return {image.status, image.device};
    }
    return candidate == deviceTypeInvalid ? Result{Status::unrelated} : Result{Status::invalidRom, candidate};
}

const char* Error(Status status) {
    switch (status) {
        case Status::otherFirmware: return "This Magic Cap ROM needs Allow unsupported ROMs in Settings.";
        case Status::damagedRom: return "This Magic Cap dump fails its original firmware checksum. Choose a verified dump.";
        case Status::invalidRom: return "This Magic Cap ROM doesn't match a known firmware image.";
        case Status::telebug: return "This is Telebug debug pod firmware.";
        case Status::mips: return "This is a MIPS Magic Cap image. It isn't supported yet.";
        default: return "";
    }
}
}
