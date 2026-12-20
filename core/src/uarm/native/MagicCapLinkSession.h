#pragma once

#include <string>
#include <vector>

#include "sync/MagicCapSync.h"

namespace MagicCap {

class SonyMachine;

class LinkSession {
   public:
    explicit LinkSession(SonyMachine& machine);
    ~LinkSession();
    LinkSession(const LinkSession&) = delete;
    LinkSession& operator=(const LinkSession&) = delete;

    bool attach(std::string& error);
    void detach();
    bool ready() const { return attached && link.ready(); }

    // All calls run on the emulator thread. Restores acknowledge acceptance
    // before resetting, so the caller must verify the guest's restore result.
    bool request(Link::Operation operation, uint8_t argument, Link::Reply& reply, std::string& error);
    bool readIdentity(std::string& id, std::vector<uint8_t>& owner, std::string& error);
    bool syncProfile(const frondSync::SyncOptions& options, frondSync::PimSyncCounts& counts,
                     std::string& error);

   private:
    bool waitForReply(bool mutating, const Link& previousLink,
                      const std::vector<uint8_t>& checkpoint, Link::Reply& reply, std::string& error);

    SonyMachine& machine;
    Link link;
    bool attached{};
};

}  // namespace MagicCap
