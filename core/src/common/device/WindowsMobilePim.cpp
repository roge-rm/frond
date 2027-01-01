#include "WindowsMobilePim.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "../sync/ActiveSyncPartnership.h"
#include "../sync/SynceRapi.h"
#include "../sync/SyncManager.h"

namespace frondDevice {

frondSync::ActiveSyncSession::Waits mobilePimWaits;

namespace {

using frondSync::AirSyncServer;
using frondSync::PimAction;
using frondSync::SyncJudge;
using frondSync::SyncPipe;
using Millis = std::chrono::milliseconds;

constexpr uint16_t airSyncPort = 26675;

struct Failure {
    Error error;
};
[[noreturn]] void Fail(ErrorCode code, const std::string& message) { throw Failure{{code, {}, 0, true, message}}; }
void Must(bool ok, const std::string& error, ErrorCode code = ErrorCode::failed) {
    if (!ok) Fail(code, error);
}

// One of the handheld's connections. The session's thread moves its bytes, a thread of its own serves it.
class Connection {
   public:
    Connection(AirSyncServer& server, std::unique_ptr<ByteLink> made) : link(std::move(made)), stream(*this) {
        thread = std::thread([this, &server] {
            server.Serve(stream);
            served = true;
        });
    }
    ~Connection() {
        pipe->Close();
        thread.join();
        link->Close();
    }
    // False once it's over.
    bool Pump() {
        uint8_t in[4096];
        while (!ended && pipe->RoomFromDevice() >= sizeof in) {
            const long n = link->Read(in, sizeof in, 0);
            if (n < 0) ended = true, pipe->FinishInput();
            if (n <= 0) break;
            pipe->DeviceToHost(in, size_t(n));
        }
        for (;;) {
            if (out.empty()) {
                sending = true;  // before the queue is empty
                out.resize(4096);
                out.resize(pipe->HostToDevice(out.data(), out.size()));
                if (out.empty()) sending = false;
            }
            if (out.empty()) return !served;
            const long n = link->Write(out.data(), out.size(), 0);
            if (n < 0) {
                // The thread may still be in a question.
                pipe->Close();
                out.clear();
                return !served;
            }
            if (!n) return true;
            out.erase(out.begin(), out.begin() + n);
        }
    }

   private:
    class Stream final : public frondSync::SyncStream {
       public:
        explicit Stream(Connection& of) : of(of), end(of.pipe) {}
        long Read(uint8_t* out, size_t max, int ms) override { return end.Read(out, max, ms); }
        bool Write(const uint8_t* data, size_t size) override { return end.Write(data, size); }
        bool Drained() override { return end.Drained() && !of.sending; }
        void Abort() override { end.Abort(); }

       private:
        Connection& of;
        SyncPipe::End end;
    };
    std::unique_ptr<ByteLink> link;
    std::shared_ptr<SyncPipe> pipe{std::make_shared<SyncPipe>()};
    std::vector<uint8_t> out;
    std::atomic<bool> sending{false}, served{false};
    bool ended{false};
    Stream stream;
    std::thread thread;
};

// Runs the caller's questions on the session's thread for the connections, which wait for them.
class Questions {
   public:
    template <class Answer, class Question>
    std::function<std::optional<Answer>(const Question&)> Wrap(const std::function<std::optional<Answer>(const Question&)>& ask) {
        if (!ask) return {};
        return [this, ask](const Question& question) {
            std::optional<Answer> answer;
            Call([&] { answer = ask(question); });
            return answer;
        };
    }
    // The judge's wait.
    bool Wait(bool answered) {
        std::unique_lock lock(mutex);
        if (!answered) changed.wait_for(lock, Millis(20), [&] { return over; });
        return !over;
    }
    // The session's thread.
    void Serve() {
        std::unique_lock lock(mutex);
        if (!task) return;
        const auto run = task;
        lock.unlock();
        (*run)();
        lock.lock();
        task = nullptr;
        changed.notify_all();
    }
    void End() {
        std::lock_guard lock(mutex);
        over = true;
        task = nullptr;
        changed.notify_all();
    }

   private:
    void Call(const std::function<void()>& run) {
        std::unique_lock lock(mutex);
        if (over) return;
        task = &run;
        changed.notify_all();
        changed.wait(lock, [&] { return !task; });
    }
    std::mutex mutex;
    std::condition_variable changed;
    const std::function<void()>* task{nullptr};
    bool over{false};
};

class Job {
   public:
    Job(MobilePimSession& session, const SyncRequest& request, const JobControl& control, SyncJudge& judge)
        : session(session), request(request), control(control), judge(judge) {
        if (control.deadlineMs) deadline = NowNs() + control.deadlineMs * 1000000;
        clock.Update(NowNs());
    }

