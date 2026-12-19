#pragma once

// The SPIN protocol above the link, one per machine (Blazer's registration and session live in
// its Sess database, so the proxy side has to last as long as the machine). Takes Blazer's HTTP
// requests from both links (spin over TLS, pin in the clear) and answers registration, session
// start and pages. Pages go to the machine's WebService; Home and Blazer's old home address get a
// built-in start page.
// Core thread only, apart from Transcode, which the web service's worker runs.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "WebService.h"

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

// The answer to one request: ready at once, or waiting on the web service. A link keeps its
// answers in request order and sends each once it and all before it are ready.
class SpinAnswer {
   public:
    bool Ready() const { return !job || job->Done(); }
    // The whole HTTP/1.1 reply; only once Ready.
    std::string Take();
    // Nobody wants it any more (the connection went): the service drops or stops the fetch.
    void Cancel() {
        if (job) job->Cancel();
    }

   private:
    friend class SpinSession;
    std::string reply;
    std::shared_ptr<WebJob> job;
    std::string url;  // as Blazer asked for it
    bool log{false};
};

class SpinSession {
   public:
    // With no service given, one is made with the host's fetcher at the first page request.
    explicit SpinSession(std::shared_ptr<WebService> web = nullptr);
    SpinAnswer Answer(const SpinRequest& request);

    // A finished web reply into what Blazer reads: WMLC and Palm bitmaps as they are, other pages
    // a placeholder for now, failures and site errors a 200 error page. Runs on the web
    // service's worker (or the core thread for a job answered at once), so it only touches the reply.
    static void Transcode(WebReply& reply);
    // The HTTP/1.1 reply for a transcoded web reply; url is the address Blazer asked for.
    static std::string HttpReply(const WebReply& reply, std::string_view url);

    static SpinTarget Parse(std::string_view path);
    static std::string StartPage();
    static std::string ErrorPage(std::string_view title, std::string_view detail, std::string_view url);
    static std::string SessionDeck(std::string_view session, int minutes);
    static std::string Registration();

    // Session lifetime handed to Blazer, in minutes.
    static constexpr int sessionMinutes = 60;
    static constexpr std::string_view homeUrl = "http://blazer.handspring.com/blazer/welcome.wml";

   private:
    SpinAnswer Page(const SpinTarget& target, const SpinRequest& request);

    std::shared_ptr<WebService> web;
    unsigned sessions{0};
    bool log{false};
    std::string home;  // test only: Home fetches this instead of the start page
};

}  // namespace frondWeb
