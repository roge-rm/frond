#include "MRouterPhone.h"

#include <algorithm>

#include "modem/MRouterCable.h"
#include "net/MRouterFileSession.h"

namespace frondSync {
namespace {

using frondNet::MRouterNetwork;
constexpr uint64_t millisecond = 1000000;
constexpr uint64_t slice = 5 * millisecond;
constexpr unsigned openMs = 5000, closeMs = 2000;
// A link that takes no bytes for this long has lost its phone.
constexpr uint64_t sendLimit = 10000 * millisecond;
// The server's end of PPP is a second. This leaves time for its last bytes.
constexpr uint64_t hangUpLimit = 2000 * millisecond;
constexpr size_t maxStores = 64;
// After a failure the phone is told to give up, and has this long to answer.
constexpr int stopSeconds = 5;

bool Same(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
        return (x >= 'A' && x <= 'Z' ? x + 32 : x) == (y >= 'A' && y <= 'Z' ? y + 32 : y);
    });
}

bool Has(const std::vector<PhoneFormat>& formats, const SyncMlStore& store) {
    return std::any_of(formats.begin(), formats.end(),
                       [&](const PhoneFormat& f) { return Same(f.type, store.type) && f.version == store.version; });
}

const PhoneStore* Find(const PhoneIdentity& phone, const std::string& name) {
    for (const auto& s : phone.can.storeList)
        if (s.asked == name) return &s;
    return nullptr;
}

// Whether a service was registered with this port, as in CONTPRO:3002.
bool Announced(const PhoneIdentity& phone, uint16_t port) {
    const auto end = ":" + std::to_string(port);
    return std::any_of(phone.services.begin(), phone.services.end(), [&](const std::string& s) {
        return s.size() > end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
    });
}

}  // namespace

MRouterClient::MRouterClient(MRouterLink& link) : link(link), cable(std::make_unique<frondModem::MRouterCable>(network)) {}
MRouterClient::~MRouterClient() { Close(); }

bool MRouterClient::Connect(unsigned timeoutMs, const std::function<void()>& step) {
    if (!open) {
        CheckLink(link.Open(openMs));
        open = true;
        taken = link.Now();
    }
    for (const auto end = link.Now() + timeoutMs * millisecond; !network.Registered();) {
        if (network.Unknown()) return false;
        if (link.Now() >= end)
            throw ObexLinkError(ObexLink::Status::timeout, cable->PppStarted() ?
                "The phone started to connect and didn't finish." : "The phone isn't answering. Turn on its PC connect mode.");
        if (step) step();
        Pump();
    }
    return true;
}

bool MRouterClient::Connected() const { return open && !failed && network.Registered(); }

void MRouterClient::Serve(unsigned ms) {
    for (const auto end = link.Now() + ms * millisecond; Connected() && link.Now() < end;) Pump();
}

void MRouterClient::Pump() {
    if (!open || failed) throw ObexLinkError(ObexLink::Status::disconnected, "The phone link has to be opened again.");
    failed = true;  // until all of it went well, as the link may throw
    const auto start = link.Now();
    // The count is for a link that returns at once with nothing, on a clock that doesn't move by itself.
    for (unsigned i = 0; i < 4096; ++i) {
        uint8_t bytes[1024];
        if (waiting.empty()) {
            waiting.assign(bytes, bytes + cable->Send(bytes, sizeof(bytes), link.Now()));
            if (!waiting.empty()) taken = link.Now();
        }
        if (!waiting.empty()) {
            const auto sent = link.Send(waiting.data(), waiting.size(), 1);
            if (sent.status != ObexLink::Status::timeout) CheckLink(sent);
            if (sent.size > waiting.size()) CheckLink({ObexLink::Status::failed, 0, {}});
            waiting.erase(waiting.begin(), waiting.begin() + std::ptrdiff_t(sent.size));
            if (sent.size) taken = link.Now();
            else if (link.Now() - taken >= sendLimit) CheckLink({ObexLink::Status::timeout, 0, {}});
        }
        const auto past = link.Now() - start;
        if (past >= slice) break;
        // With more to send, only takes what has come.
        const auto got = link.Receive(bytes, sizeof(bytes), waiting.empty() ? unsigned((slice - past + millisecond - 1) / millisecond) : 1);
        if (got.size > sizeof(bytes)) CheckLink({ObexLink::Status::failed, 0, {}});
        for (size_t at = 0; at < got.size; ++at) cable->Receive(bytes[at], link.Now());
        if (got.status != ObexLink::Status::timeout) CheckLink(got);
    }
    failed = false;
}

void MRouterClient::Close() noexcept {
    if (!open) return;
    try {
        if (!failed && cable->PppStarted()) {
            // The phone's services see their connections end first.
            for (const auto& stream : {network.Files(), network.Backup(), network.Sync(), network.SyncServer()})
                if (const auto s = stream.lock()) s->Close();
            for (int i = 0; i < 4; ++i) Pump();
            cable->HangUp(link.Now());
            for (const auto end = link.Now() + hangUpLimit; cable->PppStarted() && link.Now() < end;) Pump();
        }
    } catch (...) {
    }
    cable->Close();
    waiting.clear();
    open = failed = false;
    try {
        link.Close(closeMs);
    } catch (...) {
    }
}

