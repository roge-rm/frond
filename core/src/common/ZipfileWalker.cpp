#include "ZipfileWalker.h"

#include <algorithm>
#include <cstdlib>

#include "zip/zip.h"

namespace {
// The size a member declares is read from the archive; larger ones are not unpacked.
constexpr size_t maxEntryBytes = 256u << 20;
}  // namespace

ZipfileWalker::ZipfileWalker(size_t bufferSize, void* buffer) {
    this->buffer = std::make_unique<char[]>(bufferSize);
    if (bufferSize && buffer) memcpy(this->buffer.get(), buffer, bufferSize);

    zip = zip_stream_open(this->buffer.get(), bufferSize, 0, 'r');

    if (zip) {
        entriesTotal = zip_entries_total(zip);
        Next();
    }
}

ZipfileWalker::~ZipfileWalker() {
    if (zip) {
        zip_close(zip);
    }

    if (currentEntryContent) free(currentEntryContent);
}

ZipfileWalker::State ZipfileWalker::GetState() const {
    if (!zip || entriesTotal < 0) return State::stateError;
    if (done) return State::stateDone;

    return State::stateOpen;
}

ZipfileWalker::State ZipfileWalker::Next() {
    while (GetState() == State::stateOpen) {
        if (currentEntryContent) {
            free(currentEntryContent);
            currentEntryContent = nullptr;
        }

        if (static_cast<ssize_t>(iNextEntry) >= entriesTotal) {
            done = true;
            break;
        }

        if (zip_entry_openbyindex(zip, iNextEntry++) < 0) continue;
        if (zip_entry_isdir(zip)) continue;

        break;
    }

    return GetState();
}

uint32_t ZipfileWalker::GetTotalEntries() { return entriesTotal; }

size_t ZipfileWalker::GetCurrentEntrySize() {
    return GetState() == State::stateOpen ? zip_entry_size(zip) : 0;
}

const char* ZipfileWalker::GetCurrentEntryName() {
    if (GetState() != State::stateOpen) return "";

    const char* name = zip_entry_name(zip);
    return name ? name : "";
}

uint8_t* ZipfileWalker::GetCurrentEntryContent() {
    if (currentEntryContent) return currentEntryContent;

    if (GetState() != State::stateOpen || GetCurrentEntrySize() > maxEntryBytes) return nullptr;

    size_t bufferSize;
    if (zip_entry_read(zip, reinterpret_cast<void**>(&currentEntryContent), &bufferSize) < 0 ||
        bufferSize != GetCurrentEntrySize()) {
        if (currentEntryContent) free(currentEntryContent);

        currentEntryContent = nullptr;
        return nullptr;
    }

    return currentEntryContent;
}

std::vector<uint8_t> ZipfileWalker::GetDamagedEntryContent() {
    if (GetState() != State::stateOpen || GetCurrentEntrySize() > maxEntryBytes) return {};

    std::vector<uint8_t> content(GetCurrentEntrySize());
    zip_entry_extract(
        zip,
        [](void* arg, unsigned long long offset, const void* data, size_t size) -> size_t {
            auto& out = *static_cast<std::vector<uint8_t>*>(arg);
            if (offset > out.size() || size > out.size() - offset) return 0;
            std::copy_n(static_cast<const uint8_t*>(data), size, out.begin() + offset);
            return size;
        },
        &content);
    return content;
}
