#pragma once

// One HTTP exchange for the web service, supplied by the front end: libcurl on the desktop
// (CurlFetcher), a Kotlin fetcher over JNI on Android, files and scripts in tests.
// A fetcher makes exactly the request it is given: no redirects, no cookies, no headers of its
// own beyond what transport needs. The web service does the rest.
// Threading: each WebService owns one fetcher and calls it from its worker thread only, one
// request at a time. A fetcher is made on the core thread and destroyed with its service.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace frondWeb {

using HeaderList = std::vector<std::pair<std::string, std::string>>;

struct FetchRequest {
    std::string method;  // GET or POST
    std::string url;     // absolute http:// or https://
    HeaderList headers;  // sent as they are
    std::string body;    // POST only
    // Refuse to connect when the host resolves to a local or home-network address
    // (IsLocalAddress in WebService.h); the error is blocked.
    bool blockLocal{false};
};

struct FetchLimits {
    size_t maxBody{0};  // bytes after any content-encoding is undone
    std::chrono::steady_clock::time_point deadline;
    // Set by the core thread when nobody wants the answer any more; check it often and stop.
    const std::atomic<bool>* cancel{nullptr};
};

struct FetchResponse {
    enum class Error { none, network, noHost, timeout, tooBig, certificate, cancelled, badUrl, blocked };
    Error error{Error::none};
    std::string detail;  // the library's own words, for the error page
    int status{0};
    HeaderList headers;  // names lowercase, in the order received, repeats kept (Set-Cookie)
    std::string body;
};

class Fetcher {
   public:
    virtual ~Fetcher() = default;
    virtual FetchResponse Fetch(const FetchRequest& request, const FetchLimits& limits) = 0;
};

// The fetcher this front end uses for real pages. The desktop runner sets it at start; with none
// set, pages are answered with an error page. Set it before any machine starts.
using FetcherFactory = std::function<std::unique_ptr<Fetcher>()>;
void SetHostFetcherFactory(FetcherFactory factory);
std::unique_ptr<Fetcher> MakeHostFetcher();

}  // namespace frondWeb
