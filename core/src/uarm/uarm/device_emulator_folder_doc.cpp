#include "device_emulator_folder_doc.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "device_emulator_folder_names.h"

namespace deviceEmulator {
namespace {

using Status = FolderFs::Status;
using Info = FolderFs::Info;
using folderNames::fold;
using folderNames::match;
using folderNames::nameAllowed;
using folderNames::split;

constexpr Status ok = 0, fileNotFound = 2, pathNotFound = 3, tooManyOpenFiles = 4, accessDenied = 5,
                 invalidHandle = 6, noMoreFiles = 18, sharingViolation = 32, duplicateName = 52, fileExists = 80,
                 invalidParameter = 87, dirNotEmpty = 145, alreadyExists = 183;
constexpr uint32_t attribHidden = 2, attribDirectory = 16, attribArchive = 32;
constexpr uint32_t genericRead = 0x80000000, genericWrite = 0x40000000;
constexpr uint32_t shareRead = 1, shareWrite = 2, shareDelete = 4;
constexpr uint32_t createNew = 1, createAlways = 2, openExisting = 3, openAlways = 4, truncateExisting = 5;
constexpr uint64_t listingLifeMs = 2000;

uint64_t steadyMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}

}  // namespace

DocumentFolderFs::DocumentFolderFs(std::shared_ptr<DocumentTree> tree, Clock clock)
    : tree(std::move(tree)), clock(clock ? std::move(clock) : Clock(steadyMs)) {}
DocumentFolderFs::~DocumentFolderFs() = default;

void DocumentFolderFs::reset() {
    for (auto& file : files) file = {};
    cache.clear();
    rootDoc.clear();
}

std::unique_ptr<FolderFs> DocumentFolderFs::reopen() const { return std::make_unique<DocumentFolderFs>(tree, clock); }

Info DocumentFolderFs::infoOf(const DocEntry& entry) {
    Info info;
    info.name = entry.name;
    info.attributes = entry.directory ? attribDirectory : attribArchive;
    if (!entry.name.empty() && entry.name.front() == u'.') info.attributes |= attribHidden;
    info.created = info.accessed = info.modified = entry.modified;
    info.size = entry.directory ? 0 : entry.size;
    return info;
}

template <class Fn> Status DocumentFolderFs::retried(Fn&& fn) const {
    usedCache = false;
    auto status = fn();
    if ((status == fileNotFound || status == pathNotFound) && usedCache) {
        cache.clear();
        rootDoc.clear();
        usedCache = false;
        status = fn();
    }
    return status;
}

Status DocumentFolderFs::rootId(std::string& id) const {
    if (rootDoc.empty()) {
        std::string next;
        if (const auto status = tree->root(next)) return status;
        rootDoc = std::move(next);
    }
    id = rootDoc;
    return ok;
}

Status DocumentFolderFs::listing(const std::u16string& key, const std::string& id, bool fresh,
                                 const Listing*& result) const {
    const auto now = clock();
    const auto found = cache.find(key);
    if (found != cache.end() && !fresh && found->second.id == id && now - found->second.listed < listingLifeMs) {
        usedCache = true;
        result = &found->second;
        return ok;
    }
    std::vector<DocEntry> entries;
    if (const auto status = tree->list(id, entries)) {
        cache.erase(key);
        return status;
    }
    Listing next;
    next.id = id;
    next.listed = now;
    for (auto& entry : entries) {
        if (!nameAllowed(entry.name, false)) continue;
        auto folded = fold(entry.name);
        next.children.push_back({std::move(entry), std::move(folded)});
    }
    result = &(cache[key] = std::move(next));
    return ok;
}

Status DocumentFolderFs::lookup(const std::u16string& key, const std::string& id, std::u16string_view wanted,
                                bool fresh, Location& result) const {
    const Listing* list = nullptr;
    const bool usedBefore = std::exchange(usedCache, false);
    const auto listed = listing(key, id, fresh, list);
    result.cached = usedCache;
    usedCache = usedCache || usedBefore;
    if (listed) return listed;
    result.parentId = id;
    result.parentKey = key;
    result.name.assign(wanted);
    result.exists = false;
    const Child* found = nullptr;
    for (const auto& child : list->children)
        if (child.entry.name == wanted) { found = &child; break; }
    if (!found) {
        const auto folded = fold(wanted);
        for (const auto& child : list->children) {
            if (child.folded != folded) continue;
            if (found) return duplicateName;
            found = &child;
        }
    }
    if (found) {
        result.exists = true;
        result.entry = found->entry;
        result.name = found->entry.name;
    }
    return ok;
}

