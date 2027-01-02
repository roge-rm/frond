#include "PhoneStores.h"

#include <algorithm>

#include "NokiaSync.h"
#include "Sha256.h"
#include "SyncMlDoc.h"
#include "SyncMlWbxml.h"

namespace frondSync {
namespace {

std::string Lower(std::string text) {
    for (auto& c : text)
        if (c >= 'A' && c <= 'Z') c += 32;
    return text;
}
std::string Bare(const std::string& name) { return name.compare(0, 2, "./") == 0 ? name.substr(2) : name; }

// Too short for a serial number, or one digit over and over.
bool Placeholder(const std::string& id) {
    // A name in front, as in IMEI:
    const auto colon = id.find(':');
    const bool named = colon != std::string::npos && id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") == colon;
    std::string text;
    for (char c : id.substr(named ? colon : 0))
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) text += c;
    return text.size() < 6 || text.find_first_not_of(text[0]) == std::string::npos;
}

// Stock software that only names its formats the first time.
bool KnownSeries80(const PhoneIdentity& phone) {
    auto model = Lower(phone.model);
    if (model.compare(0, 6, "nokia ") == 0) model.erase(0, 6);
    return Lower(phone.maker) == "nokia" && (model == "9300" || model == "9300i" || model == "9500");
}

bool Has(const std::vector<PhoneFormat>& formats, const SyncMlStore& wanted) {
    return std::any_of(formats.begin(), formats.end(),
                       [&](const PhoneFormat& f) { return Lower(f.type) == wanted.type && f.version == wanted.version; });
}

}  // namespace

