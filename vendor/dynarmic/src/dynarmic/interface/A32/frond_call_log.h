#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace Dynarmic::FrondCall {

// A constant, or an offset from a register at the start of the call.
struct Val {
    uint32_t add = 0;
    int reg = -1;
};

struct Events;

// State after a prefix ending at an instruction boundary. Count is in log records.
struct Cut {
    uint32_t cost = 0, count = 0, flags = 0;
    std::array<Val, 16> reg;
    std::vector<std::pair<int32_t, Val>> writes;
    const Events* events = nullptr;
};

struct EventPack;

struct Call {
    std::array<uint32_t, 16> reg{};
    uint32_t flags = 0, mask = 0, depth = 0;
    std::vector<std::pair<uint32_t, uint32_t>> first;
    // Negative addresses in the log and writes are offsets from the incoming SP.
    std::vector<std::pair<int32_t, uint32_t>> log;
    std::vector<Cut> cuts;
    std::shared_ptr<EventPack> owner;
};

inline constexpr uint32_t record_kind = 5;  // XScale only. StrongARM uses 5 for fetches.

struct Events {
    static constexpr unsigned max_lines = 32;
    struct Line {
        uint32_t address;
        uint8_t dirty;
        bool stack;
    };
    EventPack* pack = nullptr;
    uint32_t count = 0, words = 0;
    // One list for each word alignment of SP in a 32-byte cache line.
    std::array<std::vector<Line>, 8> lines;
};

// The JIT owns one reference and each queued record owns one. Invalidation can
// drop the call while the charge thread still needs its immutable log.
struct EventPack {
    struct Row {
        uint32_t address, tag;
        bool stack;
    };
    alignas(64) std::atomic<uint32_t> refs{1};
    alignas(64) std::vector<Row> rows;
    std::vector<Events> events;

    void drop() {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this;
    }
};

// Keep lines in last-touch order so the final way hint for each set survives.
// Accumulate both dirty halves even when later accesses only read the line.
inline void touch(Events& prefix, uint32_t address, bool stack, bool store) {
    ++prefix.words;
    for (unsigned n = 0; n < prefix.lines.size(); ++n) {
        auto& lines = prefix.lines[n];
        if (lines.size() > Events::max_lines) continue;  // Replay individual accesses.
        const unsigned low = stack ? n * 4 : 0;
        const uint32_t a = address + low;
        const uint32_t line = (a & ~31u) - low;
        uint8_t dirty = store ? uint8_t(1u << ((a >> 4) & 1)) : 0;
        for (auto it = lines.begin(); it != lines.end(); ++it) {
            if (it->address != line || it->stack != stack) continue;
            dirty |= it->dirty;
            lines.erase(it);
            break;
        }
        lines.push_back({line, dirty, stack});
    }
}

// Low VAs use the active FCSE PID. The caller checks PID, word alignment of
// SP and space for the whole frame on the stack page on every replay.
inline bool prepare(Call& call, uint32_t pid) {
    if (call.cuts.empty() || call.depth > 4095 || (pid & 0x1ffffffu)) return false;
    std::shared_ptr<EventPack> pack(new EventPack, [](EventPack* p) { p->drop(); });
    pack->events.reserve(call.cuts.size());
    pack->rows.reserve(call.log.size());
    Events prefix;
    prefix.pack = pack.get();
    for (const auto& cut : call.cuts) {
        if (cut.count < prefix.count || cut.count > call.log.size() || cut.cost > 65535) return false;
        while (prefix.count < cut.count) {
            const auto [offset, tag] = call.log[prefix.count++];
            const bool stack = offset < 0;
            uint32_t address = uint32_t(offset);
            if (address < 0x02000000) address |= pid;
            const unsigned run = tag >> 24;
            if ((address & 1) || (run && ((run & 3) || run < 8 || run > 64 || (address & 3)))) return false;
            const unsigned bytes = run ? run : ((address & 2) ? 2 : 4);
            if (stack) {
                if (0u - address > call.depth || 0u - address < bytes) return false;
            } else if ((address & 4095) + bytes > 4096) {
                return false;
            }
            // The replay adds ticks left at entry to the ordinary XScale tag.
            const uint32_t through = (1u << 21) - (tag & 0x3fffffu);
            if (through > cut.cost || (tag & (1u << 23))) return false;
            pack->rows.push_back({address, tag, stack});
            const bool store = (tag & (1u << 22)) != 0;
            for (unsigned j = 0; j < bytes; j += 4) touch(prefix, address + j, stack, store);
        }
        pack->events.push_back(prefix);
    }
    for (std::size_t i = 0; i < call.cuts.size(); ++i) call.cuts[i].events = &pack->events[i];
    call.owner = std::move(pack);
    return true;
}

#if defined(__linux__)
// The JIT supplies the stack MVA and a 16-bit tick budget. Publish the payload
// before the header, which the worker polls while the JIT is still running.
inline void publish(const Call&, const Cut& cut, uint32_t sp, uint32_t ticks, uint8_t*& where) {
    const auto* events = cut.events;
    events->pack->refs.fetch_add(1, std::memory_order_relaxed);
    const uint64_t header = sp | (uint64_t((record_kind << 24) | ticks) << 32);
    __atomic_store_n(reinterpret_cast<uint64_t*>(where + 8), uintptr_t(events), __ATOMIC_RELAXED);
    __atomic_store_n(reinterpret_cast<uint64_t*>(where), header, __ATOMIC_RELEASE);
    where += 16;
}
#endif

}  // namespace Dynarmic::FrondCall
