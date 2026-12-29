#include "ActiveSync.h"
#include "ActiveSyncFiles.h"
#include "ActiveSyncPartnership.h"
#include "ActiveSyncWire.h"
#include "PocketOutlookSync.h"
#include "Rra.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <random>
#include <stdexcept>

#include "../Wipe.h"
#include "../device/WindowsMobileDevice.h"
#include "SyncStore.h"
#include "SynceRapi.h"

namespace frondSync {

// The RAPI client's end of its connection, not in a header: the sync engine test declares it too.
FrondRapiStream RapiByteStream(SyncStream& rapi) {
    return {
        &rapi,
        // A large reply can take a slow link a long time, so each read that gets something restarts the wait.
        [](void* self, void* data, size_t size, int timeoutMs) {
            auto* out = static_cast<uint8_t*>(data);
            while (size) {
                const auto count = static_cast<SyncStream*>(self)->Read(out, size, timeoutMs);
                if (count <= 0) return false;
                out += count;
                size -= size_t(count);
            }
            return true;
        },
        [](void* self, const void* data, size_t size) {
            return static_cast<SyncStream*>(self)->Write(static_cast<const uint8_t*>(data), size);
        },
        [](void* self) { static_cast<SyncStream*>(self)->Abort(); },
    };
}

namespace {
constexpr size_t longestPassword = ActiveSyncPassword::longest;
constexpr size_t longestWm5Password = ActiveSyncPassword::longestWm5;

bool Read(SyncStream& stream, void* data, size_t size, int timeoutMs) {
    const auto end = stream.Now() + std::chrono::milliseconds(timeoutMs);
    auto* out = static_cast<uint8_t*>(data);
    while (size) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(end - stream.Now()).count();
        if (remaining <= 0) return false;
        const auto count = stream.Read(out, size, int(remaining));
        if (count <= 0) return false;
        out += count;
        size -= size_t(count);
    }
    return true;
}

uint32_t Get32(const uint8_t* data) {
    return uint32_t(data[0]) | uint32_t(data[1]) << 8 | uint32_t(data[2]) << 16 | uint32_t(data[3]) << 24;
}
uint32_t Read32(SyncStream& stream, const char* error, int timeoutMs = 15000) {
    uint8_t bytes[4];
    if (!Read(stream, bytes, sizeof(bytes), timeoutMs)) throw std::runtime_error(error);
    return Get32(bytes);
}
void Send(SyncStream& stream, std::initializer_list<uint32_t> values) {
    Bytes bytes;
    for (const auto value : values)
        for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(uint8_t(value >> shift));
    if (!stream.Write(bytes.data(), bytes.size())) throw std::runtime_error("ActiveSync connection closed.");
}

using DeviceInfo = ActiveSyncInfo;
using Unlocker = ActiveSyncUnlocker;

// Sets rapiExpected right before it asks for the RAPI connection.
DeviceInfo Connect(SyncStream& control, SyncStream& rapi, std::atomic<bool>& rapiExpected, const Unlocker& unlock) {
    // SynCE dccm RNDIS handshake. The information record sent by WM5 follows
    // the command 4 and size. Read the current partnership without changing it.
    uint32_t command = Read32(control, "Windows Mobile did not open its ActiveSync connection.", 90000);
    for (unsigned attempt = 0; command != 4 && attempt < 8; ++attempt) {
        if (command == 0) Send(control, {3});
        else if (command == 6) Send(control, {7, 8, 4, 5});
        else throw std::runtime_error("Unexpected ActiveSync control message.");
        command = Read32(control, "Windows Mobile did not send its ActiveSync information.");
    }
    if (command != 4) throw std::runtime_error("Incomplete ActiveSync handshake.");
    const uint32_t size = Read32(control, "Missing ActiveSync device information.");
    if (size < 70 || size > 4096) throw std::runtime_error("Invalid ActiveSync device information.");
    Bytes data(size);
    if (!Read(control, data.data(), data.size(), 15000)) throw std::runtime_error("Incomplete ActiveSync device information.");
    const size_t nameLength = Get32(data.data() + 24);
    if (nameLength > 31) throw std::runtime_error("Invalid ActiveSync device name.");
    size_t pos = 28 + 2 * (nameLength + 1);
    if (pos > size || size - pos < 20) throw std::runtime_error("Invalid ActiveSync device information.");
    DeviceInfo info;
    for (size_t i = 0; i < 16; ++i) {
        constexpr char digits[] = "0123456789abcdef";
        info.guid.push_back(digits[data[i] >> 4]);
        info.guid.push_back(digits[data[i] & 15]);
    }
    for (size_t i = 0; i < nameLength; ++i)
        info.name.push_back(uint16_t(data[28 + i * 2] | data[29 + i * 2] << 8));
    info.name.push_back(0);
    info.partner = Get32(data.data() + pos + 12);
    pos += 20;
    for (unsigned i = 0; i < 2; ++i) {
        if (size - pos < 4) throw std::runtime_error("Missing ActiveSync platform information.");
        const size_t length = Get32(data.data() + pos);
        if (length > 255 || size - pos - 4 < length) throw std::runtime_error("Invalid ActiveSync platform information.");
        if (i)
            for (size_t at = pos + 4; at < pos + 4 + length && data[at]; ++at) info.model.push_back(data[at]);
        pos += 4 + length;
    }
    info.model.push_back(0);
    if (size - pos < 9) throw std::runtime_error("Missing ActiveSync components.");
    ++pos;
    const uint32_t count = Get32(data.data() + pos);
    if (count > 6 || size - pos < 8 + count * 8) throw std::runtime_error("Invalid ActiveSync components.");
    if (const auto state = Get32(data.data() + pos + 4 + count * 8)) {
        unlock(info, Get32(data.data() + 16), Get32(data.data() + 20), state);
    }

    constexpr uint32_t requestId = 1;
    rapiExpected = true;
    Send(control, {5, 4, requestId});
    if (Read32(rapi, "Windows Mobile did not open its RAPI connection.") != requestId)
        throw std::runtime_error("Unexpected ActiveSync RAPI connection.");
    return info;
}

// The information record a handheld before Windows Mobile 5 sends: numbers, then the offsets of its name,
// platform and model, each text zero-terminated inside the record. The guid isn't in it.
// One with a password sends the key for it first, which goes to key. Without key that's an error.
DeviceInfo ConnectLegacy(SyncStream& control, std::optional<uint8_t>* key = nullptr) {
    uint32_t size = Read32(control, "Windows Mobile did not open its ActiveSync connection.", 90000);
    const auto skipEmpty = [&] {
        for (unsigned empty = 0; !size && empty < 8; ++empty)
            size = Read32(control, "Windows Mobile did not send its ActiveSync information.");
    };
    skipEmpty();
    // A bigger number can't be a size. Its low byte is the key.
    if (size >= 512) {
        if (!key) throw std::runtime_error("Turn off the password on the handheld, then connect again.");
        *key = uint8_t(size);
        size = Read32(control, "Windows Mobile did not send its ActiveSync information.");
        skipEmpty();
        if (size >= 512) throw std::runtime_error("Invalid ActiveSync device information.");
    }
    constexpr size_t numbers = 36;
    if (size < numbers + 2) throw std::runtime_error("Invalid ActiveSync device information.");
    Bytes data(size);
    if (!Read(control, data.data(), data.size(), 15000)) throw std::runtime_error("Incomplete ActiveSync device information.");
    const auto text = [&](size_t field) {
        std::vector<uint16_t> out;
        for (size_t at = Get32(data.data() + field); at >= numbers && at <= size - 2; at += 2) {
            out.push_back(uint16_t(data[at] | data[at + 1] << 8));
            if (!out.back()) return out;
        }
        throw std::runtime_error("Invalid ActiveSync device information.");
    };
    DeviceInfo info;
    info.name = text(24);
    text(28);
    info.model = text(32);
    info.partner = Get32(data.data() + 16);
    if (!info.partner) info.partner = Get32(data.data() + 20);
    return info;
}

// The number a handheld before Windows Mobile 5 is known by, in hexadecimal.
std::string ReadNetworkGuid(FrondRapi* client) {
    const std::u16string folder = u"Software\\Microsoft\\Windows CE Services\\Partners", name = u"NetworkGUID";
    const auto wide = [](const std::u16string& text) { return reinterpret_cast<const uint16_t*>(text.c_str()); };
    uint32_t key = 0, type = 0;
    std::array<uint8_t, 16> guid{};
    uint32_t size = guid.size(), status = FrondRapiRegOpenKey(client, 0x80000002, wide(folder), &key);
    if (!status) {
        status = FrondRapiRegQueryValue(client, key, wide(name), &type, guid.data(), &size);
        FrondRapiRegCloseKey(client, key);
    }
    if (!FrondRapiConnected(client)) throw std::runtime_error("Windows Mobile disconnected.");
    constexpr uint32_t binary = 3;
    if (status || type != binary || size != guid.size() ||
        std::all_of(guid.begin(), guid.end(), [](uint8_t byte) { return !byte; }))
        throw std::runtime_error("The handheld has no ID to tell it apart by (NetworkGUID).");
    std::string out;
    for (const auto byte : guid) {
        constexpr char digits[] = "0123456789abcdef";
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 15]);
    }
    return out;
}

