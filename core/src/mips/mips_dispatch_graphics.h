// Assemble one halfword per row from two bytes and advance both pointers.
struct GraphicsLoop {
    unsigned code[24], clocks;
    unsigned width, dst, src, x, y, end, stride, out, in, addr, high, low, upper, port, pixel, test;
    int limit, pitch;
    bool ready{};

    [[gnu::noinline]] bool prepare(const uint8_t* head) {
        memcpy(code, head, sizeof code);
        auto rs = [&](unsigned i) { return code[i] >> 21 & 31; };
        auto rt = [&](unsigned i) { return code[i] >> 16 & 31; };
        auto rd = [&](unsigned i) { return code[i] >> 11 & 31; };
        width = rs(0);
        out = rd(1);
        in = rd(3);
        src = rs(4);
        addr = rd(4);
        high = rt(5);
        low = rt(6);
        upper = rd(7);
        dst = rs(8);
        port = rd(8);
        test = rd(10);
        pixel = rd(11);
        x = rs(15);
        limit = int16_t(code[16]);
        stride = rt(17);
        pitch = int16_t(code[18]);
        y = rs(20);
        end = rt(21);
        unsigned seen = 1;
        for (auto r : {width,dst,src,x,y,end,stride,out,in,addr,high,low,upper,pixel,test}) {
            if (seen & (1u << r)) return false;
            seen |= 1u << r;
        }
        // The destination address can reuse the high byte after the shift.
        if (port != high && (seen & (1u << port))) return false;
        auto imm = [](unsigned op, unsigned a, unsigned b, int n) {
            return op << 26 | a << 21 | b << 16 | uint16_t(n);
        };
        auto alu = [](unsigned a, unsigned b, unsigned d, unsigned op) {
            return a << 21 | b << 16 | d << 11 | op;
        };
        unsigned words[] = {
            imm(6,width,0,14), alu(0,0,out,37), alu(0,0,out,37), alu(0,0,in,37),
            alu(src,in,addr,33), imm(36,addr,high,1), imm(36,addr,low,0), alu(0,high,upper,8*64),
            alu(dst,out,port,33), imm(9,out,out,2), alu(out,width,test,42), alu(upper,low,pixel,37),
            imm(41,port,pixel,0), imm(5,test,0,-10), imm(9,in,in,2),
            imm(9,x,x,1), imm(10,x,test,limit), alu(src,stride,src,33), imm(9,dst,dst,pitch),
            imm(4,test,0,4), imm(9,y,y,1), alu(y,end,test,42), imm(5,test,0,-23), 0
        };
        if (memcmp(code, words, sizeof words)) return false;
        TraceCost::Issue cost(0, 0);
        for (unsigned i = 0; i < 24; ++i)
            cost.advance(DispatchBlock::decode(code[i]), i*4);
        clocks = cost.clocks;
        return true;
    }
};

