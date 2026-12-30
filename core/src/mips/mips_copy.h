    // Recognise byte copies with either two pointers or a circular dictionary.
    // Only batch complete iterations on a page with no stops.
    static bool copyLoop(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa, const uint8_t* page,
                         unsigned limit, unsigned& count, unsigned& clocks, uint32_t& last,
                         unsigned& state, unsigned& pairPc, unsigned& line) {
        const unsigned start = c.pc, off = start & 1023;
        bool ring = c.branchPc == start + 40;
        unsigned length = ring ? 12 : 6;
        if (last != start + (length - 1) * 4 || (start & 7) || !c.kernel() || (state & (ring ? 0x103ff : 0x107ff)) ||
            length > limit - count || off + length * 4 > 1024 ||
            (start ^ last) >= 1024 || c.delay) return false;
        uint32_t w[12];
        memcpy(w, page + off, length * 4);
        auto rs = [&](unsigned i) { return w[i] >> 21 & 31; };
        auto rt = [&](unsigned i) { return w[i] >> 16 & 31; };
        auto rd = [&](unsigned i) { return w[i] >> 11 & 31; };
        auto imm = [](unsigned major, unsigned x, unsigned y, int k) {
            return (major << 26) | (x << 21) | (y << 16) | uint16_t(k);
        };
        auto add = [](unsigned x, unsigned y, unsigned z) {
            return (x << 21) | (y << 16) | (z << 11) | 33u;
        };
        unsigned src = rs(0), out = rs(ring ? 6 : 2), byte = rt(ring ? 2 : 0);
        unsigned n = rt(length - 2), end = rs(length - 2);
        unsigned base = rs(1), idx = rt(0), from = rd(1), to = rd(3), pos = rt(3);
        unsigned mask = uint16_t(w[0]);
        if (ring) {
            if (w[0] != imm(12,src,idx,mask) || w[1] != add(base,idx,from) ||
                w[2] != imm(36,from,byte,0) || w[3] != add(base,pos,to) ||
                w[4] != imm(9,pos,pos,1) || w[5] != imm(9,n,n,1) ||
                w[6] != imm(40,out,byte,0) || w[7] != imm(9,out,out,1) ||
                w[8] != imm(12,pos,pos,mask) || w[9] != imm(9,src,src,1) ||
                w[10] != imm(5,end,n,-11) || w[11] != imm(40,to,byte,0)) return false;
        } else if (w[0] != imm(32,src,byte,0) || w[1] != imm(8,src,src,1) ||
                   w[2] != imm(40,out,byte,0) || w[3] != imm(8,n,n,-1) ||
                   w[4] != imm(5,0,n,-5) || w[5] != imm(8,out,out,1)) return false;
        unsigned seen = 1;
        auto unique = [&](unsigned r) {
            unsigned bit = 1u << r;
            if (seen & bit) return false;
            seen |= bit;
            return true;
        };
        if (!unique(src) || !unique(out) || !unique(byte) || !unique(n) ||
            (ring && (!unique(base) || !unique(idx) || !unique(from) || !unique(to) ||
                      !unique(pos) || !unique(end)))) return false;

        auto& r = c.r;
        auto direct = [&](unsigned va) {
            return va >> 30 == 2 && (va & 0x1fffffff) < ram.size;
        };
        auto writable = [&](unsigned va) {
            return direct(va) && (((va & 0x1fffffff) ^ pa) >= 1024);
        };
        auto cached = [&](unsigned va) {
            return !(va & 0x20000000) && (c.cp0.reg[16] & 7) != 2;
        };
        auto put = [&](unsigned va, unsigned value) {
            unsigned addr = va & 0x1fffffff;
            if (cached(va)) touch<MipsBus::Write>(c, va, addr, 1);
            ram.base[addr] = value;
        };
        unsigned done = 0;
        do {
            unsigned x = r[src], y = r[out], z = r[n];
            unsigned a = ring ? unsigned(r[base]) + (x & mask) : x;
            unsigned b = ring ? unsigned(r[base] + r[pos]) : y;
            if (!direct(a) || !writable(y) || (ring && !writable(b)) ||
                (!ring && z == 0x80000000u)) break;
            // The previous ring write can be uncached even when the output is cached.
            c.uncached = false;
            if (!done) {
                unsigned lm = c.cp0.reg[16] & 32 ? 31 : 15;
                for (unsigned i = off; i < off + length * 4; i = (i | lm) + 1) {
                    line = i & ~lm;
                    touch<MipsBus::Fetch>(c, (start & ~1023u) | i, (pa & ~1023u) | i, 4);
                }
                c.cop = 0;
                c.refill = c.linked = false;
            }
            unsigned addr = a & 0x1fffffff;
            if (cached(a)) touch<MipsBus::Read>(c, a, addr, 1);
            unsigned value = ram.base[addr];
            put(y, value);
            if (ring) {
                put(b, value);
                r[idx] = x & mask;
                r[from] = int32_t(a);
                r[to] = int32_t(b);
                r[pos] = (r[pos] + 1) & mask;
            }
            r[byte] = ring ? int(value) : int8_t(value);
            r[out] = int32_t(y + 1);
            r[src] = int32_t(x + 1);
            r[n] = int32_t(ring ? z + 1 : z - 1);
            c.faultAddress = int32_t(b);
            c.uncached = ring && !cached(b);
            c.pc = start + (length - 2) * 4;
            bool taken = r[n] != r[end];
            c.predict(taken, start);
            last = c.pc + 4;
            c.branchPc = c.pc;
            c.pc = c.target = taken ? start : last + 4;
            // Two independent pairs in the dictionary loop. The plain copy
            // stalls one clock for the loaded byte used by the store.
            clocks += ring ? 10 : 7;
            count += length;
            done += length;
            if (!taken) break;
        } while (limit - count >= length);
        if (!done) return false;
        state = ((ring ? byte : out) << 11) | (unsigned(ring) << 10);
        pairPc = last + 4;
        return true;
    }
