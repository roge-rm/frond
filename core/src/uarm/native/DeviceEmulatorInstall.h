#ifndef FROND_DEVICE_EMULATOR_INSTALL_H
#define FROND_DEVICE_EMULATOR_INSTALL_H

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>

#include "WinCeAutorunData.h"
#include "device_emulator_folder_fs.h"
#include "device_emulator_folder_host.h"

namespace deviceEmulator {
namespace cardInstall {
constexpr uint32_t genericRead = 0x80000000, genericWrite = 0x40000000, createNew = 1, openExisting = 3;
constexpr uint32_t fileExists = 80, alreadyExists = 183, writeFault = 29, readFault = 30;

template<class Read>
bool sameFile(FolderFs& card, const std::u16string& target, uint64_t size, const Read& read) {
    FolderFs::Info existing;
    if (card.stat(target, existing) || (existing.attributes & 16) || existing.size != size) return false;
    FolderFs::Handle handle{};
    if (card.open(target, genericRead, openExisting, 0, handle)) return false;
    std::array<uint8_t, 65536> source, copy;
    bool same = true;
    for (uint64_t offset = 0; same && offset < size;) {
        const uint32_t count = uint32_t(std::min<uint64_t>(size - offset, source.size()));
        uint32_t received = count;
        same = read(offset, source.data(), count) && !card.read(handle, offset, copy.data(), received) &&
            received == count && std::memcmp(source.data(), copy.data(), count) == 0;
        offset += count;
    }
    return !card.close(handle) && same;
}

template<class Read>
uint32_t publish(FolderFs& card, const std::u16string& target, uint64_t size, const Read& read, bool& created) {
    created = false;
    FolderFs::Info existing;
    if (!card.stat(target, existing)) return sameFile(card, target, size, read) ? 0 : fileExists;
    const auto parent = target.substr(0, target.find_last_of(u'\\') + 1);
    FolderFs::Handle handle{};
    std::u16string temporary;
    uint32_t status;
    for (unsigned i = 0;; ++i) {
        temporary = parent + u"FrondCopy-" + std::filesystem::path(std::to_string(i)).u16string() + u".tmp";
        status = card.open(temporary, genericWrite, createNew, 0, handle);
        if (status != fileExists && status != alreadyExists) break;
        if (i == UINT32_MAX) return status;
    }
    if (status) return status;

    std::array<uint8_t, 65536> buffer;
    for (uint64_t offset = 0; offset < size;) {
        const uint32_t count = uint32_t(std::min<uint64_t>(size - offset, buffer.size()));
        if (!read(offset, buffer.data(), count)) {
            status = readFault;
            break;
        }
        uint32_t written = count;
        status = card.write(handle, offset, buffer.data(), written);
        if (!status && written != count) status = writeFault;
        if (status) break;
        offset += written;
    }
    const auto closed = card.close(handle);
    if (!status) status = closed;
    if (!status) status = card.move(temporary, target);
    if (status) card.remove(temporary);
    else created = true;
    return status;
}

}  // namespace cardInstall

// openCard returns the card to stage on, or null with the reason in why.
template <class OpenCard>
bool stageCardInstallOn(OpenCard&& openCard, const std::filesystem::path& source, std::string& why) {
    namespace fs = std::filesystem;
    using namespace cardInstall;
    std::error_code ec;
    if (!fs::is_regular_file(source, ec)) {
        why = "Could not read the CAB.";
        return false;
    }
    const uint64_t size = fs::file_size(source, ec);
    std::ifstream input(source, std::ios::binary);
    char magic[4];
    if (ec || !input.read(magic, sizeof magic) || std::memcmp(magic, "MSCF", sizeof magic) != 0) {
        why = "Choose a Windows CE CAB.";
        return false;
    }

    FolderFs* cardStore = openCard(why);
    if (!cardStore) return false;
    FolderFs& card = *cardStore;
    const std::u16string root = u"\\" + source.filename().u16string();
    const std::u16string directory = u"\\2577";
    const std::u16string pending = directory + u"\\FrondPending.cab";
    const std::u16string helper = directory + u"\\autorun.exe";
    FolderFs::Info existing;
    if (!card.stat(u"\\0\\autorun.exe", existing)) {
        why = "The card already has an autorun program.";
        return false;
    }
    const auto directoryStatus = card.mkdir(directory);
    if (directoryStatus && directoryStatus != alreadyExists) {
        why = "Could not create the installer folder on the card.";
        return false;
    }
    const auto readCab = [&](uint64_t offset, uint8_t* data, uint32_t count) {
        if (!offset) {
            input.clear();
            input.seekg(0);
        }
        return bool(input.read(reinterpret_cast<char*>(data), count));
    };
    const auto readHelper = [](uint64_t offset, uint8_t* data, uint32_t count) {
        std::memcpy(data, frondNative::winCeAutorun + offset, count);
        return true;
    };

    bool rootCreated = false, pendingCreated = false, helperCreated = false;
    uint32_t status = publish(card, root, size, readCab, rootCreated);
    if (!status) status = publish(card, pending, size, readCab, pendingCreated);
    if (!status) status = publish(card, helper, sizeof(frondNative::winCeAutorun), readHelper, helperCreated);
    if (status && pendingCreated) card.remove(pending);
    if (status && rootCreated) card.remove(root);
    if (!status) return true;
    if (!directoryStatus) card.rmdir(directory);
    why = status == alreadyExists || status == fileExists ?
        "The card already has a file with this name or a pending installer." :
        "Could not stage the CAB on the card (error " + std::to_string(status) + ").";
    return false;
}

inline bool stageCardInstall(const std::filesystem::path& folder, const std::filesystem::path& source,
                             std::string& why) {
    HostFolderFs card;
    return stageCardInstallOn([&](std::string& reason) { return card.mount(folder, reason) ? &card : nullptr; },
                              source, why);
}

inline bool stageCardInstall(FolderFs& card, const std::filesystem::path& source, std::string& why) {
    return stageCardInstallOn([&](std::string&) { return &card; }, source, why);
}

}  // namespace deviceEmulator

#endif
