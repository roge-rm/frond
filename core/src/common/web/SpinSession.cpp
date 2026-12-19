#include "SpinSession.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>

namespace frondWeb {

namespace {

constexpr size_t headerLimit = 16 * 1024;
constexpr size_t bodyLimit = 1024 * 1024;

// WMLC as Blazer 2 reads it: WBXML 1.2, WML 1.3, ISO-8859-1, inline strings only. Tag and
// attribute codes are as measured on Blazer 2.1.4; 0x94 and 0x95 are SPIN's own meta attributes.
namespace wml {
constexpr uint8_t deck = 0x3f, card = 0x27, p = 0x20, a = 0x1c, br = 0x26, b = 0x24, meta = 0x30, head = 0x2c;
constexpr uint8_t id = 0x55, title = 0x36, href = 0x4a, content = 0x0d;
constexpr uint8_t session = 0x94, lifetime = 0x95;  // meta attributes Blazer stores
}  // namespace wml

class Wmlc {
   public:
    Wmlc() { out = {0x02, 0x08, 0x04, 0x00}; }
    // Opens a tag; attributes as (code, value) with value empty for a bare code.
    Wmlc& Open(uint8_t tag, std::initializer_list<std::pair<uint8_t, std::string_view>> attributes = {},
               bool content = true) {
        out.push_back(char(tag | (attributes.size() ? 0x80 : 0) | (content ? 0x40 : 0)));
        for (const auto& [code, value] : attributes) {
            out.push_back(char(code));
            if (!value.empty()) String(value);
        }
        if (attributes.size()) out.push_back(0x01);
        return *this;
    }
    Wmlc& Empty(uint8_t tag, std::initializer_list<std::pair<uint8_t, std::string_view>> attributes = {}) {
        return Open(tag, attributes, false);
    }
    Wmlc& Close() {
        out.push_back(0x01);
        return *this;
    }
    Wmlc& Text(std::string_view text) {
        if (!text.empty()) String(text);
        return *this;
    }
    Wmlc& EmptyString() {
        out.append("\x03\x00", 2);
        return *this;
    }
    std::string Take() { return std::move(out); }

   private:
    void String(std::string_view text) {
        out.push_back(0x03);
        for (char c : text) out.push_back(c ? c : ' ');
        out.push_back(0x00);
    }
    std::string out;
};

std::string Response(std::string_view type, const std::string& body) {
    std::string out = "HTTP/1.1 200 OK\r\ncontent-type: ";
    out += type;
    out += "\r\ncontent-length: " + std::to_string(body.size()) + "\r\n\r\n";
    out += body;
    return out;
}

std::string Lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
    return out;
}

std::string_view Trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

bool IsHome(std::string_view url) {
    if (url == SpinSession::homeUrl) return true;
    if (url.substr(0, 4) != "kwd:") return false;
    const auto word = url.substr(4);
    // Home on the Treo 300, 270 and 180.
    return word == "sprint2" || word == "cingular" || word == "home" || word.substr(0, 5) == "home_";
}

}  // namespace

bool SpinRequestReader::Feed(const char* data, size_t size) {
    if (broken) return false;
    buffer.append(data, size);
    const auto end = buffer.find("\r\n\r\n");
    if ((end == buffer.npos && buffer.size() > headerLimit) || (end != buffer.npos && end > headerLimit))
        broken = true;
    return !broken;
}

bool SpinRequestReader::Next(SpinRequest& request) {
    if (broken) return false;
    const auto end = buffer.find("\r\n\r\n");
    if (end == buffer.npos) return false;
    const std::string_view head(buffer.data(), end);
    const auto lineEnd = head.find("\r\n");
    const auto line = head.substr(0, lineEnd);
    const auto space = line.find(' ');
    const auto second = space == line.npos ? line.npos : line.find(' ', space + 1);
    if (second == line.npos) {
        broken = true;
        return false;
    }
    SpinRequest out;
    out.method = std::string(line.substr(0, space));
    out.path = std::string(line.substr(space + 1, second - space - 1));
    size_t length = 0;
    auto rest = lineEnd == head.npos ? std::string_view{} : head.substr(lineEnd + 2);
    while (!rest.empty()) {
        const auto newline = rest.find("\r\n");
        const auto field = rest.substr(0, newline);
        rest = newline == rest.npos ? std::string_view{} : rest.substr(newline + 2);
        const auto colon = field.find(':');
        if (colon == field.npos) continue;
        auto name = Lower(Trim(field.substr(0, colon)));
        const auto value = Trim(field.substr(colon + 1));
        if (name == "content-length") {
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), length);
            if (parsed.ec != std::errc{} || length > bodyLimit) {
                broken = true;
                return false;
            }
        }
        out.headers[std::move(name)] = std::string(value);
    }
    if (buffer.size() - end - 4 < length) return false;
    out.body = buffer.substr(end + 4, length);
    buffer.erase(0, end + 4 + length);
    request = std::move(out);
    return true;
}

