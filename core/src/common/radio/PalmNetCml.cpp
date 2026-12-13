#include "PalmNetCml.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <initializer_list>
#include <string>
#include <utility>

#include "PalmNetProtocol.h"

namespace frondRadio::palmNet {
namespace {

constexpr size_t maxHtmlBytes = 2 * 1024 * 1024;
constexpr size_t maxNodes = 32768;
constexpr size_t maxDepth = 48;
constexpr size_t maxUrlBytes = 4096;
constexpr size_t maxImageUrls = 8;

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

bool IsAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

bool IsName(char c) {
    return IsAlpha(c) || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == ':';
}

std::string Lower(std::string_view text) {
    std::string lower(text);
    for (auto& c : lower)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return lower;
}

std::string_view Trim(std::string_view value) {
    while (!value.empty() && IsSpace(value.front())) value.remove_prefix(1);
    while (!value.empty() && IsSpace(value.back())) value.remove_suffix(1);
    return value;
}

bool In(std::string_view name, std::initializer_list<std::string_view> values) {
    return std::find(values.begin(), values.end(), name) != values.end();
}

void AppendUtf8(std::string& out, unsigned value) {
    if (value == 0 || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) value = 0xfffd;
    if (value <= 0x7f) {
        out += char(value);
    } else if (value <= 0x7ff) {
        out += char(0xc0 | (value >> 6));
        out += char(0x80 | (value & 0x3f));
    } else if (value <= 0xffff) {
        out += char(0xe0 | (value >> 12));
        out += char(0x80 | ((value >> 6) & 0x3f));
        out += char(0x80 | (value & 0x3f));
    } else {
        out += char(0xf0 | (value >> 18));
        out += char(0x80 | ((value >> 12) & 0x3f));
        out += char(0x80 | ((value >> 6) & 0x3f));
        out += char(0x80 | (value & 0x3f));
    }
}

std::string Entities(std::string_view text) {
    static constexpr std::pair<std::string_view, unsigned> entities[] = {
        {"amp", '&'}, {"apos", '\''}, {"gt", '>'}, {"lt", '<'}, {"quot", '"'}, {"nbsp", 0xa0},
        {"copy", 0xa9}, {"reg", 0xae}, {"trade", 0x2122}, {"hellip", 0x2026}, {"ndash", 0x2013},
        {"mdash", 0x2014}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201c}, {"rdquo", 0x201d},
        {"bull", 0x2022}, {"middot", 0xb7}, {"deg", 0xb0}, {"pound", 0xa3}, {"euro", 0x20ac},
        {"cent", 0xa2}, {"times", 0xd7}, {"divide", 0xf7}, {"eacute", 0xe9}, {"Eacute", 0xc9}
    };
    std::string out;
    for (size_t offset = 0; offset < text.size();) {
        if (text[offset] != '&') {
            out += text[offset++];
            continue;
        }
        const auto end = text.substr(offset, 18).find(';');
        if (end == text.npos || end < 2) {
            out += text[offset++];
            continue;
        }
        auto key = text.substr(offset + 1, end - 1);
        unsigned value = 0;
        if (key.front() == '#') {
            key.remove_prefix(1);
            const bool hex = !key.empty() && (key.front() == 'x' || key.front() == 'X');
            if (hex) key.remove_prefix(1);
            const auto parsed = std::from_chars(key.data(), key.data() + key.size(), value, hex ? 16 : 10);
            if (parsed.ec != std::errc{} || parsed.ptr != key.data() + key.size()) value = 0;
        } else {
            for (const auto& [name, code] : entities)
                if (name == key) value = code;
        }
        if (value) {
            AppendUtf8(out, value);
            offset += end + 1;
        } else {
            out += text[offset++];
        }
    }
    return out;
}

unsigned ReadUtf8(std::string_view& text) {
    const auto first = uint8_t(text.front());
    text.remove_prefix(1);
    if (first < 0x80) return first;
    const unsigned tail = first < 0xc2 ? 0 : first < 0xe0 ? 1 : first < 0xf0 ? 2 : first < 0xf5 ? 3 : 0;
    if (!tail || text.size() < tail) return 0xfffd;
    unsigned value = first & (0x7f >> (tail + 1));
    for (unsigned index = 0; index < tail; ++index) {
        const auto byte = uint8_t(text[index]);
        if ((byte & 0xc0) != 0x80) return 0xfffd;
        value = (value << 6) | (byte & 0x3f);
    }
    text.remove_prefix(tail);
    constexpr unsigned minValue[] = {0, 0x80, 0x800, 0x10000};
    return value < minValue[tail] || value > 0x10ffff ? 0xfffd : value;
}

uint8_t PalmChar(unsigned value) {
    if (value == 0xa0) return ' ';
    if (value < 0x100) return value;
    if (value == 0x2018 || value == 0x2019) return '\'';
    if (value == 0x201c || value == 0x201d) return '"';
    if (value == 0x2013 || value == 0x2014) return '-';
    if (value == 0x2022) return 0x95;
    if (value == 0x2026) return 0x85;
    if (value == 0x20ac) return 0x80;
    if (value == 0x2122) return 0x99;
    return '?';
}

struct Node {
    std::string name;
    std::string text;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::vector<size_t> children;

