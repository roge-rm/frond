#ifndef FROND_DEVICE_DATABASES_H
#define FROND_DEVICE_DATABASES_H

// Databases a device keeps in its own memory, as Palm OS does. They aren't files: they have a type, a creator and
// no folder, and one is installed from a PDB or PRC file instead of being copied. Names are UTF-8.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "DeviceFiles.h"

namespace frondDevice {

struct Database {
    std::string name{};
    bool rom{false};  // built in: it can be read and never changed
    uint32_t type{0}, creator{0};
    uint16_t version{0};
    uint16_t attributes{0};  // the device's own bits, dbResource and so on in PalmDb.h
    bool resources{false};   // a program or the like, exported as a PRC file
    bool open{false};        // in use on the device
    // Microseconds since 1970 on the device's own clock, with no zone. Not set when it has none.
    std::optional<int64_t> created{}, modified{}, backedUp{};
    // Only from FindDatabase, as the device takes long to work them out.
    std::optional<uint64_t> size{};
    std::optional<uint32_t> entries{};
};

struct DatabaseInstall {
    std::vector<uint8_t> data{};  // a whole PDB or PRC file
    // replace takes the place of a database of the same name, create refuses that.
    WriteMode mode{WriteMode::create};
    // Gives it the dates in the file. Otherwise the device sets its own.
    bool keepDates{false};
};

}  // namespace frondDevice

#endif