std::string PhonePairingKey(const PhoneIdentity& phone, PhoneId id) {
    const auto& text = id == PhoneId::deviceId ? phone.deviceId : phone.serial;
    if (Placeholder(text)) return {};
    return (id == PhoneId::deviceId ? "phone:device:" : "phone:serial:") +
           Sha256Hex(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

PhoneStores ChoosePhoneStores(const PhoneIdentity& phone, bool allowWrites) {
    PhoneStores out;
    struct Match {
        const PhoneStore* store;
        SyncMlStore use;
    };
    for (const auto& format : NokiaSyncStores()) {
        std::vector<Match> matches;
        for (const auto& s : phone.can.storeList) {
            auto use = format;
            use.name = s.asked.empty() ? s.name : s.asked;
            if (s.present != Known::yes) continue;
            // Two syncs of one store would share its anchor, and each would miss the other's items.
            if (std::any_of(out.use.begin(), out.use.end(), [&](const SyncMlStore& u) { return u.name == use.name; })) continue;
            if (s.formats == Known::unknown && KnownSeries80(phone)) {
                if (Bare(s.asked) != Bare(format.name)) continue;
                use.receiveOnly = !allowWrites;
            } else {
                if (s.formats != Known::yes || s.fromPhone != Known::yes || !Has(s.sends, format)) continue;
                use.receiveOnly = !allowWrites || s.toPhone != Known::yes || !Has(s.receives, format);
            }
            matches.push_back({&s, std::move(use)});
        }
        const auto asked = [](const Match& m) { return !m.store->asked.empty(); };
        if (matches.size() > 1 && std::count_if(matches.begin(), matches.end(), asked) == 1)
            matches = {*std::find_if(matches.begin(), matches.end(), asked)};
        if (matches.size() == 1) out.use.push_back(matches[0].use);
    }
    for (const auto& s : phone.can.storeList) {
        const auto& name = s.asked.empty() ? s.name : s.asked;
        if (const auto used = std::find_if(out.use.begin(), out.use.end(), [&](const SyncMlStore& u) { return u.name == name; });
            used != out.use.end()) {
            for (const auto& f : NokiaSyncStores())
                if (f.type != used->type && Has(s.sends, f)) out.left[name] = used->type == "text/x-vcard" ? "Only its contacts are synced, as it also has other items."
                                                                     : "Only its calendar and tasks are synced, as it also has other items.";
            continue;
        }
        const bool readable = std::any_of(NokiaSyncStores().begin(), NokiaSyncStores().end(),
                                          [&](const SyncMlStore& f) { return Has(s.sends, f); });
        out.left[name] = s.present == Known::no        ? "The phone doesn't have it."
                         : s.present == Known::unknown ? "The phone didn't say whether it has it."
                         : s.formats != Known::yes     ? "The phone didn't say what formats it has."
                         : s.fromPhone == Known::no    ? "The phone doesn't send it."
                         : s.fromPhone != Known::yes   ? "The phone didn't say whether it sends it."
                         : !readable                   ? "It has no format Frond reads."
                                                       : "Another store has the same kind of items.";
    }
    return out;
}

SyncMlResult SyncPhoneStores(ObexClient& link, SyncProfile& profile, const std::string& key, const std::string& scope,
                             const std::string& computer, const std::vector<SyncMlStore>& all, const PhoneSyncOptions& options,
                             SyncMlServer::Progress progress, std::function<void(const std::string&)> trace,
                             SyncMlResult* partial) {
    if (partial) *partial = {};
    std::vector<SyncMlStore> stores;
    for (const auto& store : all)
        if (SyncMlServer::Wanted(profile, key, store)) stores.push_back(store);
    if (stores.empty()) return {};

    constexpr std::string_view type = "application/vnd.syncml+wbxml";
    std::string alert = "<SyncML><SyncHdr><VerDTD>1.1</VerDTD><VerProto>SyncML/1.1</VerProto>"
                        "<SessionID>1</SessionID><MsgID>1</MsgID><Target><LocURI>/</LocURI></Target>"
                        "<Source><LocURI>" + EscapeXml(computer) + "</LocURI></Source></SyncHdr><SyncBody>";
    unsigned command = 0;
    for (const auto& store : stores) {
        alert += "<Alert><CmdID>" + std::to_string(++command) + "</CmdID><Data>206</Data><Item><Source><LocURI>" +
                 EscapeXml(Bare(store.name)) + "</LocURI></Source><Meta><Type>" + store.type + "</Type></Meta></Item></Alert>";
    }
    alert += "<Final/></SyncBody></SyncML>";
    SyncMlServer sync(profile, key, scope, stores, std::move(progress));
    sync.separateStores = options.separateStores;
    sync.allowProfileDeletes = options.allowProfileDeletes;
    sync.choices = options.choices;
    try {
        link.Connect(obexSyncMlTarget);
        link.Put(type, EncodeSyncMlWbxml(alert));
        for (unsigned message = 0; message < 4096; ++message) {
            const auto request = DecodeSyncMlWbxml(link.Get());
            if (trace) trace(request);
            const auto reply = sync.Handle(request);
            if (std::all_of(stores.begin(), stores.end(), [&](const auto& store) {
                    return sync.Finished(store.name) || sync.Result().left.count(store.name);
                })) {
                // The phone's last package acknowledges our changes. Everything is saved here by now.
                if (sync.Result().left.size() == stores.size()) throw SyncMlRefusal("The phone didn't sync any of the stores.");
                // A Nokia only remembers the sync once it has our answer to that. If it doesn't get it, the next sync is a
                // full one.
                try {
                    link.Put(type, EncodeSyncMlWbxml(reply));
                } catch (const std::exception&) {
                }
                link.Finish();
                auto result = sync.Result();
                if (options.separateStores) SyncMlServer::AddLeftOut(profile, key, scope, stores, options.choices, result);
                return result;
            }
            link.Put(type, EncodeSyncMlWbxml(reply), [&] { sync.ReplySent(); });
        }
        throw std::runtime_error("The phone did not finish its SyncML session.");
    } catch (...) {
        sync.Stop();
        if (partial) *partial = sync.Result();
        throw;
    }
}

}  // namespace frondSync
