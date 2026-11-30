// Rules of the shared Generic (6.0) text renderer in print/PrintText.h.
#include "../print/PrintText.h"
#include "../print/PrintWprt.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

using namespace frond;
using Lines = std::vector<std::string>;

static int failures = 0;
#define CHECK(c) do { if(!(c)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while(0)

static PrintText r(const std::string &s) { return renderPrintText(reinterpret_cast<const uint8_t *>(s.data()), s.size()); }

using Bytes = std::vector<uint8_t>;

static void word(Bytes& bytes, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes.push_back(uint8_t(value >> (i * 8)));
}

static void packet(Bytes& spool, const Bytes& payload) {
    word(spool, uint32_t(payload.size()));
    spool.insert(spool.end(), payload.begin(), payload.end());
}

static void wprtPages() {
    Bytes draw{0x07, 0x16, 'A', 'r', 'i', 'a', 'l', 1, 0, 0};
    word(draw, 3);    // bold and italic
    word(draw, 240);  // type size
    word(draw, 5);    // baseline offset
    draw.insert(draw.end(), {0x09, 1, 0x0d, 0x13, 0x34, 0x56, 0x28, 0x12, 'c', 'a', 'f', 0xe9});
    for (int value : {100, 200, 900, 600, 240}) word(draw, value);
    draw.push_back(2);
    word(draw, 20);
    draw.push_back(0x01);

    Bytes spool;
    packet(spool, {0x2a, 0x2a, 9, 0, 0, 0, 0xd0, 0x2f, 0, 0, 0xe0, 0x3d, 0, 0, 0});
    const size_t layoutSize = spool.size();
    Bytes first{0x2a, 0xff};
    word(first, uint32_t(draw.size() + 8));
    word(first, 1000);
    word(first, 1000);
    first.insert(first.end(), draw.begin(), draw.begin() + 3);
    packet(spool, first);
    Bytes second{0x2a};
    second.insert(second.end(), draw.begin() + 3, draw.end());
    packet(spool, second);
    packet(spool, {0xff, 0xff, 9, 0, 0, 0, 0xe8, 3, 0, 0, 0xe8, 3, 0, 0, 0x01});

    auto pages = renderWprtText(spool.data(), spool.size());
    CHECK(pages.renderable && pages.pages.empty() && pages.positionedPages.size() == 2);
    if (pages.positionedPages.size() == 2) {
        const auto& p = pages.positionedPages[0];
        CHECK(p.widthTwips == 12240 && p.heightTwips == 15840 && p.runs.size() == 1);
        if (p.runs.size() == 1) {
            const auto& run = p.runs[0];
            CHECK(run.text == "caf\xc3\xa9" && run.font == "Arial");
            CHECK(run.fontTwips == 240 && run.bold && run.italic && run.underline && !run.strikeout);
            CHECK(run.xTwips == 100 && run.yTwips == 445 && run.widthTwips == 780);
            CHECK(run.alignment == PrintAlignment::right && run.rgb == 0x133456);
        }
        CHECK(pages.positionedPages[1].runs.empty());
    }

    const auto withoutLayout = renderWprtText(spool.data() + layoutSize, spool.size() - layoutSize);
    CHECK(withoutLayout.renderable && withoutLayout.positionedPages.size() == 2);
    if (!withoutLayout.positionedPages.empty()) {
        CHECK(withoutLayout.positionedPages[0].widthTwips == 11907);
        CHECK(withoutLayout.positionedPages[0].heightTwips == 16840);
    }

    auto held = spool;
    held.insert(held.end(), spool.begin() + layoutSize, spool.end());
    const auto bothJobs = renderWprtText(held.data(), held.size());
    CHECK(bothJobs.renderable && bothJobs.positionedPages.size() == 4);
    if (bothJobs.positionedPages.size() == 4) {
        CHECK(bothJobs.positionedPages[1].widthTwips == 12240);
        CHECK(bothJobs.positionedPages[2].widthTwips == 11907);
    }

    for (size_t i = 0; i < spool.size(); ++i)
        CHECK(!renderWprtText(spool.data(), i).renderable);
    spool.back() = 0x25;  // A bitmap needs a page renderer that draws it.
    const auto unsupported = renderWprtText(spool.data(), spool.size());
    CHECK(!unsupported.renderable && unsupported.positionedPages.empty() && !unsupported.reason.empty());
}

// Optional private two-packet Word capture, without the spool's frame lengths.
static void capturedWprt(const char* path) {
    std::ifstream file(path, std::ios::binary);
    const Bytes capture((std::istreambuf_iterator<char>(file)), {});
    CHECK(capture.size() == 442);
    if (capture.size() != 442) return;
    Bytes spool;
    packet(spool, Bytes(capture.begin(), capture.begin() + 15));
    packet(spool, Bytes(capture.begin() + 15, capture.end()));
    const auto result = renderWprtText(spool.data(), spool.size());
    CHECK(result.renderable && result.positionedPages.size() == 1);
    if (result.positionedPages.size() == 1) {
        const auto& p = result.positionedPages[0];
        CHECK(p.widthTwips == 11907 && p.heightTwips == 16840 && p.runs.size() == 1);
        if (!p.runs.empty()) {
            CHECK(p.runs[0].text == "Hello from Frond's clipboard, caf\xc3\xa9");
            CHECK(p.runs[0].xTwips == 1474 && p.runs[0].yTwips == 1310);
        }
    }
}

