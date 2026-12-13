#pragma once
// The group D upstream devices' window sizes the desktop fits a scale to: the LCD, the silkscreen
// and the strip. The Zire 71's strip grows with its camera slider pulled out; the Treo 600's
// shrinks with its keyboard hidden. A test checks them against deviceControlsWidth,
// deviceControlsHeight and the silkscreen's height.

enum class UpstreamDModel { tungstenE, zire21, zire71, treo600 };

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
    }
    return {0, 0};
}
