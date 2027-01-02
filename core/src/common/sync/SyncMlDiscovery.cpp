#include "SyncMlDiscovery.h"

#include <algorithm>

#include "SyncMlDoc.h"
#include "SyncMlWbxml.h"

namespace frondSync {
namespace {

constexpr std::string_view type = "application/vnd.syncml+wbxml";
constexpr unsigned maxMessages = 8;  // from the phone
constexpr size_t maxStores = 64, maxFormats = 32;

std::string Element(const char* name, const std::string& text) {
    return std::string("<") + name + ">" + EscapeXml(text) + "</" + name + ">";
}
std::string Location(const char* name, const std::string& uri) {
    return std::string("<") + name + ">" + Element("LocURI", uri) + "</" + name + ">";
}
std::string Header(const std::string& session, unsigned message, const std::string& phone, const std::string& computer) {
    return "<SyncML><SyncHdr><VerDTD>1.1</VerDTD><VerProto>SyncML/1.1</VerProto>" + Element("SessionID", session) +
           Element("MsgID", std::to_string(message)) + Location("Target", phone) + Location("Source", computer) +
           "</SyncHdr><SyncBody>";
}
std::string Bare(const std::string& name) { return name.compare(0, 2, "./") == 0 ? name.substr(2) : name; }

PhoneStore& Asked(PhoneIdentity& phone, const std::string& name) {
    auto& list = phone.can.storeList;
    const auto at = std::find_if(list.begin(), list.end(), [&](const PhoneStore& s) { return Bare(s.asked) == Bare(name); });
    if (at != list.end()) return *at;
    list.emplace_back();
    list.back().asked = name;
    return list.back();
}

// The store a DevInf entry is about, by the phone's name for it or, if it never gave one, the name asked for. None once
// the phone listed too many.
PhoneStore* Listed(PhoneIdentity& phone, const std::string& name) {
    auto& list = phone.can.storeList;
    const auto bare = Bare(name);
    for (auto& s : list)
        if (!s.name.empty() && Bare(s.name) == bare) return &s;
    for (auto& s : list)
        if (s.name.empty() && Bare(s.asked) == bare) return &s;
    return list.size() < maxStores ? &list.emplace_back() : nullptr;
}

void ReadFormats(const SyncMlNode& store, const char* preferred, const char* others, std::vector<PhoneFormat>& out) {
    out.clear();
    for (const char* name : {preferred, others})
        for (const auto& c : store.children) {
            if (out.size() == maxFormats) return;
            const PhoneFormat format{c.Text("CTType"), c.Text("VerCT")};
            if (c.name != name || format.type.empty()) continue;
            if (std::none_of(out.begin(), out.end(), [&](const auto& f) { return f.type == format.type && f.version == format.version; }))
                out.push_back(format);
        }
}

void ReadDevInf(const SyncMlNode& info, PhoneIdentity& phone) {
    const auto set = [&](std::string& to, const char* name) {
        if (const auto text = info.Text(name); !text.empty()) to = text;
    };
    set(phone.maker, "Man");
    set(phone.model, "Mod");
    set(phone.software, "FwV");
    set(phone.software, "SwV");
    set(phone.deviceId, "DevID");
    size_t count = 0;
    for (const auto& c : info.children) {
        const auto name = c.Text("SourceRef");
        if (c.name != "DataStore" || name.empty()) continue;
        if (++count > maxStores) break;
        phone.can.stores = Known::yes;
        auto* const listed = Listed(phone, name);
        if (!listed) continue;
        auto& store = *listed;
        store.name = name;
        store.present = Known::yes;
        ReadFormats(c, "Rx-Pref", "Rx", store.receives);
        ReadFormats(c, "Tx-Pref", "Tx", store.sends);
        if (!store.receives.empty() || !store.sends.empty()) store.formats = Known::yes;
        const auto* sync = c.Find("SyncCap");
        if (!sync) continue;
        // 1 and 2 go both ways, 3 and 4 only from the phone, 5 and 6 only to it. 7 says nothing about either.
        bool from = false, to = false;
        for (const auto& t : sync->children) {
            const auto code = t.name == "SyncType" ? t.text : std::string();
            if (code.size() != 1) continue;
            from |= code[0] >= '1' && code[0] <= '4';
            to |= code[0] == '1' || code[0] == '2' || code[0] == '5' || code[0] == '6';
        }
        if (!from && !to) continue;
        store.fromPhone = from ? Known::yes : Known::no;
        store.toPhone = to ? Known::yes : Known::no;
    }
}

// Reads one message from the phone. True if it came with a DevInf.
bool ReadMessage(const SyncMlNode& body, const SyncMlDiscovery& request, bool first, PhoneIdentity& phone, bool& refused) {
    const SyncMlNode* info = nullptr;  // the first that can be read
    SyncMlNode text;
    for (const auto& c : body.children) {
        if (c.name == "Status") {
            const auto code = c.Text("Data"), command = c.Text("Cmd");
            const bool bad = code.size() == 3 && code[0] >= '4';
            if (command == "SyncHdr" && bad) throw std::runtime_error("The phone refused the sync (" + code + ").");
            if (command == "Get" && bad) refused = true;
            if (command != "Alert" || !first) continue;
            for (size_t i = 0; i < request.stores.size(); ++i) {
                if (c.Text("CmdRef") != std::to_string(i + 1)) continue;
                auto& store = Asked(phone, request.stores[i].name);
                if (code == "200") store.present = Known::yes;
                if (code == "404") store.present = Known::no;
                if (store.present != Known::unknown) phone.can.stores = Known::yes;
            }
        } else if (c.name == "Alert") {
            // The phone's own Alert for a store says what it calls it.
            const auto target = Bare(c.Text("Item/Target/LocURI")), source = c.Text("Item/Source/LocURI");
            for (const auto& s : request.stores)
                if (Bare(s.name) == target && !source.empty()) Asked(phone, s.name).name = source;
        } else if (c.name == "Put" || c.name == "Results") {
            for (const auto& item : c.children) {
                const auto* data = item.name == "Item" ? item.Find("Data") : nullptr;
                if (info || !data) continue;
                std::string error;
                info = data->Find("DevInf");
                if (!info && ParseSyncMlXml(data->text, text, error) && text.name == "DevInf") info = &text;
            }
        }
    }
    // After the Alerts, as it uses the phone's names.
    if (info) ReadDevInf(*info, phone);
    return info;
}

void Exchange(ObexClient& client, const SyncMlDiscovery& request, PhoneIdentity& phone) {
    std::string out = Header("1", 1, "/", request.computer);
    unsigned command = 0;
    for (const auto& store : request.stores)
        out += "<Alert>" + Element("CmdID", std::to_string(++command)) + "<Data>206</Data><Item>" +
               Location("Source", store.name) + "<Meta>" + Element("Type", store.type) + "</Meta></Item></Alert>";
    client.Put(type, EncodeSyncMlWbxml(out + "<Final/></SyncBody></SyncML>"));
    bool refused = false;
    for (unsigned message = 1;; ++message) {
        SyncMlNode root;
        std::string error;
        if (!ParseSyncMlXml(DecodeSyncMlWbxml(client.Get(), true), root, error)) throw std::runtime_error(error);
        const auto* body = root.Find("SyncBody");
        if (!body) throw std::runtime_error("The phone's message isn't SyncML.");
        if (ReadMessage(*body, request, message == 1, phone, refused)) return;
        // Never go on once the phone sends records, or in a version this doesn't speak.
        if (refused || message == maxMessages || body->Find("Sync") || root.Text("SyncHdr/VerProto") != "SyncML/1.1") return;
        // No Final and no answer to the phone's Alerts, so the sync can't go on to its records.
        out = Header(root.Text("SyncHdr/SessionID"), message, root.Text("SyncHdr/Source/LocURI"), request.computer) +
              "<Status><CmdID>1</CmdID>" + Element("MsgRef", root.Text("SyncHdr/MsgID")) +
              "<CmdRef>0</CmdRef><Cmd>SyncHdr</Cmd><Data>200</Data></Status>";
        if (message == 1)
            out += "<Get><CmdID>2</CmdID><Meta><Type>application/vnd.syncml-devinf+wbxml</Type></Meta><Item>" +
                   Location("Target", "./devinf11") + "</Item></Get>";
        else
            out += "<Alert><CmdID>2</CmdID><Data>222</Data><Item>" + Location("Target", root.Text("SyncHdr/Source/LocURI")) +
                   Location("Source", request.computer) + "</Item></Alert>";
        client.Put(type, EncodeSyncMlWbxml(out + "</SyncBody></SyncML>"));
    }
}

}  // namespace

void DiscoverStoresByStartingSync(ObexClient& client, const SyncMlDiscovery& request, PhoneIdentity& phone) {
    try {
        client.Connect(obexSyncMlTarget);
    } catch (const ObexRefusal&) {
        client.Finish();
        throw;
    }
    try {
        Exchange(client, request, phone);
    } catch (...) {
        client.Finish();
        throw;
    }
    client.Finish();
}

void LearnFromSyncMl(const std::string& message, const std::vector<SyncMlStore>& stores, PhoneIdentity& phone) {
    SyncMlNode root;
    std::string error;
    if (!ParseSyncMlXml(message, root, error)) return;
    const auto* body = root.Find("SyncBody");
    if (!body) return;
    SyncMlDiscovery request;
    request.stores.clear();
    for (const auto& s : stores) request.stores.push_back({s.name, s.type});
    bool refused = false;
    try {
        ReadMessage(*body, request, false, phone, refused);
    } catch (const std::exception&) {
        return;  // the phone refused the sync, which the server tells
    }
    // A store that was listed before the phone asked to sync it is there twice now.
    auto& list = phone.can.storeList;
    for (size_t i = 0; i < list.size();) {
        const auto one = list[i];
        const auto two = std::find_if(list.begin(), list.end(), [&](const PhoneStore& s) { return !s.asked.empty() && Bare(s.name) == Bare(one.name); });
        if (!one.asked.empty() || one.name.empty() || two == list.end()) {
            ++i;
            continue;
        }
        if (two->formats == Known::unknown) {
            const auto asked = two->asked;
            *two = one;
            two->asked = asked;
        }
        list.erase(list.begin() + std::ptrdiff_t(i));
    }
}

}  // namespace frondSync
