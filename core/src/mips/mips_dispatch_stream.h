// Extract an index from two bytes and copy a byte from a table or a
// literal stream. The frame holds the output index and both input cursors.
struct StreamLoop {
    unsigned code[37], issue[2];
    unsigned base, input, output, table, mask, counter, limit, step;
    unsigned index, pos, byte, addr, high, low, upper, bits, shift, source;
    int offset;
    bool ready{};

    [[gnu::noinline]] bool prepare(const uint8_t* head) {
        ready = false;
        memcpy(code, head, sizeof code);
        auto rs = [&](unsigned i) { return code[i] >> 21 & 31; };
        auto rt = [&](unsigned i) { return code[i] >> 16 & 31; };
        auto rd = [&](unsigned i) { return code[i] >> 11 & 31; };
        base = rs(0);
        pos = rt(0);
        byte = rd(1);
        input = rs(2);
        addr = rd(2);
        high = rt(3);
        source = rd(4);
        low = rt(5);
        upper = rd(6);
        shift = rt(7);
        bits = rd(8);
        mask = rt(10);
        index = rd(10);
        table = rs(12);
        output = rs(16);
        counter = rs(33);
        step = rt(34);
        limit = rt(35);
        unsigned seen = 1;
        for (auto r : {base,input,output,table,mask,counter,limit,step,index,pos,
                       byte,addr,high,low,upper,bits,shift,source}) {
            if (seen & (1u << r)) return false;
            seen |= 1u << r;
        }
        offset = int16_t(code[14]);
        if (offset > 32767 - 8) return false;
        auto imm = [](unsigned op, unsigned x, unsigned y, int n) {
            return op << 26 | x << 21 | y << 16 | uint16_t(n);
        };
        auto alu = [](unsigned x, unsigned y, unsigned z, unsigned op) {
            return x << 21 | y << 16 | z << 11 | op;
        };
        unsigned words[] = {
            imm(35,base,pos,offset+4), alu(0,pos,byte,3*64+3), alu(input,byte,addr,33),
            imm(36,addr,high,1), alu(input,byte,source,33), imm(36,source,low,0),
            alu(0,high,upper,8*64), imm(12,pos,shift,7), alu(low,upper,bits,37),
            alu(shift,bits,source,7), alu(source,mask,index,36), imm(5,index,mask,13),
            alu(table,index,source,33),
            // Literal.
            imm(35,base,byte,offset+8), imm(35,base,high,offset), imm(36,byte,addr,0),
            alu(output,high,low,33), imm(40,low,addr,0), imm(35,base,bits,offset+8),
            imm(35,base,upper,offset), imm(9,bits,shift,1), imm(9,upper,pos,1),
            imm(43,base,pos,offset), imm(4,0,0,8), imm(43,base,shift,offset+8),
            // Table lookup.
            imm(35,base,high,offset), imm(36,source,byte,0), alu(output,high,addr,33),
            imm(40,addr,byte,0), imm(35,base,low,offset), imm(9,low,upper,1),
            imm(43,base,upper,offset),
            imm(35,base,pos,offset+4), imm(9,counter,counter,1), alu(pos,step,bits,33),
            imm(5,counter,limit,-36), imm(43,base,bits,offset+4)
        };
        if (memcmp(code, words, sizeof words)) return false;
        for (unsigned literal : {0u,1u}) {
            TraceCost::Issue cost(1024 | bits << 11, 0);
            for (unsigned i = 0; i < 37; ++i) {
                if (i >= 13 && i < 32 && (i < 25) != literal) continue;
                issue[literal] = cost.advance(DispatchBlock::decode(code[i]), i*4);
            }
            issue[literal] |= cost.clocks << 17;
        }
        ready = true;
        return true;
    }
} streamLoop{};

