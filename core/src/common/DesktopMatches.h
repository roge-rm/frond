#ifndef FROND_DESKTOP_MATCHES_H
#define FROND_DESKTOP_MATCHES_H

#include "DesktopChannel.h"
#include "sync/SyncManager.h"
#include <memory>

// The emulation thread owns the socket. Some syncs run on that thread and wait
// inside a command, others run on a worker while Receive keeps taking requests.
inline void EnableDesktopMatches(DesktopChannel& channel) {
    auto& manager = frondSync::SyncManager::Get();
    auto options = manager.Options();
    options.askMatches = true;
    auto live = std::make_shared<bool>(true);
    channel.matches = [live, &channel, last = std::string{}]() mutable {
        auto& manager = frondSync::SyncManager::Get();
        std::string answer;
        while (channel.TakeAnswer("match", answer)) {
            const auto split = answer.find(' ');
            if (split != std::string::npos) manager.AnswerMatch(answer.substr(0, split), answer.substr(split + 1));
        }
        std::string id;
        const auto json = manager.MatchQuestion(&id);
        if (last == id) return;
        channel.Event("sync-match", json);
        last = id;
    };
    options.pollMatches = [alive = std::weak_ptr<bool>(live), &channel] {
        if (alive.expired() || channel.CheckCancel("match") != DesktopChannel::Cancel::none) return false;
        channel.matches();
        return channel.Flush() && !channel.QuitPending() && !channel.CancelPending();
    };
    manager.Configure(options);
}

#endif
