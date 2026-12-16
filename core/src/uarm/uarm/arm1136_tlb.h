#ifndef FROND_ARM1136_TLB_H
#define FROND_ARM1136_TLB_H

#include "MMU_internal.h"

static inline bool arm1136TlbMatches(const Arm1136TlbEntry& entry, uint32_t mva, uint8_t asid) {
    return entry.offsetMask && (mva & ~entry.offsetMask) == entry.va &&
           (entry.global || entry.asid == asid);
}

static inline MMUTranslateResult arm1136Fault(unsigned fsr) {
    return (1ull << 63) | (uint64_t(fsr) << 32);
}

static inline MMUTranslateResult arm1136Result(ArmMmu* mmu, const Arm1136TlbEntry& entry, uint32_t mva,
                                              bool privileged, bool write, bool fetch, bool check) {
    if (check) {
        const unsigned domain = (mmu->domainCfg >> (entry.domain * 2)) & 3;
        if (!(domain & 1))
            return arm1136Fault((entry.section ? 0x09 : 0x0b) | (entry.domain << 4));
        if (domain == 1) {
            const unsigned ap = entry.ap[entry.subpageShift ? (mva >> entry.subpageShift) & 3 : 0];
            const bool allow = ap == 3 || ((ap == 2 || ap == 1) && privileged) ||
                               (!write && (ap == 2 || ap >= 6 || (ap == 5 && privileged)));
            if (!allow || (fetch && entry.xn))
                return arm1136Fault((entry.section ? 0x0d : 0x0f) | (entry.domain << 4));
        }
    }
    return (entry.pa | (mva & entry.offsetMask)) | entry.attributes;
}

#endif
