#pragma once
// The group A upstream devices' window sizes the desktop fits a scale to: the LCD, the silkscreen
// and the strip. The CLIEs' strip spans the jog tab's column and the LCD when the tab is beside the
// LCD; beside the buttons the tab takes that column from the silkscreen and strip, which shrink to
// fit. A test checks them against deviceControlsWidth, deviceControlsHeight and the silkscreen's
// height.

enum class UpstreamAModel { s300, s320, s360, n600c, n610c, t600c, t625c, sj22, palmVII, palmVIIx, i705, acerS11, trgPro };

struct UpstreamAFitSize { int width, height; };

inline UpstreamAFitSize upstreamAWindowFit(UpstreamAModel model, bool jogHidden, bool jogBesideButtons) {
    // Beside the LCD, beside the buttons and hidden, for the CLIEs.
    auto clie=[&](int lcd, int beside, int below, int hidden) {
        return jogHidden ? UpstreamAFitSize{lcd, hidden} : jogBesideButtons ? UpstreamAFitSize{lcd, below}
             : UpstreamAFitSize{lcd + lcd * 38 / 320, beside};
    };
    switch (model) {
        // 160x160 LCD, 76 silkscreen rows, 112 strip units at 2 a pixel.
        case UpstreamAModel::s300:
        case UpstreamAModel::s320:
        case UpstreamAModel::s360: return clie(160, 299, 277, 292);
        // 320x320 LCD, 128 silkscreen rows, 108 strip rows.
        case UpstreamAModel::n600c:
        case UpstreamAModel::n610c: return clie(320, 538, 504, 528);
        // The T615C's: 120 silkscreen rows, 102 strip rows.
        case UpstreamAModel::t600c:
        case UpstreamAModel::t625c: return clie(320, 555, 516, 542);
        // 120 silkscreen rows, 92 strip rows.
        case UpstreamAModel::sj22: return clie(320, 539, 504, 528);
        // 160x160 LCD, 60 silkscreen rows and the strip at 2 units a pixel.
        case UpstreamAModel::palmVII:
        case UpstreamAModel::palmVIIx:
        case UpstreamAModel::trgPro: return {160, 160 + 60 + 55};
        case UpstreamAModel::i705: return {160, 160 + 60 + 58};
        case UpstreamAModel::acerS11: return {160, 160 + 70 + 50};
    }
    return {0, 0};
}