Status DocumentFolderFs::walk(const std::vector<std::u16string>& components, size_t count, bool, std::string& id,
                              std::u16string& key) const {
    if (const auto status = rootId(id)) return status;
    key.clear();
    for (size_t i = 0; i < count; ++i) {
        Location step;
        if (const auto status = lookup(key, id, components[i], false, step)) return status;
        if (!step.exists || !step.entry.directory) return pathNotFound;
        id = step.entry.id;
        key += u'\\' + fold(step.name);
    }
    return ok;
}

Status DocumentFolderFs::resolve(std::u16string_view path, Location& result, bool) const {
    std::vector<std::u16string> components;
    if (const auto status = split(path, false, components)) return status;
    result = {};
    if (components.empty()) {
        if (const auto status = rootId(result.entry.id)) return status;
        result.exists = true;
        result.entry.directory = true;
        return ok;
    }
    std::string id;
    std::u16string key;
    if (const auto status = walk(components, components.size() - 1, false, id, key)) return status;
    return lookup(key, id, components.back(), false, result);
}

Status DocumentFolderFs::sharingBlocks(const std::string& id) const {
    for (const auto& file : files)
        if (file.file && file.id == id && !(file.share & shareDelete)) return sharingViolation;
    return ok;
}

Status DocumentFolderFs::open(std::u16string_view path, uint32_t access, uint32_t disposition, uint32_t attributes,
                              Handle& handle, uint32_t share) {
    (void)attributes;
    handle = 0;
    const bool readable = access & genericRead, writable = access & genericWrite;
    if ((!readable && !writable) || disposition < createNew || disposition > truncateExisting ||
        (share & ~(shareRead | shareWrite | shareDelete))) return invalidParameter;
    const bool creates = disposition == createNew || disposition == createAlways || disposition == openAlways;
    const bool truncates = disposition == createAlways || disposition == truncateExisting;
    if (truncates && !writable) return accessDenied;
    const auto slot = std::find_if(files.begin(), files.end(), [](const auto& file) { return !file.file; });
    if (slot == files.end()) return tooManyOpenFiles;
    return retried([&]() -> Status {
        Location target;
        auto status = resolve(path, target);
        if (status != ok) return status;
        if (target.name.empty() || target.entry.directory) return accessDenied;
        if (target.exists && disposition == createNew) return fileExists;
        if (!target.exists && !creates) return fileNotFound;
        // Lists the parent again: another app may have made the name since the cached listing.
        const auto relist = [&]() -> Status {
            const auto parentId = target.parentId;
            const auto parentKey = target.parentKey, name = target.name;
            if (const auto listed = lookup(parentKey, parentId, name, true, target)) return listed;
            if (target.exists && target.entry.directory) return accessDenied;
            if (target.exists && disposition == createNew) return fileExists;
            return ok;
        };
        if (!target.exists && target.cached) {
            if ((status = relist()) != ok) return status;
        }
        bool created = false;
        DocEntry entry = target.entry;
        if (!target.exists) {
            status = tree->create(target.parentId, target.name, false, entry);
            bool clash = status == alreadyExists;
            if (status == ok && entry.name != target.name) {
                // The provider picked another name, so this one exists now.
                tree->remove(entry.id);
                clash = true;
            } else if (status != ok && !clash) {
                return status;
            }
            cache.erase(target.parentKey);
            if (clash) {
                if ((status = relist()) != ok) return status;
                if (!target.exists) return disposition == createNew ? fileExists : alreadyExists;
                entry = target.entry;
            } else {
                created = true;
            }
        }
        const auto undo = [&] { if (created) { tree->remove(entry.id); cache.erase(target.parentKey); } };
        // A shared open must allow the accesses of every existing open, and vice versa.
        for (const auto& previous : files) {
            if (!previous.file || previous.id != entry.id) continue;
            if ((readable && !(previous.share & shareRead)) || (writable && !(previous.share & shareWrite)) ||
                (previous.readable && !(share & shareRead)) || (previous.writable && !(share & shareWrite))) {
                undo();
                return sharingViolation;
            }
        }
        std::unique_ptr<DocFile> file;
        status = tree->open(entry.id, writable, file);
        if (status != ok || !file) {
            undo();
            return status ? status : accessDenied;
        }
        if (target.exists && truncates) {
            status = file->resize(0);
            if (status != ok) return status;
            cache.erase(target.parentKey);
        }
        *slot = {};
        slot->file = std::move(file);
        slot->id = entry.id;
        slot->parentKey = target.parentKey;
        slot->name = entry.name;
        slot->readable = readable;
        slot->writable = writable;
        slot->share = share;
        slot->info = infoOf(entry);
        handle = Handle(slot - files.begin() + 1);
        return ok;
    });
}

