#include "SpinSession.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>

#include "HtmlToWmlc.h"
#include "ImageToPbmp.h"
#include "WebText.h"

namespace frondWeb {

namespace {

constexpr size_t headerLimit = 16 * 1024;
constexpr size_t bodyLimit = 1024 * 1024;

// The end of the headers and the body. Decks go chunked: with a content-length, Blazer shows a
// deck but goes on loading until its data timeout unless the deck has images, whose replies end
// the load. Other types keep a content-length.
std::string Body(std::string_view type, const std::string& body) {
    if (type != "text/vnd.wap.wmlc") return "content-length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    char size[20];
    std::snprintf(size, sizeof size, "%zx", body.size());
    std::string out = "transfer-encoding: chunked\r\n\r\n";
    if (!body.empty()) out += std::string(size) + "\r\n" + body + "\r\n";
    return out + "0\r\n\r\n";
}

std::string Response(std::string_view type, const std::string& body) {
    std::string out = "HTTP/1.1 200 OK\r\ncontent-type: ";
    out += type;
    out += "\r\n";
    return out + Body(type, body);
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
    // Home on the Treo 300, 270 and 180; the 270 sends no word on a network it has none for.
    return word.empty() || word == "sprint2" || word == "cingular" || word == "home" || word.substr(0, 5) == "home_";
}

}  // namespace

BlazerProfile BlazerProfile::FromUserAgent(std::string_view agent) {
    BlazerProfile profile;
    const auto open = agent.find('(');
    if (agent.substr(0, 7) != "Blazer/" || open == agent.npos) return profile;
    const auto inside = agent.substr(open + 1, agent.find(')', open) - open - 1);
    profile.colour = inside.find("Grayscale") == inside.npos && inside.find("Greyscale") == inside.npos;
    const auto bits = inside.find("-bit");
    if (bits != inside.npos) {
        auto start = bits;
        while (start > 0 && inside[start - 1] >= '0' && inside[start - 1] <= '9') --start;
        int depth = 0;
        std::from_chars(inside.data() + start, inside.data() + bits, depth);
        if (depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16) profile.depth = depth;
        // High Color on the Treo 300's 4096-colour screen; it takes 16-bit bitmaps.
        if (depth == 12) profile.depth = 16;
    }
    return profile;
}

std::string SpinParts::Reserve() {
    std::lock_guard<std::mutex> lock(mutex);
    return std::string(host) + std::to_string(++next) + "/";
}

void SpinParts::Put(const std::string& prefix, std::vector<std::string> parts) {
    std::lock_guard<std::mutex> lock(mutex);
    pages.emplace_back(prefix, std::move(parts));
    if (pages.size() > keep) pages.erase(pages.begin());
}

void SpinParts::AddImages(const std::vector<std::string>& urls) {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& url : urls) {
        if (std::find(images.begin(), images.end(), url) != images.end()) continue;
        images.push_back(url);
        if (images.size() > keepImages) images.pop_front();
    }
}

bool SpinParts::IsImage(std::string_view url) const {
    std::lock_guard<std::mutex> lock(mutex);
    return std::find(images.begin(), images.end(), url) != images.end();
}

std::optional<std::string> SpinParts::Get(std::string_view url) const {
    const auto slash = url.rfind('/');
    if (slash == url.npos) return std::nullopt;
    const auto prefix = url.substr(0, slash + 1);
    size_t n = 0;
    const auto number = url.substr(slash + 1);
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), n);
    if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() || n < 2) return std::nullopt;
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& [key, parts] : pages)
        if (key == prefix && n - 2 < parts.size()) return parts[n - 2];
    return std::nullopt;
}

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
        // An empty word is Home on the 270 when the SIM's network has no carrier keyword.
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