SpinSession::SpinSession(std::shared_ptr<WebService> web) : web(std::move(web)) {
    log = std::getenv("FROND_SPIN_LOG") != nullptr;
    // Test only: Home fetches this URL instead of showing the start page.
    if (const char* url = std::getenv("FROND_SPIN_HOME")) home = url;
}

SpinTarget SpinSession::Parse(std::string_view path) {
    SpinTarget target;
    if (path.size() < 2 || path[0] != '/') return target;
    const auto slash = path.find('/', 1);
    if (slash == path.npos) return target;
    std::string_view params = path.substr(1, slash - 1);
    const auto rest = path.substr(slash + 1);
    std::map<std::string_view, std::string_view> values;
    while (!params.empty()) {
        const auto amp = params.find('&');
        const auto pair = params.substr(0, amp);
        params = amp == params.npos ? std::string_view{} : params.substr(amp + 1);
        const auto equals = pair.find('=');
        if (equals != pair.npos) values[pair.substr(0, equals)] = pair.substr(equals + 1);
    }
    const auto has = [&](std::string_view key) { return values.count(key) != 0; };
    if (!has("c")) {
        if (has("a") && values["a"] == "1" && rest.substr(0, 5) == "cert/") target.kind = SpinTarget::Kind::registration;
        else if (has("a") && values["a"] == "0") target.kind = SpinTarget::Kind::sessionStart;
        return target;
    }
    if (has("k")) {
        target.clearCookies = values["k"].find('c') != std::string_view::npos;
        target.noCookies = values["k"].find('n') != std::string_view::npos;
    }
    target.acceptedAlert = has("s") && values["s"] == "0";

    // http/80/host/path, https/443/host/path or kwd/0/word/
    const auto first = rest.find('/');
    const auto second = first == rest.npos ? rest.npos : rest.find('/', first + 1);
    if (second == rest.npos) return target;
    const auto scheme = rest.substr(0, first);
    const auto port = rest.substr(first + 1, second - first - 1);
    auto location = rest.substr(second + 1);
    if (scheme == "kwd") {
        if (!location.empty() && location.back() == '/') location.remove_suffix(1);
        if (location.empty()) return target;
        target.url = "kwd:" + std::string(location);
    } else if (scheme == "http" || scheme == "https") {
        const auto hostEnd = location.find_first_of("/?");
        const auto host = location.substr(0, hostEnd);
        if (host.empty()) return target;
        target.url = std::string(scheme) + "://" + std::string(host);
        if (!((scheme == "http" && port == "80") || (scheme == "https" && port == "443")))
            target.url += ":" + std::string(port);
        if (hostEnd == location.npos || location[hostEnd] == '?') target.url += "/";
        if (hostEnd != location.npos) target.url += location.substr(hostEnd);
    } else {
        return target;
    }
    target.kind = SpinTarget::Kind::page;
    return target;
}

std::string SpinSession::Registration() {
    // Four items, each a 32-bit big-endian length and the bytes. Blazer stores them as strings,
    // so each ends in a 0 that the length counts. Items: user token t, plain key, secure key,
    // and a fourth one Blazer keeps without using.
    std::string out;
    for (std::string_view item : {"frond", "frond-plain", "frond-secure", "frond"}) {
        const uint32_t length = uint32_t(item.size() + 1);
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(char(length >> shift));
        out += item;
        out.push_back('\0');
    }
    return out;
}

