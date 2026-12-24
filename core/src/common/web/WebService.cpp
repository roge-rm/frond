#include "WebService.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <sstream>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace frondWeb {

namespace {

std::mutex factoryMutex;
FetcherFactory hostFactory;
WebPagesSettings webPages;  // guarded by factoryMutex

std::string Lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
    return out;
}

std::string_view Trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    return text;
}

bool IsAddress(std::string_view host) {
    if (host.find(':') != host.npos || (!host.empty() && host.front() == '[')) return true;
    return !host.empty() && host.find_first_not_of("0123456789.") == host.npos;
}

// Drops "." and ".." segments from a path (query not included).
std::string RemoveDots(std::string_view path) {
    std::vector<std::string_view> segments;
    size_t at = 1;
    bool trailing = false;
    while (at <= path.size()) {
        const auto slash = path.find('/', at);
        const auto segment = path.substr(at, slash == path.npos ? path.npos : slash - at);
        trailing = false;
        if (segment == "..") {
            if (!segments.empty()) segments.pop_back();
            trailing = true;
        } else if (segment == ".") {
            trailing = true;
        } else {
            segments.push_back(segment);
        }
        if (slash == path.npos) break;
        at = slash + 1;
    }
    std::string out;
    for (const auto& segment : segments) out += "/" + std::string(segment);
    if (trailing || out.empty()) out += "/";
    return out;
}

// Spaces and bytes outside ASCII in a path are sent percent-encoded; control bytes are refused.
std::optional<std::string> CleanPath(std::string_view path) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (const char c : path) {
        const auto byte = uint8_t(c);
        if (byte < 0x20 || byte == 0x7f) return std::nullopt;
        if (byte == ' ' || byte > 0x7e) {
            out += '%';
            out += hex[byte >> 4];
            out += hex[byte & 15];
        } else {
            out += c;
        }
    }
    return out;
}

// Days since 1970-01-01 for a Gregorian date.
int64_t DaysFromCivil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + int64_t(doe) - 719468;
}

// A cookie date as RFC 6265 5.1.1 reads it; nullopt when it isn't one.
std::optional<int64_t> ParseCookieDate(std::string_view text) {
    int hour = -1, minute = 0, second = 0, day = -1, month = -1, year = -1;
    static const char* months[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    const auto delimiter = [](char c) {
        return !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == ':');
    };
    size_t at = 0;
    while (at < text.size()) {
        while (at < text.size() && delimiter(text[at])) ++at;
        size_t end = at;
        while (end < text.size() && !delimiter(text[end])) ++end;
        const auto token = text.substr(at, end - at);
        at = end;
        if (token.empty()) continue;
        int a = 0, b = 0, c = 0;
        if (hour < 0 && std::sscanf(std::string(token).c_str(), "%2d:%2d:%2d", &a, &b, &c) == 3) {
            hour = a, minute = b, second = c;
            continue;
        }
        const auto digits = token.find_first_not_of("0123456789");
        if (day < 0 && digits != 0 && token.size() <= 2 && digits == token.npos) {
            day = std::stoi(std::string(token));
            continue;
        }
        if (month < 0 && token.size() >= 3) {
            const auto name = Lower(token.substr(0, 3));
            for (int i = 0; i < 12; ++i)
                if (name == months[i]) month = i + 1;
            if (month > 0) continue;
        }
        if (year < 0 && digits == token.npos && token.size() >= 2 && token.size() <= 4) {
            year = std::stoi(std::string(token));
            if (year >= 70 && year <= 99) year += 1900;
            else if (year < 70) year += 2000;
        }
    }
    if (hour < 0 || day < 1 || day > 31 || month < 0 || year < 1601 || hour > 23 || minute > 59 || second > 59)
        return std::nullopt;
    return DaysFromCivil(year, unsigned(month), unsigned(day)) * 86400 + hour * 3600 + minute * 60 + second;
}

std::string DefaultCookiePath(const std::string& path) {
    const auto query = path.find('?');
    const auto bare = std::string_view(path).substr(0, query);
    const auto slash = bare.rfind('/');
    if (bare.empty() || bare[0] != '/' || slash == 0 || slash == bare.npos) return "/";
    return std::string(bare.substr(0, slash));
}

bool DomainMatch(std::string_view host, std::string_view domain) {
    if (host == domain) return true;
    return host.size() > domain.size() && host.substr(host.size() - domain.size()) == domain &&
           host[host.size() - domain.size() - 1] == '.' && !IsAddress(host);
}

