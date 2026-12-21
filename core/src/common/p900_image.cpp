#include "p900_image.h"

#include <algorithm>
#include <fstream>
#include <string>

#include "sync/Sha256.h"

namespace p900Image {
namespace {

constexpr uint32_t romBase = 0x50000000;
constexpr uint32_t coreLoad = 0x90000000;
constexpr uint32_t rolfLoad = coreLoad + rolfOffset;
constexpr uint32_t cDriveLoad = 0xb0000000;
constexpr size_t coreBytes = 0x1aa4004;
constexpr size_t legacyBytes = 0x1800000;
constexpr size_t rolfBytes = 1295144;
constexpr size_t cDriveBytes = 12155396;
constexpr size_t mcuBytes = 1637908;
constexpr size_t bluetoothBytes = 335856;

uint32_t read32(std::string_view input, size_t offset) {
    const auto* p = reinterpret_cast<const uint8_t*>(input.data() + offset);
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

bool matchesHash(std::string_view image, std::string_view hash) {
    return frondSync::Sha256Hex(reinterpret_cast<const uint8_t*>(image.data()), image.size()) == hash;
}

std::string_view atAddress(std::string_view rom, uint32_t address, uint32_t bytes) {
    if (address < romBase) return {};
    const uint32_t offset = address - romBase;
    if (offset > rom.size() || bytes > rom.size() - offset) return {};
    return rom.substr(offset, bytes);
}

bool nameMatches(std::string_view encoded, std::string_view name) {
    if (encoded.size() != 2 * name.size()) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        char ch = encoded[i * 2];
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (encoded[i * 2 + 1] != 0 || ch != name[i]) return false;
    }
    return true;
}

std::string_view findEntry(std::string_view rom, std::string_view directory,
                           std::string_view name, bool isDirectory = false) {
    while (directory.size() >= 12) {
        const auto attr = uint8_t(directory[8]);
        const size_t nameBytes = size_t(uint8_t(directory[9])) * 2;
        const size_t entryBytes = (10 + nameBytes + 3) & ~size_t(3);
        if (entryBytes > directory.size()) return {};
        if (bool(attr & 0x10) == isDirectory &&
            nameMatches(directory.substr(10, nameBytes), name)) {
            const uint32_t address = read32(directory, 4);
            if (!isDirectory) return atAddress(rom, address, read32(directory, 0));
            auto length = atAddress(rom, address, 4);
            if (length.empty() || address > UINT32_MAX - 4) return {};
            return atAddress(rom, address + 4, read32(length, 0));
        }
        directory.remove_prefix(entryBytes);
    }
    return {};
}

std::string_view corePayload(std::string_view input) {
    return input.size() >= 4 && read32(input, 0) == coreLoad ? input.substr(4) : input;
}

bool validRolf(std::string_view rolf) {
    return rolf.size() == rolfBytes && read32(rolf, 0) == rolfLoad &&
           rolf.substr(4, 4) == "ROLF" &&
           matchesHash(rolf, "2d8f2e50d00d4454eadca2feb7f8a5f99436c7e56c16a3ca50c1d8d81431f7e5");
}

bool validCDrive(std::string_view cDrive) {
    return cDrive.size() == cDriveBytes && read32(cDrive, 0) == cDriveLoad &&
           cDrive.substr(7, 8) == std::string_view("EPOC\0\0\0\0", 8) &&
           cDrive.substr(514, 2) == "\x55\xaa" &&
           matchesHash(cDrive, "6b7e0562b670371797872c1b39aeda4c17fee4478576dd2e3852384a2b972519");
}

constexpr size_t p800CoreBytes = 16482308;
constexpr size_t p800RolfBytes = 4190244;
constexpr size_t p800CDriveBytes = p800RolfOffset + 4;

constexpr size_t p910CoreBytes = 27906016;
constexpr size_t p910RolfBytes = 1011680;
constexpr size_t p910CDriveBytes = 9220065;
constexpr size_t p910CorePayloadBytes = 0x1a9a000;
constexpr size_t p910RolfPayloadBytes = 0xf4dec;
constexpr size_t p910CDrivePayloadBytes = 0x8c8800;
constexpr uint32_t p910CDriveSectors = 125184;

bool validP910Core(std::string_view core) {
    return core.size() == p910CoreBytes && read32(core, 0) == coreLoad &&
           read32(core, 4) == p910CorePayloadBytes &&
           read32(core, 8 + 0x80) == 0x100 && read32(core, 8 + 0x8c) == romBase &&
           matchesHash(core, "54d0d42909b921bdcec557d4c3c211b005fa6c90b00add0b59e65f0dd5308dbd");
}

bool validP910Rolf(std::string_view rolf) {
    return rolf.size() == p910RolfBytes && read32(rolf, 0) == rolfLoad &&
           read32(rolf, 4) == p910RolfPayloadBytes && rolf.substr(8, 4) == "ROLF" &&
           matchesHash(rolf, "19b004e9797e419f6448dd3a5d935751a5f3063789a72b39c4ab6ddf0df6f34b");
}

bool validP910CDrive(std::string_view disk) {
    return disk.size() == p910CDriveBytes && disk[0] == 0 &&
           read32(disk, 1) == cDriveLoad && read32(disk, 5) == p910CDrivePayloadBytes &&
           disk.substr(12, 8) == std::string_view("EPOC\0\0\0\0", 8) &&
           disk.substr(519, 2) == "\x55\xaa" && read32(disk, 9 + 32) == p910CDriveSectors &&
           matchesHash(disk, "89a35b93949e9c9451f60f43f5e27653a2931d7ea580c85f4bf7b80fe05d120b");
}

bool validP800Core(std::string_view core) {
    return core.size() == p800CoreBytes && read32(core, 0) == coreLoad &&
           matchesHash(core, "9b1bd8a94450676bd157576b71e55b4cb6608f400e8aa1a2b68c37d22df214bc");
}

bool validP800Rolf(std::string_view rolf) {
    return rolf.size() == p800RolfBytes && read32(rolf, 0) == cDriveLoad + p800RolfOffset &&
           rolf.substr(4, 4) == "ROLF" &&
           matchesHash(rolf, "ec243bf7f3e4f42b9dc1c8696859fa9ddc112818d6d8650d4fbdd093e4a20a9a");
}

bool validP800CDrive(std::string_view cDrive) {
    return cDrive.size() == p800CDriveBytes && read32(cDrive, 0) == cDriveLoad &&
           matchesHash(cDrive, "cde456944a88091883c66b69ae1f3b2a7be7fefa5979ed3c70e2bd99fc177b0e");
}

}  // namespace

Status InspectCore(std::string_view input, bool allowOther) {
    if (input.size() == mcuBytes &&
        matchesHash(input, "2a41440b8412fbb9dea1aa3dbd54feba36f0d38f2e1a93055ea39d27da0075a5"))
        return Status::accessoryFirmware;
    if (input.size() == bluetoothBytes &&
        matchesHash(input, "22e388a807a468d09d2c28e891661237a9f6815583bc18523ba1eeec0d3eade5"))
        return Status::accessoryFirmware;

    const auto rom = corePayload(input);
    if (rom.size() < 0xa0 || read32(rom, 0x80) != 0x100 || read32(rom, 0x8c) != romBase)
        return Status::unrelated;
    if (rom.size() > rolfOffset || read32(rom, 0x90) < rom.size() ||
        read32(rom, 0x98) != 0x80000000)
        return Status::invalidCore;

    const auto rootList = atAddress(rom, read32(rom, 0x94), 12);
    if (rootList.empty() || read32(rootList, 0) != 1 || read32(rootList, 4) != 0x05040001)
        return Status::invalidCore;
    const auto rootAddress = read32(rootList, 8);
    const auto rootSize = atAddress(rom, rootAddress, 4);
    if (rootSize.empty() || rootAddress > UINT32_MAX - 4) return Status::invalidCore;
    const auto root = atAddress(rom, rootAddress + 4, read32(rootSize, 0));
    const auto system = findEntry(rom, root, "system", true);
    const auto libs = findEntry(rom, system, "libs", true);
    if (findEntry(rom, libs, "ekern.exe").empty()) return Status::invalidCore;
    // Another UIQ phone (P800, other P910 builds) has the UIQ controls library; Series 60 and 80
    // phones (N-Gage, Nokia 9210) don't, and are left for their own checks.
    if (findEntry(rom, libs, "udiskonchip.dll").empty() ||
        findEntry(rom, libs, "critakeypad.dll").empty())
        return findEntry(rom, libs, "qikctl.dll").empty() ? Status::unrelated : Status::wrongModel;

    const auto data = findEntry(rom, system, "data", true);
    const auto version = findEntry(rom, data, "version.txt");
    if (rom.size() == 0x1aa4000 && read32(rom, 0x90) == 0x1b00000 &&
        input.size() == rom.size() + 4 &&
        version.find("CXC162026 R5A09") != version.npos &&
        matchesHash(input, "910f015e682884acb5eb1bc8523d47358ec30922b69b56b9cbeabd945dda248e"))
        return Status::accepted;
    if (rom.size() == legacyBytes && input.size() == rom.size() &&
        version.find("CXC162021 R3A06") != version.npos &&
        matchesHash(input, "8fcab585faa776ed6bc59c185ad9c6b82dc11a3969d694ee6f4e62d1f6d75949"))
        return allowOther ? Status::accepted : Status::otherFirmware;
    return Status::invalidCore;
}

Status Import(std::string_view core, std::string_view rolf, std::string_view cDrive,
              bool allowOther, Firmware& firmware) {
    firmware = {};
    const auto status = InspectCore(core, allowOther);
    if (status != Status::accepted) return status;

    if (rolf.empty()) return Status::missingRolf;
    if (!validRolf(rolf)) return Status::invalidRolf;
    if (cDrive.empty()) return Status::missingCDrive;
    if (!validCDrive(cDrive)) return Status::invalidCDrive;

    const auto rom = corePayload(core);
    firmware.nor.assign(norBytes, 0xff);
    std::copy(rom.begin(), rom.end(), firmware.nor.begin());
    std::copy(rolf.begin() + 4, rolf.end(), firmware.nor.begin() + rolfOffset);
    firmware.cDrive.assign(cDrive.begin() + 4, cDrive.end());
    return Status::accepted;
}

Status ImportP800(std::string_view core, std::string_view rolf, std::string_view cDrive,
                  Firmware& firmware) {
    firmware = {};
    if (!validP800Core(core)) return Status::wrongModel;
    if (rolf.empty()) return Status::missingRolf;
    if (!validP800Rolf(rolf)) return Status::invalidRolf;
    if (cDrive.empty()) return Status::missingCDrive;
    if (!validP800CDrive(cDrive)) return Status::invalidCDrive;

    firmware.nor.assign(p800CoreNorBytes, 0xff);
    std::copy(core.begin() + 4, core.end(), firmware.nor.begin());
    firmware.cDrive.assign(p800DriveNorBytes, 0xff);
    std::copy(cDrive.begin() + 4, cDrive.end(), firmware.cDrive.begin());
    std::copy(rolf.begin() + 4, rolf.end(), firmware.cDrive.begin() + p800RolfOffset);
    return Status::accepted;
}

Status ImportP910(std::string_view core, std::string_view rolf, std::string_view cDrive,
                  Firmware& firmware) {
    firmware = {};
    if (!validP910Core(core)) return Status::wrongModel;
    if (rolf.empty()) return Status::missingRolf;
    if (!validP910Rolf(rolf)) return Status::invalidRolf;
    if (cDrive.empty()) return Status::missingCDrive;
    if (!validP910CDrive(cDrive)) return Status::invalidCDrive;

    firmware.nor.assign(norBytes, 0xff);
    std::copy_n(core.begin() + 8, p910CorePayloadBytes, firmware.nor.begin());
    std::copy_n(rolf.begin() + 8, p910RolfPayloadBytes, firmware.nor.begin() + rolfOffset);
    firmware.cDrive.assign(cDrive.begin() + 9, cDrive.begin() + 9 + p910CDrivePayloadBytes);
    // The flash pack omits the free clusters after the last allocation.
    firmware.cDrive.resize(p910CDriveSectors * 512);
    return Status::accepted;
}

const char* ErrorP910(Status status) {
    switch (status) {
        case Status::missingRolf:
        case Status::invalidRolf: return "Choose the Sony Ericsson P910i East EMEA ROLF image.";
        case Status::missingCDrive:
        case Status::invalidCDrive: return "Choose the Sony Ericsson P910i East EMEA factory C: image.";
        case Status::accepted: return nullptr;
        default: return "Choose the Sony Ericsson P910i R5B01 core image.";
    }
}

const char* ErrorP800(Status status) {
    switch (status) {
        case Status::missingRolf:
        case Status::invalidRolf: return "Choose the Sony Ericsson P800 R1C02 language pack (.pd2).";
        case Status::missingCDrive:
        case Status::invalidCDrive: return "Choose the Sony Ericsson P800 R1B02 English C: image (CDA162001_5 .pd3).";
        case Status::accepted: return "";
        default: return "Choose the Sony Ericsson P800 R1C02 core (.pd1).";
    }
}

const char* Error(Status status) {
    switch (status) {
        case Status::unrelated:
        case Status::invalidCore: return "Choose the Sony Ericsson P900 R5A09 core or P900.rom (R3A06).";
        case Status::wrongModel: return "This core image is for a different UIQ phone.";
        case Status::otherFirmware: return "P900.rom (R3A06) needs Allow other firmware (--any-firmware).";
        case Status::missingRolf:
        case Status::invalidRolf: return "Choose the P900 R5A07 Nordic language pack (.pd2).";
        case Status::missingCDrive:
        case Status::invalidCDrive: return "Choose the P900 R5A07 Nordic C: drive image (.pd3).";
        case Status::accessoryFirmware: return "Choose the P900 core image instead of MCU (.bis) or Bluetooth (.bit) firmware.";
        case Status::accepted: return "";
    }
    return "";
}

Model DetectCore(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto length = static_cast<std::streamoff>(file.tellg());
    if (length != coreBytes && length != legacyBytes && length != p800CoreBytes && length != p910CoreBytes)
        return Model::unknown;
    char bytes[0xa4];
    if (!file.seekg(0).read(bytes, sizeof(bytes))) return Model::unknown;
    const auto header = length == p910CoreBytes ? std::string_view(bytes + 8, sizeof(bytes) - 8)
                                               : corePayload({bytes, sizeof(bytes)});
    if (read32(header, 0x80) != 0x100 || read32(header, 0x8c) != romBase) return Model::unknown;
    std::string input(length, '\0');
    if (!file.seekg(0).read(input.data(), length)) return Model::unknown;
    if (validP800Core(input)) return Model::p800;
    if (validP910Core(input)) return Model::p910;
    if (InspectCore(input, true) == Status::accepted) return Model::p900;
    return Model::unknown;
}

const char* StagedImportError(const std::filesystem::path& path, bool staged, bool ritaChosen) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto length = static_cast<std::streamoff>(file.tellg());
    if (length < 0) return nullptr;
    const auto size = static_cast<size_t>(length);
    const bool core = size == coreBytes || size == legacyBytes || size == p800CoreBytes;
    if (!core && size != rolfBytes && size != cDriveBytes && size != mcuBytes &&
        size != bluetoothBytes && size != p800RolfBytes && size != p800CDriveBytes &&
        size != p910CoreBytes && size != p910RolfBytes && size != p910CDriveBytes)
        return nullptr;