    void Preview(JobReport& report) {
        if (session.inHand) Fail(ErrorCode::unsupported, "A sync in hand has no preview.");
        Open(true);
        AirSyncServer server(profile, key, kinds, &clock);
        report.plan = MakePlan(server);
        report.message = Joined("Preview only.", profile.UpgradeNote());
    }

    void Sync(JobReport& report) {
        Must(!session.inHand || request.within, "This sync has to go on within the one in hand.", ErrorCode::refused);
        Open(false);
        AirSyncServer server(profile, key, kinds, session.inHand ? &session.inHand->clock : &clock);
        report.plan = MakePlan(server);
        if (request.expected && *request.expected != report.plan->token)
            Fail(ErrorCode::changed, "The profile changed since the preview.");
        if (kinds.empty()) {
            report.message = Joined("Nothing to sync.", profile.UpgradeNote());
            return;
        }
        Stopped();
        if (control.beforeFirstWrite && !control.beforeFirstWrite(&*report.plan))
            Fail(ErrorCode::cancelled, "Stopped before the first write.");
        std::string error;
        // Refused while changes from the handheld wait in the other profile.
        if (!request.within) {
            Must(library.Assign(key, info.id, error, "winmo"), error, ErrorCode::refused);
            Partner(report);
        }
        Tell(Progress::Stage::preparing);
        server.SetDeviceTimeZone(frondSync::ReadActiveSyncTimeZone(session.client));
        if (session.inHand && !FrondRapiConnected(session.client)) Fail(ErrorCode::disconnected, "Windows Mobile disconnected.");
        Run(server, report);
    }

    bool lost{false};

   private:
    uint64_t NowNs() const {
        return session.network ? session.network->NowNs()
                               : uint64_t(std::chrono::nanoseconds(session.inHand->clock.Now().time_since_epoch()).count());
    }
    static std::string Joined(std::string text, const std::string& more) { return more.empty() ? text : text + " " + more; }
    void Tell(Progress::Stage stage) {
        if (control.progress) control.progress({stage, {}, 0, {}});
    }
    // Why it can't go on, if so.
    void Stopped() {
        if (lost || !FrondRapiConnected(session.client)) Fail(ErrorCode::disconnected, "The link to the handheld is gone.");
        if (session.cancelled()) Fail(ErrorCode::cancelled, "Cancelled.");
        if (deadline && NowNs() >= deadline) Fail(ErrorCode::timedOut, "The sync took too long.");
    }

    void Open(bool preview) {
        auto& manager = frondSync::SyncManager::Get();
        std::string error;
        Must(library.Open(request.root.empty() ? manager.Root() : request.root, error), error);
        const bool known = session.guid.find_first_not_of('0') != std::string::npos;
        if (request.deviceKey.empty() && !known && !request.within) Fail(ErrorCode::refused, "The handheld has no id of its own, so give it a key.");
        key = request.deviceKey.empty() ? "winmo:" + session.guid : frondSync::MachineDeviceKey(request.deviceKey);
        const auto assigned = library.FindAssignment(key);
        const std::string wanted = !request.profile.empty() ? request.profile : assigned ? std::string() : "Default";
        auto chosen = wanted.empty() ? library.FindProfile(assigned->profileId) : library.FindProfile(wanted);
        if (!chosen && !wanted.empty()) {
            chosen.emplace();
            Must(library.CreateProfile(wanted, *chosen, error), error);
        }
        if (!chosen) Fail(ErrorCode::notFound, "The device's sync profile is gone. Choose one in Sync.");
        if (!request.within) Must(lock.Acquire(library.Root(), chosen->id, error), error, ErrorCode::busy);
        const auto current = library.FindProfile(chosen->id);
        if (!current || current->folder != chosen->folder) Fail(ErrorCode::changed, "The sync profile changed.");
        info = *current;
        Must(profile.Open(library.ProfilePath(info), error), error);
        for (const auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks})
            if (judge.Action(kind, profile.GetPimAction(key, kind)) != PimAction::skip) kinds.push_back(kind);
        pairing = profile.ActiveSyncPairing(key);
        if (!preview && !kinds.empty() && pairing.empty())
            Fail(ErrorCode::refused, "The handheld was connected as a guest. Ask for a partnership in Sync first.");
    }

