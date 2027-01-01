/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/block_range_information.h"

#include <algorithm>

#include <boost/icl/interval_set.hpp>
#include <mcl/stdint.hpp>
#include <tsl/robin_set.h>

namespace Dynarmic::Backend {

template<typename ProgramCounterType>
template<typename F>
bool BlockRangeInformation<ProgramCounterType>::Find(Range range, const F& f) const {
    const auto in = [&](const std::vector<Entry>& entries) {
        return std::any_of(entries.begin(), entries.end(), [&](const Entry& e) {
            return e.range.first <= range.last && range.first <= e.range.last && f(e);
        });
    };
    const ProgramCounterType first = range.first >> page_bits;
    const ProgramCounterType count = (range.last >> page_bits) - first;
    if (count >= pages.size()) {
        return std::any_of(pages.begin(), pages.end(), [&](const auto& page) { return in(page.second); });
    }
    for (ProgramCounterType i = 0; i <= count; ++i) {
        if (const auto it = pages.find(first + i); it != pages.end() && in(it->second)) {
            return true;
        }
    }
    return false;
}

template<typename ProgramCounterType>
void BlockRangeInformation<ProgramCounterType>::Remove(Range range, IR::LocationDescriptor location) {
    for (ProgramCounterType page = range.first >> page_bits; page <= range.last >> page_bits; ++page) {
        const auto it = pages.find(page);
        if (it == pages.end()) {
            continue;
        }
        auto& entries = it.value();
        const auto entry = std::find_if(entries.begin(), entries.end(), [&](const Entry& e) { return e.location == location; });
        if (entry != entries.end()) {
            *entry = entries.back();
            entries.pop_back();
        }
    }
}

template<typename ProgramCounterType>
void BlockRangeInformation<ProgramCounterType>::AddRange(boost::icl::discrete_interval<ProgramCounterType> interval, IR::LocationDescriptor location) {
    if (const auto it = range_of.find(location); it != range_of.end()) {
        Remove(it->second, location);
        range_of.erase(it);
    }
    // A block that starts with an Interpret term covers no guest code.
    if (boost::icl::is_empty(interval)) {
        return;
    }
    const Range range{boost::icl::first(interval), boost::icl::last(interval)};
    range_of.insert({location, range});
    for (ProgramCounterType page = range.first >> page_bits; page <= range.last >> page_bits; ++page) {
        pages[page].push_back({range, location});
    }
}

template<typename ProgramCounterType>
void BlockRangeInformation<ProgramCounterType>::ClearCache() {
    pages.clear();
    range_of.clear();
}

template<typename ProgramCounterType>
tsl::robin_set<IR::LocationDescriptor> BlockRangeInformation<ProgramCounterType>::InvalidateRanges(const boost::icl::interval_set<ProgramCounterType>& ranges) {
    tsl::robin_set<IR::LocationDescriptor> erase_locations;
    for (const auto& interval : ranges) {
        Find({boost::icl::first(interval), boost::icl::last(interval)}, [&](const Entry& e) {
            erase_locations.insert(e.location);
            return false;
        });
    }
    // Frond: the erased blocks leave pages, so Overlaps and Words see only live code.
    for (const auto& location : erase_locations) {
        if (const auto it = range_of.find(location); it != range_of.end()) {
            Remove(it->second, location);
            range_of.erase(it);
        }
    }
    return erase_locations;
}

template<typename ProgramCounterType>
bool BlockRangeInformation<ProgramCounterType>::Overlaps(boost::icl::discrete_interval<ProgramCounterType> interval) const {
    return !boost::icl::is_empty(interval)
        && Find({boost::icl::first(interval), boost::icl::last(interval)}, [](const Entry&) { return true; });
}

template<typename ProgramCounterType>
void BlockRangeInformation<ProgramCounterType>::Words(ProgramCounterType page_base, std::uint64_t* words) const {
    const ProgramCounterType last = page_base + 0xfff;
    Find({page_base, last}, [&](const Entry& e) {
        const ProgramCounterType lo = std::max(e.range.first, page_base);
        const ProgramCounterType hi = std::min(e.range.last, last);
        for (unsigned word = unsigned((lo - page_base) >> 2); word <= unsigned((hi - page_base) >> 2); ++word) {
            words[word >> 6] |= std::uint64_t(1) << (word & 63);
        }
        return false;
    });
}

template class BlockRangeInformation<u32>;
template class BlockRangeInformation<u64>;

}  // namespace Dynarmic::Backend