    std::string_view Attr(std::string_view key) const {
        for (const auto& [name, value] : attributes)
            if (name == key) return value;
        return {};
    }

    bool Has(std::string_view key) const {
        return std::any_of(attributes.begin(), attributes.end(),
                           [key](const auto& pair) { return pair.first == key; });
    }
};

bool VoidElement(std::string_view name) {
    return In(name, {"area", "base", "br", "col", "embed", "hr", "img", "input", "link",
                     "meta", "param", "source", "track", "wbr"});
}

bool BlockElement(std::string_view name) {
    return In(name, {"address", "article", "aside", "blockquote", "div", "dl", "fieldset", "footer",
                     "form", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hr", "main", "nav", "ol",
                     "p", "pre", "section", "table", "ul"});
}

bool SkipElement(std::string_view name) { return In(name, {"script", "style", "template", "svg"}); }

class HtmlTree {
   public:
    explicit HtmlTree(std::string_view html) : html(html), lower(Lower(html)) {}

    bool Parse() {
        nodes.emplace_back();
        std::vector<size_t> open{0};
        while (offset < html.size()) {
            if (nodes.size() >= maxNodes || open.size() > maxDepth) return false;
            if (html.compare(offset, 4, "<!--") == 0) {
                const auto end = html.find("-->", offset + 4);
                offset = end == html.npos ? html.size() : end + 3;
                continue;
            }
            if (html.compare(offset, 2, "<!") == 0 || html.compare(offset, 2, "<?") == 0) {
                const auto end = html.find('>', offset + 2);
                offset = end == html.npos ? html.size() : end + 1;
                continue;
            }
            if (html[offset] != '<') {
                const auto end = html.find('<', offset);
                const auto next = end == html.npos ? html.size() : end;
                AddText(open.back(), html.substr(offset, next - offset));
                offset = next;
                continue;
            }

            const size_t start = offset++;
            const bool closing = offset < html.size() && html[offset] == '/';
            if (closing) ++offset;
            if (offset == html.size() || !IsAlpha(html[offset])) {
                AddText(open.back(), html.substr(start, offset - start));
                continue;
            }

            Node node;
            node.name = Name();
            if (closing) {
                const auto end = html.find('>', offset);
                offset = end == html.npos ? html.size() : end + 1;
                Close(open, {node.name});
                continue;
            }

            const bool selfClosing = ReadAttributes(node);
            if (SkipElement(node.name)) {
                if (!selfClosing) SkipRaw(node.name);
                continue;
            }
            if (BlockElement(node.name)) Close(open, {"p"}, {"table", "td", "th"});
            if (node.name == "li") Close(open, {"li"}, {"ul", "ol"});
            if (In(node.name, {"dt", "dd"})) Close(open, {"dt", "dd"}, {"dl"});
            if (node.name == "tr") Close(open, {"tr"}, {"table"});
            if (In(node.name, {"td", "th"})) Close(open, {"td", "th"}, {"tr", "table"});
            if (node.name == "option") Close(open, {"option"}, {"select"});
            if (node.name == "a") Close(open, {"a"});
            if (node.name == "form") Close(open, {"form"});

            if (!selfClosing && In(node.name, {"title", "textarea"})) {
                const auto end = RawEnd(node.name);
                node.text = Entities(html.substr(offset, end - offset));
                offset = end;
                SkipRaw(node.name);
                Add(open.back(), std::move(node));
                continue;
            }
            const bool opens = !selfClosing && !VoidElement(node.name);
            const auto index = Add(open.back(), std::move(node));
            if (opens) open.push_back(index);
        }
        return true;
    }

    std::vector<Node> nodes;

   private:
    size_t Add(size_t parent, Node node) {
        const size_t index = nodes.size();
        nodes[parent].children.push_back(index);
        nodes.push_back(std::move(node));
        return index;
    }

