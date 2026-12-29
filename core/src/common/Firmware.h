#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "device_profile5.h"
#include "lifedrive_import.h"
#include "treo600_import.h"
#include "tungsten_import.h"
#include "tungsten_t5_import.h"

namespace frondImages {

enum class Companion { None, Optional, Required };
struct Layout {
    const char* primary;
    Companion nand;
    bool singleImage;
};

inline Layout layout(int type) {
    const auto* profile = deviceProfile5(type);
    const auto kind = profile ? profile->detect : DeviceDetect5::none;
    if (kind == DeviceDetect5::nandBoot || type == deviceTypeH4350 || deviceTypeIsMaemo5(type))
        return {"boot-nand.bin", Companion::None, true};
    if (type == deviceTypeIpaq210) return {"HPImage.bin", Companion::None, true};
    if (kind == DeviceDetect5::clieHheSplit || deviceTypeIsClieNx5(type))
        return {"firmware.zip", Companion::None, true};
    if (type == deviceTypePalmTungstenT5 || type == deviceTypePalmLifeDrive)
        return {"updater.bin", Companion::None, true};
    if (type == deviceTypePalmTreo680 || deviceTypeIsTreo700p5(type))
        return {"nor.bin", Companion::None, true};
    const auto nand = !profile || !profile->nandSize || type == deviceTypeTreo650 ? Companion::None :
        profile->requiresExplicitNand ? Companion::Required : Companion::Optional;
    return {"nor.bin", nand, false};
}

// Values match TungstenRom.Split on Android.
enum class Archive { Unknown, TungstenT, TungstenT2, EarlyT, Treo600 };
inline Archive identify(const std::string& path) {
    switch (tungstenFirmware::IdentifySplitRom(path)) {
        case tungstenFirmware::SplitRom::tungstenT: return Archive::TungstenT;
        case tungstenFirmware::SplitRom::tungstenT2: return Archive::TungstenT2;
        case tungstenFirmware::SplitRom::earlyT: return Archive::EarlyT;
        default: return treo600Firmware::IsUpdater(path) ? Archive::Treo600 : Archive::Unknown;
    }
}

inline DeviceType5 model(Archive archive) {
    switch (archive) {
        case Archive::TungstenT: return deviceTypeTungstenT;
        case Archive::TungstenT2: return deviceTypeTungstenT2;
        case Archive::Treo600: return deviceTypePalmTreo600;
        default: return deviceTypeInvalid;
    }
}

inline std::string extract(Archive archive, const std::string& input, const std::string& output) {
    if (model(archive) == deviceTypeInvalid) return "Choose a supported firmware archive.";
    return archive == Archive::Treo600 ? treo600Firmware::ImportUpdater(input, output)
                                        : tungstenFirmware::ImportSplitRom(input, output);
}

struct Updater {
    DeviceType5 device = deviceTypeInvalid;
    bool stock = false;
};
inline bool candidate(uint64_t size, bool other) {
    return size >= 4 && size <= (64u << 20) &&
           (other || tungstenT5Firmware::UpdaterSize(size) || lifeDriveFirmware::UpdaterSize(size));
}
inline Updater inspect(const uint8_t* data, size_t size, bool other) {
    if (!candidate(size, other)) return {};
    if (tungstenT5Firmware::IsStockUpdater(data, size)) return {deviceTypePalmTungstenT5, true};
    if (lifeDriveFirmware::IsStockUpdater(data, size)) return {deviceTypePalmLifeDrive, true};
    if (other && tungstenT5Firmware::IsUpdater(data, size)) return {deviceTypePalmTungstenT5, false};
    if (other && lifeDriveFirmware::IsUpdater(data, size)) return {deviceTypePalmLifeDrive, false};
    return {};
}

namespace fs = std::filesystem;

// A pending marker change follows the image backups through recovery.
inline bool finishMarker(const fs::path& folder, bool restore) {
    const auto marker = folder / "any-firmware";
    const auto added = folder / "any-firmware.new";
    const auto removed = folder / "any-firmware.old";
    std::error_code ec;
    for (const auto& path : {added, removed}) {
        const auto status = fs::symlink_status(path, ec);
        if (status.type() == fs::file_type::not_found) continue;
        if (ec || !fs::is_regular_file(status)) return false;
        if (restore && path == removed) {
            fs::rename(removed, marker, ec);
        } else {
            if (restore) {
                fs::remove(marker, ec);
                if (ec) return false;
            }
            fs::remove(path, ec);
        }
        if (ec) return false;
    }
    return true;
}

// With the directory locked, finish a previous install or put the whole pair back.
// Restore any replaced targets first. A missing target still signals rollback if interrupted again.
inline bool recover(const std::vector<fs::path>& targets) {
    struct Saved { fs::path target, backup; bool present; };
    std::vector<Saved> saved;
    bool restore = false;
    std::error_code ec;
    for (const auto& target : targets) {
        auto backup = target;
        backup += ".old";
        const auto prior = fs::symlink_status(backup, ec);
        if (prior.type() == fs::file_type::not_found) continue;
        if (ec || !fs::is_regular_file(prior)) return false;
        const auto current = fs::symlink_status(target, ec);
        const bool missing = current.type() == fs::file_type::not_found;
        if (!missing && (ec || !fs::is_regular_file(current))) return false;
        saved.push_back({target, backup, !missing});
        restore |= missing;
    }
    if (!targets.empty() && !finishMarker(targets.front().parent_path(), restore)) return false;
    for (bool present : {true, false}) {
        for (const auto& image : saved) {
            if (image.present != present) continue;
            if (restore) fs::rename(image.backup, image.target, ec);
            else fs::remove(image.backup, ec);
            if (ec) return false;
        }
    }
    return true;
}

struct Image {
    fs::path target, staged, backup;
    bool replace, moved = false, placed = false;
};

// Deleting the omitted NAND backup commits the drop. Until then recovery needs the old NOR too.
template <typename Remove>
inline bool finishInstall(const fs::path& folder, const std::vector<Image>& images, Remove remove) {
    for (const auto& image : images)
        if (image.moved && !image.replace && !remove(image.backup)) return false;
    // The new images are now complete. Recovery can finish the remaining cleanup.
    if (finishMarker(folder, false))
        for (const auto& image : images)
            if (image.moved && image.replace) remove(image.backup);
    return true;
}

// Call with the firmware directory locked and validated images staged alongside their targets.
// The rx1950 can keep its existing boot loader. A missing optional NAND drops the old image.
inline bool install(const fs::path& folder, const Layout& files, const char* suffix, bool keep,
                    bool hasNand, bool markerOn) {
    if ((!hasNand && (files.nand == Companion::Required || keep)) ||
        (hasNand && files.nand == Companion::None)) return false;
    std::vector<Image> images;
    const auto add = [&](const char* name, bool replace) {
        const auto target = folder / name;
        images.push_back({target, folder / (std::string(name) + suffix), folder / (std::string(name) + ".old"), replace});
    };
    if (!keep) add(files.primary, true);
    if (hasNand || !files.singleImage) add("nand.bin", hasNand);
    std::error_code ec;
    const auto marker = folder / "any-firmware";
    const auto previous = fs::symlink_status(marker, ec);
    const bool hadMarker = previous.type() != fs::file_type::not_found;
    if (hadMarker && !fs::is_regular_file(previous)) return false;
    if (keep && !fs::is_regular_file(fs::symlink_status(folder / files.primary, ec))) return false;
    for (const auto& image : images) {
        if (image.replace && !fs::is_regular_file(fs::symlink_status(image.staged, ec))) return false;
        if (fs::exists(fs::symlink_status(image.backup, ec)) || (ec && ec != std::errc::no_such_file_or_directory)) return false;
        const auto status = fs::symlink_status(image.target, ec);
        if (status.type() != fs::file_type::not_found && !fs::is_regular_file(status)) return false;
    }
    auto rollback = [&] {
        if (!finishMarker(folder, true)) return false;
        for (auto& image : images) {
            if (image.placed) fs::remove(image.target, ec);
            if (image.moved) fs::rename(image.backup, image.target, ec);
        }
        return false;
    };
    for (auto& image : images) {
        if (!fs::exists(image.target, ec)) {
            if (ec) return rollback();
            continue;
        }
        fs::rename(image.target, image.backup, ec);
        if (ec) return rollback();
        image.moved = true;
    }
    // Only change the marker after saving the images, so a missing target signals rollback.
    if (markerOn != hadMarker) {
        if (markerOn) {
            if (!std::ofstream(folder / "any-firmware.new") || !std::ofstream(marker)) return rollback();
        } else {
            fs::rename(marker, folder / "any-firmware.old", ec);
            if (ec) return rollback();
        }
    }
    for (auto& image : images) {
        if (!image.replace) continue;
        fs::rename(image.staged, image.target, ec);
        if (ec) return rollback();
        image.placed = true;
    }
    return finishInstall(folder, images, [&](const fs::path& path) { return fs::remove(path, ec); }) || rollback();
}

}
