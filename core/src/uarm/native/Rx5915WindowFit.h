#pragma once
// The HP iPAQ rx5915 window size the desktop fits a scale to, held in portrait: the 240x320 LCD and
// the 91 strip rows, the slim end face band included. A test checks it against deviceControlsWidth
// and deviceControlsHeight.

struct Rx5915FitSize { int width, height; };

inline Rx5915FitSize rx5915WindowFit() {
    return {240, 320 + 91};
}