    if (core) {
        char bytes[0xa4];
        if (!file.seekg(0).read(bytes, sizeof(bytes))) return nullptr;
        const auto header = corePayload({bytes, sizeof(bytes)});
        if (read32(header, 0x80) != 0x100 || read32(header, 0x8c) != romBase) return nullptr;
    }

    std::string bytes(size, '\0');
    if (!file.seekg(0).read(bytes.data(), length)) return nullptr;
    if (!staged && !ritaChosen && (validP910Rolf(bytes) || validP910CDrive(bytes) ||
        validP800Rolf(bytes) || validP800CDrive(bytes) || validRolf(bytes) || validCDrive(bytes)))
        return "Choose the P-series phone first, then add its core, language pack and C: drive image.";
    if (!staged && size == p910CoreBytes && read32(bytes, 0) == coreLoad &&
        read32(bytes, 8 + 0x80) == 0x100 && read32(bytes, 8 + 0x8c) == romBase && !validP910Core(bytes))
        return ErrorP910(Status::wrongModel);
    if (validP910Core(bytes))
        return staged ? "This is a Sony Ericsson P910i core image. The P910 isn't supported yet."
                      : "This is a P910i core image. Choose the P910i and its matching language pack and C: drive image.";
    if (validP910Rolf(bytes))
        return staged ? "This is the P910i East EMEA ROLF image. The P910 isn't supported yet."
                      : "This is the P910i East EMEA language pack. Put it in Language pack and choose the matching core image.";
    if (validP910CDrive(bytes))
        return staged ? "This is the P910i East EMEA factory C: image. The P910 isn't supported yet."
                      : "This is the P910i East EMEA C: drive image. Put it in C: drive image and choose the matching core image.";
    if (validP800Core(bytes))
        return staged ? "This is a Sony Ericsson P800 core image. The P800 isn't supported yet."
                      : "This is a P800 core image. Choose the P800 and its matching language pack and C: drive image.";
    if (validP800Rolf(bytes))
        return staged ? "This is the P800 language pack (.pd2). The P800 isn't supported yet."
                      : "This is the P800 language pack. Put it in Language pack and choose the matching core image.";
    if (validP800CDrive(bytes))
        return staged ? "This is the P800 C: drive image (.pd3). The P800 isn't supported yet."
                      : "This is the P800 C: drive image. Put it in C: drive image and choose the matching core image.";
    const auto status = InspectCore(bytes, true);
    if (status == Status::accepted)
        return staged ? "This is a Sony Ericsson P900 core image. The P900 isn't supported yet."
                      : "This is a P900 core image. Choose the P900 and its matching language pack and C: drive image.";
    if (status == Status::accessoryFirmware) return Error(status);
    if (validRolf(bytes))
        return staged ? "This is the P900 language pack (.pd2). The P900 isn't supported yet."
                      : "This is the P900 language pack. Put it in Language pack and choose the matching core image.";
    if (validCDrive(bytes))
        return staged ? "This is the P900 C: drive image (.pd3). The P900 isn't supported yet."
                      : "This is the P900 C: drive image. Put it in C: drive image and choose the matching core image.";
    return nullptr;
}

}  // namespace p900Image