// Domains that anyone can register names under, so no site may set a cookie for them: every single
// label, and the common ones with more, from publicsuffix.org. Sorted, for the binary search.
constexpr std::string_view publicSuffixes[] = {
    "ab.ca", "ac.ae", "ac.at", "ac.bd", "ac.cn", "ac.cr", "ac.cy", "ac.id", "ac.il", "ac.in", "ac.jp", "ac.ke", "ac.kr",
    "ac.lk", "ac.ma", "ac.nz", "ac.rs", "ac.th", "ac.tz", "ac.ug", "ac.uk", "ac.vn", "ac.za", "ac.zm", "ac.zw", "ad.jp",
    "appspot.com", "art.br", "asn.au", "asso.fr", "bc.ca", "bel.tr", "blog.br", "blogspot.com", "br.com", "cn.com",
    "co.ae", "co.at", "co.com", "co.cr", "co.hu", "co.id", "co.il", "co.in", "co.jp", "co.ke", "co.kr", "co.ma",
    "co.nz", "co.rs", "co.th", "co.tz", "co.ug", "co.uk", "co.ve", "co.za", "co.zm", "co.zw", "com.ar", "com.au",
    "com.bd", "com.br", "com.cn", "com.co", "com.cy", "com.do", "com.ec", "com.eg", "com.es", "com.fr", "com.gr",
    "com.hk", "com.lk", "com.mx", "com.my", "com.ng", "com.pe", "com.ph", "com.pk", "com.pl", "com.pt", "com.py",
    "com.ro", "com.ru", "com.sa", "com.sg", "com.tr", "com.tw", "com.ua", "com.ug", "com.uy", "com.ve", "com.vn",
    "com.zm", "cri.nz", "de.com", "eco.br", "ed.cr", "ed.jp", "edu.ar", "edu.au", "edu.bd", "edu.br", "edu.cn",
    "edu.co", "edu.do", "edu.ec", "edu.eg", "edu.es", "edu.gr", "edu.hk", "edu.in", "edu.it", "edu.lk", "edu.mx",
    "edu.my", "edu.ng", "edu.pe", "edu.ph", "edu.pk", "edu.pl", "edu.pt", "edu.py", "edu.rs", "edu.sa", "edu.sg",
    "edu.tr", "edu.tw", "edu.ua", "edu.uy", "edu.ve", "edu.vn", "edu.za", "edu.zm", "eu.com", "fi.cr", "fin.ec",
    "firm.in", "gc.ca", "geek.nz", "gen.in", "gen.nz", "gen.tr", "github.io", "gitlab.io", "go.cr", "go.id", "go.jp",
    "go.ke", "go.kr", "go.th", "go.tz", "go.ug", "gob.ar", "gob.do", "gob.ec", "gob.es", "gob.mx", "gob.pe", "gob.ve",
    "gouv.fr", "gov.ae", "gov.ar", "gov.au", "gov.bd", "gov.br", "gov.cn", "gov.co", "gov.cy", "gov.do", "gov.ec",
    "gov.eg", "gov.gr", "gov.hk", "gov.il", "gov.in", "gov.it", "gov.lk", "gov.ma", "gov.my", "gov.ng", "gov.ph",
    "gov.pk", "gov.pl", "gov.pt", "gov.py", "gov.rs", "gov.sa", "gov.sg", "gov.tr", "gov.tw", "gov.ua", "gov.uk",
    "gov.ve", "gov.vn", "gov.za", "gov.zm", "gov.zw", "govt.nz", "gr.jp", "gub.uy", "gv.at", "health.nz",
    "herokuapp.com", "id.au", "idf.il", "idv.hk", "idv.tw", "in.rs", "in.th", "in.ua", "ind.br", "ind.in", "info.hu",
    "info.pl", "info.ro", "info.ve", "info.vn", "int.ar", "iwi.nz", "jus.br", "k12.il", "k12.tr", "kiev.ua", "kiwi.nz",
    "kyiv.ua", "law.za", "leg.br", "lg.jp", "ltd.uk", "lviv.ua", "maori.nz", "mb.ca", "me.uk", "med.sa", "mi.th",
    "mil.ae", "mil.ar", "mil.br", "mil.cn", "mil.co", "mil.in", "mil.my", "mil.nz", "mil.pe", "mil.ph", "mil.tr",
    "mil.tw", "mil.uy", "mil.za", "mil.zw", "msk.ru", "muni.il", "my.id", "name.my", "name.tr", "name.vn", "nb.ca",
    "ne.jp", "ne.ke", "ne.kr", "ne.tz", "ne.ug", "net.ae", "net.ar", "net.au", "net.bd", "net.br", "net.cn", "net.co",
    "net.cy", "net.do", "net.ec", "net.eg", "net.gr", "net.hk", "net.id", "net.il", "net.in", "net.lk", "net.ma",
    "net.mx", "net.my", "net.ng", "net.nz", "net.pe", "net.ph", "net.pk", "net.pl", "net.py", "net.ru", "net.sa",
    "net.sg", "net.th", "net.tr", "net.tw", "net.ua", "net.uk", "net.uy", "net.ve", "net.vn", "net.za", "net.zm",
    "netlify.app", "nf.ca", "ngo.ph", "nhs.uk", "nic.in", "nl.ca", "nom.co", "nom.es", "nom.fr", "nom.pe", "nom.ro",
    "nom.za", "ns.ca", "nt.ca", "nu.ca", "odessa.ua", "on.ca", "or.at", "or.cr", "or.id", "or.jp", "or.ke", "or.kr",
    "or.th", "or.tz", "or.ug", "org.ae", "org.ar", "org.au", "org.bd", "org.br", "org.cn", "org.co", "org.cy", "org.do",
    "org.ec", "org.eg", "org.es", "org.gr", "org.hk", "org.hu", "org.il", "org.in", "org.lk", "org.ma", "org.mx",
    "org.my", "org.ng", "org.nz", "org.pe", "org.ph", "org.pk", "org.pl", "org.pt", "org.py", "org.ro", "org.rs",
    "org.ru", "org.sa", "org.sg", "org.tr", "org.tw", "org.ua", "org.ug", "org.uk", "org.uy", "org.ve", "org.vn",
    "org.za", "org.zm", "org.zw", "pages.dev", "pe.ca", "pe.kr", "plc.uk", "police.uk", "qc.ca", "re.kr", "res.in",
    "sch.ae", "sch.id", "sch.ng", "sch.sa", "sch.uk", "school.nz", "school.za", "sk.ca", "spb.ru", "uk.com", "uk.net",
    "us.com", "vercel.app", "web.app", "web.id", "web.tr", "web.ve", "web.za", "workers.dev", "yk.ca",
};

