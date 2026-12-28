#ifndef FROND_DEVICE_EMULATOR_FOLDER_DOC_H
#define FROND_DEVICE_EMULATOR_FOLDER_DOC_H

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "device_emulator_folder_fs.h"

namespace deviceEmulator {

// A document store reached through opaque IDs, like Android's Storage Access Framework. Statuses are Win32 numbers.
struct DocEntry {
    std::u16string name;
    std::string id;
    bool directory = false;
    uint64_t size = 0, modified = 0;  // modified is FILETIME, in 100 ns ticks.
};

class DocFile {
public:
    using Status = FolderFs::Status;
    virtual ~DocFile() = default;
    virtual Status read(uint64_t at, uint8_t* data, uint32_t& count) = 0;
    virtual Status write(uint64_t at, const uint8_t* data, uint32_t& count) = 0;
    virtual Status resize(uint64_t size) = 0;
    virtual Status size(uint64_t& size) = 0;
    virtual Status setModified(uint64_t) { return 0; }
    // Size and modified time as a listing would show them now. Any error makes the caller list the folder again.
    virtual Status listed(uint64_t& size, uint64_t& modified) { (void)size; (void)modified; return 50; }
};

class DocumentTree {
public:
    using Status = FolderFs::Status;
    virtual ~DocumentTree() = default;
    virtual Status root(std::string& id) = 0;
    virtual Status list(const std::string& dir, std::vector<DocEntry>& entries) = 0;
    // Creates exactly this name, or returns 183.
    virtual Status create(const std::string& parent, std::u16string_view name, bool directory, DocEntry& entry) = 0;
    virtual Status rename(const std::string& id, std::u16string_view name, std::string& newId) = 0;
    virtual Status move(const std::string& id, const std::string& from, const std::string& to, std::string& newId) = 0;
    // The caller has checked that a folder is empty.
    virtual Status remove(const std::string& id) = 0;
    virtual Status open(const std::string& id, bool write, std::unique_ptr<DocFile>& file) = 0;
    virtual Status space(FolderFs::Space& space) = 0;
    virtual bool lost() const = 0;
};

// Win32 card rules over a DocumentTree. Folder listings are cached for two seconds and follow the guest's own changes in
// place, which doesn't make them last longer. A wildcard find always lists again. A name that isn't in a listing lists the
// folder again once the listing is older than its settle time.
class DocumentFolderFs final : public FolderFs {
public:
    using Clock = std::function<uint64_t()>;  // Milliseconds.

    explicit DocumentFolderFs(std::shared_ptr<DocumentTree> tree, Clock clock = {});
    ~DocumentFolderFs() override;

    bool lost() const override { return tree->lost(); }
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
    struct Child {
        DocEntry entry;
        std::u16string folded;
    };
    struct Listing {
        std::string id;
        std::vector<Child> children;
        uint64_t listed = 0, settle = 0;  // Milliseconds.
    };
    struct Location {
        std::string parentId;
        std::u16string parentKey;
        std::u16string name;  // Host spelling when it exists, else as asked. Empty for the root.
        bool exists = false;
        DocEntry entry;
    };
    struct OpenFile {
        std::unique_ptr<DocFile> file;
        std::string id;
        std::u16string parentKey;
        std::u16string name;
        bool readable = false, writable = false;
        uint32_t share = 7;
        Info info;
    };

    Status rootId(std::string& id) const;
    Status listing(const std::u16string& key, const std::string& id, bool fresh, const Listing*& result) const;
    Status resolve(std::u16string_view path, Location& result, bool freshLast = false) const;
    Status walk(const std::vector<std::u16string>& components, size_t count, bool fresh, std::string& id,
                std::u16string& key) const;
    Status lookup(const std::u16string& key, const std::string& id, std::u16string_view wanted, bool fresh,
                  Location& result) const;
    bool settled(const Listing& list) const;
    Status missing(Status status) const;
    void putChild(const std::u16string& parentKey, const std::string& oldId, const DocEntry& entry) const;
    void dropChild(const std::u16string& parentKey, const std::string& id) const;
    void dropFolder(const std::u16string& key) const;
    void refresh(const std::u16string& parentKey, const std::string& id, DocFile& file) const;
    static Info infoOf(const DocEntry& entry);
    template <class Fn> Status retried(Fn&& fn) const;
    Status sharingBlocks(const std::string& id) const;
    Status moveRenamed(const Location& source, const std::string& to, const std::u16string& name, std::string& id);

    std::shared_ptr<DocumentTree> tree;
    Clock clock;
    mutable std::string rootDoc;
    mutable std::map<std::u16string, Listing> cache;
    mutable bool usedCache = false;
    mutable bool justListed = false;  // The last listing() asked the provider.
    mutable bool absent = false;  // The last status came from a listing without the name, not from the provider.
    std::array<OpenFile, 40> files;
};

}  // namespace deviceEmulator

#endif