std::string SpinSession::SessionDeck(std::string_view session, int minutes) {
    // Blazer stores the session and its lifetime from the meta tags and reloads the page it
    // wanted at once. The card is drawn for a moment, so it stays empty.
    const auto lifetime = std::to_string(minutes);
    Wmlc deck;
    deck.Open(wml::deck)
        .Open(wml::head)
        .Empty(wml::meta, {{wml::session, {}}, {wml::content, session}})
        .Empty(wml::meta, {{wml::lifetime, {}}, {wml::content, lifetime}})
        .Close()
        .Open(wml::card, {{wml::id, "s"}})
        .Open(wml::p)
        .EmptyString()
        .Close()
        .Close()
        .Close();
    return deck.Take();
}

std::string SpinSession::StartPage() {
    Wmlc deck;
    deck.Open(wml::deck)
        .Open(wml::card, {{wml::id, "home"}, {wml::title, "Frond"}})
        .Open(wml::p)
        .Open(wml::b)
        .Text("Frond start page")
        .Close()
        .Empty(wml::br)
        .Text("Enter a web address to open a page.")
        .Close()
        .Close()
        .Close();
    return deck.Take();
}

std::string SpinSession::ErrorPage(std::string_view title, std::string_view detail, std::string_view url) {
    Wmlc deck;
    deck.Open(wml::deck)
        .Open(wml::card, {{wml::id, "error"}, {wml::title, "Frond"}})
        .Open(wml::p)
        .Open(wml::b)
        .Text(title)
        .Close()
        .Empty(wml::br)
        .Text(detail);
    if (!url.empty()) deck.Empty(wml::br).Text(url.substr(0, 200));
    deck.Close().Close().Close();
    return deck.Take();
}

std::string SpinAnswer::Take() {
    if (!job) return std::move(reply);
    const auto& web = job->Reply();
    auto out = SpinSession::HttpReply(web, url);
    if (log)
        std::fprintf(stderr, "SPIN reply %d %s %zu %s\n", web.status, web.outType.c_str(), web.outBody.size(),
                     web.url.c_str());
    job.reset();
    return out;
}

void SpinSession::Transcode(WebReply& reply) {
    using Failure = WebReply::Failure;
    reply.outType = "text/vnd.wap.wmlc";
    const auto error = [&](std::string_view title, std::string_view detail) {
        reply.outBody = ErrorPage(title, detail, reply.url);
    };
    switch (reply.failure) {
        case Failure::none: break;
        case Failure::busy: return error("Page not loaded", "Frond is still loading other pages.");
        case Failure::noFetcher: return error("Page not loaded", "This version of Frond can't fetch web pages.");
        case Failure::badUrl: return error("Page not loaded", "Frond can't open that address.");
        case Failure::badMethod: return error("Page not loaded", "Blazer asked for something Frond doesn't know.");
        case Failure::noHost: return error("Site not found", "Frond couldn't find the site's address.");
        case Failure::network: return error("Site not reached", reply.detail.empty() ? "The connection failed." : reply.detail);
        case Failure::timeout: return error("Page not loaded", "The site took too long to answer.");
        case Failure::tooBig: return error("Page not loaded", "The page is too big.");
        case Failure::certificate: return error("Secure page not loaded", "The site's certificate isn't valid.");
        case Failure::redirects: return error("Page not loaded", "The site redirected too many times.");
        case Failure::cancelled: return error("Page not loaded", "The request was stopped.");
    }
    const bool authenticate = reply.status == 401 &&
        std::any_of(reply.headers.begin(), reply.headers.end(), [](const auto& h) { return h.first == "www-authenticate"; });
    if (reply.status >= 400 && !authenticate)
        return error("Page not loaded", "The site answered " + std::to_string(reply.status) + ".");
    if (reply.status != 401 && (reply.status < 200 || reply.status >= 300 || reply.body.empty()))
        return error("Page not loaded", "The site sent no page.");
    // Blazer's own types as they are; HTML and WML are compiled in M4, images converted in M5.
    if (reply.contentType == "text/vnd.wap.wmlc" || reply.contentType == "image/vnd.palm.pbmp") {
        reply.outType = reply.contentType;
        reply.outBody = std::move(reply.body);
        return;
    }
    std::string title;
    if (reply.contentType == "text/html" || reply.contentType == "application/xhtml+xml") {
        std::string lower(reply.body.substr(0, 64 * 1024));
        for (auto& c : lower)
            if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
        const auto open = lower.find("<title");
        const auto start = open == lower.npos ? lower.npos : lower.find('>', open);
        const auto end = start == lower.npos ? lower.npos : lower.find("</title", start);
        if (end != lower.npos) {
            for (char c : reply.body.substr(start + 1, std::min<size_t>(end - start - 1, 80))) {
                const auto byte = uint8_t(c);
                if (byte < 0x20) c = ' ';
                else if (byte > 0x7e) c = '?';
                if (c != ' ' || (!title.empty() && title.back() != ' ')) title += c;
            }
            while (!title.empty() && title.back() == ' ') title.pop_back();
        }
    }
    reply.outBody = ErrorPage(title.empty() ? "Page loaded" : title,
                              "Frond can't show " + (reply.contentType.empty() ? std::string("this") : reply.contentType) +
                                  " pages yet.",
                              reply.url);
}

