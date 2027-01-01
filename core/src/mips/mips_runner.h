#pragma once

#include "MipsCpu.h"
#include "mips_native.h"
#include "mips_cache_loop.h"
#include <algorithm>
#include <memory>
#include <functional>
#include "mips16_decode.h"
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
#include "dynarmic/interface/MIPS/mips.h"
#endif

class MipsRunner {
    struct Op {
        uint32_t bits{}, expanded{};
        unsigned kind{}, size{};
        bool quiet{};
    };
    struct Block {
        uint32_t key{};
        unsigned visits{}, count{}, successor{};
        Op ops[32];
    };
    std::vector<Block> blocks{1024};
    bool single;
    bool lineRuns = false;
    bool fast = false;
    struct Lite {
        uint32_t op, inputs;
        uint8_t dest, bytes;
        bool alu, branch, store;
        uint8_t charge{};
        uint32_t before{~0u}, after{};
    };
    std::vector<Lite> lite;

    // VR4130 two-way cache. A miss still goes through the normal replacement policy.
    template<MipsBus::Access kind>
    static void touch(MipsCpu& c, uint32_t va, uint32_t pa, unsigned size) {
        constexpr bool data = kind != MipsBus::Fetch;
        unsigned shift = c.cp0.reg[16] & (data ? 16 : 32) ? 5 : 4;
        unsigned span = (data ? c.config.dataKiB : c.config.instructionKiB) * 512;
        unsigned index = (va & (span - 1)) >> shift;
        c.cost.recent.invalidate(data, index, shift);
        auto ways = (data ? c.cost.data : c.cost.instruction) + index;
        auto& a = ways[0];
        auto& b = ways[span >> shift];
        constexpr unsigned valid = 512, dirty = 128, lru = 16, mask = ~1023u;
        unsigned expected = (pa & mask) | valid;
        if ((b & (mask | valid)) == expected) {
            a &= ~lru;
            b &= ~lru;
            if (kind == MipsBus::Write) b |= dirty;
        } else if ((a & (mask | valid)) == expected) {
            a |= lru;
            b |= lru;
            if (kind == MipsBus::Write) a |= dirty;
        } else c.access(kind, va, pa, size);
    }

    // Most PClocks one instruction can take in a batch. Six to issue, then with board
    // costs a fetch line and a data line, uncached RAM or port access.
    static unsigned opClocks(const MipsCpu& c) {
        auto x = c.bus.costs;
        if (!x) return 6;
        // A 32-byte line or a fetch without streaming takes longer.
        return 6 + x->fetchLine + (c.cp0.reg[16] >> 31 ? 14 : 0) +
               std::max({x->dataLine + 8 + x->writeback + x->pageLimit(), x->ramRead, x->ramWrite, x->portRead, x->portWrite});
    }

    struct TraceOp {
        Lite a;
        uint32_t pc, next, va, addr;
        bool taken, uncached;
        uint32_t destination;
    };
#ifdef MIPS_TRACE_TEST
    friend struct TraceCostTest;
#endif
#include "mips_trace_cost.h"
#ifdef FROND_MIPS_REGION_FAST
#include "mips_region_fast.h"
#endif
#include "mips_trace_memory.h"
    struct Trace;
#include "mips_trace.h"
#include "mips_copy.h"
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
#include "mips_dispatch_timing.h"
#include "mips_dispatch.h"
#endif

