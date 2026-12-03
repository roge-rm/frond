#pragma once
// The Treo 650 window size the desktop fits a scale to: the 320x320 LCD and the strip below it,
// the whole keyboard or with it hidden only the bar. tests/palm-candidate-art.cpp checks it
// against deviceControlsHeight.

struct Treo650FitSize { int width, height; };

inline Treo650FitSize treo650WindowFit(bool keyboard) {
    return {320, 320 + (keyboard ? 252 : 97)};
}
