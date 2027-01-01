// Shift a bit into an accumulator, compare against the next table word
// and loop through a likely branch. The three frame words stay in locals.
struct ShiftLoop {
    unsigned code[19], distance{}, issue[3];
    unsigned base, bits, pointer, acc, doubled, masked, bit, value, shifted;
    unsigned next, remaining, test, difference, origin;
    int offset;
    unsigned mask;

    [[gnu::noinline]] bool prepare(const uint8_t* head, unsigned gap) {
        distance = 0;
        memcpy(code, head, 68);
        memcpy(code + 17, head + gap - 4, 8);
        auto rs = [&](unsigned i) { return code[i] >> 21 & 31; };
        auto rt = [&](unsigned i) { return code[i] >> 16 & 31; };
        auto rd = [&](unsigned i) { return code[i] >> 11 & 31; };
        base = rs(1);
        bits = rt(0);
        pointer = rt(1);
        acc = rt(2);
        doubled = rd(2);
        masked = rt(3);
        bit = rd(4);
        value = rd(6);
        shifted = rd(7);
        next = rt(8);
        remaining = rt(13);
        test = rd(14);
        difference = rd(16);
        origin = rt(16);
        unsigned seen = 1;
        for (auto r : {base,bits,pointer,acc,doubled,masked,bit,value,shifted,
                       next,remaining,test,difference,origin}) {
            if (seen & (1u << r)) return false;
            seen |= 1u << r;
        }
        offset = int16_t(code[1]);
        if (offset > 32767 - 8) return false;
        mask = uint16_t(code[3]);
        auto imm = [](unsigned op, unsigned x, unsigned y, int n) {
            return op << 26 | x << 21 | y << 16 | uint16_t(n);
        };
        auto alu = [](unsigned x, unsigned y, unsigned z, unsigned op) {
            return x << 21 | y << 16 | z << 11 | op;
        };
        unsigned words[] = {
            imm(35,base,bits,offset+8), imm(35,base,pointer,offset),
            alu(0,acc,doubled,64), imm(12,bits,masked,mask), alu(0,masked,bit,43),
            imm(43,base,doubled,offset+4), alu(doubled,bit,value,33), alu(0,bits,shifted,64),
            imm(9,pointer,next,4), imm(43,base,next,offset), imm(43,base,value,offset+4),
            imm(43,base,shifted,offset+8), imm(35,next,acc,0), imm(9,remaining,remaining,-1),
            alu(value,acc,test,43), imm(4,test,0,int(gap / 4)-17), alu(next,origin,difference,35),
            imm(21,remaining,0,-int(gap / 4)), imm(35,base,acc,offset+4)
        };
        if (memcmp(code, words, sizeof words)) return false;
        // Entry follows the load in the delay slot. Each exit has a fixed
        // issue cost and outgoing dependencies for an eight-byte aligned head.
        TraceCost::Issue cost(acc | (acc << 11), 0);
        for (unsigned i = 0; i < 19; ++i) {
            auto state = cost.advance(DispatchBlock::decode(code[i]), i < 17 ? 4*i : gap-4*(18-i));
            if (i >= 16) issue[i-16] = state | (cost.clocks << 17);
        }
        distance = gap;
        return true;
    }
} shiftLoop{};

static unsigned linesBetween(unsigned first, unsigned last) {
    return (~0u << ((first & 1023) >> 5)) & (~0u >> (31 - ((last & 1023) >> 5)));
}

static void loopFetched(MipsCpu& c, unsigned start, unsigned pa, unsigned last, unsigned mask) {
    auto& fetch = c.cost.recent.instruction[(start >> 10) & 7];
    unsigned physical = pa & ~1023u;
    if (fetch.physical != physical || (mask & ~fetch.mask))
        updateFetch(c, fetch, start, physical, last, mask);
}

