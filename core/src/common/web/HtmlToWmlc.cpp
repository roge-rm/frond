#include "HtmlToWmlc.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <optional>

#include "WebText.h"

namespace frondWeb {

namespace {

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
bool IsLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
char LowerChar(char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; }

std::string Lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) c = LowerChar(c);
    return out;
}

bool Blank(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](char c) { return IsSpace(c); });
}

// Whitespace runs to one space, trimmed, cut to at most max bytes on a character boundary.
std::string Collapse(std::string_view text, size_t max) {
    std::string out;
    for (char c : text) {
        if (IsSpace(c)) {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
        } else {
            out.push_back(c);
        }
        if (out.size() > max) break;
    }
    if (out.size() > max) {
        // Cut on a character boundary.
        size_t end = max;
        while (end > 0 && (uint8_t(out[end]) & 0xc0) == 0x80) --end;
        out.resize(end);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// ---------------------------------------------------------------------------------------------
// Tokenizer: text, start tags, end tags and the raw text of script, style, title and textarea.
// Comments, doctypes and processing instructions are skipped. Every step moves forward.

struct Token {
    enum class Kind { text, start, end, raw };
    Kind kind{Kind::text};
    std::string name;  // lowercase
    std::vector<std::pair<std::string, std::string>> attributes;
    std::string text;
    bool selfClosing{false};

    const std::string* Attribute(std::string_view key) const {
        for (const auto& [name, value] : attributes)
            if (name == key) return &value;
        return nullptr;
    }
    std::string Get(std::string_view key) const {
        const auto* value = Attribute(key);
        return value ? *value : std::string();
    }
};

constexpr size_t maxAttributes = 64, maxValue = 4096, maxName = 32;

class Tokenizer {
   public:
    Tokenizer(std::string_view input, bool xml) : in(input), xml(xml) {}

    bool Next(Token& token) {
        token.attributes.clear();
        token.text.clear();
        token.name.clear();
        token.selfClosing = false;
        if (!rawName.empty()) return Raw(token);
        while (at < in.size()) {
            if (in[at] != '<') {
                const auto end = std::min(in.find('<', at), in.size());
                token.kind = Token::Kind::text;
                token.text = DecodeEntities(in.substr(at, end - at), false);
                at = end;
                return true;
            }
            const char next = at + 1 < in.size() ? in[at + 1] : '\0';
            if (next == '!') {
                if (in.compare(at, 4, "<!--") == 0) {
                    const auto end = in.find("-->", at + 4);
                    at = end == in.npos ? in.size() : end + 3;
                } else if (xml && in.compare(at, 9, "<![CDATA[") == 0) {
                    const auto end = in.find("]]>", at + 9);
                    token.kind = Token::Kind::text;
                    token.text = std::string(in.substr(at + 9, (end == in.npos ? in.size() : end) - at - 9));
                    at = end == in.npos ? in.size() : end + 3;
                    return true;
                } else {
                    SkipPast('>');
                }
                continue;
            }
            if (next == '?') {
                SkipPast('>');
                continue;
            }
            if (next == '/') {
                if (at + 2 < in.size() && IsLetter(in[at + 2])) {
                    at += 2;
                    token.kind = Token::Kind::end;
                    token.name = Name();
                    SkipPast('>');
                    return true;
                }
                SkipPast('>');
                continue;
            }
            if (IsLetter(next)) {
                ++at;
                token.kind = Token::Kind::start;
                token.name = Name();
                Attributes(token);
                if (!xml && (token.name == "script" || token.name == "style" || token.name == "title" ||
                             token.name == "textarea" || token.name == "xmp" || token.name == "iframe" ||
                             token.name == "noembed" || token.name == "plaintext"))
                    rawName = token.name;
                return true;
            }
            // A '<' that starts nothing is text.
            const auto end = std::min(in.find('<', at + 1), in.size());
            token.kind = Token::Kind::text;
            token.text = DecodeEntities(in.substr(at, end - at), false);
            at = end;
            return true;
        }
        return false;
    }

   private:
    void SkipPast(char c) {
        const auto end = in.find(c, at);
        at = end == in.npos ? in.size() : end + 1;
    }

    std::string Name() {
        const auto start = at;
        while (at < in.size() && !IsSpace(in[at]) && in[at] != '/' && in[at] != '>') ++at;
        return Lower(in.substr(start, std::min(at - start, maxName)));
    }

    void Attributes(Token& token) {
        while (at < in.size()) {
            while (at < in.size() && (IsSpace(in[at]) || in[at] == '/')) {
                if (in[at] == '/' && at + 1 < in.size() && in[at + 1] == '>') token.selfClosing = true;
                ++at;
            }
            if (at >= in.size()) return;
            if (in[at] == '>') {
                ++at;
                return;
            }
            const auto nameStart = at++;
            while (at < in.size() && !IsSpace(in[at]) && in[at] != '/' && in[at] != '>' && in[at] != '=') ++at;
            auto name = Lower(in.substr(nameStart, std::min(at - nameStart, maxName)));
            while (at < in.size() && IsSpace(in[at])) ++at;
            std::string_view value;
            if (at < in.size() && in[at] == '=') {
                ++at;
                while (at < in.size() && IsSpace(in[at])) ++at;
                if (at < in.size() && (in[at] == '"' || in[at] == '\'')) {
                    const auto quote = in[at++];
                    const auto end = std::min(in.find(quote, at), in.size());
                    value = in.substr(at, end - at);
                    at = std::min(end + 1, in.size());
                } else {
                    const auto start = at;
                    while (at < in.size() && !IsSpace(in[at]) && in[at] != '>') ++at;
                    value = in.substr(start, at - start);
                }
            }
            if (token.attributes.size() < maxAttributes && !token.Attribute(name))
                token.attributes.emplace_back(std::move(name), DecodeEntities(value.substr(0, maxValue), true));
        }
    }

    // The text up to rawName's end tag, which is left for the next call.
    bool Raw(Token& token) {
        token.kind = Token::Kind::raw;
        token.name = rawName;
        size_t end = in.size();
        if (rawName != "plaintext") {
            for (auto look = in.find("</", at); look != in.npos; look = in.find("</", look + 2)) {
                const auto after = look + 2 + rawName.size();
                if (after > in.size()) break;
                if (Lower(in.substr(look + 2, rawName.size())) != rawName) continue;
                if (after == in.size() || IsSpace(in[after]) || in[after] == '/' || in[after] == '>') {
                    end = look;
                    break;
                }
            }
        }
        const auto text = in.substr(at, end - at);
        token.text = rawName == "title" || rawName == "textarea" ? DecodeEntities(text, false) : std::string(text);
        at = end;
        rawName.clear();
        return true;
    }

    std::string_view in;
    size_t at{0};
    bool xml;
    std::string rawName;
};

// ---------------------------------------------------------------------------------------------
// Deck parts: one card per part, its content in paragraphs. Styles sit outside links, inputs
// outside both, and a form sits in one paragraph. A part ends at a line break once it is past
// the part size (twice that inside a form, which is then opened again with its hidden fields),
// with a "More" link to the next one.

enum Style : uint8_t { bold = 1, italic = 2, underline = 4, large = 8, little = 16 };
constexpr uint8_t styleTags[] = {wml::b, wml::i, wml::u, wml::big, wml::small};

struct FormInfo {
    bool post{false};
    std::string action;
};

class Builder {
   public:
    Builder(std::string_view partUrl, const WmlcLimits& limits) : partUrl(partUrl), limits(limits) {}

    void SetTitle(std::string text) {
        if (title.empty()) title = std::move(text);
    }
    const std::string& Title() const { return title; }

    // Text with whitespace collapsed, or kept as it is in pre.
    void Text(std::string_view text, uint8_t style, const std::string& link, bool pre) {
        if (done) return;
        for (size_t i = 0; i < text.size(); ++i) {
            const char c = text[i];
            if (pre) {
                if (c == '\n') {
                    LineBreak(true);
                } else if (c == '\t' || c == ' ') {
                    // Spaces that Blazer would fold become no-break spaces.
                    for (int n = c == '\t' ? 4 : 1; n > 0; --n) {
                        const bool fold = !lineContent || lastSpace;
                        Append(fold ? "\xc2\xa0" : " ", style, link);
                        lastSpace = !fold;
                    }
                } else if (c != '\r' && c != '\f') {
                    Append(std::string_view(&text[i], 1), style, link);
                    lastSpace = false;
                }
                continue;
            }
            if (IsSpace(c)) {
                if (lineContent) pendingSpace = true;
                continue;
            }
            size_t end = i + 1;
            while (end < text.size() && !IsSpace(text[end])) ++end;
            // Very long words go in pieces, so parts can still end between them.
            if (end - i > 1024) {
                end = i + 1024;
                while (end > i + 1 && (uint8_t(text[end]) & 0xc0) == 0x80) --end;
            }
            Append(text.substr(i, end - i), style, link);
            i = end - 1;
        }
    }

    void LineBreak(bool hard) {
        if (done) return;
        pendingSpace = false;
        separator = false;
        lastSpace = false;
        // Breaks wait for the next content, so none end a paragraph; a hard one on an empty
        // line makes one blank line at most.
        if (lineContent) {
            Flush();
            lineContent = false;
            breaks = 1;
        } else if (hard && breaks == 1) {
            breaks = 2;
        }
        Check();
    }

    void ParaBreak() {
        if (done) return;
        if (formWanted) return LineBreak(false);
        pendingSpace = false;
        separator = false;
        Flush();
        if (inP) {
            CloseAll();
            inP = false;
        }
        lineContent = false;
        lastSpace = false;
        breaks = 0;
        Check();
    }

    // An img inline with the text, in the current style and link. False when the part already
    // has its share of images, or the page was cut short.
    bool Image(const std::string& src, const std::string& alt, uint8_t style, const std::string& link) {
        if (done) return false;
        if (partImages >= limits.maxImages) return false;
        if (separator || pendingSpace) Append({}, style, link);
        Flush();
        if (!Ready()) return false;
        if (partImages >= limits.maxImages) return false;
        WriteBreaks();
        if (style != openStyle) {
            CloseLink();
            CloseStyles();
            for (int bit = 0; bit < 5; ++bit)
                if (style & (1 << bit)) body.Open(styleTags[bit]);
            openStyle = style;
        }
        if (link != openLink) {
            CloseLink();
            if (!link.empty()) body.Open(wml::a, {{wml::href, link}});
            openLink = link;
        }
        Wmlc::Attributes attributes{{wml::src, src}};
        if (!alt.empty()) attributes.emplace_back(wml::alt, alt);
        body.Empty(wml::img, attributes);
        ++partImages;
        if (images.size() < 1000) images.push_back(src);
        lineContent = true;
        lastSpace = false;
        Check();
        return true;
    }

    // " | " before the next text on this line, for table cells.
    void CellSeparator() { separator = lineContent; }

    void Rule() {
        ParaBreak();
        if (!Ready()) return;
        body.Empty(wml::hr);
        ParaBreak();
    }

    // A form control, already encoded; hidden ones are written again when the form reopens.
    void Field(const std::string& bytes, bool hidden) {
        if (done) return;
        if (pendingSpace && !hidden) {
            pendingSpace = false;
            Append(" ", 0, {});
        }
        separator = false;
        if (!Ready()) return;
        Flush();
        WriteBreaks();
        CloseLink();
        CloseStyles();
        body.Raw(bytes);
        if (hidden) hiddenFields += bytes;
        else lineContent = true;
        Check();
    }

    void SetForm(const FormInfo* info) {
        if (done) return;
        Flush();
        if (formOpen) {
            CloseLink();
            CloseStyles();
            body.Close();
            formOpen = false;
        }
        formWanted = info != nullptr;
        hiddenFields.clear();
        if (info) form = *info;
    }

    WmlcPages Finish() {
        if (!done) {
            Flush();
            if (parts.empty() && body.Size() <= 4) {
                Ready();
                body.Text("This page has no text.");
            }
            CloseAll();
            EndPart();
        }
        WmlcPages out;
        out.title = title;
        out.parts = std::move(parts);
        out.cut = cut;
        out.images = std::move(images);
        return out;
    }

   private:
    void Append(std::string_view text, uint8_t style, const std::string& link) {
        if (done) return;
        if (separator) {
            separator = false;
            pendingSpace = false;
            AppendRun(" | ", 0, {});
        }
        if (pendingSpace) {
            pendingSpace = false;
            // The space goes with the text before it when this text continues it, or when it is
            // neither a link nor underlined.
            if (!pending.empty() && ((link == pendingLink && style == pendingStyle) ||
                                     (pendingLink.empty() && !(pendingStyle & underline))))
                pending.push_back(' ');
            else AppendRun(" ", uint8_t(style & ~underline), {});
        }
        AppendRun(text, style, link);
    }

    void AppendRun(std::string_view text, uint8_t style, const std::string& link) {
        if (!pending.empty() && (style != pendingStyle || link != pendingLink)) Flush();
        if (pending.empty() && !Ready()) return;
        pending += text;
        pendingStyle = style;
        pendingLink = link;
        lineContent = true;
        if (pending.size() >= 2048) Flush();
    }

    void Flush() {
        if (pending.empty()) return;
        if (!Ready()) {
            pending.clear();
            return;
        }
        WriteBreaks();
        if (pendingStyle != openStyle) {
            CloseLink();
            CloseStyles();
            for (int bit = 0; bit < 5; ++bit)
                if (pendingStyle & (1 << bit)) body.Open(styleTags[bit]);
            openStyle = pendingStyle;
        }
        if (pendingLink != openLink) {
            CloseLink();
            if (!pendingLink.empty()) body.Open(wml::a, {{wml::href, pendingLink}});
            openLink = pendingLink;
        }
        body.Text(pending);
        pending.clear();
        // A page that never breaks a line still gets cut into parts.
        if (body.Size() >= limits.partSize * 2) splitWanted = true;
    }

    void WriteBreaks() {
        if (!breaks) return;
        CloseLink();
        for (; breaks > 0; --breaks) body.Empty(wml::br);
    }

    void CloseLink() {
        if (openLink.empty()) return;
        body.Close();
        openLink.clear();
    }
    void CloseStyles() {
        for (int bit = 0; bit < 5; ++bit)
            if (openStyle & (1 << bit)) body.Close();
        openStyle = 0;
    }
    void CloseAll() {
        CloseLink();
        CloseStyles();
        if (formOpen) body.Close();
        formOpen = false;
        if (inP) body.Close();
        inP = false;
    }

    void Check() {
        const auto size = body.Size();
        if (size >= limits.partSize && (!formWanted || size >= limits.partSize * 2)) splitWanted = true;
    }

    // Opens the paragraph and form that content goes in, first starting a new part if one is
    // due. False once the page has been cut short.
    bool Ready() {
        if (done) return false;
        if (splitWanted) Split();
        if (done) return false;
        if (!inP) {
            body.Open(wml::p);
            inP = true;
        }
        if (formWanted && !formOpen) {
            body.Open(wml::form, {{form.post ? wml::methodPost : wml::methodGet, {}}, {wml::href, form.action}});
            body.Raw(hiddenFields);
            formOpen = true;
        }
        return true;
    }

    void Split() {
        splitWanted = false;
        const std::string keep = pending;
        pending.clear();
        CloseAll();
        if (partUrl.empty() || parts.size() + 2 > limits.maxParts) {
            body.Open(wml::p).Open(wml::i).Text("The rest of this page is too long to show.").Close().Close();
            EndPart();
            done = true;
            cut = true;
            return;
        }
        body.Open(wml::p).Open(wml::a, {{wml::href, std::string(partUrl) + std::to_string(parts.size() + 2)}})
            .Text("More")
            .Close()
            .Close();
        EndPart();
        pending = keep;
        lineContent = !pending.empty();
        breaks = 0;
    }

    void EndPart() {
        Wmlc deck;
        std::string cardTitle = title.empty() ? std::string("Page") : title;
        if (!parts.empty()) cardTitle += " (" + std::to_string(parts.size() + 1) + ")";
        deck.Open(wml::deck)
            .Open(wml::card, {{wml::id, "p" + std::to_string(parts.size() + 1)}, {wml::title, cardTitle}})
            .Raw(body.Body())
            .Close()
            .Close();
        parts.push_back(deck.Take());
        body = Wmlc();
        partImages = 0;
    }

    std::string partUrl;
    WmlcLimits limits;
    std::string title;
    std::vector<std::string> parts;
    Wmlc body;  // the current part's card content

    bool inP{false}, formOpen{false}, formWanted{false};
    FormInfo form;
    std::string hiddenFields;
    uint8_t openStyle{0};
    std::string openLink;

    std::string pending;  // text not yet written, all in one style and link
    uint8_t pendingStyle{0};
    std::string pendingLink;

    bool lineContent{false}, pendingSpace{false}, separator{false}, lastSpace{false};
    int breaks{0};  // line breaks waiting for content
    bool splitWanted{false}, done{false}, cut{false};
    size_t partImages{0};
    std::vector<std::string> images;
};

// ---------------------------------------------------------------------------------------------
// HTML to the builder. Nesting is kept as counters, so mismatched or unclosed tags can't break
// the output; elements whose content can't be shown are skipped up to their end tag.

std::string Marked(const std::string& name) {
    return name.empty() ? name : std::string(checkableMark) + name;
}

bool AnyOf(std::string_view name, std::initializer_list<const char*> names) {
    for (const char* n : names)
        if (name == n) return true;
    return false;
}

class HtmlConverter {
   public:
    HtmlConverter(const Url& base, std::string_view partUrl, const WmlcLimits& limits)
        : base(base), out(partUrl, limits) {}

    WmlcPages Run(std::string_view html) {
        Tokenizer tokens(html, false);
        Token token;
        while (tokens.Next(token)) {
            switch (token.kind) {
                case Token::Kind::text: Text(token.text); break;
                case Token::Kind::start: Start(token); break;
                case Token::Kind::end: End(token.name); break;
                case Token::Kind::raw: Raw(token); break;
            }
        }
        EndControls();
        EndLink();
        if (inForm) out.SetForm(nullptr);
        if (out.Title().empty()) out.SetTitle(base.host);
        return out.Finish();
    }

    WmlcPages Plain(std::string_view text) {
        out.SetTitle(base.host);
        out.Text(text, 0, {}, true);
        return out.Finish();
    }

   private:
    uint8_t CurrentStyle() const {
        return uint8_t((bolds > 0 || thBold ? bold : 0) | (italics > 0 ? italic : 0) | (underlines > 0 ? underline : 0) |
                       (bigs > 0 ? large : 0) | (smalls > 0 ? little : 0));
    }

    void Text(const std::string& text) {
        if (skip) return;
        if (inHead) {
            if (Blank(text)) return;
            inHead = false;
        }
        if (inSelect) {
            if (inOption && !options.empty() && options.back().label.size() < 200) options.back().label += text;
            return;
        }
        if (inButton) {
            if (buttonLabel.size() < 200) buttonLabel += text;
            return;
        }
        out.Text(text, CurrentStyle(), link, pres > 0);
        if (!link.empty() && !Blank(text)) linkShown = true;
    }

    void Raw(const Token& token) {
        if (skip) return;
        if (token.name == "title") {
            out.SetTitle(Collapse(token.text, 60));
        } else if (token.name == "textarea") {
            if (inForm && !textareaName.empty()) {
                Wmlc field;
                field.Empty(wml::input, {{wml::typeText, {}}, {wml::name, textareaName}, {wml::value, Collapse(token.text, 1024)}});
                out.Field(field.Body(), false);
            }
            textareaName.clear();
        } else if (token.name == "plaintext" || token.name == "xmp") {
            out.Text(token.text, CurrentStyle(), link, true);
        }
        // script, style, iframe and noembed are dropped.
    }

    std::string Resolve(std::string_view reference) const {
        const auto trimmed = Collapse(reference, 2048);
        if (trimmed.empty() || trimmed[0] == '#') return {};
        const auto url = base.Resolve(trimmed);
        if (!url) return {};
        auto text = url->Text();
        return text.size() <= 1024 ? text : std::string();
    }

    void Start(const Token& t) {
        const auto& name = t.name;
        if (skip) {
            if (name == skipName && !t.selfClosing) ++skip;
            return;
        }
        if (AnyOf(name, {"svg", "math", "template", "video", "audio", "canvas", "object", "applet", "map", "datalist",
                         "picture"}) &&
            !t.selfClosing) {
            skip = 1;
            skipName = name;
            return;
        }
        if (AnyOf(name, {"head"})) {
            inHead = true;
            return;
        }
        if (AnyOf(name, {"title", "base", "meta", "link", "style", "script", "noscript"})) {
            if (name == "base" && !baseSet) {
                if (auto url = base.Resolve(t.Get("href"))) base = *url;
                baseSet = true;
            } else if (name == "meta" && Lower(t.Get("http-equiv")) == "refresh") {
                Refresh(t.Get("content"));
            }
            return;
        }
        inHead = false;
        if (inSelect) {
            if (name == "option") {
                inOption = true;
                if (options.size() < 200) options.push_back({t.Attribute("value") != nullptr, t.Get("value"), {},
                                                             t.Attribute("selected") != nullptr});
                return;
            }
            if (name == "optgroup") return;
            EndControls();
        }
        if (inButton && AnyOf(name, {"input", "select", "textarea", "button", "form"})) EndControls();

        if (name == "a") {
            EndLink();
            link = Resolve(t.Get("href"));
            linkShown = linkImage = false;
        } else if (AnyOf(name, {"b", "strong"})) {
            ++bolds;
        } else if (AnyOf(name, {"i", "em", "cite", "var", "dfn"})) {
            ++italics;
        } else if (AnyOf(name, {"u", "ins"})) {
            ++underlines;
        } else if (name == "big") {
            ++bigs;
        } else if (name == "small") {
            ++smalls;
        } else if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
            out.ParaBreak();
            ++bolds;
            if (name[1] <= '2') ++bigs;
        } else if (name == "br") {
            out.LineBreak(true);
        } else if (name == "hr") {
            out.Rule();
        } else if (name == "pre" || name == "listing") {
            out.ParaBreak();
            ++pres;
        } else if (AnyOf(name, {"p", "blockquote", "center", "address", "figure", "fieldset"})) {
            out.ParaBreak();
        } else if (AnyOf(name, {"div", "header", "footer", "nav", "section", "article", "aside", "main", "details",
                                "summary", "legend", "figcaption", "caption", "dt", "frameset", "noframes"})) {
            out.LineBreak(false);
        } else if (AnyOf(name, {"ul", "ol", "dir", "menu", "dl"})) {
            if (lists.empty()) out.ParaBreak();
            else out.LineBreak(false);
            int start = 1;
            const auto value = t.Get("start");
            if (!value.empty()) start = std::clamp(std::atoi(value.c_str()), -100000, 100000);
            lists.push_back({name == "ol", start});
        } else if (name == "li") {
            out.LineBreak(false);
            const size_t depth = lists.empty() ? 0 : std::min<size_t>(lists.size() - 1, 4);
            std::string mark;
            for (size_t i = 0; i < depth; ++i) mark += "\xc2\xa0\xc2\xa0";
            if (!lists.empty() && lists.back().ordered) mark += std::to_string(lists.back().counter++) + ". ";
            else mark += "\xe2\x80\xa2 ";
            out.Text(mark, 0, {}, true);
        } else if (name == "dd") {
            out.LineBreak(false);
            out.Text("\xc2\xa0\xc2\xa0", 0, {}, true);
        } else if (name == "table") {
            ++tables;
            thBold = false;
            out.ParaBreak();
        } else if (name == "tr") {
            thBold = false;
            out.LineBreak(false);
        } else if (name == "td" || name == "th") {
            thBold = name == "th";
            out.CellSeparator();
        } else if (name == "img") {
            Image(t);
        } else if (name == "frame") {
            const auto target = Resolve(t.Get("src"));
            if (!target.empty()) {
                out.ParaBreak();
                auto label = Collapse(t.Get("title"), 40);
                if (label.empty()) label = Collapse(t.Get("name"), 40);
                if (label.empty()) label = target;
                out.Text("Frame: ", 0, {}, false);
                out.Text(label, 0, target, false);
                out.ParaBreak();
            }
        } else if (name == "form") {
            StartForm(t);
        } else if (name == "input") {
            Input(t);
        } else if (name == "select") {
            if (!inForm || t.selfClosing) {
                skip = t.selfClosing ? 0 : 1;
                skipName = name;
                return;
            }
            inSelect = true;
            inOption = false;
            options.clear();
            selectName = t.Get("name");
            selectMultiple = t.Attribute("multiple") != nullptr;
        } else if (name == "textarea") {
            textareaName = t.Get("name");
        } else if (name == "button") {
            if (!inForm) return;
            auto type = Lower(t.Get("type"));
            if (type.empty()) type = "submit";
            if (type != "submit" && type != "reset") {
                skip = 1;
                skipName = name;
                return;
            }
            inButton = true;
            buttonReset = type == "reset";
            buttonName = t.Get("name");
            buttonValue = t.Get("value");
            buttonLabel.clear();
        }
    }

    void End(const std::string& name) {
        if (skip) {
            if (name == skipName) --skip;
            return;
        }
        if (name == "head") {
            inHead = false;
            return;
        }
        if (inSelect) {
            if (name == "option") inOption = false;
            if (name == "select" || name == "form") EndControls();
            if (name != "form") return;
        }
        if (inButton && (name == "button" || name == "form")) EndControls();

        const auto down = [](int& counter) {
            if (counter > 0) --counter;
        };
        if (name == "a") {
            EndLink();
        } else if (AnyOf(name, {"b", "strong"})) {
            down(bolds);
        } else if (AnyOf(name, {"i", "em", "cite", "var", "dfn"})) {
            down(italics);
        } else if (AnyOf(name, {"u", "ins"})) {
            down(underlines);
        } else if (name == "big") {
            down(bigs);
        } else if (name == "small") {
            down(smalls);
        } else if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
            down(bolds);
            if (name[1] <= '2') down(bigs);
            out.ParaBreak();
        } else if (name == "pre" || name == "listing") {
            down(pres);
            out.ParaBreak();
        } else if (AnyOf(name, {"p", "blockquote", "center", "address", "figure", "fieldset"})) {
            out.ParaBreak();
        } else if (AnyOf(name, {"div", "header", "footer", "nav", "section", "article", "aside", "main", "details",
                                "summary", "legend", "figcaption", "caption", "dt", "dd", "li", "tr", "noframes"})) {
            if (name == "tr") thBold = false;
            out.LineBreak(false);
        } else if (AnyOf(name, {"ul", "ol", "dir", "menu", "dl"})) {
            if (!lists.empty()) lists.pop_back();
            if (lists.empty()) out.ParaBreak();
            else out.LineBreak(false);
        } else if (name == "table") {
            down(tables);
            thBold = false;
            out.ParaBreak();
        } else if (name == "th") {
            thBold = false;
        } else if (name == "form") {
            EndForm();
        }
    }

    void Image(const Token& t) {
        const auto alt = Collapse(t.Get("alt"), 60);
        // Web addresses only, and no tracking pixels or spacers going by their stated size.
        const auto src = Resolve(t.Get("src"));
        const auto width = t.Get("width"), height = t.Get("height");
        const bool tiny = (!width.empty() && std::atoi(width.c_str()) <= 2) || (!height.empty() && std::atoi(height.c_str()) <= 2);
        if ((src.compare(0, 7, "http://") == 0 || src.compare(0, 8, "https://") == 0) && !tiny &&
            out.Image(src, alt, CurrentStyle(), link)) {
            if (!link.empty()) linkShown = true;
            return;
        }
        if (alt.empty()) {
            if (!link.empty()) linkImage = true;
            return;
        }
        out.Text("[" + alt + "]", CurrentStyle(), link, false);
        if (!link.empty()) linkShown = true;
    }

    void EndLink() {
        if (!link.empty() && linkImage && !linkShown) out.Text("[image]", CurrentStyle(), link, false);
        link.clear();
        linkShown = linkImage = false;
    }

    void Refresh(std::string_view content) {
        // <meta http-equiv=refresh content="5; url=next">: a link the user can follow.
        const auto lower = Lower(content);
        const auto at = lower.find("url");
        if (at == lower.npos) return;
        auto rest = content.substr(at + 3);
        while (!rest.empty() && (IsSpace(rest.front()) || rest.front() == '=')) rest.remove_prefix(1);
        if (!rest.empty() && (rest.front() == '\'' || rest.front() == '"')) {
            const auto quote = rest.front();
            rest.remove_prefix(1);
            rest = rest.substr(0, rest.find(quote));
        }
        const auto target = Resolve(rest);
        if (target.empty()) return;
        out.ParaBreak();
        out.Text("Continue", 0, target, false);
        out.ParaBreak();
    }

    void StartForm(const Token& t) {
        if (inForm) return;
        EndLink();
        out.ParaBreak();
        FormInfo info;
        info.post = Lower(t.Get("method")) == "post";
        info.action = Resolve(t.Get("action"));
        if (info.action.empty()) info.action = base.Text();
        inForm = true;
        out.SetForm(&info);
    }

    void EndForm() {
        if (!inForm) return;
        EndControls();
        out.SetForm(nullptr);
        inForm = false;
        out.ParaBreak();
    }

    void Input(const Token& t) {
        if (!inForm) return;
        auto type = Lower(t.Get("type"));
        const auto name = t.Get("name");
        auto value = t.Get("value");
        Wmlc::Attributes attributes;
        const auto add = [&](uint8_t code, std::string text) {
            if (!text.empty()) attributes.emplace_back(code, std::move(text));
        };
        bool hidden = false;
        if (type == "hidden") {
            hidden = true;
            attributes.emplace_back(wml::typeHidden, std::string());
            add(wml::name, name);
            add(wml::value, value);
        } else if (type == "checkbox" || type == "radio") {
            attributes.emplace_back(type == "checkbox" ? wml::typeCheckbox : wml::typeRadio, std::string());
            add(wml::name, Marked(name));
            add(wml::value, value.empty() ? std::string("on") : value);
            if (t.Attribute("checked")) attributes.emplace_back(wml::checked, std::string());
        } else if (type == "submit" || type == "image") {
            attributes.emplace_back(wml::typeSubmit, std::string());
            // An image button sends name.x and name.y, which Blazer can't, so it goes without a name.
            if (type == "submit") add(wml::name, name);
            if (type == "image") value = Collapse(t.Get("alt"), 40);
            add(wml::value, value.empty() ? std::string("Submit") : value);
        } else if (type == "reset") {
            attributes.emplace_back(wml::typeReset, std::string());
            add(wml::value, value.empty() ? std::string("Reset") : value);
        } else if (AnyOf(type, {"button", "file", "color", "range"})) {
            return;
        } else {
            attributes.emplace_back(type == "password" ? wml::typePassword : wml::typeText, std::string());
            add(wml::name, name);
            add(wml::value, value);
            const auto size = std::atoi(t.Get("size").c_str());
            if (size > 0) add(wml::size, std::to_string(std::min(size, 100)));
            const auto max = std::atoi(t.Get("maxlength").c_str());
            if (max > 0) add(wml::maxlength, std::to_string(std::min(max, 4096)));
        }
        Wmlc field;
        field.Empty(wml::input, attributes);
        out.Field(field.Body(), hidden);
    }

    // Writes a select or button that's still being collected.
    void EndControls() {
        if (inSelect) {
            inSelect = inOption = false;
            if (!options.empty()) {
                // Blazer draws a select as radio buttons and ignores its value and the options' selected
                // marks, so it goes out as real radio buttons (checkboxes for multiple), one per line.
                bool any = false;
                for (const auto& option : options) any = any || option.selected;
                Wmlc field;
                bool first = true;
                for (const auto& option : options) {
                    auto label = Collapse(option.label, 60);
                    const auto value = option.hasValue ? option.value : label;
                    if (label.empty()) label = value.empty() ? std::string("-") : value;
                    Wmlc::Attributes attributes{{selectMultiple ? wml::typeCheckbox : wml::typeRadio, {}}};
                    if (!selectName.empty()) attributes.emplace_back(wml::name, Marked(selectName));
                    attributes.emplace_back(wml::value, value);
                    // A single select with nothing marked sends its first option.
                    if (option.selected || (first && !any && !selectMultiple))
                        attributes.emplace_back(wml::checked, std::string());
                    if (!first) field.Empty(wml::br);
                    field.Empty(wml::input, attributes).Text(" " + label);
                    first = false;
                }
                out.Field(field.Body(), false);
            }
            options.clear();
        }
        if (inButton) {
            inButton = false;
            auto label = Collapse(buttonLabel, 40);
            if (label.empty()) label = buttonValue.empty() ? std::string(buttonReset ? "Reset" : "Submit") : buttonValue;
            Wmlc::Attributes attributes{{buttonReset ? wml::typeReset : wml::typeSubmit, {}}};
            if (!buttonReset && !buttonName.empty()) attributes.emplace_back(wml::name, buttonName);
            attributes.emplace_back(wml::value, label);
            Wmlc field;
            field.Empty(wml::input, attributes);
            out.Field(field.Body(), false);
        }
    }

    struct List {
        bool ordered;
        int counter;
    };
    struct Option {
        bool hasValue;
        std::string value, label;
        bool selected;
    };

    Url base;
    bool baseSet{false};
    Builder out;
    int skip{0};
    std::string skipName;
    bool inHead{false};
    int bolds{0}, italics{0}, underlines{0}, bigs{0}, smalls{0}, pres{0}, tables{0};
    bool thBold{false};
    std::string link;
    bool linkShown{false}, linkImage{false};
    std::vector<List> lists;
    bool inForm{false};
    bool inSelect{false}, inOption{false}, selectMultiple{false};
    std::string selectName;
    std::vector<Option> options;
    std::string textareaName;
    bool inButton{false}, buttonReset{false};
    std::string buttonName, buttonValue, buttonLabel;
};

