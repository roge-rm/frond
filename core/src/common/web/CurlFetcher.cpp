#include "CurlFetcher.h"

#include <curl/curl.h>

#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>

#include "WebService.h"

namespace frondWeb {

namespace {

struct Transfer {
    const FetchLimits* limits;
    FetchResponse* response;
    bool tooBig{false};
    bool blockLocal{false};
    bool blocked{false};
};

// The address curl is about to connect to, after DNS, as text for IsLocalAddress.
std::string AddressText(const curl_sockaddr& address) {
    char text[64] = {};
    if (address.family == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(&address.addr);
        const auto* b = reinterpret_cast<const unsigned char*>(&in->sin_addr);
        std::snprintf(text, sizeof(text), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    } else if (address.family == AF_INET6) {
        const auto* in = reinterpret_cast<const sockaddr_in6*>(&address.addr);
        const auto* b = reinterpret_cast<const unsigned char*>(&in->sin6_addr);
        std::snprintf(text, sizeof(text), "%x:%x:%x:%x:%x:%x:%x:%x", b[0] << 8 | b[1], b[2] << 8 | b[3],
                      b[4] << 8 | b[5], b[6] << 8 | b[7], b[8] << 8 | b[9], b[10] << 8 | b[11], b[12] << 8 | b[13],
                      b[14] << 8 | b[15]);
    }
    return text;
}

// Every connection curl makes goes through here, so a name that resolves to a local address is
// refused like a literal one. Anything not IPv4 or IPv6 is refused too.
curl_socket_t OpenSocket(void* opaque, curlsocktype, curl_sockaddr* address) {
    auto& transfer = *static_cast<Transfer*>(opaque);
    if (transfer.blockLocal) {
        const auto text = AddressText(*address);
        if (text.empty() || IsLocalAddress(text)) {
            transfer.blocked = true;
            return CURL_SOCKET_BAD;
        }
    }
    return socket(address->family, address->socktype, address->protocol);
}

size_t Body(char* data, size_t size, size_t count, void* opaque) {
    auto& transfer = *static_cast<Transfer*>(opaque);
    const size_t bytes = size * count;
    if (transfer.response->body.size() + bytes > transfer.limits->maxBody) {
        transfer.tooBig = true;
        return 0;  // stops the transfer with CURLE_WRITE_ERROR
    }
    transfer.response->body.append(data, bytes);
    return bytes;
}

size_t Header(char* data, size_t size, size_t count, void* opaque) {
    auto& response = *static_cast<Transfer*>(opaque)->response;
    const size_t bytes = size * count;
    std::string_view line(data, bytes);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
    // A new status line (after 100 Continue, or a proxy's CONNECT) starts the headers again.
    if (line.substr(0, 5) == "HTTP/") {
        response.headers.clear();
        return bytes;
    }
    const auto colon = line.find(':');
    if (colon == line.npos || response.headers.size() >= 200) return bytes;
    std::string name(line.substr(0, colon));
    for (auto& c : name)
        if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
    auto value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    response.headers.emplace_back(std::move(name), std::string(value.substr(0, 8192)));
    return bytes;
}

#ifdef FROND_BUNDLED_CURL
// The certificates the AppImages' curl trusts: SSL_CERT_FILE, or the first file there is. The places are the ones
// distros use and Go's crypto/x509 looks in. problem is why there's none.
std::string CaFile(std::string& problem) {
    const auto readable = [](const char* path) { return std::ifstream(path).get() != std::ifstream::traits_type::eof(); };
    if (const char* given = std::getenv("SSL_CERT_FILE"); given && *given) {
        if (readable(given)) return given;
        problem = "Frond can't read the certificates in SSL_CERT_FILE.";
        return {};
    }
    for (const char* path : {
             "/etc/ssl/certs/ca-certificates.crt",                 // Debian, Arch, Alpine, newer Fedora
             "/etc/pki/tls/certs/ca-bundle.crt",                   // older Fedora
             "/etc/ssl/ca-bundle.pem",                             // openSUSE
             "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",  // Red Hat
             "/etc/ssl/cert.pem",                                  // Alpine, Arch, Fedora
         })
        if (readable(path)) return path;
    problem = "This computer has no certificates to check secure sites with. Install ca-certificates.";
    return {};
}
#endif

int Progress(void* opaque, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const auto& limits = *static_cast<Transfer*>(opaque)->limits;
    return limits.cancel && limits.cancel->load(std::memory_order_relaxed) ? 1 : 0;
}

}  // namespace

CurlFetcher::CurlFetcher() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

CurlFetcher::~CurlFetcher() {
    if (handle) curl_easy_cleanup(static_cast<CURL*>(handle));
}

void CurlFetcher::Install() {
    SetHostFetcherFactory([] { return std::make_unique<CurlFetcher>(); });
}

FetchResponse CurlFetcher::Fetch(const FetchRequest& request, const FetchLimits& limits) {
    FetchResponse response;
    if (!handle) handle = curl_easy_init();
    auto* curl = static_cast<CURL*>(handle);
    if (!curl) {
        response.error = FetchResponse::Error::network;
        response.detail = "libcurl didn't start";
        return response;
    }
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(limits.deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0) {
        response.error = FetchResponse::Error::timeout;
        return response;
    }
    curl_easy_reset(curl);
    Transfer transfer{&limits, &response};
    transfer.blockLocal = request.blockLocal;
    curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, long(left));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, long(std::min<long long>(left, 10000)));
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");  // whatever this libcurl can undo
    curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, curl_off_t(limits.maxBody));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, Body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, Header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, Progress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, OpenSocket);
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETDATA, &transfer);
    // A reused connection skips the check; it was checked when it opened, and one service never
    // changes blockLocal.
