#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "storage/FatNames.h"

namespace frondNet::mRouterFiles {

using Bytes = std::vector<uint8_t>;
constexpr uint16_t createFile = 0x29;
constexpr uint16_t renameFile = 0x1f;
constexpr uint16_t replaceFile = 0x31;
constexpr uint16_t makeFolder = 0x20;
constexpr uint16_t removeFolder = 0x21;
constexpr uint16_t deleteFile = 0x1b;
constexpr int32_t alreadyExists = -11;

class Stream {
   public:
    virtual ~Stream() = default;
    virtual void Send(const uint8_t* data, size_t count) = 0;
    virtual void Receive(uint8_t* data, size_t count) = 0;
};

struct Entry {
    std::string name;
    uint32_t size;
    bool folder;
    uint64_t modified{0};    // microseconds since 0 AD on the phone's own clock
    uint32_t attributes{0};  // see SetAttributes
};

struct Listing {
    std::vector<Entry> entries;
    bool whole{true};  // false if a name couldn't be read or there were too many
};

struct BadReply : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline bool IsUploadStageName(const std::string& name) {
    const auto upper = frondStorage::fat::asciiUpper(name);
    return upper.size() > 11 && upper.compare(0, 6, "FROND-") == 0 &&
           upper.compare(upper.size() - 5, 5, ".PART") == 0 &&
           upper.find_first_not_of("0123456789", 6) == upper.size() - 5;
}

inline void Require(bool condition) {
    if (!condition) throw BadReply("The phone returned an invalid file service reply.");
}

inline uint16_t Read16(const uint8_t* at) {
    return uint16_t(at[0]) | uint16_t(at[1]) << 8;
}

inline uint32_t Read32(const uint8_t* at) {
    return uint32_t(Read16(at)) | uint32_t(Read16(at + 2)) << 16;
}

inline void Append16(Bytes& into, uint16_t value) {
    into.push_back(uint8_t(value));
    into.push_back(uint8_t(value >> 8));
}

inline void Append32(Bytes& into, uint32_t value) {
    Append16(into, uint16_t(value));
    Append16(into, uint16_t(value >> 16));
}

inline Bytes Word(uint32_t value) {
    Bytes bytes;
    Append32(bytes, value);
    return bytes;
}

inline void AppendPath(Bytes& into, const std::string& path) {
    const auto wide = frondStorage::fat::utf16(path);
    if (wide.size() > 255 || path.find('\0') != std::string::npos ||
        frondStorage::fat::utf8(wide) != path)
        throw std::runtime_error("Use a valid phone path of up to 255 UTF-16 code units.");
    Append16(into, uint16_t(wide.size() * 2));
    for (auto unit : wide) Append16(into, unit);
}

// Each directory entry includes two UTF-16 names and optional MIME data. With unreadable, an entry whose name can't be
// used is left out and that gets set.
inline void AppendDirectory(const Bytes& bytes, std::vector<Entry>& entries, bool* unreadable = nullptr) {
    constexpr size_t metadata = 40;
    const auto aligned = [](size_t bytes) { return (bytes + 3) & ~size_t(3); };
    for (size_t offset = 0; offset < bytes.size();) {
        Require(bytes.size() - offset >= metadata);
        const auto* record = bytes.data() + offset;
        const auto aliasLength = Read32(record);
        const auto extraBytes = Read32(record + 4);
        const auto nameLength = Read32(record + 36);
        Require((nameLength > 0 || unreadable) && nameLength <= 255 && aliasLength <= 255);
        Require(extraBytes <= bytes.size() - offset);
        const size_t size = aligned(aligned(metadata + 2 * nameLength) + 2 * aliasLength + extraBytes);
        Require(bytes.size() - offset >= size && entries.size() < 4096);
        std::u16string name;
        for (size_t i = 0; i < nameLength; ++i) name.push_back(Read16(record + metadata + 2 * i));
        const auto utf8 = frondStorage::fat::utf8(name);
        offset += size;
        const bool readable = !name.empty() && frondStorage::fat::utf16(utf8) == name &&
                              utf8.find_first_of("/\\:\t\r\n") == std::string::npos && utf8.find('\0') == std::string::npos;
        if (unreadable && (!readable || std::any_of(name.begin(), name.end(), [](char16_t c) { return c < 32 || c == 127; }))) {
            *unreadable = true;
            continue;
        }
        Require(readable);
        if (utf8 != "." && utf8 != "..")
            entries.push_back({utf8, Read32(record + 12), (Read32(record + 8) & 0x10) != 0,
                               Read32(record + 16) | uint64_t(Read32(record + 20)) << 32, Read32(record + 8)});
    }
}

class GuestError : public std::runtime_error {
   public:
    GuestError(const char* action, int32_t status, uint16_t operation = 0)
        : std::runtime_error(std::string(action) + " failed (Symbian error " + std::to_string(status) + ")."),
          code(status), operation(operation) {}
    const int32_t code;
    const uint16_t operation;
};

class Client {
   public:
    explicit Client(Stream& stream) : stream(stream) {
        constexpr std::array<uint8_t, 40> request{
            0, 0, 0, 0, 'S', 'C', 'R', 'F', 'S',
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            6, 0, 0, 0};
        stream.Send(request.data(), request.size());
        const auto status = ReadWord();
        if (status) throw GuestError("Open file service", static_cast<int32_t>(status));
    }

