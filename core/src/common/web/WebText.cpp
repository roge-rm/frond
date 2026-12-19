#include "WebText.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace frondWeb {

namespace {

std::string Lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
    return out;
}

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// Windows-1252's 0x80-0x9f; 0 where it has nothing.
constexpr uint16_t cp1252High[32] = {
    0x20ac, 0,      0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021, 0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017d, 0,
    0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0,      0x017e, 0x0178};

// U+0100-017F without their marks.
constexpr char latinExtendedA[] =
    "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";

// HTML 4 names for U+00A0-00FF, in order.
constexpr const char* latin1Names[96] = {
    "nbsp",   "iexcl",  "cent",   "pound",  "curren", "yen",    "brvbar", "sect",   "uml",    "copy",   "ordf",   "laquo",
    "not",    "shy",    "reg",    "macr",   "deg",    "plusmn", "sup2",   "sup3",   "acute",  "micro",  "para",   "middot",
    "cedil",  "sup1",   "ordm",   "raquo",  "frac14", "frac12", "frac34", "iquest", "Agrave", "Aacute", "Acirc",  "Atilde",
    "Auml",   "Aring",  "AElig",  "Ccedil", "Egrave", "Eacute", "Ecirc",  "Euml",   "Igrave", "Iacute", "Icirc",  "Iuml",
    "ETH",    "Ntilde", "Ograve", "Oacute", "Ocirc",  "Otilde", "Ouml",   "times",  "Oslash", "Ugrave", "Uacute", "Ucirc",
    "Uuml",   "Yacute", "THORN",  "szlig",  "agrave", "aacute", "acirc",  "atilde", "auml",   "aring",  "aelig",  "ccedil",
    "egrave", "eacute", "ecirc",  "euml",   "igrave", "iacute", "icirc",  "iuml",   "eth",    "ntilde", "ograve", "oacute",
    "ocirc",  "otilde", "ouml",   "divide", "oslash", "ugrave", "uacute", "ucirc",  "uuml",   "yacute", "thorn",  "yuml"};

struct Named {
    const char* name;
    uint32_t codePoint;
};
constexpr Named otherNames[] = {
    {"quot", 34},     {"amp", 38},      {"apos", 39},     {"lt", 60},        {"gt", 62},       {"OElig", 338},
    {"oelig", 339},   {"Scaron", 352},  {"scaron", 353},  {"Yuml", 376},     {"fnof", 402},    {"circ", 710},
    {"tilde", 732},   {"ensp", 8194},   {"emsp", 8195},   {"thinsp", 8201},  {"zwnj", 8204},   {"zwj", 8205},
    {"lrm", 8206},    {"rlm", 8207},    {"ndash", 8211},  {"mdash", 8212},   {"lsquo", 8216},  {"rsquo", 8217},
    {"sbquo", 8218},  {"ldquo", 8220},  {"rdquo", 8221},  {"bdquo", 8222},   {"dagger", 8224}, {"Dagger", 8225},
    {"bull", 8226},   {"hellip", 8230}, {"permil", 8240}, {"prime", 8242},   {"Prime", 8243},  {"lsaquo", 8249},
    {"rsaquo", 8250}, {"oline", 8254},  {"frasl", 8260},  {"euro", 8364},    {"trade", 8482},  {"larr", 8592},
    {"uarr", 8593},   {"rarr", 8594},   {"darr", 8595},   {"harr", 8596},    {"minus", 8722},  {"lowast", 8727},
    {"le", 8804},     {"ge", 8805},     {"ne", 8800},     {"spades", 9824},  {"clubs", 9827},  {"hearts", 9829},
    {"diams", 9830}};

// Names that may come without a semicolon (the common Latin-1 ones HTML still allows).
bool LegacyName(std::string_view name) {
    return name == "amp" || name == "lt" || name == "gt" || name == "quot" || name == "nbsp" || name == "copy" ||
           name == "reg";
}

uint32_t LookUp(std::string_view name) {
    for (int i = 0; i < 96; ++i)
        if (name == latin1Names[i]) return 0xa0 + uint32_t(i);
    for (const auto& entry : otherNames)
        if (name == entry.name) return entry.codePoint;
    return 0;
}

