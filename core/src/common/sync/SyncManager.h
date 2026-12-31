#ifndef FROND_SYNC_MANAGER_H
#define FROND_SYNC_MANAGER_H

// Frond's built-in HotSync desktop. A core process has one manager; its HotSync ports
// (serial, USB, the modem's HotSync number, Network HotSync through the virtual router, the IR
// port's HotSync PC) set to "sync" each run an endpoint, a thread that waits for the handheld to start a HotSync and
// runs it against the assigned profile. The frontends read Status() through the cores'
// sync-state command and start a sync with sync-start, which presses the device's HotSync
// button with a port routed here. Thread-safe.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "SyncStream.h"
#include "PimRules.h"
#include <chrono>

namespace frondSync {

struct SerialRate;  // Link.h

enum class Transport { serial, usb, modem, network, infrared };
const char* TransportName(Transport transport);

struct SyncOptions {
    std::string root;        // the sync folder; empty: the platform default
    std::string profile;     // profile name for this machine; empty: its stored assignment, else Default
    std::string machineKey;  // the frontend's id for this machine; empty: key by the Palm user
    bool network{false};    // route the virtual host's Network HotSync to this manager
    std::string userName;    // name for a handheld that has no user yet; empty: the profile's name
    int networkReplyIdleMs{0}; // override the default DLP reply deadline for a slow network route
    // A frontend is there to answer: a Windows Mobile device with no partnership and no saved
    // answer waits on AnswerPartnership. Off, it pairs without asking (scripted runs).
    bool askPartnership{false};
    // Only for Pocket PC 2003 and before: whether the profile's own memos go to the handheld. Its own notes sync
    // both ways either way, and memos that are there already keep syncing. Not set, they go once syncing memos
    // has been chosen for the handheld (SyncProfile::SetPimAction). Skipping memos there skips them all.
    std::optional<bool> sendMemos;
    bool askMatches{false};
    std::function<bool()> pollMatches{};  // only on the thread that configured the frontend
};

bool ConfiguredHotSyncUsesNetwork(const SyncOptions& options);

struct SyncStatus {
    enum class State { off, waiting, syncing, done, failed };
    State state{State::off};
    std::string transport;  // the port the current or last sync used
    std::string stage;      // connecting, user, install, backup, finishing
    int done{0}, total{0};  // progress in the stage
    std::string item;       // the database being worked on
    std::string profile, user;
    std::string message;    // the last sync's summary or why it failed
    uint64_t syncs{0};      // syncs finished, ok or not, since the process started
    int64_t time{0};        // when the state last changed, UTC seconds
    // One line: off | waiting PORT | syncing PORT STAGE N/M ITEM | done ... | failed: WHY.
    std::string Describe() const;
};

class SyncManager {
   public:
    static SyncManager& Get();

    void Configure(const SyncOptions& options);
    SyncOptions Options() const;
    bool NetworkEnabled() const { return network; }
    void SetNetworkEnabled(bool enabled);
    std::string Root() const;  // the folder in use, the default filled in
    SyncStatus Status() const;
    // Called with each Describe() line when the state changes; on the engine's thread.
    void SetListener(std::function<void(const std::string&)> listener);

    // Runs on the caller's thread. Network streams carry one HotSync per connection. rate is for a
    // real serial port whose line rate has to follow the HotSync.
    void Serve(SyncStream& stream, Transport transport, const std::atomic<bool>& stop, SerialRate* rate = nullptr);

    // Endpoints count themselves so Status() shows waiting while one is open.
    void EndpointOpened(Transport transport);
    void EndpointClosed(Transport transport);

    // Used by the session while it runs.
    void Update(const std::function<void(SyncStatus&)>& change);

    // The session's partnership question: the stage reads partnership-question until the frontend
    // answers. Blocks the session's thread; empty when `ended` turns true first (polled).
    std::optional<bool> AskPartnership(const std::function<bool()>& ended);
    // From the frontend: true sets up a partnership, false connects as a guest. False with no question open.
    bool AnswerPartnership(bool setUp);

    // Only the frontend gets the two records. They stay out of status lines and logs.
    std::optional<SyncDecision> DecideMatch(const SyncChange& change);
    std::string MatchQuestion(std::string* id = nullptr) const;
    bool AnswerMatch(const std::string& id, const std::string& choice);

   private:
    SyncManager() = default;
    mutable std::mutex mutex;
    std::mutex sessionMutex;
    std::thread::id frontend;
    uint64_t nextMatch{0};
    struct Match {
        std::string id, change, json;
        std::optional<SyncDecision> answer;
        std::chrono::steady_clock::time_point until;
    } match;
    SyncOptions options;
    std::atomic<bool> network{false};
    SyncStatus status;
    int endpoints{0};
    std::function<void(const std::string&)> listener;
    std::mutex questionMutex;
    std::condition_variable questionChanged;
    bool questionOpen{false};
    std::optional<bool> answer;
};

// A thread running SyncManager::Serve on a stream, for a transport that polls a SyncPipe.
class SyncEndpoint {
   public:
    SyncEndpoint() = default;
    ~SyncEndpoint() { Stop(); }
    SyncEndpoint(const SyncEndpoint&) = delete;
    SyncEndpoint& operator=(const SyncEndpoint&) = delete;

    void Start(Transport transport);
    void Stop();
    bool Running() const { return bool(pipe); }
    bool Finished() const { return finished; }
    // The transport's side; null while stopped.
    SyncPipe* Pipe() const { return pipe.get(); }

   private:
    std::shared_ptr<SyncPipe> pipe;
    std::unique_ptr<SyncPipe::End> end;
    std::atomic<bool> stop{false}, finished{false};
    std::thread thread;
    Transport transport{Transport::serial};
};

}  // namespace frondSync

#endif