bool IsPublicSuffix(std::string_view domain) {
    if (!domain.empty() && domain.back() == '.') domain.remove_suffix(1);
    return domain.find('.') == domain.npos ||
           std::binary_search(std::begin(publicSuffixes), std::end(publicSuffixes), domain);
}

bool PathMatch(std::string_view requestPath, std::string_view cookiePath) {
    const auto bare = requestPath.substr(0, requestPath.find('?'));
    if (bare == cookiePath) return true;
    if (bare.substr(0, cookiePath.size()) != cookiePath) return false;
    return cookiePath.back() == '/' || (bare.size() > cookiePath.size() && bare[cookiePath.size()] == '/');
}

WebReply::Failure FailureFor(FetchResponse::Error error) {
    switch (error) {
        case FetchResponse::Error::none: return WebReply::Failure::none;
        case FetchResponse::Error::network: return WebReply::Failure::network;
        case FetchResponse::Error::noHost: return WebReply::Failure::noHost;
        case FetchResponse::Error::timeout: return WebReply::Failure::timeout;
        case FetchResponse::Error::tooBig: return WebReply::Failure::tooBig;
        case FetchResponse::Error::certificate: return WebReply::Failure::certificate;
        case FetchResponse::Error::cancelled: return WebReply::Failure::cancelled;
        case FetchResponse::Error::badUrl: return WebReply::Failure::badUrl;
        case FetchResponse::Error::blocked: return WebReply::Failure::blocked;
    }
    return WebReply::Failure::network;
}

}  // namespace

void SetHostFetcherFactory(FetcherFactory factory) {
    std::lock_guard<std::mutex> lock(factoryMutex);
    hostFactory = std::move(factory);
}

std::unique_ptr<Fetcher> MakeHostFetcher() {
    std::lock_guard<std::mutex> lock(factoryMutex);
    return hostFactory ? hostFactory() : nullptr;
}

void SetWebPages(WebPagesSettings settings) {
    std::lock_guard<std::mutex> lock(factoryMutex);
    webPages = std::move(settings);
}

WebPagesSettings WebPages() {
    std::lock_guard<std::mutex> lock(factoryMutex);
    return webPages;
}