bool ValidUtf8(std::string_view text) {
    size_t at = 0;
    while (at < text.size()) {
        const auto start = at;
        if (NextCodePoint(text, at) == 0xfffd) {
            // A real U+FFFD (EF BF BD) is fine.
            if (!(at - start == 3 && uint8_t(text[start]) == 0xef)) return false;
        }
    }
    return true;
}

std::string FromUtf16(std::string_view body, bool bigEndian) {
    std::string out;
    out.reserve(body.size());
    for (size_t i = 0; i + 1 < body.size(); i += 2) {
        auto unit = [&](size_t at) {
            return bigEndian ? uint32_t(uint8_t(body[at]) << 8 | uint8_t(body[at + 1]))
                             : uint32_t(uint8_t(body[at + 1]) << 8 | uint8_t(body[at]));
        };
        uint32_t code = unit(i);
        if (code >= 0xd800 && code < 0xdc00 && i + 3 < body.size()) {
            const auto low = unit(i + 2);
            if (low >= 0xdc00 && low < 0xe000) {
                code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
                i += 2;
            } else {
                code = 0xfffd;
            }
        } else if (code >= 0xd800 && code < 0xe000) {
            code = 0xfffd;
        }
        AppendUtf8(out, code);
    }
    return out;
}

// The charset named after "charset=" or "encoding=" at text[at], quotes allowed.
std::string CharsetAt(std::string_view text, size_t at) {
    while (at < text.size() && (IsSpace(text[at]) || text[at] == '=' || text[at] == '"' || text[at] == '\''))
        ++at;
    size_t end = at;
    while (end < text.size() && end - at < 40 &&
           (std::isalnum(uint8_t(text[end])) || text[end] == '-' || text[end] == '_' || text[end] == '.' || text[end] == ':'))
        ++end;
    return Lower(text.substr(at, end - at));
}

}  // namespace

uint32_t NextCodePoint(std::string_view text, size_t& at) {
    const auto lead = uint8_t(text[at++]);
    if (lead < 0x80) return lead;
    int more;
    uint32_t code, minimum;
    if (lead >= 0xc2 && lead < 0xe0) {
        more = 1, code = lead & 0x1f, minimum = 0x80;
    } else if (lead >= 0xe0 && lead < 0xf0) {
        more = 2, code = lead & 0x0f, minimum = 0x800;
    } else if (lead >= 0xf0 && lead < 0xf5) {
        more = 3, code = lead & 0x07, minimum = 0x10000;
    } else {
        return 0xfffd;
    }
    for (int i = 0; i < more; ++i) {
        if (at >= text.size() || (uint8_t(text[at]) & 0xc0) != 0x80) return 0xfffd;
        code = code << 6 | (uint8_t(text[at++]) & 0x3f);
    }
    if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) return 0xfffd;
    return code;
}

void AppendUtf8(std::string& out, uint32_t code) {
    if (code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) code = 0xfffd;
    if (code < 0x80) {
        out.push_back(char(code));
    } else if (code < 0x800) {
        out.push_back(char(0xc0 | code >> 6));
        out.push_back(char(0x80 | (code & 0x3f)));
    } else if (code < 0x10000) {
        out.push_back(char(0xe0 | code >> 12));
        out.push_back(char(0x80 | (code >> 6 & 0x3f)));
        out.push_back(char(0x80 | (code & 0x3f)));
    } else {
        out.push_back(char(0xf0 | code >> 18));
        out.push_back(char(0x80 | (code >> 12 & 0x3f)));
        out.push_back(char(0x80 | (code >> 6 & 0x3f)));
        out.push_back(char(0x80 | (code & 0x3f)));
    }
}