    // Link branches inside one translated page. Recheck each word after stores.
    template<bool direct, bool tracing = false, bool capture = false>
    unsigned runPage(MipsCpu& c, MipsBus::FlatRam ram, uint32_t pa, unsigned left, uint32_t& last, bool granted = false, [[maybe_unused]] Trace* incoming = nullptr) {
        unsigned limit = std::min(left, direct ? 128u : 32u);
        if (c.cp0.reg[1] > 31 || c.cp0.reg[6] > c.cp0.reg[1]) return 0;
        if (c.cp0.reg[18] & 3) return 0;
        while (!granted && !canBatch(c.pc, limit * opClocks(c))) {
            if (!direct || limit <= 2) return 0;
            limit = std::max(2u, limit / 4);
        }
        const uint8_t* page;
        if constexpr (direct) {
            unsigned base = pa & ~1023u;
            if (uint64_t(base) + 1024 > ram.size) return 0;
            page = ram.base + base;
        } else page = c.bus.direct(pa & ~1023u, 1024);
        if (!page) return 0;
        c.r[0] = 0;
        auto& t = c.cost;
        uint32_t start = c.pc;
        unsigned count = 0, clocks = 0;
        unsigned lineMask = (c.cp0.reg[16] & 32) ? 31 : 15;
        bool wholePage = direct && batchPage && batchPage(start & ~1023u);
        unsigned line = ~0u;
        // Cache the issue cost and outgoing hazards for the last incoming state.
        // The Lite index includes PC bit 2, which fixes the pairing alignment.
        auto pack = [&] {
            return t.load | t.previousLoad << 5 | unsigned(t.store) << 10 |
                   t.pairDest << 11 | unsigned(t.pair) << 16;
        };
        auto unpack = [&](unsigned state) {
            t.load = state & 31;
            t.previousLoad = state >> 5 & 31;
            t.store = state >> 10 & 1;
            t.pairDest = state >> 11 & 31;
            t.pair = state >> 16;
        };
        unsigned state = pack(), pairPc = t.pairPc;
#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
        Trace* recording = capture ? incoming : nullptr;
        Trace* pending = nullptr;
#endif
        while (count < limit && ((c.pc ^ start) < 1024) && !(c.pc & 3)) {
            unsigned off = c.pc & 1023;
            uint32_t op;
            memcpy(&op, page + off, 4);
            auto& a = lite[c.pc >> 2 & 4095];
            if (a.op != op) {
                unsigned m = op >> 26, f = op & 63, rt = op >> 16 & 31;
                bool store = m == 40 || m == 41 || m == 43;
                bool mem = store || m == 32 || m == 33 || (m >= 35 && m <= 37);
                bool branch = (m >= 2 && m <= 7) || (m >= 20 && m <= 23) ||
                    (m == 1 && !(rt & 12)) || (!m && (f == 8 || f == 9));
                bool alu = (m >= 8 && m <= 15) || m == 25 ||
                    (!m && (f == 0 || f == 2 || f == 3 || f == 4 || f == 6 || f == 7 ||
                    f == 33 || (f >= 35 && f <= 39) || f == 42 || f == 43));
                if (!(mem || branch || alu)) {
                    if (direct && !count && m == 47 && c.kernel()) {
                        auto step = [&](uint32_t va, bool data, bool taken) {
                            uint32_t addr;
                            if (va >> 30 == 2) addr = va & 0x1fffffff;
                            else if (!mapped(c, va, addr, 1, false)) return false;
                            c.cop = 0;
                            c.uncached = c.refill = false;
                            touch<MipsBus::Fetch>(c, start, pa, 4);
                            c.access(data ? MipsBus::Read : MipsBus::Fetch, va, addr, 0, 0);
                            ++c.cp0.decodeEpoch;
                            // Invalidating the running line can refill it at the NOP.
                            if (!data) touch<MipsBus::Fetch>(c, start + 4, pa + 4, 4);
                            c.pc = c.branchPc = start + 8;
                            c.predict(taken, start);
                            c.pc = c.target = taken ? start : start + 16;
                            c.faultAddress = int32_t(start + 12);
                            return true;
                        };
                        return mipsCacheLoop(c, page + off, limit, last, step);
                    }
                    break;
                }
                unsigned inputs = m == 15 || m == 2 || m == 3 ? 0 : 1u << (op >> 21 & 31);
                if ((!m && !branch) || store || m == 4 || m == 5 || m == 20 || m == 21) inputs |= 1u << rt;
                unsigned bytes = mem ? 1u << std::min(2u, m & 3) : 0;
                a = {op, inputs & ~1u, uint8_t(m ? rt : op >> 11 & 31), uint8_t(bytes), alu, branch, store};
            }
            if (a.branch && c.delay) break;
            unsigned major = op >> 26;
            if (!direct && (major == 8 || (a.branch && major != 4 && major != 5))) break;
            if (major == 8) {
                int64_t sum = int64_t(int32_t(c.r[op >> 21 & 31])) + int16_t(op);
                if (sum != int32_t(sum)) break;
            }
            unsigned va = 0, addr = 0;
            uint8_t* ptr = nullptr;
            bool uncached = false;
            if (a.bytes) {
                va = c.r[op >> 21 & 31] + int16_t(op);
                if constexpr (direct) {
                    // The instruction mapping already excluded extended addressing.
                    if (va & (a.bytes - 1)) break;
                    if (va >> 30 == 2 && c.kernel()) {
                        addr = va & 0x1fffffff;
                        uncached = (va & 0x20000000) || (c.cp0.reg[16] & 7) == 2;
                    } else if (va >> 31 ? (va >> 30) == 3 && c.kernel() : !(c.cp0.reg[12] & 4)) {
                        unsigned i = (va >> 10) & 63;
                        auto& entry = c.soft[i];
                        if (!(c.softPresent >> i & 1) || entry.page != va >> 10 ||
                            entry.asid != uint8_t(c.cp0.reg[10])) {
                            if (!granted || c.fillTranslation(va) < 0 || !entry.valid) break;
                        }
                        if (a.store && !entry.dirty) break;
                        addr = entry.frame | (va & 1023);
                        uncached = entry.uncached;
                    } else break;
                    if (uint64_t(addr) + a.bytes > ram.size) break;
                    ptr = ram.base + addr;
                } else if (!guard(c, va, addr, a.bytes, true, a.store)) break;
            }
            if (!wholePage && count && (c.pc != last + 4 || line != (off & ~lineMask)) &&
                !canBatch(c.pc, limit * opClocks(c))) break;
            if (line != (off & ~lineMask)) {
                unsigned phys = (pa & ~1023u) | off;
                if (!direct && !hit(c, c.pc, phys, false)) break;
                c.cop = 0;
                c.uncached = c.refill = false;
                touch<MipsBus::Fetch>(c, c.pc, phys, 4);
                line = off & ~lineMask;
            }
            if (c.delay && op) {
                state &= ~65536u;
                if constexpr (!direct) t.pair = false;
            }
            unsigned key = state | (unsigned(c.pc == pairPc) << 17) |
                           (unsigned(c.bus.costs != nullptr) << 18);
            if (!direct || a.before != key) {
                if constexpr (direct) {
                    unpack(state);
                    t.pairPc = pairPc;
                }
                // Count pairing and data dependencies using the cached input mask.
                bool load = a.bytes && !a.store;
                bool stall = (a.inputs >> t.load & 1) ||
                             (load && a.dest && a.dest == t.load && c.bus.costs);
                bool previous = a.inputs >> t.previousLoad & 1;
                bool pair = t.pair && c.pc == t.pairPc && a.alu && !(a.inputs >> t.pairDest & 1)
                            && (!a.dest || a.dest != t.pairDest) && !previous;
                a.charge = 1 - pair + (stall ? 2 : previous || (t.store && load));
                if (a.store && c.bus.costs && be300ForwardStore(op, t.load)) --a.charge;
                t.pair = !pair && a.alu && !(c.pc & 4);
                t.pairPc = c.pc + 4;
                t.pairDest = a.dest;
                t.previousLoad = pair || stall ? 0 : t.load;
                t.load = load ? a.dest : 0;
                t.store = a.store;
                a.before = direct ? key : ~0u;
                a.after = pack();
            }
            clocks += a.charge;
            state = a.after;
            pairPc = c.pc + 4;
            last = c.pc;
#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
            TraceOp* record = nullptr;
            if (recording && recording->count < 64) {
                record = &recording->ops[recording->count++];
                *record = {a, last, 0, va, addr, false, uncached, 0};
            }
#endif
            if (a.bytes && !direct) {
                c.decodedStep(op, 4, op, mips16::Normal);
            } else {
                uint32_t next = c.delay ? c.target : c.pc + 4;
                c.delay = a.branch;
                uint64_t x = c.r[op >> 21 & 31], y = c.r[op >> 16 & 31];
                unsigned m = major;
                if (a.branch) {
                    bool taken = true, likely = m >= 20;
                    uint32_t target = c.pc + 4 + uint32_t(int16_t(op)) * 4;
                    if (m == 4 || m == 5 || m == 20 || m == 21) taken = (x == y) == !(m & 1);
                    else if (!m) {
                        target = x;
                        if (op & 1) c.r[a.dest] = int32_t(c.pc + 8);
                    } else if (m == 1) {
                        unsigned rt = op >> 16 & 31;
                        taken = (int64_t(x) >= 0) == bool(rt & 1);
                        likely = rt & 2;
                        if (rt & 16) c.r[31] = int32_t(c.pc + 8);
                    } else if (m == 2 || m == 3) {
                        target = ((c.pc + 4) & 0xf0000000) | ((op & 0x3ffffff) << 2);
                        if (m == 3) c.r[31] = int32_t(c.pc + 8);
                    } else taken = (int64_t(x) > 0) == bool(m & 1);
#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
                    if (record) {
                        record->taken = taken;
                        record->destination = target;
                    }
#endif
                    c.predict(taken, target);
                    if (!taken && c.bus.costs && be300BranchPair(c.pc, op)) {
                        state |= 65536;
                        if constexpr (!direct) t.pair = true;
                    }
                    if (likely && !taken) {
                        c.delay = false;
                        next += 4;
                    } else {
                        c.target = taken ? target : c.pc + 8;
                        c.branchPc = c.pc;
                    }
                } else if (a.bytes) {
                    c.faultAddress = int32_t(va);
                    if (a.store) {
                        ptr[0] = y;
                        if (a.bytes >= 2) ptr[1] = y >> 8;
                        if (a.bytes == 4) {
                            ptr[2] = y >> 16;
                            ptr[3] = y >> 24;
                        }
                        c.linked = false;
                    } else {
                        uint32_t value = ptr[0];
                        if (a.bytes >= 2) value |= unsigned(ptr[1]) << 8;
                        if (a.bytes == 4) value |= unsigned(ptr[2]) << 16 | unsigned(ptr[3]) << 24;
                        c.r[a.dest] = m == 32 ? int8_t(value) : m == 33 ? int16_t(value) : int32_t(value);
                    }
                } else {
                    unsigned sa = op >> 6 & 31;
                    uint64_t imm = int16_t(op);
                    auto& r = c.r[a.dest];
                    switch (m ? m : 64 + (op & 63)) {
                        case 8: case 9: r = int32_t(x + imm); break;
                        case 10: r = int64_t(x) < int64_t(imm); break;
                        case 11: r = x < imm; break;
                        case 12: r = x & uint16_t(op); break;
                        case 13: r = x | uint16_t(op); break;
                        case 14: r = x ^ uint16_t(op); break;
                        case 15: r = int32_t(op << 16); break;
                        case 25: r = x + imm; break;
                        case 64 + 0: r = int32_t(y << sa); break;
                        case 64 + 2: r = int32_t(uint32_t(y) >> sa); break;
                        case 64 + 3: r = int32_t(y) >> sa; break;
                        case 64 + 4: r = int32_t(y << (x & 31)); break;
                        case 64 + 6: r = int32_t(uint32_t(y) >> (x & 31)); break;
                        case 64 + 7: r = int32_t(y) >> (x & 31); break;
                        case 64 + 33: r = int32_t(x + y); break;
                        case 64 + 35: r = int32_t(x - y); break;
                        case 64 + 36: r = x & y; break;
                        case 64 + 37: r = x | y; break;
                        case 64 + 38: r = x ^ y; break;
                        case 64 + 39: r = ~(x | y); break;
                        case 64 + 42: r = int64_t(x) < int64_t(y); break;
                        case 64 + 43: r = x < y; break;
                    }
                }
                c.r[0] = 0;
                c.pc = next;
            }
            if (major == 35 && c.bus.costs)
                t.wordLoad(va, op >> 21 & 31, a.dest, key & 31, c.r[a.dest],
                           c.bus.costs->pageChange, c.bus.costs->pageReplace);
            else t.word = {};
            c.uncached = uncached;
            if (uncached && c.bus.costs)
                clocks += a.store ? c.bus.costs->write(addr, a.bytes) : c.bus.costs->read(addr, a.bytes);
            if (a.bytes && !uncached) {
                if (a.store) touch<MipsBus::Write>(c, va, addr, a.bytes);
                else touch<MipsBus::Read>(c, va, addr, a.bytes);
            }
#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
            if (record) record->next = c.pc;
            if (recording && (recording->count == 64 || c.pc == recording->ops[0].pc)) {
                recording->compile();
                recording = nullptr;
            }
            if (recording) {
                ++count;
                continue;
            }
#endif
            ++count;
            if constexpr (direct) {
                if (c.pc < last && wholePage && limit - count >= 6 &&
                    (last - c.pc == 20 || last - c.pc == 44))
                    copyLoop(c, ram, pa, page, limit, count, clocks, last, state, pairPc, line);
            }
#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
            if constexpr (tracing) {
                if (c.pc < last && granted && wholePage && !c.delay && limit - count >= 5 &&
                    !((c.pc ^ start) & ~1023u) && !(c.pc & 3)) {
                    unsigned n = traceRun(c, ram, pa & ~1023u, limit - count, last, state, pairPc, clocks, pending);
                    if (pending) break;
                    if (n) {
                        count += n;
                        line = ~0u;
                    }
                }
            }
#endif
            if (!direct && a.bytes) {
                // A bus operation can invalidate the previous instruction pointer.
                page = c.bus.direct(pa & ~1023u, 1024);
                if (!page) break;
            }
        }
#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
        if (recording) recording->compile();
#endif
        if (count) {
            if constexpr (direct) {
                unpack(state);
                t.pairPc = pairPc;
            }
            c.retired += count;
            auto& v = c.cp0.reg;
            unsigned n = 32 - (v[6] & 31);
            v[1] = 31 - (31 - unsigned(v[1]) + count) % n;
            t.cycles += clocks;
        }
#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
        // Retire the prefix before recording in a separate loop.
        if constexpr (tracing) {
            if (pending) count += runPage<true, false, true>(c, ram, (pa & ~1023u) | (c.pc & 1023),
                                                            limit - count, last, true, pending);
        }
#endif
        return count;
    }