Status DocumentFolderFs::close(Handle handle) {
    if (handle == 0 || handle > files.size() || !files[handle - 1].file) return invalidHandle;
    auto& file = files[handle - 1];
    if (file.writable) cache.erase(file.parentKey);
    file = {};
    return ok;
}

Status DocumentFolderFs::read(Handle handle, uint64_t offset, uint8_t* data, uint32_t& count) {
    const auto requested = std::exchange(count, 0);
    if (handle == 0 || handle > files.size() || !files[handle - 1].file) return invalidHandle;
    auto& file = files[handle - 1];
    if (!file.readable) return accessDenied;
    if (offset > uint64_t(INT64_MAX) || (requested && !data)) return invalidParameter;
    if (!requested) return ok;
    uint32_t got = requested;
    const auto status = file.file->read(offset, data, got);
    if (status == ok) count = got;
    return status;
}

Status DocumentFolderFs::write(Handle handle, uint64_t offset, const uint8_t* data, uint32_t& count) {
    const auto requested = std::exchange(count, 0);
    if (handle == 0 || handle > files.size() || !files[handle - 1].file) return invalidHandle;
    auto& file = files[handle - 1];
    if (!file.writable) return accessDenied;
    if (offset > uint64_t(INT64_MAX) - requested || (requested && !data)) return invalidParameter;
    if (!requested) return ok;
    uint32_t put = requested;
    const auto status = file.file->write(offset, data, put);
    if (status == ok) count = put;
    cache.erase(file.parentKey);
    return status;
}

Status DocumentFolderFs::resize(Handle handle, uint64_t size) {
    if (handle == 0 || handle > files.size() || !files[handle - 1].file) return invalidHandle;
    auto& file = files[handle - 1];
    if (!file.writable) return accessDenied;
    if (size > uint64_t(INT64_MAX)) return invalidParameter;
    cache.erase(file.parentKey);
    return file.file->resize(size);
}

Status DocumentFolderFs::stat(Handle handle, Info& info) const {
    if (handle == 0 || handle > files.size() || !files[handle - 1].file) return invalidHandle;
    auto& file = files[handle - 1];
    info = file.info;
    uint64_t size = 0;
    if (const auto status = file.file->size(size)) return status;
    info.size = size;
    return ok;
}

Status DocumentFolderFs::stat(std::u16string_view path, Info& info) const {
    return retried([&]() -> Status {
        Location target;
        const auto status = resolve(path, target);
        if (status != ok) return status;
        if (!target.exists) return fileNotFound;
        info = infoOf(target.entry);
        return ok;
    });
}

Status DocumentFolderFs::find(std::u16string_view wildcard, std::vector<Info>& entries) const {
    entries.clear();
    std::vector<std::u16string> components;
    const auto parsed = split(wildcard, true, components);
    if (parsed != ok) return parsed;
    const auto status = retried([&]() -> Status {
        std::string id;
        std::u16string key;
        if (const auto walked = walk(components, components.empty() ? 0 : components.size() - 1, false, id, key))
            return walked;
        const Listing* list = nullptr;
        if (const auto listed = listing(key, id, true, list)) return listed;
        const auto pattern = components.empty() ? u"*" : fold(components.back());
        entries.clear();
        for (const auto& child : list->children)
            if (match(pattern, child.folded)) entries.push_back(infoOf(child.entry));
        return ok;
    });
    if (status != ok) return status;
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return entries.empty() ? noMoreFiles : ok;
}

Status DocumentFolderFs::space(Space& size) const { return tree->space(size); }

Status DocumentFolderFs::mkdir(std::u16string_view path) {
    return retried([&]() -> Status {
        Location target;
        auto status = resolve(path, target);
        if (status != ok) return status;
        if (target.exists) return alreadyExists;
        DocEntry entry;
        status = tree->create(target.parentId, target.name, true, entry);
        if (status != ok) return status;
        cache.erase(target.parentKey);
        if (entry.name != target.name) {
            tree->remove(entry.id);
            return alreadyExists;
        }
        return ok;
    });
}

