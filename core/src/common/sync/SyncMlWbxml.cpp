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

void DecodeDevInf(const WbxmlNode& node, std::string& xml) {
    const auto name = Name(node.tag, dev);
    if (node.page || name.empty()) return;  // an extension
    xml += '<';
    xml += name;
    xml += '>';
    xml += EscapeXml(node.text);
    for (const auto& child : node.children) DecodeDevInf(child, xml);
    xml += "</";
    xml += name;
    xml += '>';
}

void DecodeNode(const WbxmlNode& node, std::string& xml, bool devInf) {
    const auto name = node.page == 0 ? Name(node.tag, sync) :
                      node.page == 1 ? Name(node.tag, meta) : std::string_view{};
    if (name.empty()) throw std::runtime_error("Unknown SyncML WBXML token.");
    xml += '<';
    xml += name;
    xml += '>';
    // The embedded DevInf is a separate WBXML document, which the merge doesn't use.
    const bool binaryDocument = name == "Data" && node.opaque && !node.text.empty() &&
                                uint8_t(node.text.front()) < 4;
    if (!binaryDocument) {
        xml += EscapeXml(node.text);
    } else if (devInf) {
        WbxmlNode root;
        std::string error;
        if (DecodeWbxml(reinterpret_cast<const uint8_t*>(node.text.data()), node.text.size(), root, error) &&
            !root.page && Name(root.tag, dev) == "DevInf")
            DecodeDevInf(root, xml);
    }
    for (const auto& child : node.children) DecodeNode(child, xml, devInf);
    xml += "</";
    xml += name;
    xml += '>';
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
    std::string xml;
    DecodeNode(root, xml, devInf);
    return xml;
}

}  // namespace frondSync