    // Stay in a warmed instruction line. Read each word after the preceding
    // store so a write to the running code takes effect immediately.
    unsigned runLine(MipsCpu& c, uint32_t pa, unsigned remaining, uint32_t& last, MipsCpu::Fault& result) {
        unsigned bytes = (c.cp0.reg[16] & 32) ? 32 : 16;
        unsigned n = std::min(remaining, (bytes - (pa & (bytes - 1))) / 4);
        if (!canBatch(c.pc, n * (c.bus.costs ? opClocks(c) : 3))) return 0;
        auto p = c.bus.direct(pa, 4 * n);
        if (!p) return 0;
        unsigned count = 0;
        while (count < n) {
            uint32_t op;
            memcpy(&op, p + 4 * count, 4);
            unsigned m = op >> 26, f = op & 63;
            bool mem = m == 32 || m == 33 || (m >= 35 && m <= 37) ||
                       m == 40 || m == 41 || m == 43;
            if (mem) {
                if (c.cp0.reg[18] & 3 || !dataHit(c, {op, op, mips16::Normal, 4, true})) break;
            } else if (!((m >= 9 && m <= 15) || m == 25 ||
                         (!m && (f == 0 || f == 2 || f == 3 || f == 4 || f == 6 || f == 7 ||
                                 f == 33 || (f >= 35 && f <= 39) || f == 42 || f == 43)) ||
                         (!c.delay && (m == 4 || m == 5)))) break;
            if (!count) {
                c.cop = 0;
                c.refill = c.uncached = false;
                c.access(MipsBus::Fetch, c.pc, pa, 4);
            }
            c.timed = true;
            ++c.cost.cycles;
            bool slot = c.delay;
            last = c.pc;
            result = c.finishSystem(c.decodedStep(op, 4, op, mips16::Normal));
            ++count;
            if (result != MipsCpu::Ok || slot) break;
        }
        return count;
    }
    std::unique_ptr<MipsNative> native;

    template<class After>
    struct Chain : MipsNative::Frame {
        MipsRunner& runner;
        MipsCpu& c;
        After& after;
        unsigned& done;
        unsigned limit;
        uint32_t bits, nextPc;
        uint64_t before;
        bool stop{};

        uint32_t dataVa{}, dataPa{}, dataSize{};
        const MipsNative::Sequence* seq{};
        MipsNative::Entry lookup(uint32_t pa) {
            seq = nullptr;
            auto entry = runner.native->lookup(bits);
            dataSize = 0;
            if (entry && bits >> 26 >= 32) {
                if (c.cp0.reg[18] & 2) return nullptr;
                dataSize = bits >> 26 == 35 ? 4 : bits >> 26 == 37 ? 2 : 1;
                dataVa = c.r[bits >> 21 & 31] + int16_t(bits);
                ram = guard(c, dataVa, dataPa, dataSize, true, false);
                if (!ram) return nullptr;
            }
            // Only extend inside this instruction cache line and soft page.
            if (entry && !c.delay && runner.canBatch && (bits >> 26 != 4 && bits >> 26 != 5)) {
                unsigned line = c.cp0.reg[16] & 32 ? 32 : 16;
                unsigned words = (line - (pa & (line - 1))) / 4;
                auto s = runner.native->sequence(c.pc, c.bus.direct(pa, words * 4), words);
                if (s && s->count <= limit - done && runner.canBatch(c.pc, s->count)) {
                    seq = s;
                    return s->entry;
                }
            }
            return entry;
        }

