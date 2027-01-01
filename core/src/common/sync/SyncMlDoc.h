#ifndef FROND_SYNC_SYNC_ML_DOC_H
#define FROND_SYNC_SYNC_ML_DOC_H

// A SyncML message as a tree of named elements, read from XML. Attributes and namespace
// prefixes are dropped, as the element names don't clash. The input comes from the guest, so size,
// depth and element count are bounded and a DTD is refused.

#include <string>
#include <vector>

namespace frondSync {

struct SyncMlNode {
    std::string name, text;
    std::vector<SyncMlNode> children;

    const SyncMlNode* Find(const char* child) const;
    // The text of the element at a path like "Target/LocURI", without the space around it; empty when absent.
    std::string Text(const char* path) const;
};

bool ParseSyncMlXml(const std::string& xml, SyncMlNode& root, std::string& error);
std::string EscapeXml(const std::string& text);

}  // namespace frondSync

#endif
