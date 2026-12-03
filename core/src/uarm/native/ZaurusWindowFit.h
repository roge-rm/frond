#pragma once
// The Zaurus window size the desktop fits a scale to: the clamshell, its 640x480 LCD with the icon
// strip beside it and the keyboard below, scaled to the LCD and strip's width. The view style
// (532x704) fits inside it. With the keyboard hidden the window is the bare 640x480 screen.
// tests/zaurus-art.cpp checks it against zaurusDeviceLayout.

struct ZaurusFitSize { int width, height; };

inline ZaurusFitSize zaurusWindowFit(bool keyboard = true) {
    return keyboard ? ZaurusFitSize{704, 480 + 389} : ZaurusFitSize{640, 480};
}