namespace {

std::optional<std::array<uint8_t, 4>> ParseIpv4(std::string_view text) {
    std::array<uint8_t, 4> out{};
    for (int i = 0; i < 4; ++i) {
        if (i) {
            if (text.empty() || text[0] != '.') return std::nullopt;
            text.remove_prefix(1);
        }
        unsigned value = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        const auto used = size_t(parsed.ptr - text.data());
        if (parsed.ec != std::errc{} || !used || used > 3 || value > 255) return std::nullopt;
        out[i] = uint8_t(value);
        text.remove_prefix(used);
    }
    if (!text.empty()) return std::nullopt;
    return out;
}

bool LocalIpv4(const std::array<uint8_t, 4>& a) {
    return a[0] == 0 || a[0] == 10 || a[0] == 127 || (a[0] == 100 && (a[1] & 0xc0) == 64) ||
           (a[0] == 169 && a[1] == 254) || (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168) ||
           (a[0] == 192 && a[1] == 0 && a[2] == 0) || (a[0] == 198 && (a[1] & 0xfe) == 18) || a[0] >= 224;
}

std::optional<std::array<uint8_t, 16>> ParseIpv6(std::string_view text) {
    if (const auto zone = text.find('%'); zone != text.npos) text = text.substr(0, zone);
    std::array<uint8_t, 16> out{};
    std::vector<uint16_t> head, tail;
    bool gap = false;
    auto* group = &head;
    size_t at = 0;
    if (text.substr(0, 2) == "::") {
        gap = true;
        group = &tail;
        at = 2;
    }
    while (at < text.size()) {
        const auto colon = text.find(':', at);
        const auto part = text.substr(at, colon == text.npos ? text.npos : colon - at);
        if (part.find('.') != part.npos) {
            // An IPv4 tail, as in ::ffff:10.0.0.1.
            const auto v4 = ParseIpv4(part);
            if (!v4 || colon != text.npos) return std::nullopt;
            group->push_back(uint16_t((*v4)[0] << 8 | (*v4)[1]));
            group->push_back(uint16_t((*v4)[2] << 8 | (*v4)[3]));
            at = text.size();
            break;
        }
        unsigned value = 0;
        const auto parsed = std::from_chars(part.data(), part.data() + part.size(), value, 16);
        if (part.empty() || part.size() > 4 || parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size())
            return std::nullopt;
        group->push_back(uint16_t(value));
        if (colon == text.npos) break;
        at = colon + 1;
        if (at < text.size() && text[at] == ':') {
            if (gap) return std::nullopt;
            gap = true;
            group = &tail;
            ++at;
        } else if (at == text.size()) {
            return std::nullopt;
        }
    }
    const size_t groups = head.size() + tail.size();
    if (groups > 8 || (!gap && groups != 8) || (gap && groups == 8)) return std::nullopt;
    for (size_t i = 0; i < head.size(); ++i) out[2 * i] = uint8_t(head[i] >> 8), out[2 * i + 1] = uint8_t(head[i]);
    for (size_t i = 0; i < tail.size(); ++i) {
        const size_t g = 8 - tail.size() + i;
        out[2 * g] = uint8_t(tail[i] >> 8), out[2 * g + 1] = uint8_t(tail[i]);
    }
    return out;
}

}  // namespace

bool IsLocalAddress(std::string_view address) {
    if (address.size() >= 2 && address.front() == '[' && address.back() == ']')
        address = address.substr(1, address.size() - 2);
    if (const auto v4 = ParseIpv4(address)) return LocalIpv4(*v4);
    const auto v6 = ParseIpv6(address);
    if (!v6) return false;
    const auto& a = *v6;
    const bool zeroTo10 = std::all_of(a.begin(), a.begin() + 10, [](uint8_t b) { return b == 0; });
    // IPv4-mapped (::ffff:a.b.c.d) and the old IPv4-compatible (::a.b.c.d) forms.
    if (zeroTo10 && ((a[10] == 0xff && a[11] == 0xff) || (a[10] == 0 && a[11] == 0)))
        if (a[10] || a[12] || a[13] || a[14] || a[15] > 1) return LocalIpv4({a[12], a[13], a[14], a[15]});
    if (zeroTo10 && !a[10] && !a[11] && !a[12] && !a[13] && !a[14] && a[15] <= 1) return true;  // :: and ::1
    if ((a[0] & 0xfe) == 0xfc) return true;                // fc00::/7 unique local
    if (a[0] == 0xfe && (a[1] & 0xc0) == 0x80) return true;  // fe80::/10 link-local
    if (a[0] == 0xfe && (a[1] & 0xc0) == 0xc0) return true;  // fec0::/10 old site-local
    if (a[0] == 0xff) return true;                         // multicast
    // NAT64 (64:ff9b::/96) and 6to4 (2002::/16) carry an IPv4 address.
    if (a[0] == 0 && a[1] == 0x64 && a[2] == 0xff && a[3] == 0x9b && std::all_of(a.begin() + 4, a.begin() + 12, [](uint8_t b) { return b == 0; }))
        return LocalIpv4({a[12], a[13], a[14], a[15]});
    if (a[0] == 0x20 && a[1] == 0x02) return LocalIpv4({a[2], a[3], a[4], a[5]});
    return false;
}

