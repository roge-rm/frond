#ifndef FROND_ZAURUS_MICRODRIVE_H
#define FROND_ZAURUS_MICRODRIVE_H

#include <algorithm>
#include <iterator>
#include <memory>
#include <vector>

#include "MachineFolder.h"
#include "lifedrive_import.h"
#include "SdCandidate.h"
#include "storage/Io.h"
#ifdef __ANDROID__
#include "CardTool.h"
#endif

namespace frondNative {

inline constexpr char microdrivePendingId[] = ".microdrive.id.pending";

inline std::filesystem::path& managedMicrodriveFolder() {
    static std::filesystem::path folder;
    return folder;
}

inline constexpr char microdriveRecord[] = "zaurus-microdrive-v1 ";
inline std::string& microdriveGeneration() {
    static std::string generation;
    return generation;
}

inline bool validMicrodriveToken(std::string_view token) {
    return token.size() == 32 && std::all_of(token.begin(), token.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

inline bool readMicrodriveId(const std::filesystem::path& file, std::string& id) {
    const frondStorage::Fd fd(::open(file.c_str(), O_RDONLY | O_CLOEXEC));
    std::array<char, 32> bytes{};
    if (fd.fd < 0 || frondStorage::sizeOf(fd.fd) != int64_t(bytes.size()) ||
        !frondStorage::readAllAt(fd.fd, bytes.data(), bytes.size(), 0))
        return false;
    if (!validMicrodriveToken({bytes.data(), bytes.size()})) return false;
    id.assign(bytes.data(), bytes.size());
    return true;
}

// A migrated save can use the pending ID if the process stopped just after publishing the state.
inline bool microdriveIdFor(const std::filesystem::path& folder, std::string& id) {
    const auto live = folder / frondMachine::microdriveId;
    std::error_code ec;
    if (std::filesystem::exists(live, ec)) return readMicrodriveId(live, id);
    if (ec) return false;
    const auto pending = folder / microdrivePendingId;
    if (std::filesystem::exists(pending, ec)) return readMicrodriveId(pending, id);
    if (ec) return false;

    std::filesystem::path temp;
    if (!frondStorage::createTemp(folder, ".frond.tmp-microdrive-id-", temp)) return false;
    const frondStorage::Fd fd(::open(temp.c_str(), O_WRONLY | O_CLOEXEC));
    const auto generated = frondSdCandidate::randomIdentity();
    if (fd.fd < 0 || !frondStorage::writeAllAt(fd.fd, generated.data(), generated.size(), 0) || fsync(fd.fd) < 0) {
        frondStorage::removePath(temp);
        return false;
    }
#ifndef _WIN32
#ifdef __ANDROID__
    // The app holds the machine's run lock and its sandbox disallows hard links.
    const bool created = frondCardTool::moveNoReplace(temp, pending);
#else
    const bool created = ::link(temp.c_str(), pending.c_str()) == 0;
#endif
    frondStorage::removePath(temp);
    if (!created) {
        if (std::filesystem::exists(live, ec)) return readMicrodriveId(live, id);
        return readMicrodriveId(pending, id);
    }
#else
    std::filesystem::rename(temp, pending, ec);
    if (ec) {
        frondStorage::removePath(temp);
        return false;
    }
#endif
    id = generated;
    return frondStorage::syncDir(folder);
}

inline bool publishMicrodriveId(const std::filesystem::path& folder) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(folder / frondMachine::microdriveId, ec)) return true;
    std::filesystem::rename(folder / microdrivePendingId, folder / frondMachine::microdriveId, ec);
    return !ec && frondStorage::syncDir(folder);
}

// A LifeDrive's drive with no machine folder, removed when the caller is done opening it.
struct TemporaryDisk {
    std::filesystem::path path;
    ~TemporaryDisk() {
        if (!path.empty()) frondStorage::removePath(path);
    }
};

// Whether a folder has, or had, a saved session: a .frond under any name, what a save leaves beside the drive, or a
// save that didn't finish. True when the folder can't be read.
inline bool microdriveMayBeSaved(const std::filesystem::path& folder) {
    std::error_code ec;
    std::filesystem::directory_iterator it(folder, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (name == frondMachine::microdriveId || name == frondMachine::microdriveCommit ||
            name.rfind(frondMachine::microdriveJournalPrefix, 0) == 0 || frondMachine::endsWith(name, ".frond"))
            return true;
        const auto at = name.find(".frond.");
        if (at == std::string::npos) continue;
        // What the apps keep beside a new machine, and the drive's own temporary files.
        const char* unsaved[] = {".frond.new", ".frond.lock", ".frond.settings.json", ".frond.sync-id",
                                 ".frond.tmp-microdrive-"};
        if (std::none_of(std::begin(unsaved), std::end(unsaved), [&](const char* part) { return name.find(part) == at; }))
            return true;
    }
    return bool(ec);
}

// Writes a new LifeDrive drive as a sparse file, in the machine folder or a temporary file. A drive already in the
// folder is kept if it's the one this updater makes. One from another updater is made again, but only while the
// machine has never been saved.
inline bool prepareLifeDriveDisk(const std::filesystem::path& folder,
                                 const std::vector<lifeDriveFirmware::DrivePiece>& pieces,
                                 std::filesystem::path& temporary, std::string& why) {
    std::error_code ec;
    const auto live = folder / frondMachine::microdriveSibling;
    why = "Could not make the Palm LifeDrive's drive";
    if (!folder.empty() && microdriveMayBeSaved(folder)) {
        why = "This folder has a LifeDrive session, or files from one, so its drive was left as it is. Open the saved "
              "session, or add a new LifeDrive";
        return false;
    }
    std::unique_ptr<frondStorage::Fd> old;
    const auto there = folder.empty() ? std::filesystem::file_status{} : std::filesystem::symlink_status(live, ec);
    if (std::filesystem::exists(there)) {
        why = "The LifeDrive's drive in this folder can't be read, or isn't one Frond made, so it was left as it is";
        // The same lock as an open drive's, so one in use is never replaced.
        old = std::make_unique<frondStorage::Fd>(
            std::filesystem::is_regular_file(there) ? ::open(live.c_str(), O_RDWR | O_CLOEXEC) : -1);
        if (old->fd < 0 || frondStorage::sizeOf(old->fd) != int64_t(lifeDriveFirmware::driveBytes) ||
            !frondStorage::tryLock(old->fd))
            return false;
        bool same = true;
        std::vector<uint8_t> bytes;
        for (const auto& piece : pieces) {
            bytes.resize(piece.bytes.size());
            if (!frondStorage::readAllAt(old->fd, bytes.data(), bytes.size(), piece.offset)) return false;
            if (!(same = std::equal(bytes.begin(), bytes.end(), piece.bytes.begin()))) break;
        }
        if (same) return true;
        std::string id;
        if (!readMicrodriveId(folder / microdrivePendingId, id)) return false;
        why = "Could not make the Palm LifeDrive's drive again for this updater";
    } else if (!folder.empty() && ec && there.type() != std::filesystem::file_type::not_found) {
        return false;
    }
    ec.clear();
    std::filesystem::path temp;
    const auto place = folder.empty() ? std::filesystem::temp_directory_path(ec) : folder;
    if (ec || !frondStorage::createTemp(place, ".frond.tmp-microdrive-image-", temp)) return false;
    const auto fail = [&] {
        frondStorage::removePath(temp);
        return false;
    };
    std::filesystem::resize_file(temp, lifeDriveFirmware::driveBytes, ec);
    if (ec) return fail();
    {
        const frondStorage::Fd fd(::open(temp.c_str(), O_WRONLY | O_CLOEXEC));
        if (fd.fd < 0) return fail();
        for (const auto& piece : pieces)
            if (!frondStorage::writeAllAt(fd.fd, piece.bytes.data(), piece.bytes.size(), piece.offset)) return fail();
        if (!folder.empty() && fsync(fd.fd) < 0) return fail();
    }
    if (folder.empty()) {
        temporary = temp;
        return true;
    }
#ifdef _WIN32
    old.reset();  // an open file can't be replaced
#endif
    std::filesystem::rename(temp, live, ec);
    return ec ? fail() : frondStorage::syncDir(folder);
}

}  // namespace frondNative

#endif