// ---------------------------------------------------------------------------------------------
// WML 1.3 codes for the compiler.

struct Code {
    const char* name;
    uint8_t code;
};

constexpr Code wmlTags[] = {
    {"pre", 0x1b},    {"a", 0x1c},        {"td", 0x1d},     {"tr", 0x1e},       {"table", 0x1f},   {"p", 0x20},
    {"postfield", 0x21}, {"anchor", 0x22}, {"access", 0x23}, {"b", 0x24},       {"big", 0x25},     {"br", 0x26},
    {"card", 0x27},   {"do", 0x28},       {"em", 0x29},     {"fieldset", 0x2a}, {"go", 0x2b},      {"head", 0x2c},
    {"i", 0x2d},      {"img", 0x2e},      {"input", 0x2f},  {"noop", 0x31},     {"prev", 0x32},    {"onevent", 0x33},
    {"optgroup", 0x34}, {"option", 0x35}, {"refresh", 0x36}, {"select", 0x37},  {"small", 0x38},   {"strong", 0x39},
    {"template", 0x3b}, {"timer", 0x3c},  {"u", 0x3d},      {"setvar", 0x3e},   {"wml", 0x3f}};

constexpr Code wmlAttributes[] = {
    {"accept-charset", 0x05}, {"align", 0x52},     {"alt", 0x0c},         {"class", 0x54},      {"columns", 0x53},
    {"content", 0x0d},        {"domain", 0x0f},    {"format", 0x12},      {"height", 0x13},     {"href", 0x4a},
    {"hspace", 0x14},         {"http-equiv", 0x5a}, {"id", 0x55},         {"ivalue", 0x15},     {"iname", 0x16},
    {"label", 0x18},          {"localsrc", 0x19},  {"maxlength", 0x1a},   {"name", 0x21},       {"onpick", 0x24},
    {"onenterbackward", 0x25}, {"onenterforward", 0x26}, {"ontimer", 0x27}, {"path", 0x2a},     {"scheme", 0x2e},
    {"size", 0x31},           {"src", 0x32},       {"tabindex", 0x35},    {"title", 0x36},      {"type", 0x37},
    {"value", 0x4d},          {"vspace", 0x4e},    {"width", 0x4f},       {"xml:lang", 0x50},   {"accesskey", 0x5e},
    {"enctype", 0x5f}};