// Asks a handheld before Windows Mobile 5 whether it's still there, on its own thread so it goes on during a
// long RAPI call or while a person is asked something. Reads the control connection until Stop.
class Pings {
   public:
    using Lost = std::function<void(const std::string&)>;
    // lost runs on the thread, at most once, when the handheld closes the connection or stops answering.
    Pings(SyncStream& control, const ActiveSyncSession::Waits& waits, Lost lost)
        : control(control), waits(waits), lost(std::move(lost)), thread(&Pings::Run, this) {}
    ~Pings() { Stop(); }
    // Waits a moment for the last answer, so the connection closes with nothing on its way.
    void Stop() {
        stopping = true;
        if (thread.joinable()) thread.join();
    }

   private:
    static constexpr uint32_t ping = 0x12345678;

    void Run() {
        const auto why = Serve();
        if (!stopping && !why.empty()) lost(why);
    }
    std::string Serve() {
        using Clock = std::chrono::steady_clock;
        auto next = control.Now() + waits.ping, asked = control.Now();
        std::optional<Clock::time_point> stopBy;
        bool waiting = false;
        uint8_t bytes[4];
        size_t have = 0, skip = 0;
        for (;;) {
            const auto now = control.Now();
            if (stopping) {
                if (!stopBy) stopBy = Clock::now() + std::chrono::milliseconds(300);
                if (!waiting || Clock::now() >= *stopBy) return {};
            } else if (now >= next) {
                const uint8_t question[]{uint8_t(ping), uint8_t(ping >> 8), uint8_t(ping >> 16), uint8_t(ping >> 24)};
                if (!control.Write(question, sizeof(question))) return "Windows Mobile disconnected.";
                if (!waiting) asked = now;
                waiting = true;
                next = now + waits.ping;
            }
            if (waiting && now - asked > waits.answer) return "Windows Mobile stopped answering.";
            uint8_t rest[256];
            const long count = skip ? control.Read(rest, std::min(skip, sizeof(rest)), 50)
                                    : control.Read(bytes + have, sizeof(bytes) - have, 50);
            if (count < 0) return "Windows Mobile disconnected.";
            if (skip) {
                skip -= size_t(count);
                continue;
            }
            have += size_t(count);
            if (have < sizeof(bytes)) continue;
            have = 0;
            const auto value = Get32(bytes);
            if (value == ping) waiting = false;
            else if (value < 512) skip = value;  // an empty packet, or its information again
            else return "Unexpected ActiveSync control message.";
        }
    }

    SyncStream& control;
    const ActiveSyncSession::Waits waits;
    const Lost lost;
    std::atomic<bool> stopping{false};
    std::thread thread;
};

std::unique_ptr<FrondRapi, decltype(&FrondRapiClose)> OpenRapi(SyncStream& rapi, bool legacy = false) {
    const auto stream = RapiByteStream(rapi);
    std::unique_ptr<FrondRapi, decltype(&FrondRapiClose)> client(
        legacy ? FrondRapiOpenLegacy(stream) : FrondRapiOpen(stream), FrondRapiClose);
    if (!client || !FrondRapiReady(client.get())) throw std::runtime_error("Windows Mobile did not answer RAPI.");
    return client;
}

std::vector<uint16_t> WideAscii(const std::string& ascii) {
    std::vector<uint16_t> out(ascii.begin(), ascii.end());
    out.push_back(0);
    return out;
}

std::string Utf8(const uint16_t* text) {
    std::string out;
    while (*text) {
        uint32_t c = *text++;
        if (c >= 0xd800 && c <= 0xdbff && *text >= 0xdc00 && *text <= 0xdfff)
            c = 0x10000 + ((c - 0xd800) << 10) + (*text++ - 0xdc00);
        else if (c >= 0xd800 && c <= 0xdfff) c = 0xfffd;
        if (c < 0x80) out.push_back(char(c));
        else if (c < 0x800) {
            out.push_back(char(0xc0 | (c >> 6)));
            out.push_back(char(0x80 | (c & 0x3f)));
        } else {
            if (c >= 0x10000) {
                out.push_back(char(0xf0 | (c >> 18)));
                out.push_back(char(0x80 | ((c >> 12) & 0x3f)));
            } else out.push_back(char(0xe0 | (c >> 12)));
            out.push_back(char(0x80 | ((c >> 6) & 0x3f)));
            out.push_back(char(0x80 | (c & 0x3f)));
        }
    }
    return out;
}

