#include "device_emulator_folder_fs.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <locale>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

namespace deviceEmulator {
namespace {

namespace fs = std::filesystem;
using Status = FolderFs::Status;
using Info = FolderFs::Info;
constexpr Status ok = 0, fileNotFound = 2, pathNotFound = 3, tooManyOpenFiles = 4, accessDenied = 5,
                 invalidHandle = 6, noMoreFiles = 18, notReady = 21, writeFault = 29, readFault = 30,
                 generalFailure = 31, sharingViolation = 32, duplicateName = 52, fileExists = 80, invalidParameter = 87, diskFull = 112,
                 invalidName = 123, dirNotEmpty = 145, alreadyExists = 183, nameTooLong = 206;
constexpr uint32_t attribReadOnly = 1, attribHidden = 2, attribDirectory = 16, attribArchive = 32, attribNormal = 128;
constexpr uint32_t genericRead = 0x80000000, genericWrite = 0x40000000;
constexpr uint32_t shareRead = 1, shareWrite = 2, shareDelete = 4;
constexpr uint32_t createNew = 1, createAlways = 2, openExisting = 3, openAlways = 4, truncateExisting = 5;
constexpr uint64_t fileTimeEpoch = 116444736000000000ull;
constexpr uint64_t ticksPerSecond = 10000000;

std::u16string fold(std::u16string_view name) {
#ifdef _WIN32
    std::u16string folded(name.size(), u'\0');
    static_assert(sizeof(wchar_t) == sizeof(char16_t));
    if (!name.empty() && LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE,
                                       reinterpret_cast<const wchar_t*>(name.data()), int(name.size()),
                                       reinterpret_cast<wchar_t*>(folded.data()), int(folded.size()),
                                       nullptr, nullptr, 0))
        return folded;
#else
    static const auto unicode = [] {
        for (auto name : {"C.UTF-8", "en_US.UTF-8", "UTF-8"}) {
            try { return std::locale(name); } catch (const std::runtime_error&) {}
        }
        return std::locale::classic();
    }();
    const auto& upper = std::use_facet<std::ctype<wchar_t>>(unicode);
    std::u16string folded(name);
    for (auto& unit : folded) unit = char16_t(upper.toupper(wchar_t(unit)));
    return folded;
#endif
#ifdef _WIN32
    folded.assign(name);
    for (auto& unit : folded) if (unit >= u'a' && unit <= u'z') unit -= u'a' - u'A';
    return folded;
#endif
}

bool nameAllowed(std::u16string_view name, bool wildcard) {
    if (name.empty() || name.size() > 255 || name.back() == u'.' || name.back() == u' ') return false;
    for (size_t i = 0; i < name.size(); ++i) {
        const auto unit = name[i];
        if (unit < 32 || unit == 127 || unit == u':' || unit == u'"' || unit == u'|' || unit == u'<' ||
            unit == u'>' || unit == u'/' || unit == u'\\' || (!wildcard && (unit == u'*' || unit == u'?')))
            return false;
        if (unit >= 0xdc00 && unit <= 0xdfff) return false;
        if (unit >= 0xd800 && unit <= 0xdbff) {
            if (++i >= name.size() || name[i] < 0xdc00 || name[i] > 0xdfff) return false;
        }
    }
    const auto stem = fold(name.substr(0, name.find(u'.')));
    if (stem == u"CON" || stem == u"PRN" || stem == u"AUX" || stem == u"NUL" ||
        stem == u"CONIN$" || stem == u"CONOUT$") return false;
    return stem.size() != 4 || (stem.compare(0, 3, u"COM") != 0 && stem.compare(0, 3, u"LPT") != 0) ||
           ((stem[3] < u'1' || stem[3] > u'9') && stem[3] != u'¹' && stem[3] != u'²' && stem[3] != u'³');
}

Status split(std::u16string_view path, bool search, std::vector<std::u16string>& components) {
    const auto separator = [](char16_t unit) { return unit == u'/' || unit == u'\\'; };
    if (path.size() > 32767) return nameTooLong;
    if (!path.empty() && separator(path.front())) path.remove_prefix(1);
    if (!path.empty() && separator(path.front())) return invalidName;
    while (!path.empty()) {
        const auto end = path.find_first_of(u"/\\");
        const auto component = path.substr(0, end);
        if (!nameAllowed(component, search && end == std::u16string_view::npos)) return invalidName;
        components.emplace_back(component);
        if (end == std::u16string_view::npos) break;
        path.remove_prefix(end + 1);
    }
    return ok;
}

bool match(std::u16string_view pattern, std::u16string_view name) {
    if (pattern == u"*.*") return true;
    if (pattern.size() > 2 && pattern.substr(pattern.size() - 2) == u".*" && name.find(u'.') == name.npos)
        pattern.remove_suffix(2);
    size_t p = 0, n = 0, afterStar = pattern.npos, restart = 0;
    while (n < name.size()) {
        if (p < pattern.size() && (pattern[p] == u'?' || pattern[p] == name[n])) {
            ++p;
            ++n;
        } else if (p < pattern.size() && pattern[p] == u'*') {
            afterStar = ++p;
            restart = n;
        } else if (afterStar != pattern.npos) {
            p = afterStar;
            n = ++restart;
        } else return false;
    }
    while (p < pattern.size() && pattern[p] == u'*') ++p;
    return p == pattern.size();
}

#ifdef _WIN32
using NativeId = HANDLE;
const NativeId bad = INVALID_HANDLE_VALUE;
void closeNative(NativeId fd) { CloseHandle(fd); }
Status lastError() { return GetLastError(); }
#else
using NativeId = int;
constexpr NativeId bad = -1;
void closeNative(NativeId fd) { ::close(fd); }
Status lastError() {
    switch (errno) {
        case ENOENT: return fileNotFound;
        case ENOTDIR: return pathNotFound;
        case EISDIR: case EACCES: case EPERM: case ELOOP: case EROFS: return accessDenied;
        case EMFILE: case ENFILE: return tooManyOpenFiles;
        case EBADF: return invalidHandle;
        case EEXIST: return alreadyExists;
        case EINVAL: return invalidParameter;
        case ENOSPC: case EDQUOT: case EFBIG: return diskFull;
        case ENOTEMPTY: return dirNotEmpty;
        case ENAMETOOLONG: return nameTooLong;
        case EXDEV: return 17;  // ERROR_NOT_SAME_DEVICE
        default: return generalFailure;
    }
}
#endif

class Native {
public:
    Native() = default;
    explicit Native(NativeId id) : id(id) {}
    ~Native() { if (*this) closeNative(id); }
    Native(const Native&) = delete;
    Native& operator=(const Native&) = delete;
    Native(Native&& other) noexcept : id(std::exchange(other.id, bad)) {}
    Native& operator=(Native&& other) noexcept {
        if (this != &other) {
            if (*this) closeNative(id);
            id = std::exchange(other.id, bad);
        }
        return *this;
    }
    explicit operator bool() const { return id != bad; }
    NativeId get() const { return id; }
    NativeId release() { return std::exchange(id, bad); }

private:
    NativeId id = bad;
};

struct Directory {
    Native fd;
#ifdef _WIN32
    fs::path path;
    // No share-delete on these handles, so reparse checks remain valid through the operation.
    std::vector<Native> ancestors;
#endif
};
struct Location {
    Directory parent;
    fs::path name;
    Info info;
    bool exists = false;
};

#ifdef _WIN32
constexpr DWORD directoryFlags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
constexpr DWORD directoryShare = FILE_SHARE_READ | FILE_SHARE_WRITE;

uint64_t ticks(FILETIME stamp) { return uint64_t(stamp.dwHighDateTime) << 32 | stamp.dwLowDateTime; }
FILETIME stamp(uint64_t value) { return {DWORD(value), DWORD(value >> 32)}; }

Status getInfo(NativeId fd, std::u16string name, Info& info) {
    BY_HANDLE_FILE_INFORMATION st{};
    if (!GetFileInformationByHandle(fd, &st)) return lastError();
    if ((st.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || GetFileType(fd) != FILE_TYPE_DISK ||
        (!(st.dwFileAttributes & attribDirectory) && st.nNumberOfLinks != 1)) return accessDenied;
    info = {std::move(name), st.dwFileAttributes, ticks(st.ftCreationTime), ticks(st.ftLastAccessTime),
            ticks(st.ftLastWriteTime), st.dwFileAttributes & attribDirectory ? 0 :
            uint64_t(st.nFileSizeHigh) << 32 | st.nFileSizeLow};
    return ok;
}

Status getNamedInfo(const Directory& dir, const fs::path& name, Info& info) {
    Native fd(CreateFileW((dir.path / name).c_str(), FILE_READ_ATTRIBUTES, directoryShare | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING, directoryFlags, nullptr));
    if (!fd) return lastError();
    return getInfo(fd.get(), name.u16string(), info);
}

Status openDirectory(Directory& dir, const fs::path& name) {
    auto path = dir.path / name;
    Native child(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                             directoryShare, nullptr, OPEN_EXISTING, directoryFlags, nullptr));
    if (!child) return lastError();
    Info info;
    if (getInfo(child.get(), {}, info) != ok || !(info.attributes & attribDirectory)) return accessDenied;
    dir.ancestors.push_back(std::move(dir.fd));
    dir.fd = std::move(child);
    dir.path = std::move(path);
    return ok;
}

template <class Fn> Status list(const Directory& dir, Fn&& each) {
    WIN32_FIND_DATAW entry{};
    const auto scan = FindFirstFileW((dir.path / L"*").c_str(), &entry);
    if (scan == INVALID_HANDLE_VALUE) {
        const auto error = lastError();
        return error == fileNotFound ? ok : error;
    }
    do {
        auto name = fs::path(entry.cFileName);
        if (name != L"." && name != L".." && !each(std::move(name))) {
            FindClose(scan);
            return ok;
        }
    } while (FindNextFileW(scan, &entry));
    const auto error = lastError();
    FindClose(scan);
    return error == noMoreFiles ? ok : error;
}
#else
uint64_t ticks(timespec stamp) {
    if (stamp.tv_sec < -11644473600ll) return 0;
    return (uint64_t(stamp.tv_sec) * ticksPerSecond + fileTimeEpoch) + uint64_t(stamp.tv_nsec) / 100;
}

timespec stamp(uint64_t value, timespec unchanged) {
    if (!value) return unchanged;
    const auto seconds = int64_t(value / ticksPerSecond) - 11644473600ll;
    const auto clamped = std::clamp<int64_t>(seconds, std::numeric_limits<time_t>::min(),
                                            std::numeric_limits<time_t>::max());
    return {time_t(clamped), long((value % ticksPerSecond) * 100)};
}

timespec atime(const struct stat& st) {
#ifdef __APPLE__
    return st.st_atimespec;
#else
    return st.st_atim;
#endif
}
timespec mtime(const struct stat& st) {
#ifdef __APPLE__
    return st.st_mtimespec;
#else
    return st.st_mtim;
#endif
}
timespec createdTime(const struct stat& st) {
#ifdef __APPLE__
    return st.st_birthtimespec;
#else
    return st.st_ctim;
#endif
}

bool usable(const struct stat& st) {
    // A regular file shared through a hard link can also be named outside the card.
    return S_ISDIR(st.st_mode) || (S_ISREG(st.st_mode) && st.st_nlink == 1);
}

Status fillInfo(std::u16string name, const struct stat& st, Info& info) {
    if (!usable(st)) return accessDenied;
    uint32_t attributes = S_ISDIR(st.st_mode) ? attribDirectory : attribArchive;
    if (!(st.st_mode & S_IWUSR)) attributes |= attribReadOnly;
    if (!name.empty() && name.front() == u'.') attributes |= attribHidden;
    info = {std::move(name), attributes, ticks(createdTime(st)), ticks(atime(st)), ticks(mtime(st)),
            S_ISDIR(st.st_mode) ? 0 : uint64_t(st.st_size)};
    return ok;
}

Status getInfo(NativeId fd, std::u16string name, Info& info) {
    struct stat st{};
    if (fstat(fd, &st) != 0) return lastError();
    return fillInfo(std::move(name), st, info);
}

Status getNamedInfo(const Directory& dir, const fs::path& name, Info& info) {
    struct stat st{};
    if (fstatat(dir.fd.get(), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return lastError();
    return fillInfo(name.u16string(), st, info);
}

constexpr int dirFlags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_DIRECTORY;
constexpr int fileFlags = O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
Status openDirectory(Directory& dir, const fs::path& name) {
    Native child(openat(dir.fd.get(), name.c_str(), dirFlags));
    if (!child) return lastError();
    dir.fd = std::move(child);
    return ok;
}

template <class Fn> Status list(const Directory& dir, Fn&& each) {
    Native reader(openat(dir.fd.get(), ".", dirFlags));
    if (!reader) return lastError();
    const auto scan = fdopendir(reader.get());
    if (!scan) return lastError();
    reader.release();
    Status status = ok;
    while (true) {
        errno = 0;
        const auto entry = readdir(scan);
        if (!entry) {
            if (errno) status = lastError();
            break;
        }
        const std::string_view name = entry->d_name;
        if (name != "." && name != ".." && !each(fs::path(name))) break;
    }
    closedir(scan);
    return status;
}
#endif

Status lookup(const Directory& dir, std::u16string_view wanted, fs::path& name, Info& info, bool& exists) {
    const fs::path exact(wanted);
    auto status = getNamedInfo(dir, exact, info);
    if (status != fileNotFound) {
        if (status == ok) {
#ifdef _WIN32
            WIN32_FIND_DATAW data{};
            const auto actual = FindFirstFileW((dir.path / exact).c_str(), &data);
            if (actual == INVALID_HANDLE_VALUE) return lastError();
            name = fs::path(data.cFileName);
            FindClose(actual);
            info.name = name.u16string();
#else
            name = exact;
#endif
            exists = true;
        }
        return status;
    }

    const auto folded = fold(wanted);
    fs::path alternate;
    bool repeated = false;
    status = list(dir, [&](fs::path candidate) {
        try {
            const auto alternateName = candidate.u16string();
            if (nameAllowed(alternateName, false) && fold(alternateName) == folded) {
                if (!alternate.empty()) { repeated = true; return false; }
                alternate = std::move(candidate);
            }
        } catch (const fs::filesystem_error&) {}  // Host-only name.
        return true;
    });
    if (status != ok) return status;
    if (repeated) return duplicateName;
    exists = !alternate.empty();
    name = exists ? std::move(alternate) : exact;
    return exists ? getNamedInfo(dir, name, info) : ok;
}

struct OpenFile {
    Native fd;
    std::u16string name;
    bool readable = false, writable = false;
#ifndef _WIN32
    uint64_t device = 0, inode = 0;
    uint32_t share = 7;

    bool sameFile(const struct stat& other) const {
        return fd && device == uint64_t(other.st_dev) && inode == uint64_t(other.st_ino);
    }
#endif
};

}  // namespace

struct FolderFs::State {
    Native root;
#ifdef _WIN32
    fs::path rootPath;
#endif
    std::array<OpenFile, 40> files;

    Status directory(const std::vector<std::u16string>& components, size_t count, Directory& result) const {
        if (!root) return notReady;
#ifdef _WIN32
        result.path = rootPath;
        result.fd = Native(CreateFileW(rootPath.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, directoryShare,
                                       nullptr, OPEN_EXISTING, directoryFlags, nullptr));
#else
        result.fd = Native(openat(root.get(), ".", dirFlags));
#endif
        if (!result.fd) return lastError();
        for (size_t i = 0; i < count; ++i) {
            fs::path name;
            Info info;
            bool exists = false;
            auto status = lookup(result, components[i], name, info, exists);
            if (status != ok) return status;
            if (!exists || !(info.attributes & attribDirectory)) return pathNotFound;
            status = openDirectory(result, name);
            if (status != ok) return status;
        }
        return ok;
    }

    Status resolve(std::u16string_view path, Location& result) const {
        std::vector<std::u16string> components;
        auto status = split(path, false, components);
        if (status != ok) return status;
        if (components.empty()) {
            status = directory(components, 0, result.parent);
            if (status != ok) return status;
            result.exists = true;
            return getInfo(result.parent.fd.get(), {}, result.info);
        }
        status = directory(components, components.size() - 1, result.parent);
        return status == ok ? lookup(result.parent, components.back(), result.name, result.info, result.exists) : status;
    }

#ifndef _WIN32
    Status checkRemoval(const Location& location) const {
        struct stat st{};
        if (fstatat(location.parent.fd.get(), location.name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0)
            return lastError();
        for (const auto& file : files)
            if (file.sameFile(st) && !(file.share & shareDelete)) return sharingViolation;
        return ok;
    }
#endif

    const OpenFile* file(Handle handle) const {
        return handle > 0 && handle <= files.size() && files[handle - 1].fd ? &files[handle - 1] : nullptr;
    }
};

FolderFs::FolderFs() : state(std::make_unique<State>()) {}
FolderFs::~FolderFs() = default;

bool FolderFs::mount(const fs::path& path, std::string& error) {
    if (path.empty()) {
        state = std::make_unique<State>();
        error.clear();
        return true;
    }
    auto next = std::make_unique<State>();
#ifdef _WIN32
    std::error_code ec;
    next->rootPath = fs::absolute(path, ec).lexically_normal();
    if (ec) {
        error = "Could not make the storage card folder path absolute";
        return false;
    }
    next->root = Native(CreateFileW(next->rootPath.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                                    directoryShare, nullptr, OPEN_EXISTING, directoryFlags, nullptr));
#else
    next->root = Native(::open(path.c_str(), dirFlags));
#endif
    Info info;
    if (!next->root || getInfo(next->root.get(), {}, info) != ok || !(info.attributes & attribDirectory)) {
        error = "Could not open the storage card folder";
        return false;
    }
    state = std::move(next);
    error.clear();
    return true;
}

bool FolderFs::mounted() const { return bool(state->root); }
void FolderFs::reset() { for (auto& file : state->files) file = {}; }

FolderFs::Status FolderFs::open(std::u16string_view path, uint32_t access, uint32_t disposition,
                                uint32_t attributes, Handle& handle, uint32_t share) {
    handle = 0;
    const bool readable = access & genericRead, writable = access & genericWrite;
    if ((!readable && !writable) || disposition < createNew || disposition > truncateExisting ||
        (share & ~(shareRead | shareWrite | shareDelete))) return invalidParameter;
    const bool creates = disposition == createNew || disposition == createAlways || disposition == openAlways;
    const bool truncates = disposition == createAlways || disposition == truncateExisting;
    if (truncates && !writable) return accessDenied;
    auto openFile = std::find_if(state->files.begin(), state->files.end(), [](const auto& file) { return !file.fd; });
    if (openFile == state->files.end()) return tooManyOpenFiles;
    Location target;
    auto status = state->resolve(path, target);
    if (status != ok) return status;
    if (target.name.empty() || (target.info.attributes & attribDirectory)) return accessDenied;
    if (target.exists && disposition == createNew) return fileExists;
    if (!target.exists && !creates) return fileNotFound;
    if (writable && target.exists && (target.info.attributes & attribReadOnly)) return accessDenied;
#ifdef _WIN32
    Native fd(CreateFileW((target.parent.path / target.name).c_str(), access,
                          share, nullptr, target.exists ? OPEN_EXISTING : CREATE_NEW,
                          FILE_FLAG_OPEN_REPARSE_POINT | (target.exists ? 0 : (attributes & 0x27)), nullptr));
#else
    const int mode = readable && writable ? O_RDWR : writable ? O_WRONLY : O_RDONLY;
    Native fd(openat(target.parent.fd.get(), target.name.c_str(),
                     fileFlags | mode | (target.exists ? 0 : O_CREAT | O_EXCL),
                     (attributes & attribReadOnly) ? 0400 : 0600));
#endif
    if (!fd) return lastError();
    Info actual;
    const auto name = target.name.u16string();
#ifdef _WIN32
    status = getInfo(fd.get(), name, actual);
#else
    struct stat st{};
    if (fstat(fd.get(), &st) != 0) return lastError();
    status = fillInfo(name, st, actual);
#endif
    if (status != ok) return status;
    if (actual.attributes & attribDirectory) return accessDenied;
#ifndef _WIN32
    // A shared open must allow the accesses of every existing open, and vice versa.
    for (const auto& previous : state->files) {
        if (!previous.sameFile(st)) continue;
        if ((readable && !(previous.share & shareRead)) || (writable && !(previous.share & shareWrite)) ||
            (previous.readable && !(share & shareRead)) || (previous.writable && !(share & shareWrite)))
            return sharingViolation;
    }
#endif
    if (target.exists && truncates) {
#ifdef _WIN32
        if (!SetEndOfFile(fd.get())) return lastError();
#else
        if (ftruncate(fd.get(), 0) != 0) return lastError();
#endif
    }
    *openFile = {std::move(fd), name, readable, writable};
#ifndef _WIN32
    openFile->device = uint64_t(st.st_dev);
    openFile->inode = uint64_t(st.st_ino);
    openFile->share = share;
#endif
    handle = Handle(openFile - state->files.begin() + 1);
    return ok;
}

FolderFs::Status FolderFs::close(Handle handle) {
    if (!state->file(handle)) return invalidHandle;
    state->files[handle - 1] = {};
    return ok;
}

FolderFs::Status FolderFs::read(Handle handle, uint64_t offset, uint8_t* data, uint32_t& count) {
    const auto requested = std::exchange(count, 0);
    const auto file = state->file(handle);
    if (!file) return invalidHandle;
    if (!file->readable) return accessDenied;
    if (offset > uint64_t(INT64_MAX) || (requested && !data)) return invalidParameter;
    if (!requested) return ok;
#ifdef _WIN32
    LARGE_INTEGER position{};
    position.QuadPart = int64_t(offset);
    DWORD length = 0;
    if (!SetFilePointerEx(file->fd.get(), position, nullptr, FILE_BEGIN) ||
        !ReadFile(file->fd.get(), data, requested, &length, nullptr)) return lastError();
    count = length;
#else
    ssize_t size;
    do { size = pread(file->fd.get(), data, requested, off_t(offset)); } while (size < 0 && errno == EINTR);
    if (size < 0) {
        const auto error = lastError();
        return error == generalFailure ? readFault : error;
    }
    count = uint32_t(size);
#endif
    return ok;
}

FolderFs::Status FolderFs::write(Handle handle, uint64_t offset, const uint8_t* data, uint32_t& count) {
    const auto requested = std::exchange(count, 0);
    const auto file = state->file(handle);
    if (!file) return invalidHandle;
    if (!file->writable) return accessDenied;
    if (offset > uint64_t(INT64_MAX) - requested || (requested && !data)) return invalidParameter;
    if (!requested) return ok;
#ifdef _WIN32
    LARGE_INTEGER position{};
    position.QuadPart = int64_t(offset);
    DWORD length = 0;
    if (!SetFilePointerEx(file->fd.get(), position, nullptr, FILE_BEGIN) ||
        !WriteFile(file->fd.get(), data, requested, &length, nullptr)) return lastError();
    count = length;
#else
    ssize_t size;
    do { size = pwrite(file->fd.get(), data, requested, off_t(offset)); } while (size < 0 && errno == EINTR);
    if (size < 0) {
        const auto error = lastError();
        return error == generalFailure ? writeFault : error;
    }
    count = uint32_t(size);
#endif
    return ok;
}

FolderFs::Status FolderFs::resize(Handle handle, uint64_t size) {
    const auto file = state->file(handle);
    if (!file) return invalidHandle;
    if (!file->writable) return accessDenied;
    if (size > uint64_t(INT64_MAX)) return invalidParameter;
#ifdef _WIN32
    LARGE_INTEGER position{};
    position.QuadPart = int64_t(size);
    if (!SetFilePointerEx(file->fd.get(), position, nullptr, FILE_BEGIN) || !SetEndOfFile(file->fd.get()))
        return lastError();
#else
    if (ftruncate(file->fd.get(), off_t(size)) != 0) return lastError();
#endif
    return ok;
}

FolderFs::Status FolderFs::stat(Handle handle, Info& info) const {
    const auto file = state->file(handle);
    return file ? getInfo(file->fd.get(), file->name, info) : invalidHandle;
}

FolderFs::Status FolderFs::stat(std::u16string_view path, Info& info) const {
    Location target;
    const auto status = state->resolve(path, target);
    if (status != ok) return status;
    if (!target.exists) return fileNotFound;
    info = std::move(target.info);
    return ok;
}

FolderFs::Status FolderFs::find(std::u16string_view wildcard, std::vector<Info>& entries) const {
    entries.clear();
    std::vector<std::u16string> components;
    const auto parsed = split(wildcard, true, components);
    if (parsed != ok) return parsed;
    Directory dir;
    const auto status = state->directory(components, components.empty() ? 0 : components.size() - 1, dir);
    if (status != ok) return status;
    const auto pattern = components.empty() ? u"*" : fold(components.back());
    const auto listed = list(dir, [&](const fs::path& name) {
        try {
            const auto spelling = name.u16string();
            if (nameAllowed(spelling, false) && match(pattern, fold(spelling))) {
                Info info;
                if (getNamedInfo(dir, name, info) == ok) entries.push_back(std::move(info));
            }
        } catch (const fs::filesystem_error&) {}  // Host-only name.
        return true;
    });
    if (listed != ok) return listed;
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return entries.empty() ? noMoreFiles : ok;
}

FolderFs::Status FolderFs::space(Space& size) const {
    if (!mounted()) return notReady;
#ifdef _WIN32
    ULARGE_INTEGER available{}, total{}, free{};
    if (!GetDiskFreeSpaceExW(state->rootPath.c_str(), &available, &total, &free)) return lastError();
    size = {available.QuadPart, total.QuadPart, free.QuadPart};
#else
    struct statvfs stat{};
    if (fstatvfs(state->root.get(), &stat) != 0) return lastError();
    size = {uint64_t(stat.f_bavail) * stat.f_frsize, uint64_t(stat.f_blocks) * stat.f_frsize,
            uint64_t(stat.f_bfree) * stat.f_frsize};
#endif
    return ok;
}

FolderFs::Status FolderFs::mkdir(std::u16string_view path) {
    Location target;
    const auto status = state->resolve(path, target);
    if (status != ok) return status;
    if (target.exists) return alreadyExists;
#ifdef _WIN32
    return CreateDirectoryW((target.parent.path / target.name).c_str(), nullptr) ? ok : lastError();
#else
    return mkdirat(target.parent.fd.get(), target.name.c_str(), 0700) == 0 ? ok : lastError();
#endif
}

FolderFs::Status FolderFs::rmdir(std::u16string_view path) {
    Location target;
    const auto status = state->resolve(path, target);
    if (status != ok) return status;
    if (!target.exists) return pathNotFound;
    if (target.name.empty() || !(target.info.attributes & attribDirectory)) return accessDenied;
#ifdef _WIN32
    return RemoveDirectoryW((target.parent.path / target.name).c_str()) ? ok : lastError();
#else
    return unlinkat(target.parent.fd.get(), target.name.c_str(), AT_REMOVEDIR) == 0 ? ok : lastError();
#endif
}

FolderFs::Status FolderFs::move(std::u16string_view from, std::u16string_view to) {
    Location source, target;
    auto status = state->resolve(from, source);
    if (status != ok) return status;
    if (!source.exists) return fileNotFound;
    status = state->resolve(to, target);
    if (status != ok) return status;
    if (source.name.empty() || target.name.empty()) return accessDenied;
#ifndef _WIN32
    if (const auto denied = state->checkRemoval(source)) return denied;
#endif
    if (target.exists) {
        // Case-only renames can reuse the current name, but cannot replace another file.
        while (!to.empty() && (to.back() == u'/' || to.back() == u'\\')) to.remove_suffix(1);
        const auto lastSeparator = to.find_last_of(u"/\\");
        const auto spelling = fs::path(lastSeparator == to.npos ? to : to.substr(lastSeparator + 1));
        if (source.name != target.name || source.name == spelling) return alreadyExists;
#ifdef _WIN32
        if (source.parent.path != target.parent.path) return alreadyExists;
#else
        struct stat oldDir{}, newDir{};
        if (fstat(source.parent.fd.get(), &oldDir) != 0 || fstat(target.parent.fd.get(), &newDir) != 0)
            return lastError();
        if (oldDir.st_dev != newDir.st_dev || oldDir.st_ino != newDir.st_ino) return alreadyExists;
#endif
        target.name = spelling;
    }
#ifdef _WIN32
    return MoveFileExW((source.parent.path / source.name).c_str(), (target.parent.path / target.name).c_str(), 0)
        ? ok : lastError();
#elif defined(__linux__) && defined(SYS_renameat2)
    return syscall(SYS_renameat2, source.parent.fd.get(), source.name.c_str(), target.parent.fd.get(),
                   target.name.c_str(), 1u /* RENAME_NOREPLACE */) == 0 ? ok : lastError();
#elif defined(__APPLE__)
    return renameatx_np(source.parent.fd.get(), source.name.c_str(), target.parent.fd.get(),
                        target.name.c_str(), RENAME_EXCL) == 0 ? ok : lastError();
#else
    return generalFailure;
#endif
}

FolderFs::Status FolderFs::remove(std::u16string_view path) {
    Location target;
    const auto status = state->resolve(path, target);
    if (status != ok) return status;
    if (!target.exists) return fileNotFound;
    if (target.name.empty() || (target.info.attributes & (attribDirectory | attribReadOnly))) return accessDenied;
#ifdef _WIN32
    return DeleteFileW((target.parent.path / target.name).c_str()) ? ok : lastError();
#else
    if (const auto denied = state->checkRemoval(target)) return denied;
    return unlinkat(target.parent.fd.get(), target.name.c_str(), 0) == 0 ? ok : lastError();
#endif
}

FolderFs::Status FolderFs::setInfo(std::u16string_view path, uint32_t attributes, uint64_t created,
                                  uint64_t accessed, uint64_t modified) {
    Location target;
    const auto status = state->resolve(path, target);
    if (status != ok) return status;
    if (!target.exists) return fileNotFound;
    if (target.name.empty()) return accessDenied;
#ifdef _WIN32
    const auto name = target.parent.path / target.name;
    Native fd(CreateFileW(name.c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, directoryShare,
                          nullptr, OPEN_EXISTING, directoryFlags, nullptr));
    if (!fd) return lastError();
    Info current;
    if (getInfo(fd.get(), {}, current) != ok) return accessDenied;
    FILE_BASIC_INFO basic{};
    if (!GetFileInformationByHandleEx(fd.get(), FileBasicInfo, &basic, sizeof basic)) return lastError();
    if (attributes) basic.FileAttributes = (attributes & 0x27) ? attributes & 0x27 : attribNormal;
    if (created) basic.CreationTime.QuadPart = int64_t(created);
    if (accessed) basic.LastAccessTime.QuadPart = int64_t(accessed);
    if (modified) basic.LastWriteTime.QuadPart = int64_t(modified);
    if (!SetFileInformationByHandle(fd.get(), FileBasicInfo, &basic, sizeof basic)) return lastError();
#else
    // POSIX has no settable creation date. The host mode holds the guest read-only bit.
    (void)created;
    Native fd(openat(target.parent.fd.get(), target.name.c_str(), O_RDONLY | fileFlags));
    if (!fd) return lastError();
    struct stat st{};
    if (fstat(fd.get(), &st) != 0) return lastError();
    if (!usable(st)) return accessDenied;
    if (accessed || modified) {
        const timespec times[] = {stamp(accessed, atime(st)), stamp(modified, mtime(st))};
        if (futimens(fd.get(), times) != 0) return lastError();
    }
    if (attributes) {
        const auto mode = (attributes & attribReadOnly) ? st.st_mode & ~(S_IWUSR | S_IWGRP | S_IWOTH)
                                                       : st.st_mode | S_IWUSR;
        if (mode != st.st_mode && fchmod(fd.get(), mode & 0777) != 0) return lastError();
    }
#endif
    return ok;
}

}  // namespace deviceEmulator
