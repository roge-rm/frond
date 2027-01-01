#include "ObexIdentify.h"

#include "SyncMlDoc.h"

namespace frondSync {
namespace {

constexpr size_t maxServices = 64;

// The OBEX capability object, an XML document. Whatever can't be read is left out.
void ReadCapability(const ObexClient::Packet& bytes, PhoneIdentity& phone) {
    std::string xml(bytes.begin(), bytes.end()), error;
    // The reader takes no DTD, and this one only names a file.
    if (const auto from = xml.find("<!DOCTYPE"); from != std::string::npos) {
        const auto to = xml.find_first_of("[>", from);
        if (to == std::string::npos || xml[to] != '>') return;
        xml.erase(from, to + 1 - from);
    }
    SyncMlNode root;
    if (!ParseSyncMlXml(xml, root, error) || root.name != "Capability") return;
    const auto set = [&](std::string& to, const char* path) {
        if (const auto text = root.Text(path); !text.empty()) to = text;
    };
    set(phone.maker, "General/Manufacturer");
    set(phone.model, "General/Model");
    set(phone.serial, "General/SN");
    phone.services.clear();
    for (const auto& service : root.children) {
        if (service.name != "Service") continue;
        auto id = service.Text("UUID");
        if (id.empty()) continue;
        auto& list = phone.services;
        if (list.size() < maxServices && std::find(list.begin(), list.end(), id) == list.end()) list.push_back(id);
        for (auto& c : id)
            if (c >= 'a' && c <= 'z') c -= 32;
        if (id == obexSyncMlTarget) phone.can.sync = Known::yes;
        if (id == "F9EC7BC4-953C-11D2-984E-525400DC9E09") phone.can.files = Known::yes;
    }
}

}  // namespace

Known IdentifyObex(ObexClient& client, std::string_view target, PhoneIdentity& phone) {
    try {
        client.Connect(target);
    } catch (const ObexRefusal& e) {
        client.Finish();
        // Not found, not acceptable and not implemented. Others, like unauthorized or busy, can change.
        return e.status == 0xc4 || e.status == 0xc6 || e.status == 0xd1 ? Known::no : Known::unknown;
    }
    // A service that doesn't know about targets accepts any, and then doesn't name it.
    const bool named = client.TargetNamed();
    if (named && target == obexSyncMlTarget) phone.can.sync = Known::yes;
    if (named && target == obexFilesTarget) {
        phone.can.files = Known::yes;
        try {
            ReadCapability(client.Get("x-obex/capability"), phone);
        } catch (const ObexRefusal&) {
        }
    }
    client.Finish();
    return named ? Known::yes : Known::unknown;
}

}  // namespace frondSync
