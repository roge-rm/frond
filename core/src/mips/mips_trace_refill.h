// Refill handlers run with EXL set. Only compile controls that leave KSEG0
// mapped and interrupts masked, ending the batch on ERET.
struct RefillBlock {
    struct Step {
        uint8_t rt, input, load;
    } steps[12];
    uint32_t words[12];
    unsigned size{};

    void compile(const uint8_t* code, unsigned limit) {
        size = 0;
        while (size < limit) {
            uint32_t op;
            memcpy(&op, code + 4 * size, 4);
            unsigned move = op & 0xffe0ffff;
            bool read = move == 0x40004000;
            bool write = move == 0x40801000 || move == 0x40801800;
            if (!(read || write || op == 0x42000006 || op == 0x42000018 || (!op && size))) break;
            uint8_t rt = op >> 16 & 31;
            steps[size] = {rt, uint8_t(write ? rt : 0), uint8_t(read ? rt : 0)};
            words[size++] = op;
            if (op == 0x42000018) break;
        }
    }
};
std::unique_ptr<RefillBlock[]> refillBlocks;
[[gnu::noinline]] unsigned runRefill(MipsCpu& c, MipsBus::FlatRam ram, unsigned pa,
                                     unsigned room, uint32_t& last, bool& returned) {
    if (c.pc >> 29 != 4 || c.delay || pa >= ram.size ||
        c.cp0.reg[1] > 31 || c.cp0.reg[18] & 3) return 0;
    unsigned limit = std::min({12u, (1024 - (pa & 1023)) / 4, (ram.size - pa) / 4});
    auto& block = refillBlocks[pa >> 2 & 63];
    auto code = ram.base + pa;
    if (!block.size || block.size > limit || memcmp(code, block.words, block.size * 4))
        block.compile(code, limit);
    unsigned n = std::min(block.size, room);
    if (!n) return 0;
    auto& t = c.cost;
    t.word = {};
    c.cop = 0;
    c.refill = c.uncached = false;
    c.r[0] = 0;
    unsigned mask = c.cp0.reg[16] & 32 ? 31 : 15;
    for (unsigned i = 0; i < n; ++i, pa += 4) {
        last = c.pc;
        c.faultAddress = int32_t(last);
        if (!i || !(pa & mask)) touch<MipsBus::Fetch>(c, last, pa, 4);
        auto s = block.steps[i];
        auto op = block.words[i];
        // CP0 cannot pair. A padding NOP can pair with another NOP.
        bool pair = !op && t.pair && t.pairPc == last;
        bool stall = s.input && t.load == s.input;
        t.cycles += 1 - pair + (stall ? 2 : s.input && t.previousLoad == s.input);
        t.pair = !op && !pair && !(last & 4);
        t.pairPc = last + 4;
        t.pairDest = s.rt;
        t.previousLoad = pair || stall ? 0 : t.load;
        t.load = s.load;
        t.store = false;
        uint32_t next = last + 4;
        if (op) c.control(op, next);
        c.r[0] = 0;
        c.pc = next;
        c.finishSystem(MipsCpu::Ok);
    }
    returned = block.words[n - 1] == 0x42000018;
    return n;
}