        void prepare() {
            nextPc = c.delay ? c.target : c.pc + 4;
            c.delay = false;
            c.r[0] = 0;
            c.issue(bits);
        }

        static void* boundary(MipsNative::Frame* frame, unsigned taken) {
            auto& self = *static_cast<Chain*>(frame);
            auto& c = self.c;
            auto& runner = self.runner;
            if (self.dataSize)
                c.access(MipsBus::Read, self.dataVa, self.dataPa, self.dataSize);
            unsigned n = self.seq ? self.seq->count : 1;
            for (unsigned i = 1; i < n; ++i) {
                c.finishSystem(MipsCpu::Ok);
                c.pc += 4;
                c.timed = true;
                ++c.cost.cycles;
                self.bits = self.seq->ops[i];
                self.prepare();
            }
            const unsigned m = self.bits >> 26;
            uint32_t pc = c.pc;
            if (m == 4 || m == 5) {
                uint32_t target = pc + 4 + uint32_t(int16_t(self.bits)) * 4;
                c.predict(taken, target);
                c.delay = true;
                c.branchPc = pc;
                c.target = taken ? target : pc + 8;
            }
            c.r[0] = 0;
            c.pc = self.nextPc;
            c.finishSystem(MipsCpu::Ok);
            c.jitInstructions += n;
            runner.nativeOps += n;
            runner.batchSize = n;
            runner.batched += n - 1;
            self.done += n;
            self.stop = !self.after(pc, MipsCpu::Ok, c.cost.cycles - self.before);
            runner.batchSize = 1;
            auto& v = c.cp0.reg;
            if (self.stop || self.done == self.limit || c.cp0.power != MipsCpu::Running ||
                c.trace || (c.pc & 3) || (!c.delay && (v[12] & 7) == 1 && (v[12] & v[13] & 0xff00)))
                return nullptr;
            uint32_t pa;
            auto p = guard(c, c.pc, pa, 4, false, false);
            if (!p) return nullptr;
            std::memcpy(&self.bits, p, 4);
            auto entry = self.lookup(pa);
            if (!entry) return nullptr;
            ++runner.nativeLinks;
            self.before = c.cost.cycles;
            c.refill = c.uncached = false;
            c.cop = 0;
            c.timed = true;
            ++c.cost.cycles;
            c.access(MipsBus::Fetch, c.pc, pa, 4);
            self.prepare();
            return reinterpret_cast<void*>(entry);
        }
    };

    static bool hit(const MipsCpu& c, uint32_t va, uint32_t pa, bool data) {
        const unsigned shift = c.cp0.reg[16] & (data ? 16 : 32) ? 5 : 4;
        bool two = c.config.core == 4130;
        unsigned span = (data ? c.config.dataKiB : c.config.instructionKiB) * (two ? 512 : 1024);
        auto tags = (data ? c.cost.data : c.cost.instruction) + ((va & (span - 1)) >> shift);
        auto matches = [pa](unsigned tag) { return (tag & (~1023u | 512)) == ((pa & ~1023u) | 512); };
        return matches(*tags) || (two && matches(tags[span >> shift]));
    }

#ifdef FROND_MIPS_MASK_ROM
#include "mips_rom.h"
#endif
#include "mips_trace_refill.h"
#if defined(FROND_MIPS_REGION) && defined(__linux__) && defined(__aarch64__)
#include "mips_region.h"
#endif

    unsigned runBudget(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa, unsigned left, uint32_t& last) {
        const unsigned budget = clockBudget();
        if (!budget) return 0;
        const auto start = c.cost.cycles;
        [[maybe_unused]] const auto costs = c.bus.costs;
        const unsigned most = opClocks(c);
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__)) && !defined(FROND_MIPS_DYNARMIC_TRACE)
        if (!tagless && (c.cp0.reg[12] & 2) && dispatchEnabled && left >= DispatchRefill::length &&
            budget >= DispatchRefill::most(costs) && dispatchRefill(c, ram, pa, last))
            return DispatchRefill::length;
#endif
        unsigned count = 0;
        for (;;) {
            auto elapsed = c.cost.cycles - start;
            // With board costs an instruction can start while any clocks are left, as in
            // single steps. Only the last one runs past the grant.
            if (costs ? elapsed > budget : elapsed >= budget) break;
            unsigned fits = (budget - unsigned(elapsed)) / most;
            if (costs) fits = std::max(fits, 1u);
            unsigned room = std::min({left - count, fits, 128u});
            if (!room) break;
            unsigned pc = c.pc;
#if defined(FROND_MIPS_REGION) && defined(__linux__) && defined(__aarch64__)
            if (!costs && regionEnabled()) {
                if (unsigned n = regionRun(c,ram,pa,room,last)) {
                    count += n;
                    if (count == left || (c.pc & 3) || !batchPage(c.pc & ~1023u) ||
                        !mapped(c,c.pc,pa,4,false)) break;
                    continue;
                }
            }
#endif
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
            unsigned n = 0;
            bool fallback = true;
            if (dispatchEnabled) {
                auto available = std::min(left - count, fits);
#if defined(FROND_DYNARMIC) && defined(FROND_MIPS_DYNARMIC_TRACE)
                if (fast && dynTraceEnabled && !costs) {
                    n = dynSample(available)
                        ? dispatchPage<true, true>(c, ram, pa, available, last, fallback, pc)
                        : dispatchPage<false, true>(c, ram, pa, available, last, fallback, pc);
                } else
#endif
                if (costs) {
                    available = left - count;
                    const unsigned spare = budget - unsigned(elapsed);
                    n = quickDispatch(c)
                        ? dispatchPage<false, false, true, true>(c, ram, pa, available, last, fallback, pc, spare)
                        : dispatchPage<false, false, false, true>(c, ram, pa, available, last, fallback, pc, spare);
                } else if (quickDispatch(c)) {
                    // Only a taken branch after a load can take four clocks. It
                    // clears both load hazards, so its slot costs at most one.
                    // Allow one split branch and six clocks for dispatchSpecial.
                    available = std::min(left - count, budget - unsigned(elapsed) >= 7 ?
                                         1 + (budget - unsigned(elapsed) - 7) / 3 : 1u);
                    n = dispatchPage<false, false, true>(c, ram, pa, available, last, fallback, pc);
                }
                else n = dispatchPage(c, ram, pa, available, last, fallback, pc);
                if (n) room = available;
            }
            if (!n && fallback) n =
#else
            unsigned n =
#endif
#if defined(FROND_MIPS_EXPERIMENT) && defined(__linux__) && defined(__aarch64__)
                !costs && traceEnabled() ? runPage<true, true>(c, ram, pa, room, last, true) :
#endif
                runPage<true>(c, ram, pa, room, last, true);
#if defined(FROND_MIPS_REGION) && defined(__linux__) && defined(__aarch64__)
            if (!regions.empty() && (pc ^ c.pc) >= 1024) {
                auto& slot = regions[regionSlot(pc)];
                if (slot.va == (pc & ~1023u) && !slot.code) slot.next = c.pc & ~1023u;
            }
#endif
            count += n;
            if (count == left || (c.pc & 3)) break;
            if (costs && c.cost.cycles - start > budget) break;
            if ((pc ^ c.pc) < 1024) {
                pa = (pa & ~1023u) | (c.pc & 1023);
                if (n < room) {
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
                    if (dispatchEnabled && dispatchSpecial(c, ram, pa, last, start + budget)) {
                        ++count;
                        if (count == left) break;
                        pa += 4;
                        continue;
                    }
#endif
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__)) && !defined(FROND_MIPS_DYNARMIC_TRACE)
                    if (const unsigned k = dataRefill(c, ram, pa, left - count, budget, start, last)) {
                        count += k;
                        if (k == 1 || count == left || (c.pc & 3) || !batchPage(c.pc & ~1023u) ||
                            !mappedCode(c, c.pc, pa)) break;
                        continue;
                    }
#endif
                    if (!(c.cp0.reg[12] & 2)) break;
                    if (!refillBlocks) refillBlocks.reset(new RefillBlock[64]);
                    bool returned = false;
                    unsigned space = room - n;
                    if (costs) space = std::min(space, std::max(1u, (budget - unsigned(c.cost.cycles - start)) / most));
                    unsigned k = runRefill(c, ram, pa, space, last, returned);
                    count += k;
                    if (!k || returned || count == left || !(c.pc & 1023)) break;
                    pa += 4 * k;
                }
            } else if (!batchPage(c.pc & ~1023u)) break;
            else if (!mappedCode(c, c.pc, pa)) {
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__)) && !defined(FROND_MIPS_DYNARMIC_TRACE)
                if (!refills(c, c.pc)) break;
                last = c.pc;
                batchFault = c.stepSystem();
                const unsigned k = walkRefill(c, ram, left - count, budget, start, last);
                count += k;
                if (k == 1 || count == left || !batchPage(c.pc & ~1023u) || !mappedCode(c, c.pc, pa)) break;