std::string SpinSession::Registration(std::string_view agent) {
    // Items, each a 32-bit big-endian length and the bytes. Blazer stores them as strings,
    // so each ends in a 0 that the length counts. Items: user token t, plain key, secure key,
    // and on Blazer 2.1 and later a fourth one it keeps without using. Blazer waits for its
    // Sess database to hold exactly 4 records plus the items, so 2.0 (Treo 180) needs three.
    static constexpr std::string_view items[] = {"frond", "frond-plain", "frond-secure", "frond"};
    const size_t count = agent.substr(0, 11) == "Blazer/2.0." ? 3 : 4;
    std::string out;
    for (size_t i = 0; i < count; i++) {
        const auto item = items[i];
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
        .Empty(wml::meta, {{wml::session, {}}, {wml::content, std::string(session)}})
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

void SpinSession::Transcode(WebReply& reply, const BlazerProfile& profile, SpinParts* parts, bool image) {
    using Failure = WebReply::Failure;
    reply.outType = "text/vnd.wap.wmlc";
    const auto error = [&](std::string_view title, std::string_view detail) {
        if (image) {
            reply.outType = "image/vnd.palm.pbmp";
            reply.outBody = BrokenImagePbmp(profile.colour, profile.depth);
            return;
        }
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
        case Failure::blocked:
            return error("Page not loaded", "Sites on this computer and the home network are blocked in this machine's settings.");
    }
    const bool authenticate = !image && reply.status == 401 &&
        std::any_of(reply.headers.begin(), reply.headers.end(), [](const auto& h) { return h.first == "www-authenticate"; });
    if (reply.status >= 400 && !authenticate)
        return error("Page not loaded", "The site answered " + std::to_string(reply.status) + ".");
    if (reply.status != 401 && (reply.status < 200 || reply.status >= 300 || reply.body.empty()))
        return error("Page not loaded", "The site sent no page.");
    // Blazer's own types as they are.
    const auto& type = reply.contentType;
    if (type == "text/vnd.wap.wmlc" || type == "image/vnd.palm.pbmp") {
        reply.outType = type;
        reply.outBody = std::move(reply.body);
        return;
    }
    // Images by type, or by their first bytes when the type says nothing useful.
    const bool untyped = type.empty() || type == "application/octet-stream";
    if (type.compare(0, 6, "image/") == 0 || ((image || untyped) && LooksLikeImage(reply.body))) {
        auto bitmap = ImageToPbmp(reply.body, profile.colour, profile.depth);
        reply.body.clear();
        if (bitmap.empty()) return error("Image not shown", "Frond can't show this image.");
        reply.outType = "image/vnd.palm.pbmp";
        reply.outBody = std::move(bitmap);
        return;
    }
    if (image) return error({}, {});
    const bool html = type == "text/html" || type == "application/xhtml+xml" || type == "application/vnd.wap.xhtml+xml" ||
                      (type.empty() && reply.body.find('<') != std::string::npos);
    if (type == "text/vnd.wap.wml") {
        const auto text = DecodeToUtf8(reply.body, SniffCharset(reply.body, reply.charset));
        reply.outBody = WmlToWmlc(text);
        if (reply.outBody.empty()) error("Page not loaded", "Frond couldn't read this WAP page.");
        return;
    }
    if (html || type == "text/plain") {
        const auto base = Url::Parse(reply.url);
        if (!base) return error("Page not loaded", "Frond can't open that address.");
        const auto text = DecodeToUtf8(reply.body, SniffCharset(reply.body, reply.charset));
        const std::string prefix = parts ? parts->Reserve() : std::string();
        auto pages = HtmlToWmlc(text, *base, prefix, {}, !html);
        reply.outBody = std::move(pages.parts.front());
        if (parts && pages.parts.size() > 1) {
            pages.parts.erase(pages.parts.begin());
            parts->Put(prefix, std::move(pages.parts));
        }
        if (parts) parts->AddImages(pages.images);
        return;
    }
    reply.outBody = ErrorPage("Page not loaded", "Frond can't show " + (type.empty() ? std::string("this") : type) + " pages yet.",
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
    return out + Body(reply.outType, reply.outBody);
}

SpinAnswer SpinSession::Page(const SpinTarget& target, const SpinRequest& request) {
    SpinAnswer answer;
    answer.url = target.url;
    answer.log = log;
    std::string url = target.url;
    if (url.compare(0, SpinParts::host.size(), SpinParts::host) == 0) {
        const auto part = parts->Get(url);
        answer.reply = Response("text/vnd.wap.wmlc",
                                part ? *part : ErrorPage("Page not loaded", "That part of the page has gone. Open the page again.", {}));
        return answer;
    }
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
    if (!web) {
        const auto settings = WebPages();
        web = std::make_shared<WebService>(MakeHostFetcher());
        web->SetBlockLocal(settings.blockLocal);
        web->SetCookieFile(settings.cookieFile);
    }
    WebRequest fetch;
    fetch.method = request.method;
    // Radio and checkbox names from HtmlToWmlc's forms lose their mark here.
    fetch.url = UnmarkFormUrl(url);
    fetch.body = request.body;
    const auto type = request.headers.find("content-type");
    if (fetch.method == "POST" &&
        (type == request.headers.end() ||
         Lower(Trim(type->second)).compare(0, 33, "application/x-www-form-urlencoded") == 0))
        fetch.body = UnmarkFormData(request.body);
    fetch.useCookies = !target.noCookies;
    fetch.clearCookies = target.clearCookies;
    // A plain set of headers: Blazer's user agent and language, its credentials after a 401 and
    // a form's type. Nothing that names the device or the user (x-blazer-mid, x-wap-profile).
    // An img asks for the formats Frond reads, so sites that pick by Accept don't send WebP.
    const bool image = parts->IsImage(target.url);
    fetch.headers.emplace_back("Accept", image ? "image/png, image/jpeg, image/gif, */*;q=0.1"
                                               : "text/vnd.wap.wmlc, text/vnd.wap.wml, text/html;q=0.9, image/*;q=0.8, */*;q=0.5");
    for (const char* name : {"user-agent", "accept-language", "authorization", "content-type"}) {
        const auto found = request.headers.find(name);
        if (found != request.headers.end() && !found->second.empty()) fetch.headers.emplace_back(name, found->second);
    }
    const auto agent = request.headers.find("user-agent");
    const auto profile = BlazerProfile::FromUserAgent(agent == request.headers.end() ? std::string_view{} : agent->second);
    answer.job = web->Submit(std::move(fetch), [profile, image, parts = parts](WebReply& reply) {
        Transcode(reply, profile, parts.get(), image);
    });
    return answer;
}

SpinAnswer SpinSession::Answer(const SpinRequest& request) {
    const auto target = Parse(request.path);
    if (log) {
        const auto agent = request.headers.find("user-agent");
        std::fprintf(stderr, "SPIN %s %s %s (%s)\n", request.secure ? "spin" : "pin", request.method.c_str(),
                     request.path.c_str(), agent == request.headers.end() ? "" : agent->second.c_str());
    }
    SpinAnswer answer;
    switch (target.kind) {
        case SpinTarget::Kind::registration:
        {
            const auto agent = request.headers.find("user-agent");
            answer.reply = Response("application/x-certificate",
                                    Registration(agent == request.headers.end() ? std::string_view{} : agent->second));
            return answer;
        }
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
