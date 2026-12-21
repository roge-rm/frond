#pragma once

// The desktop's fetcher, on libcurl with the system's certificate store. Certificates are always
// checked; a bad one is a certificate error, never a page. No cookie engine, no redirects and no
// headers of its own beyond what libcurl needs for the transfer. curl follows the host's own
// http_proxy and https_proxy settings like other programs.
// Worker thread only, as every Fetcher; its easy handle is made on the first fetch and reused so
// connections to the same site stay open.

#include "Fetcher.h"

namespace frondWeb {

class CurlFetcher final : public Fetcher {
   public:
    CurlFetcher();
    ~CurlFetcher() override;
    FetchResponse Fetch(const FetchRequest& request, const FetchLimits& limits) override;

    // Sets the host fetcher factory to this one. Call once at start, before any machine.
    static void Install();

   private:
    void* handle{nullptr};  // CURL*
};

}  // namespace frondWeb