public:
uint64_t dispatchStreamOps{};
private:
[[gnu::noinline]] bool dispatchStream(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa,
                                      const uint8_t* head, unsigned room, unsigned& count,
                                      unsigned& clocks, unsigned& last, unsigned& state,
                                      unsigned& pairPc) {
    auto& s = streamLoop;
    const unsigned start = c.pc;
    if (room-count < 30 || (start & 1023) + sizeof s.code >= 1024) return false;
    if ((!s.ready || memcmp(head, s.code, sizeof s.code)) && !s.prepare(head)) return false;
    if (state != (s.issue[0] & 0x1ffff)) return false;

    auto& r = c.r;
    unsigned frame = r[s.base] + s.offset, fp;
    if ((frame & 1023) > 1012 || !mapped(c, frame, fp, 4, true) ||
        uint64_t(fp & ~1023u) + 1024 > ram.size || (fp ^ pa) < 1024) return false;
    unsigned words[3];
    memcpy(words, ram.base + fp, sizeof words);
    auto& [out, pos, cursor] = words;
    unsigned before = count, paths = 0;
    do {
        unsigned input = r[s.input] + (int32_t(pos) >> 3), ip;
        unsigned output = r[s.output] + out, op;
        if ((input & 1023) == 1023 || !mapped(c, input, ip, 1, false) ||
            uint64_t(ip & ~1023u) + 1024 > ram.size || !mapped(c, output, op, 1, true) ||
            uint64_t(op & ~1023u) + 1024 > ram.size || (op ^ pa) < 1024 || op-fp < 12) break;
        unsigned bits = ram.base[ip] | unsigned(ram.base[ip+1]) << 8;
        unsigned index = (bits >> (pos & 7)) & r[s.mask];
        bool literal = index == r[s.mask];
        unsigned entry = r[s.table] + index;
        unsigned src = literal ? cursor : entry, sp;
        if (!mapped(c, src, sp, 1, false) || uint64_t(sp & ~1023u) + 1024 > ram.size) break;

        c.uncached = false;
        touch<MipsBus::Read>(c, frame+4, fp+4, 4);
        touch<MipsBus::Read>(c, input+1, ip+1, 1);
        if ((input & 15) == 15) touch<MipsBus::Read>(c, input, ip, 1);
        c.pc = start + 44;
        c.predict(!literal, start + 100);
        if (literal) touch<MipsBus::Read>(c, frame+8, fp+8, 4);
        touch<MipsBus::Read>(c, frame, fp, 4);
        touch<MipsBus::Read>(c, src, sp, 1);
        touch<MipsBus::Write>(c, output, op, 1);
        unsigned value = ram.base[sp];
        ram.base[op] = value;
        if (literal) {
            touch<MipsBus::Read>(c, frame+8, fp+8, 4);
            c.pc = start + 92;
            c.predict(true, start + 128);
            r[s.byte] = int32_t(cursor);
            r[s.addr] = value;
            r[s.low] = int32_t(output);
            r[s.upper] = int32_t(out);
            r[s.shift] = int32_t(++cursor);
        } else {
            r[s.byte] = value;
            r[s.addr] = int32_t(output);
            r[s.low] = int32_t(out);
            r[s.upper] = int32_t(out+1);
            r[s.shift] = pos & 7;
        }
        touch<MipsBus::Write>(c, frame, fp, 4);
        if (literal) touch<MipsBus::Write>(c, frame+8, fp+8, 4);
        touch<MipsBus::Write>(c, frame+4, fp+4, 4);
        r[s.index] = index;
        r[s.high] = int32_t(out++);
        r[s.source] = int32_t(entry);
        r[s.pos] = int32_t(pos);
        pos += r[s.step];
        r[s.bits] = int32_t(pos);
        r[s.counter] = int32_t(r[s.counter]+1);
        // Make frame writes visible to aliased input bytes on the next trip.
        memcpy(ram.base + fp, words, sizeof words);
        c.pc = start + 140;
        bool again = r[s.counter] != r[s.limit];
        c.predict(again, start);
        c.pc = again ? start : start + 148;
        paths |= 1u << literal;
        clocks += s.issue[literal] >> 17;
        count += literal ? 30 : 25;
    } while (c.pc == start && room-count >= 30);
    if (!paths) return false;

    unsigned mask = c.cp0.reg[16] & 32 ? 31 : 15;
    auto fetch = [&](unsigned first, unsigned end) {
        for (unsigned pc = start+first; pc < start+end; pc = (pc | mask)+1)
            touch<MipsBus::Fetch>(c, pc, (pa & ~1023u) | (pc & 1023), 4);
    };
    fetch(0,52);
    if (paths & 2) fetch(52,100);
    fetch(paths & 1 ? 100 : 128,148);
    c.linked = false;
    c.branchPc = start + 140;
    c.target = c.pc;
    c.faultAddress = int32_t(frame+4);
    last = start + 144;
    pairPc = last+4;
    dispatchStreamOps += count-before;
    return true;
}