#else
                break;
#endif
            }
        }
        return count;
    }

#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__)) && !defined(FROND_MIPS_DYNARMIC_TRACE)
    // True when an access in a grant goes to the stock TLB refill handler. No IRQ can be due
    // until the board moves, so the handler and its return can stay in the batch.
    bool refills(MipsCpu& c, unsigned va) {
        return c.bus.costs && batchRefills && refillWalk.tmp && dispatchEnabled && quickDispatch(c) &&
               (va >> 31 ? va >> 30 == 3 && c.kernel() : true) && !(c.cp0.reg[12] & 0x400006) &&
               !c.extended() && !(va & 3) && batchPage(0x80000000u) && c.probe(va) < 0;
    }

    // Finish a TLB miss. Returns the instructions run, one when the handler has to wait.
    unsigned walkRefill(MipsCpu& c, MipsBus::FlatRam ram, unsigned left, unsigned budget, uint64_t start,
                        uint32_t& last) {
        retryPc = 1;
        const uint64_t used = c.cost.cycles - start;
        if (c.pc != 0x80000000u || left <= DispatchRefill::length ||
            used + DispatchRefill::most(c.bus.costs) > budget || !dispatchRefill(c, ram, 0, last)) return 1;
        batchFault = MipsCpu::Ok;
        return 1 + DispatchRefill::length;
    }

    [[gnu::noinline]] unsigned dataRefill(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa, unsigned left,
                                          unsigned budget, uint64_t start, uint32_t& last) {
        if (!c.bus.costs || uint64_t(pa) + 4 > ram.size) return 0;
        unsigned op;
        memcpy(&op, ram.base + pa, 4);
        const unsigned m = op >> 26;
        if (m < 32 || m > 46 || m == 39 || m == 44 || m == 45) return 0;
        const unsigned va = unsigned(c.r[op >> 21 & 31]) + int16_t(op);
        const unsigned bytes = m == 34 || m == 38 || m == 42 || m == 46 ? 1 : 1u << std::min(2u, m & 3);
        if ((va & (bytes - 1)) || !refills(c, va & ~3u)) return 0;
        last = c.pc;
        c.refill = c.uncached = false;
        c.cop = 0;
        c.timed = true;
        c.faultAddress = int32_t(last);
        ++c.cost.cycles;
        scalarFetch(c, last, pa);
        batchFault = c.finishSystem(c.decodedStep(op, 4, op, mips16::Normal));
        return walkRefill(c, ram, left, budget, start, last);
    }