    SyncPlan MakePlan(AirSyncServer& server) {
        SyncJudge planned = judge;
        planned.decide = nullptr;
        planned.decideMatch = nullptr;
        planned.decideRemovals = nullptr;
        planned.decisions.clear();
        SyncPlan plan;
        plan.token = server.Plan(planned);
        plan.complete = kinds.empty();
        plan.writes = !kinds.empty();
        if (!kinds.empty()) plan.note = "The handheld says what changed there during the sync, so more can come up.";
        for (const auto kind : kinds) {
            SyncPlan::Part part{{kind}};
            for (const auto& c : planned.changes) {
                if (c.kind != kind || c.allowed.size() == 1) continue;
                if (c.what == SyncChange::What::conflict) ++part.conflicts;
                else if (c.what == SyncChange::What::remove) ++part.deleted;
                else ++(c.to == SyncSide::device ? part.toDevice : part.fromDevice);
            }
            plan.parts.push_back(part);
        }
        plan.changes = std::move(planned.changes);
        plan.removals = std::move(planned.removals);
        return plan;
    }

    // Finds this profile's partnership on the handheld, or makes it.
    void Partner(JobReport& report) {
        std::string error;
        if (pairing == "confirmed") {
            if (frondSync::HasActiveSyncPartnership(session.client, profile.PcId(), session.guid)) return;
            Must(profile.ClearConfirmedActiveSyncPairing(key, error), error);
        }
        Must(frondSync::AirSyncNewPartnership(profile, key, error), error);
        partner = frondSync::EnsureActiveSyncPartnership(session.client, profile.PcId(), session.guid, [&] {
            Must(frondSync::AirSyncNewFolderList(profile, key, error), error);
            report.changed = true;
        });
        Must(profile.ConfirmActiveSyncPairing(key, error), error);
    }

