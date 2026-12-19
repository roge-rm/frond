#include "WebService.h"

#include <algorithm>
#include <charconv>
#include <cstdio>

namespace frondWeb {

namespace {

std::mutex factoryMutex;
FetcherFactory hostFactory;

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
        // No public suffix list: a domain cookie needs at least two labels and has to cover the host.
        if (domain.find('.') == domain.npos || IsAddress(url.host) || !DomainMatch(url.host, domain)) return;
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
    if (cookie.expires >= 0 && cookie.expires <= now) return;
    cookies.push_back(std::move(cookie));
    Expire();
    const auto& added = cookies.back().domain;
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

void WebService::Run() {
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
        FetchRequest fetch{method, reply.url, {}, method == "POST" ? body : std::string()};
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
