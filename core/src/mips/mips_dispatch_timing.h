// Included inside MipsRunner. Cache geometry and Config are fixed during a grant.
// Optional Fast builds can skip automatic tags on dispatched RAM accesses.
// Guest CACHE instructions and saves can then observe different tags.
#if FROND_MIPS_TAGLESS
static constexpr bool tagless = true;
#else
static constexpr bool tagless = false;
#endif

bool fastTiming = [] {
    auto value = std::getenv("FROND_MIPS_FAST_TIMING");
    return value && !std::strcmp(value, "1");
}();

bool quickDispatch(const MipsCpu& c) const {
    return fast && fastTiming && c.config.core == 4130 && c.config.instructionKiB == 16 &&
           c.config.dataKiB == 16 && (c.cp0.reg[16] & 0x10030) == 0x10020;
}

// Experimental grants include refill stalls. The regular runner assumes zero waits.
// The caller records each touched set. Leave locked misses to the CPU.
template<MipsBus::Access kind>
static inline void quickLine(MipsCpu& c, unsigned va, unsigned pa, unsigned bytes) {
    constexpr bool data = kind != MipsBus::Fetch;
    constexpr unsigned shift = data ? 4 : 5, stride = 8192 >> shift;
    constexpr unsigned valid = 512, mask = ~1023u, lru = 16, lock = 32;
    constexpr unsigned dirty = kind == MipsBus::Write ? 128 : 0;
    auto ways = (data ? c.cost.data : c.cost.instruction) + ((va & 8191) >> shift);
    auto& a = ways[0];
    auto& b = ways[stride];
    unsigned expected = (pa & mask) | valid;
    if ((b & (mask | valid)) == expected) {
        a &= ~lru;
        b = (b & ~lru) | dirty;
    } else if ((a & (mask | valid)) == expected) {
        a |= lru | dirty;
        b |= lru;
    } else if ((a | b) & lock) {
        c.access(kind, va, pa, bytes);
    } else {
#if FROND_BE300_SDRAM
        if (c.fillCost) {
            constexpr unsigned line = 1u << shift;
            c.cost.cycles += c.fillCost(c.bus, kind, pa & ~(line - 1), line, c.cp0.reg[16]);
        }
#endif
        const bool second = (a & valid) && (!(b & valid) || (a & lru));
#if FROND_BE300_MODEL
        if constexpr (data) {
            constexpr unsigned old = valid | 128;
            if (c.fillCost && ((second ? b : a) & old) == old) c.cost.cycles += c.bus.costs.writeback;
        }
#endif
        if (second) {
            a &= ~lru;
            b = expected | dirty;
        } else {
            a = expected | lru | dirty;
            b |= lru;
        }
    }
}

// A whole block can reuse its fetch lines across grants. When any are missing,
// only fill lines reached before a short grant, annulled slot or fault.
[[gnu::noinline]] static void updateFetch(MipsCpu& c, MipsCost::Recent::Fetch& fetch,
                                          unsigned pc, unsigned physical, unsigned last, unsigned lines) {
    if (fetch.physical != physical) fetch = {physical, 0};
    lines &= ~0u >> (31 - ((last & 1023) >> 5));
    for (unsigned bits = lines & ~fetch.mask; bits; bits &= bits - 1) {
        unsigned offset = __builtin_ctz(bits) << 5;
        quickLine<MipsBus::Fetch>(c, (pc & ~1023u) | offset, physical | offset, 4);
    }
    fetch.mask |= lines;
}

template<MipsBus::Access kind>
[[gnu::noinline]] static void updateData(MipsCpu& c, unsigned va, unsigned pa, unsigned bytes) {
    quickLine<kind>(c, va, pa, bytes);
}

// Repeating a read or a dirty store cannot change the chosen way. A locked
// miss also stays a miss until a conflicting access or CACHE changes the set.
template<MipsBus::Access kind>
[[gnu::always_inline]] static inline void quickTouch(MipsCpu& c, unsigned va, unsigned pa, unsigned bytes) {
    constexpr unsigned valid = 512, dirty = kind == MipsBus::Write ? 128 : 0;
    const unsigned tag = (pa & ~1023u) | valid | dirty;
    auto& recent = c.cost.recent.data[(va & 8191) >> 4];
    if ((recent & (~1023u | valid | dirty)) != tag) {
        updateData<kind>(c, va, pa, bytes);
        recent = tag;
    }
}