// Copies it to the handheld and starts the installer there.
bool StageCab(FrondRapi* client, const Bytes& cab, const InstallItem&, std::string& error) {
    using namespace frondDevice;
    std::optional<Progress> last;
    JobControl control;
    control.progress = [&](const Progress& now) { last = now; };
    // The queue takes a CAB by what's in it, whatever its name.
    const auto result = BorrowWindowsMobile(client)->Install({"install.cab", cab, {}}, control);
    if (result.ok()) return true;
    const bool uncertain = result.error.code == ErrorCode::uncertain;
    if (uncertain && last && last->stage == Progress::Stage::finishing) {
        error = "The device's answer was lost, so the CAB may be installing.";
        return false;
    }
    if (!last) error = "Couldn't create a CAB file on the device";
    else if (last->stage == Progress::Stage::finishing) error = "Couldn't open the CAB on the device";
    else if (last->done == cab.size()) error = "Couldn't finish writing the CAB on the device";
    else error = "The CAB transfer stopped after " + std::to_string(last->done) + " of " + std::to_string(cab.size()) + " bytes";
    if (result.error.native) error += " (RAPI " + std::to_string(result.error.native) + ")";
    error += ".";
    if (uncertain || result.error.code == ErrorCode::incomplete) error += " A copy may still be in the device's Temp folder.";
    return false;
}
}  // namespace

ActiveSyncInfo ConnectActiveSync(SyncStream& control, SyncStream& rapi, const ActiveSyncUnlocker& unlock) {
    std::atomic<bool> expected{false};
    return Connect(control, rapi, expected, unlock);
}
ActiveSyncInfo ConnectLegacyActiveSync(SyncStream& control, std::optional<uint8_t>& passwordKey) {
    return ConnectLegacy(control, &passwordKey);
}
std::string ReadActiveSyncGuid(FrondRapi* legacy) { return ReadNetworkGuid(legacy); }

ActiveSyncPassword::ActiveSyncPassword(const std::u16string& text, uint8_t key) {
    const size_t count = std::min(text.size(), longest) + 1, length = 2 * count;
    bytes[0] = uint8_t(length);
    bytes[1] = uint8_t(length >> 8);
    for (size_t i = 0; i < count; ++i) {
        const char16_t c = i + 1 < count ? text[i] : u'\0';
        bytes[2 + 2 * i] = uint8_t(c) ^ key;
        bytes[3 + 2 * i] = uint8_t(c >> 8) ^ key;
    }
    size = 2 + length;
}
void ActiveSyncPassword::Clear() { Wipe(bytes.data(), bytes.size()); }

bool ConfiguredActiveSyncUsesSerial() {
    auto& manager = SyncManager::Get();
    const auto options = manager.Options();
    if (options.machineKey.empty()) return false;
    SyncLibrary library;
    std::string error;
    if (!library.Open(manager.Root(), error)) return false;
    const auto key = MachineDeviceKey(options.machineKey);
    const auto assigned = library.FindAssignment(key);
    const auto selected = !options.profile.empty() ? library.FindProfile(options.profile)
                                                    : assigned ? library.FindProfile(assigned->profileId) : std::nullopt;
    SyncProfile profile;
    return selected && profile.Open(library.ProfilePath(*selected), error) && profile.ActiveSyncUsesSerial(key);
}

std::shared_ptr<SyncPipe> ActiveSyncSession::AcceptAirSync() {
    std::lock_guard lock(airMutex);
    if (!air) return nullptr;
    auto pipe = std::make_shared<SyncPipe>();
    airPipes.push_back(pipe);
    AirSyncServer* server = air;
    airThreads.emplace_back([this, server, pipe] {
        SyncPipe::End end(pipe, &clock);
        server->Serve(end);
        pipe->Close();
    });
    return pipe;
}

static std::string PocketOutlookSummary(const AirSyncCounts& counts) {
    auto summary = "Pocket Outlook synced: " + std::to_string(counts.toDevice) + " to the device, " +
                   std::to_string(counts.fromDevice) + " from it, " + std::to_string(counts.deleted) + " deleted";
    if (counts.conflicts) summary += ", " + std::to_string(counts.conflicts) + " conflicts kept as copies";
    return summary;
}

std::string RunDesktopSync(FrondRapi* client, AirSyncServer& server, uint32_t pcId, const std::string& guid,
                           const std::vector<PimKind>& kinds, const ActiveSyncSession::Waits& waits, const DesktopSyncHost& host) {
    std::string failure;
    try {
        // WM5 sends nothing at the end of a sync, but it can be asked whether one is running.
        const auto running = [&] { return ActiveSyncDesktopSyncRunning(client, pcId, guid, kinds); };
        const auto step = std::min<std::chrono::milliseconds>(waits.ask / 8, std::chrono::milliseconds(250));
        for (const auto end = host.now() + waits.begin; running().value_or(false) && host.now() < end;)
            for (const auto next = host.now() + waits.ask; !host.ended() && host.now() < next;)
                host.rest(step);
        if (host.ended()) return "Windows Mobile disconnected during Pocket Outlook sync.";
        StartActiveSyncDesktopSync(client, pcId, guid, kinds);
        // The guest connects about a second after the start and syncs each folder in turn.
        const auto start = host.now();
        std::chrono::steady_clock::time_point asked{}, told{}, fresh = start;
        bool syncing = false, tells = false, heard = false;
        server.SetEmptyEstimateQuiet(waits.silent);
        bool again = false;
        int tries = 0;
        for (;;) {
            host.rest(step);
            if (!heard && server.Requests()) heard = true, fresh = host.now();
            // Often around the start and the first request until it says so once, as a sync with
            // nothing to do is over in a moment. Then less, as this takes much of a serial link.
            if (host.now() - asked > (tells || host.now() - fresh > waits.often ? waits.ask : waits.ask / 8)) {
                const auto now = host.now();
                asked = now;
                if (const auto state = running()) syncing = *state, told = now;
                // Its word is enough, so an empty estimate doesn't need the long wait.
                if (syncing && !tells) server.SetEmptyEstimateQuiet(waits.finish), tells = true;
            }
            const auto idle = server.Idle();
            // Asked since the last request, and the device said nothing is running.
            const bool ended = !syncing && host.now() - told < idle;
            if (host.ended()) {
                failure = "Windows Mobile disconnected during Pocket Outlook sync.";
                break;
            }
            if (failure = server.Failure(); !failure.empty()) break;
            // The device refuses while the sync it gave up is still ending.
            if (idle > waits.ask && server.StartAgain()) again = true;
            if (again && idle > waits.ask * (tries + 1)) {
                again = !RepeatActiveSyncDesktopSync(client, pcId, guid);
                tries = again ? tries + 1 : 0;
            }
            if (!server.Requests() && host.now() - start > waits.begin) {
                failure = "Pocket Outlook didn't start syncing.";
                break;
            }
            const auto waiting = server.Unconfirmed();
            const bool confirmed = !waiting.toDevice && !waiting.deleted;
            if (ended && server.Finished() && idle > (confirmed ? waits.finish : waits.confirm)) break;
            if (server.Requests() && idle > (syncing ? waits.syncing : tells ? waits.stop : waits.silent + waits.stop)) {
                failure = "Pocket Outlook stopped before every folder synced.";
                break;
            }
            if (host.now() - start > std::chrono::hours(2)) {
                failure = "Pocket Outlook sync took too long.";
                break;
            }
        }
    } catch (const std::exception& error) {
        failure = error.what();
    }
    return failure;
}