struct ValueCode {
    const char* name;
    const char* value;
    uint8_t code;
};

constexpr ValueCode wmlValues[] = {
    {"align", "bottom", 0x06},       {"align", "center", 0x07},        {"align", "left", 0x08},
    {"align", "middle", 0x09},       {"align", "right", 0x0a},         {"align", "top", 0x0b},
    {"emptyok", "false", 0x10},      {"emptyok", "true", 0x11},        {"method", "get", 0x1b},
    {"method", "post", 0x1c},        {"mode", "nowrap", 0x1d},         {"mode", "wrap", 0x1e},
    {"multiple", "false", 0x1f},     {"multiple", "true", 0x20},       {"newcontext", "false", 0x22},
    {"newcontext", "true", 0x23},    {"optional", "false", 0x28},      {"optional", "true", 0x29},
    {"sendreferer", "false", 0x2f},  {"sendreferer", "true", 0x30},    {"ordered", "true", 0x33},
    {"ordered", "false", 0x34},      {"type", "accept", 0x38},         {"type", "delete", 0x39},
    {"type", "help", 0x3a},          {"type", "password", 0x3b},       {"type", "onpick", 0x3c},
    {"type", "onenterbackward", 0x3d}, {"type", "onenterforward", 0x3e}, {"type", "ontimer", 0x3f},
    {"type", "options", 0x45},       {"type", "prev", 0x46},           {"type", "reset", 0x47},
    {"type", "text", 0x48},          {"xml:space", "preserve", 0x62},  {"xml:space", "default", 0x63}};