// A backwards jump may load the next input pointer in its slot, then
// fetch a fresh byte and fall straight into the shift loop.
struct ShiftInput {
    unsigned code[6], issue, width;
    unsigned shape[19];
    bool ready{};

    [[gnu::noinline]] bool prepare(const uint8_t* head, const ShiftLoop& s) {
        memcpy(code, head, sizeof code);
        width = code[0] >> 21 & 31;
        if (s.offset > 32767-16) return false;
        auto imm = [](unsigned op, unsigned x, unsigned y, int n) {
            return op << 26 | x << 21 | y << 16 | uint16_t(n);
        };
        unsigned words[] = {
            width << 21 | s.remaining << 11 | 37,
            imm(36,s.value,s.bit,0), imm(9,s.value,s.shifted,1),
            imm(43,s.base,s.shifted,s.offset+16), imm(43,s.base,s.bit,s.offset+8),
            imm(35,s.base,s.acc,s.offset+4)
        };
        if (memcmp(code, words, sizeof words)) return false;
        TraceCost::Issue cost(s.value | s.value << 11, 0);
        for (unsigned i = 0; i < 6; ++i)
            issue = cost.advance(DispatchBlock::decode(code[i]), i*4);
        issue |= cost.clocks << 17;
        return true;
    }
} shiftInput{};

[[gnu::noinline]] bool resumeShift(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa,
                                   const uint8_t* head, unsigned& count,
                                   unsigned& clocks, unsigned& state, unsigned& pairPc) {
    auto& s = shiftLoop;
    if (state != (s.value | s.value << 11)) return false;
    auto& a = shiftInput;
    if (!a.ready || memcmp(a.code, head, sizeof a.code) || memcmp(a.shape, s.code, sizeof a.shape)) {
        a.ready = a.prepare(head, s);
        if (!a.ready) return false;
        memcpy(a.shape, s.code, sizeof a.shape);
    }
    auto& r = c.r;
    unsigned src = r[s.value], sp, frame = r[s.base]+s.offset, fp;
    if ((frame & 1023) > 1004 || !mapped(c, frame, fp, 4, true) ||
        (fp ^ pa) < 1024 || uint64_t(fp & ~1023u) + 1024 > ram.size ||
        !mapped(c, src, sp, 1, false) || uint64_t(sp & ~1023u) + 1024 > ram.size) return false;

    c.uncached = false;
    r[s.remaining] = r[a.width];
    unsigned value = ram.base[sp], next = src+1, acc;
    r[s.bit] = value;
    r[s.shifted] = int32_t(next);
    memcpy(ram.base + fp + 16, &next, 4);
    memcpy(ram.base + fp + 8, &value, 4);
    memcpy(&acc, ram.base + fp + 4, 4);
    r[s.acc] = int32_t(acc);
    if (quickDispatch(c) && !tagless) {
        quickTouch<MipsBus::Read>(c, src, sp, 1);
        quickTouch<MipsBus::Write>(c, frame+16, fp+16, 4);
        quickTouch<MipsBus::Write>(c, frame+8, fp+8, 4);
        quickTouch<MipsBus::Read>(c, frame+4, fp+4, 4);
        loopFetched(c, c.pc, pa, c.pc+20, linesBetween(c.pc, c.pc+20));
    } else {
        touch<MipsBus::Read>(c, src, sp, 1);
        touch<MipsBus::Write>(c, frame+16, fp+16, 4);
        touch<MipsBus::Write>(c, frame+8, fp+8, 4);
        touch<MipsBus::Read>(c, frame+4, fp+4, 4);
        unsigned mask = c.cp0.reg[16] & 32 ? 31 : 15;
        for (unsigned pc = c.pc; pc < c.pc+24; pc = (pc | mask)+1)
            touch<MipsBus::Fetch>(c, pc, (pa & ~1023u) | (pc & 1023), 4);
    }
    c.linked = false;
    c.pc += 24;
    c.faultAddress = int32_t(frame+4);
    state = a.issue & 0x1ffff;
    pairPc = c.pc;
    clocks += a.issue >> 17;
    count += 6;
    dispatchStreamOps += 6;
    return true;
}