#endif

    bool mappedCode(MipsCpu& c, uint32_t va, uint32_t& pa) {
        if (mapped(c, va, pa, 4, false)) return true;
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
        // A data access can evict a valid instruction translation from the soft cache.
        if (dispatchEnabled && clockBudget && batchPage && !(va & 0x80000003u) &&
            !(c.cp0.reg[12] & 4) && !c.extended() && c.fillTranslation(va) >= 0)
            return mapped(c, va, pa, 4, false);
#endif
        return false;
    }

    // No refill or register changes on a failed guard.
    static const uint8_t* guard(MipsCpu& c, uint32_t va, uint32_t& pa, unsigned size, bool data, bool store) {
        return mapped(c, va, pa, size, store) && hit(c, va, pa, data)
            ? c.bus.direct(pa, size) : nullptr;
    }

    static bool mapped(MipsCpu& c, uint32_t va, uint32_t& pa, unsigned size, bool store) {
        if (c.extended() || (va & (size - 1))) return false;
        if (va >> 29 == 4 && c.kernel() && (c.cp0.reg[16] & 7) != 2)
            pa = va & 0x1fffffff;
        else if (!(va >> 31) && !(c.cp0.reg[12] & 4)) {
            auto& page = c.soft[(va >> 10) & 63];
            if (!(c.softPresent & (uint64_t(1) << ((va >> 10) & 63))) ||
                page.page != va >> 10 || page.asid != uint8_t(c.cp0.reg[10]) ||
                page.uncached || (store && !page.dirty)) return false;
            pa = page.frame | (va & 1023);
        } else return false;
        return true;
    }

    static bool quiet(uint32_t op) {
        unsigned m = op >> 26, f = op & 63;
        if (!m) return f < 12 || (f >= 16 && f < 48) || f >= 56;
        return m <= 15 || (m >= 20 && m <= 25) || m == 29 ||
               (m >= 32 && m <= 43 && m != 34 && m != 38 && m != 42) || m == 55 || m == 63;
    }

    static bool dataHit(MipsCpu& c, const Op& op) {
        unsigned m = op.expanded >> 26;
        if (m < 32) return true;
        if (op.kind != mips16::Normal) return false;
        uint32_t va = c.r[op.expanded >> 21 & 31] + int16_t(op.expanded);
        uint32_t pa;
        unsigned size = m >= 55 ? 8 : 1u << ((m & 3) == 3 ? 2 : (m & 3));
        return guard(c, va, pa, size, true, m >= 40 && m != 55);
    }

   public:
    bool batchRefills = true;  // Take TLB misses and their stock handler within a grant.
    uint64_t pollLaps{}, readyLaps{}, dmaLaps{};
   private:
    MipsCpu::Fault batchFault{};  // From the last instruction of a grant
    // Skip whole laps of the stock drawing poll while the board stays busy.
    unsigned graphicsPoll(MipsCpu& c, unsigned left, uint64_t deadline, uint32_t& last) {
        auto& t = c.cost;
        auto& v = c.cp0.reg;
        const unsigned pc = c.pc;
        // Resume just after a taken BNEL and its uncached LW delay slot.
        if (c.delay || t.pair || t.load != 24 || c.r[24] != 1 || c.r[25] != 1 ||
            c.branchPc != pc + 4 || c.target != pc || left < 3 || (pc & 31) > 20 ||
            c.config.chip != MipsChip::VR4131 || (v[16] & 0x10020) != 0x10020 ||
            (v[12] & 4) || (v[18] & 3) || v[1] > 31 || v[6] > v[1] ||
            ((v[12] & 7) == 1 && (v[12] & v[13] & 0xff00)) ||
            c.trace || !clockBudget || !canBatch || !batchPage || !batchPage(pc & ~1023u)) return 0;
        unsigned addr = c.r[2] + 0x34;
        unsigned slot = (addr >> 10) & 63;
        auto& page = c.soft[slot];
        if ((addr & 0x80000003u) || !(c.softPresent & (uint64_t(1) << slot)) ||
            page.page != addr >> 10 || page.asid != uint8_t(v[10]) || !page.uncached) return 0;
        uint64_t busy = c.bus.pollClocks(page.frame | (addr & 1023));
        if (!busy) return 0;
        // Three issues, two load-use stalls and one taken branch clock.
        unsigned period = 6;
        period += c.bus.costs->read(page.frame | (addr & 1023), 4);
        auto room = std::min({busy - 1, deadline - t.cycles, uint64_t(clockBudget())});
        unsigned laps = std::min<uint64_t>(left / 3, room / period);
        if (!laps) return 0;
        // Some clients reserve eight extra clocks at the end of a batch.
        if (!canBatch(pc, laps * period)) {
            if (laps <= 2 || !canBatch(pc, (laps - 2) * period)) return 0;
            laps -= 2;
        }
        unsigned pa;
        if (!mapped(c, pc, pa, 4, false) || !hit(c, pc, pa, false)) return 0;
        auto ram = c.bus.flatRam();
        if (!ram.zeroWait || !ram.base || uint64_t(pa) + 12 > ram.size) return 0;
        constexpr uint32_t loop[] = {0x33190001, 0x5720fffe, 0x8c580034};
        if (memcmp(ram.base + pa, loop, sizeof loop)) return 0;

        // One warm instruction line. The last load leaves the same dependency.
        touch<MipsBus::Fetch>(c, pc, pa, 4);
        c.faultAddress = addr;
        c.uncached = true;
        c.cop = 0;
        c.refill = false;
        c.r[0] = 0;
        t.pairPc = pc + 12;
        t.pairDest = 24;
        t.pair = t.store = false;
        t.previousLoad = 0;
        t.cycles += period * laps;
        unsigned n = 3 * laps;
        v[1] = 31 - (31 - unsigned(v[1]) + n) % (32 - unsigned(v[6]));
        c.retired += n;
        pollLaps += laps;
        last = pc + 8;
        return n;
    }

    // The same for the NAND ready and DMA polls, which count up to a timeout.
    unsigned nandPoll(MipsCpu& c, unsigned left, uint64_t deadline, uint32_t& last) {
        auto& t = c.cost;
        auto& v = c.cp0.reg;
        const unsigned pc = c.pc;
        // At the ANDI after the status load, both loops have a taken BNE behind them.
        bool dma = t.load == 8;
        unsigned length = dma ? 10 : 8;
        if (left < length || c.delay || t.pair || c.branchPc != pc - 28 || c.target != pc - 4 ||
            (pc & 31) != (dma ? 0u : 4u) || (pc & 1023) < 44 ||
            (dma ? c.r[8] != 1 : t.load != 25 || c.r[25]) ||
            c.config.chip != MipsChip::VR4131 || (v[16] & 0x10020) != 0x10020 ||
            (v[12] & 4) || (v[18] & 3) || v[1] > 31 || v[6] > v[1] ||
            ((v[12] & 7) == 1 && (v[12] & v[13] & 0xff00)) || c.trace ||
            !clockBudget || !canBatch || !batchPage || !batchPage(pc & ~1023u)) return 0;
        unsigned addr = dma ? c.r[3] + 16 : c.r[18] + 64;
        unsigned slot = (addr >> 10) & 63;
        auto& page = c.soft[slot];
        if ((addr & 0x80000003u) || !(c.softPresent & (uint64_t(1) << slot)) ||
            page.page != addr >> 10 || page.asid != uint8_t(v[10]) || !page.uncached) return 0;
        unsigned port = page.frame | (addr & 1023);
        if (port != (dma ? 0x0a001cd0u : 0x0a00a440u)) return 0;
        uint64_t busy = c.bus.pollClocks(port);
        if (!busy) return 0;

        // Only take whole laps before completion, timeout, sleep or another event.
        unsigned period = (dma ? 19 : 12) + c.bus.costs->read(port, 4);
        auto room = std::min({busy - 1, deadline - t.cycles, uint64_t(clockBudget())});
        unsigned laps = std::min<uint64_t>(left / length, room / period);
        unsigned pa;
        auto ram = c.bus.flatRam();
        if (!laps || !ram.zeroWait || !ram.base || !mapped(c, pc, pa, 4, false) ||
            uint64_t(pa) + 12 > ram.size) return 0;
        unsigned stack = c.r[29] + 24, data = 0, counter = 0;
        if (dma) {
            constexpr uint32_t inc[] = {0x24580001,0xafb80018,0x8fb90018,0x2b2103e9,0x14200005,0x3c04019a};
            constexpr uint32_t test[] = {0x8c680010,0x31090001,0x5520fff3,0x8fa20018};
            if (memcmp(ram.base + pa - 44, inc, sizeof inc) ||
                memcmp(ram.base + pa - 4, test, sizeof test) ||
                !mapped(c, stack, data, 4, true) || !hit(c, stack, data, true) ||
                uint64_t(data) + 4 > ram.size || (data ^ pa) < 1024) return 0;
            memcpy(&counter, ram.base + data, 4);
            if (counter >= 1000) return 0;
            laps = std::min(laps, 1000 - counter);
        } else {
            constexpr uint32_t inc[] = {0x2e010bb9,0x5020000c,0x00001025,0x16330005,0x3c01019a};
            constexpr uint32_t test[] = {0x8e590040,0x33280001,0x5100fff4,0x26100001};
            if (memcmp(ram.base + pa - 40, inc, sizeof inc) ||
                memcmp(ram.base + pa - 4, test, sizeof test) ||
                c.r[16] >= 3000 || c.r[17] == c.r[19]) return 0;
            counter = c.r[16];
            laps = std::min(laps, 3000 - counter);
        }
        if (!laps || (!canBatch(pc - 44, laps * period) &&
                      (!--laps || !canBatch(pc - 44, laps * period)))) return 0;
        for (unsigned d : {0u, 32u, 64u})
            if (!hit(c, pc - d, pa - d, false)) return 0;
        for (unsigned d : {0u, 32u, 64u})
            touch<MipsBus::Fetch>(c, pc - d, pa - d, 4);
        counter += laps;
        if (dma) {
            touch<MipsBus::Write>(c, stack, data, 4);
            memcpy(ram.base + data, &counter, 4);
            c.linked = false;
            c.r[1] = c.r[9] = 1;
            c.r[2] = counter - 1;
            c.r[4] = 0x019a0000;
            c.r[24] = c.r[25] = counter;
            dmaLaps += laps;
        } else {
            c.r[1] = 0x019a0000;
            c.r[8] = 0;
            c.r[16] = counter;
            readyLaps += laps;
        }
        c.r[0] = 0;
        c.faultAddress = addr;
        c.uncached = true;
        c.cop = 0;
        c.refill = false;
        t.pairPc = pc;
        t.pairDest = t.load;
        t.pair = t.store = false;
        t.previousLoad = 0;
        t.cycles += period * laps;
        unsigned n = length * laps;
        v[1] = 31 - (31 - unsigned(v[1]) + n) % (32 - unsigned(v[6]));
        c.retired += n;
        last = pc - 4;
        return n;
    }
   public:
    // Opt-in clients guarantee no events for the run and consume one combined
    // callback at the final PC. All other clients keep per-step callbacks.
    std::function<bool(uint32_t,unsigned)> canBatch;
    // After canBatch approves the full interval, allow all PCs in this 1 KiB page.
    std::function<bool(uint32_t)> batchPage;
    // Opt in to combining runs across stop-free pages. Return safe PClocks
    // from the last callback. No CP0 reads or I/O except the quiet port hooks below.
    std::function<unsigned()> clockBudget;
