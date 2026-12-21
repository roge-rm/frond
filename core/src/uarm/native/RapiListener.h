#ifndef FROND_RAPI_LISTENER_H
#define FROND_RAPI_LISTENER_H

#include <memory>
#include <string>
#include <string_view>

#include "sync/RapiAccess.h"

namespace frondSync {

inline constexpr size_t rapiPayloadLimit = 16 * 1024 * 1024;
inline constexpr size_t rapiLineLimit = (rapiPayloadLimit + 2) / 3 * 4 + 8192;

std::string RapiReply(std::string_view line, RapiAccess& access);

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