Status DocumentFolderFs::rmdir(std::u16string_view path) {
    return retried([&]() -> Status {
        Location target;
        auto status = resolve(path, target);
        if (status != ok) return status;
        if (!target.exists) return pathNotFound;
        if (target.name.empty() || !target.entry.directory) return accessDenied;
        std::vector<DocEntry> children;
        status = tree->list(target.entry.id, children);
        if (status != ok) return status;
        if (!children.empty()) return dirNotEmpty;
        status = tree->remove(target.entry.id);
        cache.clear();
        return status;
    });
}

Status DocumentFolderFs::move(std::u16string_view from, std::u16string_view to) {
    return retried([&]() -> Status {
        Location source, target;
        auto status = resolve(from, source);
        if (status != ok) return status;
        if (!source.exists) return fileNotFound;
        status = resolve(to, target);
        if (status != ok) return status;
        if (source.name.empty() || target.name.empty()) return accessDenied;
        if (const auto denied = sharingBlocks(source.entry.id)) return denied;
        std::u16string newName = target.name;
        if (target.exists) {
            // Case-only renames can reuse the current name, but cannot replace another file.
            auto spelled = to;
            while (!spelled.empty() && (spelled.back() == u'/' || spelled.back() == u'\\')) spelled.remove_suffix(1);
            const auto lastSeparator = spelled.find_last_of(u"/\\");
            const std::u16string spelling(lastSeparator == spelled.npos ? spelled : spelled.substr(lastSeparator + 1));
            if (source.name != target.name || source.name == spelling) return alreadyExists;
            if (source.parentId != target.parentId) return alreadyExists;
            newName = spelling;
        }
        std::string id;
        if (source.parentId == target.parentId) {
            status = tree->rename(source.entry.id, newName, id);
        } else {
            status = moveRenamed(source, target.parentId, newName);
        }
        cache.clear();
        return status;
    });
}

// Renames in the source folder first, so a file in the destination with the old name doesn't block the move. When the
// source folder already holds the new name, the file goes over under a temporary name. Each step is undone on failure.
Status DocumentFolderFs::moveRenamed(const Location& source, const std::string& to, const std::u16string& name) {
    std::string id = source.entry.id;
    if (source.name == name) return tree->move(id, source.parentId, to, id);
    // Taken unless it is free or only names the source itself (a case change).
    const auto taken = [&](const std::u16string& wanted, bool fresh, bool& result) -> Status {
        Location there;
        const auto status = lookup(source.parentKey, source.parentId, wanted, fresh, there);
        if (status == duplicateName) {
            result = true;
            return ok;
        }
        result = there.exists && there.entry.id != id;
        return status;
    };
    std::u16string first = name;
    bool busy = false;
    if (const auto status = taken(first, true, busy)) return status;
    for (unsigned n = 1; busy; ++n) {
        first = u"~frond-move-";
        for (const char c : std::to_string(n)) first += char16_t(c);
        if (const auto status = taken(first, false, busy)) return status;
    }
    std::string renamed;
    if (const auto status = tree->rename(id, first, renamed)) return status;
    std::string moved;
    if (const auto status = tree->move(renamed, source.parentId, to, moved)) {
        std::string back;
        tree->rename(renamed, source.name, back);
        return status;
    }
    if (first == name) return ok;
    std::string last;
    if (const auto status = tree->rename(moved, name, last)) {
        std::string back, restored;
        if (tree->move(moved, to, source.parentId, back) == ok) tree->rename(back, source.name, restored);
        return status;
    }
    return ok;
}

Status DocumentFolderFs::remove(std::u16string_view path) {
    return retried([&]() -> Status {
        Location target;
        auto status = resolve(path, target);
        if (status != ok) return status;
        if (!target.exists) return fileNotFound;
        if (target.name.empty() || target.entry.directory) return accessDenied;
        if (const auto denied = sharingBlocks(target.entry.id)) return denied;
        status = tree->remove(target.entry.id);
        cache.erase(target.parentKey);
        return status;
    });
}

Status DocumentFolderFs::setInfo(std::u16string_view path, uint32_t, uint64_t, uint64_t, uint64_t modified) {
    return retried([&]() -> Status {
        Location target;
        const auto status = resolve(path, target);
        if (status != ok) return status;
        if (!target.exists) return fileNotFound;
        if (target.name.empty()) return accessDenied;
        // Read-only and hidden bits have no document equivalent. A date that cannot be set is ignored.
        if (modified && !target.entry.directory) {
            std::unique_ptr<DocFile> file;
            if (tree->open(target.entry.id, true, file) == ok && file) file->setModified(modified);
            cache.erase(target.parentKey);
        }
        return ok;
    });
}

}  // namespace deviceEmulator
