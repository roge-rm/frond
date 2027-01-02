#pragma once

// Contacts, Calendar and Tasks of a Sony Ericsson P800, P900 or P910i synced with the machine's profile over the
// PC link. Frond starts the phone's own Remote sync through ConSvr, and the phone then connects
// to the PC as a SyncML client. The profile's queued .sis files go in through the phone's installer after a sync, or
// by themselves. Runs on the emulation thread and pumps the guest while it waits.

#include <algorithm>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>

#include "ConSvrSync.h"
#include "NokiaSync.h"
#include "PhoneInstallStatus.h"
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
    PhoneSync(frondNet::MRouterNetwork& network, std::function<void()> pump, std::function<void()> run, Ask ask = {})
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
                if (!OnPhone(result)) throw;
                throw std::runtime_error(e.what() + Unfinished(result));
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
        if (network && !network->Registered()) throw std::runtime_error("Connect the phone in PC connect mode.");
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
            PhoneInstallStatus status;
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
                status.Answer(q, answer);
                stopped = false;
                return answer;
            };
            std::string message = "Installed";
            bool ok = false;
            try {
                Bytes sis;
                if (!profile.LoadInstall(item.id, sis)) throw std::runtime_error("The queued file is damaged.");
                Session link(*network, network->Files(), "install", step, std::chrono::minutes(5));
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
                message = status.Failure(e);
                if (status.uncertain) {
                    if (!profile.FinishInstall(item.id, false, message))
                        message += " Couldn't update the install queue. Check it before syncing again.";
                    throw std::runtime_error(item.fileName + ": " + message);
                }
                if (stopped) throw;
                failed += (failed.empty() ? "" : " ") + item.fileName + ": " + message;
            }
            profile.FinishInstall(item.id, ok, message);
        }
        return installed.empty() ? installed : installed + ".";
    }

    std::string Exchange() {
        ConSvrSync sync;
        sync.stores = PSeriesSyncStores();
        std::vector<std::string> wanted;
        for (const auto& store : sync.stores) {
            auto task = PSeriesTask(store.name);
            task.enabled = SyncMlServer::Wanted(profile, key, store);
            if (task.enabled) wanted.push_back(task.database);
            sync.tasks.push_back(std::move(task));
        }
        if (wanted.empty()) return "Nothing is set to sync.";
        SyncMlResult result;
        try {
            result = SyncOverConSvr(*network, profile, key, key + "/" + assignment.generation, sync, {pump, run, {}},
                                    [](const std::string& store, int done, int total) {
                SyncManager::Get().Update([&](SyncStatus& s) {
                    s.stage = store;
                    s.done = done;
                    s.total = total;
                });
            }, &result);
        } catch (const std::exception& e) {
            if (!OnPhone(result)) throw;
            throw std::runtime_error(e.what() + Unfinished(result));
        }
        return Summary(result, wanted);
    }

    // Whether the phone has or may have changes from a sync that failed.
    static bool OnPhone(const SyncMlResult& result) { return result.deviceChanged || !result.unconfirmed.empty(); }
    static std::string Unfinished(const SyncMlResult& result) {
        return result.unconfirmed.empty() ? " Some changes are already on the phone. Sync again to finish." :
                                            " Some changes may already be on the phone. Sync again to finish.";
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

    frondNet::MRouterNetwork* network = nullptr;
    const std::function<void()> pump, run;
    const Ask ask;
    std::string key;
    SyncLibrary library;
    ProfileSyncLock lock;
    SyncProfile profile;
    Assignment assignment;
};

}  // namespace frondSync
