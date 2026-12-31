#ifndef FROND_SIBO_CONTROLS_H
#define FROND_SIBO_CONTROLS_H
// Psion SIBO art: the Series 3, 3a, 3c and 3mx, the Acorn Pocket Book and Pocket Book II, the Siena
// and the Workabout and Workabout MX. Core vector art drawn by DeviceControls.cpp, no images.
//
// The clamshells draw the lid (bezel, LCD window, the application names printed under it) and the
// keyboard half below with the application keys as a strip of real keys along the hinge. The Siena's
// lid has the calculator keypad beside the LCD. The Workabouts are one slab with the keys under the
// LCD. With the keyboard hidden the clamshells and the Siena keep the LCD, the names and the
// application keys (the only way to reach them on a touch screen); the Workabouts keep the bare LCD.
//
// Every key carries its place in the machine's keyboard matrix:
// - Series 3a, 3c, 3mx and Pocket Book II: ASIC9 column 0-7 and Port AB bit 0-10, as siboKey() in
//   the SIBO branch's keys.h (column*11+row past keyIdSiboKeyboard).
// - Siena: ASIC9 column 0-7 and bit 0-9 (its own switch set).
// - Workabout and Workabout MX: ASIC9 column 0-7 and bit 0-8 (On/Esc is bit 8 on the Workabout,
//   bit 7 on the MX).
// - Series 3 and Pocket Book I: ASIC2 column 0-9 and row 0-7, with Esc on its own line as column 10.
#include <SDL.h>
#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <string_view>
#include "SiboWindowFit.h"

inline constexpr SiboVariant siboVariants[] = {
    SiboVariant::series3a, SiboVariant::pocketBook2, SiboVariant::series3c, SiboVariant::series3mx,
    SiboVariant::series3, SiboVariant::pocketBook1, SiboVariant::siena, SiboVariant::workabout,
    SiboVariant::workaboutMx, SiboVariant::workaboutLaser};
// Bodies that share art: the Series 3a's clamshell (3a, 3c, 3mx, Pocket Book II), the Series 3's
// (the 3a's body with the smaller 240x80 LCD), the Siena and the Workabout slab.
enum class SiboFamily { series3a, series3, siena, workabout };
inline SiboFamily siboFamily(SiboVariant variant) {
    switch (variant) {
        case SiboVariant::series3: case SiboVariant::pocketBook1: return SiboFamily::series3;
        case SiboVariant::siena: return SiboFamily::siena;
        case SiboVariant::workabout: case SiboVariant::workaboutMx: case SiboVariant::workaboutLaser: return SiboFamily::workabout;
        default: return SiboFamily::series3a;
    }
}
inline bool siboAcorn(SiboVariant variant) {
    return variant == SiboVariant::pocketBook1 || variant == SiboVariant::pocketBook2;
}
inline const char* siboVariantName(SiboVariant variant) {
    switch (variant) {
        case SiboVariant::series3a: return "series-3a";
        case SiboVariant::pocketBook2: return "pocket-book-ii";
        case SiboVariant::series3c: return "series-3c";
        case SiboVariant::series3mx: return "series-3mx";
        case SiboVariant::series3: return "series-3";
        case SiboVariant::pocketBook1: return "pocket-book-i";
        case SiboVariant::siena: return "siena";
        case SiboVariant::workabout: return "workabout";
        case SiboVariant::workaboutMx: return "workabout-mx";
        case SiboVariant::workaboutLaser: return "workabout-laser";
    }
    return "";
}

// How a key is drawn. app keys carry an application icon; brand is the Psion or Acorn key, drawn
// with an original glyph.
enum class SiboMark { none, enter, del, up, down, left, right, brand, diamond, app, infrared, contrast, backlight };
enum class SiboApp { none, system, data, word, agenda, time, world, calc, sheet, jotter, desktop, cards, write,
                     schedule, abacus, key1, key2 };
// Cap colours: pale and mid grey, dark (the Workabout's letters), the Workabout's yellow or orange
// keys and the Siena's red On/CE and Off.
enum class SiboCap { pale, grey, mid, dark, bright, red };
struct SiboKeyArt {
    const char* name;
    // In body units (SiboGeometry); Enter's lower half in lower, w 0 for other keys.
    SDL_Rect bounds;
    SDL_Rect lower;
    // On the cap: the main legend and the shifted one above it. above is printed on the body over
    // the key (the Psion layer's symbols and functions).
    const char* legend;
    const char* upper;
    const char* above;
    SiboMark mark;
    SiboApp app;
    SiboCap cap;
    // Matrix place (see the top of this file), -1 for none.
    int column, row;
    // What a tooltip says; the legend when empty.
    const char* tooltip;
};
struct SiboArt {
    const SiboKeyArt* keys;
    size_t count;
};
const SiboArt& siboArt(SiboVariant variant);
inline int siboKeyIndex(SiboVariant variant, std::string_view name) {
    const auto& art = siboArt(variant);
    for (size_t i = 0; i < art.count; ++i) if (name == art.keys[i].name) return int(i);
    return -1;
}
inline const char* siboKeyTooltip(const SiboKeyArt& key) {
    return key.tooltip && *key.tooltip ? key.tooltip : key.legend;
}

