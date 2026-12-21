#pragma once

// Web pages into the WMLC Blazer 2 reads. HTML goes through a small tolerant tokenizer and comes
// out as one card per part: text, links, headings, lists, tables unrolled to lines, forms and
// images, which Blazer then asks for one by one. WML is compiled token for token. Plain
// functions on strings, run on the web service's worker; they only use what they're given.
//
// Built for hostile input: every loop moves forward through the page, nesting is counted rather
// than recursed, and output has hard size limits.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "WebService.h"

namespace frondWeb {

// WMLC codes as Blazer 2.1.4 reads them (WML 1.3's plus its HTML extensions; see the SPIN
// protocol notes in the plan).
namespace wml {
// Tags.
constexpr uint8_t form = 0x1a, pre = 0x1b, a = 0x1c, td = 0x1d, tr = 0x1e, table = 0x1f, p = 0x20, anchor = 0x22,
                  b = 0x24, big = 0x25, br = 0x26, card = 0x27, em = 0x29, head = 0x2c, i = 0x2d, img = 0x2e,
                  input = 0x2f, meta = 0x30, option = 0x35, select = 0x37, small = 0x38, u = 0x3d, deck = 0x3f;
constexpr uint8_t hr = 0x18;
// Attributes.
constexpr uint8_t alt = 0x0c, content = 0x0d, maxlength = 0x1a, methodGet = 0x1b, methodPost = 0x1c, name = 0x21,
                  size = 0x31, src = 0x32, title = 0x36, href = 0x4a, value = 0x4d, id = 0x55;
constexpr uint8_t multiple = 0x20;  // multiple=true
// Blazer's input types and states, written as attribute starts.
constexpr uint8_t typePassword = 0x3b, typeCheckbox = 0x40, typeRadio = 0x41, typeHidden = 0x43, typeSubmit = 0x44,
                  typeReset = 0x47, typeText = 0x48, checked = 0x81;
// SPIN's meta attributes.
constexpr uint8_t session = 0x94, lifetime = 0x95;
}  // namespace wml

// A WMLC writer: header 02 08 04 00 (WBXML 1.2, WML 1.3, ISO-8859-1), inline strings only.
// Strings are taken as UTF-8 and written in Windows-1252 (Utf8ToPalm). Blazer reads $ in any
// string as a WML variable, so a literal writer doubles it; a compiled WML deck keeps its own.
class Wmlc {
   public:
    using Attributes = std::vector<std::pair<uint8_t, std::string>>;
    explicit Wmlc(bool literal = true);
    // Opens a tag; an attribute with an empty value is written as its code alone.
    Wmlc& Open(uint8_t tag, const Attributes& attributes = {}, bool content = true);
    Wmlc& Empty(uint8_t tag, const Attributes& attributes = {}) { return Open(tag, attributes, false); }
    Wmlc& Close();
    Wmlc& Text(std::string_view text);
    Wmlc& EmptyString();
    size_t Size() const { return out.size(); }
    std::string Take() { return std::move(out); }
    // Bytes made by another writer without their header (WMLC elements).
    Wmlc& Raw(std::string_view bytes);
    std::string Body() const { return out.substr(4); }

   private:
    void String(std::string_view text);
    std::string out;
    bool literal;
};

struct WmlcLimits {
    // A part ends at the next line break past this. The Treo 300 loads 6 KB in about a second
    // over 1x; its images come after.
    size_t partSize{6 * 1024};
    size_t maxParts{20};  // then the page is cut short
    size_t maxWml{48 * 1024};  // a WML deck is cut short past this
    // Images past this in one part show as their alt text; each one is another request on
    // a slow link.
    size_t maxImages{8};
};

struct WmlcPages {
    std::string title;               // the page's title, or empty
    std::vector<std::string> parts;  // whole WMLC decks; never empty
    bool cut{false};                 // more than maxParts: the rest was dropped
    std::vector<std::string> images;  // every img src written, in all parts
};

// An HTML page (or plain text) into WMLC parts. base resolves links, partUrl + "2" etc. is where
// the "More" link of each part leads; with no partUrl the page is cut after its first part.
WmlcPages HtmlToWmlc(std::string_view utf8, const Url& base, std::string_view partUrl, const WmlcLimits& limits = {},
                     bool plainText = false);

// Radio and checkbox names go out with this in front. Blazer 2.1 sends a checked radio twice, once
// for its group and once for the button; UnmarkFormData takes the mark off and drops the repeat.
constexpr std::string_view checkableMark = "_fr_";

// A form's query or urlencoded body as Blazer sends it, with checkableMark taken off the names
// that have it and repeated marked pairs left out. Other pairs are kept as they are.
std::string UnmarkFormData(std::string_view data);

// The same for the query of a URL; the rest of it is kept.
std::string UnmarkFormUrl(std::string_view url);

// A WML deck into WMLC, element and attribute codes as WML 1.3 has them; elements Blazer doesn't
// know are left out with their content kept. Empty when it isn't a WML deck.
std::string WmlToWmlc(std::string_view utf8, const WmlcLimits& limits = {});

}  // namespace frondWeb