public:
uint64_t dispatchLoopOps{};
private:
[[gnu::noinline]] bool dispatchLoop(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa,
                                    DispatchMemory& mem, unsigned room, unsigned& count,
                                    unsigned& clocks, unsigned& last, unsigned& state,
                                    unsigned& pairPc) {
    bool committed = false;
    const bool quick = quickDispatch(c) && !tagless;
again:
    unsigned start = c.pc, gap = committed ? shiftLoop.distance : last - start;
    if (gap < 72 || gap >= 1024 || (start & 7) || room - count < 19 || (last ^ start) >= 1024) return false;
    auto head = ram.base + mem.physical + (start & 1023);
    if (gap == 144 && fast && dispatchStream(c, ram, pa, head, room, count, clocks, last, state, pairPc))
        return true;
    auto& s = shiftLoop;
    // Six instructions precede the shift and two follow its last slot.
    // If a later guard fails, keep the six completed instructions.
    bool resumed = !committed && fast && s.distance && gap == s.distance + 32 && room-count >= 25 &&
                   resumeShift(c, ram, pa, head, count, clocks, state, pairPc);
    if (resumed) {
        start += 24;
        head += 24;
        gap -= 32;
        last = start - 4;
    }
    if (!committed && (gap != s.distance || memcmp(s.code, head, 68) || memcmp(s.code + 17, head + gap - 4, 8))) {
        unsigned first;
        memcpy(&first, head, 4);
        if (first >> 26 == 6 && gap == 92 && fast && !resumed)
            return dispatchGraphics(mem, head, room, count, clocks, last, state, pairPc);
        if (first >> 26 != 35 || !s.prepare(head, gap)) return resumed || committed;
    }
    if (state != (s.issue[2] & 0x1ffff)) return resumed || committed;

    auto& r = c.r;
    unsigned frame = r[s.base] + s.offset, fp;
    if ((frame & 1023) > 1012 || !mapped(c, frame, fp, 4, true) ||
        uint64_t(fp) + 12 > ram.size || (fp ^ pa) < 1024) return resumed || committed;
    unsigned words[3];
    memcpy(words, ram.base + fp, sizeof words);
    unsigned table = words[0] + 4, tp;
    if (!mapped(c, table, tp, 4, false) || tp >= ram.size) return resumed || committed;
    // Stop before crossing a mapping or reading any pending frame write.
    unsigned end = std::min({(room-count)/19, (1024-(tp & 1023))/4, (ram.size-tp)/4});
    if (tp < fp) end = std::min(end, (fp-tp)/4);
    else if (tp-fp < 12) return resumed || committed;
    if (!end) return resumed || committed;

    unsigned current = r[s.acc], remaining = r[s.remaining], stream = words[2];
    unsigned value, limit, i = 0;
    const unsigned tail = start + gap - 4;
    // Separate 1 KiB regions of an 8 KiB way cannot evict each other.
    bool separate = quick && ((frame ^ table) & 0x1c00);
    c.uncached = false;
    for (;;) {
        value = (current << 1) | bool(stream & s.mask);
        memcpy(&limit, ram.base + tp + i*4, 4);
        --remaining;
        if (!separate) {
            touch<MipsBus::Write>(c, frame, fp, 4);
            if ((frame & 15) >= 8) touch<MipsBus::Write>(c, frame+8, fp+8, 4);
            touch<MipsBus::Read>(c, table+i*4, tp+i*4, 4);
        }
        bool taken = value >= limit;
        // Two taken branches restore the same predictor order on each trip.
        if (quick) clocks += unsigned(taken) * (1 + unsigned(remaining != 0)) * (vr4130Timing.taken - 1);
        else if (!i || !taken || !remaining || c.config.branchEntries < 2 || (c.cp0.reg[16] & (1u << 16))) {
            c.pc = start + 60;
            c.predict(taken, tail);
            if (taken) {
                c.pc = tail;
                c.predict(remaining != 0, start);
            }
        }
        if (!taken || !remaining) break;
        if (!separate) touch<MipsBus::Read>(c, frame+4, fp+4, 4);
        if (i+1 == end) break;
        ++i;
        current = value;
        stream <<= 1;
    }

    unsigned exit = value < limit ? 0 : remaining ? 2 : 1;
    unsigned address = table + i*4;
    if (separate) {
        quickTouch<MipsBus::Write>(c, frame, fp, 4);
        if ((frame & 15) >= 8) quickTouch<MipsBus::Write>(c, frame+8, fp+8, 4);
        for (unsigned j = 0; j <= i; j += 4 - (((tp >> 2) + j) & 3))
            quickTouch<MipsBus::Read>(c, table+j*4, tp+j*4, 4);
    }
    words[0] = address;
    words[1] = value;
    words[2] = stream << 1;
    memcpy(ram.base + fp, words, sizeof words);
    r[s.bits] = int32_t(stream);
    r[s.pointer] = int32_t(address-4);
    r[s.doubled] = int32_t(current << 1);
    r[s.masked] = stream & s.mask;
    r[s.bit] = bool(stream & s.mask);
    r[s.value] = int32_t(value);
    r[s.shifted] = int32_t(words[2]);
    r[s.next] = int32_t(address);
    r[s.acc] = int32_t(exit == 2 ? value : limit);
    r[s.remaining] = int32_t(remaining);
    r[s.test] = value < limit;
    r[s.difference] = int32_t(address - r[s.origin]);

    // All fetches are on one page, so distinct lines use distinct sets.
    if (quick) {
        unsigned bits = linesBetween(start, start+64);
        if (i || exit) bits |= linesBetween(tail, tail + 4*(i || exit == 2));
        loopFetched(c, start, pa, tail+4, bits);
    } else {
        unsigned mask = c.cp0.reg[16] & 32 ? 31 : 15;
        auto fetch = [&](unsigned pc) { touch<MipsBus::Fetch>(c, pc, (pa & ~1023u) | (pc & 1023), 4); };
        for (unsigned pc = start; pc <= start+64; pc = (pc | mask)+1) fetch(pc);
        if (i || exit) fetch(tail);
        if ((i || exit == 2) && !((tail+4) & mask)) fetch(tail+4);
    }

    c.linked = false;
    c.branchPc = exit == 2 ? tail : start+60;
    c.target = exit == 2 ? start : exit ? tail : start+68;
    c.pc = exit == 1 ? tail+8 : c.target;
    c.faultAddress = int32_t(exit == 2 ? frame+4 : address);
    last = exit ? tail + (exit == 2 ? 4 : 0) : start+64;
    pairPc = last+4;
    state = s.issue[exit] & 0x1ffff;
    clocks += i * (s.issue[2] >> 17) + (s.issue[exit] >> 17);
    unsigned n = 19*i + 17+exit;
    count += n;
    dispatchLoopOps += n;
    if (quick && !exit && room-count >= 32 &&
        dispatchEmit(c, ram, pa, head, start, frame, fp, count, clocks, state, pairPc, last)) {
        if (!r[s.remaining]) goto reload;
        if (room-count < 19) return true;
        // Frame and output stores cannot change the code on this page.
        committed = true;
        goto again;
    }
    if (!quick || exit != 1) return true;
reload:
    // The annulled slot left no dependencies. Follow the backwards branch
    // and its pointer load only if the whole reload stays on this page.
    if (room-count < 27 || (start & 1023) < 24 || (start & 1023)+gap > 1012 ||
        (frame & 1023) > 1004 || uint64_t(fp)+20 > ram.size || state || s.offset > 32767-16) return true;
    unsigned branch[2];
    memcpy(branch, head+gap+4, 8);
    if (branch[0] != (0x10000000u | uint16_t(-int(gap/4)-8)) ||
        branch[1] != (0x8c000000u | (s.base<<21) | (s.value<<16) | uint16_t(s.offset+16))) return true;
    unsigned src;
    memcpy(&src, ram.base+fp+16, 4);
    quickTouch<MipsBus::Read>(c, frame+16, fp+16, 4);
    loopFetched(c, start, pa, start+gap+8, linesBetween(start+gap+4, start+gap+8));
    r[s.value] = int32_t(src);
    c.pc = c.target = start-24;
    c.branchPc = start+gap+4;
    c.faultAddress = int32_t(frame+16);
    last = c.branchPc+4;
    pairPc = last+4;
    state = s.value | (s.value<<11);
    clocks += 1+vr4130Timing.taken;
    count += 2;
    if (!resumeShift(c, ram, pa, head-24, count, clocks, state, pairPc)) return true;
    last = start - 4;
    committed = true;
    goto again;
}

