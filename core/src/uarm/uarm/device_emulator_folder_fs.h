#ifndef FROND_DEVICE_EMULATOR_FOLDER_FS_H
#define FROND_DEVICE_EMULATOR_FOLDER_FS_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace deviceEmulator {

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

    FolderFs();
    ~FolderFs();
    FolderFs(const FolderFs&) = delete;
    FolderFs& operator=(const FolderFs&) = delete;

    bool mount(const std::filesystem::path& path, std::string& error);
    bool mounted() const;
    void reset();

    Status open(std::u16string_view path, uint32_t access, uint32_t disposition, uint32_t attributes,
                Handle& handle, uint32_t share = 7);
    Status close(Handle handle);
    Status read(Handle handle, uint64_t offset, uint8_t* data, uint32_t& count);
    Status write(Handle handle, uint64_t offset, const uint8_t* data, uint32_t& count);
    Status resize(Handle handle, uint64_t size);
    Status stat(Handle handle, Info& info) const;
    Status stat(std::u16string_view path, Info& info) const;
    Status find(std::u16string_view wildcard, std::vector<Info>& entries) const;
    Status space(Space& space) const;
    Status mkdir(std::u16string_view path);
    Status rmdir(std::u16string_view path);
    Status move(std::u16string_view from, std::u16string_view to);
    Status remove(std::u16string_view path);
    Status setInfo(std::u16string_view path, uint32_t attributes, uint64_t created, uint64_t accessed, uint64_t modified);

private:
    struct State;
    std::unique_ptr<State> state;
};

}  // namespace deviceEmulator

#endif
