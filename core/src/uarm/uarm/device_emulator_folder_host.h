#ifndef FROND_DEVICE_EMULATOR_FOLDER_HOST_H
#define FROND_DEVICE_EMULATOR_FOLDER_HOST_H

#include <filesystem>
#include <memory>
#include <string>

#include "device_emulator_folder_fs.h"

namespace deviceEmulator {

// A folder on the host filesystem.
class HostFolderFs final : public FolderFs {
public:
    HostFolderFs();
    ~HostFolderFs() override;

    bool mount(const std::filesystem::path& path, std::string& error);
    bool mounted() const;
    void reset() override;
    std::unique_ptr<FolderFs> reopen() const override;

    Status open(std::u16string_view path, uint32_t access, uint32_t disposition, uint32_t attributes,
                Handle& handle, uint32_t share = 7) override;
    Status close(Handle handle) override;
    Status read(Handle handle, uint64_t offset, uint8_t* data, uint32_t& count) override;
    Status write(Handle handle, uint64_t offset, const uint8_t* data, uint32_t& count) override;
    Status resize(Handle handle, uint64_t size) override;
    Status stat(Handle handle, Info& info) const override;
    Status stat(std::u16string_view path, Info& info) const override;
    Status find(std::u16string_view wildcard, std::vector<Info>& entries) const override;
    Status space(Space& space) const override;
    Status mkdir(std::u16string_view path) override;
    Status rmdir(std::u16string_view path) override;
    Status move(std::u16string_view from, std::u16string_view to) override;
    Status remove(std::u16string_view path) override;
    Status setInfo(std::u16string_view path, uint32_t attributes, uint64_t created, uint64_t accessed,
                   uint64_t modified) override;

private:
    struct State;
    std::unique_ptr<State> state;
    std::filesystem::path path;
};

}  // namespace deviceEmulator

#endif
