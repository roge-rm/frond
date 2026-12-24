#ifndef FROND_ACTIVE_SYNC_H
#define FROND_ACTIVE_SYNC_H

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "AirSync.h"
#include "GuestClock.h"
#include "RapiAccess.h"
#include "SynceRapi.h"
#include "SyncManager.h"

namespace frondSync {

bool ConfiguredActiveSyncUsesSerial();

// WM5 makes one TCP connection for the control messages and a second for RAPI.
// The emulation thread owns the guest network; all file and profile work runs here.
class ActiveSyncSession {
   public:
    // legacy is a handheld before Windows Mobile 5, over net/LegacySyncLink: Pipe(0) is the handheld's
    // control connection, Pipe(1) the RAPI connection the computer opens to it.
    enum class Transport { usb, serial, dma, legacy };
    explicit ActiveSyncSession(bool serial = false, bool listApplications = false)
        : ActiveSyncSession(serial ? Transport::serial : Transport::usb, listApplications) {}
    explicit ActiveSyncSession(Transport transport, bool listApplications = false)
        : transport(transport), listApplications(listApplications) {}
    ~ActiveSyncSession();
    ActiveSyncSession(const ActiveSyncSession&) = delete;
    ActiveSyncSession& operator=(const ActiveSyncSession&) = delete;

    // How long a sync waits, in the guest's time (GuestClock). Shorter in tests.
    struct Waits {
        using Time = std::chrono::milliseconds;
        Time ask{2000};           // between questions whether the device is still syncing
        Time often{5000};         // asked much more after the start and the first request
        Time finish{3000};        // quiet after the last folder before the end
        Time confirm{20000};      // for word of the last answer
        Time stop{30000};         // quiet with folders left to sync
        Time syncing{1200000};    // the same while it says it is syncing: 100 large items take WM5 5 minutes
        Time silent{60000};       // quiet after an empty estimate, when the device never says that
        Time begin{60000};        // for the first request, and for an earlier sync to end
        // Only Transport::legacy.
        Time rapi{20000};         // for the handheld to take the RAPI connection, unless it keeps refusing
        Time ping{5000};          // between questions whether it is still there
        Time answer{20000};       // for its answer
    };
    void SetWaits(const Waits& times) { waits = times; }
    void SetRapiAccess(std::shared_ptr<RapiAccess> access) { rapiAccess = std::move(access); }
    void Start();
    void Stop();
    // The guest's time, often, from the emulation thread. Every wait for the guest then follows it.
    void SetGuestTime(uint64_t ns) { clock.Update(ns); }
    bool Running() const { return running; }
    // Running, and not only holding the connection open for the file list after the sync.
    bool Busy() const { return running && !kept; }
    // Still waiting for the handheld's first connection.
    bool Waiting() const { return running && !connections; }
    // Ends the wait with this message, when the link is known to be dead. Doesn't join the worker.
    void GiveUp(const std::string& why);
    // Transport::legacy: the session has ended because the handheld didn't take the RAPI connection, and for
    // no other reason. It then hangs up, and a new link and session usually get through. Any thread.
    bool RapiUnavailable() const { return !running && rapiUnavailable; }
    // Read after Running becomes false.
    const std::string& Applications() const { return applications; }
    const std::string& ApplicationError() const { return applicationError; }
    SyncPipe& Pipe(size_t channel) { return *pipes[channel]; }
    // A pipe for a new guest connection to desktop port 26675, or nullptr while Pocket Outlook
    // sync isn't running. Called from the emulation thread.
    std::shared_ptr<SyncPipe> AcceptAirSync();
    // What the guest network did, for the log when the guest doesn't connect.
    std::atomic<unsigned> wakeups{0}, connections{0}, refused{0};
    // Transport::legacy's RAPI connection. The session wants it, then the link says how that goes and tries
    // again after a refusal or silence until the pipes close. It counts the refusals before it says refused.
    enum class RapiPort { idle, wanted, refused, silent, connected };
    std::atomic<RapiPort> rapiPort{RapiPort::idle};
    std::atomic<unsigned> rapiRefusals{0};

   private:
    void Run();
    void ReadApplications(SyncStream& control, SyncStream& rapi);
    // Waits for the link to connect Pipe(1), for 10 refusals or waits.rapi. Calls slow once when the first try
    // fails.
    void WaitForRapiPort(const std::function<void()>& slow);
    std::string FailureText(const std::exception& failure);
    // Serves Desktop AirSync until the guest's sync finishes. Returns the summary.
    std::string SyncPocketOutlook(FrondRapi* client, SyncProfile& profile, const std::string& key,
                                  const std::string& guid, const std::vector<PimKind>& kinds);
    std::mutex airMutex;
    AirSyncServer* air{nullptr};
    std::vector<std::thread> airThreads;
    std::vector<std::shared_ptr<SyncPipe>> airPipes;
    std::array<std::shared_ptr<SyncPipe>, 2> pipes{std::make_shared<SyncPipe>(), std::make_shared<SyncPipe>()};
    const Transport transport;
    const bool listApplications;
    std::string applications, applicationError;
    std::mutex gaveUpMutex;
    std::string gaveUp;
    std::shared_ptr<RapiAccess> rapiAccess;
    Waits waits;
    GuestClock clock;
    std::thread worker;
    std::atomic<bool> running{false}, kept{false}, rapiUnavailable{false};
};

}  // namespace frondSync

#endif
