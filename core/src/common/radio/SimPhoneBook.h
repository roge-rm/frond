#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace frondRadio {

// The names and numbers kept on the virtual SIM. Entries count from 1.
class SimPhoneBook {
public:
    static constexpr unsigned capacity = 100, maxName = 14, maxNumber = 20;
    struct Entry {
        std::string number;  // Digits, * and #, after a + when it is international.
        std::vector<uint16_t> name;  // UTF-16.
        bool Empty() const { return number.empty() && name.empty(); }
    };

    const Entry* Get(unsigned index) const {
        return index && index <= entries.size() && !entries[index - 1].Empty() ? &entries[index - 1] : nullptr;
    }
    unsigned Used() const {
        return unsigned(std::count_if(entries.begin(), entries.end(), [](const Entry& entry) { return !entry.Empty(); }));
    }
    // The first free entry from this one on, 0 when there is none.
    unsigned Free(unsigned from = 1) const {
        for (unsigned i = std::max(from, 1u); i <= capacity; ++i)
            if (!Get(i)) return i;
        return 0;
    }
    // The first entry with this number, 0 when there is none.
    unsigned Find(std::string_view number) const {
        for (unsigned i = 1; i <= entries.size(); ++i)
            if (!number.empty() && entries[i - 1].number == number) return i;
        return 0;
    }
    bool Set(unsigned index, Entry entry) {
        if (!index || index > capacity || !Fits(entry)) return false;
        if (index > entries.size()) entries.resize(index);
        entries[index - 1] = std::move(entry);
        return true;
    }
    void Clear() { entries.clear(); }

    template <typename A> bool Archive(A& a) {
        uint32_t count = uint32_t(entries.size());
        a.Do32(count);
        if (!a.Require(count <= capacity, "SIM phone book").ok()) return false;
        entries.resize(count);
        for (auto& entry : entries)
            if (!a.DoString(entry.number, maxNumber + 1).DoVector(entry.name, maxName).ok() || !Fits(entry)) return false;
        return true;
    }

private:
    static bool Fits(const Entry& entry) {
        const auto digits = entry.number.substr(!entry.number.compare(0, 1, "+"));
        return digits.size() <= maxNumber && entry.name.size() <= maxName &&
               digits.find_first_not_of("0123456789*#p?") == std::string::npos;
    }
    std::vector<Entry> entries;
};

}