uint8_t TagCode(std::string_view name) {
    for (const auto& tag : wmlTags)
        if (name == tag.name) return tag.code;
    return 0;
}

bool WmlAttribute(const std::string& name, const std::string& value, Wmlc::Attributes& out) {
    for (const auto& entry : wmlValues)
        if (name == entry.name && value == entry.value) {
            out.emplace_back(entry.code, std::string());
            return true;
        }
    for (const auto& entry : wmlAttributes)
        if (name == entry.name) {
            out.emplace_back(entry.code, value);
            return true;
        }
    return false;
}

bool Void(std::string_view name) {
    return AnyOf(name, {"br", "img", "input", "noop", "access", "setvar", "postfield", "timer"});
}

// Text cut to what is left of the deck's size limit, on a character boundary.
void Limited(Wmlc& out, std::string_view text, size_t limit) {
    const size_t room = out.Size() < limit ? limit - out.Size() : 0;
    if (text.size() > room) {
        size_t end = room;
        while (end > 0 && (uint8_t(text[end]) & 0xc0) == 0x80) --end;
        text = text.substr(0, end);
    }
    out.Text(text);
}

bool HoldsText(std::string_view name) {
    return AnyOf(name, {"p", "a", "anchor", "b", "big", "em", "i", "small", "strong", "u", "td", "option", "pre"});
}

}  // namespace