#ifdef FROND_MIPS_MASK_ROM
    // Immutable 16 KiB ROM at physical 0x1fc00000, stable during run().
    const uint8_t* maskRom{};
#endif
    unsigned batchSize = 1;
    uint64_t batched{};
#ifdef FROND_MIPS_DISPATCH
#if defined(__GNUC__) || defined(__clang__)
    void enableDispatch() { dispatchEnabled = true; }
    void enableFastTiming() { fastTiming = true; }
#endif
    uint64_t dispatchOps{}, dispatchRuns{}, dispatchGroups{}, dispatchFused{}, dispatchReads{}, dispatchWrites{};
    // Only uncached transfers independent of time, IRQs and the flat RAM window.
    // Rejection must leave all state unchanged for the ordinary bus access.
    bool (*quietRead)(MipsBus&, unsigned, unsigned, uint64_t&){};
    bool (*quietMappedRead)(MipsBus&, unsigned, unsigned, uint64_t&){};
    bool (*quietWrite)(MipsBus&, unsigned, unsigned, uint64_t){};
#endif
#ifdef FROND_MIPS_REGION
    uint64_t regionAttempts{}, regionAdmitted{}, regionMid{}, regionBuilds{}, regionRuns{}, regionLinks{}, regionCross{}, regionOps{}, regionInvalidations{};
#endif
    unsigned traceStats[4]{};
    uint64_t traceOps{}, traceLinks{}, traceInvalidations{};
    uint64_t nativeOps{}, nativeLinks{};
    struct Stats {
        uint64_t blocks{}, decoded{}, redirect{}, fetch{}, data{}, other{};
    } stats;
    bool profile = std::getenv("FROND_MIPS_STATS") != nullptr;

    enum class Engine { Exact, Fast };
    explicit MipsRunner(Engine engine) : single(false), fast(engine == Engine::Fast) {}

    explicit MipsRunner(bool reference = false) : single(reference) {
        const char* env = std::getenv("FROND_MIPS_SINGLE_STEP");
        single |= env && !std::strcmp(env, "1");
        env = std::getenv("FROND_MIPS_FAST");
        fast = !single && env && !std::strcmp(env, "1");
        env = std::getenv("FROND_MIPS_LINES");
        lineRuns = !single && env && !std::strcmp(env, "1");
        env = std::getenv("FROND_MIPS_NATIVE");
        if (!single && env && !std::strcmp(env, "1")) native.reset(new MipsNative);
    }

    // The callback advances devices and may stop at any instruction boundary.
    template<class After>
    unsigned run(MipsCpu& c, unsigned limit, After after, uint64_t deadline = UINT64_MAX) {
        unsigned done = 0;
        if (native) native->publish();
        const bool polls = !single && c.bus.costs && clockBudget && canBatch && batchPage;
        const bool pageRuns = !single && canBatch && c.config.core == 4130 && deadline == UINT64_MAX;
        if (pageRuns && lite.empty()) lite.resize(4096, Lite{0,0,0,0,true,false,false});
        Block* block = nullptr;
        unsigned index = 0, branches = 0;
        uint32_t base = 0, firstLine = 0;
        Block* previous = nullptr;
        while (done < limit && c.cp0.power == MipsCpu::Running && c.cost.cycles < deadline) {
            auto before = c.cost.cycles;
            uint32_t pc = c.pc, pa = 0, va = pc & ~1u;
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
            // Try once in this run. Fetch again after checking IRQs and mappings.
            const bool retry = done && retryPc == pc;
            retryPc = 1;
#endif
            unsigned laps = polls ? graphicsPoll(c, limit - done, deadline, pc) : 0;
            if (polls && !laps) laps = nandPoll(c, limit - done, deadline, pc);
            if (laps) {
                done += laps;
                c.jitInstructions += laps;
                batchSize = laps;
                batched += laps - 1;
                bool more = after(pc, MipsCpu::Ok, c.cost.cycles - before);
                batchSize = 1;
                if (!more) break;
                block = nullptr;
                continue;
            }
            bool compact = pc & 1, slot = c.delay;
            unsigned size = compact ? 2 : 4;
            auto& v = c.cp0.reg;
            // Let stepSystem finish a pending slot and sample the IRQ before its target.
            bool irq = (v[12] & 7) == 1 && (v[12] & v[13] & 0xff00);
            bool eligible = !single && !c.trace && !irq && (!compact || (v[16] & (1 << 20)));
#ifdef FROND_MIPS_MASK_ROM
            if ((pc & 0xdfffc000u) == 0x9fc00000u && maskRom && pageRuns && eligible && clockBudget && batchPage &&
                (compact || maskRom[(pc & 0x3ffcu) + 3] >> 2 != 16)) {
                MipsCpu::Fault fault = MipsCpu::Ok;
                if (unsigned n = runRom(c, limit - done, pc, fault)) {
                    batchSize = n;
                    done += n;
                    batched += n - 1;
                    bool more = after(pc, fault, c.cost.cycles - before);
                    batchSize = 1;
                    if (!more) break;
                    block = nullptr;
                    continue;
                }
            }
#endif
            auto ram = pageRuns && eligible && !compact ? c.bus.flatRam() : MipsBus::FlatRam{};
            bool direct = ram.zeroWait && ram.base;
            auto p = !eligible || direct ? nullptr : guard(c, va, pa, size, false, false);
            if (direct ? mappedCode(c, va, pa)
                       : (fast || lineRuns) && p && !compact && canBatch && deadline == UINT64_MAX) {
                MipsCpu::Fault fault = MipsCpu::Ok;
                unsigned n;
                if (direct && clockBudget && batchPage && batchPage(pc & ~1023u)) {
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
                    // Skip block lookup for CP0 instructions that must run alone.
                    // Leave Status, Compare reads and refill handlers to the batcher.
                    bool scalar = retry && dispatchEnabled && quickDispatch(c);
                    if (uint64_t(pa) + 4 <= ram.size) {
                        unsigned bits;
                        memcpy(&bits, ram.base + pa, 4);
                        if (bits >> 26 == 16 && dispatchEnabled && quickDispatch(c)) {
                            unsigned rd = bits >> 11 & 31;
                            scalar = slot || (!(v[12] & 2) && rd != 12 && (rd != 11 || (bits >> 21 & 31)));
                        }
                    }
                    if (scalar) n = 0;
                    else
#endif
                    {
                        batchFault = MipsCpu::Ok;
                        n = runBudget(c, ram, pa, limit - done, pc);
                        fault = batchFault;
                    }
                } else if (direct) n = runPage<true>(c, ram, pa, limit - done, pc);
                else if (fast && c.config.core == 4130) n = runPage<false>(c, ram, pa, limit - done, pc);
                else n = runLine(c, pa, limit - done, pc, fault);
                if (n) {
                    done += n;
                    c.jitInstructions += n;
                    batchSize = n;
                    batched += n - 1;
                    bool more = after(pc, fault, c.cost.cycles - before);
                    batchSize = 1;
                    if (!more) break;
                    block = nullptr;
                    continue;
                }
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
                // A failed memory operation can evict the code translation.
                if (direct && dispatchEnabled && quickDispatch(c) &&
                    mapped(c, va, pa, 4, false) && uint64_t(pa) + 4 <= ram.size) {
                    block = nullptr;
                    unsigned bits;
                    memcpy(&bits, ram.base + pa, 4);
                    c.refill = c.uncached = false;
                    c.cop = 0;
                    c.timed = true;
                    c.faultAddress = int32_t(pc);
                    ++c.cost.cycles;
                    scalarFetch(c, pc, pa);
                    fault = c.finishSystem(c.decodedStep(bits, 4, bits, mips16::Normal));
                    ++done;
                    ++c.jitInstructions;
                    if (!after(pc, fault, c.cost.cycles - before)) break;
                    continue;
                }
#endif
            }
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__))
            if (direct && dispatchEnabled && quickDispatch(c)) {
                block = nullptr;
                ++done;
                auto fault = c.stepSystem();
                if (!after(pc, fault, c.cost.cycles - before)) break;
                continue;
            }
