#include "SyncMlDoc.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace frondSync {
namespace {

constexpr size_t maxXml = 16u << 20;
constexpr size_t maxElements = 200000;
constexpr int maxDepth = 32;

bool Space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string Trim(const std::string& text) {
    size_t from = 0, to = text.size();
    while (from < to && Space(text[from])) ++from;
    while (to > from && Space(text[to - 1])) --to;
    return text.substr(from, to - from);
}

class Parser {
   public:
    explicit Parser(const std::string& xml) : in(xml) {}

    void Run(SyncMlNode& root) {
        if (in.compare(0, 3, "\xEF\xBB\xBF") == 0) at = 3;
        Misc();
        if (Peek() != '<') throw std::runtime_error("no root element");
        Element(root, 0);
        Misc();
        if (at != in.size()) throw std::runtime_error("text after the root element");
    }

   private:
    char Peek() const { return at < in.size() ? in[at] : '\0'; }
    bool Starts(const char* text) const { return in.compare(at, std::strlen(text), text) == 0; }
    void SkipPast(const char* text) {
        const auto found = in.find(text, at);
        if (found == std::string::npos) throw std::runtime_error("unfinished markup");
        at = found + std::strlen(text);
    }

    // The declaration, comments and white space around the root element.
    void Misc() {
        for (;;) {
            while (at < in.size() && Space(in[at])) ++at;
            if (Starts("<?")) SkipPast("?>");
            else if (Starts("<!--")) SkipPast("-->");
            else return;
        }
    }

    std::string Name() {
        const size_t from = at;
        while (at < in.size() && !Space(in[at]) && !std::strchr("/>=<\"'&", in[at])) ++at;
        if (at == from || at - from > 128) throw std::runtime_error("element name");
        const auto name = in.substr(from, at - from);
        const auto colon = name.rfind(':');
        return colon == std::string::npos ? name : name.substr(colon + 1);
    }

    void Entity(std::string& out) {
        const auto end = in.find(';', at);
        if (end == std::string::npos || end - at > 12) throw std::runtime_error("entity");
        const auto name = in.substr(at + 1, end - at - 1);
        at = end + 1;
        if (name == "amp") out += '&';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "quot") out += '"';
        else if (name == "apos") out += '\'';
        else if (name.size() > 1 && name[0] == '#') {
            const bool hex = name[1] == 'x';
            const auto digits = name.substr(hex ? 2 : 1);
            if (digits.empty() || digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789") != std::string::npos)
                throw std::runtime_error("entity");
            const auto code = std::strtoul(digits.c_str(), nullptr, hex ? 16 : 10);
            if (!code || code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) throw std::runtime_error("entity");
            if (code < 0x80) {
                out += char(code);
            } else if (code < 0x800) {
                out += char(0xc0 | code >> 6);
                out += char(0x80 | (code & 63));
            } else if (code < 0x10000) {
                out += char(0xe0 | code >> 12);
                out += char(0x80 | (code >> 6 & 63));
                out += char(0x80 | (code & 63));
            } else {
                out += char(0xf0 | code >> 18);
                out += char(0x80 | (code >> 12 & 63));
                out += char(0x80 | (code >> 6 & 63));
                out += char(0x80 | (code & 63));
            }
        } else {
            throw std::runtime_error("entity");
        }
    }

    void Element(SyncMlNode& node, int depth) {
        if (depth > maxDepth) throw std::runtime_error("too deep");
        if (++elements > maxElements) throw std::runtime_error("too many elements");
        ++at;
        node.name = Name();
        // Attributes, which may hold '>' in quotes.
        for (;;) {
            while (Space(Peek())) ++at;
            if (Starts("/>")) {
                at += 2;
                return;
            }
            if (Peek() == '>') {
                ++at;
                break;
            }
            Name();
            while (Space(Peek())) ++at;
            if (Peek() != '=') throw std::runtime_error("attribute");
            ++at;
            while (Space(Peek())) ++at;
            const char quote = Peek();
            if (quote != '"' && quote != '\'') throw std::runtime_error("attribute");
            const auto end = in.find(quote, at + 1);
            if (end == std::string::npos) throw std::runtime_error("attribute");
            at = end + 1;
        }
        for (;;) {
            if (at >= in.size()) throw std::runtime_error("unfinished element");
            if (in[at] == '&') {
                Entity(node.text);
            } else if (in[at] != '<') {
                const auto next = std::min(in.find_first_of("<&", at), in.size());
                node.text.append(in, at, next - at);
                at = next;
            } else if (Starts("<![CDATA[")) {
                const auto from = at + 9;
                SkipPast("]]>");
                node.text.append(in, from, at - 3 - from);
            } else if (Starts("<!--")) {
                SkipPast("-->");
            } else if (Starts("<?")) {
                SkipPast("?>");
            } else if (Starts("</")) {
                at += 2;
                if (Name() != node.name) throw std::runtime_error("mismatched end tag");
                while (Space(Peek())) ++at;
                if (Peek() != '>') throw std::runtime_error("end tag");
                ++at;
                return;
            } else if (Starts("<!")) {
                throw std::runtime_error("declaration");
            } else {
                node.children.emplace_back();
                Element(node.children.back(), depth + 1);
            }
        }
    }

    const std::string& in;
    size_t at{0}, elements{0};
};

}  // namespace

const SyncMlNode* SyncMlNode::Find(const char* child) const {
    for (const auto& c : children)
        if (c.name == child) return &c;
    return nullptr;
}

std::string SyncMlNode::Text(const char* path) const {
    const SyncMlNode* node = this;
    const std::string whole = path;
    for (size_t from = 0; node && from <= whole.size();) {
        const auto slash = std::min(whole.find('/', from), whole.size());
        node = node->Find(whole.substr(from, slash - from).c_str());
        from = slash + 1;
    }
    return node ? Trim(node->text) : std::string();
}

bool ParseSyncMlXml(const std::string& xml, SyncMlNode& root, std::string& error) {
    root = {};
    if (xml.size() > maxXml) return error = "The device sent too much sync data.", false;
    try {
        Parser(xml).Run(root);
    } catch (const std::exception& e) {
        root = {};
        error = std::string("The device sent sync data Frond can't read (") + e.what() + ").";
        return false;
    }
    return true;
}

std::string EscapeXml(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (uint8_t(c) >= 0x20 || c == '\r' || c == '\n' || c == '\t') out += c;
    }
    return out;
}

}  // namespace frondSync
