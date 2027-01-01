#include "SyncManager.h"

#include "Dlp.h"
#include "HotSync.h"
#include "Link.h"
#include "SyncStore.h"
#include "vendor/arduinojson/ArduinoJson.h"

namespace frondSync {

const char* TransportName(Transport transport) {
    switch (transport) {
        case Transport::usb:
            return "usb";
        case Transport::modem:
            return "modem";
        case Transport::network:
            return "network";
        case Transport::infrared:
            return "infrared";
        default:
            return "serial";
    }
}

std::string SyncStatus::Describe() const {
    switch (state) {
        case State::off:
            return "off";
        case State::waiting:
            return "waiting " + transport + (message.empty() ? "" : "; last: " + message);
        case State::syncing: {
            std::string text = "syncing " + transport + " " + stage;
            if (total) text += " " + std::to_string(done) + "/" + std::to_string(total);
            if (!item.empty()) text += " " + item;
            return text;
        }
        case State::done:
            return "done " + transport + ": " + message;
        default:
            return "failed " + transport + ": " + message;
    }
}

SyncManager& SyncManager::Get() {
    static SyncManager manager;
    return manager;
}

void SyncManager::Configure(const SyncOptions& value) {
    std::lock_guard lock(mutex);
    options = value;
    frontend = std::this_thread::get_id();
    if (!options.askMatches) match = {};
    network = value.network;
}

void SyncManager::SetNetworkEnabled(bool enabled) {
    std::lock_guard lock(mutex);
    options.network = enabled;
    network = enabled;
}

bool ConfiguredHotSyncUsesNetwork(const SyncOptions& options) {
    if (options.machineKey.empty()) return false;
    SyncLibrary library;
    std::string error;
    if (!library.Open(options.root.empty() ? DefaultSyncRoot() : options.root, error)) return false;
    const auto key = MachineDeviceKey(options.machineKey);
    const auto assigned = library.FindAssignment(key);
    const auto selected = !options.profile.empty() ? library.FindProfile(options.profile)
                                                    : assigned ? library.FindProfile(assigned->profileId) : std::nullopt;
    SyncProfile profile;
    return selected && profile.Open(library.ProfilePath(*selected), error) && profile.HotSyncUsesNetwork(key);
}

SyncOptions SyncManager::Options() const {
    std::lock_guard lock(mutex);
    return options;
}

std::string SyncManager::Root() const {
    std::lock_guard lock(mutex);
    return options.root.empty() ? DefaultSyncRoot() : options.root;
}

SyncStatus SyncManager::Status() const {
    std::lock_guard lock(mutex);
    return status;
}

void SyncManager::SetListener(std::function<void(const std::string&)> value) {
    std::lock_guard lock(mutex);
    listener = std::move(value);
}

void SyncManager::Update(const std::function<void(SyncStatus&)>& change) {
    std::function<void(const std::string&)> tell;
    std::string line;
    {
        std::lock_guard lock(mutex);
        const auto before = status.Describe();
        change(status);
        if (status.state != SyncStatus::State::syncing) match = {};
        status.time = NowSeconds();
        line = status.Describe();
        if (line != before) tell = listener;
    }
    if (tell) tell(line);
}

std::optional<bool> SyncManager::AskPartnership(const std::function<bool()>& ended) {
    {
        std::lock_guard lock(questionMutex);
        questionOpen = true;
        answer.reset();
    }
    Update([](SyncStatus& value) {
        value.stage = "partnership-question";
        value.done = value.total = 0;
        value.item.clear();
    });
    std::unique_lock lock(questionMutex);
    while (!answer && !ended()) questionChanged.wait_for(lock, std::chrono::milliseconds(100));
    const auto result = answer;
    questionOpen = false;
    answer.reset();
    return result;
}

bool SyncManager::AnswerPartnership(bool setUp) {
    std::lock_guard lock(questionMutex);
    if (!questionOpen || answer) return false;
    answer = setUp;
    questionChanged.notify_all();
    return true;
}

namespace {
const std::map<std::string, SyncDecision> choices{{"computer", SyncDecision::computer}, {"handheld", SyncDecision::handheld},
                                                   {"both", SyncDecision::both}, {"defer", SyncDecision::defer}};

std::string Comparison(const SyncChange& c, const std::string& id) {
    ArduinoJson::DynamicJsonDocument json(448 * 1024);
    json["id"] = id;
    json["kind"] = PimKindName(c.kind);
    auto allowed = json.createNestedArray("allowed");
    for (const auto& [name, d] : choices)
        if (c.Allows(d)) allowed.add(name);
    const auto add = [&](const char* side, const PimRecord& r) {
        auto values = json.createNestedObject(side);
        if (r.secret) {
            values["private"] = "Private";
            return;
        }
        const auto& other = &r == &*c.computer ? *c.device : *c.computer;
        const auto binary = [&](const auto& values, const auto& key, const auto& value) {
            auto label = std::to_string(value.size()) + " bytes";
            const auto found = values.find(key);
            if (found != values.end() && found->second != value)
                label += &r == &*c.computer ? " (computer version)" : " (handheld version)";
            return label;
        };
        if (!r.category.empty()) values["category"] = r.category;
        for (const auto& [key, value] : r.fields) {
            if (key == "airsyncPicture" || key == "airsyncRtf") {
                if (!value.empty()) values[key] = binary(other.fields, key, value);
            } else values[key] = value;
        }
        for (const auto& [key, value] : r.extras) values["extra." + key] = binary(other.extras, key, value);
    };
    add("computer", *c.computer);
    add("device", *c.device);
    std::string text;
    if (!json.overflowed() && ArduinoJson::measureJson(json) < 440000) ArduinoJson::serializeJson(json, text);
    return text;
}
}  // namespace

std::optional<SyncDecision> SyncManager::DecideMatch(const SyncChange& c) {
    using namespace std::chrono;
    std::unique_lock lock(mutex);
    if (!options.askMatches || !c.possibleMatch || !c.computer || !c.device) return SyncDecision::defer;
    if (match.id.empty()) {
        match.id = std::to_string(++nextMatch);
        match.change = c.id;
        match.json = Comparison(c, match.id);
        match.until = steady_clock::now() + minutes(2);
    }
    if (match.change != c.id) return SyncDecision::defer;
    const auto poll = frontend == std::this_thread::get_id() ? options.pollMatches : nullptr;
    const auto id = match.id;
    lock.unlock();
    const bool connected = !poll || poll();
    lock.lock();
    if (match.id != id) return SyncDecision::defer;
    if (match.answer || !connected || match.json.empty() || steady_clock::now() >= match.until) {
        const auto result = match.answer.value_or(SyncDecision::defer);
        match = {};
        return result;
    }
    lock.unlock();
    std::this_thread::sleep_for(milliseconds(30));
    return std::nullopt;
}

std::string SyncManager::MatchQuestion(std::string* id) const {
    std::lock_guard lock(mutex);
    if (id) *id = match.id;
    return match.json;
}

bool SyncManager::AnswerMatch(const std::string& id, const std::string& choice) {
    std::lock_guard lock(mutex);
    const auto found = choices.find(choice);
    if (id.empty() || id != match.id || match.answer || found == choices.end()) return false;
    match.answer = found->second;
    return true;
}

void SyncManager::EndpointOpened(Transport transport) {
    {
        std::lock_guard lock(mutex);
        ++endpoints;
    }
    Update([&](SyncStatus& s) {
        if (s.state == SyncStatus::State::off) s.state = SyncStatus::State::waiting, s.transport = TransportName(transport);
    });
}

void SyncManager::EndpointClosed(Transport transport) {
    bool last;
    {
        std::lock_guard lock(mutex);
        last = --endpoints <= 0;
        if (endpoints < 0) endpoints = 0;
    }
    if (last)
        Update([&](SyncStatus& s) {
            if (s.state == SyncStatus::State::syncing) return;
            if (transport == Transport::network &&
                (s.state == SyncStatus::State::done || s.state == SyncStatus::State::failed))
                return;
            s.state = SyncStatus::State::off;
        });
}

void SyncManager::Serve(SyncStream& stream, Transport transport, const std::atomic<bool>& stop, SerialRate* rate) {
    while (!stop) {
        std::string error;
        auto link = AcceptHandheld(stream, transport, stop, error, rate);
        if (!link) {
            if (stop || error == "closed") return;
            if (!error.empty())
                Update([&](SyncStatus& s) {
                    if (s.state == SyncStatus::State::syncing) return;
                    s.state = SyncStatus::State::failed, s.transport = TransportName(transport), s.message = error, ++s.syncs;
                });
            if (transport == Transport::network) return;
            continue;
        }
        std::unique_lock sessionLock(sessionMutex, std::try_to_lock);
        if (!sessionLock) {
            DlpClient(*link).EndOfSync(dlpTermOther);
            link->Finish();
            if (transport == Transport::network) return;
            continue;
        }
        Update([&](SyncStatus& s) {
            s.state = SyncStatus::State::syncing, s.transport = TransportName(transport), s.stage = "connecting";
            s.done = s.total = 0, s.item.clear(), s.message.clear();
        });
        const auto result = RunHotSync(*link, Options(), Root(), transport, *this, &stop);
        Update([&](SyncStatus& s) {
            s.state = result.ok ? SyncStatus::State::done : SyncStatus::State::failed;
            s.message = result.message, s.stage.clear(), s.item.clear(), s.done = s.total = 0;
            ++s.syncs;
        });
        link->Finish();
        if (transport == Transport::network) return;
    }
}

void SyncEndpoint::Start(Transport value) {
    Stop();
    transport = value;
    pipe = std::make_shared<SyncPipe>();
    end = std::make_unique<SyncPipe::End>(pipe);
    stop = false;
    finished = false;
    SyncManager::Get().EndpointOpened(transport);
    thread = std::thread([this] {
        auto& manager = SyncManager::Get();
        try {
            manager.Serve(*end, transport, stop);
        } catch (const std::exception& error) {
            manager.Update([&](SyncStatus& status) {
                status.state = SyncStatus::State::failed;
                status.transport = TransportName(transport);
                status.message = error.what();
                ++status.syncs;
            });
        }
        finished = true;
    });
}

void SyncEndpoint::Stop() {
    if (!pipe) return;
    stop = true;
    end->Abort();
    if (thread.joinable()) thread.join();
    SyncManager::Get().EndpointClosed(transport);
    end.reset();
    pipe.reset();
}

}  // namespace frondSync