// Table symbols use two byte stores. Leave literal expansion and the
// final output-length branch to ordinary dispatch.
struct ShiftOutput {
    unsigned code[30], shape[19], issue, annul, symbol, size, origin, reset;
    int delta, lookup, high, low;
    bool ready{};

    [[gnu::noinline]] bool prepare(const uint8_t* head, const ShiftLoop& s) {
        unsigned g = s.distance;
        memcpy(shape, s.code, sizeof shape);
        memcpy(code, head+68, 60);
        memcpy(code+15, head+g-68, 60);
        auto i = [](unsigned op, unsigned x, unsigned y, int n) {
            return op << 26 | x << 21 | y << 16 | uint16_t(n);
        };
        auto a = [](unsigned x, unsigned y, unsigned z, unsigned op) {
            return x << 21 | y << 16 | z << 11 | op;
        };
        symbol = code[10] >> 16 & 31;
        size = code[29] >> 21 & 31;
        origin = code[28] >> 16 & 31;
        reset = code[27] >> 16 & 31;
        unsigned seen = 1;
        for (auto x : {s.base,s.bits,s.pointer,s.acc,s.doubled,s.masked,s.bit,s.value,s.shifted,s.next,
                       s.remaining,s.test,s.difference,s.origin,symbol,size,origin,reset}) {
            if (seen & (1u << x)) return false;
            seen |= 1u << x;
        }
        if (s.offset > 32767-16) return false;
        delta = int16_t(code[0]);
        lookup = int16_t(code[10]);
        high = uint16_t(code[9]);
        low = int16_t(code[11]);
        auto d = s.difference;
        unsigned w[] = {
            i(9,d,d,delta),a(0,d,d,131),a(0,d,s.bit,128),a(0,s.value,s.masked,64),
            a(s.origin,s.bit,s.value,33),i(35,s.value,s.bits,4),a(s.origin,s.masked,s.doubled,33),
            a(0,s.bits,s.acc,64),a(s.doubled,s.acc,s.next,33),i(15,0,s.test,high),
            i(37,s.next,symbol,lookup),i(35,s.test,s.pointer,low),i(35,s.base,s.masked,s.offset+16),
            i(5,s.pointer,symbol,(g-68-124)/4),i(9,s.masked,s.bit,1),
            i(35,s.base,s.bit,s.offset+12),a(symbol,0,s.value,37),i(40,s.bit,s.value,0),
            i(35,s.base,s.bits,s.offset+12),a(0,symbol,s.acc,515),i(9,s.bits,s.shifted,1),
            i(43,s.base,s.shifted,s.offset+12),i(40,s.shifted,s.acc,0),i(35,s.base,s.doubled,s.offset+12),
            i(43,s.base,0,s.offset+4),i(9,s.doubled,s.next,1),i(43,s.base,s.next,s.offset+12),
            i(43,s.base,reset,s.offset),a(s.next,origin,s.pointer,35),i(20,size,s.pointer,8)
        };
        if (memcmp(w, code, sizeof w)) return false;
        TraceCost::Issue cost(s.issue[0] & 0x1ffff, 68);
        for (unsigned j = 0; j < 32; ++j) {
            unsigned pc = j < 15 ? 68+4*j : j < 30 ? g-68+4*(j-15) : g-4+4*(j-30);
            issue = cost.advance(DispatchBlock::decode(j < 30 ? code[j] : s.code[j-13]), pc);
            if (j == 30) annul = issue | (cost.clocks << 17);
        }
        issue |= cost.clocks << 17;
        return true;
    }
} shiftOutput{};

