#include "ObexIdentify.h"

#include "SyncMlDoc.h"

namespace frondSync {
namespace {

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
        if (std::find(phone.services.begin(), phone.services.end(), id) == phone.services.end()) phone.services.push_back(id);
        for (auto& c : id)
            if (c >= 'a' && c <= 'z') c -= 32;
        if (id == obexSyncMlTarget) phone.can.sync = Known::yes;
        if (id == "F9EC7BC4-953C-11D2-984E-525400DC9E09") phone.can.files = Known::yes;
    }
}

}  // namespace

bool IdentifyObex(ObexClient& client, std::string_view target, PhoneIdentity& phone) {
    Known* known = target == obexSyncMlTarget ? &phone.can.sync : target == obexFilesTarget ? &phone.can.files : nullptr;
    try {
        client.Connect(target);
    } catch (const ObexRefusal& e) {
        // Not found, not acceptable and not implemented. Others, like unauthorized or busy, can change.
        const bool absent = e.status == 0xc4 || e.status == 0xc6 || e.status == 0xd1;
        if (absent && known && *known == Known::unknown) *known = Known::no;
        return false;
    }
    // A service that doesn't know about targets accepts any, and then doesn't name it.
    if (known && client.TargetNamed()) *known = Known::yes;
    if (target == obexFilesTarget && client.TargetNamed()) {
        try {
            ReadCapability(client.Get("x-obex/capability"), phone);
        } catch (const ObexRefusal&) {
        }
    }
    client.Finish();
    return true;
}

}  // namespace frondSync
