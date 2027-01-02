#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include "Profiler.h"

// Text for the guest tools' commands and output.
namespace frondTools {

// Guest text can hold any byte: one above 0x7f is written as its Latin-1 character.
inline std::string escaped(const std::string& text) {
    std::string out;
    for (const char value : text) {
        const auto byte = uint8_t(value);
        if (byte == '"' || byte == '\\') (out += '\\') += value;
        else if (byte == '\n') out += "\\n";
        else if (byte == '\r') out += "\\r";
        else if (byte == '\t') out += "\\t";
        else if (byte < 0x20 || byte > 0x7e) {
            char code[8];
            std::snprintf(code, sizeof(code), "\\u%04x", byte);
            out += code;
        } else out += value;
    }
    return out;
}

inline std::string quoted(const std::string& text) { return '"' + escaped(text) + '"'; }

inline std::string hex(uint32_t value) {
    char text[12];
    std::snprintf(text, sizeof(text), "0x%08x", value);
    return text;
}

inline bool number(const std::string& text, uint64_t& value, uint64_t limit = UINT64_MAX, bool hexOnly = false) {
    std::string digits = text;
    unsigned base = hexOnly ? 16 : 10;
    if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) {
        digits.erase(0, 2);
        base = 16;
    }
    if (digits.empty() || digits.size() > 20) return false;
    uint64_t result = 0;
    for (const char digit : digits) {
        unsigned part;
        if (digit >= '0' && digit <= '9') part = unsigned(digit - '0');
        else if (digit >= 'a' && digit <= 'f') part = unsigned(digit - 'a') + 10;
        else if (digit >= 'A' && digit <= 'F') part = unsigned(digit - 'A') + 10;
        else return false;
        if (part >= base || result > (UINT64_MAX - part) / base) return false;
        result = result * base + part;
    }
    if (result > limit) return false;
    value = result;
    return true;
}

inline const char* modeName(ProfileMode mode) {
    return mode == ProfileMode::every ? "every" : mode == ProfileMode::ranges ? "ranges"
         : mode == ProfileMode::sampled ? "sampled" : "totals";
}

inline bool parseMode(const std::string& text, ProfileMode& mode) {
    for (const auto each : {ProfileMode::every, ProfileMode::ranges, ProfileMode::sampled}) {
        if (text != modeName(each)) continue;
        mode = each;
        return true;
    }
    return false;
}

}  // namespace frondTools
