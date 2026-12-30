#ifndef FROND_ACTIVE_SYNC_H
#define FROND_ACTIVE_SYNC_H

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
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
    virtual ~ActiveSyncSession();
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
        Time password{120000};    // for word of a password on the first connection. Windows Mobile 5 is slower after
                                  // each wrong one, up to 65 s for the 16th in a row
        Time unlock{300000};      // for the person to unlock Windows Mobile 6
        Time begin{60000};        // for the first request, and for an earlier sync to end
        // Only Transport::legacy.
        Time rapi{20000};         // for the handheld to take the RAPI connection, unless it keeps refusing
        Time ping{5000};          // between questions whether it is still there
        Time answer{20000};       // for its answer
        Time replication{30000};  // for the handheld to connect for Pocket Outlook
        Time listed{3000};        // for more of its list of records
    };
    void SetWaits(const Waits& times) { waits = times; }
    void SetRapiAccess(std::shared_ptr<RapiAccess> access) { rapiAccess = std::move(access); }
    // For a handheld with a password, before Windows Mobile 6. Set before Start; without it the session ends
    // with a message instead.
    struct PasswordQuestion {
        std::vector<uint16_t> name, model;  // from the information record, zero-terminated. No model from
                                            // Windows Mobile 5.
        int wrongTries;                     // 0 the first time
    };
    // Runs on the session's thread and can take as long as it likes. stopped() turns true once the session or
    // link has ended, and only works during the call. Nothing means the person cancelled. An empty answer, or
    // one over 255 characters (39 for Windows Mobile 5) or with a zero in it, isn't sent and is asked for again.
    using AskPassword =
        std::function<std::optional<std::u16string>(const PasswordQuestion&, const std::function<bool()>& stopped)>;
    void SetAskPassword(AskPassword ask) { askPassword = std::move(ask); }
    // Windows Mobile 6 takes its password on its own screen only. Called with true once it has been asked to
    // show its unlock screen, then once with false when that wait ends, however it ends. The status stage is
    // "unlock" in between, with or without this. Runs on the session's thread: return soon, and don't wait there
    // for the thread that calls Stop. Set before Start.
    using UnlockWait = std::function<void(bool waiting)>;
    void SetUnlockWait(UnlockWait changed) { unlockWait = std::move(changed); }
    void Start();
    void Stop();
    // The guest's time, often, from the emulation thread. Every wait for the guest then follows it.
    void SetGuestTime(uint64_t ns) { clock.Update(ns); }
    bool Running() const { return running; }
    // Running, and not only holding the connection open for the file list after the sync.
    bool Busy() const { return running && !kept; }
    // Still waiting for the handheld's first connection.
    bool Waiting() const { return running && !connections; }
    // Ends the wait with this message, when the link is known to be dead. Doesn't join the worker. hungUp is
    // for a handheld that ended it by itself, which gets another message during the password question.
    void GiveUp(const std::string& why, bool hungUp = false);
    // Transport::legacy: the session has ended because the handheld didn't take the RAPI connection, and for
    // no other reason. It then hangs up, and a new link and session usually get through. Any thread.
    bool RapiUnavailable() const { return !running && rapiUnavailable; }
    // The session has ended because the person cancelled the password question. Any transport and thread.
    bool PasswordCancelled() const { return !running && passwordCancelled; }
    // Read after Running becomes false.
    const std::string& Applications() const { return applications; }
    const std::string& ApplicationError() const { return applicationError; }
    SyncPipe& Pipe(size_t channel) { return *pipes[channel]; }
    // A pipe for a new guest connection to desktop port 26675, or nullptr while Pocket Outlook
    // sync isn't running. Called from the emulation thread.
    virtual std::shared_ptr<SyncPipe> AcceptAirSync();
    // Transport::legacy: a pipe for the handheld's next connection to port 5678, or nullptr unless the session
    // is waiting for one. The first is for commands, the second for records. Called from the link's thread.
    virtual std::shared_ptr<SyncPipe> AcceptReplication();
    // What the guest network did, for the log when the guest doesn't connect.
    std::atomic<unsigned> wakeups{0}, connections{0}, refused{0};
    // Transport::legacy's RAPI connection. The session wants it, then the link says how that goes and tries
    // again after a refusal or silence until the pipes close. It counts the refusals before it says refused.
    enum class RapiPort { idle, wanted, refused, silent, connected };
    std::atomic<RapiPort> rapiPort{RapiPort::idle};
    std::atomic<unsigned> rapiRefusals{0};
    // Not Transport::legacy: the handheld has its password behind it and is about to be asked for its RAPI
    // connection. A second one to port 990 before that is from a handheld that started over.
    std::atomic<bool> rapiExpected{false};
    // True from before a password is sent until its reply, for the link.
    std::atomic<bool> passwordSent{false};
    // Stays true from before the first password is sent, for logs of raw bytes to leave them out.
    std::atomic<bool> passwordGiven{false};

   private:
    void Run();
    void ReadApplications(SyncPipe::End& control, SyncStream& rapi);
    // Waits for the link to connect Pipe(1), for 10 refusals or waits.rapi. Calls slow once when the first try
    // fails.
    void WaitForRapiPort(const std::function<void()>& slow);
    // An answer to AskPassword, wiped when it goes.
    struct Password {
        std::optional<std::u16string> text;
        uint8_t key;
        ~Password();
    };
    // Asks until the handheld takes one of at most longest characters.
    std::unique_ptr<Password> GetPassword(SyncPipe::End& control, PasswordQuestion question, uint8_t key, size_t longest,
                                          Waits::Time wait);
    // Sends it once and returns whether it was right. The handheld's reply is replySize bytes.
    bool SendPassword(SyncPipe::End& stream, const Password& password, size_t replySize, Waits::Time wait);
    // Gets Windows Mobile 5 or 6 past its password, or throws. state is the last number of its information record.
    void Unlock(SyncPipe::End& control, const std::vector<uint16_t>& name, uint32_t major, uint32_t minor, uint32_t state);
    void WaitForUnlock(SyncPipe::End& control, bool asks);
    // Ends the session with this message, or with hungUpText once the handheld has closed its connection.
    [[noreturn]] void Fail(const std::string& why);
    std::string FailureText(const std::exception& failure);
    // Has the guest sync Pocket Outlook with the profile (device/WindowsMobilePim.cpp). Returns the summary.
    std::string SyncPocketOutlook(FrondRapi* client, const SyncLibrary& library, const ProfileInfo& info,
                                  const std::string& machineKey, const std::string& guid);
    // Gives the guest's connections to port 26675 to this server, or ends them.
    void ServeAirSync(AirSyncServer* server);
    // Syncs Pocket Outlook over a legacy handheld's own replication. Returns the summary. files is PocketOutlookCounts'.
    std::string ReplicatePocketOutlook(FrondRapi* client, SyncProfile& profile, const std::string& key,
                                       const std::string& guid, const std::vector<PimKind>& wanted,
                                       std::optional<bool> sendMemos, std::optional<std::set<std::string>>& files);
    std::mutex replicationMutex;
    std::vector<std::shared_ptr<SyncPipe>> replicationPipes;
    bool replicationWanted{false};
    void CloseReplication();
    std::mutex airMutex;
    AirSyncServer* air{nullptr};
    std::vector<std::thread> airThreads;
    std::vector<std::shared_ptr<SyncPipe>> airPipes;
    std::array<std::shared_ptr<SyncPipe>, 2> pipes{std::make_shared<SyncPipe>(), std::make_shared<SyncPipe>()};
    const Transport transport;
    const bool listApplications;
    std::string applications, applicationError;
    std::mutex gaveUpMutex;
    std::string gaveUp, hungUpText;
    std::shared_ptr<RapiAccess> rapiAccess;
    AskPassword askPassword;
    UnlockWait unlockWait;
    Waits waits;
    GuestClock clock;
    std::thread worker;
    std::atomic<bool> running{false}, kept{false}, rapiUnavailable{false}, passwordCancelled{false};
};

// Starts a Desktop AirSync sync on the handheld and waits until it's over, for whoever serves its connections. Returns
// why it failed, or nothing.
struct DesktopSyncHost {
    std::function<std::chrono::steady_clock::time_point()> now;
    std::function<bool()> ended;                          // the link is gone or the sync was stopped
    std::function<void(std::chrono::milliseconds)> rest;  // waits about this long
};
std::string RunDesktopSync(FrondRapi* client, AirSyncServer& server, uint32_t pcId, const std::string& guid,
                           const std::vector<PimKind>& kinds, const ActiveSyncSession::Waits& waits, const DesktopSyncHost& host);
// What the sync manager says about one, once it's over.
std::string AirSyncSummary(AirSyncServer& server);

}  // namespace frondSync

#endif
