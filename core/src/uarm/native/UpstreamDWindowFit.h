#pragma once
// The group D upstream devices' window sizes the desktop fits a scale to: the LCD, the silkscreen
// and the strip. The Zire 71's strip grows with its camera slider pulled out; the Treo 600's,
// 680's, 700p's, 755p's and Centro's shrink with the keyboard hidden. The Tungsten T3 shows fewer
// LCD rows with its slider closed.
// The NX family's jog sits left of the base with the keyboard shown, so the strip is drawn
// narrower; with it hidden the jog goes beside the LCD. A test checks them against deviceControlsWidth,
// deviceControlsHeight and the silkscreen's height.

enum class UpstreamDModel { tungstenE, zire21, zire71, treo600, tungstenC, tungstenT3, nx60, nx73v, nx80v, nz90,
                            tungstenT5, lifeDrive, treo680, treo700p, treo755p, centro,
                            tj25, tj27, tj35, tj37 };

struct UpstreamDFitSize { int width, height; };

inline UpstreamDFitSize upstreamDWindowFit(UpstreamDModel model, bool sliderOpen = false, bool keyboard = true) {
    switch (model) {
        // 320x320 LCD, 120 silkscreen rows, 100 strip rows.
        case UpstreamDModel::tungstenE: return {320, 320 + 120 + 100};
        // 160x160 LCD, 60 silkscreen rows, 128 strip units at 2 a pixel.
        case UpstreamDModel::zire21: return {160, 160 + 60 + 64};
        // 120 silkscreen rows, 100 strip rows, 48 more with the slider out.
        case UpstreamDModel::zire71: return {320, 320 + 120 + 100 + (sliderOpen ? 48 : 0)};
        // No silkscreen; 250 strip units at 2 a pixel, 104 with the keyboard hidden.
        case UpstreamDModel::treo600: return {160, 160 + (keyboard ? 125 : 52)};
        // No silkscreen; 194 strip rows.
        case UpstreamDModel::tungstenC: return {320, 320 + 194};
        // 320x480 LCD with the slider open; closed, the slider covers the 130 Graffiti rows and the
        // 30-row status bar shows under the 320-row application area. 166 strip rows either way.
        case UpstreamDModel::tungstenT3: return {320, (sliderOpen ? 480 : 350) + 166};
        // 320x480 LCD. With the keyboard shown the 330-row strip is drawn 282 units wide, right of
        // the 38-unit jog column, so 291 rows; hidden, 116 rows and the jog beside the LCD.
        case UpstreamDModel::nx60:
            return keyboard ? UpstreamDFitSize{320, 480 + 291} : UpstreamDFitSize{358, 480 + 116};
        // Their own bases: 270 rows (70 above the keyboard), and the NZ90's 282 (84).
        case UpstreamDModel::nx73v:
        case UpstreamDModel::nx80v: return keyboard ? UpstreamDFitSize{320, 480 + 238} : UpstreamDFitSize{358, 480 + 70};
        case UpstreamDModel::nz90: return keyboard ? UpstreamDFitSize{320, 480 + 249} : UpstreamDFitSize{358, 480 + 84};
        // 320x480 LCD, no silkscreen; 112 strip rows.
        case UpstreamDModel::tungstenT5: return {320, 480 + 112};
        // 320x480 LCD, no silkscreen; 148 strip rows.
        case UpstreamDModel::lifeDrive: return {320, 480 + 148};
        // No silkscreen; 262 strip rows, 103 with the keyboard hidden.
        case UpstreamDModel::treo680:
        case UpstreamDModel::treo700p:
        case UpstreamDModel::treo755p: return {320, 320 + (keyboard ? 262 : 103)};
        // No silkscreen; 284 strip rows, 119 with the keyboard hidden.
        case UpstreamDModel::centro: return {320, 320 + (keyboard ? 284 : 119)};
        // The TJs: 120 silkscreen rows (the T615C's), 96 strip rows on the TJ25 and TJ35, 110 on
        // the TJ27 and TJ37.
        case UpstreamDModel::tj25:
        case UpstreamDModel::tj35: return {320, 320 + 120 + 96};
        case UpstreamDModel::tj27:
        case UpstreamDModel::tj37: return {320, 320 + 120 + 110};
    }
    return {0, 0};
}
