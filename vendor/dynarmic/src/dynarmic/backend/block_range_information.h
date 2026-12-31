/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <cstdint>
#include <vector>

#include <boost/icl/interval_set.hpp>
#include <tsl/robin_map.h>
#include <tsl/robin_set.h>

#include "dynarmic/ir/location_descriptor.h"

namespace Dynarmic::Backend {

template<typename ProgramCounterType>
class BlockRangeInformation {
public:
    // Frond: a block's guest code from first to last, both included. A block with no code ends where it starts
    // (last is first - 1) and gets the empty interval, at address 0 too, where last wraps to the top.
    static boost::icl::discrete_interval<ProgramCounterType> CodeRange(ProgramCounterType first, ProgramCounterType last) {
        using Interval = boost::icl::discrete_interval<ProgramCounterType>;
        return static_cast<ProgramCounterType>(last + 1) == first ? Interval{} : Interval::closed(first, last);
    }
    void AddRange(boost::icl::discrete_interval<ProgramCounterType> range, IR::LocationDescriptor location);
    void ClearCache();
    tsl::robin_set<IR::LocationDescriptor> InvalidateRanges(const boost::icl::interval_set<ProgramCounterType>& ranges);
    // Frond: whether a live block's code overlaps the range.
    bool Overlaps(boost::icl::discrete_interval<ProgramCounterType> range) const;
    // Frond: ORs into words (16 of them) a bit per 4-byte word of the 4 KiB page at page_base that a live
    // block's code covers.
    void Words(ProgramCounterType page_base, std::uint64_t* words) const;

private:
    // Frond: a block's code as the first and last guest address, both included.
    struct Range {
        ProgramCounterType first;
        ProgramCounterType last;
    };
    struct Entry {
        Range range;
        IR::LocationDescriptor location;
    };
    static constexpr unsigned page_bits = 12;

    void Remove(Range range, IR::LocationDescriptor location);
    // Calls f(entry) for each block overlapping the range until it returns true, and returns whether one did.
    // A block over several pages can come more than once.
    template<typename F>
    bool Find(Range range, const F& f) const;

    // Frond: the live blocks on each guest page they have code on.
    tsl::robin_map<ProgramCounterType, std::vector<Entry>> pages;
    // Frond: each block's range, so an invalidated block leaves pages.
    tsl::robin_map<IR::LocationDescriptor, Range, IR::BlockKeyHash> range_of{0, IR::BlockKeyHash{true}};
};

}  // namespace Dynarmic::Backend