#endif
            if (direct) p = guard(c, va, pa, size, false, false);
            Op* decoded = nullptr;
            bool dataMiss = false;
            if (p) {
                uint32_t bits = p[0] | p[1] << 8;
                if (compact && mips16::pair(bits)) {
                    size = 4;
                    if (slot || (va & 15) == 14) p = nullptr;
                    else p = c.bus.direct(pa, 4);
                }
                if (p && size == 4) bits |= uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
                unsigned line = pa >> ((v[16] & 32) ? 5 : 4);
                if (!block || pa != base || index == 32 || branches >= 4 || line - firstLine >= 5) {
                    firstLine = line;
                    auto& b = blocks[((pa >> 1) ^ (pa >> 11) ^ compact) & 1023];
                    if (previous) previous->successor = unsigned(&b - blocks.data());
                    previous = &b;
#if defined(__GNUC__)
                    __builtin_prefetch(&blocks[b.successor]);
#endif
                    if (b.key != (pa | compact)) {
                        b.key = pa | compact;
                        b.count = b.visits = 0;
                    }
                    if (b.visits < 2) ++b.visits;
                    block = &b;
                    branches = index = 0;
                }
                if (p && block->visits == 2) {
                    auto& op = block->ops[index];
                    if (index >= block->count || op.bits != bits || op.size != size) {
                        auto d = compact ? mips16::decode(bits) : mips16::Decoded{mips16::Normal, bits};
                        op = {bits, d.op, d.kind, size, d.kind != mips16::Invalid && quiet(d.op)};
                        block->count = index + 1;
                    }
                    // Allow both branch outcomes and any outstanding multiply interlock.
                    bool fits = deadline == UINT64_MAX ||
                        (deadline - before >= 8 && c.cost.mdReady <= deadline - 8 &&
                         c.cost.accumulateReady <= deadline - 8);
                    if (fits && op.quiet) {
                        if (dataHit(c, op)) decoded = &op;
                        else dataMiss = true;
                    }
                }
            }
            if (profile) {
                if (decoded) {
                    stats.blocks += index == 0;
                    ++stats.decoded;
                } else if (!p) ++stats.fetch;
                else if (dataMiss) ++stats.data;
                else ++stats.other;
            }
            MipsCpu::Fault f;
            if (!decoded) {
                block = nullptr;
                f = c.stepSystem();
            } else {
                c.refill = c.uncached = false;
                c.cop = 0;
                c.timed = true;
                ++c.cost.cycles;
                c.access(MipsBus::Fetch, va, pa, compact ? 2 : 4);
                if (compact && size == 4) c.access(MipsBus::Fetch, va + 2, pa + 2, 2);
                if (native && !c.bus.costs && !compact && deadline == UINT64_MAX) {
                    Chain<After> chain{{c.r, Chain<After>::boundary, nullptr}, *this, c, after,
                                       done, limit, decoded->bits, 0, before};
                    if (auto entry = chain.lookup(pa)) {
                        chain.prepare();
                        entry(&chain);
                        if (chain.stop) break;
                        block = nullptr;
                        continue;
                    }
                }
                f = c.finishSystem(c.decodedStep(decoded->bits, size, decoded->expanded, decoded->kind));
                ++c.jitInstructions;
                ++index;
                base = pa + size;
                branches += slot;
                if (f || c.pc != pc + size) {
                    if (profile) ++stats.redirect;
                    block = nullptr;
                }
            }
            ++done;
            if (!after(pc, f, c.cost.cycles - before)) break;
        }
        return done;
    }

#if defined(FROND_MIPS_DISPATCH) && defined(FROND_MIPS_DISPATCH_LOOP) && (defined(__GNUC__) || defined(__clang__))
    // Write both bytes in order to a port without changing RAM, or neither on refusal.
    bool (*quietPair)(MipsBus&, unsigned, uint8_t, uint8_t){};
    // A side-effect-free check for halfwords the active quietWrite accepts.
    bool (*canQuietHalfword)(MipsBus&, unsigned){};
    uint64_t dispatchGraphicsOps{};
   private:
    GraphicsLoop graphicsLoop{};
#endif
#if defined(FROND_MIPS_DISPATCH) && (defined(__GNUC__) || defined(__clang__)) && !defined(FROND_MIPS_DYNARMIC_TRACE)
   public:
    uint64_t dispatchRefillOps{};
   private:
#include "mips_dispatch_refill.h"
#endif
};