void IdentifyMRouter(MRouterClient& client, PhoneIdentity& phone) {
    if (!client.Connected()) return;
    for (const auto& field : client.Network().Fields()) {
        if (field.type == MRouterNetwork::makerField && !field.text.empty()) phone.maker = field.text;
        if (field.type == MRouterNetwork::serviceField && !field.text.empty() &&
            std::find(phone.services.begin(), phone.services.end(), field.text) == phone.services.end())
            phone.services.push_back(field.text);
    }
    if (Announced(phone, MRouterNetwork::filesPort)) phone.can.files = Known::yes;

    // The phone doesn't register its sync service, so only a connection tells.
    const auto stream = client.Network().Sync();
    try {
        frondNet::mRouterFiles::Session link(client.Network(), stream, "sync", [&] { client.Pump(); }, std::chrono::seconds(12),
                                             [&] { return client.Now(); });
        ConSvr service(link);
        phone.can.sync = Known::yes;
        const auto adapters = service.Adapters();
        phone.can.stores = Known::yes;
        for (const auto& wanted : PSeriesSyncStores()) {
            const auto adapter = std::find_if(adapters.begin(), adapters.end(),
                                              [&](const auto& a) { return a.id == PSeriesTask(wanted.name).adapter; });
            auto& list = phone.can.storeList;
            auto at = std::find_if(list.begin(), list.end(), [&](const auto& s) { return s.asked == wanted.name; });
            if (at == list.end()) {
                at = list.emplace(list.end());
                at->asked = wanted.name;
            }
            at->present = adapter == adapters.end() ? Known::no : Known::yes;
            if (adapter != adapters.end() && at->name.empty()) at->name = adapter->name;
        }
        for (const auto& a : adapters) {
            auto& list = phone.can.storeList;
            if (list.size() >= maxStores) break;
            const bool known = a.id == ConSvr::contactsAdapter || a.id == ConSvr::calendarAdapter ||
                               std::any_of(list.begin(), list.end(), [&](const auto& s) { return s.asked.empty() && s.name == a.name; });
            if (known) continue;
            list.emplace_back();
            list.back().name = a.name;
            list.back().present = Known::yes;
        }
    } catch (const std::exception&) {
        if (!client.Connected()) throw;
        // Nobody listens there. Any other trouble says nothing.
        const auto s = stream.lock();
        if (s && s->Refused() && phone.can.sync == Known::unknown) phone.can.sync = Known::no;
    }
}

PhoneStores ChooseMRouterStores(const PhoneIdentity& phone, bool allowWrites) {
    PhoneStores out;
    for (const auto& store : PSeriesSyncStores()) {
        const auto* s = Find(phone, store.name);
        const char* why = !s || s->present == Known::unknown                 ? "The phone didn't say whether it has it."
                          : s->present == Known::no                          ? "The phone doesn't have it."
                          : s->fromPhone == Known::no                        ? "The phone doesn't send it."
                          : s->formats == Known::yes && !Has(s->sends, store) ? "It has no format Frond reads."
                                                                             : nullptr;
        if (why) {
            out.left[store.name] = why;
            continue;
        }
        out.use.push_back(store);
        out.use.back().receiveOnly = !allowWrites || s->formats != Known::yes || s->toPhone != Known::yes || !Has(s->receives, store);
    }
    for (const auto& s : phone.can.storeList)
        if (s.asked.empty() && !s.name.empty()) out.left[s.name] = "Frond can't sync it.";
    return out;
}

SyncMlResult SyncMRouterPhone(MRouterClient& client, SyncProfile& profile, const std::string& key, const std::string& scope,
                              const MRouterSync& sync, SyncMlServer::Progress progress, SyncMlResult* partial) {
    if (partial) *partial = {};
    if (sync.name.empty() || sync.name.size() > 20 || sync.name.front() == ' ' || sync.name.back() == ' ' ||
        sync.name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ") != std::string::npos)
        throw SyncMlRefusal("The name for the phone's sync settings has to be up to 20 letters, digits and spaces.");
    if (!sync.phone) throw std::logic_error("The sync has no phone.");
    ConSvrSync job;
    job.name = sync.name;
    job.replace = false;
    job.stores = sync.stores;
    job.options = sync.options;
    job.options.separateStores = true;
    job.learn = sync.phone;
    job.trace = sync.trace;
    job.stopSeconds = stopSeconds;
    bool any = false;
    for (const auto& store : PSeriesSyncStores()) {
        const auto* s = Find(*sync.phone, store.name);
        if (!s || s->present != Known::yes) continue;
        // One for every store the phone has, as its note of earlier syncs goes with the settings.
        auto task = PSeriesTask(store.name);
        task.enabled = std::any_of(sync.stores.begin(), sync.stores.end(), [&](const auto& u) { return u.name == store.name; }) &&
                       SyncMlServer::Wanted(profile, key, store);
        any |= task.enabled;
        job.tasks.push_back(std::move(task));
    }
    if (!any) return {};
    ConSvrPump pump;
    pump.run = [&] { client.Pump(); };
    pump.step = [&] {
        if (sync.step) sync.step();
        client.Pump();
    };
    pump.clock = [&] { return client.Now(); };
    return SyncOverConSvr(client.Network(), profile, key, scope, job, pump, std::move(progress), partial);
}

}  // namespace frondSync
