#pragma once
// The Palm Tungsten T and T2 window sizes the desktop fits a scale to: the 320x320 LCD, the 120
// silkscreen rows when the slider is open, and the 128 strip rows. A test checks them against
// deviceControlsWidth, deviceControlsHeight and the silkscreen's height.

enum class TungstenTFitModel { tungstenT, tungstenT2 };

struct TungstenTFitSize { int width, height; };

inline TungstenTFitSize tungstenTWindowFit(TungstenTFitModel, bool sliderOpen) {
    return {320, 320 + (sliderOpen ? 120 : 0) + 128};
}
