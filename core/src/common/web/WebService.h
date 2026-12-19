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
// Worker thread only. Cookies with an expiry can be saved to text and loaded back; the rest last
// as long as the machine runs.
class CookieJar {
   public:
    using Clock = std::function<int64_t()>;  // seconds since 1970
    explicit CookieJar(Clock clock = {});

    void Store(const Url& url, std::string_view setCookie);
    // The Cookie header value for a request to url, empty with none.
    std::string Header(const Url& url) const;
    void Clear() {
        if (!cookies.empty()) ++changes;
        cookies.clear();
    }
    size_t Size() const { return cookies.size(); }
    // Counts every change, so a caller can tell when to save.
    uint64_t Changes() const { return changes; }

    // The cookies with an expiry, one per line, oldest first. Load adds them back in that order,
    // skipping bad or expired lines and keeping the caps.
    std::string Save() const;
    void Load(std::string_view text);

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
    void KeepCaps(const std::string& domain);

    Clock clock;
    std::vector<Cookie> cookies;
    uint64_t made{0};
    uint64_t changes{0};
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
                         redirects, cancelled, blocked };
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

    // Refuse hosts on this computer or the home network: literal addresses here, every address a
    // name resolves to in the fetcher. Checked on every redirect hop. Set before the first Submit.
    void SetBlockLocal(bool block) { blockLocal = block; }

    // The file the cookie jar lives in, loaded by the worker before its first request and written
    // again (or removed when empty) after any request that changed it. Set before the first Submit.
    void SetCookieFile(std::string path);

    // The bare content type and its charset from a Content-Type value.
    static void SplitContentType(std::string_view value, std::string& type, std::string& charset);

   private:
    void Run();
    void Process(WebJob& job);
    void Finish(WebJob& job);
    void LoadCookies();
    void SaveCookies();

    const Limits limits;
    std::unique_ptr<Fetcher> fetcher;  // worker thread only once started
    CookieJar jar;                     // worker thread only
    std::string cookieFile;            // set before the worker starts
    bool blockLocal{false};            // set before the worker starts
    uint64_t savedChanges{0};          // worker thread only

    std::mutex mutex;  // guards queue, stopping and the worker's start
    std::condition_variable wake;
    std::deque<std::shared_ptr<WebJob>> queue;
    std::shared_ptr<WebJob> current;  // the job the worker has, so the destructor can cancel it
    bool stopping{false};
    std::thread worker;
};

// The machine's web settings, given by the runner before the machine starts.
// on: the "Web pages" setting; off leaves the ROM untouched and gives Blazer no proxy, as a real
// Treo with no data service. blockLocal: refuse sites on this computer or the home network.
// cookieFile: the jar's file in the machine's folder, empty to keep cookies in memory only.
struct WebPagesSettings {
    bool on{true};
    bool blockLocal{false};
    std::string cookieFile;
};
void SetWebPages(WebPagesSettings settings);
WebPagesSettings WebPages();

// Loopback, private (RFC 1918, fc00::/7), link-local, CGNAT (100.64/10), unspecified, multicast and
// other non-public IPv4 and IPv6 addresses, as text. false for names and bad text.
bool IsLocalAddress(std::string_view address);

}  // namespace frondWeb
