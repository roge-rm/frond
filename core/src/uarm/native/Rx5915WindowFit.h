#pragma once
// The HP iPAQ rx5915 window sizes the desktop fits a scale to: the 240x320 LCD and the 91 strip rows,
// the slim end face band included, under the screen in portrait and beside it in landscape. A test
// checks them against deviceControlSize.

struct Rx5915FitSize { int width, height; };

inline Rx5915FitSize rx5915WindowFit(bool landscape) {
    return landscape ? Rx5915FitSize{320 + 91, 240} : Rx5915FitSize{240, 320 + 91};
}
