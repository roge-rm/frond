#ifndef FROND_DEVICE_EMULATOR_FOLDER_NAMES_H
#define FROND_DEVICE_EMULATOR_FOLDER_NAMES_H

#include <locale>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "device_emulator_folder_fs.h"

namespace deviceEmulator {
namespace folderNames {

using Status = FolderFs::Status;
constexpr Status ok = 0, invalidName = 123, nameTooLong = 206;

inline std::u16string fold(std::u16string_view name) {
#ifdef _WIN32
    std::u16string folded(name.size(), u'\0');
    static_assert(sizeof(wchar_t) == sizeof(char16_t));
    if (!name.empty() && LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE,
                                       reinterpret_cast<const wchar_t*>(name.data()), int(name.size()),
                                       reinterpret_cast<wchar_t*>(folded.data()), int(folded.size()),
                                       nullptr, nullptr, 0))
        return folded;
#else
    static const auto unicode = [] {
        for (auto name : {"C.UTF-8", "en_US.UTF-8", "UTF-8"}) {
            try { return std::locale(name); } catch (const std::runtime_error&) {}
        }
        return std::locale::classic();
    }();
    const auto& upper = std::use_facet<std::ctype<wchar_t>>(unicode);
    std::u16string folded(name);
    for (auto& unit : folded) unit = char16_t(upper.toupper(wchar_t(unit)));
    return folded;
#endif
#ifdef _WIN32
    folded.assign(name);
    for (auto& unit : folded) if (unit >= u'a' && unit <= u'z') unit -= u'a' - u'A';
    return folded;
#endif
}

inline bool nameAllowed(std::u16string_view name, bool wildcard) {
    if (name.empty() || name.size() > 255 || name.back() == u'.' || name.back() == u' ') return false;
    for (size_t i = 0; i < name.size(); ++i) {
        const auto unit = name[i];
        if (unit < 32 || unit == 127 || unit == u':' || unit == u'"' || unit == u'|' || unit == u'<' ||
            unit == u'>' || unit == u'/' || unit == u'\\' || (!wildcard && (unit == u'*' || unit == u'?')))
            return false;
        if (unit >= 0xdc00 && unit <= 0xdfff) return false;
        if (unit >= 0xd800 && unit <= 0xdbff) {
            if (++i >= name.size() || name[i] < 0xdc00 || name[i] > 0xdfff) return false;
        }
    }
    const auto stem = fold(name.substr(0, name.find(u'.')));
    if (stem == u"CON" || stem == u"PRN" || stem == u"AUX" || stem == u"NUL" ||
        stem == u"CONIN$" || stem == u"CONOUT$") return false;
    return stem.size() != 4 || (stem.compare(0, 3, u"COM") != 0 && stem.compare(0, 3, u"LPT") != 0) ||
           ((stem[3] < u'1' || stem[3] > u'9') && stem[3] != u'¹' && stem[3] != u'²' && stem[3] != u'³');
}

inline Status split(std::u16string_view path, bool search, std::vector<std::u16string>& components) {
    const auto separator = [](char16_t unit) { return unit == u'/' || unit == u'\\'; };
    if (path.size() > 32767) return nameTooLong;
    if (!path.empty() && separator(path.front())) path.remove_prefix(1);
    if (!path.empty() && separator(path.front())) return invalidName;
    while (!path.empty()) {
        const auto end = path.find_first_of(u"/\\");
        const auto component = path.substr(0, end);
        if (!nameAllowed(component, search && end == std::u16string_view::npos)) return invalidName;
        components.emplace_back(component);
        if (end == std::u16string_view::npos) break;
        path.remove_prefix(end + 1);
    }
    return ok;
}

inline bool match(std::u16string_view pattern, std::u16string_view name) {
    if (pattern == u"*.*") return true;
    if (pattern.size() > 2 && pattern.substr(pattern.size() - 2) == u".*" && name.find(u'.') == name.npos)
        pattern.remove_suffix(2);
    size_t p = 0, n = 0, afterStar = pattern.npos, restart = 0;
    while (n < name.size()) {
        if (p < pattern.size() && (pattern[p] == u'?' || pattern[p] == name[n])) {
            ++p;
            ++n;
        } else if (p < pattern.size() && pattern[p] == u'*') {
            afterStar = ++p;
            restart = n;
        } else if (afterStar != pattern.npos) {
            p = afterStar;
            n = ++restart;
        } else return false;
    }
    while (p < pattern.size() && pattern[p] == u'*') ++p;
    return p == pattern.size();
}

}  // namespace folderNames
}  // namespace deviceEmulator

#endif
