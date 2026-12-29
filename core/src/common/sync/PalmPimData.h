#ifndef FROND_SYNC_PALM_PIM_DATA_H
#define FROND_SYNC_PALM_PIM_DATA_H

// What the HotSync conduit (PimSync.cpp) and the device access API's Palm sync (device/PalmPim.cpp) share. Links hold
// these hashes, so both read each other's.

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>

#include "Dlp.h"
#include "PimRecord.h"
#include "Sha256.h"

namespace frondSync {

inline std::string PalmDigest(const Bytes& data) { return Sha256Hex(data.data(), data.size()); }

inline std::string PalmRecordHash(const DlpRecord& record) {
    Bytes bytes{uint8_t(record.flags & recSecret), record.category};
    bytes.insert(bytes.end(), record.data.begin(), record.data.end());
    return PalmDigest(bytes);
}

class PalmCategories {
   public:
    explicit PalmCategories(Bytes data) : block(std::move(data)) {
        if (block.empty()) return;
        if (block.size() < commonSize) throw std::runtime_error("Palm category block is truncated");
        for (size_t i = 0; i < labels.size(); ++i) {
            const auto start = block.begin() + LabelOffset(i);
            labels[i] = PalmPimText(Bytes(start, std::find(start, start + labelLength, 0)));
        }
    }

    std::string Name(uint8_t slot) const { return slot ? labels[slot & 15] : ""; }

    uint8_t Slot(const std::string& name) const {
        if (name.empty() || name == labels[0]) return 0;
        auto position = std::find(labels.begin() + 1, labels.end(), name);
        return position == labels.end() ? uint8_t(labels.size()) : uint8_t(position - labels.begin());
    }

    uint8_t Add(const std::string& name) {
        if (block.empty()) throw std::runtime_error("This Palm database has no category block");
        Bytes bytes;
        if (!EncodePalmPimText(name, bytes) || bytes.size() >= labelLength)
            throw std::runtime_error("Palm category names must fit in 15 bytes");
        const auto free = std::find(labels.begin() + 1, labels.end(), "");
        if (free == labels.end()) throw std::runtime_error("No free category slots on the Palm");
        const size_t slot = size_t(free - labels.begin());
        const auto ids = block.begin() + idOffset;
        unsigned id = 128;  // IDs 128–255 are reserved for desktop-created categories.
        while (id <= 255 && std::find(ids, ids + labels.size(), uint8_t(id)) != ids + labels.size()) ++id;
        if (id > 255) throw std::runtime_error("No free Palm category IDs");
        const auto dest = block.begin() + LabelOffset(slot);
        std::fill_n(dest, labelLength, 0);
        std::copy(bytes.begin(), bytes.end(), dest);
        block[idOffset + slot] = uint8_t(id);
        labels[slot] = name;
        return uint8_t(slot);
    }

    std::string Hash() const {
        // The application's sort options and renamed/dirty flags do not affect the record names.
        return block.empty() ? PalmDigest({}) : PalmDigest(Bytes(block.begin() + 2, block.begin() + idOffset + labels.size()));
    }

    const Bytes& Block() const { return block; }

   private:
    static constexpr size_t labelLength = 16, idOffset = 258, commonSize = 276;
    static size_t LabelOffset(size_t slot) { return 2 + labelLength * slot; }

    Bytes block;
    std::array<std::string, 16> labels;
};

// What a link keeps of a record, to see an edit or a renamed category.
inline std::string PalmGuestHash(const DlpRecord& record, const PalmCategories& categories) {
    return PalmRecordHash(record) + "/" + categories.Name(record.category);
}

}  // namespace frondSync

#endif