[[gnu::noinline]] bool dispatchEmit(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa, const uint8_t* head,
                                   unsigned start, unsigned frame, unsigned fp, unsigned& count,
                                   unsigned& clocks, unsigned& state, unsigned& pairPc, unsigned& last) {
    auto& s = shiftLoop;
    auto& e = shiftOutput;
    auto& r = c.r;
    unsigned g = s.distance;
    const bool more = r[s.remaining] != 0;
    if (g < 196 || (frame & 1023) > 1004 || uint64_t(fp)+20 > ram.size) return false;
    if (!e.ready || memcmp(e.shape, s.code, sizeof e.shape) ||
        memcmp(head+68, e.code, 60) || memcmp(head+g-68, e.code+15, 60)) {
        e.ready = e.prepare(head, s);
        if (!e.ready) return false;
    }
    auto guard = [&](unsigned va, unsigned& addr, unsigned n, bool store = false) {
        return mapped(c, va, addr, n, store) && uint64_t(addr & ~1023u)+1024 <= ram.size;
    };
    int d = int32_t(r[s.difference]+e.delta) >> 2;
    unsigned table = r[s.origin]+(unsigned(d)<<2)+4, tp;
    if (!guard(table, tp, 4)) return false;
    unsigned v;
    memcpy(&v, ram.base+tp, 4);
    unsigned input = r[s.origin]+(r[s.value]<<1)+(v<<1)+e.lookup, ip;
    unsigned hi = unsigned(e.high)<<16, lit = hi+e.low, lp;
    if (!guard(input, ip, 2) || !guard(lit, lp, 4)) return false;
    uint16_t symbol;
    unsigned literal;
    memcpy(&symbol, ram.base+ip, 2);
    memcpy(&literal, ram.base+lp, 4);
    if (symbol == literal) return false;
    unsigned output, src, op;
    memcpy(&output, ram.base+fp+12, 4);
    memcpy(&src, ram.base+fp+16, 4);
    int32_t diff = output+2-r[e.origin];
    // Both bytes need a writable mapping disjoint from code and all five frame words.
    if (r[e.size] == uint64_t(diff) || (output & 1023) == 1023 || !guard(output, op, 1, true) ||
        (op ^ pa) < 1024 || op+1-fp < 21) return false;

    quickTouch<MipsBus::Read>(c, table, tp, 4);
    quickTouch<MipsBus::Read>(c, input, ip, 2);
    quickTouch<MipsBus::Read>(c, lit, lp, 4);
    quickTouch<MipsBus::Read>(c, frame+16, fp+16, 4);
    quickTouch<MipsBus::Read>(c, frame+12, fp+12, 4);
    quickTouch<MipsBus::Write>(c, output, op, 1);
    quickTouch<MipsBus::Write>(c, frame+12, fp+12, 4);
    quickTouch<MipsBus::Write>(c, output+1, op+1, 1);
    quickTouch<MipsBus::Read>(c, frame+12, fp+12, 4);
    quickTouch<MipsBus::Write>(c, frame+4, fp+4, 4);
    quickTouch<MipsBus::Write>(c, frame+12, fp+12, 4);
    quickTouch<MipsBus::Write>(c, frame, fp, 4);
    if (more) quickTouch<MipsBus::Read>(c, frame+4, fp+4, 4);
    loopFetched(c, start, pa, start+g, linesBetween(start+68, start+124) |
                linesBetween(start+g-68, start+g-12) |
                linesBetween(start+g-4, more ? start+g : start+g-4));
    clocks += (1 + unsigned(more)) * (vr4130Timing.taken - 1);
    memcpy(ram.base+op, &symbol, 2);
    unsigned zero = 0, out = output+2, reset = r[e.reset];
    memcpy(ram.base+fp+4, &zero, 4);
    memcpy(ram.base+fp+12, &out, 4);
    memcpy(ram.base+fp, &reset, 4);
    r[s.difference] = d;
    r[e.symbol] = symbol;
    r[s.test] = int32_t(hi);
    r[s.masked] = int32_t(src);
    r[s.bit] = r[s.bits] = int32_t(output);
    r[s.value] = symbol;
    r[s.acc] = more ? 0 : symbol >> 8;
    r[s.shifted] = r[s.doubled] = int32_t(output+1);
    r[s.next] = int32_t(out);
    r[s.pointer] = diff;
    // The last bit annuls the load slot, preserving the earlier BNE target.
    c.faultAddress = int32_t(frame + (more ? 4 : 0));
    c.branchPc = more ? start+g-4 : start+120;
    c.target = more ? start : start+g-68;
    c.pc = more ? start : start+g+4;
    last = start+g - (more ? 0 : 4);
    unsigned cost = more ? e.issue : e.annul;
    pairPc = last+4;
    state = cost & 0x1ffff;
    clocks += cost >> 17;
    count += 31+more;
    dispatchStreamOps += 31+more;
    return true;
}
