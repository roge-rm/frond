#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace frondSync {

// What waited when a phone's store was last synced, kept as the device value phoneWaits + the store's scope. A sync that
// leaves the store out reports it from here, and the warning before a phone gets another profile counts it.
constexpr char phoneWaits[] = "syncml-waiting:";

struct PhoneWait {
    int why{0};           // SyncMlWaiting::Why
    int kind{0};          // PimKind
    unsigned allowed{0};  // a bit for each SyncDecision
    int64_t record{0}, revision{0};
    uint32_t phoneId{0};
    bool mayBeThere{false};
    std::string id, phoneRevision;
    std::string text;  // the phone's item, for a possible match
};

inline std::string WritePhoneWait(const PhoneWait& w) {
    std::string out;
    for (const auto n : {int64_t(w.why), int64_t(w.kind), int64_t(w.allowed), w.record, w.revision, int64_t(w.phoneId), int64_t(w.mayBeThere)})
        out += std::to_string(n) + ":";
    for (const auto* text : {&w.id, &w.phoneRevision, &w.text}) out += std::to_string(text->size()) + ":" + *text;
    return out;
}

// Stops at the first part it can't read.
inline std::vector<PhoneWait> ReadPhoneWaits(const std::string& all) {
    std::vector<PhoneWait> out;
    size_t at = 0;
    const auto number = [&](int64_t& n) {
        char* end = nullptr;
        n = std::strtoll(all.c_str() + at, &end, 10);
        const size_t stop = end - all.c_str();
        if (stop == at || stop >= all.size() || all[stop] != ':') return false;
        return at = stop + 1, true;
    };
    while (at < all.size()) {
        PhoneWait w;
        int64_t n[7];
        for (auto& value : n)
            if (!number(value)) return out;
        for (auto* text : {&w.id, &w.phoneRevision, &w.text}) {
            int64_t size;
            if (!number(size) || size < 0 || uint64_t(size) > all.size() - at) return out;
            *text = all.substr(at, size);
            at += size;
        }
        w.why = int(n[0]), w.kind = int(n[1]), w.allowed = unsigned(n[2]), w.record = n[3], w.revision = n[4];
        w.phoneId = uint32_t(n[5]), w.mayBeThere = n[6] != 0;
        out.push_back(std::move(w));
    }
    return out;
}

}  // namespace frondSync
