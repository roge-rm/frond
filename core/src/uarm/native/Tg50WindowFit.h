#pragma once
// The TG50 window sizes the desktop fits a scale to: the 320x320 LCD and the strip below it.
// tests/device-controls.cpp checks them against deviceControlsWidth and deviceControlsHeight.

struct Tg50FitSize { int width, height; };

// jogHidden: the jog tab is off. jogBesideKeyboard: the tab sits left of the keyboard, so the strip
// shrinks to fit beside it. Otherwise the tab is beside the LCD and adds 38 across, the strip
// scaling up to the body's width.
inline Tg50FitSize tg50WindowFit(bool keyboard, bool jogHidden, bool jogBesideKeyboard) {
    const bool beside = keyboard && jogBesideKeyboard;
    const int width = jogHidden || beside ? 320 : 358;
    const int height = keyboard ? (beside ? 525 : jogHidden ? 552 : 580) : (jogHidden ? 376 : 383);
    return {width, height};
}
