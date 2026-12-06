#ifndef FROND_DEVICE_EMULATOR_FOLDER_FS_H
#define FROND_DEVICE_EMULATOR_FOLDER_FS_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace deviceEmulator {

// What the guest sees as the storage card: Win32 paths and error numbers. Backends are ready when built.
class FolderFs {
public:
    using Status = uint32_t;  // Win32 error number, zero on success.
    using Handle = uint16_t;

    struct Info {
        std::u16string name;
        uint32_t attributes = 0;
        uint64_t created = 0, accessed = 0, modified = 0;  // FILETIME, in 100 ns ticks.
        uint64_t size = 0;
    };
    struct Space {
        uint64_t available = 0, capacity = 0, free = 0;
    };

    virtual ~FolderFs() = default;
    FolderFs() = default;
    FolderFs(const FolderFs&) = delete;
    FolderFs& operator=(const FolderFs&) = delete;

    // True once the backend can no longer reach its files.
    virtual bool lost() const { return false; }
    virtual void reset() = 0;
    // A new instance on the same files with its own handles, or null if that is not possible.
    virtual std::unique_ptr<FolderFs> reopen() const = 0;

    virtual Status open(std::u16string_view path, uint32_t access, uint32_t disposition, uint32_t attributes,
                        Handle& handle, uint32_t share = 7) = 0;
    virtual Status close(Handle handle) = 0;
    virtual Status read(Handle handle, uint64_t offset, uint8_t* data, uint32_t& count) = 0;
    virtual Status write(Handle handle, uint64_t offset, const uint8_t* data, uint32_t& count) = 0;
    virtual Status resize(Handle handle, uint64_t size) = 0;
    virtual Status stat(Handle handle, Info& info) const = 0;
    virtual Status stat(std::u16string_view path, Info& info) const = 0;
    virtual Status find(std::u16string_view wildcard, std::vector<Info>& entries) const = 0;
    virtual Status space(Space& space) const = 0;
    virtual Status mkdir(std::u16string_view path) = 0;
    virtual Status rmdir(std::u16string_view path) = 0;
    virtual Status move(std::u16string_view from, std::u16string_view to) = 0;
    virtual Status remove(std::u16string_view path) = 0;
    virtual Status setInfo(std::u16string_view path, uint32_t attributes, uint64_t created, uint64_t accessed,
                           uint64_t modified) = 0;
};

}  // namespace deviceEmulator

#endif