    void AddText(size_t parent, std::string_view text) {
        Node node;
        node.text = Entities(text);
        Add(parent, std::move(node));
    }

    void Close(std::vector<size_t>& open, std::initializer_list<std::string_view> names,
               std::initializer_list<std::string_view> barriers = {}) {
        for (size_t i = open.size() - 1; i > 0; --i) {
            const auto& name = nodes[open[i]].name;
            if (In(name, barriers)) return;
            if (In(name, names)) {
                open.resize(i);
                return;
            }
        }
    }

    std::string Name() {
        const size_t start = offset;
        while (offset < html.size() && IsName(html[offset])) ++offset;
        return lower.substr(start, offset - start);
    }

    void Spaces() {
        while (offset < html.size() && IsSpace(html[offset])) ++offset;
    }

    bool ReadAttributes(Node& node) {
        while (offset < html.size()) {
            Spaces();
            if (offset == html.size()) return false;
            if (html[offset] == '>') {
                ++offset;
                return false;
            }
            if (html.compare(offset, 2, "/>") == 0) {
                offset += 2;
                return true;
            }
            auto key = Name();
            if (key.empty()) {
                ++offset;
                continue;
            }
            Spaces();
            std::string value;
            if (offset < html.size() && html[offset] == '=') {
                ++offset;
                Spaces();
                if (offset < html.size() && (html[offset] == '\'' || html[offset] == '"')) {
                    const char quote = html[offset++];
                    const auto end = html.find(quote, offset);
                    const auto next = end == html.npos ? html.size() : end;
                    value = Entities(html.substr(offset, next - offset));
                    offset = end == html.npos ? next : next + 1;
                } else {
                    const auto start = offset;
                    while (offset < html.size() && !IsSpace(html[offset]) && html[offset] != '>') ++offset;
                    value = Entities(html.substr(start, offset - start));
                }
            }
            if (node.attributes.size() < 64 && !node.Has(key))
                node.attributes.emplace_back(std::move(key), std::move(value));
        }
        return false;
    }

    size_t RawEnd(std::string_view name) const {
        const auto needle = "</" + std::string(name);
        size_t end = lower.find(needle, offset);
        while (end != lower.npos) {
            const auto after = end + needle.size();
            if (after == lower.size() || IsSpace(lower[after]) || lower[after] == '>') return end;
            end = lower.find(needle, after);
        }
        return html.size();
    }

    void SkipRaw(std::string_view name) {
        const auto start = RawEnd(name);
        const auto end = html.find('>', start);
        offset = end == html.npos ? html.size() : end + 1;
    }

    std::string_view html;
    std::string lower;
    size_t offset = 0;
};

unsigned Number(std::string_view value, unsigned fallback, unsigned maximum) {
    value = Trim(value);
    if (value.empty()) return fallback;
    unsigned number;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
    return parsed.ec == std::errc{} ? std::min(number, maximum) : fallback;
}

std::optional<unsigned> Colour(std::string_view value) {
    static constexpr std::pair<std::string_view, unsigned> colours[] = {
        {"black", 0x000000}, {"white", 0xffffff}, {"red", 0xff0000}, {"green", 0x008000},
        {"blue", 0x0000ff}, {"yellow", 0xffff00}, {"purple", 0x800080}, {"gray", 0x808080},
        {"grey", 0x808080}, {"lime", 0x00ff00}, {"maroon", 0x800000}, {"navy", 0x000080},
        {"olive", 0x808000}, {"silver", 0xc0c0c0}, {"teal", 0x008080}, {"aqua", 0x00ffff},
        {"fuchsia", 0xff00ff}, {"orange", 0xffa500}
    };
    const auto lower = Lower(Trim(value));
    for (const auto& [name, colour] : colours)
        if (lower == name) return colour;
    if (lower.empty() || lower.front() != '#') return {};
    const auto hex = std::string_view(lower).substr(1);
    if (hex.size() != 3 && hex.size() != 6) return {};
    unsigned colour;
    const auto parsed = std::from_chars(hex.data(), hex.data() + hex.size(), colour, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != hex.data() + hex.size()) return {};
    if (hex.size() == 6) return colour;
    return ((colour & 0xf00) << 8 | (colour & 0xf0) << 4 | (colour & 0xf)) * 17;
}

std::string_view Style(std::string_view rules, std::string_view property) {
    while (!rules.empty()) {
        const auto end = rules.find(';');
        const auto rule = rules.substr(0, end);
        const auto colon = rule.find(':');
        if (colon != rule.npos && Lower(Trim(rule.substr(0, colon))) == property)
            return Trim(rule.substr(colon + 1));
        if (end == rules.npos) break;
        rules.remove_prefix(end + 1);
    }
    return {};
}

bool IsAbsoluteHttp(std::string_view value) {
    const auto scheme = Lower(value.substr(0, std::min<size_t>(value.size(), 8)));
    return scheme.compare(0, 7, "http://") == 0 || scheme == "https://";
}

std::string EscapeUrl(std::string_view url) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (const auto value : url) {
        const auto c = uint8_t(value);
        if (c <= ' ' || c >= 0x7f || c == '"' || c == '<' || c == '>' || c == '\\') {
            result += '%';
            result += hex[c >> 4];
            result += hex[c & 15];
        } else {
            result += value;
        }
    }
    return result.size() <= maxUrlBytes ? result : std::string();
}