std::optional<Url> Url::Parse(std::string_view text) {
    text = Trim(text);
    const auto colon = text.find("://");
    if (colon == text.npos) return std::nullopt;
    Url url;
    url.scheme = Lower(text.substr(0, colon));
    if (url.scheme != "http" && url.scheme != "https") return std::nullopt;
    auto rest = text.substr(colon + 3);
    rest = rest.substr(0, rest.find('#'));
    const auto authorityEnd = rest.find_first_of("/?");
    const auto authority = rest.substr(0, authorityEnd);
    if (authority.empty() || authority.find('@') != authority.npos) return std::nullopt;
    std::string_view host = authority, port;
    if (authority.front() == '[') {
        const auto close = authority.find(']');
        if (close == authority.npos) return std::nullopt;
        host = authority.substr(0, close + 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') return std::nullopt;
            port = authority.substr(close + 2);
        }
        if (host.find_first_not_of("[]0123456789abcdefABCDEF:.") != host.npos) return std::nullopt;
    } else {
        const auto portColon = authority.find(':');
        if (portColon != authority.npos) {
            host = authority.substr(0, portColon);
            port = authority.substr(portColon + 1);
        }
        if (host.empty() ||
            host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") != host.npos)
            return std::nullopt;
    }
    url.host = Lower(host);
    url.port = url.scheme == "https" ? 443 : 80;
    if (!port.empty()) {
        int value = 0;
        const auto parsed = std::from_chars(port.data(), port.data() + port.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != port.data() + port.size() || value < 1 || value > 65535)
            return std::nullopt;
        url.port = value;
    }
    std::string path(authorityEnd == rest.npos ? std::string_view{} : rest.substr(authorityEnd));
    if (path.empty() || path[0] == '?') path.insert(0, "/");
    const auto query = path.find('?');
    auto clean = CleanPath(RemoveDots(std::string_view(path).substr(0, query)) +
                           (query == path.npos ? std::string() : path.substr(query)));
    if (!clean) return std::nullopt;
    url.path = std::move(*clean);
    return url;
}

std::optional<Url> Url::Resolve(std::string_view reference) const {
    reference = Trim(reference);
    reference = reference.substr(0, reference.find('#'));
    const auto colon = reference.find(':');
    const auto firstSlash = reference.find_first_of("/?");
    if (colon != reference.npos && (firstSlash == reference.npos || colon < firstSlash)) return Parse(reference);
    if (reference.substr(0, 2) == "//") return Parse(scheme + ":" + std::string(reference));
    Url out = *this;
    const auto query = path.find('?');
    const std::string bare = path.substr(0, query);
    std::string joined;
    if (reference.empty()) return out;
    if (reference[0] == '/') joined = std::string(reference);
    else if (reference[0] == '?') joined = bare + std::string(reference);
    else joined = bare.substr(0, bare.rfind('/') + 1) + std::string(reference);
    const auto joinedQuery = joined.find('?');
    auto clean = CleanPath(RemoveDots(std::string_view(joined).substr(0, joinedQuery)) +
                           (joinedQuery == joined.npos ? std::string() : joined.substr(joinedQuery)));
    if (!clean) return std::nullopt;
    out.path = std::move(*clean);
    return out;
}

std::string Url::Text() const {
    std::string out = scheme + "://" + host;
    if (!DefaultPort()) out += ":" + std::to_string(port);
    return out + path;
}

CookieJar::CookieJar(Clock clock) : clock(std::move(clock)) {}

int64_t CookieJar::Now() const {
    if (clock) return clock();
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void CookieJar::Expire() {
    const auto now = Now();
    cookies.erase(std::remove_if(cookies.begin(), cookies.end(),
                                 [&](const Cookie& c) { return c.expires >= 0 && c.expires <= now; }),
                  cookies.end());
}

void CookieJar::Store(const Url& url, std::string_view setCookie) {
    if (setCookie.size() > maxCookieSize) return;
    auto semicolon = setCookie.find(';');
    const auto pair = setCookie.substr(0, semicolon);
    const auto equals = pair.find('=');
    if (equals == pair.npos) return;
    Cookie cookie;
    cookie.name = std::string(Trim(pair.substr(0, equals)));
    cookie.value = std::string(Trim(pair.substr(equals + 1)));
    if (cookie.name.empty()) return;
    std::optional<int64_t> maxAge, expires;
    std::string domain, path;
    auto attributes = semicolon == setCookie.npos ? std::string_view{} : setCookie.substr(semicolon + 1);
    while (!attributes.empty()) {
        semicolon = attributes.find(';');
        const auto attribute = attributes.substr(0, semicolon);
        attributes = semicolon == attributes.npos ? std::string_view{} : attributes.substr(semicolon + 1);
        const auto attributeEquals = attribute.find('=');
        const auto name = Lower(Trim(attribute.substr(0, attributeEquals)));
        const auto value = attributeEquals == attribute.npos ? std::string_view{} : Trim(attribute.substr(attributeEquals + 1));
        if (name == "expires") {
            expires = ParseCookieDate(value);
        } else if (name == "max-age") {
            int64_t seconds = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), seconds);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) maxAge = seconds;
        } else if (name == "domain") {
            domain = Lower(value);
            if (!domain.empty() && domain[0] == '.') domain.erase(0, 1);
        } else if (name == "path") {
            if (!value.empty() && value[0] == '/') path = std::string(value);
        } else if (name == "secure") {
            cookie.secure = true;
        }
    }
    const auto now = Now();
    if (maxAge) cookie.expires = *maxAge <= 0 ? 0 : now + std::min<int64_t>(*maxAge, int64_t(400) * 86400);
    else if (expires) cookie.expires = std::max<int64_t>(*expires, 0);
    if (domain.empty() || domain == url.host) {
        cookie.domain = url.host;
        cookie.hostOnly = true;
    } else {
        if (IsPublicSuffix(domain) || IsAddress(url.host) || !DomainMatch(url.host, domain)) return;
        cookie.domain = domain;
        cookie.hostOnly = false;
    }
    if (cookie.secure && url.scheme != "https") return;
    cookie.path = path.empty() ? DefaultCookiePath(url.path) : path;
    cookie.order = ++made;
    const auto same = std::find_if(cookies.begin(), cookies.end(), [&](const Cookie& c) {
        return c.name == cookie.name && c.domain == cookie.domain && c.path == cookie.path && c.hostOnly == cookie.hostOnly;
    });
    if (same != cookies.end()) {
        cookie.order = same->order;
        cookies.erase(same);
    }
    ++changes;
    if (cookie.expires >= 0 && cookie.expires <= now) return;
    cookies.push_back(std::move(cookie));
    Expire();
    KeepCaps(cookies.back().domain);
}

