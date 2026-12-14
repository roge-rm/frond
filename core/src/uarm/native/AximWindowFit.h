#pragma once
// The Dell Axim X51v window size the desktop fits a scale to: the 480x640 LCD and the 252 strip
// rows. A test checks it against deviceControlsWidth and deviceControlsHeight.

struct AximFitSize { int width, height; };

inline AximFitSize aximX51vWindowFit() {
    return {480, 640 + 252};
}