std::string SpinSession::HttpReply(const WebReply& reply, std::string_view url) {
    std::string out = "HTTP/1.1 200 OK\r\n";
    if (reply.failure == WebReply::Failure::none && reply.status == 401) {
        // Blazer asks for a name and password and sends the request again with Authorization.
        out = "HTTP/1.1 401 Unauthorized\r\n";
        for (const auto& [name, value] : reply.headers)
            if (name == "www-authenticate") out += "www-authenticate: " + value + "\r\n";
    }
    out += "content-type: " + reply.outType + "\r\n";
    // After redirects, the address Blazer shows and resolves links against.
    if (!reply.url.empty() && reply.url != url) out += "content-location: " + reply.url + "\r\n";
    out += "content-length: " + std::to_string(reply.outBody.size()) + "\r\n\r\n";
    out += reply.outBody;
    return out;
}

SpinAnswer SpinSession::Page(const SpinTarget& target, const SpinRequest& request) {
    SpinAnswer answer;
    answer.url = target.url;
    answer.log = log;
    std::string url = target.url;
    if (IsHome(url)) {
        if (home.empty()) {
            answer.reply = Response("text/vnd.wap.wmlc", StartPage());
            return answer;
        }
        url = home;
    } else if (url.substr(0, 4) == "kwd:") {
        answer.reply =
            Response("text/vnd.wap.wmlc", ErrorPage("Page not loaded", "Frond doesn't look up keywords.", target.url));
        return answer;
    }
    if (!web) web = std::make_shared<WebService>(MakeHostFetcher());
    WebRequest fetch;
    fetch.method = request.method;
    fetch.url = url;
    fetch.body = request.body;
    fetch.useCookies = !target.noCookies;
    fetch.clearCookies = target.clearCookies;
    // A plain set of headers: Blazer's user agent and language, its credentials after a 401 and
    // a form's type. Nothing that names the device or the user (x-blazer-mid, x-wap-profile).
    fetch.headers.emplace_back("Accept", "text/vnd.wap.wmlc, text/vnd.wap.wml, text/html;q=0.9, image/*;q=0.8, */*;q=0.5");
    for (const char* name : {"user-agent", "accept-language", "authorization", "content-type"}) {
        const auto found = request.headers.find(name);
        if (found != request.headers.end() && !found->second.empty()) fetch.headers.emplace_back(name, found->second);
    }
    answer.job = web->Submit(std::move(fetch), Transcode);
    return answer;
}

SpinAnswer SpinSession::Answer(const SpinRequest& request) {
    const auto target = Parse(request.path);
    if (log) std::fprintf(stderr, "SPIN %s %s %s\n", request.secure ? "spin" : "pin", request.method.c_str(), request.path.c_str());
    SpinAnswer answer;
    switch (target.kind) {
        case SpinTarget::Kind::registration:
            answer.reply = Response("application/x-certificate", Registration());
            return answer;
        case SpinTarget::Kind::sessionStart:
            answer.reply = Response("text/vnd.wap.wmlc", SessionDeck("frond" + std::to_string(++sessions), sessionMinutes));
            return answer;
        case SpinTarget::Kind::page:
            return Page(target, request);
        case SpinTarget::Kind::bad:
            break;
    }
    answer.reply = Response("text/vnd.wap.wmlc", ErrorPage("Page not loaded", "Blazer asked for something Frond doesn't know.", {}));
    return answer;
}

}  // namespace frondWeb