void CookieJar::KeepCaps(const std::string& domain) {
    const auto added = domain;
    const auto oldest = [&](bool sameDomain) {
        auto pick = cookies.end();
        for (auto it = cookies.begin(); it != cookies.end(); ++it)
            if ((!sameDomain || it->domain == added) && (pick == cookies.end() || it->order < pick->order)) pick = it;
        return pick;
    };
    while (size_t(std::count_if(cookies.begin(), cookies.end(), [&](const Cookie& c) { return c.domain == added; })) >
           maxPerDomain)
        cookies.erase(oldest(true));
    while (cookies.size() > maxCookies) cookies.erase(oldest(false));
}

// One cookie a line: domain, host-only, path, secure, expiry (seconds since 1970), name, value,
// separated by tabs. Cookies holding a tab or line break aren't saved.
std::string CookieJar::Save() const {
    std::vector<const Cookie*> kept;
    const auto now = Now();
    for (const auto& cookie : cookies) {
        if (cookie.expires < 0 || cookie.expires <= now) continue;
        bool plain = true;
        for (const auto* text : {&cookie.name, &cookie.value, &cookie.domain, &cookie.path})
            if (text->find_first_of("\t\r\n") != std::string::npos) plain = false;
        if (plain) kept.push_back(&cookie);
    }
    std::stable_sort(kept.begin(), kept.end(), [](const Cookie* a, const Cookie* b) { return a->order < b->order; });
    std::string out = "# Frond cookies 1\n";
    for (const auto* c : kept)
        out += c->domain + "\t" + (c->hostOnly ? "1" : "0") + "\t" + c->path + "\t" + (c->secure ? "1" : "0") + "\t" +
               std::to_string(c->expires) + "\t" + c->name + "\t" + c->value + "\n";
    return out;
}