// ---------------------------------------------------------------------------------------------

Wmlc::Wmlc(bool literal) : literal(literal) { out = {0x02, 0x08, 0x04, 0x00}; }

Wmlc& Wmlc::Open(uint8_t tag, const Attributes& attributes, bool content) {
    out.push_back(char(tag | (attributes.empty() ? 0 : 0x80) | (content ? 0x40 : 0)));
    for (const auto& [code, value] : attributes) {
        out.push_back(char(code));
        if (!value.empty()) String(value);
    }
    if (!attributes.empty()) out.push_back(0x01);
    return *this;
}

Wmlc& Wmlc::Close() {
    out.push_back(0x01);
    return *this;
}

Wmlc& Wmlc::Text(std::string_view text) {
    if (!text.empty()) String(text);
    return *this;
}

Wmlc& Wmlc::EmptyString() {
    out.append("\x03\x00", 2);
    return *this;
}

Wmlc& Wmlc::Raw(std::string_view bytes) {
    out.append(bytes);
    return *this;
}

void Wmlc::String(std::string_view text) {
    out.push_back(0x03);
    for (char c : Utf8ToPalm(text)) {
        out.push_back(c);
        if (c == '$' && literal) out.push_back('$');
    }
    out.push_back(0x00);
}

WmlcPages HtmlToWmlc(std::string_view utf8, const Url& base, std::string_view partUrl, const WmlcLimits& limits,
                     bool plainText) {
    HtmlConverter converter(base, partUrl, limits);
    return plainText ? converter.Plain(utf8) : converter.Run(utf8);
}

