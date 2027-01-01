#pragma once

// Contacts, Calendar and Tasks of a Sony Ericsson P800, P900 or P910i synced with the machine's profile over the
// PC link. Frond starts the phone's own Remote sync through ConSvr, and the phone then connects
// to the PC as a SyncML client. The profile's queued .sis files go in through the phone's installer after a sync, or
// by themselves. Runs on the emulation thread and pumps the guest while it waits.

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

#include "ConSvr.h"
#include "NokiaSync.h"
#include "SyncManager.h"
#include "SyncMl.h"
#include "SyncStore.h"
#include "net/MRouterFileSession.h"
#include "net/MRouterInstall.h"

namespace frondSync {

class PhoneSync {
   public:
    // pump runs the guest for 5 ms and throws to stop the sync. run does the same without a chance to stop.
    // ask shows the installer's questions, and may pump too.
    using Ask = frondNet::mRouterFiles::InstallClient::Ask;
    PhoneSync(frondNet::SlirpIp& network, std::function<void()> pump, std::function<void()> run, Ask ask = {})
        : network(&network), pump(std::move(pump)), run(std::move(run)), ask(std::move(ask)) {}

    // The sync's summary. Throws when it fails, with the changes of an unfinished database dropped.
    std::string Run() {
        return Job([this] {
            auto message = Exchange();
            assignment.lastSync = NowSeconds();
            std::string ignored;
            library.FinishAssignment(assignment, ignored);
            std::string failed;
            const auto installed = InstallQueued(failed);
            if (!installed.empty()) message += " " + installed;
            if (!failed.empty()) message += " " + failed;
            return message;
        });
    }

    // writing is called before the first reply with changes for the phone, and may throw to stop the sync. After it
    // the link has to run on to the end.
    static std::string RunNokia(ObexClient& link, const std::function<void()>& writing) {
        PhoneSync job;
        return job.Job([&] {
            std::vector<std::string> wanted;
            for (const auto& store : NokiaSyncStores())
                if (SyncMlServer::Wanted(job.profile, job.key, store))
                    wanted.push_back(store.name == "./Contacts" ? "contacts" : "calendar");
            if (wanted.empty()) return std::string("Nothing is set to sync.");
            SyncMlResult result;
            try {
                result = SyncNokiaPhone(link, job.profile, job.key, job.key + "/" + job.assignment.generation,
                    [&](const std::string& stage, int done, int total) {
                        if (total) writing();
                        SyncManager::Get().Update([&](SyncStatus& s) {
                            s.stage = stage;
                            s.done = done;
                            s.total = total;
                        });
                    }, {}, &result);
            } catch (const std::exception& e) {
                // Nothing left the computer, so the error says it all.
                if (!result.deviceChanged && result.unconfirmed.empty()) throw;
                throw std::runtime_error(std::string(e.what()) + (result.unconfirmed.empty() ?
                    " Some changes are already on the phone. Sync again to finish." :
                    " Some changes may already be on the phone. Sync again to finish."));
            }
            job.assignment.lastSync = NowSeconds();
            std::string ignored;
            job.library.FinishAssignment(job.assignment, ignored);
            return Summary(result, wanted);
        });
    }

    // Queues a .sis for this phone and installs everything queued for it. Throws when a file couldn't go on.
    std::string Install(const std::string& name, const Bytes& sis) {
        return Job([&] {
            InstallItem item;
            std::string error, failed;
            if (!profile.QueueInstall(key, name, sis, item, error, "sis")) throw std::runtime_error(error);
            std::string installed;
            try {
                installed = InstallQueued(failed);
            } catch (...) {
                // A stopped install isn't tried again at the next sync.
                profile.RemoveInstall(item.id, error);
                throw;
            }
            if (!failed.empty()) throw std::runtime_error(installed.empty() ? failed : failed + " " + installed);
            return installed;
        });
    }

   private:
    PhoneSync() = default;

    std::string Job(const std::function<std::string()>& job) {
        auto& manager = SyncManager::Get();
        if (manager.Status().state == SyncStatus::State::syncing) throw std::runtime_error("A sync is already running.");
        if (network && !network->MRouterRegistered()) throw std::runtime_error("Connect the phone in PC connect mode.");
        manager.Update([&](SyncStatus& s) {
            const auto count = s.syncs;
            s = {};
            s.syncs = count;
            s.state = SyncStatus::State::syncing;
            s.transport = network ? "serial" : "usb";
            s.stage = "connecting";
        });
        try {
            Open();
            const auto message = job();
            End(true, message);
            return message;
        } catch (const std::exception& e) {
            End(false, e.what());
            throw;
        }
    }

    static constexpr uint16_t port = 8080;
    static constexpr int stepsPerSecond = 200;  // of guest time
    // The phone writes a message's items before it answers, and shows its own dialogs first.
    static constexpr int idleSeconds = 90;

    void End(bool ok, const std::string& message) {
        if (profile.IsOpen() && !key.empty()) profile.Log(key, "Phone sync: " + message);
        SyncManager::Get().Update([&](SyncStatus& s) {
            s.state = ok ? SyncStatus::State::done : SyncStatus::State::failed;
            s.message = message;
            ++s.syncs;
        });
    }