static void capturedWprtSpool(const char* path) {
    std::ifstream file(path, std::ios::binary);
    const Bytes spool((std::istreambuf_iterator<char>(file)), {});
    const auto result = renderWprtText(spool.data(), spool.size());
    CHECK(result.renderable && result.positionedPages.size() == 2);
    for (const auto& page : result.positionedPages)
        CHECK(page.widthTwips == 11907 && page.heightTwips == 16840 && !page.runs.empty());
}

int main(int argc, char** argv) {
    // Line ends: CR, LF, CRLF (once) and a mixed run.
    CHECK(r("a\r\nb\r\n").pages == (std::vector<Lines>{{"a", "b"}}));
    CHECK(r("a\nb").pages == (std::vector<Lines>{{"a", "b"}}));
    CHECK(r("a\rb").pages == (std::vector<Lines>{{"a", "b"}}));
    CHECK(r("a\r\rb").pages == (std::vector<Lines>{{"a", "", "b"}}));
    CHECK(r("a\n\r").pages == (std::vector<Lines>{{"a", ""}}));
    CHECK(r("").pages.empty() && r("").renderable);

    // Form feed starts a new page; a trailing one adds none.
    CHECK(r("a\r\n\fb\r\n").pages == (std::vector<Lines>{{"a"}, {"b"}}));
    CHECK(r("a\fb").pages == (std::vector<Lines>{{"a"}, {"b"}}));
    CHECK(r("a\r\n\f").pages == (std::vector<Lines>{{"a"}}));
    CHECK(r("a\f\f").pages == (std::vector<Lines>{{"a"}, {}}));

    // Tab to the next multiple of 8.
    CHECK(r("a\tb").pages[0][0] == "a       b");
    CHECK(r("12345678\tb").pages[0][0] == "12345678        b");
    CHECK(r("\tx").pages[0][0] == "        x");

    // Wrap at 80 columns; exactly 80 does not add a line.
    CHECK(r(std::string(80, 'x') + "\r\n").pages[0] == Lines{std::string(80, 'x')});
    CHECK(r(std::string(81, 'x') + "\r\n").pages[0] == (Lines{std::string(80, 'x'), "x"}));
    CHECK(r(std::string(160, 'x')).pages[0].size() == 2);
    CHECK(r(std::string(80, 'x') + "\t|").pages[0] == (Lines{std::string(80, 'x'), "        |"}));

    // 66 lines per page; overflow starts a new page; exactly 66 does not.
    std::string s66, s67;
    for(int i = 0; i < 66; i++) s66 += "l\r\n";
    s67 = s66 + "last\r\n";
    CHECK(r(s66).pages.size() == 1 && r(s66).pages[0].size() == 66);
    CHECK(r(s66 + "\f").pages.size() == 1);
    CHECK(r(s67).pages.size() == 2 && r(s67).pages[1] == Lines{"last"});

    // Control bytes make the job not renderable.
    for(int c : {0x00, 0x01, 0x07, 0x08, 0x0b, 0x1b, 0x1f, 0x7f}) {
        PrintText t = r(std::string("ab") + char(c) + "cd");
        CHECK(!t.renderable && t.pages.empty() && !t.reason.empty());
    }
    CHECK(r("\x1b" "E").reason == "Only the Generic printer profile can be shown as pages");

    // High bytes: cp1252 as UTF-8.
    CHECK(r("\xe9").pages[0][0] == "\xc3\xa9");
    CHECK(r("\x80").pages[0][0] == "\xe2\x82\xac");
    CHECK(r("\x92").pages[0][0] == "\xe2\x80\x99");
    CHECK(r("\x81").pages[0][0] == "\xef\xbf\xbd");
    // 0x8d-0x90 are the suits the Dana draws: diamond, club, heart, spade.
    CHECK(r("\x8d\x8e\x8f\x90").pages[0][0] == "\xe2\x99\xa6\xe2\x99\xa3\xe2\x99\xa5\xe2\x99\xa0");
    CHECK(r("a\xa0" "b").pages[0][0] == "a b");
    CHECK(r("\xff").pages[0][0] == "\xc3\xbf");
    CHECK(r(std::string(80, '\xe9')).pages[0].size() == 1);  // columns count characters, not UTF-8 bytes

    // TestPage shape: a few CRLF text lines and a closing form feed.
    PrintText t = r("Palm OS Test Page\r\n\r\nGeneric printer\r\n  tab\there\r\n\f");
    CHECK(t.renderable && t.pages.size() == 1);
    CHECK((t.pages[0] == Lines{"Palm OS Test Page", "", "Generic printer", "  tab   here"}));

    wprtPages();
    if (argc > 1) capturedWprt(argv[1]);
    if (argc > 2) capturedWprtSpool(argv[2]);
    if(failures) return 1;
    std::puts("print-text ok");
    return 0;
}