[[gnu::noinline]] bool dispatchGraphics(DispatchMemory& mem, const uint8_t* head,
                                        unsigned room, unsigned& count,
                                        unsigned& clocks, unsigned& last, unsigned& state,
                                        unsigned& pairPc) {
    auto& c = mem.c;
    auto ram = mem.ram;
    auto& s = graphicsLoop;
    auto& r = c.r;
    const unsigned start = c.pc;
    if (!canQuietHalfword || !quietWrite || state || room-count < 24 ||
        (start & 1023) + sizeof s.code >= 1024) return false;
    if (!s.ready || memcmp(head, s.code, sizeof s.code)) {
        s.ready = s.prepare(head);
        if (!s.ready) return false;
    }
    // Widths of one or two bytes take exactly one pass through the inner loop.
    if (r[s.width] - 1 >= 2) return false;
    // A predicted back edge keeps the same history order. The other three
    // branches fall through, with a penalty only if present in the history.
    auto history = c.cost.history;
    bool predict = (c.cp0.reg[16] & (1u << 16)) || !c.config.branchEntries ||
                   !history[0].valid || history[0].pc != start+88 || history[0].target != start;
    for (unsigned i = 1; !predict && i < c.config.branchEntries; ++i) {
        unsigned offset = history[i].pc - start;
        predict = history[i].valid && (offset == 0 || offset == 52 || offset == 76);
    }
    unsigned before = count;
    while (room-count >= 24 && int32_t(r[s.x]+1) < s.limit) {
        unsigned input = r[s.src], ip, dst = r[s.dst], dp;
        if ((input & 1023) == 1023 || (dst & 1)) break;
        // Visit the same translation slots as the two byte loads and store.
        // A later loop in this grant may need the most recent translation.
        if (input >> 29 == 4 && mem.kernel && !mem.uncached) {
            ip = input & 0x1fffffff;
            if (ip+2 > ram.size) break;
        } else {
            auto& m = mem.mapping(input);
            if ((m.page != input >> 10 && !mem.resolve(input, m)) || m.bypass) break;
            ip = m.frame | (input & 1023);
        }
        // A rejected row runs again in dispatch. Keep its input translation
        // until the store succeeds, even when both pages use the same slot.
        DispatchMemory::Mapping pending;
        DispatchMemory::Mapping* slot = nullptr;
        if (dst >> 29 == 5 && mem.kernel) {
            dp = dst & 0x1fffffff;
            if (dp < ram.size) break;
        } else {
            auto& current = mem.mapping(dst);
            if (current.page != dst >> 10) {
                if (!mem.resolve(dst, pending)) break;
                slot = &current;
            }
            auto& m = slot ? pending : current;
            if (!m.writable || !m.port) break;
            dp = m.frame | (dst & 1023);
        }
        // Both input bytes are in cached RAM. Only the quiet port can
        // change board state and it cannot touch RAM during the grant.
        if (!canQuietHalfword(c.bus, dp)) break;
        unsigned low = ram.base[ip], high = ram.base[ip+1];
        uint64_t pixel = low | high << 8;
        if (!mem.port<false>(dst, dp, 2, pixel, true, false, true)) break;
        if (slot) *slot = pending;
        c.uncached = false;
        touch<MipsBus::Read>(c, input+1, ip+1, 1);
        if ((input & 15) == 15) touch<MipsBus::Read>(c, input, ip, 1);
        if (predict) {
            c.pc = start;
            c.predict(false, start+60);
        }
        r[s.addr] = int32_t(input);
        r[s.high] = high;
        r[s.low] = low;
        r[s.upper] = high << 8;
        r[s.port] = int32_t(dst);
        r[s.out] = 2;
        r[s.pixel] = pixel;
        if (predict) {
            c.pc = start+52;
            c.predict(false, start+16);
        }
        r[s.in] = 2;
        r[s.x] = int32_t(r[s.x]+1);
        r[s.src] = int32_t(r[s.src]+r[s.stride]);
        r[s.dst] = int32_t(r[s.dst]+s.pitch);
        if (predict) {
            c.pc = start+76;
            c.predict(false, start+96);
        }
        r[s.y] = int32_t(r[s.y]+1);
        bool again = int64_t(r[s.y]) < int64_t(r[s.end]);
        r[s.test] = again;
        c.pc = c.branchPc = start+88;
        if (predict || !again) c.predict(again, start);
        c.pc = c.target = again ? start : start+96;
        count += 24;
        clocks += s.clocks;
        if (!again) break;
    }
    if (before == count) return false;
    last = start+92;
    pairPc = last+4;
    unsigned mask = c.cp0.reg[16] & 32 ? 31 : 15;
    for (unsigned pc = start; pc < start+96; pc = (pc | mask)+1)
        touch<MipsBus::Fetch>(c, pc, mem.physical | (pc & 1023), 4);
    dispatchGraphicsOps += count-before;
    return true;
}
