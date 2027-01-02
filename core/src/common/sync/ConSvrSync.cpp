#include "ConSvrSync.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>

#include "SyncMlDiscovery.h"
#include "net/MRouterFileSession.h"

namespace frondSync {
namespace {

using frondNet::MRouterStream;
constexpr uint16_t port = 8080;
constexpr int stepsPerSecond = 200;
// The phone writes a message's items before it answers, and shows its own dialogs first.
constexpr int idleSeconds = 90;

}  // namespace

const std::vector<SyncMlStore>& PSeriesSyncStores() {
    static const std::vector<SyncMlStore> stores{{"contacts", {PimKind::contacts}, "text/x-vcard", "2.1"},
                                                 {"calendar", {PimKind::calendar, PimKind::tasks}, "text/x-vcalendar", "1.0"}};
    return stores;
}

ConSvr::Task PSeriesTask(const std::string& store) {
    if (store == "contacts") return {"Contacts", store, ConSvr::contactsAdapter, true};
    return {"Calendar", store, ConSvr::calendarAdapter, true};
}

SyncMlResult SyncOverConSvr(frondNet::MRouterNetwork& network, SyncProfile& profile, const std::string& key, const std::string& scope,
                            const ConSvrSync& sync, const ConSvrPump& pump, SyncMlServer::Progress progress,
                            SyncMlResult* partial) {
    if (partial) *partial = {};
    const bool separate = sync.options.separateStores;
    std::vector<SyncMlStore> stores;
    for (const auto& store : sync.stores)
        if (std::any_of(sync.tasks.begin(), sync.tasks.end(), [&](const auto& t) { return t.enabled && t.database == store.name; }))
            stores.push_back(store);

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
    } listener{network.SyncServer()};
    listener.Get()->Close();

    // Swapped for one that can't stop while the phone is told to give up.
    bool stopped = false;
    std::function<void()> step = [&] {
        stopped = true;
        pump.step();
        stopped = false;
    };
    // The phone may still be ending a sync that was stopped. It has to find the port closed, or it goes on trying.
    std::optional<frondNet::mRouterFiles::Session> link;
    std::optional<ConSvr> service;
    for (int i = 0;; ++i) {
        try {
            link.emplace(network, network.Sync(), "sync", [&] { step(); }, std::chrono::seconds(60), pump.clock);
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
        for (int j = 0; j < stepsPerSecond; ++j) pump.step();
    }
    auto& phone = *service;
    listener.Get()->Listen(port);
    const auto id = phone.Prepare(sync.name, std::string("http://") + frondNet::mRouterHostText + ":" + std::to_string(port) + "/sync",
                                  sync.tasks, sync.replace);

    SyncMlServer server(profile, key, scope, stores, std::move(progress));
    server.separateStores = server.ownSessions = separate;
    server.allowProfileDeletes = sync.options.allowProfileDeletes;
    server.choices = sync.options.choices;
    const auto finished = [&] {
        return std::all_of(stores.begin(), stores.end(), [&](const auto& store) {
            return server.Finished(store.name) || server.Result().left.count(store.name);
        });
    };
    SyncMlHttp http;
    try {
        phone.Start(id, sync.name);
        std::string out;
        size_t written = 0;
        int idle = 0, quiet = 0;
        bool writing = false;  // it finishes its writes once they start
        unsigned connection = listener.Get()->Connections();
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
                for (auto event = http.Next(body); event != SyncMlHttp::Event::none; event = http.Next(body)) {
                    if (event == SyncMlHttp::Event::expectContinue) {
                        out += SyncMlHttp::Continue();
                        continue;
                    }
                    if (sync.trace) sync.trace(body);
                    if (sync.learn) LearnFromSyncMl(body, stores, *sync.learn);
                    out += SyncMlHttp::Reply(server.Handle(body));
                    if (!writing && server.Writing()) {
                        // The last chance to stop, with no byte of the changes sent yet.
                        step();
                        writing = true;
                        step = pump.run;
                    }
                }
            while (written < out.size()) {
                const auto count = std::min(out.size() - written, MRouterStream::segmentBytes);
                if (!stream->Write(reinterpret_cast<const uint8_t*>(out.data()) + written, count)) break;
                written += count;
                active = true;
            }
            if (written && written == out.size()) {
                server.ReplySent();
                out.clear();
                written = 0;
            }
            step();
            idle = active ? 0 : idle + 1;
            if (idle && idle % (2 * stepsPerSecond) == 0) {
                // The phone keeps its anchors after the last reply, so its sync has to end by itself.
                quiet = phone.Busy() ? 0 : quiet + 1;
                if (quiet && finished()) break;
                if (quiet >= 3) {
                    if (!separate || server.Writing()) throw std::runtime_error("The phone ended the sync early. Look at its Remote sync settings.");
                    server.LeaveRest("The phone ended the sync without it.");
                    break;
                }
            }
            if (idle > idleSeconds * stepsPerSecond) {
                if (finished()) break;
                throw std::runtime_error("The phone stopped answering.");
            }
        }
    } catch (...) {
        // Everything is saved here by then, and the phone was only ending its sync.
        if (!separate || !finished()) {
            step = [&, left = sync.stopSeconds * stepsPerSecond]() mutable {
                if (sync.stopSeconds && left-- <= 0) throw std::runtime_error("The phone didn't end its sync.");
                pump.run();
            };
            try {
                phone.Stop(id, sync.name);
            } catch (const std::exception&) {
            }
            server.Stop();
            if (partial) {
                *partial = server.Result();
                std::vector<SyncMlStore> looked;
                for (const auto& store : stores)
                    if (server.Finished(store.name) || partial->left.count(store.name)) looked.push_back(store);
                if (separate && !looked.empty()) SyncMlServer::AddLeftOut(profile, key, scope, looked, sync.options.choices, *partial);
            }
            throw;
        }
    }
    if (separate && server.Result().left.size() == stores.size()) {
        if (partial) *partial = server.Result();
        throw SyncMlRefusal("The phone didn't sync any of the stores.");
    }
    auto result = server.Result();
    if (separate) SyncMlServer::AddLeftOut(profile, key, scope, stores, sync.options.choices, result);
    return result;
}

}  // namespace frondSync