    void Run(AirSyncServer& server, JobReport& report) {
        Questions questions;
        judge.decide = questions.Wrap(judge.decide);
        judge.decideMatch = questions.Wrap(judge.decideMatch);
        judge.decideRemovals = questions.Wrap(judge.decideRemovals);
        judge.wait = [&](bool answered) { return questions.Wait(answered); };
        server.SetJudge(judge);
        if (session.inHand) return Serve(server, questions, report);
        const auto listener = session.network->Listen(airSyncPort);
        if (!listener) Fail(ErrorCode::busy, "Port 26675 is in use.");
        std::vector<std::unique_ptr<Connection>> open;
        struct Meanwhile {
            std::function<void()>& run;
            ~Meanwhile() { run = nullptr; }
        } meanwhile{session.meanwhile};
        session.meanwhile = [&] {
            clock.Update(NowNs());
            if (auto made = listener->Accept(0)) open.push_back(std::make_unique<Connection>(server, std::move(made)));
            for (size_t i = 0; i < open.size();)
                if (open[i]->Pump()) ++i;
                else open.erase(open.begin() + long(i));
        };
        Tell(Progress::Stage::reading);
        std::optional<Error> stopped;
        const auto check = [&] {
            try {
                Stopped();
            } catch (const Failure& failure) {
                stopped = failure.error;
            }
            return stopped.has_value();
        };
        const frondSync::DesktopSyncHost host{
            [&] { return clock.Now(); }, [&] { return stopped || check(); },
            [&](Millis time) {
                for (const auto end = clock.Now() + time; !stopped && !check() && clock.Now() < end;) {
                    questions.Serve();
                    if (!session.idle(20)) lost = !session.cancelled();
                }
            }};
        const auto failure = frondSync::RunDesktopSync(session.client, server, profile.PcId(), session.guid, kinds, mobilePimWaits, host);
        // Nothing is half done: a request that waits for an answer is undone, and the handheld sends it again.
        server.Stop();
        questions.End();
        open.clear();
        session.meanwhile = nullptr;
        Finish(server, report);
        if (!server.LastError().empty()) profile.Log(key, "ActiveSync: Pocket Outlook: " + server.LastError());
        if (stopped || !failure.empty()) {
            Error error = stopped.value_or(Error{ErrorCode::failed, {}, 0, true, failure});
            profile.Log(key, "ActiveSync: " + error.message);
            if (error.code == ErrorCode::disconnected && unsure) {
                error.code = ErrorCode::uncertain;
                error.message = "The link to the handheld went before it said it had everything. Sync again to finish.";
            }
            throw Failure{error};
        }
        std::string error;
        Must(server.FinishActions(error), error);
        if (auto now = library.FindAssignment(key); now && now->profileId == info.id) {
            now->lastSync = frondSync::NowSeconds();
            if (partner) now->userId = partner;
            Must(library.FinishAssignment(*now, error), error);
        }
        unsigned waiting = 0;
        for (const auto kind : kinds) waiting += judge.Receipt(kind).deferred;
        report.message = "Pocket Outlook synced.";
        if (waiting) report.message += " " + std::to_string(waiting) + (waiting == 1 ? " change waits." : " changes wait.");
        if (unsure) report.message += " The handheld didn't confirm everything, sync again to finish.";
        report.message = Joined(report.message, profile.UpgradeNote());
        profile.Log(key, "ActiveSync: " + report.message);
    }
    // The session in hand has the connections and its own link's end, log and words.
    void Serve(AirSyncServer& server, Questions& questions, JobReport& report) {
        const auto& hand = *session.inHand;
        std::optional<Error> stopped;
        const frondSync::DesktopSyncHost host{
            [&] { return hand.clock.Now(); },
            [&] {
                if (hand.ended()) return true;
                if (session.cancelled()) stopped = Error{ErrorCode::cancelled, {}, 0, true, "Cancelled."};
                else if (deadline && NowNs() >= deadline) stopped = Error{ErrorCode::timedOut, {}, 0, true, "The sync took too long."};
                return stopped.has_value();
            },
            [&](Millis time) {
                for (const auto end = std::chrono::steady_clock::now() + time;;) {
                    questions.Serve();
                    const auto left = end - std::chrono::steady_clock::now();
                    if (left <= left.zero()) return;
                    std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(left, Millis(20)));
                }
            }};
        Tell(Progress::Stage::reading);
        hand.serve(&server);
        const auto failure = frondSync::RunDesktopSync(session.client, server, profile.PcId(), session.guid, kinds, hand.waits, host);
        server.Stop();
        questions.End();
        hand.serve(nullptr);
        if (!server.LastError().empty()) profile.Log(key, "ActiveSync: Pocket Outlook: " + server.LastError());
        Finish(server, report);
        if (stopped) throw Failure{*stopped};
        if (!failure.empty()) Fail(hand.ended() ? ErrorCode::disconnected : ErrorCode::failed, failure);
        std::string error;
        Must(server.FinishActions(error), error);
        report.message = frondSync::AirSyncSummary(server);
    }
    void Finish(AirSyncServer& server, JobReport& report) {
        server.FinishReceipts();
        for (const auto kind : kinds) {
            const auto& receipt = judge.Receipt(kind);
            report.changed |= receipt.toDevice || receipt.unconfirmed ||
                              std::any_of(receipt.touched.begin(), receipt.touched.end(),
                                          [](const auto& t) { return t.to == SyncSide::device; });
            unsure |= receipt.unconfirmed != 0;
        }
    }

    MobilePimSession& session;
    const SyncRequest& request;
    const JobControl& control;
    SyncJudge& judge;
    uint64_t deadline{0};
    frondSync::GuestClock clock;
    frondSync::SyncLibrary library;
    frondSync::ProfileSyncLock lock;
    frondSync::SyncProfile profile;
    frondSync::ProfileInfo info;
    std::string key, pairing;
    std::vector<PimKind> kinds;
    uint32_t partner{0};
    bool unsure{false};
};

}  // namespace

Result<JobReport> SyncMobilePim(MobilePimSession& session, const SyncRequest& request, const JobControl& control,
                                SyncJudge judge, bool preview) {
    Result<JobReport> r;
    try {
        Job job(session, request, control, judge);
        if (preview) job.Preview(r.value);
        else job.Sync(r.value);
    } catch (const Failure& failure) {
        r.error = failure.error;
    } catch (const std::exception& failure) {
        const bool up = FrondRapiConnected(session.client);
        r.error = {up ? ErrorCode::failed : ErrorCode::disconnected, {}, 0, true, up || session.inHand ? failure.what() : "The link to the handheld is gone."};
    }
    if (!r.ok() && r.value.changed) r.value.rollback = JobReport::Rollback::notPossible;
    if (!preview) r.value.receipts = judge.Receipts(session.kinds, r.ok());
    return r;
}

}  // namespace frondDevice