std::string WmlToWmlc(std::string_view utf8, const WmlcLimits& limits) {
    Tokenizer tokens(utf8, true);
    Token token;
    Wmlc out(false);
    std::vector<std::string> open;  // elements written with content, innermost last
    bool started = false;
    int pres = 0;
    int skipHead = 0;  // head only holds meta and access, which Blazer doesn't need
    const auto close = [&] {
        if (open.back() == "pre") --pres;
        open.pop_back();
        out.Close();
    };
    while (tokens.Next(token) && out.Size() < limits.maxWml) {
        if (skipHead) {
            if (token.kind == Token::Kind::start && token.name == "head" && !token.selfClosing) ++skipHead;
            if (token.kind == Token::Kind::end && token.name == "head") --skipHead;
            continue;
        }
        if (token.kind == Token::Kind::start) {
            if (started && token.name == "head") {
                skipHead = token.selfClosing ? 0 : 1;
                continue;
            }
            if (!started) {
                if (token.name != "wml") continue;
                started = true;
            }
            const auto code = TagCode(token.name);
            if (!code || open.size() >= 64) continue;
            if (token.name == "wml" && !open.empty()) continue;
            Wmlc::Attributes attributes;
            for (const auto& [name, value] : token.attributes) WmlAttribute(name, value, attributes);
            const bool empty = token.selfClosing || Void(token.name);
            out.Open(code, attributes, !empty);
            if (!empty) {
                open.push_back(token.name);
                if (token.name == "pre") ++pres;
            }
        } else if (token.kind == Token::Kind::end) {
            const auto found = std::find(open.rbegin(), open.rend(), token.name);
            if (found == open.rend()) continue;
            for (auto n = found - open.rbegin() + 1; n > 0; --n) close();
            if (open.empty()) break;
        } else if (token.kind == Token::Kind::text && !open.empty()) {
            if (pres > 0) {
                Limited(out, token.text, limits.maxWml);
                continue;
            }
            std::string text;
            for (char c : token.text) {
                if (IsSpace(c)) {
                    if (text.empty() || text.back() != ' ') text.push_back(' ');
                } else {
                    text.push_back(c);
                }
            }
            if (text == " " && !HoldsText(open.back())) continue;
            Limited(out, text, limits.maxWml);
        }
    }
    if (!started) return {};
    while (!open.empty()) close();
    return out.Take();
}

