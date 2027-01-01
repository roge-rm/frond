#ifndef JIT_PAGE_INDEX_H
#define JIT_PAGE_INDEX_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

// Where each page's entry is in a set of lists, so a few pages can be checked without walking a list. The table has a
// word for each of the 1M pages (4 MB), made on first use and zeroed by the system, so only the parts written take
// real memory. A page listed more than once is marked, and its lists are walked for it.
class JitPageIndex {
   public:
    static constexpr uint32_t kNone = 0, kMany = ~0u;

    static constexpr uint32_t Value(uint32_t list, size_t pos) {
        return pos < 0xffffff ? (list + 1) << 24 | uint32_t(pos) : kMany;
    }

    explicit operator bool() const { return bool(at); }
    uint32_t operator[](uint32_t page) const { return at[page]; }

    // Makes the table from the lists as they are. False when there is no memory for it.
    template <typename Lists>
    bool Make(const Lists& lists) {
        at.reset(static_cast<uint32_t*>(std::calloc(size_t(1) << 20, sizeof(uint32_t))));
        if (!at) return false;
        for (size_t d = 0; d < lists.size(); d++)
            for (size_t i = 0; i < lists[d].size(); i++) Added(lists[d][i].page, uint32_t(d), i);
        return true;
    }

    void Added(uint32_t page, uint32_t list, size_t pos) {
        uint32_t& v = at[page];
        if (v == kMany) return;
        v = v == kNone ? Value(list, pos) : kMany;
        if (v == kMany) many.push_back(page);
    }
    // A marked page stays marked until Clear, as the others of its entries may remain.
    void Moved(uint32_t page, uint32_t list, size_t pos) {
        if (at[page] == kMany) return;
        at[page] = Value(list, pos);
        if (at[page] == kMany) many.push_back(page);
    }
    void Dropped(uint32_t page) {
        if (at[page] != kMany) at[page] = kNone;
    }
    // Every list is about to be emptied.
    template <typename Lists>
    void Clear(const Lists& lists) {
        for (const auto& list : lists)
            for (const auto& entry : list) at[entry.page] = kNone;
        for (uint32_t page : many) at[page] = kNone;
        many.clear();
    }

    struct Free {
        void operator()(uint32_t* p) const { std::free(p); }
    };

   private:
    std::unique_ptr<uint32_t[], Free> at;
    std::vector<uint32_t> many;
};

// Takes the entries keep() is false for out of list number d, in order.
template <typename List, typename Keep>
inline void jitFilterList(List& list, uint32_t d, JitPageIndex& index, Keep&& keep) {
    size_t kept = 0;
    for (size_t i = 0; i < list.size(); i++) {
        auto& entry = list[i];
        if (!keep(entry)) {
            if (index) index.Dropped(entry.page);
            continue;
        }
        if (kept != i) {
            list[kept] = entry;
            if (index) index.Moved(entry.page, d, kept);
        }
        kept++;
    }
    list.resize(kept);
}

// Takes the entries of the given pages (at most 32 or so, repeats allowed) that keep() is false for out of list
// number d. The last entry takes a dropped one's place. False when one of the pages was listed twice and the whole
// list was walked.
template <typename List, typename Keep>
inline bool jitFilterPages(List& list, uint32_t d, JitPageIndex& index, const std::vector<uint32_t>& pages,
                           Keep&& keep) {
    if (!index || std::any_of(pages.begin(), pages.end(),
                              [&](uint32_t page) { return index[page] == JitPageIndex::kMany; })) {
        uint64_t filter = 0;
        for (uint32_t page : pages) filter |= uint64_t(1) << (page & 63);
        jitFilterList(list, d, index, [&](auto& entry) {
            return !((filter >> (entry.page & 63)) & 1) ||
                   std::find(pages.begin(), pages.end(), entry.page) == pages.end() || keep(entry);
        });
        return false;
    }
    for (uint32_t page : pages) {
        const uint32_t v = index[page], pos = v & 0xffffff;
        if (v >> 24 != d + 1 || keep(list[pos])) continue;
        index.Dropped(page);
        if (pos + 1 != list.size()) {
            list[pos] = list.back();
            index.Moved(list[pos].page, d, pos);
        }
        list.pop_back();
    }
    return true;
}

#endif
