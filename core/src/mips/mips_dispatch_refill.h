// Save two registers, walk a two-level page table and load an EntryLo pair.
// The three branches must fall through to TLBWR and ERET.
struct DispatchRefill {
    static constexpr unsigned length = 29;
    // Up to five instruction lines, ten data accesses and 29 issue costs.
    static unsigned most(const MipsBus::Costs* x) {
        return x ? 100 + 5 * (x->fetchLine + 14) + 10 * (x->dataLine + x->writeback) : length * 6;
    }
    unsigned codeWords[length], tmp{}, bad, flags;
    unsigned save, directory, mask, offset;
    unsigned shift[3], index[3], clocks[2];

    [[gnu::noinline]] bool prepare(const uint8_t* code) {
        tmp = 0;
        memcpy(codeWords, code, sizeof codeWords);
        const auto words = codeWords + 1;
        auto rs = [&](unsigned i) { return words[i] >> 21 & 31; };
        auto rt = [&](unsigned i) { return words[i] >> 16 & 31; };
        auto imm = [&](unsigned i) { return unsigned(int16_t(words[i])); };
        auto field = [&](unsigned i) { return words[i] >> 6 & 31; };
        unsigned t = rt(0);
        flags = rt(1);
        bad = rs(3);
        if (!t || !flags || !bad || t == flags || t == bad || flags == bad) return false;
        save = imm(0);
        directory = imm(5);
        mask = imm(15);
        offset = imm(17);
        shift[0] = field(2);
        shift[1] = field(6);
        shift[2] = field(10);
        index[0] = uint16_t(words[4]);
        index[1] = uint16_t(words[7]);
        index[2] = uint16_t(words[11]);
        // The saved pair shares a line. All mapped reads are on that page
        // and disjoint from both writes.
        if (save >> 30 != 3 || (save & 7) || ((directory | mask | offset |
            index[0] | index[1] | index[2]) & 3) || offset > 32763 ||
            directory < save + 8 || mask < save + 8 || (directory + index[0]) < directory ||
            ((directory + index[0]) ^ save) >= 1024 || (mask ^ save) >= 1024 ||
            (save & 1023) == 1016) return false;

        auto i = [](unsigned op, unsigned x, unsigned y, unsigned n) {
            return op << 26 | x << 21 | y << 16 | uint16_t(n);
        };
        auto r = [](unsigned x, unsigned y, unsigned z, unsigned op) {
            return x << 21 | y << 16 | z << 11 | op;
        };
        unsigned expected[] = {
            i(16,0,bad,8 << 11),
            i(43,0,t,save), i(43,0,flags,save+4), r(0,bad,t,shift[0]*64+2),
            i(1,bad,0,imm(3)), i(12,t,t,index[0]),
            i(35,t,t,directory), r(0,bad,flags,shift[1]*64+2), i(12,flags,flags,index[1]),
            r(t,flags,t,33), i(35,t,t,0), r(0,bad,bad,shift[2]*64+2), i(12,bad,bad,index[2]),
            i(1,t,1,imm(12)), r(bad,t,bad,33),
            i(35,t,flags,0), i(35,0,t,mask), r(flags,t,flags,36),
            i(35,bad,t,offset), i(4,0,flags,imm(18)), i(35,bad,bad,offset+4),
            i(16,4,t,2 << 11), i(16,4,bad,3 << 11),
            i(35,0,t,save), i(35,0,flags,save+4),
            0x42000006, 0, 0, 0x42000018
        };
        static_assert(sizeof expected == sizeof codeWords);
        if (memcmp(codeWords, expected, sizeof codeWords)) return false;
        tmp = t;
        // MFC0 cannot pair. Only a pending load of the first saved
        // register can still delay the first store by one clock.
        for (unsigned alignment = 0; alignment < 2; ++alignment) {
            unsigned pc = alignment * 4;
            TraceCost::Issue issue(0, pc);
            for (unsigned op : codeWords) {
                auto a = DispatchBlock::decode(op);
                if (op >> 26 == 16) {
                    a.inputs = (op >> 21 & 31) == 4 ? 1u << a.dest : 0;
                    a.bytes = op == codeWords[0] ? 4 : 0;
                }
                issue.advance(a, pc);
                pc += 4;
            }
            clocks[alignment] = issue.clocks;
        }
        return true;
    }
} refillWalk{};

