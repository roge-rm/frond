#pragma once

// Text helpers for the page transcoders: a page's bytes to UTF-8 from its charset, HTML entities,
// and UTF-8 to the Windows-1252 Palm OS fonts show. Plain functions on strings, any thread.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace frondWeb {

// The page's charset, lowercase: a byte order mark first, then the HTTP charset, then a meta tag
// or XML declaration in the first 4 KB. Empty when nothing names one.
std::string SniffCharset(std::string_view body, std::string_view httpCharset);

// The body as UTF-8. Knows UTF-8, UTF-16 (with a BOM or named), ISO-8859-1 and -15, US-ASCII and
// Windows-1252. Anything else, and no charset at all, is read as UTF-8 if it is valid UTF-8 and
// as Windows-1252 if not. Bad UTF-8 sequences become U+FFFD.
std::string DecodeToUtf8(std::string_view body, std::string_view charset);

// One code point from UTF-8 at text[at], moving at past it; U+FFFD for a bad sequence.
uint32_t NextCodePoint(std::string_view text, size_t& at);
void AppendUtf8(std::string& out, uint32_t codePoint);

// HTML character references in text or an attribute value. Named ones are HTML 4's set; the
// semicolon may only be left off a few Latin-1 names, and not in an attribute before a letter,
// digit or '='. Unknown names stay as written.
std::string DecodeEntities(std::string_view text, bool attribute);

// UTF-8 to Windows-1252, which Palm OS fonts follow. Letters with marks outside it lose the mark,
// dashes, spaces and arrows get plain stand-ins, zero-width and control characters go, and the
// rest becomes '?'. Tab, CR and LF become spaces.
std::string Utf8ToPalm(std::string_view text);

}  // namespace frondWeb
