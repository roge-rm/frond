#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../NokiaGeosMmcImage.h"
#include "../radio/MessagingFax.h"

namespace frondMachine {
namespace fs = std::filesystem;

inline constexpr uint32_t magic = 0x19800819, firstNamedVersion = 6, newestVersion = 9;

enum class Import { Ready, Invalid, Newer, Older, UnknownDevice };

inline Import checkImport(uint64_t signature, uint64_t version, bool known) {
    if (signature != magic) return Import::Invalid;
    if (version > newestVersion) return Import::Newer;
    if (version < firstNamedVersion) return Import::Older;
    return known ? Import::Ready : Import::UnknownDevice;
}

// Creation and import try the original name first. A duplicate always gets a number.
template <typename Taken>
std::string freeName(const std::string& base, bool duplicate, Taken taken) {
    if (!duplicate && !taken(base)) return base;
    for (uint64_t i = 2;; ++i) {
        auto candidate = base + " " + std::to_string(i);
        if (!taken(candidate)) return candidate;
    }
}

inline bool leaf(std::string_view name) {
#ifdef _WIN32
    if (name.find_first_of("\\:") != name.npos) return false;
#endif
    return !name.empty() && name != "." && name != ".." &&
           name.find('/') == name.npos && name.find('\0') == name.npos;
}

// Archive paths always use a single cards/ prefix. Old SIBO sessions may carry opaque pages.
inline uint64_t faxLimit(std::string_view relative) {
    using Fax = frondRadio::MessagingFax;
    return relative.substr(0, 6) == "cards/" && Fax::PageName(relative.substr(6)) ? Fax::maxBytes : 0;
}

inline constexpr auto geosStartMmc = "nokia-geos-mmc.img";

inline uint64_t geosLimit(std::string_view device, std::string_view relative, bool unsavedDuplicate) {
    const bool mmc = device == "nokia-9110" || device == "nokia-9110i";
    if (mmc && unsavedDuplicate && relative == geosStartMmc) return frondNokiaGeosMmcImage::maxBytes;
    if (mmc || device == "nokia-9000" || device == "nokia-9000i") return faxLimit(relative);
    return 0;
}

// Check files under a locked machine root or in private import staging before copying them.
inline bool geosFile(const fs::path& folder, std::string_view device, std::string_view relative,
                     bool unsavedDuplicate) {
    if (!geosLimit(device, relative, unsavedDuplicate)) return false;
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(folder, ec))) return false;
    if (relative != geosStartMmc)
        return frondRadio::MessagingFax::IsPage(folder / "cards", std::string(relative.substr(6)));
    const auto image = folder / geosStartMmc;
    if (!fs::is_regular_file(fs::symlink_status(image, ec))) return false;
    const auto length = fs::file_size(image, ec);
    if (ec || !frondNokiaGeosMmcImage::fits(length)) return false;
    std::ifstream file(image, std::ios::binary);
    char header[7];
    if (!file.read(header, sizeof header)) return false;
    const std::string_view magic(header, sizeof header);
    return magic != "FRONDSD" && magic != "FRONDCF";
}

// Claim a fresh machine directory. Existing folders, even empty ones, belong to someone else.
inline bool reserve(const fs::path& root, const std::string& id) {
    if (!leaf(id)) return false;
    const auto name = fs::u8path(id);
    if (name.has_root_path()) return false;
    std::error_code ec;
    fs::create_directories(root, ec);
    return !ec && fs::create_directory(root / name, ec);
}

inline bool ignored(std::string_view name) {
    for (const auto part : {".frond.tmp-", ".frondsd.tmp-", ".frondms.tmp-", ".frondsd.journal-",
                            ".frondmsp.journal-", ".frondms.journal-", ".frondnand.tmp-", ".frondnand.journal-",
                            ".frondcf.tmp-", ".frondcf.journal-", ".gen-"})
        if (name.find(part) != name.npos) return true;
    return name.find("microdrive.journal-") == 0 || name.find(".microdrive.journal-") == 0;
}

enum class File { Private, Session, Settings, Media, Companion, PackedNand };

// Sync identity, locks and journals stay with the source. Check device-specific media separately.
inline File classify(std::string_view name) {
    if (!leaf(name) || ignored(name)) return File::Private;
    if (name == "nand.frondnand.gz") return File::PackedNand;
    for (const auto media : {"sd.frondsd", "sd2.frondsd", "ms.frondms", "ms.frondmsp",
                             "nand.frondnand", "slot.json", "slot2.json"})
        if (name == media) return File::Media;
    for (const auto companion : {"microdrive.img", "microdrive.id", "microdrive.commit", "zaurus-nand.bin",
                                 "zaurus-prom.bin", "cf.frondcf", "cf-slot.json", "jacket-cf.frondcf"})
        if (name == companion) return File::Companion;
    const auto ends = [&](std::string_view suffix) {
        return name.size() >= suffix.size() && name.substr(name.size() - suffix.size()) == suffix;
    };
    if (ends(".frond.settings.json")) return File::Settings;
    if (ends(".frond")) return File::Session;
    return File::Private;
}

inline bool packable(std::string_view name, bool archive) {
    if (archive && name.find('\\') != name.npos) return false;
    const auto type = classify(name);
    if (type == File::Companion) return archive;
    if (type == File::PackedNand) return !archive;
    return type != File::Private;
}

enum class Cards { Link, Copy, None, Missing };

// A linked card held by another machine can only be linked again or left out.
// Without a library card, copy any files left by an unfinished save.
inline Cards duplicateCards(Cards requested, bool hasCard, bool linkAway) {
    if (requested == Cards::Copy && linkAway) return Cards::Missing;
    return hasCard ? requested : Cards::Copy;
}

// Live exports can read a settled save. Separate disks and accessories need a stopped machine.
inline bool canExport(bool locked, bool separateDisk, bool sibo, bool linked) {
    return locked || !(separateDisk || sibo || linked);
}

// Only rename carries the sync identity and the working files to the new name.
inline std::string renamed(const std::string& file, const std::string& source, const std::string& target) {
    for (const auto suffix : {"", ".new", ".settings.json", ".work", ".core", ".sync-id"})
        if (file == source + suffix) return target + suffix;
    return file;
}

using Moves = std::vector<std::pair<fs::path, fs::path>>;

// Call with both folders locked or private. Roll back completed moves in reverse order.
inline bool publish(const fs::path& source, const fs::path& target, const Moves& names) {
    Moves paths;
    for (const auto& [from, to] : names) {
        if (!leaf(from.u8string()) || !leaf(to.u8string())) return false;
        paths.emplace_back(source / from, target / to);
    }
    const auto move = [](const fs::path& from, const fs::path& to) {
        std::error_code ec;
        if (fs::symlink_status(to, ec).type() != fs::file_type::not_found) return false;
        fs::rename(from, to, ec);
        return !ec;
    };
    for (size_t i = 0; i < paths.size(); ++i) {
        if (move(paths[i].first, paths[i].second)) continue;
        while (i) {
            --i;
            move(paths[i].second, paths[i].first);
        }
        return false;
    }
    return true;
}

// The caller holds the run lock and has returned any library cards. Keep the lock until last.
inline bool removeContents(const fs::path& folder, const fs::path& lock) {
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(folder, ec)) || !leaf(lock.u8string())) return false;
    if (!fs::is_regular_file(fs::symlink_status(folder / lock, ec))) return false;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename() != lock) entries.push_back(it->path());
    if (ec) return false;
    for (const auto& path : entries) {
        fs::remove_all(path, ec);
        if (ec) return false;
    }
    return true;
}

}