[[gnu::noinline]] bool dispatchRefill(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa, unsigned& last) {
    unsigned pc = c.pc;
    auto& v = c.cp0.reg;
    auto& s = refillWalk;
    if (c.delay || pc >> 29 != 4 || !quickDispatch(c) || (pa & 1023) > 1024 - sizeof s.codeWords ||
        v[1] > 31 || v[6] > v[1] || (v[18] & 3) ||
        uint64_t(pa & ~1023u) + 1024 > ram.size) return false;
    auto word = [&](unsigned addr) {
        unsigned value;
        memcpy(&value, ram.base + addr, 4);
        return value;
    };
    if (!s.tmp || memcmp(s.codeWords, ram.base + pa, sizeof s.codeWords)) {
        if ((word(pa) & 0xffe0ffff) != 0x40004000 || !s.prepare(ram.base + pa)) return false;
    }
    unsigned bad = v[8];
    if (int32_t(bad) < 0) return false;
    auto index = [&](unsigned j) { return (bad >> s.shift[j]) & s.index[j]; };

    // A KX change can leave a soft hit that differs from a fresh probe.
    // This is the only mapped page before TLBWR. Keep misses speculative.
    unsigned i = s.save >> 10 & 63;
    auto mapping = c.soft[i];
    if (!(c.softPresent >> i & 1) || mapping.page != s.save >> 10 ||
        mapping.asid != uint8_t(v[10])) {
        int slot = c.probe(s.save);
        if (slot < 0) return false;
        mapping = c.translation(s.save, c.cp0.tlb[slot]);
    }
    unsigned frame = mapping.frame;
    if (!mapping.valid || !mapping.dirty || uint64_t(frame) + 1024 > ram.size ||
        (pa ^ frame) < 1024) return false;
    auto mappedWord = [&](unsigned va) { return frame | (va & 1023); };
    auto direct = [&](unsigned va, unsigned bytes) {
        unsigned addr = va & 0x1fffffff;
        return (va >> 29) == 4 && !(va & 3) && addr + bytes <= ram.size && addr + bytes <= 0x20000000 &&
               (addr ^ frame) >= 1024;
    };
    unsigned directory = s.directory + index(0);
    unsigned table = word(mappedWord(directory)) + index(1);
    if (!direct(table, 4)) return false;
    unsigned row = word(table & 0x1fffffff);
    if (!direct(row, 4)) return false;
    unsigned flags = word(row & 0x1fffffff) & word(mappedWord(s.mask));
    unsigned pair = row + index(2) + s.offset;
    if (!flags || !direct(pair, 8) || ((pair + 4) & 0x1ffffc00) == frame) return false;
    auto& r = c.r;
    unsigned saved[] = {unsigned(r[s.tmp]), unsigned(r[s.flags])};
    memcpy(ram.base + mappedWord(s.save), saved, sizeof saved);
    r[0] = 0;
    r[s.tmp] = int32_t(word(pair & 0x1fffffff));
    r[s.bad] = int32_t(word((pair & 0x1fffffff) + 4));
    c.linked = c.refill = c.uncached = c.timed = false;
    c.cop = 0;
    last = pc + 112;
    c.faultAddress = int32_t(last);
    c.branchPc = pc + 76;
    c.target = pc + 84;

    bool cached = !mapping.uncached;
    // The directory, mask and both saved words use this mapping.
    if (auto x = cached ? nullptr : c.bus.costs) {
        for (unsigned va : {s.save, s.save + 4})
            c.cost.cycles += x->write(mappedWord(va), 4);
        for (unsigned va : {directory, s.mask, s.save, s.save + 4})
            c.cost.cycles += x->read(mappedWord(va), 4);
    }
    if (cached) {
        quickTouch<MipsBus::Write>(c, s.save, mappedWord(s.save), 4);
        quickTouch<MipsBus::Read>(c, directory, mappedWord(directory), 4);
    }
    quickTouch<MipsBus::Read>(c, table, table & 0x1fffffff, 4);
    quickTouch<MipsBus::Read>(c, row, row & 0x1fffffff, 4);
    if (cached) quickTouch<MipsBus::Read>(c, s.mask, mappedWord(s.mask), 4);
    quickTouch<MipsBus::Read>(c, pair, pair & 0x1fffffff, 4);
    if ((pair & 15) == 12) quickTouch<MipsBus::Read>(c, pair + 4, (pair & 0x1fffffff) + 4, 4);
    if (cached) quickTouch<MipsBus::Read>(c, s.save, mappedWord(s.save), 4);
    auto& t = c.cost;
    auto& fetch = t.recent.instruction[(pc >> 10) & 7];
    unsigned lines = (~0u << ((pc & 1023) >> 5)) & (~0u >> (31 - ((last & 1023) >> 5)));
    if (fetch.physical != (pa & ~1023u) || (lines & ~fetch.mask))
        updateFetch(c, fetch, pc, pa & ~1023u, last, lines);
    t.cycles += s.clocks[(pc >> 2) & 1] + (t.load == s.tmp);
    t.pairPc = last + 4;
    t.word = {};
    t.load = t.pairDest = t.previousLoad = 0;
    t.store = t.pair = false;

    unsigned next = last + 4;
    c.control(s.codeWords[21], next);
    c.control(s.codeWords[22], next);
    r[s.tmp] = int32_t(saved[0]);
    r[s.flags] = int32_t(saved[1]);
    // The 25 instructions before TLBWR have already advanced Random.
    v[1] = 31 - (31 - unsigned(v[1]) + 25) % (32 - unsigned(v[6]));
    c.control(s.codeWords[25], next);
    c.control(s.codeWords[28], next);
    v[1] = 31 - (31 - unsigned(v[1]) + 4) % (32 - unsigned(v[6]));
    c.pc = next;
    c.retired += DispatchRefill::length;
    dispatchOps += DispatchRefill::length;
    dispatchRefillOps += DispatchRefill::length;
    ++dispatchRuns;
    return true;
}
