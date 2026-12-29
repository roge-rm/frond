#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
struct Trace {
    TraceOp ops[64];
    struct Tail {
        int8_t branch = -1, address = -1;
        bool store = false;
    } tails[64];
    unsigned calls{}, retired{}, ramBytes{}, codeBase{};
    unsigned cooldown{};
    unsigned count{}, state{}, pairPc{};
    uint64_t fixed{};
    TraceCost cost;
    TraceMemory memory;
    using Entry = unsigned (*)(uint64_t*, uint8_t*, unsigned, unsigned*);
    Entry entry{}, linked{};
    bool triedLink{};
    ~Trace() {
        if (linked) munmap(reinterpret_cast<void*>(linked), sysconf(_SC_PAGESIZE));
        if (entry) munmap(reinterpret_cast<void*>(entry), sysconf(_SC_PAGESIZE));
    }

    // x0 and x1 point to registers and RAM. w2 is the remaining budget,
    // x3 holds memory addresses, w4 counts linked steps, x5..x15 and x19..x24 cache registers.
    void compile(Trace* other = nullptr) {
        std::vector<unsigned> words, exits;
        auto emit = [&](unsigned op) { words.push_back(op); };
        auto constant = [&](unsigned r, unsigned value) {
            emit(0x52800000 | (value & 65535) << 5 | r);
            if (value >> 16) emit(0x72a00000 | (value >> 16) << 5 | r);
        };
        auto guard = [&](unsigned pos, unsigned fail) {
            constant(17, pos);
            exits.push_back(words.size());
            emit(0x54000000 | fail);
        };
        unsigned regs[32]{31}, used = 5, dirty = 0;
        auto alloc = [&](unsigned r) {
            if (!regs[r]) { regs[r] = used < 16 ? used : used + 3; ++used; }
            return regs[r];
        };
        for (unsigned i = 0; i < count; ++i) {
            auto& a = ops[i].a;
            unsigned op = a.op, m = op >> 26;
            if (m == 8 || (a.branch && m != 4 && m != 5 && m != 20 && m != 21)) {
                count = i;
                break;
            }
            if (used + __builtin_popcount(a.inputs) + 1 > 22) {
                unsigned extra = 0;
                for (unsigned j = 1; j < 32; ++j)
                    if (!regs[j] && ((a.inputs >> j & 1) || (!a.store && !a.branch && a.dest == j))) ++extra;
                if (used + extra > 22) {
                    count = i;
                    break;
                }
            }
            for (unsigned j = 1; j < 32; ++j)
                if (a.inputs >> j & 1) alloc(j);
            if (!a.store && !a.branch && a.dest) {
                alloc(a.dest);
                dirty |= 1u << a.dest;
            }
            if (used > 22) return;
            if (ops[i].next == ops[0].pc && !a.branch) {
                count = i + 1;
                break;
            }
        }
        if (count < 5 || ops[count - 1].next != ops[0].pc || ops[count - 1].a.branch) return;
        Tail tail;
        for (unsigned i = 0; i < count; ++i) {
            auto& o = ops[i];
            if (o.a.bytes) {
                tail.address = i;
                tail.store |= o.a.store;
            }
            if (o.a.branch && (o.taken || o.a.op >> 26 < 20)) tail.branch = i;
            tails[i] = tail;
        }
        if (other) {
            for (unsigned i = 0; i < other->count; ++i) {
                auto& a = other->ops[i].a;
                for (unsigned j = 1; j < 32; ++j)
                    if (a.inputs >> j & 1) alloc(j);
                if (!a.store && !a.branch && a.dest) {
                    alloc(a.dest);
                    dirty |= 1u << a.dest;
                }
            }
            if (used > 22) return;
        }
        emit(0xd503245f); // BTI c
        if (used > 16) {
            emit(0xa9bf53f3); // stp x19, x20, [sp, #-16]!
            emit(0xa9bf5bf5);
            emit(0xa9bf63f7);
        }
        constant(4, 0);
        bool hasMemory = false;
        for (unsigned i = 1; i < 32; ++i)
            if (regs[i]) emit(0xf9400000 | i << 10 | regs[i]);
        // A linked pair may change different registers on each path.
        if (!other && !ops[0].a.branch) {
            unsigned checked = 0;
            for (unsigned i = 0; i < count; ++i) {
                auto& o = ops[i];
                unsigned r = o.a.op >> 21 & 31;
                if (!o.a.bytes || (dirty >> r & 1)) continue;
                fixed |= uint64_t(1) << i;
                if (checked >> r & 1) continue;
                constant(16, o.va - int16_t(o.a.op));
                emit(0x6b10001f | regs[r] << 5);
                guard(0, 1);
                checked |= 1u << r;
            }
        }
        unsigned loop = words.size();
        // The first branch selects either recorded path. Its log slot cannot
        // contain a data address, so use it to select the matching timing prefix.
        unsigned needed = other ? std::max(count, other->count) : count;
        auto body = [&](TraceOp* ops, unsigned count) {
            for (unsigned i = 0; i < count; ++i) {
                auto& o = ops[i];
                unsigned op = o.a.op, m = op >> 26, sa = op >> 6 & 31;
                unsigned x = regs[op >> 21 & 31], y = regs[op >> 16 & 31], d = regs[o.a.dest];
                if (o.a.branch) {
                    emit(0xeb00001f | y << 16 | x << 5);
                    guard(i, o.taken ^ bool(m & 1) ? 1 : 0);
                    continue;
                }
                if (o.a.bytes) {
                    unsigned base = m == 32 ? 0x38a06820 : m == 33 ? 0x78a06820 :
                                    m == 35 ? 0xb8a06820 : m == 36 ? 0x38606820 :
                                    m == 37 ? 0x78606820 : m == 40 ? 0x38206820 :
                                    m == 41 ? 0x78206820 : 0xb8206820;
                    if (fixed >> i & 1) {
                        constant(16, o.addr);
                        emit(base | 16 << 16 | y);
                        continue;
                    }
                    hasMemory = true;
                    // Guard the original page and alignment before accessing RAM.
                    constant(16, unsigned(int16_t(op)));
                    emit(0x0b100010 | x << 5);
                    emit(0xb9000070 | i << 10);
                    if (o.va >> 30 == 2 && o.a.bytes == 1) {
                        // Kernel byte streams can cross RAM pages within one segment.
                        constant(17, o.va & 0xe0000000u);
                        emit(0x4a110210); // eor w16, w16, w17
                        constant(17, std::min(ramBytes, 0x20000000u));
                        emit(0x6b11021f); // cmp w16, w17
                        guard(i, 2);
                        if (o.a.store) {
                            constant(17, codeBase >> 10);
                            emit(0x6b502a3f); // cmp w17, w16, lsr #10
                            guard(i, 0);
                        }
                    } else {
                        constant(17, o.va & ~1023u);
                        emit(0x4a110211);
                        if (o.a.bytes > 1)
                            emit(0x13910231 | (o.a.bytes >> 1) << 10);
                        emit(0x7100023f | (1024 / o.a.bytes) << 10);
                        guard(i, 2);
                        constant(17, o.addr - o.va);
                        emit(0x0b110210);
                    }
                    emit(base | 16 << 16 | y);
                    continue;
                }
                if (d == 31) continue;
                auto sx = [&](unsigned r) { emit(0x93407c00 | r << 5 | r); };
                if (m) {
                    constant(16, m == 15 ? op << 16 : m >= 12 && m <= 14 ? uint16_t(op) : unsigned(int16_t(op)));
                    if (m == 10 || m == 11 || m == 25) sx(16);
                    y = 16;
                }
                auto binary = [&](unsigned code) { emit(code | y << 16 | x << 5 | d); };
                switch (m ? m : 64 + (op & 63)) {
                    case 9: case 97: binary(0x0b000000); sx(d); break;
                    case 99: binary(0x4b000000); sx(d); break;
                    case 25: binary(0x8b000000); break;
                    case 10: case 11: case 106: case 107:
                        emit(0xeb00001f | y << 16 | x << 5);
                        emit(0x9a9f07e0 | ((op & (m ? 1u << 26 : 1u)) ? 2u : 10u) << 12 | d);
                        break;
                    case 12: case 100: binary(0x8a000000); break;
                    case 13: case 101: binary(0xaa000000); break;
                    case 14: case 102: binary(0xca000000); break;
                    case 15: emit(0x93407e00 | d); break;
                    case 103: binary(0xaa000000); emit(0xaa2003e0 | d << 16 | d); break;
                    case 64: case 66: case 67: case 68: case 70: case 71:
                        if (!(op & 4)) { constant(16, sa); x = 16; }
                        emit((op & 1 ? 0x1ac02800 : op & 2 ? 0x1ac02400 : 0x1ac02000) |
                             x << 16 | y << 5 | d);
                        sx(d);
                        break;
                    default: return false;
                }
            }
            {
                if (hasMemory || other) emit(0x91000063 | count << 12); // Add four bytes per instruction.
                emit(0x11000084 | count << 10);
                emit(0x51000042 | count << 10);
                emit(0x7100005f | needed << 10);
                emit(0x54000002 | ((loop - unsigned(words.size())) & 0x7ffff) << 5);
                constant(17, 0);
            }
            return true;
        };
        if (other) emit(0xb900007f);
        if (!body(ops, count)) return;
        if (other) {
            unsigned end = words.size();
            emit(0x14000000);
            auto select = exits.front();
            exits.erase(exits.begin());
            words[select] |= (unsigned(words.size()) - select) << 5;
            constant(16, 1);
            emit(0xb9000070);
            if (!body(other->ops, other->count)) return;
            words[end] |= unsigned(words.size()) - end;
        }
        for (auto pos : exits) words[pos] |= (unsigned(words.size()) - pos) << 5;
        for (unsigned i = 1; i < 32; ++i)
            if (dirty >> i & 1) emit(0xf9000000 | i << 10 | regs[i]);
        emit(0x0b110080);
        if (used > 16) {
            emit(0xa8c163f7);
            emit(0xa8c15bf5);
            emit(0xa8c153f3);
        }
        emit(0xd65f03c0);
        if (!memory.prepare(ops, count)) return;
        size_t size = sysconf(_SC_PAGESIZE);
        if (words.size() * 4 > size) return;
        auto p = static_cast<char*>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (p == MAP_FAILED) return;
        memcpy(p, words.data(), words.size() * 4);
        __builtin___clear_cache(p, p + words.size() * 4);
        if (mprotect(p, size, PROT_READ | PROT_EXEC)) {
            munmap(p, size);
            return;
        }
        cost.prepare(ops, count, state, pairPc, fixed);
        (other ? linked : entry) = reinterpret_cast<Entry>(p);
    }
};

