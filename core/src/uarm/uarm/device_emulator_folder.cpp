#include "device_emulator_folder.h"
#include "device_emulator_folder_host.h"

#include <algorithm>
#include <cstring>
#include <ctime>

#include "s3c2442_machine.h"

namespace deviceEmulator {
namespace {

constexpr uint32_t noShare = 1, invalidHandle = 6, noMoreFiles = 18, failure = 31, invalidName = 123;
constexpr uint32_t genericRead = 1u << 31, genericWrite = 1u << 30;
constexpr uint64_t fileTimeEpoch = 11644473600ull, fileTimeUnits = 10000000;

uint32_t status(uint32_t result) {
    switch (result) {
        case 0: case 2: case 3: case 4: case 5: case 6: case 18: case 19:
        case 32: case 33: case 36: case 39: case 80: case 123:
            return result;
        default: return failure;
    }
}

uint32_t dosTime(uint64_t filetime) {
    if (filetime / fileTimeUnits < fileTimeEpoch) return 0;
    const auto seconds = std::time_t(filetime / fileTimeUnits - fileTimeEpoch);
    std::tm stamp{};
#ifdef _WIN32
    if (localtime_s(&stamp, &seconds)) return 0;
#else
    if (!localtime_r(&seconds, &stamp)) return 0;
#endif
    if (stamp.tm_year < 80 || stamp.tm_year > 207) return 0;
    return uint32_t(stamp.tm_year - 80) << 25 | uint32_t(stamp.tm_mon + 1) << 21 |
           uint32_t(stamp.tm_mday) << 16 | uint32_t(stamp.tm_hour) << 11 |
           uint32_t(stamp.tm_min) << 5 | uint32_t(stamp.tm_sec / 2);
}

bool decodeDosTime(uint32_t encoded, uint64_t& result) {
    result = 0;
    if (!encoded) return true;
    std::tm stamp{};
    stamp.tm_year = int(encoded >> 25) + 80;
    stamp.tm_mon = int((encoded >> 21) & 15) - 1;
    stamp.tm_mday = int((encoded >> 16) & 31);
    stamp.tm_hour = int((encoded >> 11) & 31);
    stamp.tm_min = int((encoded >> 5) & 63);
    stamp.tm_sec = int(encoded & 31) * 2;
    stamp.tm_isdst = -1;
    if (stamp.tm_mon < 0 || stamp.tm_mon > 11 || stamp.tm_mday < 1 ||
        stamp.tm_hour > 23 || stamp.tm_min > 59 || stamp.tm_sec > 59) return false;
    const auto seconds = std::mktime(&stamp);
    if (seconds < 0) return false;
    result = (uint64_t(seconds) + fileTimeEpoch) * fileTimeUnits;
    return true;
}

uint32_t size32(uint64_t size) { return uint32_t(std::min<uint64_t>(size, UINT32_MAX)); }

}  // namespace

uint16_t FolderSharing::Request::get16(size_t offset) const {
    return uint16_t(bytes[offset]) | (uint16_t(bytes[offset + 1]) << 8);
}

uint32_t FolderSharing::Request::get32(size_t offset) const {
    return uint32_t(get16(offset)) | (uint32_t(get16(offset + 2)) << 16);
}

void FolderSharing::Request::put16(size_t offset, uint16_t value) {
    bytes[offset] = uint8_t(value);
    bytes[offset + 1] = uint8_t(value >> 8);
}

void FolderSharing::Request::put32(size_t offset, uint32_t value) {
    put16(offset, uint16_t(value));
    put16(offset + 2, uint16_t(value >> 16));
}

bool FolderSharing::Request::path(std::u16string& value, bool second) const {
    const size_t lengthOffset = second ? 0x224 : 0x22;
    const size_t length = get16(lengthOffset);
    if ((length & 1) || length > 0x200) return false;
    value.reserve(length / 2);
    for (size_t offset = lengthOffset + 2; offset < lengthOffset + 2 + length; offset += 2) {
        const char16_t character = get16(offset);
        if (!character) return offset + 2 == lengthOffset + 2 + length;
        value.push_back(character);
    }
    return true;
}

void FolderSharing::Request::putName(const std::u16string& name) {
    const size_t length = std::min<size_t>(name.size(), 255);
    put16(0x22, uint16_t(length * 2));
    for (size_t i = 0; i < length; ++i) put16(0x24 + i * 2, name[i]);
    put16(0x24 + length * 2, 0);
}

void FolderSharing::Request::putMetadata(const FolderFs::Info& info) {
    put32(0xc, dosTime(info.modified));
    put32(0x428, dosTime(info.created));
    put32(0x10, info.attributes & 0x10 ? 0 : size32(info.size));
    put16(0x1c, uint16_t(info.attributes & 0x37));
}

bool FolderSharing::setRoot(const std::filesystem::path& root, std::string& error) {
    if (root.empty()) {
        setStore(nullptr);
        error.clear();
        return true;
    }
    auto host = std::make_unique<HostFolderFs>();
    if (!host->mount(root, error)) return false;
    setStore(std::move(host));
    return true;
}

void FolderSharing::setStore(std::unique_ptr<FolderFs> store) {
    const auto live = liveHandles();
    files = std::move(store);
    restoreHandles(live);
}

void FolderSharing::reset() { restoreHandles(0); }

uint64_t FolderSharing::liveHandles() const {
    uint64_t mask = retired;
    for (size_t slot = 0; slot < opened.size(); ++slot)
        if (opened[slot].host) mask |= uint64_t{1} << slot;
    return mask;
}

void FolderSharing::restoreHandles(uint64_t mask) {
    if (files) files->reset();
    searches = {};
    opened = {};
    retired = mask & ((uint64_t{1} << fileSlots) - 1);
}

uint32_t FolderSharing::execute(S3c2442Machine& machine, uint32_t requestPa, uint32_t command) {
    const bool mounted = available();
    if (!mounted && command != 10) return noShare;
    if (command == 0 || command == 4) return 0;
    if (command == 21) return 0x10000;

    const auto* source = machine.sdramSpan(requestPa, Request::size);
    if (!source) return mounted ? failure : noShare;
    Request request;
    std::memcpy(request.bytes.data(), source, Request::size);
    if (request.get16(0) != Request::size) return mounted ? failure : noShare;
    if (!mounted) return closeRetired(request.get16(0xa)) ? 0 : noShare;

    const uint32_t result = dispatch(machine, request, command);
    if (std::memcmp(request.bytes.data(), source, Request::size) &&
        !machine.writeDmaSdram(requestPa, request.bytes.data(), Request::size))
        return failure;
    return status(result);
}

uint32_t FolderSharing::dispatch(S3c2442Machine& machine, Request& request, uint32_t command) {
    const auto handle = request.get16(0xa);
    switch (command) {
        case 7: return transfer(machine, request, false);
        case 8: return transfer(machine, request, true);
        case 9: {
            if (handle >= opened.size() || !opened[handle].host) return invalidHandle;
            const auto length = request.get32(0x14);
            if (const auto error = files->resize(opened[handle].host, length)) return error;
            request.put32(0x10, length);
            opened[handle].position = length;
            return 0;
        }
        case 10: {
            if (closeRetired(handle)) return 0;
            if (handle >= opened.size() || !opened[handle].host) return invalidHandle;
            const auto error = files->close(opened[handle].host);
            if (!error) opened[handle] = {};
            return error;
        }
        case 11: {
            FolderFs::Space space{};
            if (const auto error = files->space(space)) return error;
            constexpr uint64_t limit = 0x7fffffa8000ull;
            request.put32(0x10, uint32_t(std::min(space.available, limit) >> 15));
            request.put32(0x14, uint32_t(std::min(space.capacity, limit) >> 15));
            return 0;
        }
        case 17: return find(request);
        case 19: return fileInfo(request);
    }

    std::u16string name;
    if (!request.path(name)) return invalidName;
    switch (command) {
        case 5: {
            FolderFs::Handle temporary{};
            const auto error = files->open(name, genericWrite, 1, 0, temporary);
            return error ? error : files->close(temporary);
        }
        case 6: return open(request, name);
        case 12: return files->mkdir(name);
        case 13: return files->rmdir(name);
        case 14: {
            uint64_t modified;
            if (!decodeDosTime(request.get32(0xc), modified)) return failure;
            const uint32_t attributes = request.get16(0x1c) & 0x37;
            return files->setInfo(name, attributes ? attributes : 0x80, 0, 0, modified);
        }
        case 15: {
            std::u16string destination;
            if (!request.path(destination, true)) return invalidName;
            return files->move(name, destination);
        }
        case 16: return files->remove(name);
        default: return failure;
    }
}

uint32_t FolderSharing::open(Request& request, const std::u16string& name) {
    const auto mode = request.get16(0x1e);
    const unsigned access = mode & 15, sharing = mode & 0xf0;
    if (access > 2 || (sharing != 0x10 && sharing != 0x20 && sharing != 0x30 && sharing != 0x40))
        return failure;
    const auto used = liveHandles();
    size_t slot = 0;
    while (slot < opened.size() && (used & (uint64_t{1} << slot))) ++slot;
    if (slot == opened.size()) return 4;  // Too many open files.

    constexpr uint32_t accessModes[] = {genericRead, genericWrite, genericRead | genericWrite};
    FolderFs::Handle host{};
    if (const auto error = files->open(name, accessModes[access], 3, 0, host, (sharing >> 4) - 1)) return error;
    opened[slot] = {host, name, 0, mode};
    request.put16(0xa, uint16_t(slot));
    return 0;
}

bool FolderSharing::closeRetired(uint16_t handle) {
    if (handle >= opened.size()) return false;
    const uint64_t bit = uint64_t{1} << handle;
    if (!(retired & bit)) return false;
    retired &= ~bit;
    return true;
}

uint32_t FolderSharing::transfer(S3c2442Machine& machine, Request& request, bool write) {
    const auto handle = request.get16(0xa);
    if (handle >= opened.size() || !opened[handle].host) return invalidHandle;
    auto& file = opened[handle];

    constexpr size_t maxTransfer = 64 * 1024;
    const auto position = request.get32(0x14);
    const auto pa = request.get32(0x18);
    auto count = request.get32(0x10);
    if (count > maxTransfer) return failure;
    const auto* payload = machine.sdramSpan(pa, count);
    if (!payload) return failure;

    uint32_t error;
    if (write) {
        error = files->write(file.host, position, payload, count);
    } else {
        std::array<uint8_t, maxTransfer> data;
        error = files->read(file.host, position, data.data(), count);
        if (!error && count && !machine.writeDmaSdram(pa, data.data(), count)) return failure;
    }
    if (!error) {
        request.put32(0x10, count);
        file.position = size32(uint64_t(position) + count);
    }
    return error;
}

uint32_t FolderSharing::find(Request& request) {
    const auto slot = request.get32(4);
    const auto step = request.get16(8);
    if (step == UINT16_MAX) {
        if (slot != UINT32_MAX) return noShare;
        std::u16string name;
        if (!request.path(name)) return invalidName;
        FolderFs::Info info{};
        if (const auto error = files->stat(name, info)) return error;
        request.putMetadata(info);
        return 0;
    }
    if (slot >= searches.size() && (slot != UINT32_MAX || step != 0)) return failure;

    Search temporary;
    auto& search = slot == UINT32_MAX ? temporary : searches[slot];
    if (!step) {
        search = {};
        std::u16string wildcard;
        if (!request.path(wildcard)) return invalidName;
        if (const auto error = files->find(wildcard, search.entries)) return error;
        if (search.entries.empty()) return 2;
    } else if (search.entries.empty()) return failure;

    if (search.next == search.entries.size()) {
        search = {};
        return noMoreFiles;
    }
    const auto& entry = search.entries[search.next++];
    request.putMetadata(entry);
    if (slot != UINT32_MAX) request.putName(entry.name);
    return 0;
}

uint32_t FolderSharing::fileInfo(Request& request) {
    const auto handle = request.get16(0xa);
    if (handle >= opened.size() || !opened[handle].host) return invalidHandle;
    const auto& file = opened[handle];
    FolderFs::Info info{};
    if (const auto error = files->stat(file.host, info)) return error;
    request.put32(0x10, size32(info.size));
    request.put32(0x14, file.position);
    request.put16(0x1c, uint16_t(info.attributes & 0x37));
    request.put16(0x1e, file.mode);
    request.putName(file.name);
    return 0;
}

}  // namespace deviceEmulator
