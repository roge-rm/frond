#pragma once

#include <filesystem>
#include <string_view>
#include <vector>

#include "RawPrintFile.h"
#include "storage/Io.h"

namespace frondRadio {

// Each machine keeps its fax pages with its portable files, even when detached.
class MessagingFax {
    using Path = std::filesystem::path;
    using Bytes = std::vector<uint8_t>;

public:
    static constexpr unsigned maxBytes = (2 << 20) + 512;

    static bool PageName(std::string_view name) {
        return name.size() == 14 && name.substr(0, 4) == "fax-" && name.substr(10) == ".tif" &&
               name.substr(4, 6).find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") ==
                   std::string_view::npos;
    }

    static std::vector<std::string> Pages(const Path& folder) {
        std::vector<std::string> pages;
        if (!Directory(folder)) return pages;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const auto name = it->path().filename().u8string();
            if (IsPage(folder, name)) pages.push_back(name);
        }
        return pages;
    }

    static bool IsPage(const Path& folder, const std::string& name) {
        return !Load(folder, name, true).empty();
    }

    static Bytes Read(const Path& folder, const std::string& name) {
        return Load(folder, name, false);
    }

    static bool Publish(const Path& folder, const Bytes& tiff, Path& saved) {
        saved.clear();
        if (!Tiff(tiff)) return false;
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        if (ec || !Directory(folder)) return false;
        Path temp;
        constexpr char prefix[] = ".frond-fax-";
        if (!frondStorage::createTemp(folder, prefix, temp)) return false;
        const auto name = "fax-" + temp.filename().string().substr(sizeof(prefix) - 1) + ".tif";
        frondStorage::removePath(temp);
        const auto directory = std::filesystem::canonical(folder, ec);
        if (ec || !PageName(name)) return false;
        RawPrintFile file((directory / name).string());
        if (RawPrintFile::Output(&file, tiff.data(), tiff.size()) != RawPrintJob::Publication::published)
            return false;
        saved = folder / name;
        return true;
    }

private:
    static bool Directory(const Path& folder) {
        namespace fs = std::filesystem;
        std::error_code ec;
        return fs::is_directory(fs::symlink_status(folder, ec)) &&
               fs::is_directory(fs::symlink_status(frondStorage::folderOf(folder), ec));
    }

    static bool Tiff(const Bytes& bytes) {
        return bytes.size() >= 8 && bytes.size() <= maxBytes &&
               (!std::memcmp(bytes.data(), "II*\0", 4) || !std::memcmp(bytes.data(), "MM\0*", 4));
    }

    static Bytes Load(const Path& folder, const std::string& name, bool headerOnly) {
        if (!PageName(name) || !Directory(folder)) return {};
        const auto path = folder / name;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path, ec))) return {};
#ifdef _WIN32
        const int fd = ::open(path.string().c_str(), O_RDONLY | O_BINARY);
#else
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
#endif
        if (fd < 0) return {};
        struct stat info {};
        Bytes bytes;
        if (!fstat(fd, &info) && S_ISREG(info.st_mode) && info.st_size >= 8 && info.st_size <= maxBytes) {
            bytes.resize(headerOnly ? 8 : info.st_size);
            if (!frondStorage::readAllAt(fd, bytes.data(), bytes.size(), 0) || !Tiff(bytes) ||
                (!headerOnly && (fstat(fd, &info) || size_t(info.st_size) != bytes.size()))) bytes.clear();
        }
        ::close(fd);
        return bytes;
    }
};

}
