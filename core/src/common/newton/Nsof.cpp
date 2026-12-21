#include "Nsof.h"

#include <algorithm>
#include <limits>
#include <unordered_map>

namespace frondNewton {
namespace {
using Kind = Nsof::Kind;
using Id = Nsof::Id;
constexpr size_t maxNodes = 65536;
constexpr unsigned maxDepth = 128;
constexpr size_t maxBytes = 32 * 1024 * 1024;

bool isPrecedent(Kind kind) {
    return (kind >= Kind::binary && kind <= Kind::string) || kind == Kind::rectangle;
}

bool equalKey(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
    for (size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

void appendUtf8(std::string& out, uint32_t code) {
    if (code < 0x80) {
        out.push_back(char(code));
    } else if (code < 0x800) {
        out.push_back(char(0xc0 | (code >> 6)));
        out.push_back(char(0x80 | (code & 0x3f)));
    } else if (code < 0x10000) {
        out.push_back(char(0xe0 | (code >> 12)));
        out.push_back(char(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(char(0x80 | (code & 0x3f)));
    } else {
        out.push_back(char(0xf0 | (code >> 18)));
        out.push_back(char(0x80 | ((code >> 12) & 0x3f)));
        out.push_back(char(0x80 | ((code >> 6) & 0x3f)));
        out.push_back(char(0x80 | (code & 0x3f)));
    }
}

class Reader {
   public:
    Reader(Nsof& graph, const Bytes& bytes, size_t pos) : pos(pos), graph(graph), bytes(bytes) {}

    bool Read(Id& id, unsigned depth = 0) {
        if (depth >= maxDepth || pos >= bytes.size()) return false;
        const auto kind = static_cast<Kind>(bytes[pos++]);
        if (kind > Kind::rectangle) return false;
        if (kind == Kind::precedent) {
            uint32_t index = 0;
            if (!XLong(index) || index >= precedents.size()) return false;
            id = precedents[index];
            return true;
        }
        if (++objects > maxNodes) return false;
        // Reserve the node before reading its children so references to it can resolve.
        id = graph.Add({});
        if (isPrecedent(kind)) precedents.push_back(id);
        Nsof::Node node;
        node.kind = kind;
        uint32_t count = 0;
        switch (kind) {
            case Kind::immediate:
                if (!XLong(node.immediate)) return false;
                break;
            case Kind::character:
                if (!Number(1, node.immediate)) return false;
                break;
            case Kind::unicode:
                if (!Number(2, node.immediate)) return false;
                break;
            case Kind::binary:
                if (!XLong(count) || !Read(node.type, depth + 1) || !Data(count, node.bytes)) return false;
                break;
            case Kind::array:
            case Kind::plainArray:
            case Kind::frame:
                if (!XLong(count) || count > maxNodes || count > bytes.size() - pos) return false;
                if (kind == Kind::array && !Read(node.type, depth + 1)) return false;
                if (kind == Kind::frame && !Children(count, node.keys, depth)) return false;
                if (!Children(count, node.values, depth)) return false;
                break;
            case Kind::symbol:
                if (!XLong(count) || count > bytes.size() - pos) return false;
                node.text.assign(reinterpret_cast<const char*>(bytes.data() + pos), count);
                pos += count;
                break;
            case Kind::string:
                if (!XLong(count) || (count & 1) || !Data(count, node.bytes)) return false;
                node.text = Utf16(node.bytes);
                break;
            case Kind::rectangle:
                if (!Data(4, node.bytes)) return false;
                break;
            case Kind::nil:
                break;
            case Kind::precedent:
                return false;
        }
        *graph.Get(id) = std::move(node);
        return true;
    }

    size_t pos;

   private:
    bool Number(size_t count, uint32_t& value) {
        if (count > bytes.size() - pos) return false;
        value = 0;
        while (count--) value = (value << 8) | bytes[pos++];
        return true;
    }
    bool XLong(uint32_t& value) {
        return Number(1, value) && (value != 255 || Number(4, value));
    }
    bool Data(size_t count, Bytes& value) {
        if (count > maxBytes || count > bytes.size() - pos) return false;
        value.assign(bytes.begin() + pos, bytes.begin() + pos + count);
        pos += count;
        return true;
    }
    bool Children(size_t count, std::vector<Id>& out, unsigned depth) {
        out.resize(count);
        for (auto& child : out)
            if (!Read(child, depth + 1)) return false;
        return true;
    }

    Nsof& graph;
    const Bytes& bytes;
    std::vector<Id> precedents;
    size_t objects{};
};

class Writer {
   public:
    Writer(const Nsof& graph, Bytes& bytes) : graph(graph), bytes(bytes) {}
    bool Write(Id id, unsigned depth = 0) {
        const auto* node = graph.Get(id);
        if (!node || depth >= maxDepth || bytes.size() >= maxBytes) return false;
        const auto kind = node->kind;
        if (isPrecedent(kind)) {
            const auto [prior, added] = precedents.emplace(id, precedents.size());
            if (!added) {
                bytes.push_back(uint8_t(Kind::precedent));
                XLong(prior->second);
                return true;
            }
        }
        bytes.push_back(uint8_t(kind));
        switch (kind) {
            case Kind::nil:
                return true;
            case Kind::immediate:
                XLong(node->immediate);
                return true;
            case Kind::unicode:
                bytes.push_back(uint8_t(node->immediate >> 8));
                [[fallthrough]];
            case Kind::character:
                bytes.push_back(uint8_t(node->immediate));
                return true;
            case Kind::binary:
                XLong(node->bytes.size());
                return Write(node->type, depth + 1) && Data(node->bytes);
            case Kind::array:
            case Kind::frame:
            case Kind::plainArray:
                XLong(node->values.size());
                if (kind == Kind::array && !Write(node->type, depth + 1)) return false;
                if (kind == Kind::frame &&
                    (node->keys.size() != node->values.size() || !Children(node->keys, depth))) return false;
                return Children(node->values, depth);
            case Kind::symbol:
                if (node->text.size() > maxBytes - bytes.size()) return false;
                XLong(node->text.size());
                bytes.insert(bytes.end(), node->text.begin(), node->text.end());
                return true;
            case Kind::string:
                XLong(node->bytes.size());
                return Data(node->bytes);
            case Kind::rectangle:
                return node->bytes.size() == 4 && Data(node->bytes);
            case Kind::precedent:
                return false;
        }
        return false;
    }

   private:
    void XLong(uint32_t value) {
        if (value < 255) {
            bytes.push_back(uint8_t(value));
        } else {
            bytes.push_back(255);
            AppendWord(bytes, value);
        }
    }
    bool Data(const Bytes& data) {
        if (data.size() > maxBytes - bytes.size()) return false;
        bytes.insert(bytes.end(), data.begin(), data.end());
        return true;
    }
    bool Children(const std::vector<Id>& children, unsigned depth) {
        for (const auto child : children)
            if (!Write(child, depth + 1)) return false;
        return true;
    }

    const Nsof& graph;
    Bytes& bytes;
    std::unordered_map<Id, uint32_t> precedents;
};
}  // namespace

std::string Utf16(const uint8_t* bytes, size_t size) {
    std::string out;
    while (size >= 2) {
        uint32_t code = (uint32_t(bytes[0]) << 8) | bytes[1];
        bytes += 2;
        size -= 2;
        if (!code) break;
        if (code >= 0xd800 && code <= 0xdbff && size >= 2 && bytes[0] >= 0xdc && bytes[0] <= 0xdf) {
            const uint32_t low = (uint32_t(bytes[0]) << 8) | bytes[1];
            code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
            bytes += 2;
            size -= 2;
        } else if (code >= 0xd800 && code <= 0xdfff) {
            code = 0xfffd;
        }
        appendUtf8(out, code);
    }
    return out;
}

std::string Utf16(const Bytes& bytes) { return Utf16(bytes.data(), bytes.size()); }

bool Nsof::Read(const Bytes& bytes, size_t& offset, Id& root) {
    if (offset >= bytes.size() || (bytes[offset] != 1 && bytes[offset] != 2)) return false;
    Nsof graph;
    graph.version = bytes[offset];
    Reader reader(graph, bytes, offset + 1);
    if (!reader.Read(root)) return false;
    offset = reader.pos;
    *this = std::move(graph);
    return true;
}

bool Nsof::Write(Id root, Bytes& bytes, uint8_t version) const {
    if (version != 1 && version != 2) return false;
    Bytes encoded{version};
    Writer writer(*this, encoded);
    if (!writer.Write(root)) return false;
    bytes = std::move(encoded);
    return true;
}

Nsof::Id Nsof::Add(Node node) {
    const auto id = static_cast<Id>(nodes.size());
    nodes.push_back(std::move(node));
    return id;
}

Nsof::Node* Nsof::Get(Id id) { return id < nodes.size() ? &nodes[id] : nullptr; }

const Nsof::Node* Nsof::Get(Id id) const { return id < nodes.size() ? &nodes[id] : nullptr; }

Nsof::Id Nsof::Slot(Id id, std::string_view key) const {
    const auto* node = Get(id);
    if (!node || node->kind != Kind::frame) return missing;
    for (size_t i = 0; i < node->keys.size(); ++i) {
        const auto* tag = Get(node->keys[i]);
        if (tag && tag->kind == Kind::symbol && equalKey(tag->text, key)) return node->values[i];
    }
    return missing;
}

std::optional<int32_t> Nsof::Integer(Id id) const {
    const auto* node = Get(id);
    if (!node || node->kind != Kind::immediate || (node->immediate & 3)) return std::nullopt;
    return static_cast<int32_t>(node->immediate) / 4;
}

std::string Nsof::Text(Id id) const {
    const auto* node = Get(id);
    return node && (node->kind == Kind::string || node->kind == Kind::symbol) ? node->text : std::string{};
}

}  // namespace frondNewton
