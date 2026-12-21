#ifndef FROND_RAPI_ACCESS_H
#define FROND_RAPI_ACCESS_H

#include <mutex>

#include "SynceRapi.h"
#include "SyncStream.h"

namespace frondSync {

// ActiveSync owns the client. The listener borrows it under this lock between syncs.
class RapiAccess {
   public:
    enum class State { disconnected, busy, ready };

    void Set(State next, FrondRapi* client = nullptr, const SyncPipe* control = nullptr,
             const SyncPipe* rapi = nullptr) {
        std::lock_guard lock(mutex);
        state = next;
        this->client = client;
        this->control = control;
        this->rapi = rapi;
    }

    template <typename Call> auto WithClient(Call call) {
        std::lock_guard lock(mutex);
        if (state == State::ready &&
            (control->Ended() || rapi->Ended() || !FrondRapiConnected(client)))
            return call(State::disconnected, nullptr);
        return call(state, client);
    }

   private:
    std::mutex mutex;
    State state = State::disconnected;
    FrondRapi* client = nullptr;
    const SyncPipe* control = nullptr;
    const SyncPipe* rapi = nullptr;
};

}  // namespace frondSync

#endif
