#include "SyncMlWbxml.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <string_view>

#include "SyncMlDoc.h"
#include "Wbxml.h"

namespace frondSync {
namespace {

// OMA SyncML 1.1 representation, MetInf and DevInf tokens, in token order from 0x05.
constexpr std::string_view sync[] = {
    "Add", "Alert", "Archive", "Atomic", "Chal", "Cmd", "CmdID", "CmdRef",
    "Copy", "Cred", "Data", "Delete", "Exec", "Final", "Get", "Item",
    "Lang", "LocName", "LocURI", "Map", "MapItem", "Meta", "MsgID", "MsgRef",
    "NoResp", "NoResults", "Put", "Replace", "RespURI", "Results", "Search",
    "Sequence", "SessionID", "SftDel", "Source", "SourceRef", "Status", "Sync",
    "SyncBody", "SyncHdr", "SyncML", "Target", "TargetRef", "", "VerDTD",
    "VerProto", "NumberOfChanges", "MoreData"
};
constexpr std::string_view meta[] = {
    "Anchor", "EMI", "Format", "FreeID", "FreeMem", "Last", "Mark", "MaxMsgSize",
    "Mem", "MetInf", "Next", "NextNonce", "SharedMem", "Size", "Type", "Version", "MaxObjSize"
};
constexpr std::string_view dev[] = {
    "CTCap", "CTType", "DataStore", "DataType", "DevID", "DevInf", "DevTyp",
    "DisplayName", "DSMem", "Ext", "FwV", "HwV", "Man", "MaxGUIDSize", "MaxID",
    "MaxMem", "Mod", "OEM", "ParamName", "PropName", "Rx", "Rx-Pref",
    "SharedMem", "Size", "SourceRef", "SwV", "SyncCap", "SyncType", "Tx", "Tx-Pref",
    "ValEnum", "VerCT", "VerDTD", "XNam", "XVal", "UTC", "SupportNumberOfChanges", "SupportLargeObjs"
};
constexpr uint8_t firstToken = 5;
constexpr uint32_t syncPublicId = 0x0fd3, devPublicId = 0x0fd4;

template <size_t N>
uint8_t Tag(const std::string& name, const std::string_view (&table)[N]) {
    const auto found = std::find(std::begin(table), std::end(table), name);
    return found == std::end(table) ? 0 : uint8_t(found - table + firstToken);
}

template <size_t N>
std::string_view Name(uint8_t tag, const std::string_view (&table)[N]) {
    return tag >= firstToken && size_t(tag - firstToken) < N ? table[tag - firstToken] : std::string_view{};
}

WbxmlNode EncodeNode(const SyncMlNode& node, bool deviceInfo = false) {
    const auto metaTag = deviceInfo ? 0 : Tag(node.name, meta);
    const auto tag = deviceInfo ? Tag(node.name, dev) : metaTag ? metaTag : Tag(node.name, sync);
    if (!tag) throw std::runtime_error("Unknown SyncML element: " + node.name);
    WbxmlNode result(metaTag ? 1 : 0, tag, node.text);
    if (node.name == "Type" && result.text == "application/vnd.syncml-devinf+xml")
        result.text = "application/vnd.syncml-devinf+wbxml";
    if (node.name == "Data" && !node.text.empty()) result.opaque = true;
    for (const auto& child : node.children) {
        if (!deviceInfo && node.name == "Data" && child.name == "DevInf") {
            const auto bytes = EncodeWbxmlDocument(EncodeNode(child, true), devPublicId, 2);
            result.text.assign(bytes.begin(), bytes.end());
            result.opaque = true;
        } else {
            result.children.push_back(EncodeNode(child, deviceInfo));
        }
    }
    return result;
}

// The XML so far. A short document can repeat its string table into a very long one.
class Output {
   public:
    std::string xml;
    unsigned devInfs{0};  // how many more to try

    void Add(std::string_view text) {
        if (text.size() > maxBytes - xml.size()) throw std::runtime_error("The device sent too much sync data.");
        xml += text;
    }
    void Escape(const std::string& text) {
        // In pieces, as escaping makes it up to six times longer.
        for (size_t at = 0; at < text.size(); at += 4096) Add(EscapeXml(text.substr(at, 4096)));
    }
    void Open(std::string_view name) { Add("<"), Add(name), Add(">"); }
    void Close(std::string_view name) { Add("</"), Add(name), Add(">"); }

   private:
    static constexpr size_t maxBytes = 16u << 20;
};

void DecodeDevInf(const WbxmlNode& node, Output& out) {
    const auto name = Name(node.tag, dev);
    if (node.page || name.empty()) return;  // an extension
    out.Open(name);
    out.Escape(node.text);
    for (const auto& child : node.children) DecodeDevInf(child, out);
    out.Close(name);
}

void DecodeNode(const WbxmlNode& node, Output& out) {
    const auto name = node.page == 0 ? Name(node.tag, sync) :
                      node.page == 1 ? Name(node.tag, meta) : std::string_view{};
    if (name.empty()) throw std::runtime_error("Unknown SyncML WBXML token.");
    out.Open(name);
    // The embedded DevInf is a separate WBXML document, which the merge doesn't use.
    const bool binaryDocument = name == "Data" && node.opaque && !node.text.empty() &&
                                uint8_t(node.text.front()) < 4;
    if (!binaryDocument) {
        out.Escape(node.text);
    } else if (out.devInfs) {
        --out.devInfs;
        WbxmlNode root;
        std::string error;
        if (DecodeWbxml(reinterpret_cast<const uint8_t*>(node.text.data()), node.text.size(), root, error) &&
            !root.page && Name(root.tag, dev) == "DevInf")
            DecodeDevInf(root, out);
    }
    for (const auto& child : node.children) DecodeNode(child, out);
    out.Close(name);
}

}  // namespace

std::vector<uint8_t> EncodeSyncMlWbxml(const std::string& xml) {
    SyncMlNode root;
    std::string error;
    if (!ParseSyncMlXml(xml, root, error) || root.name != "SyncML")
        throw std::runtime_error("Could not encode SyncML: " + error);
    return EncodeWbxmlDocument(EncodeNode(root), syncPublicId, 2);
}

std::string DecodeSyncMlWbxml(const std::vector<uint8_t>& bytes, bool devInf) {
    WbxmlNode root;
    std::string error;
    if (!DecodeWbxml(bytes.data(), bytes.size(), root, error) || root.page || Name(root.tag, sync) != "SyncML")
        throw std::runtime_error("Could not decode SyncML: " + error);
    Output out;
    if (devInf) out.devInfs = 4;  // a phone has one
    DecodeNode(root, out);
    return std::move(out.xml);
}

}  // namespace frondSync
