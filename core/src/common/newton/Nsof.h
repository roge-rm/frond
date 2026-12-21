#ifndef FROND_NEWTON_NSOF_H
#define FROND_NEWTON_NSOF_H

#include <optional>
#include <string_view>

#include "DockProtocol.h"

namespace frondNewton {

// An NSOF object graph. Object IDs, including references back to an enclosing frame,
// stay valid when the node vector grows.
class Nsof {
   public:
    enum class Kind : uint8_t { immediate, character, unicode, binary, array,
                               plainArray, frame, symbol, string, precedent, nil, rectangle };
    using Id = uint32_t;
    static constexpr Id missing = UINT32_MAX;

    struct Node {
        Kind kind{Kind::nil};
        uint32_t immediate{};
        std::string text;
        Bytes bytes;
        std::vector<Id> values, keys;
        Id type{missing};
    };

    bool Read(const Bytes& bytes, size_t& offset, Id& root);
    bool Write(Id root, Bytes& bytes, uint8_t version) const;
    Id Add(Node node);
    Node* Get(Id id);
    const Node* Get(Id id) const;
    Id Slot(Id id, std::string_view key) const;
    std::optional<int32_t> Integer(Id id) const;
    std::string Text(Id id) const;
    uint8_t Version() const { return version; }

   private:
    std::vector<Node> nodes;
    uint8_t version{};
};

std::string Utf16(const uint8_t* bytes, size_t size);
std::string Utf16(const Bytes& bytes);

}  // namespace frondNewton
#endif