    void Open() {
        auto& manager = SyncManager::Get();
        const auto options = manager.Options();
        std::string error;
        const auto check = [&](bool ok) {
            if (!ok) throw std::runtime_error(error);
        };
        if (options.machineKey.empty()) throw std::runtime_error("Choose a machine in Sync settings before syncing.");
        check(library.Open(manager.Root(), error));
        key = MachineDeviceKey(options.machineKey);
        const auto assigned = library.FindAssignment(key);
        const std::string wanted = !options.profile.empty() ? options.profile : assigned ? std::string() : "Default";
        auto chosen = wanted.empty() ? library.FindProfile(assigned->profileId) : library.FindProfile(wanted);
        if (!chosen && !wanted.empty()) {
            ProfileInfo made;
            check(library.CreateProfile(wanted, made, error));
            chosen = made;
        }
        if (!chosen) throw std::runtime_error("The device's sync profile is gone. Choose one in Sync.");
        check(lock.Acquire(library.Root(), chosen->id, error));
        const auto current = library.FindProfile(chosen->id);
        if (!current || current->folder != chosen->folder) throw std::runtime_error("The sync profile changed.");
        check(profile.Open(library.ProfilePath(*current), error));
        check(library.Assign(key, current->id, error, "symbian"));
        const auto selected = library.FindAssignment(key);
        if (!selected || selected->profileId != current->id)
            throw std::runtime_error("The device's profile assignment changed.");
        assignment = *selected;
        manager.Update([&](SyncStatus& s) { s.profile = current->name; });
    }

    // The programs that went on, with what didn't in failed. A file that wasn't tried stays queued.
    std::string InstallQueued(std::string& failed) {
        using namespace frondNet::mRouterFiles;
        std::string installed;
        for (const auto& item : profile.PendingInstalls(key)) {
            if (item.target != "sis") continue;
            SyncManager::Get().Update([](SyncStatus& s) { s.stage = "install"; });
            bool stopped = false;
            const auto step = [&] {
                stopped = true;
                pump();
                stopped = false;
            };
            const auto question = [&](const InstallQuestion& q) {
                if (!ask) return InstallAnswer{};
                stopped = true;
                auto answer = ask(q);
                stopped = false;
                return answer;
            };
            std::string message = "Installed";
            bool ok = false;
            try {
                Bytes sis;
                if (!profile.LoadInstall(item.id, sis)) throw std::runtime_error("The queued file is damaged.");
                Session link(*network, network->MRouterFiles(), "install", step, std::chrono::minutes(5));
                InstallClient phone(link);
                const auto product = phone.Install(item.fileName, sis, question, [](size_t done, size_t total) {
                    SyncManager::Get().Update([&](SyncStatus& s) {
                        s.done = int(done);
                        s.total = int(total);
                    });
                });
                ok = true;
                installed += (installed.empty() ? "Installed " : ", ") + (product.empty() ? item.fileName : product);
            } catch (const std::exception& e) {
                if (stopped) throw;
                message = e.what();
                // An installer that stopped leaves the phone's service unusable.
                if (message == "The phone's install connection closed.") message = "The phone's installer stopped. Restart the phone and try again.";
                failed += (failed.empty() ? "" : " ") + item.fileName + ": " + message;
            }
            profile.FinishInstall(item.id, ok, message);
        }
        return installed.empty() ? installed : installed + ".";
    }