void CookieJar::Load(std::string_view text) {
    const auto now = Now();
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == text.npos ? std::string_view{} : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty() || line[0] == '#' || line.size() > maxCookieSize + 512) continue;
        std::vector<std::string_view> fields;
        while (fields.size() < 6) {
            const auto tab = line.find('\t');
            if (tab == line.npos) break;
            fields.push_back(line.substr(0, tab));
            line.remove_prefix(tab + 1);
        }
        if (fields.size() != 6) continue;
        fields.push_back(line);
        Cookie cookie;
        cookie.domain = Lower(fields[0]);
        cookie.hostOnly = fields[1] == "1";
        cookie.path = std::string(fields[2]);
        cookie.secure = fields[3] == "1";
        const auto parsed = std::from_chars(fields[4].data(), fields[4].data() + fields[4].size(), cookie.expires);
        cookie.name = std::string(fields[5]);
        cookie.value = std::string(fields[6]);
        if (parsed.ec != std::errc{} || parsed.ptr != fields[4].data() + fields[4].size() || cookie.expires <= now ||
            cookie.domain.empty() || (!cookie.hostOnly && IsPublicSuffix(cookie.domain)) || cookie.name.empty() || cookie.path.empty() || cookie.path[0] != '/' ||
            cookie.name.size() + cookie.value.size() > maxCookieSize ||
            (fields[1] != "0" && fields[1] != "1") || (fields[3] != "0" && fields[3] != "1"))
            continue;
        cookies.erase(std::remove_if(cookies.begin(), cookies.end(), [&](const Cookie& c) {
                          return c.name == cookie.name && c.domain == cookie.domain && c.path == cookie.path &&
                                 c.hostOnly == cookie.hostOnly;
                      }),
                      cookies.end());
        cookie.order = ++made;
        cookies.push_back(std::move(cookie));
        KeepCaps(cookies.back().domain);
    }
    ++changes;
}

std::string CookieJar::Header(const Url& url) const {
    const auto now = Now();
    std::vector<const Cookie*> matching;
    for (const auto& cookie : cookies) {
        if (cookie.expires >= 0 && cookie.expires <= now) continue;
        if (cookie.hostOnly ? url.host != cookie.domain : !DomainMatch(url.host, cookie.domain)) continue;
        if (!PathMatch(url.path, cookie.path)) continue;
        if (cookie.secure && url.scheme != "https") continue;
        matching.push_back(&cookie);
    }
    std::stable_sort(matching.begin(), matching.end(), [](const Cookie* a, const Cookie* b) {
        return a->path.size() != b->path.size() ? a->path.size() > b->path.size() : a->order < b->order;
    });
    std::string out;
    for (const auto* cookie : matching) {
        if (!out.empty()) out += "; ";
        out += cookie->name + "=" + cookie->value;
    }
    return out;
}

WebService::WebService(std::unique_ptr<Fetcher> fetcher, Limits limits, CookieJar::Clock clock)
    : limits(limits), fetcher(std::move(fetcher)), jar(std::move(clock)) {}

WebService::~WebService() {
    std::deque<std::shared_ptr<WebJob>> left;
    {
        std::lock_guard<std::mutex> lock(mutex);
        stopping = true;
        left.swap(queue);
        if (current) current->Cancel();
    }
    wake.notify_all();
    if (worker.joinable()) worker.join();
    // Jobs that never started are answered so nobody waits on them.
    for (auto& job : left) {
        job->Cancel();
        job->reply.failure = WebReply::Failure::cancelled;
        Finish(*job);
    }
}

std::shared_ptr<WebJob> WebService::Submit(WebRequest request, std::function<void(WebReply&)> transcode) {
    auto job = std::make_shared<WebJob>();
    job->request = std::move(request);
    job->transcode = std::move(transcode);
    job->reply.url = job->request.url;
    if (!fetcher) {
        job->reply.failure = WebReply::Failure::noFetcher;
        Finish(*job);
        return job;
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!stopping && queue.size() < limits.maxQueued) {
            if (!worker.joinable()) worker = std::thread(&WebService::Run, this);
            queue.push_back(job);
            wake.notify_one();
            return job;
        }
    }
    job->reply.failure = WebReply::Failure::busy;
    Finish(*job);
    return job;
}

void WebService::SetCookieFile(std::string path) { cookieFile = std::move(path); }

void WebService::LoadCookies() {
    if (cookieFile.empty()) return;
    std::ifstream in(cookieFile, std::ios::binary);
    if (in) {
        std::ostringstream text;
        text << in.rdbuf();
        // A sane jar is far smaller; anything bigger isn't ours.
        if (text.str().size() <= 4 * 1024 * 1024) jar.Load(text.str());
    }
    savedChanges = jar.Changes();
}

void WebService::SaveCookies() {
    if (cookieFile.empty() || jar.Changes() == savedChanges) return;
    savedChanges = jar.Changes();
    const auto text = jar.Save();
    if (text.find('\n') + 1 == text.size()) {
        std::remove(cookieFile.c_str());
        return;
    }
    const auto temporary = cookieFile + ".new";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) return;
#ifndef _WIN32
        chmod(temporary.c_str(), 0600);
#endif
        out << text;
        if (!out.flush()) {
            out.close();
            std::remove(temporary.c_str());
            return;
        }
    }
#ifdef _WIN32
    std::remove(cookieFile.c_str());
#endif
    std::rename(temporary.c_str(), cookieFile.c_str());
}