    std::vector<Entry> Drives() {
        auto drives = Checked(0x13, {}, "List drives");
        Require(drives.size() == 26);
        std::vector<Entry> entries;
        for (size_t i = 0; i < drives.size(); ++i)
            if (drives[i]) entries.push_back({std::string(1, char('A' + i)) + ':', 0, true});
        return entries;
    }

    std::vector<Entry> List(const std::string& folder) {
        const auto handle = Open(0x10, 0x10, DirectoryPath(folder), "Open folder");
        std::vector<Entry> entries;
        for (size_t replies = 0;; ++replies) {
            Require(replies < 4096);
            auto reply = Exchange(0x12, handle);
            if (reply.status == endOfFile) break;
            if (reply.status) throw GuestError("Read folder", reply.status);
            if (reply.data.empty()) break;
            AppendDirectory(reply.data, entries);
        }
        Close(handle);
        return entries;
    }

    // As List, but leaves out what can't be read and stops at the limit.
    Listing ListSome(const std::string& folder) {
        const auto handle = Open(0x10, 0x10, DirectoryPath(folder), "Open folder");
        Listing out;
        bool unreadable = false;
        for (size_t replies = 0;; ++replies) {
            auto reply = Exchange(0x12, handle);
            if (reply.status == endOfFile) break;
            if (reply.status) throw GuestError("Read folder", reply.status);
            if (reply.data.empty()) break;
            std::vector<Entry> some;
            AppendDirectory(reply.data, some, &unreadable);
            const auto room = std::min(some.size(), largestListing - out.entries.size());
            out.entries.insert(out.entries.end(), some.begin(), some.begin() + std::ptrdiff_t(room));
            if (room < some.size() || replies == largestListing) {
                out.whole = false;
                break;
            }
        }
        Close(handle);
        out.whole = out.whole && !unreadable;
        return out;
    }

    void Download(const std::string& path, const std::function<void(const Bytes&)>& write) {
        const auto handle = Open(0x16, 1, path, "Open file");
        auto request = handle;
        Append32(request, chunkBytes);
        for (;;) {
            auto reply = Exchange(0x18, request);
            if (reply.status == endOfFile) break;
            if (reply.status) throw GuestError("Read file", reply.status);
            Require(reply.data.size() <= chunkBytes);
            if (reply.data.empty()) break;
            write(reply.data);
        }
        Close(handle);
    }

    void Upload(const std::string& path, const std::string& temporary,
                const std::function<size_t(uint8_t*, size_t)>& read, bool replace = false) {
        const auto handle = Open(createFile, 0x200, temporary, "Create upload file");
        std::array<uint8_t, chunkBytes> buffer;
        for (;;) {
            const auto count = read(buffer.data(), buffer.size());
            if (!count) break;
            Require(count <= buffer.size());
            auto request = handle;
            request.insert(request.end(), buffer.begin(), buffer.begin() + count);
            Empty(0x19, request, "Write file");
        }
        Empty(0x1d, handle, "Flush file");
        Close(handle);
        Bytes rename;
        AppendPath(rename, temporary);
        AppendPath(rename, path);
        Empty(replace ? replaceFile : renameFile, rename, replace ? "Replace file" : "Rename upload file");
    }

    // On the same drive. A name that's taken is refused.
    void Rename(const std::string& from, const std::string& to) {
        Bytes request;
        AppendPath(request, from);
        AppendPath(request, to);
        Empty(renameFile, request, "Rename");
    }