struct TraceSlot {
    unsigned pc{}, visits{};
    std::unique_ptr<Trace> code;
};
std::vector<TraceSlot> traces;
static bool traceEnabled() {
    static const bool on = [] {
        auto p = std::getenv("FROND_MIPS_TRACE");
        return p && !std::strcmp(p, "1");
    }();
    return on;
}

unsigned traceRun(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa, unsigned limit,
                  unsigned& last, unsigned& state, unsigned& pairPc, unsigned& clocks, Trace*& recording) {
    if (c.delay || limit < 5) return 0;
    if (traces.empty()) traces.resize(8192);
    unsigned key = c.pc >> 2 ^ c.pc >> 13;
    uint32_t word;
    memcpy(&word, ram.base + pa + (c.pc & 1023), 4);
    if ((word >> 26 & ~17u) == 4 && c.r[word >> 21 & 31] != c.r[word >> 16 & 31]) key ^= 4096;
    auto& slot = traces[key & 8191];
    if (slot.pc != c.pc) {
        if (slot.code) return 0;
        slot.pc = c.pc;
        slot.visits = 0;
    }
    if (limit >= 32 && (++slot.visits & 1023) == 128 && (!slot.code || !slot.code->entry)) {
        slot.code = std::make_unique<Trace>();
        ++traceStats[0];
        recording = slot.code.get();
        recording->ramBytes = ram.size;
        recording->codeBase = pa;
        recording->state = state;
        recording->pairPc = pairPc;
        return 0;
    }
    if (!slot.code || !slot.code->entry) return 0;
    auto& peer = traces[(key ^ 4096) & 8191];
    bool paired = peer.pc == c.pc && peer.code && peer.code->entry;
    auto& sample = paired && (key & 4096) ? *peer.code : *slot.code;
    if (sample.cooldown) {
        --sample.cooldown;
        return 0;
    }
    ++traceStats[1];
    auto& t = *slot.code;
    if (limit < t.count || t.state != state || (pairPc == c.pc) != (t.pairPc == c.pc)) return 0;
    ++traceStats[2];
    auto stale = [&](Trace& path) {
        return path.ramBytes != ram.size || path.codeBase != pa || !path.memory.codeMatches(ram, pa);
    };
    if (stale(t) || (paired && stale(*peer.code))) {
        slot = {};
        if (paired) peer = {};
        ++traceInvalidations;
        return 0;
    }
    if (!t.memory.pagesValid(c, ram, pa)) return 0;
    auto stable = [&](Trace& path) {
        return path.state == state && (path.pairPc == c.pc) == (pairPc == c.pc) &&
               path.cost.prefix[path.count - 1].state == state &&
               (path.ops[path.count - 1].pc + 4 == c.pc) == (pairPc == c.pc);
    };
    Trace* alt = nullptr;
    if (!stable(t)) limit = t.count;
    else if (paired && t.ops[0].a.branch && peer.code->ops[0].taken != t.ops[0].taken &&
             stable(*peer.code) && limit >= peer.code->count && peer.code->memory.pagesValid(c, ram, pa)) {
        if (!t.triedLink) {
            t.triedLink = true;
            t.compile(peer.code.get());
        }
        if (t.linked) alt = peer.code.get();
    }
    ++traceStats[3];
    unsigned addresses[128];
    unsigned done = (alt ? t.linked : t.entry)(c.r, ram.base, limit, addresses);
    sample.retired += done;
    if (++sample.calls == 64) {
        if (sample.retired < 64 * 12) sample.cooldown = 4096;
        sample.calls = sample.retired = 0;
    }
    if (!done) return 0;
    traceOps += done;
    bool previous = false;
    auto& first = t;
    for (unsigned left = done; left; ) {
        bool selected = alt && addresses[done - left];
        auto& t = selected ? *alt : first;
        if (left < done && selected != previous) ++traceLinks;
        previous = selected;
        unsigned n = std::min(t.count, left);
        for (auto bits = t.cost.data & ~t.fixed & (~uint64_t(0) >> (64 - n)); bits; bits &= bits - 1) {
            unsigned i = __builtin_ctzll(bits);
            auto& o = t.ops[i];
            o.va = addresses[done - left + i];
            o.addr = o.va >> 30 == 2 ? o.va & 0x1fffffffu : (o.addr & ~1023u) | (o.va & 1023);
        }
        t.cost.apply(c, t.ops, n, pa, state, pairPc, clocks, left != done && !alt);
        auto& tail = t.ops[n - 1];
        c.cop = 0;
        c.refill = false;
        c.uncached = tail.uncached;
        c.pc = tail.next;
        last = tail.pc;
        c.delay = false;
        auto& meta = t.tails[n - 1];
        if (meta.address >= 0) c.faultAddress = int32_t(t.ops[meta.address].va);
        if (meta.store) c.linked = false;
        if (meta.branch >= 0) {
            auto& o = t.ops[meta.branch];
            c.target = o.taken ? o.destination : o.pc + 8;
            c.branchPc = o.pc;
            c.delay = unsigned(meta.branch + 1) == n;
        }
        left -= n;
    }
    return done;
}
#endif