std::string UnmarkFormData(std::string_view data) {
    // Blazer may write the mark's underscores as %5F.
    const auto markLength = [](std::string_view pair) -> size_t {
        if (pair.substr(0, checkableMark.size()) == checkableMark) return checkableMark.size();
        if (pair.size() >= 8 && Lower(pair.substr(0, 8)) == "%5ffr%5f") return 8;
        return 0;
    };
    std::string out;
    std::vector<std::string_view> seen;
    size_t at = 0;
    while (at <= data.size()) {
        auto end = data.find('&', at);
        if (end == data.npos) end = data.size();
        auto pair = data.substr(at, end - at);
        at = end + 1;
        bool keep = true;
        if (const auto mark = markLength(pair)) {
            pair.remove_prefix(mark);
            keep = std::find(seen.begin(), seen.end(), pair) == seen.end();
            if (keep && seen.size() < 1000) seen.push_back(pair);
        }
        if (!keep) continue;
        if (!out.empty()) out += '&';
        out += pair;
    }
    return out;
}

std::string UnmarkFormUrl(std::string_view url) {
    const auto query = url.find('?');
    if (query == url.npos) return std::string(url);
    const auto fragment = url.find('#', query);
    const auto end = fragment == url.npos ? url.size() : fragment;
    return std::string(url.substr(0, query + 1)) + UnmarkFormData(url.substr(query + 1, end - query - 1)) +
           std::string(url.substr(end));
}

}  // namespace frondWeb