// A family's sizes in body units. The LCD is lcd, inside the window (opening) in the bezel. The
// clamshells' lid runs from 0 to hinge and the keyboard half from hinge to height; the Workabout
// has no hinge (0). The application strip is shownApps, the part kept with the keyboard hidden.
struct SiboGeometry {
    int width, height, hinge;
    SDL_Rect opening, lcd;
    int lcdPixelsWidth, lcdPixelsHeight;
};
// The Series 3a's: body 640 wide, the 480x160 LCD one unit a pixel, lid 0.41 and keyboard half
// 0.48 of the width with keys 44 units apart, as in a straight photo and the 165 mm body.
constexpr SiboGeometry siboGeometrySeries3a{640, 571, 261, {74, 50, 492, 172}, {80, 56, 480, 160}, 480, 160};
// The Series 3's: the same body, the 240x80 LCD 1.475 units a pixel in a narrower window.
// The Pocket Book II's lid has a deeper band above the window.
constexpr SiboGeometry siboGeometryPocketBook2{640, 571, 261, {74, 62, 492, 172}, {80, 68, 480, 160}, 480, 160};
constexpr SiboGeometry siboGeometrySeries3{640, 571, 261, {131, 70, 378, 156}, {143, 89, 354, 118}, 240, 80};
// The Siena's: a shallower lid (0.40 of the width) with the 240x160 LCD at 1.15 units a pixel and
// the keypad right of it, over a deeper keyboard half.
constexpr SiboGeometry siboGeometrySiena{680, 572, 272, {94, 70, 302, 196}, {107, 76, 276, 184}, 240, 160};
// The Workabout's: the front from just above the LCD to just below the keys, the 240x100 LCD at 1.3 units a pixel.
constexpr SiboGeometry siboGeometryWorkabout{420, 813, 0, {58, 40, 330, 148}, {67, 49, 312, 130}, 240, 100};
inline const SiboGeometry& siboGeometry(SiboVariant variant) {
    if (variant == SiboVariant::pocketBook2) return siboGeometryPocketBook2;
    switch (siboFamily(variant)) {
        case SiboFamily::series3: return siboGeometrySeries3;
        case SiboFamily::siena: return siboGeometrySiena;
        case SiboFamily::workabout: return siboGeometryWorkabout;
        default: return siboGeometrySeries3a;
    }
}
// The application keys' strip along the hinge, w 0 on the Workabouts.
SDL_Rect siboAppStrip(SiboVariant variant);
// The part of the body shown, in body units: all of it, or with the keyboard hidden the LCD window
// with the application names and keys under it (the bare window on the Workabouts).
inline SDL_Rect siboShownRect(bool keyboard, SiboVariant variant) {
    const auto& g = siboGeometry(variant);
    if (keyboard) return {0, 0, g.width, g.height};
    const SDL_Rect strip = siboAppStrip(variant);
    if (strip.w <= 0) return {g.opening.x - 8, g.opening.y - 8, g.opening.w + 16, g.opening.h + 16};
    const int x0 = std::min(g.opening.x, strip.x) - 8, x1 = std::max(g.opening.x + g.opening.w, strip.x + strip.w) + 8;
    const int y0 = g.opening.y - 8, y1 = strip.y + strip.h + 6;
    return {x0, y0, x1 - x0, y1 - y0};
}