std::string SniffCharset(std::string_view body, std::string_view httpCharset) {
    if (body.substr(0, 3) == "\xef\xbb\xbf") return "utf-8";
    if (body.substr(0, 2) == "\xfe\xff") return "utf-16be";
    if (body.substr(0, 2) == "\xff\xfe") return "utf-16le";
    if (!httpCharset.empty()) return Lower(httpCharset);
    const auto head = Lower(body.substr(0, 4096));
    // <meta charset=x>, <meta http-equiv content="text/html; charset=x"> or <?xml encoding="x"?>.
    for (const char* key : {"charset", "encoding"}) {
        size_t at = 0;
        while ((at = head.find(key, at)) != head.npos) {
            at += std::strlen(key);
            auto after = at;
            while (after < head.size() && IsSpace(head[after])) ++after;
            if (after < head.size() && head[after] == '=') {
                auto name = CharsetAt(head, after);
                if (!name.empty()) return name;
            }
        }
    }
    return {};
}

std::string DecodeToUtf8(std::string_view body, std::string_view charset) {
    const auto name = Lower(charset);
    if (body.substr(0, 3) == "\xef\xbb\xbf") return DecodeToUtf8(body.substr(3), "utf-8");
    if (body.substr(0, 2) == "\xfe\xff") return FromUtf16(body.substr(2), true);
    if (body.substr(0, 2) == "\xff\xfe") return FromUtf16(body.substr(2), false);
    if (name == "utf-16be") return FromUtf16(body, true);
    if (name == "utf-16le" || name == "utf-16") return FromUtf16(body, false);
    const bool utf8 = name == "utf-8" || name == "utf8";
    const bool single = name == "iso-8859-1" || name == "latin1" || name == "iso_8859-1" || name == "us-ascii" ||
                        name == "ascii" || name == "windows-1252" || name == "cp1252" || name == "iso-8859-15" ||
                        name == "latin-9" || name == "iso_8859-15";
    std::string out;
    out.reserve(body.size() + body.size() / 8);
    if (utf8 || (!single && ValidUtf8(body))) {
        size_t at = 0;
        while (at < body.size()) AppendUtf8(out, NextCodePoint(body, at));
        return out;
    }
    const bool latin9 = name == "iso-8859-15" || name == "latin-9" || name == "iso_8859-15";
    for (char c : body) {
        uint32_t code = uint8_t(c);
        if (latin9) {
            switch (code) {
                case 0xa4: code = 0x20ac; break;
                case 0xa6: code = 0x160; break;
                case 0xa8: code = 0x161; break;
                case 0xb4: code = 0x17d; break;
                case 0xb8: code = 0x17e; break;
                case 0xbc: code = 0x152; break;
                case 0xbd: code = 0x153; break;
                case 0xbe: code = 0x178; break;
                default: break;
            }
        } else if (code >= 0x80 && code < 0xa0) {
            // HTML reads ISO-8859-1 as Windows-1252.
            code = cp1252High[code - 0x80] ? cp1252High[code - 0x80] : 0xfffd;
        }
        AppendUtf8(out, code);
    }
    return out;
}

std::string DecodeEntities(std::string_view text, bool attribute) {
    std::string out;
    out.reserve(text.size());
    size_t at = 0;
    while (at < text.size()) {
        const auto amp = text.find('&', at);
        if (amp == text.npos) {
            out.append(text.substr(at));
            break;
        }
        out.append(text.substr(at, amp - at));
        at = amp + 1;
        if (at < text.size() && text[at] == '#') {
            size_t i = at + 1;
            const bool hex = i < text.size() && (text[i] == 'x' || text[i] == 'X');
            if (hex) ++i;
            uint32_t code = 0;
            const auto digits = i;
            while (i < text.size() && (hex ? std::isxdigit(uint8_t(text[i])) : std::isdigit(uint8_t(text[i])))) {
                const auto c = uint8_t(text[i]);
                const uint32_t digit = c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
                if (code < 0x110000) code = code * (hex ? 16 : 10) + digit;
                ++i;
            }
            if (i == digits) {
                out.push_back('&');
                continue;
            }
            if (i < text.size() && text[i] == ';') ++i;
            if (code == 0 || code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) code = 0xfffd;
            // Numeric references in 0x80-0x9f mean Windows-1252, as browsers read them.
            else if (code >= 0x80 && code < 0xa0 && cp1252High[code - 0x80]) code = cp1252High[code - 0x80];
            AppendUtf8(out, code);
            at = i;
            continue;
        }
        size_t i = at;
        while (i < text.size() && i - at < 10 && std::isalnum(uint8_t(text[i]))) ++i;
        auto name = text.substr(at, i - at);
        bool semicolon = i < text.size() && text[i] == ';';
        auto code = semicolon ? LookUp(name) : 0;
        if (!code) {
            // Without a semicolon only the legacy names count, and they may run into the text.
            semicolon = false;
            for (size_t length = std::min<size_t>(name.size(), 4); length >= 2 && !code; --length)
                if (LegacyName(name.substr(0, length))) {
                    name = name.substr(0, length);
                    i = at + length;
                    code = LookUp(name);
                }
        }
        bool use = code != 0;
        if (use && !semicolon && attribute && i < text.size() && (std::isalnum(uint8_t(text[i])) || text[i] == '='))
            use = false;
        if (!use) {
            out.push_back('&');
            continue;
        }
        AppendUtf8(out, code);
        at = semicolon ? i + 1 : i;
    }
    return out;
}

