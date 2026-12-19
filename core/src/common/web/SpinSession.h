#pragma once

// The SPIN protocol above the link, one per machine (Blazer's registration and session live in
// its Sess database, so the proxy side has to last as long as the machine). Takes Blazer's HTTP
// requests from both links (spin over TLS, pin in the clear) and answers registration, session
// start and pages. Pages are a built-in start page at Blazer's old home address and an error
// page for everything else until the web service fetches real pages.
// Core thread only.

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace frondWeb {

struct SpinRequest {
    std::string method, path;
    std::map<std::string, std::string> headers;  // names lowercase
    std::string body;
    bool secure{false};  // came over the TLS link
};

// What a page request's path says, from "/t=..&c=..&a=..&k=..&s=0/http/80/host/path".
struct SpinTarget {
    enum class Kind { registration, sessionStart, page, bad };
    Kind kind{Kind::bad};
    std::string url;       // http://host/path, https://host/path or kwd:word
    bool clearCookies{false};  // &k=c, once after Blazer's Clear Cookies
    bool noCookies{false};     // &k=n, Accept Cookies off
    bool acceptedAlert{false}; // &s=0
};

// Splits a byte stream into whole HTTP requests (Content-Length bodies only, as Blazer sends).
class SpinRequestReader {
   public:
    // Appends bytes; returns false when the stream can't be an HTTP request (too big, no line).
    bool Feed(const char* data, size_t size);
    bool Next(SpinRequest& request);

   private:
    std::string buffer;
    bool broken{false};
};

class SpinSession {
   public:
    SpinSession();
    // Whole HTTP/1.1 reply for one request.
    std::string Reply(const SpinRequest& request);

    static SpinTarget Parse(std::string_view path);
    static std::string StartPage();
    static std::string ErrorPage(std::string_view title, std::string_view detail, std::string_view url);
    static std::string SessionDeck(std::string_view session, int minutes);
    static std::string Registration();

    // Session lifetime handed to Blazer, in minutes.
    static constexpr int sessionMinutes = 60;
    static constexpr std::string_view homeUrl = "http://blazer.handspring.com/blazer/welcome.wml";

   private:
    std::string Page(const SpinTarget& target, const SpinRequest& request);

    unsigned sessions{0};
    bool log{false};
    std::string fixtures;
};

}  // namespace frondWeb
