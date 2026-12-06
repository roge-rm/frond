#ifndef FROND_DEVICE_EMULATOR_FOLDER_H
#define FROND_DEVICE_EMULATOR_FOLDER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "device_emulator_folder_fs.h"

class S3c2442Machine;

namespace deviceEmulator {

class FolderSharing {
public:
    bool setRoot(const std::filesystem::path& root, std::string& error);
    void setStore(std::unique_ptr<FolderFs> store);
    bool available() const { return bool(files); }
    FolderFs* store() const { return files.get(); }
    void reset();
    // Closes every host handle and keeps the backend.
    void reopen() { restoreHandles(liveHandles()); }
    // A session saves guest IDs only. Loaded IDs stay reserved until the guest closes them.
    uint64_t liveHandles() const;
    void restoreHandles(uint64_t mask);
    uint32_t execute(S3c2442Machine& machine, uint32_t requestPa, uint32_t command);

private:
    struct Request {
        static constexpr size_t size = 0x42c;
        std::array<uint8_t, size> bytes{};

        uint16_t get16(size_t offset) const;
        uint32_t get32(size_t offset) const;
        void put16(size_t offset, uint16_t value);
        void put32(size_t offset, uint32_t value);
        bool path(std::u16string& value, bool second = false) const;
        void putName(const std::u16string& name);
        void putMetadata(const FolderFs::Info& info);
    };

    uint32_t dispatch(S3c2442Machine& machine, Request& request, uint32_t command);
    uint32_t open(Request& request, const std::u16string& name);
    bool closeRetired(uint16_t handle);
    uint32_t transfer(S3c2442Machine& machine, Request& request, bool write);
    uint32_t find(Request& request);
    uint32_t fileInfo(Request& request);

    struct Search {
        std::vector<FolderFs::Info> entries;
        size_t next = 0;
    };

    static constexpr size_t fileSlots = 40;

    struct OpenFile {
        FolderFs::Handle host = 0;
        std::u16string name;
        uint32_t position = 0;
        uint16_t mode = 0;
    };

    std::unique_ptr<FolderFs> files;
    std::array<Search, 40> searches;
    std::array<OpenFile, fileSlots> opened;
    uint64_t retired = 0;
};

}  // namespace deviceEmulator

#endif
