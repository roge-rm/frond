#pragma once

#include <array>
#include <filesystem>
#include <fstream>
#include <string_view>
#include "storage/Io.h"

#ifdef _WIN32
#include <io.h>
#endif

namespace frondImages {

class RitaSet {
    using Path = std::filesystem::path;
    using Status = std::filesystem::file_status;
    static Status statusOf(const Path& path) {
        std::error_code ec;
        return std::filesystem::symlink_status(path, ec);
    }

public:
    enum class Family { PSeries, S80, E90 };
    static constexpr std::array<const char*, 3> names{"core.bin", "language.bin", "c-drive.bin"};
    static constexpr size_t limit(Family family) {
        return (family == Family::E90 ? 96u : family == Family::S80 ? 40u : 32u) << 20;
    }

    static bool validName(std::string_view name) {
        return name.size() == 10 && name.substr(0, 4) == "set-" &&
               name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", 4) ==
                   std::string_view::npos;
    }

    static bool directory(const Path& root) { return std::filesystem::is_directory(statusOf(root)); }

    static bool complete(const Path& set, Family family) {
        if (!directory(set)) return false;
        std::error_code ec;
        for (const auto* name : names) {
            const auto path = set / name;
            if (!std::filesystem::is_regular_file(statusOf(path))) return false;
            const auto length = std::filesystem::file_size(path, ec);
            if (ec || !length || length > limit(family)) return false;
        }
        const auto marker = statusOf(set / "any-firmware");
        return marker.type() == std::filesystem::file_type::not_found ||
               (family == Family::PSeries && std::filesystem::is_regular_file(marker));
    }

    static std::string active(const Path& root, Family family) {
        const auto path = root / "active-set";
        if (!directory(root) || !std::filesystem::is_regular_file(statusOf(path))) return {};
        std::ifstream file(path, std::ios::binary);
        std::string name(10, '\0');
        if (!file.read(name.data(), name.size()) || file.peek() != EOF || file.bad() ||
            !validName(name) || !complete(root / name, family)) return {};
        return name;
    }

    // Hold active-set.lock while publishing, removing or pruning. Pending imports have other names.
    // Flush the three images before calling this with a fresh set directory.
    static bool activate(const Path& root, const std::string& name, Family family) {
        namespace fs = std::filesystem;
        if (!directory(root) || !validName(name)) return false;
        const auto set = root / name;
        const auto current = root / "active-set";
        const auto status = statusOf(current);
        if (status.type() != fs::file_type::not_found && !fs::is_regular_file(status)) return false;
        if (!complete(set, family) || !frondStorage::syncDir(set) || !frondStorage::syncDir(root)) return false;
        const auto next = set / ".active-set";
#ifdef _WIN32
        const int fd = _wopen(next.c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
        if (fd < 0) return false;
        const bool synced = _write(fd, name.data(), 10) == 10 && _commit(fd) == 0;
        if (_close(fd) || !synced) return false;
#else
        const int fd = ::open(next.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        if (fd < 0) return false;
        const bool synced = frondStorage::writeAllAt(fd, name.data(), name.size(), 0) && ::fsync(fd) == 0;
        if (::close(fd) || !synced) return false;
#endif
        std::error_code ec;
        fs::rename(next, current, ec);
        if (ec) return false;
        // After the rename the caller must retain the new set, even if the directory flush failed.
        if (frondStorage::syncDir(root)) prune(root, name);
        return true;
    }

    static bool remove(const Path& root) {
        if (!directory(root)) return false;
        std::error_code ec;
        const auto current = root / "active-set";
        if (std::filesystem::is_directory(statusOf(current))) return false;
        std::filesystem::remove(current, ec);
        return !ec && frondStorage::syncDir(root) && prune(root, {});
    }

private:
    static bool prune(const Path& root, const std::string& keep) {
        namespace fs = std::filesystem;
        std::error_code ec;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            const auto name = it->path().filename().u8string();
            if (!validName(name) || name == keep || !directory(it->path())) continue;
            fs::remove_all(it->path(), ec);
            if (ec) return false;
        }
        return !ec;
    }
};

}
