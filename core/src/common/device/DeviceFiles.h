#ifndef FROND_DEVICE_FILES_H
#define FROND_DEVICE_FILES_H

// Files on a device. Text is UTF-8; an adapter turns names into the device's own character set and refuses those
// it can't hold.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace frondDevice {

// A place on one volume. There is no folder above the volumes to list or write to.
struct Path {
    std::string volume{};   // Volume::id
    std::string path{"/"};  // from the volume's root, "/Documents/Notes"
    // Volume::media, to be answered with changed once another card is in. Empty skips the check.
    std::string media{};
};

struct Volume {
    std::string id{};  // names it in a Path
    std::string label{};
    bool present{true}, removable{false}, locked{false};
    std::optional<std::string> stableId{};  // the card's own id
    std::string media{};                    // different after a card is swapped, empty when that can't be told
    std::optional<uint64_t> size, free;     // not set when the device doesn't say
    struct Can {
        bool list{false}, read{false}, write{false}, makeFolder{false}, rename{false}, remove{false};
        bool attributes{false}, times{false};
    } can;
    size_t maxPath{0}, maxName{0};  // in characters, 0 unknown
    std::string forbidden{};        // characters a name can't have, besides control characters
    bool caseSensitive{true};
    bool localTimes{false};  // times are the device's local clock with no zone
    // Session::Remove on a folder that's empty in its listing also deletes files in it that the device doesn't list,
    // such as hidden ones. Ask the user first.
    bool removesUnlisted{false};
};

struct Attribute {
    enum : uint32_t { readOnly = 1, hidden = 2, system = 4, archive = 8 };
};

struct Entry {
    std::string name{};
    bool folder{false};
    std::optional<uint64_t> size{};     // not set for folders and when the device doesn't say
    std::optional<int64_t> modified{};  // microseconds since 1970, see Volume::localTimes
    std::optional<uint32_t> attributes{};
};

enum class WriteMode {
    create,  // refuses a name that's taken
    replace  // the old file stays until the new one is whole; its attributes and time aren't kept
};

// Takes the next part of a file, false to stop the transfer.
using Sink = std::function<bool(const uint8_t* data, size_t size)>;
// Fills out with the next part: the count, 0 at the end, -1 to stop the transfer.
using Source = std::function<long(uint8_t* out, size_t max)>;

}  // namespace frondDevice

#endif
