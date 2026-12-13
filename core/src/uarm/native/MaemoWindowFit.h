#pragma once
// The Nokia Maemo tablet window sizes the desktop fits a scale to: the key column left of the
// 800x480 LCD and, with the N810's or N900's slider open, the keyboard rows under it. A test checks
// them against deviceControlsWidth and deviceControlsHeight.

enum class MaemoFitModel { n770, n800, n810, n900 };

struct MaemoFitSize { int width, height; };

inline MaemoFitSize maemoWindowFit(MaemoFitModel model, bool keyboardOpen) {
    const int column[]={220,200,146,0},keyboard[]={0,0,258,196};
    const int i=int(model);
    return {800 + column[i], 480 + (keyboardOpen ? keyboard[i] : 0)};
}