std::string Utf8ToPalm(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    size_t at = 0;
    while (at < text.size()) {
        const auto code = NextCodePoint(text, at);
        if (code == '\t' || code == '\n' || code == '\r') {
            out.push_back(' ');
        } else if (code < 0x20 || code == 0x7f || (code >= 0x80 && code < 0xa0) || code == 0xad) {
            // Control characters and the soft hyphen are dropped.
        } else if (code < 0x100) {
            out.push_back(char(code));
        } else if (code >= 0x100 && code < 0x180 && code != 0x152 && code != 0x153 && code != 0x160 && code != 0x161 &&
                   code != 0x178) {
            out.push_back(latinExtendedA[code - 0x100]);
        } else if (code == 0x17d || code == 0x17e) {
            // Palm OS has suits where Windows-1252 has Z caron.
            out.push_back(code == 0x17d ? 'Z' : 'z');
        } else if (code == 0x2660) {
            out.push_back('\x90');
        } else if (code == 0x2663) {
            out.push_back('\x8e');
        } else if (code == 0x2665) {
            out.push_back('\x8f');
        } else if (code == 0x2666) {
            out.push_back('\x8d');
        } else if (code >= 0x300 && code < 0x370) {
            // Combining marks: the letter before them stays.
        } else if ((code >= 0x200b && code <= 0x200f) || (code >= 0x202a && code <= 0x202e) ||
                   (code >= 0x2060 && code <= 0x2064) || code == 0xfeff) {
            // Zero-width and direction marks.
        } else if ((code >= 0x2000 && code <= 0x200a) || code == 0x2028 || code == 0x2029 || code == 0x202f ||
                   code == 0x205f || code == 0x3000) {
            out.push_back(' ');
        } else if (code >= 0xff01 && code <= 0xff5e) {
            out.push_back(char(code - 0xfee0));
        } else {
            const auto high = std::find(std::begin(cp1252High), std::end(cp1252High), uint16_t(code));
            if (code <= 0xffff && high != std::end(cp1252High)) {
                out.push_back(char(0x80 + (high - std::begin(cp1252High))));
                continue;
            }
            switch (code) {
                case 0x2010: case 0x2011: case 0x2012: case 0x2015: case 0x2212: out.push_back('-'); break;
                case 0x2032: out.push_back('\''); break;
                case 0x2033: out.push_back('"'); break;
                case 0x2044: case 0x2215: out.push_back('/'); break;
                case 0x2217: out.push_back('*'); break;
                case 0x2190: out += "<-"; break;
                case 0x2192: out += "->"; break;
                case 0x2194: out += "<->"; break;
                case 0x2191: out.push_back('^'); break;
                case 0x2193: out.push_back('v'); break;
                case 0x2264: out += "<="; break;
                case 0x2265: out += ">="; break;
                case 0x2260: out += "!="; break;
                case 0x2023: case 0x2043: case 0x25aa: case 0x25cf: case 0x25e6: case 0x2219: out.push_back('\x95'); break;
                default: out.push_back('?'); break;
            }
        }
    }
    return out;
}

}  // namespace frondWeb