std::string ActiveSyncSession::SyncPocketOutlook(FrondRapi* client, SyncProfile& profile, const std::string& key,
                                                 const std::string& guid, const std::vector<PimKind>& kinds) {
    AirSyncServer server(profile, key, kinds, &clock);
    struct Close {
        void operator()(FILE* file) const { std::fclose(file); }
    };
    std::unique_ptr<FILE, Close> trace;
    // Qualification runs set FROND_AIRSYNC_TRACE to a file that gets every request and answer.
    if (const char* path = std::getenv("FROND_AIRSYNC_TRACE")) trace.reset(std::fopen(path, "a"));
    server.SetTrace(trace.get());
    std::string zoneSource;
    const auto zone = ReadActiveSyncTimeZone(client, &zoneSource);
    if (!FrondRapiConnected(client)) throw std::runtime_error("Windows Mobile disconnected.");
    server.SetDeviceTimeZone(zone);
    if (trace) std::fprintf(trace.get(), "time zone %s %s\n", zone.empty() ? "unknown" : zone.c_str(), zoneSource.c_str());
    {
        std::lock_guard lock(airMutex);
        air = &server;
    }
    const DesktopSyncHost host{[&] { return clock.Now(); }, [&] { return pipes[1]->Closed(); },
                               [](std::chrono::milliseconds time) { std::this_thread::sleep_for(time); }};
    const auto failure = RunDesktopSync(client, server, profile.PcId(), guid, kinds, waits, host);
    std::vector<std::shared_ptr<SyncPipe>> open;
    std::vector<std::thread> threads;
    {
        std::lock_guard lock(airMutex);
        air = nullptr;
        open.swap(airPipes);
        threads.swap(airThreads);
    }
    server.Stop();
    for (auto& pipe : open) pipe->Close();
    for (auto& thread : threads) thread.join();
    if (!server.LastError().empty()) profile.Log(key, "ActiveSync: Pocket Outlook: " + server.LastError());
    server.FinishReceipts();
    if (!failure.empty()) throw std::runtime_error(failure);
    std::string error;
    if (!server.FinishActions(error)) throw std::runtime_error(error);
    auto counts = server.Counts();
    const auto waiting = server.Unconfirmed();
    counts.toDevice -= waiting.toDevice;
    counts.deleted -= waiting.deleted;
    auto summary = PocketOutlookSummary(counts);
    if (const auto left = waiting.toDevice + waiting.deleted)
        summary += ". The device didn't confirm " + std::to_string(left) + (left == 1 ? " change" : " changes") +
                   ", sync again to finish";
    if (const auto held = server.Waiting())
        summary += ". " + std::to_string(held) + (held == 1 ? " change waits" : " changes wait") + " for an answer";
    return summary + ".";
}

std::shared_ptr<SyncPipe> ActiveSyncSession::AcceptReplication() {
    std::lock_guard lock(replicationMutex);
    if (!replicationWanted || replicationPipes.size() == 2 || pipes[0]->Closed()) return nullptr;
    replicationPipes.push_back(std::make_shared<SyncPipe>());
    return replicationPipes.back();
}

void ActiveSyncSession::CloseReplication() {
    std::lock_guard lock(replicationMutex);
    replicationWanted = false;
    for (auto& pipe : replicationPipes) pipe->Close();
}