std::string ResolveUrl(std::string_view base, std::string_view ref) {
    ref = Trim(ref);
    if (ref.size() > maxUrlBytes || base.size() > maxUrlBytes) return {};
    if (IsAbsoluteHttp(ref)) return EscapeUrl(ref);
    if (!IsAbsoluteHttp(base) || ref.find(':') < ref.find_first_of("/?#")) return {};
    const auto schemeEnd = base.find(':') + 1;
    const auto authorityEnd = base.find_first_of("/?#", schemeEnd + 2);
    const auto origin = base.substr(0, authorityEnd);
    if (ref.compare(0, 2, "//") == 0) return EscapeUrl(std::string(base.substr(0, schemeEnd)) + std::string(ref));
    base = base.substr(0, base.find('#'));
    if (ref.empty() || ref.front() == '#') return EscapeUrl(std::string(base) + std::string(ref));
    base = base.substr(0, base.find('?'));
    if (ref.front() == '?') return EscapeUrl(std::string(base) + std::string(ref));

    std::string path;
    if (ref.front() == '/') {
        path = ref;
    } else {
        const auto lastSlash = base.find_last_of('/');
        path = lastSlash >= origin.size() && lastSlash != base.npos
                   ? std::string(base.substr(origin.size(), lastSlash + 1 - origin.size()))
                   : "/";
        path += ref;
    }
    const auto suffixStart = path.find_first_of("?#");
    std::string_view rest(path.data(), suffixStart == path.npos ? path.size() : suffixStart);
    rest.remove_prefix(1);
    std::vector<std::string_view> segments;
    while (true) {
        const auto slash = rest.find('/');
        const auto segment = rest.substr(0, slash);
        if (segment == "..") {
            if (!segments.empty()) segments.pop_back();
        } else if (segment != ".") {
            segments.push_back(segment);
        }
        if (slash == rest.npos) {
            if (segment == "." || segment == "..") segments.emplace_back();
            break;
        }
        rest.remove_prefix(slash + 1);
    }
    std::string url(origin);
    for (const auto segment : segments) {
        url += '/';
        url += segment;
    }
    if (suffixStart != path.npos) url += path.substr(suffixStart);
    return EscapeUrl(url);
}

enum class Tag : uint8_t {
    background = 0x01, textColour = 0x02, bold = 0x05, italic = 0x06, underline = 0x07,
    rule = 0x09, heading1 = 0x0a, blockQuote = 0x10, link = 0x11, address = 0x12, strike = 0x13,
    mono = 0x14, subscript = 0x15, superscript = 0x16,
    orderedList = 0x1a, unorderedList = 0x1b, definitionList = 0x1c, listItem = 0x1e,
    definitionTerm = 0x1f, definition = 0x20, form = 0x21, inputText = 0x22, password = 0x23,
    radio = 0x24, checkbox = 0x25, submit = 0x26, reset = 0x27, hidden = 0x28,
    textArea = 0x29, select = 0x2a, option = 0x2c, table = 0x2f, row = 0x30, caption = 0x31,
    cell = 0x32, headingCell = 0x33, image = 0x34,
};

class CmlWriter {
   public:
    explicit CmlWriter(size_t limit) : maxBits(std::min<size_t>(limit, 1024 * 1024) * 8) {}

    void Put(unsigned value, unsigned width) {
        if (!Reserve(width)) return;
        writer.Put(value, width);
    }

    void UIntV(unsigned value) {
        const unsigned width = value == 0 ? 1 : value <= 7 ? 5 : value <= 63 ? 9 : value <= 65535 ? 20 : 36;
        if (Reserve(width)) writer.PutUIntV(value);
    }