// Window rectangles: the shown body and the LCD in it, for a variant.
struct SiboLayout {
    SDL_Rect body, screen;
    SDL_Rect shown;
    SiboVariant variant{SiboVariant::series3a};
    bool keyboard{true};
};
// As large as fits the view, centred; the LCD keeps its shape.
inline SiboLayout siboLayout(int viewWidth, int viewHeight, bool keyboard, SiboVariant variant) {
    const auto& g = siboGeometry(variant);
    const SDL_Rect shown = siboShownRect(keyboard, variant);
    const float k = std::max(0.f, std::min(viewWidth / float(shown.w), viewHeight / float(shown.h)));
    const int w = int(std::floor(shown.w * k)), h = int(std::floor(shown.h * k));
    SiboLayout l{};
    l.variant = variant;
    l.keyboard = keyboard;
    l.shown = shown;
    l.body = {(viewWidth - w) / 2, (viewHeight - h) / 2, w, h};
    const int x0 = l.body.x + int(std::lround((g.lcd.x - shown.x) * k));
    const int y0 = l.body.y + int(std::lround((g.lcd.y - shown.y) * k));
    l.screen = {x0, y0, l.body.x + int(std::lround((g.lcd.x + g.lcd.w - shown.x) * k)) - x0,
                l.body.y + int(std::lround((g.lcd.y + g.lcd.h - shown.y) * k)) - y0};
    return l;
}
// A body rectangle in window pixels, w 0 when it isn't wholly shown.
inline SDL_Rect siboScaledRect(const SiboLayout& layout, const SDL_Rect& b) {
    const SDL_Rect& s = layout.shown;
    if (b.w <= 0 || b.x < s.x || b.y < s.y || b.x + b.w > s.x + s.w || b.y + b.h > s.y + s.h) return {0, 0, 0, 0};
    const float k = float(layout.body.w) / s.w;
    const int x0 = layout.body.x + int(std::lround((b.x - s.x) * k)), y0 = layout.body.y + int(std::lround((b.y - s.y) * k));
    return {x0, y0, layout.body.x + int(std::lround((b.x + b.w - s.x) * k)) - x0,
            layout.body.y + int(std::lround((b.y + b.h - s.y) * k)) - y0};
}
// With the keyboard hidden only the application keys are shown.
inline SDL_Rect siboKeyRect(const SiboLayout& layout, const SiboKeyArt& key) {
    if (!layout.keyboard && key.app == SiboApp::none) return {0, 0, 0, 0};
    return siboScaledRect(layout, key.bounds);
}
inline SDL_Rect siboKeyLowerRect(const SiboLayout& layout, const SiboKeyArt& key) {
    if (!layout.keyboard && key.app == SiboApp::none) return {0, 0, 0, 0};
    return siboScaledRect(layout, key.lower);
}
// How far a point in body units is outside a Workabout key's outline, negative inside.
float siboKeyDistance(SiboVariant variant, size_t index, float x, float y);
// Key under a window point, or -1 in the gaps, on the body and on the LCD. A Workabout's key reaches a few units past
// its outline.
inline int siboKeyAt(const SiboLayout& layout, int x, int y) {
    const auto& art = siboArt(layout.variant);
    const SDL_Point p{x, y};
    if (SDL_PointInRect(&p, &layout.screen)) return -1;
    if (siboFamily(layout.variant) == SiboFamily::workabout) {
        if (!layout.keyboard || layout.body.w <= 0) return -1;
        const float k = float(layout.shown.w) / layout.body.w;
        const float u = layout.shown.x + (x - layout.body.x + 0.5f) * k, v = layout.shown.y + (y - layout.body.y + 0.5f) * k;
        int best = -1;
        float near = 3;
        for (size_t i = 0; i < art.count; ++i) {
            const SDL_Rect& b = art.keys[i].bounds;
            if (u < b.x - 4 || u > b.x + b.w + 4 || v < b.y - 4 || v > b.y + b.h + 4) continue;
            const float d = siboKeyDistance(layout.variant, i, u, v);
            if (d <= near) { near = d; best = int(i); }
        }
        return best;
    }
    for (size_t i = 0; i < art.count; ++i) {
        const auto r = siboKeyRect(layout, art.keys[i]), lower = siboKeyLowerRect(layout, art.keys[i]);
        if ((r.w > 0 && SDL_PointInRect(&p, &r)) || (lower.w > 0 && SDL_PointInRect(&p, &lower))) return int(i);
    }
    return -1;
}
// Held keys by art index, any number at once.
class SiboKeysHeld {
    std::bitset<128> held;
    SiboVariant variant;
  public:
    explicit SiboKeysHeld(SiboVariant variant = SiboVariant::series3a) : variant(variant) {}
    bool Set(std::string_view name, bool down) {
        const int index = siboKeyIndex(variant, name);
        if (index < 0) return false;
        held.set(size_t(index), down);
        return true;
    }
    bool Held(size_t index) const { return index < held.size() && held.test(index); }
    size_t Count() const { return held.count(); }
    void Clear() { held.reset(); }
};
// Draws everything in a layout but the LCD.
void drawSiboControls(SDL_Renderer* renderer, const SiboLayout& layout, const SiboKeysHeld& held);
// The window at scale 1, in body units.
inline SDL_Point siboDeviceSize(bool keyboard, SiboVariant variant) {
    const SDL_Rect shown = siboShownRect(keyboard, variant);
    return {shown.w, shown.h};
}
inline SiboLayout siboDeviceLayout(bool keyboard, float scale, SiboVariant variant) {
    const auto size = siboDeviceSize(keyboard, variant);
    return siboLayout(int(std::lround(size.x * scale)), int(std::lround(size.y * scale)), keyboard, variant);
}
#endif