#ifdef FROND_BUNDLED_CURL
    std::string problem;
    const auto certificates = CaFile(problem);
    if (certificates.empty() && request.url.compare(0, 6, "https:") == 0) {
        response.error = FetchResponse::Error::network;  // the error page shows the detail of these
        response.detail = problem;
        return response;
    }
    if (!certificates.empty()) {
        // Only that file, and not curl's own folder of certificates as well.
        curl_easy_setopt(curl, CURLOPT_CAINFO, certificates.c_str());
        curl_easy_setopt(curl, CURLOPT_CAPATH, nullptr);
        curl_easy_setopt(curl, CURLOPT_PROXY_CAINFO, certificates.c_str());
        curl_easy_setopt(curl, CURLOPT_PROXY_CAPATH, nullptr);
    }
#endif
#ifdef _WIN32
    curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, long(CURLSSLOPT_NATIVE_CA));
#endif
    if (request.method == "POST") {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(request.body.size()));
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
    } else {
        curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    }
    curl_slist* headers = nullptr;
    // No "Expect: 100-continue" on posts.
    headers = curl_slist_append(headers, "Expect:");
    for (const auto& [name, value] : request.headers) {
        if (name.find_first_of("\r\n:") != name.npos || value.find_first_of("\r\n") != value.npos) continue;
        const auto line = name + ": " + value;
        headers = curl_slist_append(headers, line.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    const auto result = curl_easy_perform(curl);
    curl_slist_free_all(headers);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    response.status = int(status);
    switch (result) {
        case CURLE_OK:
            break;
        case CURLE_WRITE_ERROR:
        case CURLE_FILESIZE_EXCEEDED:
            response.error = transfer.tooBig || result == CURLE_FILESIZE_EXCEEDED ? FetchResponse::Error::tooBig
                                                                                   : FetchResponse::Error::network;
            break;
        case CURLE_OPERATION_TIMEDOUT:
            response.error = FetchResponse::Error::timeout;
            break;
        case CURLE_ABORTED_BY_CALLBACK:
            response.error = FetchResponse::Error::cancelled;
            break;
        case CURLE_COULDNT_RESOLVE_HOST:
            response.error = FetchResponse::Error::noHost;
            break;
        case CURLE_URL_MALFORMAT:
        case CURLE_UNSUPPORTED_PROTOCOL:
            response.error = FetchResponse::Error::badUrl;
            break;
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_SSL_CACERT_BADFILE:
        case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_INVALIDCERTSTATUS:
        case CURLE_SSL_ISSUER_ERROR:
        case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
            response.error = FetchResponse::Error::certificate;
            break;
        default:
            response.error = FetchResponse::Error::network;
            break;
    }
    if (result != CURLE_OK && transfer.blocked) response.error = FetchResponse::Error::blocked;
    if (result != CURLE_OK) {
        response.detail = curl_easy_strerror(result);
        response.body.clear();
    }
    return response;
}

}  // namespace frondWeb