    void Open(Tag tag) {
        Put(1, 5);
        Put(uint8_t(tag), 8);
    }

    void End() { Put(0, 5); }

    void Rgb(Tag tag, unsigned colour) {
        Open(tag);
        Put(colour, 24);
    }

    void Char(uint8_t c) {
        if (c >= 'a' && c <= 'z') Put(c - 'a' + 6, 5);
        else if (c == ' ') Put(5, 5);
        else if (c == '\n') Put(3, 5);
        else if (c) {
            Put(2, 5);
            Put(c, 8);
        }
    }

    void String(std::string_view value, size_t maxChars = 4096) {
        for (size_t i = 0; i < maxChars && !value.empty() && Valid(); ++i)
            Char(PalmChar(ReadUtf8(value)));
        End();
    }

    void Align() { Put(0, (8 - bits % 8) % 8); }

    bool Valid() const { return valid; }
    size_t RemainingBytes() const { return (maxBits - bits) / 8; }
    std::vector<uint8_t> Take() { return writer.Take(); }

   private:
    bool Reserve(unsigned width) {
        if (width > maxBits - bits) valid = false;
        if (!valid) return false;
        bits += width;
        return true;
    }

    BitWriter writer;
    size_t maxBits;
    size_t bits = 0;
    bool valid = true;
};

std::string PlainText(const std::vector<Node>& nodes, const Node& node, size_t limit) {
    std::string result = node.text.substr(0, limit);
    for (auto child : node.children) {
        if (result.size() == limit) break;
        result += PlainText(nodes, nodes[child], limit - result.size());
    }
    return result;
}

bool Hidden(const Node& node) {
    return node.Has("hidden") || Lower(Style(node.Attr("style"), "display")) == "none";
}

bool NonContent(std::string_view name) {
    return In(name, {"head", "title", "button", "option", "noscript", "input", "textarea", "select"});
}

std::string DocumentUrl(const std::vector<Node>& nodes, std::string_view pageUrl) {
    for (const auto& node : nodes) {
        if (node.name != "base" || !node.Has("href")) continue;
        auto base = ResolveUrl(pageUrl, node.Attr("href"));
        if (!base.empty()) return base;
        break;
    }
    return std::string(pageUrl);
}

std::string ImageUrl(const Node& node, std::string_view pageUrl) {
    if (node.Attr("src").empty()) return {};
    auto url = ResolveUrl(pageUrl, node.Attr("src"));
    const auto fragment = url.find('#');
    if (fragment != url.npos) url.resize(fragment);
    return url;
}

void CollectImages(const std::vector<Node>& nodes, const Node& node, std::string_view pageUrl,
                   std::vector<std::string>& urls) {
    if (Hidden(node) || NonContent(node.name)) return;
    if (node.name == "img") {
        auto url = ImageUrl(node, pageUrl);
        if (!url.empty() && std::find(urls.begin(), urls.end(), url) == urls.end())
            urls.push_back(std::move(url));
        return;
    }
    for (const auto child : node.children) {
        if (urls.size() == maxImageUrls) return;
        CollectImages(nodes, nodes[child], pageUrl, urls);
    }
}

class Renderer {
   public:
    Renderer(const std::vector<Node>& nodes, std::string_view url, const ImageLoader& loadImage, size_t limit)
        : nodes(nodes), url(url), loadImage(loadImage), writer(limit) {}

    std::optional<std::vector<uint8_t>> Render() {
        std::string title;
        for (const auto& node : nodes) {
            if (node.name != "title") continue;
            title = PlainText(nodes, node, 255);
            break;
        }
        writer.String(Trim(title), 128);
        RenderNode(nodes.front());
        writer.End();
        if (!writer.Valid()) return {};
        return writer.Take();
    }

   private:
    void Text(std::string_view value) {
        while (!value.empty() && writer.Valid()) {
            auto c = PalmChar(ReadUtf8(value));
            if (IsSpace(c) && !preformatted) {
                if (!lineStart) pendingSpace = true;
                continue;
            }
            if (c == '\r') continue;
            FlushSpace();
            writer.Char(c == '\t' ? ' ' : c);
            lineStart = c == '\n';
        }
    }

    void FlushSpace() {
        if (!pendingSpace) return;
        writer.Char(' ');
        pendingSpace = false;
    }

    void Break(bool force = false) {
        pendingSpace = false;
        if (force || !lineStart) writer.Char('\n');
        lineStart = true;
    }