// After a two-byte copy returns, repeat the caller, import stub and copy
// while the source is uncached RAM and both output bytes go to a quiet port.
[[gnu::noinline]] void repeatPort(DispatchMemory& mem, unsigned start, unsigned room,
                                   unsigned& count, unsigned& clocks, unsigned state,
                                   unsigned pairPc, unsigned last) {
    auto& c = mem.c;
    auto& r = c.r;
    unsigned pc = c.pc, body = last - 636, dest = r[17];
    if (!quietPair || (dest >> 29) != 5 || r[17] != uint64_t(int32_t(dest)) ||
        c.delay || c.branchPc != last-4 || c.target != pc || r[31] != uint64_t(int32_t(pc)) ||
        c.uncached || pairPc != last+4 || (body & 31) || (body & 1023) > 384 ||
        (pc & 7) != 4 || (pc & 1023) < 12 || (pc & 1023) > 1012 ||
        !c.kernel() || (c.cp0.reg[12] & 4) || room-count < 36 || state || !quietWrite ||
        (body ^ start) >= 1024 || !batchPage(pc & ~1023u)) return;
    auto ram = mem.ram;
    auto get = [&](unsigned va, unsigned& addr) {
        return mapped(c, va, addr, 4, false) && uint64_t(addr & ~1023u)+1024 <= ram.size;
    };
    auto word = [&](unsigned addr) {
        unsigned v;
        memcpy(&v, ram.base+addr, 4);
        return v;
    };
    unsigned cp, tp, ip, bp;
    // A source load can evict the code translation before the next call.
    if (!get(pc, cp) || !get(body, bp) || bp != mem.physical + (body & 1023)) return;
    // ADDIU, BNEL back to ADDU, JAL with the byte count in its slot.
    unsigned call = word(cp-8);
    if (word(cp) != 0x26100002 || word(cp+4) != 0x5612fffb || word(cp+8) != 0x02202025 ||
        word(cp-12) != 0x02702821 || call >> 26 != 3 || word(cp-4) != 0x24060002) return;
    unsigned thunk = (pc & 0xf0000000) | ((call & 0x3ffffff) << 2);
    if ((thunk & 7) || (thunk & 1023) > 1008 || !batchPage(thunk & ~1023u) || !get(thunk, tp)) return;
    unsigned hi = word(tp), lo = word(tp+4);
    if (hi >> 16 != 0x3c08 || lo >> 16 != 0x8d08 || word(tp+8) != 0x01000008 || word(tp+12)) return;
    unsigned imported = (hi << 16) + int16_t(lo);
    if (!get(imported, ip) || word(ip) != body) return;

    // Check the forward short-copy path, including both delay slots and JR.
    static constexpr unsigned head[] = {
        0x00801025,0x00a4082b,0x10200005,0,0x00a64021,0x0088082b,0x142000eb,0,0x2cc80004,0x1408008c,0};
    static constexpr unsigned tail[] = {
        0x00865021,0x10060006,0,0x80a80000,0x24840001,0xa088ffff,0x148afffc,0x24a50001,0x03e00008,0};
    auto ptr = ram.base + mem.physical + (body & 1023);
    if (memcmp(ptr, head, sizeof head) || memcmp(ptr+600, tail, sizeof tail)) return;
    // The return NOP restores the same dependency state on every lap.
    static const unsigned cost = [] {
        TraceCost::Issue issue(0, 0);
        auto add = [&](unsigned op, unsigned at) { issue.advance(DispatchBlock::decode(op), at); };
        add(0x26100002,12); add(0x5612fffb,16); add(0x02202025,20);
        add(0x02702821,0); add(0x0c000000,4); add(0x24060002,8);
        add(0x3c080000,0); add(0x8d080000,4); add(0x01000008,8); add(0,12);
        for (unsigned i = 0; i < 26; ++i) {
            unsigned j = i < 11 ? i : i < 19 ? i-11 : i-16;
            add(i < 11 ? head[j] : tail[j], j*4 + (i < 11 ? 0 : 600));
        }
        return issue.clocks + 6*(vr4130Timing.taken-1);
    }();
    while (room-count >= 36) {
        unsigned n = r[16]+2, src = r[19]+n;
        unsigned ix = src >> 10 & 63;
        auto& line = c.soft[ix];
        if (uint64_t(int32_t(n)) == r[18] || src >= 0x7ffffffdu || (src & 1023) == 1023 ||
            !(c.softPresent >> ix & 1) || line.page != src >> 10 || line.asid != uint8_t(c.cp0.reg[10]) ||
            !line.valid || !line.uncached || uint64_t(line.frame)+1024 > ram.size) return;
        auto bytes = ram.base + (line.frame | (src & 1023));
        uint8_t a = bytes[0], b = bytes[1];
        if (!quietPair(c.bus, dest & 0x1fffffffu, a, b)) return;
        loopFetched(c, pc, cp, pc+8, linesBetween(pc-12, pc+8));
        loopFetched(c, thunk, tp, thunk+12, linesBetween(thunk, thunk+12));
        loopFetched(c, body, mem.physical, last, linesBetween(body, body+40) | linesBetween(body+600, last));
        quickTouch<MipsBus::Read>(c, imported, ip, 4);
        if (auto x = c.bus.costs) {
            unsigned port = dest & 0x1fffffffu, from = line.frame | (src & 1023);
            clocks += x->redirect(pc-8, thunk) + x->redirect(thunk+8, body) + x->redirect(last-4, pc);
            c.cost.cycles += x->read(from, 1) + x->read(from+1, 1) + x->write(port, 1) + x->write(port+1, 1);
        }
        r[8] = int8_t(b);
        dispatchWrites += 2;
        r[16] = int32_t(n);
        r[1] = 0;
        r[2] = r[17];
        r[4] = r[17]+2;
        r[5] = src+2;
        r[6] = 2;
        r[10] = r[4];
        c.faultAddress = int32_t(dest+1);
        c.linked = false;
        count += 36;
        // Both aligned forward zero tests in the copy fall through.
        clocks += cost - (c.bus.costs ? 2 : 0);
    }
}
