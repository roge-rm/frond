// The emitter guards each address. Group references by virtual page.
struct TraceMemory {
    struct Page {
        unsigned va, addr;
        bool store;
        bool uncached;
    };
    struct Span { unsigned offset, first, count; };
    std::vector<Page> pages;
    std::vector<Span> spans;
    unsigned words[64];
    uint64_t required;

    bool prepare(const TraceOp* ops, unsigned n) {
        pages.clear();
        spans.clear();
        required = 0;
        if (!n || n > 64) return false;
        unsigned code[256];
        bool seen[256]{};
        for (unsigned i = 0; i < n; ++i) {
            const auto& o = ops[i];
            if ((o.pc & 3) || ((o.pc ^ ops[0].pc) >> 10)) return false;
            unsigned k = (o.pc & 1023) >> 2;
            if (seen[k] && code[k] != o.a.op) return false;
            seen[k] = true;
            code[k] = o.a.op;
            unsigned bytes = o.a.bytes;
            if (!bytes) continue;
            if ((o.va & (bytes - 1)) || ((o.va ^ o.addr) & 1023)) return false;
            required = std::max(required, uint64_t(o.addr & ~1023u) + 1024);
            unsigned va = o.va & ~1023u, frame = o.addr & ~1023u;
            auto p = std::find_if(pages.begin(), pages.end(), [va](const Page& m) { return m.va == va; });
            if (p == pages.end()) pages.push_back({va, frame, o.a.store, o.uncached});
            else {
                if (p->addr != frame || p->uncached != o.uncached) return false;
                p->store |= o.a.store;
            }
        }
        unsigned count = 0;
        for (unsigned i = 0; i < 256; ++i) {
            if (!seen[i]) continue;
            if (!i || !seen[i - 1]) spans.push_back({i * 4, count, 0});
            words[count++] = code[i];
            ++spans.back().count;
        }
        return true;
    }

    bool pagesValid(const MipsCpu& c, MipsBus::FlatRam ram, unsigned pa) const {
        if (!ram.zeroWait || !ram.base || (pa & 1023) || uint64_t(pa) + 1024 > ram.size ||
            required > ram.size || c.extended()) return false;
        for (const auto& o : pages) {
            if (o.store && o.addr == pa) return false;
            unsigned va = o.va;
            if (va >> 30 == 2 && c.kernel()) {
                if ((va & 0x1fffffff) != o.addr ||
                    bool((va & 0x20000000) || (c.cp0.reg[16] & 7) == 2) != o.uncached) return false;
            } else {
                if (va >> 31 ? (va >> 30) != 3 || !c.kernel() : bool(c.cp0.reg[12] & 4)) return false;
                unsigned i = va >> 10 & 63;
                auto& entry = c.soft[i];
                if (!(c.softPresent >> i & 1) || entry.page != va >> 10 ||
                    entry.asid != uint8_t(c.cp0.reg[10]) || (o.store && !entry.dirty) ||
                    entry.uncached != o.uncached || (entry.frame | (va & 1023)) != o.addr) return false;
            }
        }
        return true;
    }

    bool valid(const MipsCpu& c, MipsBus::FlatRam ram, unsigned pa) const {
        return pagesValid(c, ram, pa) && codeMatches(ram, pa);
    }

    bool codeMatches(MipsBus::FlatRam ram, unsigned pa) const {
        if (!ram.base || uint64_t(pa) + 1024 > ram.size) return false;
        // DMA or state restore may change physical code between linked runs.
        for (const auto& s : spans)
            if (memcmp(ram.base + pa + s.offset, words + s.first, s.count * 4)) return false;
        return true;
    }
};
