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

// A whole block can reuse its fetch lines across grants. When any are missing,
// only fill lines reached before a short grant, annulled slot or fault.
[[gnu::noinline]] static void updateFetch(MipsCpu& c, MipsCost::Recent::Fetch& fetch,
                                          unsigned pc, unsigned physical, unsigned last, unsigned lines) {
    if (fetch.physical != physical) fetch = {physical, 0};
    lines &= ~0u >> (31 - ((last & 1023) >> 5));
    for (unsigned bits = lines & ~fetch.mask; bits; bits &= bits - 1) {
        unsigned offset = __builtin_ctz(bits) << 5;
        touch<MipsBus::Fetch>(c, (pc & ~1023u) | offset, physical | offset, 4);
    }
    fetch.mask |= lines;
}

template<MipsBus::Access kind>
[[gnu::noinline]] static void updateData(MipsCpu& c, unsigned va, unsigned pa, unsigned bytes) {
    touch<kind>(c, va, pa, bytes);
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