void WebService::Run() {
    LoadCookies();
    for (;;) {
        std::shared_ptr<WebJob> job;
        {
            std::unique_lock<std::mutex> lock(mutex);
            wake.wait(lock, [this] { return stopping || !queue.empty(); });
            if (stopping) return;
            job = std::move(queue.front());
            queue.pop_front();
            current = job;
        }
        if (job->cancelled.load(std::memory_order_relaxed)) job->reply.failure = WebReply::Failure::cancelled;
        else Process(*job);
        SaveCookies();
        Finish(*job);
        std::lock_guard<std::mutex> lock(mutex);
        current.reset();
    }
}

void WebService::Finish(WebJob& job) {
    if (job.transcode) job.transcode(job.reply);
    job.done.store(true, std::memory_order_release);
}

void WebService::SplitContentType(std::string_view value, std::string& type, std::string& charset) {
    const auto semicolon = value.find(';');
    type = Lower(Trim(value.substr(0, semicolon)));
    charset.clear();
    auto rest = semicolon == value.npos ? std::string_view{} : value.substr(semicolon + 1);
    while (!rest.empty()) {
        const auto next = rest.find(';');
        const auto parameter = Trim(rest.substr(0, next));
        rest = next == rest.npos ? std::string_view{} : rest.substr(next + 1);
        const auto equals = parameter.find('=');
        if (equals == parameter.npos || Lower(Trim(parameter.substr(0, equals))) != "charset") continue;
        auto name = Trim(parameter.substr(equals + 1));
        if (name.size() >= 2 && name.front() == '"' && name.back() == '"') name = name.substr(1, name.size() - 2);
        charset = Lower(name);
    }
}

void WebService::Process(WebJob& job) {
    const auto& request = job.request;
    auto& reply = job.reply;
    const auto deadline = std::chrono::steady_clock::now() + limits.time;
    if (request.method != "GET" && request.method != "POST") {
        reply.failure = WebReply::Failure::badMethod;
        return;
    }
    auto url = Url::Parse(request.url);
    if (!url) {
        reply.failure = WebReply::Failure::badUrl;
        return;
    }
    if (request.clearCookies) jar.Clear();
    std::string method = request.method, body = request.body;
    const std::string firstHost = url->host;
    for (int hop = 0;; ++hop) {
        if (job.cancelled.load(std::memory_order_relaxed)) {
            reply.failure = WebReply::Failure::cancelled;
            return;
        }
        reply.url = url->Text();
        if (blockLocal && (IsLocalAddress(url->host) || url->host == "localhost" ||
                           (url->host.size() > 10 && url->host.compare(url->host.size() - 10, 10, ".localhost") == 0))) {
            reply.failure = WebReply::Failure::blocked;
            return;
        }
        FetchRequest fetch{method, reply.url, {}, method == "POST" ? body : std::string(), blockLocal};
        for (const auto& [name, value] : request.headers) {
            const auto lower = Lower(name);
            // The guest's credentials only go to the host it typed them for.
            if ((lower == "authorization" && url->host != firstHost) || (lower == "content-type" && method != "POST") ||
                lower == "cookie" || lower == "host" || lower == "content-length")
                continue;
            fetch.headers.emplace_back(name, value);
        }
        if (request.useCookies) {
            auto cookie = jar.Header(*url);
            if (!cookie.empty()) fetch.headers.emplace_back("Cookie", std::move(cookie));
        }
        auto response = fetcher->Fetch(fetch, FetchLimits{limits.maxBody, deadline, &job.cancelled});
        if (response.error != FetchResponse::Error::none) {
            reply.failure = FailureFor(response.error);
            reply.detail = std::move(response.detail);
            return;
        }
        if (request.useCookies)
            for (const auto& [name, value] : response.headers)
                if (name == "set-cookie") jar.Store(*url, value);
        const int status = response.status;
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            const auto location = std::find_if(response.headers.begin(), response.headers.end(),
                                               [](const auto& header) { return header.first == "location"; });
            if (location != response.headers.end()) {
                if (hop >= limits.maxRedirects) {
                    reply.failure = WebReply::Failure::redirects;
                    return;
                }
                auto next = url->Resolve(location->second);
                if (!next) {
                    reply.failure = WebReply::Failure::badUrl;
                    reply.detail = location->second.substr(0, 200);
                    return;
                }
                if (status == 303 || ((status == 301 || status == 302) && method == "POST")) {
                    method = "GET";
                    body.clear();
                }
                url = std::move(next);
                continue;
            }
        }
        reply.status = status;
        for (const auto& [name, value] : response.headers)
            if (name == "content-type") SplitContentType(value, reply.contentType, reply.charset);
        reply.headers = std::move(response.headers);
        reply.body = std::move(response.body);
        return;
    }
}

}  // namespace frondWeb