    void Children(const Node& node) {
        for (const auto child : node.children) {
            if (!writer.Valid()) return;
            RenderNode(nodes[child]);
        }
    }

    void RenderNode(const Node& node) {
        const auto& name = node.name;
        if (Hidden(node) || In(name, {"head", "title", "button", "option", "noscript"})) {
            if (name == "button" && inForm && !Hidden(node)) Input(node);
            return;
        }
        if (name.empty()) {
            Text(node.text);
            Children(node);
            return;
        }
        if (name == "br") return Break(true);
        if (name == "hr") {
            Break();
            writer.Open(Tag::rule);
            writer.Put(0, 5);
            return;
        }
        if (name == "img") return Image(node);
        if (name == "input" || name == "textarea" || name == "select") {
            if (inForm) Input(node);
            return;
        }

        const bool block = BlockElement(name);
        if (block) Break();
        if (name == "body") {
            auto bg = Colour(Style(node.Attr("style"), "background-color"));
            if (!bg) bg = Colour(node.Attr("bgcolor"));
            if (bg) writer.Rgb(Tag::background, *bg);
        }
        const auto oldColour = textColour;
        auto colour = Colour(Style(node.Attr("style"), "color"));
        if (!colour && name == "font") colour = Colour(node.Attr("color"));
        if (!colour && name == "body") colour = Colour(node.Attr("text"));
        if (colour && *colour != textColour) {
            FlushSpace();
            writer.Rgb(Tag::textColour, *colour);
            textColour = *colour;
        }

        const bool oldPre = preformatted;
        if (name == "pre") preformatted = true;
        const bool nestedTable = name == "table" && inTable;
        if (nestedTable) ++nestedTables;
        const bool scoped = Open(node);
        Children(node);
        if (nestedTable) --nestedTables;
        if (scoped) {
            writer.End();
            if (name == "form") inForm = false;
            if (name == "table") inTable = false;
            if (name == "tr") inRow = false;
        }
        preformatted = oldPre;
        if (oldColour != textColour) {
            writer.Rgb(Tag::textColour, oldColour);
            textColour = oldColour;
        }
        if (block) Break();
    }

