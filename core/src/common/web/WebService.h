#pragma once

// Fetches web pages for a guest browser's front end (SPIN for Blazer 2 now; a WAP gateway or an
// HTTP proxy later), one service per machine. It knows nothing about the front end: it takes a
// request, follows redirects, keeps the machine's cookies and hands back the final reply, after
// the request's own transcode step.
//
// Threading:
// - Submit, WebJob::Done, Reply and Cancel are for one front end thread (the core thread). Submit
//   only takes the queue lock for a moment, so it never waits on the network.
// - One worker thread per service, started at the first request. It owns the fetcher and the
//   cookie jar, and runs each job's transcode step.
// - A job is shared by both. The worker writes the reply, then sets done (release); the core
//   thread reads done (acquire) before it touches the reply. cancelled goes the other way and is
//   only a hint: the worker drops the job or stops its fetch soon after.
// - The destructor cancels everything and joins the worker, which stops its fetch within about
//   a second.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "Fetcher.h"

namespace frondWeb {

// An absolute http or https URL in parts.
struct Url {
    std::string scheme;  // http or https, lowercase
    std::string host;    // lowercase
    int port{0};
    std::string path;    // starts with /, query included, no fragment

    static std::optional<Url> Parse(std::string_view text);
    // A Location header or link against this URL; nullopt for other schemes or bad text.
    std::optional<Url> Resolve(std::string_view reference) const;
    std::string Text() const;
    bool DefaultPort() const { return port == (scheme == "https" ? 443 : 80); }
};

// The machine's cookies, kept by the proxy as Handspring's was (Blazer never sees them).
// Worker thread only. In memory for as long as the machine runs.
class CookieJar {
   public:
    using Clock = std::function<int64_t()>;  // seconds since 1970
    explicit CookieJar(Clock clock = {});

    void Store(const Url& url, std::string_view setCookie);
    // The Cookie header value for a request to url, empty with none.
    std::string Header(const Url& url) const;
    void Clear() { cookies.clear(); }
    size_t Size() const { return cookies.size(); }

    static constexpr size_t maxCookies = 300, maxPerDomain = 50, maxCookieSize = 4096;

   private:
    struct Cookie {
        std::string name, value, domain, path;
        int64_t expires{-1};  // -1 lasts as long as the machine runs
        bool hostOnly{true}, secure{false};
        uint64_t order{0};    // creation order, oldest dropped first
    };
    int64_t Now() const;
    void Expire();

    Clock clock;
    std::vector<Cookie> cookies;
    uint64_t made{0};
};

struct WebRequest {
    std::string method{"GET"};
    std::string url;
    HeaderList headers;  // passed to the site: user agent, language, auth, content type
    std::string body;
    bool useCookies{true};    // false: send none and keep none (Blazer's Accept Cookies off)
    bool clearCookies{false}; // clear the jar first (Blazer's Clear Cookies)
};

struct WebReply {
    enum class Failure { none, busy, noFetcher, badUrl, badMethod, noHost, network, timeout, tooBig, certificate,
                         redirects, cancelled };
    Failure failure{Failure::none};
    std::string detail;       // the fetcher's own words for a failure
    int status{0};            // the last hop's
    std::string url;          // the final URL, after redirects
    std::string contentType;  // bare and lowercase, no parameters
    std::string charset;      // from the content type, lowercase, empty if none
    HeaderList headers;       // the last hop's, names lowercase
    std::string body;

    // What the front end serves: set by the transcode step, which also sees failures.
    std::string outType;
    std::string outBody;
};

class WebJob {
   public:
    bool Done() const { return done.load(std::memory_order_acquire); }
    // Only once Done.
    const WebReply& Reply() const { return reply; }
    void Cancel() { cancelled.store(true, std::memory_order_relaxed); }

   private:
    friend class WebService;
    WebRequest request;
    std::function<void(WebReply&)> transcode;
    WebReply reply;
    std::atomic<bool> done{false};
    std::atomic<bool> cancelled{false};
};

struct WebLimits {
    size_t maxBody{2 * 1024 * 1024};
    // Whole request including redirects, inside Blazer's own wait so the error page arrives.
    std::chrono::milliseconds time{18000};
    size_t maxQueued{32};  // waiting jobs; one fetch at a time per machine
    int maxRedirects{10};
};

class WebService {
   public:
    using Limits = WebLimits;

    explicit WebService(std::unique_ptr<Fetcher> fetcher, Limits limits = {}, CookieJar::Clock clock = {});
    ~WebService();
    WebService(const WebService&) = delete;
    WebService& operator=(const WebService&) = delete;

    // Queues a request; transcode runs on the worker once the reply (or a failure) is in, and must
    // only touch the reply. A full queue or a service with no fetcher answers at once, running
    // transcode on the caller's thread.
    std::shared_ptr<WebJob> Submit(WebRequest request, std::function<void(WebReply&)> transcode = {});

    // The bare content type and its charset from a Content-Type value.
    static void SplitContentType(std::string_view value, std::string& type, std::string& charset);

   private:
    void Run();
    void Process(WebJob& job);
    void Finish(WebJob& job);

    const Limits limits;
    std::unique_ptr<Fetcher> fetcher;  // worker thread only once started
    CookieJar jar;                     // worker thread only

    std::mutex mutex;  // guards queue, stopping and the worker's start
    std::condition_variable wake;
    std::deque<std::shared_ptr<WebJob>> queue;
    std::shared_ptr<WebJob> current;  // the job the worker has, so the destructor can cancel it
    bool stopping{false};
    std::thread worker;
};

}  // namespace frondWeb