    std::string Exchange() {
        using frondNet::MRouterStream;
        const std::vector<SyncMlStore> stores{
            {"contacts", {PimKind::contacts}, "text/x-vcard", "2.1"},
            {"calendar", {PimKind::calendar, PimKind::tasks}, "text/x-vcalendar", "1.0"}};
        std::vector<ConSvr::Task> tasks{{"Contacts", "contacts", ConSvr::contactsAdapter, true},
                                        {"Calendar", "calendar", ConSvr::calendarAdapter, true}};
        std::vector<std::string> wanted;
        for (auto& task : tasks) {
            const auto& store = task.database == stores[0].name ? stores[0] : stores[1];
            task.enabled = SyncMlServer::Wanted(profile, key, store);
            if (task.enabled) wanted.push_back(task.database);
        }
        if (wanted.empty()) return "Nothing is set to sync.";

        // The phone's connection to the PC. Closed on every way out.
        struct Listener {
            std::weak_ptr<MRouterStream> stream;
            std::shared_ptr<MRouterStream> Get() const {
                auto s = stream.lock();
                if (!s) throw std::runtime_error("The PC link closed.");
                return s;
            }
            ~Listener() {
                if (auto s = stream.lock()) s->Close();
            }
        } listener{network->MRouterSyncServer()};
        listener.Get()->Close();

        // Swapped for one that can't stop while the phone is told to give up.
        bool stopped = false;
        std::function<void()> step = [&] {
            stopped = true;
            pump();
            stopped = false;
        };
        // The phone may still be ending a sync that was stopped. It has to find the port closed, or it goes on trying.
        std::optional<frondNet::mRouterFiles::Session> link;
        std::optional<ConSvr> service;
        for (int i = 0;; ++i) {
            try {
                link.emplace(*network, network->MRouterSync(), "sync", [&] { step(); }, std::chrono::seconds(60));
                service.emplace(*link);
                if (!service->Busy()) break;
            } catch (const std::runtime_error&) {
                if (stopped) throw;
                // After a link that dropped, the phone waits for its old connection to time out.
                throw std::runtime_error("The phone's sync service isn't answering. Try again in five minutes or restart the phone.");
            }
            if (i == 30) throw std::runtime_error("The phone is busy with another sync, or its Control panel is open.");
            service.reset();
            link.reset();
            for (int j = 0; j < stepsPerSecond; ++j) pump();
        }
        auto& phone = *service;
        listener.Get()->Listen(port);
        const std::string name = "Frond";
        const auto id = phone.Prepare(name, std::string("http://") + frondNet::mRouterHostText + ":" + std::to_string(port) + "/sync", tasks);

        SyncMlServer server(profile, key, key + "/" + assignment.generation, stores, [](const std::string& store, int done, int total) {
            SyncManager::Get().Update([&](SyncStatus& s) {
                s.stage = store;
                s.done = done;
                s.total = total;
            });
        });
        SyncMlHttp http;
        phone.Start(id, name);
        try {
            std::string out;
            size_t written = 0;
            int idle = 0, quiet = 0;
            unsigned connection = listener.Get()->Connections();
            const auto finished = [&] {
                for (const auto& database : wanted)
                    if (!server.Finished(database)) return false;
                return true;
            };
            for (;;) {
                auto stream = listener.Get();
                if (connection != stream->Connections()) {
                    connection = stream->Connections();
                    http.Reset();
                    out.clear();
                    written = 0;
                }
                bool active = false;
                uint8_t data[4096];
                while (const auto count = stream->Read(data, sizeof(data))) {
                    http.Add(data, count);
                    active = true;
                }
                std::string body;
                if (active)
                    for (auto event = http.Next(body); event != SyncMlHttp::Event::none; event = http.Next(body))
                        out += event == SyncMlHttp::Event::expectContinue ? SyncMlHttp::Continue() : SyncMlHttp::Reply(server.Handle(body));
                while (written < out.size()) {
                    const auto count = std::min(out.size() - written, MRouterStream::segmentBytes);
                    if (!stream->Write(reinterpret_cast<const uint8_t*>(out.data()) + written, count)) break;
                    written += count;
                    active = true;
                }
                if (written && written == out.size()) {
                    out.clear();
                    written = 0;
                }
                pump();
                idle = active ? 0 : idle + 1;
                if (idle && idle % (2 * stepsPerSecond) == 0) {
                    // The phone keeps its anchors after the last reply, so its sync has to end by itself.
                    quiet = phone.Busy() ? 0 : quiet + 1;
                    if (quiet && finished()) break;
                    if (quiet >= 3) throw std::runtime_error("The phone ended the sync early. Look at its Remote sync settings.");
                }
                if (idle > idleSeconds * stepsPerSecond) {
                    if (finished()) break;
                    throw std::runtime_error("The phone stopped answering.");
                }
            }
        } catch (...) {
            step = run;
            try {
                phone.Stop(id, name);
            } catch (const std::exception&) {
            }
            throw;
        }
        return Summary(server.Result(), wanted);
    }

    static std::string Summary(const SyncMlResult& result, const std::vector<std::string>& wanted) {
        const auto count = [](unsigned n, const char* one, const char* many) { return std::to_string(n) + (n == 1 ? one : many); };
        std::string message;
        for (const auto& [kind, label] : {std::pair{PimKind::contacts, "Contacts"}, std::pair{PimKind::calendar, "Calendar"}, std::pair{PimKind::tasks, "Tasks"}}) {
            const auto found = result.counts.find(kind);
            const bool on = std::find(wanted.begin(), wanted.end(), kind == PimKind::contacts ? "contacts" : "calendar") != wanted.end();
            if (!on || (kind == PimKind::tasks && found == result.counts.end())) continue;
            const auto c = found == result.counts.end() ? PimSyncCounts{} : found->second;
            message += std::string(message.empty() ? "" : " ") + label + " synced: " + std::to_string(c.uploaded) + " to the phone, " +
                       std::to_string(c.downloaded) + " from it, " + std::to_string(c.deleted) + " deleted";
            if (c.conflicts) message += ", " + std::to_string(c.conflicts) + " changed on both sides kept as copies";
            message += ".";
        }
        if (result.phoneOnly) message += " " + count(result.phoneOnly, " entry stays", " entries stay") + " on the phone only.";
        if (result.pcOnly) message += " " + count(result.pcOnly, " record doesn't fit", " records don't fit") + " the phone.";
        if (result.refused) message += " The phone refused " + count(result.refused, " change.", " changes.");
        return message;
    }

    frondNet::SlirpIp* network = nullptr;
    const std::function<void()> pump, run;
    const Ask ask;
    std::string key;
    SyncLibrary library;
    ProfileSyncLock lock;
    SyncProfile profile;
    Assignment assignment;
};

}  // namespace frondSync
