// Included in MipsRunner. Every linked block has one instruction page and
// ends before an unsupported operation or after a branch and its delay slot.
struct Region {
    struct Node {
        unsigned samples{}, retired{}, cooldown{};
        unsigned first{}, n{}, label{}, skip{}, key = ~0u;
        uint32_t branch{1}, target{};
        bool likely{}, indirect{};
        uint32_t data{};
        TraceCost cost;
#ifdef FROND_MIPS_REGION_FAST
        RegionFastCost light;
#endif
    };
    struct Page {
        unsigned va{}, pa{}, raw[256]{};
    } page[2];
    unsigned pages{}, size{};
    std::vector<TraceOp> ops;
    std::vector<Node> nodes;
    int index[512];
    using Entry = unsigned (*)(uint64_t*,uint8_t*,unsigned,unsigned*,const MipsCpu::Cached*,
                               uint64_t,unsigned,const uint32_t*);
    Entry entry{};
    size_t bytes{};
    ~Region() { if (entry) munmap(reinterpret_cast<void*>(entry), bytes); }

    static Lite decode(unsigned op) {
        unsigned m = op >> 26, f = op & 63, rt = op >> 16 & 31;
        bool store = m == 40 || m == 41 || m == 43;
        bool mem = store || m == 32 || m == 33 || (m >= 35 && m <= 37);
        bool branch = (m >= 2 && m <= 7) || (m >= 20 && m <= 23) ||
                      (!m && (f == 8 || f == 9));
        bool alu = (m >= 8 && m <= 15) || m == 25 ||
                   (!m && (f == 0 || f == 2 || f == 3 || f == 4 || f == 6 || f == 7 ||
                           f == 33 || (f >= 35 && f <= 39) || f == 42 || f == 43));
        unsigned inputs = m == 15 || m == 2 || m == 3 ? 0 : 1u << (op >> 21 & 31);
        if ((!m && !branch) || store || m == 4 || m == 5 || m == 20 || m == 21) inputs |= 1u << rt;
        unsigned width = mem ? 1u << std::min(2u, m & 3) : 0;
        return {op, inputs & ~1u, uint8_t(m ? rt : op >> 11 & 31), uint8_t(width), alu, branch, store};
    }

    int offset(uint32_t pc) const {
        for (unsigned p = 0; p < pages; ++p)
            if (((pc ^ page[p].va) < 1024) && !(pc & 3)) return 256 * p + ((pc & 1023) >> 2);
        return -1;
    }

    static uint32_t destination(uint32_t pc, unsigned op) {
        if (op >> 26 == 2 || op >> 26 == 3)
            return ((pc + 4) & 0xf0000000) | ((op & 0x3ffffff) << 2);
        return pc + 4 + uint32_t(int16_t(op)) * 4;
    }

    void partition() {
        bool split[512]{};
        std::fill_n(index, 512, -1);
        for (unsigned p = 0; p < pages; ++p)
            for (unsigned i = 0; i < 256; ++i) {
                unsigned op = page[p].raw[i];
                if (!decode(op).branch) continue;
                int target = offset(destination(page[p].va + 4*i, op));
                if ((op >> 26) && target >= 0) split[target] = true;
            }
        for (unsigned p = 0; p < pages; ++p) {
            for (unsigned i = 0; i < 256; ) {
                unsigned base = i;
                Node node{};
                node.first = ops.size();
                while (i < 256 && node.n < 31 && (i == base || !split[256*p+i])) {
                    unsigned pc = page[p].va + 4*i;
                    Lite a = decode(page[p].raw[i]);
                    if (a.branch) {
                        if (i == 255) break;
                        Lite slot = decode(page[p].raw[i+1]);
                        if (!(slot.alu || slot.bytes)) break;
                        node.branch = pc;
                        node.indirect = !(a.op >> 26);
                        node.likely = a.op >> 26 >= 20;
                        node.target = destination(pc,a.op);
                        ops.push_back({a,pc,pc+4,0,0,false,false,node.target});
                        ops.push_back({slot,pc+4,pc+8,0,0,false,false,0});
                        if (slot.bytes) node.data |= 1u << (node.n + 1);
                        node.n += 2;
                        i += 2;
                        break;
                    }
                    if (!(a.alu || a.bytes)) break;
                    if (a.bytes) node.data |= 1u << node.n;
                    ops.push_back({a,pc,pc+4,0,0,false,false,0});
                    ++node.n;
                    ++i;
                }
                if (i == base) { ++i; continue; }
                index[256*p+base] = nodes.size();
                nodes.push_back(node);
            }
        }
    }

