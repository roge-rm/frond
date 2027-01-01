#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#include <sys/mman.h>
#include <unistd.h>
#endif

// Native entries share the same calling convention. The boundary callback
// validates the next instruction before linking to it, including delay slots.
class MipsNative {
   public:
    struct Frame {
        uint64_t* regs;
        void* (*next)(Frame*, unsigned taken);
        const uint8_t* ram;
    };
    using Entry = void (*)(Frame*);
    MipsNative() = default;
    MipsNative(const MipsNative&) = delete;
    ~MipsNative() {
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
        for (auto p : pages) munmap(p, pageSize);
#endif
    }

    Entry lookup(uint32_t op) {
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
        auto& e = table[(op * 2654435769u) >> 16];
        if (e.present && e.op == op) return e.entry;
        if (pages.size() >= 1024 || !supported(op)) return nullptr;
        if (!allocate()) return nullptr;
        auto p = pending + used;
        auto cursor = p;
        emit(cursor, op, true, true);
        e = {op, nullptr, true};
        links.push_back({&e, op, p});
        used += 96;
        if (used + 96 > pageSize) publish();
        return e.entry;
#else
        (void)op;
        return nullptr;
#endif
    }

    struct Sequence {
        uint32_t ops[8]{};
        unsigned count{};
        Entry entry{};
    };
    const Sequence* sequence(uint32_t pc, const uint8_t* code, unsigned words) {
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
        if (!code || words < 2) return nullptr;
        auto& seq = sequences[(pc >> 2) & 16383];
        if (seq.count && seq.count <= words && !memcmp(seq.ops, code, seq.count * 4))
            return seq.entry ? &seq : nullptr;
        if (pages.size() >= 4096) return nullptr;
        // A guarded read can start a run. Only the last operation may branch.
        uint32_t ops[8];
        memcpy(ops, code, words * 4);
        unsigned count = 0;
        while (count < words) {
            auto op = ops[count], m = op >> 26;
            if (!supported(op) || (count && m >= 32)) break;
            ++count;
            if (m == 4 || m == 5) break;
        }
        if (count < 2) return nullptr;
        if (used + 96 * count > pageSize) publish();
        if (!allocate()) return nullptr;
        memcpy(seq.ops, ops, count * 4);
        seq.count = count;
        seq.entry = nullptr;
        auto start = pending + used;
        auto cursor = start;
        for (unsigned i = 0; i < count; ++i)
            emit(cursor, ops[i], i == 0, i + 1 == count);
        runs.push_back({&seq,start});
        used = cursor - pending;
        if (used + 96 > pageSize) publish();
#else
        (void)pc; (void)code; (void)words;
#endif
        return nullptr;
    }

    void publish() {
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
        if (!pending) return;
        if (mprotect(pending, pageSize, PROT_READ | PROT_EXEC) == 0) {
            __builtin___clear_cache(reinterpret_cast<char*>(pending), reinterpret_cast<char*>(pending + used));
            for (auto item : runs) item.first->entry = reinterpret_cast<Entry>(item.second);
            for (auto item : links)
                if (item.slot->op == item.op) item.slot->entry = reinterpret_cast<Entry>(item.code);
        }
        runs.clear();
        links.clear();
        used = 0;
        pending = nullptr;
#endif
    }