    bool Open(const Node& node) {
        const auto& name = node.name;
        if (In(name, {"b", "strong", "i", "em", "u", "s", "strike", "del", "code", "pre",
                      "tt", "kbd", "samp", "sup", "sub", "address", "blockquote"})) {
            FlushSpace();
            if (In(name, {"b", "strong"})) writer.Open(Tag::bold);
            else if (In(name, {"i", "em"})) writer.Open(Tag::italic);
            else if (name == "u") writer.Open(Tag::underline);
            else if (In(name, {"s", "strike", "del"})) writer.Open(Tag::strike);
            else if (name == "sup") writer.Open(Tag::superscript);
            else if (name == "sub") writer.Open(Tag::subscript);
            else if (name == "address") writer.Open(Tag::address);
            else if (name == "blockquote") writer.Open(Tag::blockQuote);
            else writer.Open(Tag::mono);
            return true;
        }
        if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
            writer.Open(Tag(uint8_t(Tag::heading1) + name[1] - '1'));
            writer.Put(0, 1);
            return true;
        }
        if (name == "a" && node.Has("href")) {
            const auto link = ResolveUrl(url, node.Attr("href"));
            if (link.empty()) return false;
            FlushSpace();
            writer.Open(Tag::link);
            writer.Put(0x20, 10);
            writer.String(link);
            return true;
        }
        if (name == "ol") {
            writer.Open(Tag::orderedList);
            writer.Put(0, 3);
            writer.UIntV(std::max(1u, Number(node.Attr("start"), 1, 65535)));
            return true;
        }
        if (name == "ul") {
            writer.Open(Tag::unorderedList);
            writer.Put(0, 3);
            return true;
        }
        if (name == "dl") {
            writer.Open(Tag::definitionList);
            return true;
        }
        if (In(name, {"li", "dt", "dd"})) {
            pendingSpace = false;
            writer.Open(name == "li" ? Tag::listItem : name == "dt" ? Tag::definitionTerm : Tag::definition);
            lineStart = true;
            return false;
        }
        if (name == "form" && !inForm) return Form(node);
        if (In(name, {"table", "tr", "caption", "td", "th"})) return Table(node);
        return false;
    }

    std::string ControlType(const Node& node) const {
        if (node.name != "input" && node.name != "button") return node.name;
        const auto type = Lower(Trim(node.Attr("type")));
        if (node.name == "button" && type.empty()) return "submit";
        if (In(type, {"email", "tel", "url", "number", "search", ""})) return "text";
        return type;
    }

    bool Control(const Node& node) const {
        return !Hidden(node) && !node.Has("disabled") &&
               In(ControlType(node), {"text", "password", "textarea", "select", "submit", "reset",
                                      "radio", "checkbox", "hidden"});
    }

    unsigned ControlCount(const Node& node) const {
        if (Hidden(node)) return 0;
        if (Control(node)) return 1;
        unsigned count = 0;
        for (const auto child : node.children) count += ControlCount(nodes[child]);
        return count;
    }

    bool Form(const Node& node) {
        const auto action = ResolveUrl(url, node.Attr("action"));
        if (action.empty()) return false;
        inForm = true;
        writer.Open(Tag::form);
        writer.UIntV(std::min(ControlCount(node), 1024u));
        writer.Put(1, 3);
        writer.Put(Lower(node.Attr("method")) == "post", 1);
        writer.String({});
        writer.String(action);
        return true;
    }

    void Input(const Node& node) {
        if (!Control(node)) return;
        const auto type = ControlType(node);
        const auto name = node.Attr("name");
        const auto value = node.Attr("value");
        if (type != "hidden") {
            FlushSpace();
            lineStart = false;
        }
        if (type == "text" || type == "password") {
            writer.Open(type == "text" ? Tag::inputText : Tag::password);
            writer.UIntV(std::max(1u, Number(node.Attr("size"), 15, 64)));
            writer.UIntV(std::max(1u, Number(node.Attr("maxlength"), 128, 1024)));
            writer.Put(3, 2);
            writer.String(name, 128);
            writer.String(value, 1024);
        } else if (type == "textarea") {
            writer.Open(Tag::textArea);
            writer.UIntV(std::max(1u, Number(node.Attr("cols"), 18, 64)));
            writer.UIntV(std::max(1u, Number(node.Attr("rows"), 3, 12)));
            writer.Put(1, 1);
            writer.String(name, 128);
            writer.String(node.text, 1024);
        } else if (type == "checkbox" || type == "radio") {
            writer.Open(type == "checkbox" ? Tag::checkbox : Tag::radio);
            writer.Put(3 | (node.Has("checked") ? 4 : 0), 4);
            writer.String(name, 128);
            writer.String(node.Has("value") ? value : "on", 128);
        } else if (type == "hidden") {
            writer.Open(Tag::hidden);
            writer.Put(3, 2);
            writer.String(name, 128);
            writer.String(value, 1024);
        } else if (type == "submit") {
            const auto text = node.name == "button" ? PlainText(nodes, node, 128) : std::string();
            const auto label = Trim(text);
            writer.Open(Tag::submit);
            writer.Put(2 | !name.empty(), 2);
            if (!name.empty()) writer.String(name, 128);
            writer.String(value.empty() ? (label.empty() ? "Submit" : label) : value, 128);
        } else if (type == "reset") {
            writer.Open(Tag::reset);
            writer.Put(1, 1);
            writer.String(value.empty() ? "Reset" : value, 128);
        } else if (type == "select") {
            Select(node);
        }
    }

    void Options(const Node& node, std::vector<const Node*>& options) {
        for (const auto child : node.children) {
            if (options.size() == 128) return;
            const auto& item = nodes[child];
            if (Hidden(item) || item.Has("disabled")) continue;
            if (item.name == "option") options.push_back(&item);
            if (item.name == "optgroup") Options(item, options);
        }
    }

    void Select(const Node& node) {
        std::vector<const Node*> options;
        Options(node, options);
        if (options.empty()) return;
        writer.Open(Tag::select);
        writer.Put(1 | (node.Has("multiple") ? 2 : 0), 2);
        writer.UIntV(options.size());
        writer.String(node.Attr("name"), 128);
        const bool anySelected = std::any_of(options.begin(), options.end(),
                                             [](const Node* option) { return option->Has("selected"); });
        for (const auto* option : options) {
            const auto label = PlainText(nodes, *option, 128);
            const bool selected = option->Has("selected") || (!anySelected && option == options.front());
            writer.Open(Tag::option);
            writer.Put(2 | selected, 2);
            writer.String(option->Has("value") ? option->Attr("value") : Trim(label), 128);
            writer.String(Trim(label), 128);
        }
        writer.End();
    }

    bool Table(const Node& node) {
        const auto& name = node.name;
        if (nestedTables) return false;
        if (name == "table") {
            inTable = true;
            writer.Open(Tag::table);
            writer.Put(0, 7);
            return true;
        }
        if (!inTable) return false;
        if (name == "caption" && !inRow) {
            writer.Open(Tag::caption);
            writer.Put(0, 1);
            return true;
        }
        if (name == "tr" && !inRow) {
            inRow = true;
            writer.Open(Tag::row);
            writer.Put(0, 1);
            return true;
        }
        if (!inRow || !In(name, {"td", "th"})) return false;
        writer.Open(name == "td" ? Tag::cell : Tag::headingCell);
        const auto rowSpan = std::max(1u, Number(node.Attr("rowspan"), 1, 16));
        const auto colSpan = std::max(1u, Number(node.Attr("colspan"), 1, 16));
        writer.Put(0x0c, 7);
        writer.UIntV(rowSpan);
        writer.UIntV(colSpan);
        return true;
    }

    void Image(const Node& node) {
        if (!loadImage || writer.RemainingBytes() < 32) return Text(node.Attr("alt"));
        auto imageUrl = ImageUrl(node, url);
        if (imageUrl.empty()) return Text(node.Attr("alt"));
        const auto seen = std::find(imageUrls.begin(), imageUrls.end(), imageUrl);
        if (seen == imageUrls.end()) {
            if (imageUrls.size() == maxImageUrls) return Text(node.Attr("alt"));
            imageUrls.push_back(imageUrl);
        }
        const auto image = loadImage(imageUrl);
        if (!image || !image->width || !image->height || image->width > 4096 || image->height > 4096 ||
            image->pixels.size() != size_t(image->width) * image->height * 4)
            return Text(node.Attr("alt"));

        unsigned width = std::min(image->width, 152u);
        unsigned height = std::max(1u, image->height * width / image->width);
        if (height > 96) {
            width = std::max(1u, width * 96 / height);
            height = 96;
        }
        const unsigned rowBytes = 2 * ((width + 15) / 16);
        if (writer.RemainingBytes() < rowBytes * height + 23) return Text(node.Attr("alt"));
        FlushSpace();
        writer.Open(Tag::image);
        writer.Put(1, 8);  // Inline bitmap, aligned to the next byte.
        writer.Align();
        writer.Put(width, 16);
        writer.Put(height, 16);
        writer.Put(rowBytes, 16);
        writer.Put(0, 16);  // Uncompressed, inline pixels and default palette.
        writer.Put(1, 8);
        writer.Put(1, 8);
        writer.Put(0, 16);
        writer.Put(0, 32);
        static constexpr unsigned threshold[4][4] = {
            {8, 136, 40, 168}, {200, 72, 232, 104}, {56, 184, 24, 152}, {248, 120, 216, 88}
        };
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const size_t index = (size_t(y * image->height / height) * image->width +
                                      x * image->width / width) * 4;
                const auto* pixel = image->pixels.data() + index;
                const unsigned grey = (54 * pixel[0] + 183 * pixel[1] + 19 * pixel[2]) / 256;
                const unsigned onWhite = (grey * pixel[3] + 255 * (255 - pixel[3])) / 255;
                writer.Put(onWhite < threshold[y % 4][x % 4], 1);
            }
            writer.Put(0, rowBytes * 8 - width);
        }
        lineStart = false;
    }

    const std::vector<Node>& nodes;
    std::string_view url;
    const ImageLoader& loadImage;
    CmlWriter writer;
    unsigned textColour = 0;
    std::vector<std::string> imageUrls;
    unsigned nestedTables = 0;
    bool pendingSpace = false;
    bool lineStart = true;
    bool preformatted = false;
    bool inForm = false;
    bool inTable = false;
    bool inRow = false;
};

}  // namespace

std::vector<std::string> HtmlImageUrls(std::string_view html, std::string_view pageUrl) {
    if (html.size() > maxHtmlBytes) return {};
    HtmlTree tree(html);
    if (!tree.Parse()) return {};
    std::vector<std::string> urls;
    CollectImages(tree.nodes, tree.nodes.front(), DocumentUrl(tree.nodes, pageUrl), urls);
    return urls;
}

std::optional<std::vector<uint8_t>> HtmlToCml(std::string_view html, std::string_view pageUrl,
                                             const ImageLoader& loadImage, size_t limit) {
    if (html.size() > maxHtmlBytes || !limit) return {};
    HtmlTree tree(html);
    if (!tree.Parse()) return {};
    const auto base = DocumentUrl(tree.nodes, pageUrl);
    return Renderer(tree.nodes, base, loadImage, limit).Render();
}

}  // namespace frondRadio::palmNet