    // x0..x7 are the arguments. Keep the hottest guest registers in x13..x17
    // and x19..x28 across every direct edge. x12 holds a branch through its slot.
    void compile() {
        static_assert(sizeof(MipsCpu::Cached) == 16 && offsetof(MipsCpu::Cached, frame) == 8 &&
                      offsetof(MipsCpu::Cached, asid) == 12 && offsetof(MipsCpu::Cached, dirty) == 14);
        partition();
        if (nodes.empty()) return;
        unsigned uses[32]{}, reg[32]{31};
        for (const auto& o : ops) {
            for (unsigned b = o.a.inputs; b; b &= b-1) ++uses[__builtin_ctz(b)];
            if (!o.a.branch && !o.a.store) ++uses[o.a.dest];
        }
        for (unsigned r = 13; r <= 28; ++r) {
            if (r == 18) continue;
            unsigned g = std::max_element(uses + 1, uses + 32) - uses;
            if (!uses[g]) break;
            reg[g] = r;
            uses[g] = 0;
        }
        struct Fix { unsigned pos, consumed; };
        struct Edge { unsigned pos, pc; };
        std::vector<Fix> guards;
        std::vector<Edge> links;
        std::vector<unsigned> w;
        auto emit = [&](unsigned code) { w.push_back(code); };
        auto load = [&](unsigned g, unsigned temp) {
            if (reg[g]) return reg[g];
            emit(0xf9400000 | g << 10 | temp);
            return temp;
        };
        auto write = [&](unsigned g, unsigned d) {
            if (!reg[g]) emit(0xf9000000 | g << 10 | d);
        };
        auto constant = [&](unsigned r, unsigned value) {
            emit(0x52800000 | (value & 65535) << 5 | r);
            if (value >> 16) emit(0x72a00000 | (value >> 16) << 5 | r);
        };
        auto guard = [&](unsigned i, unsigned fail) {
            guards.push_back({unsigned(w.size()),i});
            emit(0x54000000 | fail);
        };
        auto finish = [&](unsigned n, unsigned target) {
            emit(0x51000042 | n << 10);
            emit(0x91000063 | (n+2) << 12);
            links.push_back({unsigned(w.size()), target});
            emit(0x14000000);
        };
        emit(0xd503245f); // BTI c
        for (unsigned i=19; i<29; i+=2) emit(0xa9bf03e0 | (i+1) << 10 | i);
        for (unsigned i=1; i<32; ++i) if (reg[i])
            emit(0xf9400000 | i << 10 | reg[i]);
        emit(0xd61f00e0); // br x7

        unsigned body[512]{};
        for (unsigned id = 0; id < nodes.size(); ++id) {
            auto& b = nodes[id];
            b.label = w.size();
            emit(0xd503249f); // BTI j
            emit(0x7100005f | b.n << 10);
            guard(0,3);
            constant(8,id);
            emit(0xb9000068);
            auto op = ops.data() + b.first;
            unsigned annul = 0;
            for (unsigned i=0; i<b.n; ++i) {
                body[b.first+i] = w.size();
                auto& a = op[i].a;
                unsigned bits = a.op, m = bits >> 26, yreg = bits >> 16 & 31;
                unsigned x = load(bits >> 21 & 31, 8);
                if (a.branch) {
                    if (!m) emit(0x2a0003ec | x << 16);
                    else if (m == 2 || m == 3) constant(12,1);
                    else {
                        bool eq = (m & 2) == 0;
                        unsigned y = eq ? load(yreg,9) : 31;
                        emit(0xeb00001f | y << 16 | x << 5);
                        unsigned condition = (eq ? 0u : 13u) ^ (m & 1);
                        emit(0x1a9f07ec | (condition ^ 1) << 12);
                    }
                    emit(0xb900046c); // Log outcome or indirect destination.
                    if (m == 3 || (!m && (bits & 1))) {
                        unsigned g = m == 3 ? 31 : a.dest;
                        unsigned d = reg[g] ? reg[g] : 8;
                        constant(9,b.branch+8);
                        emit(0x93407d20 | d);
                        write(g,d);
                    }
                    if (b.likely) { annul = w.size(); emit(0x3400000c); }
                    continue;
                }
                if (a.bytes) {
                    constant(10,unsigned(int16_t(bits)));
                    emit(0x0b0a000a | x << 5);
                    emit(0xb900006a | (i+2) << 10);
                    if (a.bytes > 1) {
                        emit(0x7200015f | (a.bytes == 4 ? 1u << 10 : 0)); // tst w10, bytes-1
                        guard(i,1);
                    }
                    if (op[i].pc >> 29 == 4) {
                        emit(0x531e7d48); // lsr w8,w10,30
                        emit(0x7100091f);
                        guard(i,1);
                        emit(0x12007149); // and w9,w10,#0x1fffffff
                    } else {
                        // Guard the persistent software translation against TLB changes.
                        emit(0x530a7d48); // lsr w8,w10,10
                        emit(0x9ac824ab); // lsrv x11,x5,x8
                        emit(0x7200017f);
                        guard(i,0);
                        emit(0x1200150b); // and w11,w8,63
                        emit(0x8b0b108b); // add x11,x4,x11,lsl #4
                        emit(0xf9400169);
                        emit(0xeb08013f);
                        guard(i,1);
                        emit(0x39403169);
                        emit(0x6b06013f);
                        guard(i,1);
                        if (a.store) {
                            emit(0x39403969);
                            emit(0x7100013f);
                            guard(i,0);
                        }
                        emit(0xb9400969);
                        emit(0x33002549); // bfxil w9,w10,0,10
                        emit(0x7100015f); // no kernel data on translated user path
                        guard(i,4);
                    }
                    constant(8,size - a.bytes);
                    emit(0x6b08013f);
                    guard(i,8);
                    if (a.store) {
                        emit(0x530a7d2b);
                        for (unsigned p=0; p<pages; ++p) {
                            constant(8,page[p].pa >> 10);
                            emit(0x6b08017f);
                            guard(i,0);
                        }
                    }
                    unsigned y = a.store ? load(yreg,8) : reg[yreg] ? reg[yreg] : 8;
                    unsigned base = m == 32 ? 0x38a06820 : m == 33 ? 0x78a06820 :
                                    m == 35 ? 0xb8a06820 : m == 36 ? 0x38606820 :
                                    m == 37 ? 0x78606820 : m == 40 ? 0x38206820 :
                                    m == 41 ? 0x78206820 : 0xb8206820;
                    emit(base | 9 << 16 | y);
                    if (!a.store) write(yreg,y);
                    continue;
                }
                unsigned d = reg[a.dest] ? reg[a.dest] : 8;
                auto sx = [&](unsigned r) { emit(0x93407c00 | r << 5 | r); };
                unsigned y = 9;
                if (m) {
                    constant(9,m == 15 ? bits << 16 : m >= 12 && m <= 14 ? uint16_t(bits) : unsigned(int16_t(bits)));
                    if (m == 10 || m == 11 || m == 25) sx(9);
                } else y = load(yreg,9);
                auto binary = [&](unsigned code) { emit(code | y << 16 | x << 5 | d); };
                switch (m ? m : 64 + (bits & 63)) {
                    case 8:
                        emit(0x2b09000a | x << 5);
                        guard(i,6); // Overflow goes through the regular exception path.
                        emit(0x93407d40 | d);
                        break;
                    case 9: case 97: binary(0x0b000000); sx(d); break;
                    case 99: binary(0x4b000000); sx(d); break;
                    case 25: binary(0x8b000000); break;
                    case 10: case 11: case 106: case 107:
                        emit(0xeb00001f | y << 16 | x << 5);
                        emit(0x9a9f07e0 | ((bits & (m ? 1u << 26 : 1u)) ? 2u : 10u) << 12 | d);
                        break;
                    case 12: case 100: binary(0x8a000000); break;
                    case 13: case 101: binary(0xaa000000); break;
                    case 14: case 102: binary(0xca000000); break;
                    case 15: emit(0x93407d20 | d); break;
                    case 103: binary(0xaa000000); emit(0xaa2003e0 | d << 16 | d); break;
                    case 64: case 66: case 67: case 68: case 70: case 71:
                        if (!(bits & 4)) { constant(10,bits >> 6 & 31); x = 10; }
                        emit((bits & 1 ? 0x1ac02800 : bits & 2 ? 0x1ac02400 : 0x1ac02000) |
                             x << 16 | y << 5 | d);
                        sx(d);
                        break;
                    default: return;
                }
                write(a.dest,d);
            }
            if (b.branch == 1) finish(b.n,op[b.n-1].next);
            else if (b.indirect) {
                // Link returns to the caller after a direct call in the other page.
                unsigned target = 1;
                for (auto& call : nodes)
                    if (call.branch != 1 && (call.branch ^ b.branch) >= 1024 &&
                        (ops[call.first+call.n-2].a.op >> 26) == 3 &&
                        (call.target ^ b.branch) < 1024) {
                        target = call.branch + 8;
                        break;
                    }
                if (target != 1) {
                    constant(8,target);
                    emit(0x6b08019f);
                    guard(b.n,1);
                }
                finish(b.n,target);
            } else {
                if (!b.likely) { annul = w.size(); emit(0x3400000c); }
                finish(b.n,b.target);
                w[annul] |= (unsigned(w.size()) - annul) << 5;
                finish(b.n-b.likely,b.branch+8);
            }
        }
        // A short grant often resumes between block boundaries. Enter the
        // same body and compensate for the skipped prefix at every exit.
        unsigned full = nodes.size();
        for (unsigned i = 0; i < full; ++i) {
            auto original = nodes[i];
            unsigned first = offset(ops[original.first].pc);
            if (first >= 256) continue;
            for (unsigned j = 1; j < original.n - (original.branch != 1); ++j) {
                Node suffix = original;
                suffix.first += j;
                suffix.n -= j;
                suffix.data >>= j;
                suffix.skip = j;
                suffix.label = w.size();
                index[first+j] = nodes.size();
                emit(0xd503249f);
                constant(8,nodes.size());
                emit(0xb9000068);
                emit(0x11000042 | j << 10);
                emit(0x14000000 | ((body[suffix.first] - unsigned(w.size())) & 0x03ffffff));
                nodes.push_back(suffix);
            }
        }
        unsigned exits[33]{};
        for (unsigned n=1; n<=32; ++n) {
            exits[n] = w.size();
            emit(0x51000042 | n << 10);
            emit(0x14000000 | (64-2*n+1));
        }
        exits[0] = w.size();
        for (auto g : guards) w[g.pos] |= (exits[g.consumed] - g.pos) << 5;
        for (auto l : links) {
            int i = offset(l.pc);
            unsigned dest = i >= 0 && index[i] >= 0 && !nodes[index[i]].skip ? nodes[index[i]].label : exits[0];
            w[l.pos] |= (dest - l.pos) & 0x03ffffff;
        }
        for (unsigned i=1; i<32; ++i)
            if (reg[i]) emit(0xf9000000 | i << 10 | reg[i]);
        for (unsigned i=27; i>=19; i-=2) emit(0xa8c103e0 | (i+1) << 10 | i);
        emit(0x2a0203e0);
        emit(0xd65f03c0);
        bytes = w.size()*4;
        auto p = static_cast<char*>(mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
        if (p == MAP_FAILED) return;
        memcpy(p,w.data(),bytes);
        __builtin___clear_cache(p,p+bytes);
        if (mprotect(p,bytes,PROT_READ|PROT_EXEC)) { munmap(p,bytes); return; }
        entry = reinterpret_cast<Entry>(p);
    }
};

struct RegionSlot {
    uint32_t va{}, next{};
    unsigned visits{};
    std::unique_ptr<Region> code;
};
std::vector<RegionSlot> regions;
unsigned hotRegions = 0;
static unsigned regionSlot(uint32_t pc) {
    return ((pc >> 10) ^ (pc >> 23)) & 8191;
}
static bool regionEnabled() {
    static const bool enabled = [] {
        auto p = std::getenv("FROND_MIPS_REGION");
        return p && !std::strcmp(p,"1");
    }();
    return enabled;
}

unsigned regionRun(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa, unsigned room, uint32_t& last) {
    if (room < 5 || c.delay || c.cp0.reg[1] > 31 || c.cp0.reg[6] > c.cp0.reg[1] ||
        c.cp0.reg[18] & 3 || uint64_t(pa & ~1023u) + 1024 > ram.size) return 0;
    if (regions.empty()) regions.resize(8192);
    ++regionAttempts;
    unsigned base = c.pc & ~1023u;
    auto& slot = regions[regionSlot(base)];
    if (slot.va != base) {
        if (slot.code) return 0;
        slot = {};
        slot.va = base;
    }
    if (!slot.code) {
        // Capping retained code avoids recompiling on cache collisions.
        if (++slot.visits < 4096 || hotRegions >= 128) return 0;
        ++hotRegions;
        slot.code = std::make_unique<Region>();
        auto& r = *slot.code;
        r.size = ram.size;
        r.pages = 1;
        r.page[0].va = base;
        r.page[0].pa = pa & ~1023u;
        auto& other = r.page[1];
        other.va = slot.next ? slot.next : base + 1024;
        if (other.va != base && batchPage(other.va) && mapped(c,other.va,other.pa,4,false) &&
            uint64_t(other.pa)+1024 <= ram.size) ++r.pages;
        for (unsigned p=0; p<r.pages; ++p)
            memcpy(r.page[p].raw,ram.base+r.page[p].pa,1024);
        r.compile();
        ++regionBuilds;
    }
    auto& r = *slot.code;
    if (!r.entry) return 0;
    int id = r.index[(c.pc & 1023) >> 2];
    if (id < 0 || room < r.nodes[id].n) return 0;
    auto& start = r.nodes[id];
    if (start.cooldown) {
        --start.cooldown;
        return 0;
    }
    if (r.pages == 2 && !batchPage(r.page[1].va)) return 0;
    for (unsigned p=0; p<r.pages; ++p) {
        unsigned phys = pa & ~1023u;
        if (p && !mapped(c,r.page[p].va,phys,4,false)) return 0;
        if (r.size != ram.size || r.page[p].pa != phys || memcmp(r.page[p].raw,ram.base+phys,1024)) {
            slot = {};
            --hotRegions;
            ++regionInvalidations;
            return 0;
        }
    }
    // Each retired instruction needs at most one address and two block words.
    unsigned log[3*128+32];
    c.r[0] = 0;
    ++regionAdmitted;
    unsigned done = room-r.entry(c.r,ram.base,room,log,c.soft,c.softPresent,uint8_t(c.cp0.reg[10]),
                                reinterpret_cast<const uint32_t*>(r.entry)+r.nodes[id].label);
    // Avoid repeatedly entering code that exits on the first data guard.
    start.retired += done;
    if (++start.samples == 32) {
        if (start.retired < 32 * 12) start.cooldown = 1024;
        start.retired = start.samples = 0;
    }
    if (!done) return 0;
    if (r.nodes[id].skip) ++regionMid;
    ++regionRuns;
    regionOps += done;
    auto& t = c.cost;
    unsigned state = t.load | t.previousLoad << 5 | unsigned(t.store) << 10 |
                     t.pairDest << 11 | unsigned(t.pair) << 16;
    unsigned pairPc = t.pairPc, clocks = 0;
#ifdef FROND_MIPS_REGION_FAST
    static const bool light = [] {
        auto p = std::getenv("FROND_MIPS_REGION_FAST");
        return p && !std::strcmp(p,"1");
    }();
#endif
    auto cursor = log;
    for (unsigned left=done; left;) {
        auto& b = r.nodes[cursor[0]];
        auto op = r.ops.data() + b.first;
        if (left != done) {
            ++regionLinks;
            if ((last ^ op->pc) >= 1024) ++regionCross;
        }
        unsigned n = std::min(left,b.n);
        bool branch = b.branch != 1 && n >= b.n-1;
        if (branch) {
            auto& br = op[b.n-2];
            br.taken = b.indirect || cursor[1];
            if (b.indirect) br.destination = cursor[1];
            if (b.likely && !br.taken) n = b.n-1;
        }
        unsigned page = op->pc >> 10 == base >> 10 ? 0 : 1;
        for (unsigned bits = b.data & (~0u >> (32-n)); bits; bits &= bits-1) {
            unsigned i = __builtin_ctz(bits);
            auto& o = op[i];
            o.va = cursor[b.skip+i+2];
            if (o.pc >> 29 == 4) {
                o.addr = o.va & 0x1fffffff;
                o.uncached = o.va & 0x20000000;
            } else {
                auto& map = c.soft[o.va >> 10 & 63];
                o.addr = map.frame | (o.va & 1023);
                o.uncached = map.uncached;
            }
            c.faultAddress = int32_t(o.va);
            if (o.a.store) c.linked = false;
        }
        unsigned key = state | unsigned(pairPc == op->pc) << 17;
        auto apply = [&](auto& cost) {
            if (key != b.key) {
                cost.prepare(op,b.n,state,pairPc);
                b.key = key;
            }
            cost.apply(c,op,n,r.page[page].pa,state,pairPc,clocks);
        };
#ifdef FROND_MIPS_REGION_FAST
        if (fast && light) apply(b.light); else
#endif
        apply(b.cost);
        last = op[n-1].pc;
        c.uncached = op[n-1].uncached;
        c.refill = false;
        c.cop = 0;
        c.pc = last+4;
        c.delay = false;
        if (branch) {
            auto& br = op[b.n-2];
            if (br.taken || !b.likely) {
                c.target = br.taken ? br.destination : b.branch+8;
                c.branchPc = b.branch;
                c.delay = n != b.n;
                if (!c.delay) c.pc = c.target;
            } else c.pc = b.branch+8;
        }
        left -= n;
        cursor += b.skip+n+2;
    }
    t.load = state & 31;
    t.previousLoad = state >> 5 & 31;
    t.store = state >> 10 & 1;
    t.pairDest = state >> 11 & 31;
    t.pair = state >> 16;
    t.pairPc = pairPc;
    c.retired += done;
    auto& v = c.cp0.reg;
    v[1] = 31 - (31 - unsigned(v[1]) + done) % (32-(v[6] & 31));
    t.cycles += clocks;
    return done;
}