    void RemoveUpload(const std::string& path) {
        try { Delete(path, false); }
        catch (const GuestError& error) {
            if (error.code != -1 && error.code != -12) throw;
        }
    }

    void RemoveStaleUploads(const std::string& folder) {
        std::vector<Entry> entries;
        try { entries = List(folder); }
        catch (const GuestError& error) {
            if (error.code == -1 || error.code == -12) return;
            throw;
        }
        for (const auto& entry : entries) {
            if (!entry.folder && IsUploadStageName(entry.name))
                RemoveUpload(DirectoryPath(folder) + entry.name);
        }
    }

    // As above, but a copy that can't be listed or removed is left. False if one may be there still.
    bool TryRemoveStaleUploads(const std::string& folder) {
        Listing found;
        try { found = ListSome(folder); }
        catch (const GuestError& error) { return error.code == -1 || error.code == -12; }
        for (const auto& entry : found.entries) {
            if (entry.folder || !IsUploadStageName(entry.name)) continue;
            try { RemoveUpload(DirectoryPath(folder) + entry.name); }
            catch (const GuestError&) { found.whole = false; }
        }
        return found.whole;
    }

    void Mkdir(const std::string& path) {
        Bytes request;
        AppendPath(request, DirectoryPath(path));
        Empty(makeFolder, request, "Make folder");
    }

    void Delete(const std::string& path, bool folder) {
        Bytes request;
        AppendPath(request, folder ? DirectoryPath(path) : path);
        Empty(folder ? removeFolder : deleteFile, request, folder ? "Remove folder" : "Delete file");
    }

    // Read only 1, hidden 2, system 4 and archive 0x20.
    void SetAttributes(const std::string& path, uint32_t set, uint32_t clear) {
        auto request = Word(set);
        Append32(request, clear);
        AppendPath(request, path);
        Empty(0x22, request, "Set file attributes");
    }

    // Microseconds since 0 AD.
    void SetModified(const std::string& path, uint64_t time) {
        auto request = Word(uint32_t(time));
        Append32(request, uint32_t(time >> 32));
        AppendPath(request, path);
        Empty(0x24, request, "Set file time");
    }

   private:
    static constexpr size_t chunkBytes = 4096;
    static constexpr size_t largestListing = 16384;  // entries, and replies
    static constexpr int32_t endOfFile = -25;

    struct Reply {
        int32_t status;
        Bytes data;
    };

    static std::string DirectoryPath(const std::string& path) {
        return !path.empty() && path.back() == '\\' ? path : path + '\\';
    }

    uint32_t ReadWord() {
        std::array<uint8_t, 4> word{};
        stream.Receive(word.data(), word.size());
        return Read32(word.data());
    }

    Reply Exchange(uint16_t operation, const Bytes& data) {
        Bytes request = Word(uint32_t(data.size() + 4));
        Append16(request, operation);
        Append16(request, ++sequence);
        request.insert(request.end(), data.begin(), data.end());
        stream.Send(request.data(), request.size());

        const uint32_t length = ReadWord();
        Require(length >= 8 && length <= 65534);
        std::array<uint8_t, 8> header{};
        stream.Receive(header.data(), header.size());
        Require(Read16(header.data()) == 0x11 && Read16(header.data() + 2) == sequence);
        Reply reply{static_cast<int32_t>(Read32(header.data() + 4)), Bytes(length - header.size())};
        if (!reply.data.empty()) stream.Receive(reply.data.data(), reply.data.size());
        return reply;
    }

    Bytes Checked(uint16_t operation, const Bytes& data, const char* action) {
        auto reply = Exchange(operation, data);
        if (reply.status) throw GuestError(action, reply.status, operation);
        return std::move(reply.data);
    }

    void Empty(uint16_t operation, const Bytes& data, const char* action) {
        Require(Checked(operation, data, action).empty());
    }

    Bytes Open(uint16_t operation, uint32_t mode, const std::string& path, const char* action) {
        auto request = Word(mode);
        AppendPath(request, path);
        auto handle = Checked(operation, request, action);
        Require(handle.size() == 4);
        return handle;
    }

    void Close(const Bytes& handle) { Empty(1, handle, "Close file"); }

    Stream& stream;
    uint16_t sequence{};
};

}  // namespace frondNet::mRouterFiles