std::string ActiveSyncSession::ReplicatePocketOutlook(FrondRapi* client, SyncProfile& profile, const std::string& key,
                                                      const std::string& guid, const std::vector<PimKind>& wanted,
                                                      std::optional<bool> sendMemos, std::optional<std::set<std::string>>& files) {
    const auto kinds = PocketOutlookKinds(wanted);
    if (kinds.empty()) return {};
    std::string error;
    const auto must = [&](bool ok) {
        if (!ok) throw std::runtime_error(error);
    };
    // The mark on the handheld is the one from the last sync, or the one that sync was cut off setting. With any
    // other, or none, its records may not be the ones that were linked then. It changes at the start of a sync and
    // after each kind, so one put back as it was in the middle of a sync isn't known either. A kind that was cut off
    // never got to the mark after it: the next sync goes by what's in its records, and deletes none of them.
    constexpr char markKey[] = "replication-mark", cutKey[] = "replication-cut";
    const std::vector<PimKind> all = PocketOutlookKinds({PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos});
    const auto stored = profile.DeviceValue(key, markKey), before = profile.DeviceValue(key, cutKey);
    const auto mark = LegacySyncMark(client, profile.PcId(), guid);
    const bool known = mark && ("," + stored + ",").find("," + std::to_string(*mark) + ",") != std::string::npos;
    // By name with a comma after each. 1 is all of them.
    std::vector<PimKind> cut;
    for (const auto kind : all)
        if (before == "1" || ("," + before).find("," + std::string(PocketOutlookName(kind)) + ",") != std::string::npos) cut.push_back(kind);
    const auto wasCut = cut;
    must(PocketOutlookStartAgain(profile, key, known ? cut : all, error, known));
    const auto setCut = [&](PimKind kind, bool now) {
        cut.erase(std::remove(cut.begin(), cut.end(), kind), cut.end());
        if (now) cut.push_back(kind);
        std::string names;
        for (const auto each : cut) names += std::string(PocketOutlookName(each)) + ",";
        must(profile.SetDeviceValue(key, cutKey, names, &error));
    };
    const auto setMark = [&](std::optional<uint32_t> from, int tries) {
        const auto next = uint32_t(std::random_device{}()) | 1u;
        must(profile.SetDeviceValue(key, markKey, (from ? std::to_string(*from) + "," : std::string()) + std::to_string(next), &error));
        while (true) try {
            SetLegacySyncMark(client, profile.PcId(), guid, next);
            break;
        } catch (const LegacyCallFailed&) {
            if (!--tries) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        must(profile.SetDeviceValue(key, markKey, std::to_string(next), &error));
        return next;
    };
    auto current = setMark(known ? mark : std::nullopt, 1);

    const auto lost = [&] { return pipes[0]->Ended() || pipes[1]->Ended() || !FrondRapiConnected(client); };
    // Two connections for every kind. The handheld sometimes hangs when they end and then starts no more of them, so
    // there are only new ones once a kind has failed or the handheld has closed them.
    struct Replication {
        ActiveSyncSession& session;
        const std::vector<std::shared_ptr<SyncPipe>> pipes;
        SyncPipe::End command, data;
        RraClient rra;
        Replication(ActiveSyncSession& session, const std::vector<std::shared_ptr<SyncPipe>>& taken)
            : session(session), pipes(taken), command(taken[0], &session.clock), data(taken[1], &session.clock),
              rra(command, data, {int(session.waits.answer.count()), int(session.waits.listed.count())}) {}
        ~Replication() { session.CloseReplication(); }
        bool Ended() const { return pipes[0]->Ended() || pipes[1]->Ended(); }
    };
    std::unique_ptr<Replication> open;
    const auto start = [&](const std::vector<PimKind>& left) {
        {
            std::lock_guard lock(replicationMutex);
            replicationPipes.clear();
            replicationWanted = true;
        }
        struct Closer {
            ActiveSyncSession* session;
            ~Closer() { if (session) session->CloseReplication(); }
        } closer{this};
        uint32_t started = 0;
        if (!FrondRapiStartReplication(client, &started) || !started) {
            if (!FrondRapiConnected(client)) throw std::runtime_error("Windows Mobile disconnected.");
            throw std::runtime_error("The handheld didn't start it.");
        }
        std::vector<std::shared_ptr<SyncPipe>> taken;
        for (const auto end = clock.Now() + waits.replication; taken.size() < 2;) {
            if (pipes[0]->Ended() || pipes[1]->Ended()) throw std::runtime_error("Windows Mobile disconnected.");
            if (clock.Now() >= end) throw std::runtime_error("The handheld didn't connect for it.");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            std::lock_guard lock(replicationMutex);
            taken = replicationPipes;
        }
        auto made = std::make_unique<Replication>(*this, taken);
        closer.session = nullptr;
        PocketOutlookSubscribe(made->rra, left);
        open = std::move(made);
    };
    const auto sync = [&](size_t at) {
        const auto kind = kinds[at];
        const auto zone = kind == PimKind::calendar ? ReadActiveSyncTimeZone(client) : std::string();
        if (!FrondRapiConnected(client)) throw std::runtime_error("Windows Mobile disconnected.");
        if (kind == PimKind::calendar && zone.empty()) throw std::runtime_error("Couldn't read the handheld's time zone.");
        if (open && open->Ended()) open.reset();
        if (!open) start({kinds.begin() + long(at), kinds.end()});
        PocketOutlookOffered(open->rra, kind);
        // Until here nothing of this kind has changed on either side.
        setCut(kind, true);
        const auto finish = [&] {
            // Everything is done but this, and without it the next sync takes this one for cut off.
            current = setMark(current, 3);
            setCut(kind, false);
        };
        PocketOutlookCounts counts;
        try {
            counts = SyncPocketOutlookRecords(open->rra, profile, key, kind, std::find(wasCut.begin(), wasCut.end(), kind) == wasCut.end(), zone, sendMemos);
        } catch (const RraRefused&) {
            open.reset();
            finish();
            throw;
        } catch (...) {
            open.reset();
            throw;
        }
        if (counts.closed) open.reset();
        finish();
        return counts;
    };
    PocketOutlookCounts counts;
    std::string failure;
    for (size_t at = 0; at < kinds.size(); ++at) try {
        const auto each = sync(at);
        counts.toDevice += each.toDevice, counts.fromDevice += each.fromDevice, counts.deleted += each.deleted;
        counts.conflicts += each.conflicts, counts.skipped += each.skipped;
        counts.unfinished |= each.unfinished, counts.deletesWait |= each.deletesWait;
        counts.heldBack += each.heldBack, counts.changedOccurrences += each.changedOccurrences, counts.untyped += each.untyped;
        if (each.files) files = each.files;
    } catch (const std::runtime_error& failed) {
        if (kinds.size() > 1 && !lost()) profile.Log(key, std::string("ActiveSync: Pocket Outlook: ") + PocketOutlookName(kinds[at]) + ": " + failed.what());
        if (failure.empty()) failure = failed.what();
        // The other kinds can still sync.
        if (lost()) break;
    }
    auto summary = PocketOutlookSummary(counts);
    if (counts.skipped) summary += ", " + std::to_string(counts.skipped) + " skipped";
    if (counts.unfinished) summary += ". Something changed on the handheld meanwhile, sync again to finish";
    else if (counts.deletesWait) summary += ". The last sync was cut off, so deletes wait for the next one, sync again to finish";
    summary += ".";
    if (counts.heldBack) summary += " Memos that stay in the profile: " + std::to_string(counts.heldBack) + ".";
    if (counts.changedOccurrences) summary += " Changed occurrences that stay on the handheld: " + std::to_string(counts.changedOccurrences) + ".";
    if (counts.untyped) summary += " Notes without typed text that stay on the handheld: " + std::to_string(counts.untyped) + ".";
    if (failure.empty()) return summary;
    if (counts.toDevice || counts.fromDevice || counts.deleted || counts.conflicts || counts.skipped || counts.heldBack || counts.changedOccurrences || counts.untyped) profile.Log(key, "ActiveSync: " + summary);
    throw std::runtime_error(failure);
}

ActiveSyncSession::~ActiveSyncSession() { Stop(); }

void ActiveSyncSession::Start() {
    if (!listApplications) SyncManager::Get().Update([this](SyncStatus& status) {
        const auto count = status.syncs;
        status = {};
        status.syncs = count;
        status.state = SyncStatus::State::syncing;
        status.transport = transport == Transport::dma ? "dma" : transport == Transport::serial ? "serial" : "usb";
        status.stage = "connecting";
    });
    rapiPort = RapiPort::idle;
    rapiRefusals = 0;
    rapiUnavailable = false;
    rapiExpected = false;
    passwordCancelled = false;
    running = true;
    worker = std::thread(&ActiveSyncSession::Run, this);
}

void ActiveSyncSession::Stop() {
    for (auto& pipe : pipes) pipe->Close();
    CloseReplication();
    if (worker.joinable()) worker.join();
}

void ActiveSyncSession::GiveUp(const std::string& why, bool hungUp) {
    {
        std::lock_guard lock(gaveUpMutex);
        // It may have closed its connection just before the link went.
        hungUp |= pipes[0]->Ended() && !pipes[0]->Closed();
        if (gaveUp.empty()) gaveUp = hungUp && !hungUpText.empty() ? hungUpText : why;
    }
    for (auto& pipe : pipes) pipe->Close();
    CloseReplication();
}

std::string ActiveSyncSession::FailureText(const std::exception& failure) {
    std::lock_guard lock(gaveUpMutex);
    return gaveUp.empty() ? failure.what() : gaveUp;
}

void ActiveSyncSession::Fail(const std::string& why) {
    std::lock_guard lock(gaveUpMutex);
    if (gaveUp.empty()) {
        if (pipes[0]->Closed()) gaveUp = "Windows Mobile disconnected.";
        else gaveUp = pipes[0]->Ended() && !hungUpText.empty() ? hungUpText : why;
    }
    throw std::runtime_error(gaveUp);
}

ActiveSyncSession::Password::~Password() {
    if (!text) return;
    text->resize(text->capacity());
    Wipe(text->data(), text->size() * sizeof(char16_t));
}

std::unique_ptr<ActiveSyncSession::Password> ActiveSyncSession::GetPassword(SyncPipe::End& control,
                                                                            PasswordQuestion question, uint8_t key,
                                                                            size_t longest, Waits::Time wait) {
    const auto stopped = [this] { return pipes[0]->Ended() || pipes[1]->Ended(); };
    const auto onHangUp = [this](const char* text) {
        std::lock_guard lock(gaveUpMutex);
        hungUpText = text;
    };
    const char turnedDown[] = "The handheld didn't take the password and disconnected. Connect it again.";
    for (;;) {
        onHangUp(question.wrongTries ? turnedDown
                                     : "The handheld stopped waiting for its password. Connect it again.");
        if (stopped()) Fail("Windows Mobile disconnected.");
        // Made in place, so moving a short one leaves no copy behind.
        std::unique_ptr<Password> password(new Password{askPassword(question, stopped), key});
        if (!password->text) {
            {
                std::lock_guard lock(gaveUpMutex);
                if (gaveUp.empty() && !stopped()) {
                    gaveUp = "The password wasn't entered.";
                    passwordCancelled = true;
                }
            }
            Fail("Windows Mobile disconnected.");
        }
        const auto& text = *password->text;
        if (text.empty() || text.size() > longest || text.find(u'\0') != text.npos) continue;
        if (!stopped()) onHangUp(turnedDown);
        if (SendPassword(control, *password, 2, wait)) {
            onHangUp("");
            return password;
        }
        ++question.wrongTries;
    }
}

// The reply is zero for a wrong one.
bool ActiveSyncSession::SendPassword(SyncPipe::End& stream, const Password& password, size_t replySize, Waits::Time wait) {
    ActiveSyncPassword bytes(*password.text, password.key);
    // Anything that came before can't be the reply.
    stream.Flush();
    passwordSent = passwordGiven = true;
    const bool sent = stream.WriteSecret(bytes.bytes.data(), bytes.size);
    bytes.Clear();
    std::array<uint8_t, 2> reply{};
    const bool answered = sent && Read(stream, reply.data(), replySize, int(wait.count()));
    if (!answered) stream.DropSecret();
    passwordSent = false;
    if (!answered) Fail("The handheld didn't answer the password. Connect it again.");
    return reply[0] || reply[1];
}

void ActiveSyncSession::Unlock(SyncPipe::End& control, const std::vector<uint16_t>& name, uint32_t major, uint32_t minor,
                               uint32_t state) {
    // Windows Mobile 5 sends its password key whenever a password is set, locked or not. It can also take the
    // password on its own screen only, if its policy says so.
    if (state == UINT32_MAX) return WaitForUnlock(control, major > 5 || (major == 5 && minor >= 2));
    if (!askPassword) throw std::runtime_error("Turn off the password on the handheld, then connect again.");
    GetPassword(control, {name, {}, 0}, uint8_t(state), longestWm5Password, waits.password);
}

void ActiveSyncSession::WaitForUnlock(SyncPipe::End& control, bool asks) {
    const auto stage = [&](const char* name) {
        if (!listApplications) SyncManager::Get().Update([&](SyncStatus& status) { status.stage = name; });
    };
    // Windows Mobile 6 shows its unlock screen for 8. Windows Mobile 5 does by itself, and takes an 8 for the
    // answer below.
    if (asks) Send(control, {8});
    uint8_t reply[4];
    bool answered;
    {
        struct Waiting {
            const UnlockWait& changed;
            explicit Waiting(const UnlockWait& changed) : changed(changed) { if (changed) changed(true); }
            ~Waiting() { if (changed) changed(false); }
        };
        stage("unlock");
        const Waiting waiting(unlockWait);
        answered = Read(control, reply, sizeof(reply), int(waits.unlock.count()));
    }
    stage("connecting");
    if (!answered && pipes[0]->Ended()) Fail("Windows Mobile disconnected.");
    if (!answered || Get32(reply) == UINT32_MAX) Fail("The handheld wasn't unlocked. Connect it again.");
    if (Get32(reply)) Fail("Unexpected ActiveSync control message.");
    // It reads any number as the answer. 12 lets Windows Mobile 6 go on, and ends the connection of 5.
    if (asks) Send(control, {0, 12});
    else Send(control, {0});
}

void ActiveSyncSession::ReadApplications(SyncPipe::End& control, SyncStream& rapi) {
    try {
        if (transport == Transport::legacy) throw std::runtime_error("This handheld can't list its programs.");
        Connect(control, rapi, rapiExpected, [&](const DeviceInfo& info, uint32_t major, uint32_t minor, uint32_t state) {
            Unlock(control, info.name, major, minor, state);
        });
        auto client = OpenRapi(rapi);
        // Use the same read-only query as Remove Programs.
        const auto query = WideAscii(
            R"(<wap-provisioningdoc><characteristic-query type="UnInstall" recursive="false"/></wap-provisioningdoc>)");
        std::vector<uint16_t> reply(32768);
        if (!FrondRapiProvision(client.get(), query.data(), reply.data(), reply.size()))
            throw std::runtime_error("Couldn't read the installed programs from Windows Mobile.");
        applications = Utf8(reply.data());
    } catch (const std::exception& error) {
        applicationError = FailureText(error);
    }
    control.Abort();
    rapi.Abort();
    running = false;
}

void ActiveSyncSession::WaitForRapiPort(const std::function<void()>& slow) {
    // More tries don't help, but the handheld recovers once the session has ended.
    constexpr unsigned refusalLimit = 10;
    rapiPort = RapiPort::wanted;
    bool told = false;
    for (const auto end = clock.Now() + waits.rapi; clock.Now() < end && rapiRefusals < refusalLimit;) {
        if (pipes[0]->Ended() || pipes[1]->Ended()) throw std::runtime_error("Windows Mobile disconnected.");
        const auto state = rapiPort.load();
        if (state == RapiPort::connected) return;
        if (!told && state != RapiPort::wanted) told = true, slow();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::lock_guard lock(gaveUpMutex);
    if (!gaveUp.empty() || pipes[0]->Ended() || pipes[1]->Ended()) throw std::runtime_error("Windows Mobile disconnected.");
    // Kept as the reason, whatever ends the link after this.
    gaveUp = "The handheld isn't ready yet. Connect again.";
    rapiUnavailable = true;
    throw std::runtime_error(gaveUp);
}

void ActiveSyncSession::Run() {
    auto& manager = SyncManager::Get();
    SyncPipe::End control(pipes[0], &clock), rapi(pipes[1], &clock);
    if (listApplications) {
        ReadApplications(control, rapi);
        return;
    }
    std::string message;
    bool ok = false;
    std::unique_ptr<FrondRapi, decltype(&FrondRapiClose)> client(nullptr, FrondRapiClose);
    const bool legacy = transport == Transport::legacy;
    std::unique_ptr<Pings> pings;
    const auto progress = [&](const std::string& stage, int done, int total, const std::string& name) {
        manager.Update([&](SyncStatus& status) {
            status.stage = stage;
            status.done = done;
            status.total = total;
            status.item = name;
        });
    };
    try {
        const auto options = manager.Options();
        SyncLibrary library;
        std::string error;
        if (!library.Open(manager.Root(), error)) throw std::runtime_error(error);
        // Determine the requested profile before we connect so an unassigned
        // machine cannot send files into an arbitrary profile.
        const auto machine = options.machineKey.empty() ? std::string() : MachineDeviceKey(options.machineKey);
        const auto assigned = library.FindAssignment(machine);
        const auto chosen = !options.profile.empty() ? library.FindProfile(options.profile)
                                                    : assigned ? library.FindProfile(assigned->profileId) : std::nullopt;
        if (!chosen) throw std::runtime_error("Assign a sync profile to this device first.");
        ProfileSyncLock lock;
        if (!lock.Acquire(library.Root(), chosen->id, error)) throw std::runtime_error(error);
        const auto confirmed = library.FindProfile(chosen->id);
        if (!confirmed || confirmed->folder != chosen->folder)
            throw std::runtime_error("The sync profile changed.");
        SyncProfile profile;
        if (!profile.Open(library.ProfilePath(*confirmed), error)) throw std::runtime_error(error);
        DeviceInfo info;
        try {
            if (legacy) {
                std::optional<uint8_t> passwordKey;
                info = ConnectLegacy(control, askPassword ? &passwordKey : nullptr);
                std::unique_ptr<Password> password;
                if (passwordKey) password = GetPassword(control, {info.name, info.model, 0}, *passwordKey,
                                                        longestPassword, waits.password);
                pings = std::make_unique<Pings>(control, waits, [this](const std::string& why) { GiveUp(why); });
                WaitForRapiPort([&] { progress("waiting", 0, 0, {}); });
                if (password && !SendPassword(rapi, *password, 1, waits.answer))
                    Fail("The handheld didn't take the password again for syncing. Connect it again.");
                password.reset();
                client = OpenRapi(rapi, true);
                info.guid = ReadNetworkGuid(client.get());
            } else {
                info = Connect(control, rapi, rapiExpected, [&](const DeviceInfo& found, uint32_t major, uint32_t minor, uint32_t state) {
                    Unlock(control, found.name, major, minor, state);
                });
            }
        } catch (const std::exception& failure) {
            if (!legacy || !machine.empty()) profile.Log(machine, "ActiveSync: " + FailureText(failure) + " Wake-ups sent: " + std::to_string(wakeups) +
                                     ", connections taken: " + std::to_string(connections) + ", refused: " + std::to_string(refused) + ".");
            throw;
        }
        const auto key = machine.empty() ? "winmo:" + info.guid : machine;

        if (!legacy) client = OpenRapi(rapi);
        if (rapiAccess) rapiAccess->Set(RapiAccess::State::busy);

        auto current = library.FindAssignment(key);
        if (assigned && (!current || current->profileId != assigned->profileId))
            throw std::runtime_error("The device's profile assignment changed.");
        // Refused while changes from the handheld wait in the other profile.
        if (current && current->profileId != confirmed->id) {
            if (!library.Assign(key, confirmed->id, error, "winmo")) throw std::runtime_error(error);
            current = library.FindAssignment(key);
        }
        Assignment connected = current.value_or(Assignment{});
        connected.deviceKey = key;
        connected.profileId = confirmed->id;
        connected.kind = "winmo";
        connected.userId = info.partner;
        connected.lastSync = NowSeconds();
        if (current && current->profileId == confirmed->id) {
            if (!library.FinishAssignment(connected, error)) throw std::runtime_error(error);
        } else if (!library.UpdateAssignment(connected, error)) {
            throw std::runtime_error(error);
        } else if (const auto made = library.FindAssignment(key)) {
            connected.generation = made->generation;  // so FinishAssignment after pairing finds the new row
        }
        manager.Update([&](SyncStatus& status) { status.profile = confirmed->name; });

        // A device that has never chosen gets a partnership on its first sync, as desktop
        // ActiveSync's setup does; without one the guest's ActiveSync shows no sync at all.
        // With a frontend there it asks first, holding the connection open like the desktop's
        // setup wizard; a guest connection stores "declined" so it isn't asked again.
        auto pairing = profile.ActiveSyncPairing(key);
        bool partnershipMissing = false, paired = false, guest = false;
        std::string pairingNote;
        auto onHandheld = LegacyPartnership::none;
        if (legacy && !pairing.empty()) {
            try {
                onHandheld = FindLegacyPartnership(client.get(), profile.PcId(), info.guid);
            } catch (const std::exception& failure) {
                if (!FrondRapiConnected(client.get())) throw;
                // Files still sync as a guest. The partnership is looked for again next time.
                pairing.clear();
                guest = true;
                pairingNote = failure.what();
            }
        }
        if (pairing == "confirmed") {
            progress("partnership", 0, 0, {});
            paired = legacy ? onHandheld == LegacyPartnership::ours
                            : HasActiveSyncPartnership(client.get(), profile.PcId(), info.guid);
            if (!paired) {
                // Gone after a hard reset or removed on the device: set it up again now.
                partnershipMissing = true;
                if (!profile.ClearConfirmedActiveSyncPairing(key, error)) throw std::runtime_error(error);
                pairing = profile.ActiveSyncPairing(key);
            }
        }
        if (onHandheld == LegacyPartnership::full) {
            // Nothing to ask. A request stays for when a slot is free.
            pairing.clear();
            guest = true;
            pairingNote = "Both partnerships on the handheld belong to other computers. Delete one there to sync Pocket Outlook.";
        }
        if (pairing == "requested" && options.askPartnership && profile.DeviceValue(key, "activesync-pair").empty()) {
            const auto answer = manager.AskPartnership([this] { return pipes[0]->Ended() || pipes[1]->Ended(); });
            if (!answer) throw std::runtime_error("ActiveSync ended before the partnership question was answered.");
            if (!*answer) {
                if (!profile.RequestActiveSyncPairing(key, false, error)) throw std::runtime_error(error);
                pairing = profile.ActiveSyncPairing(key);
                guest = true;
            }
        }
        if (pairing == "requested") {
            const bool automatic = profile.DeviceValue(key, "activesync-pair").empty();
            progress("partnership", 0, 0, {});
            try {
                if (!legacy) {
                    if (!AirSyncNewPartnership(profile, key, error)) throw std::runtime_error(error);
                    connected.userId = EnsureActiveSyncPartnership(client.get(), profile.PcId(), info.guid, [&] {
                        if (!AirSyncNewFolderList(profile, key, error)) throw std::runtime_error(error);
                    });
                } else if (!(connected.userId = EnsureLegacyPartnership(client.get(), profile.PcId(), info.guid)))
                    throw std::runtime_error("both belong to other computers.");
                if (!library.FinishAssignment(connected, error) || !profile.ConfirmActiveSyncPairing(key, error))
                    throw std::runtime_error(error);
                paired = true;
            } catch (const std::exception& failure) {
                // An asked-for pairing fails the sync and stays pending; an automatic one is tried again next time.
                if (!automatic || !FrondRapiConnected(client.get())) throw;
                pairingNote = "Couldn't set up a desktop partnership: " + std::string(failure.what());
                profile.Log(key, "ActiveSync: " + pairingNote);
            }
        }

        // The current partnership is what the handheld replicates with.
        bool replicates = true;
        if (legacy && paired) try {
            if (!EnsureLegacyPartnership(client.get(), profile.PcId(), info.guid))
                throw std::runtime_error("The partnership on the handheld has gone.");
        } catch (const std::exception& failure) {
            if (pipes[0]->Ended() || pipes[1]->Ended() || !FrondRapiConnected(client.get())) throw;
            // Files still sync.
            replicates = false;
            pairingNote = "Pocket Outlook didn't sync: " + std::string(failure.what());
            profile.Log(key, "ActiveSync: " + pairingNote);
        }

        progress("files", 0, 0, {});
        std::string files;
        const bool syncNotes = profile.GetPimAction(key, PimKind::memos) != PimAction::skip;
        // Before Windows Mobile 5 the notes also sync with Pocket Outlook. The memos from files wait until that has
        // said which files are its own.
        ActiveSyncNotes notes;
        const auto readNotes = [&] {
            auto held = ReadPocketOutlookNotes(profile, key);
            notes.memos = std::move(held.memos);
            return std::move(held.files);
        };
        try {
            if (legacy) notes.files = readNotes(), notes.newFiles = options.sendMemos.value_or(true);
            files = ExchangeActiveSyncFiles(client.get(), profile, key + ":" + info.guid, library.ProfilePath(*confirmed),
                                            syncNotes, legacy ? &notes : nullptr);
        } catch (const std::exception& failure) {
            files = "File exchange failed: " + std::string(failure.what());
            profile.Log(key, "ActiveSync: " + files);
            if (!FrondRapiConnected(client.get())) throw std::runtime_error(files);
        }

        std::string outlook;
        std::optional<std::set<std::string>> noteFiles;
        if (paired && replicates) {
            std::vector<PimKind> kinds;
            for (const auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos})
                if ((legacy || kind != PimKind::memos) && profile.GetPimAction(key, kind) != PimAction::skip) kinds.push_back(kind);
            if (!kinds.empty()) {
                progress("pim", 0, 0, {});
                try {
                    outlook = legacy ? ReplicatePocketOutlook(client.get(), profile, key, info.guid, kinds, options.sendMemos, noteFiles)
                                     : SyncPocketOutlook(client.get(), profile, key, info.guid, kinds);
                    // The two for replication have ended by now, but these last for the whole session.
                    if (legacy && (pipes[0]->Ended() || pipes[1]->Ended())) throw std::runtime_error("Windows Mobile disconnected.");
                } catch (const std::exception& error) {
                    outlook = "Pocket Outlook sync failed: " + std::string(error.what());
                    profile.Log(key, "ActiveSync: " + outlook);
                    if (legacy && (pipes[0]->Ended() || pipes[1]->Ended())) throw std::runtime_error("Windows Mobile disconnected.");
                    if (!FrondRapiConnected(client.get())) throw std::runtime_error(outlook);
                }
            }
        }

        if (notes.waiting) try {
            readNotes();
            // With no memos there, no file can be one of them.
            notes.files = noteFiles || !notes.memos.empty() ? noteFiles : std::set<std::string>();
            files += ImportActiveSyncNotes(profile, library.ProfilePath(*confirmed), notes);
        } catch (const std::exception& failure) {
            files += " Couldn't read the notes in the profile's files: " + std::string(failure.what());
            profile.Log(key, "ActiveSync: " + files);
        }

        auto queue = profile.PendingInstalls(key);
        queue.erase(std::remove_if(queue.begin(), queue.end(), [](const auto& item) { return item.target != "cab"; }), queue.end());
        int sent = 0;
        // wceload presents its result on the emulated screen. Don't start several
        // overlapping installs. The next queued CAB can be sent by the next sync.
        if (!queue.empty()) {
            const auto& item = queue.front();
            progress("install", 0, 1, item.fileName);
            Bytes cab;
            if (!profile.LoadInstall(item.id, cab)) throw std::runtime_error("Couldn't read the queued CAB.");
            if (!StageCab(client.get(), cab, item, error)) {
                profile.Log(key, "ActiveSync: " + item.fileName + ": " + error);
                throw std::runtime_error(error);
            }
            if (!profile.FinishInstall(item.id, true, "Sent to Windows Mobile installer"))
                throw std::runtime_error("The CAB was sent, but its queue entry couldn't be updated.");
            sent = 1;
        }
        message = sent ? "CAB sent. Check the device if it asks anything." : "Windows Mobile connected. No CABs queued.";
        if (paired) message += partnershipMissing ? " Desktop partnership set up again." : " Desktop partnership verified.";
        else if (partnershipMissing) message += " Desktop partnership missing.";
        if (guest) message += " Connected as a guest.";
        if (!pairingNote.empty()) message += " " + pairingNote;
        if (!files.empty()) message += " " + files;
        if (!outlook.empty()) message += " " + outlook;
        if (const auto note = profile.UpgradeNote(); !note.empty()) message += " " + note;
        profile.Log(key, "ActiveSync: " + message);
        ok = true;
    } catch (const std::exception& error) {
        message = FailureText(error);
    }
    const bool keepRapi = ok && rapiAccess && FrondRapiConnected(client.get());
    if (!keepRapi) {
        client.reset();
        pings.reset();
        control.Abort();
        rapi.Abort();
    }
    manager.Update([&](SyncStatus& status) {
        status.state = ok ? SyncStatus::State::done : SyncStatus::State::failed;
        status.message = message;
        ++status.syncs;
    });
    if (keepRapi) {
        kept = true;
        rapiAccess->Set(RapiAccess::State::ready, client.get(), pipes[0].get(), pipes[1].get());
        while (!pipes[0]->Ended() && !pipes[1]->Ended())
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        pings.reset();
        control.Abort();
        rapi.Abort();
    }
    if (rapiAccess) rapiAccess->Set(RapiAccess::State::disconnected);
    running = false;
}

}  // namespace frondSync