   private:
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
    std::vector<Sequence> sequences{16384};
    std::vector<std::pair<Sequence*,uint8_t*>> runs;
    bool allocate() {
        if (!pending) {
            pending = static_cast<uint8_t*>(mmap(nullptr, pageSize, PROT_READ | PROT_WRITE,
                                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
            if (pending == MAP_FAILED) {
                pending = nullptr;
                return false;
            }
            pages.push_back(pending);
        }
        return true;
    }
    struct Slot { uint32_t op; Entry entry; bool present; };
    struct Link { Slot* slot; uint32_t op; uint8_t* code; };
    std::vector<Slot> table{65536};
    std::vector<Link> links;
    std::vector<uint8_t*> pages;
    size_t pageSize = sysconf(_SC_PAGESIZE), used{};
    uint8_t* pending{};

    static bool supported(unsigned op) {
        unsigned m = op >> 26, f = op & 63;
        if (!m) return f == 0 || f == 2 || f == 3 || f == 43 || f == 33 || f == 35 || (f >= 36 && f <= 38) || f == 45 || f == 47;
        return m == 4 || m == 5 || m == 9 || (m >= 12 && m <= 15) || m == 25 || m == 35 || m == 36 || m == 37;
    }

    static void emit(uint8_t*& p, unsigned op, bool first, bool last) {
        unsigned m = op >> 26, f = op & 63, s = op >> 21 & 31, t = op >> 16 & 31;
        unsigned dest = m ? t : (op >> 11 & 31);
        bool load = m == 35 || m == 36 || m == 37;
        bool branch = m == 4 || m == 5;
        bool word = m == 9 || (!m && (f == 33 || f == 35));
        bool reg = !m || branch;
        unsigned imm = m == 15 ? op << 16 : m == 9 || m == 25 ? unsigned(int16_t(op)) : uint16_t(op);
        unsigned kind = m == 15 ? 37 : m >= 12 && m <= 14 ? m + 24 : m ? 33 : f;
        unsigned sh = op >> 6 & 31;
        bool shift = !m && (f == 0 || f == 2 || f == 3);
        if (shift) { s = t; word = true; }
        if (m == 15) s = 0;
        auto u32 = [&](uint32_t n) { std::memcpy(p, &n, 4); p += 4; };
#if defined(__x86_64__)
        auto bytes = [&](std::initializer_list<uint8_t> b) {
            for (uint8_t n : b) *p++ = n;
        };
        // SysV: save frame in rdi, use rdx for regs, rax and rcx for operands.
        if (first) bytes({0xf3,0x0f,0x1e,0xfa, 0x57, 0x48,0x8b,0x17});
        bytes({0x48,0x8b,0x82});
        u32(s * 8);
        if (reg) { bytes({0x48,0x8b,0x8a}); u32(t * 8); }
        else { bytes({0x48,0xc7,0xc1}); u32(imm); }
        if (branch) {
            bytes({0x31,0xf6, 0x48,0x39,0xc8, 0x40,0x0f,uint8_t(m == 4 ? 0x94 : 0x95),0xc6});
        } else {
            if (load) {
                bytes({0x48,0x8b,0x47,0x10});
                if (m == 35) bytes({0x48,0x63,0x00});
                else bytes({0x0f,uint8_t(m == 36 ? 0xb6 : 0xb7),0x00});
            }
            uint8_t opcode = kind == 36 ? 0x21 : kind == 37 ? 0x09 : kind == 38 ? 0x31 :
                             kind == 35 || kind == 47 ? 0x29 : 0x01;
            if (shift) bytes({0xc1,uint8_t(f == 0 ? 0xe0 : f == 2 ? 0xe8 : 0xf8),uint8_t(sh)});
            else if (!m && f == 43) bytes({0x48,0x39,0xc8,0x0f,0x92,0xc0,0x0f,0xb6,0xc0});
            else if (!load) bytes({0x48,opcode,0xc8});
            if (word) bytes({0x48,0x98});
            if (dest) {
                bytes({0x48,0x89,0x82});
                u32(dest * 8);
            }
            if (!last) return;
            bytes({0x31,0xf6});
        }
        // call next, restore frame, tail jump or return.
        bytes({0xff,0x57,0x08, 0x5f, 0x48,0x85,0xc0, 0x74,0x02, 0xff,0xe0, 0xc3});
#else
        // AAPCS64: save x0 and lr, x2 holds regs, x3 and x4 hold operands.
        if (first) {
            u32(0xd503245f); // bti c
            u32(0xa9bf7be0);
            u32(0xf9400002);
        }
        u32(0xf9400043 | s << 10);
        if (reg) u32(0xf9400044 | t << 10);
        else {
            u32(0x52800004 | (imm & 65535) << 5);
            u32(0x72a00004 | (imm >> 16) << 5);
            u32(0x93407c84); // sxtw x4,w4
        }
        if (branch) {
            u32(0xeb04007f);
            u32(m == 4 ? 0x1a9f17e1 : 0x1a9f07e1);
        } else {
            if (load) {
                u32(0xf9400803);
                u32(m == 35 ? 0xb9800063 : m == 36 ? 0x39400063 : 0x79400063);
            } else if (shift) {
                if (!f) u32(0x53000063 | ((32-sh)&31) << 16 | (31-sh) << 10);
                else u32((f == 2 ? 0x53007c63 : 0x13007c63) | sh << 16);
            } else if (!m && f == 43) {
                u32(0xeb04007f);
                u32(0x1a9f27e3);
            } else u32(kind == 36 ? 0x8a040063 : kind == 37 ? 0xaa040063 : kind == 38 ? 0xca040063 :
                kind == 35 || kind == 47 ? 0xcb040063 : 0x8b040063);
            if (word) u32(0x93407c63);
            if (dest) u32(0xf9000043 | dest << 10);
            if (!last) return;
            u32(0x2a1f03e1);
        }
        u32(0xf9400410); // ldr x16,[x0,#8]
        u32(0xd63f0200); // blr x16
        u32(0xaa0003f0);
        u32(0xa8c17be0);
        u32(0xb4000050);
        u32(0xd61f0200);
        u32(0xd65f03c0);
#endif
    }
#endif
};
