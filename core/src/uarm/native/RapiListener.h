#ifndef FROND_RAPI_LISTENER_H
#define FROND_RAPI_LISTENER_H

#include <memory>
#include <string>
#include <string_view>

#include "sync/RapiAccess.h"

namespace frondSync {

inline constexpr size_t rapiPayloadLimit = 16 * 1024 * 1024;
inline constexpr size_t rapiLineLimit = (rapiPayloadLimit + 2) / 3 * 4 + 8192;

struct RapiResponse {
    std::string line;
    bool close = false;
};

inline constexpr auto rapiOversizedReply =
    "{\"id\":null,\"ok\":false,\"kind\":\"protocol\",\"message\":\"Request line exceeds the limit for a 16 MiB payload.\"}\n";
inline constexpr auto rapiMalformedReply =
    "{\"id\":null,\"ok\":false,\"kind\":\"protocol\",\"message\":\"Expected one JSON object.\"}\n";

// ArduinoJson parses strings in place.
RapiResponse RapiReply(std::string& line, RapiAccess& access);

class RapiListener {
   public:
    explicit RapiListener(const std::string& address);
    ~RapiListener();
    std::shared_ptr<RapiAccess> Access() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace frondSync

#endif
