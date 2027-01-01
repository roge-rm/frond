#pragma once
// The window sizes of a machine that folds shut, open and closed, for the desktop to fit a scale to.
// survey-art checks them against deviceControlsWidth and deviceControlsHeight.

struct FoldFitSize { int width, height; };

inline FoldFitSize nokia9300WindowFit(bool open, bool keyboard, bool screenOnly) {
    if (open) return screenOnly ? FoldFitSize{640, 200} : FoldFitSize{826, 200 + (keyboard ? 264 : 0)};
    return screenOnly ? FoldFitSize{128, 128} : FoldFitSize{194, 128 + (keyboard ? 230 : 0)};
}

inline FoldFitSize nokia9500WindowFit(bool open, bool keyboard, bool screenOnly) {
    if (open) return screenOnly ? FoldFitSize{640, 200} : FoldFitSize{808, 200 + (keyboard ? 260 : 0)};
    return screenOnly ? FoldFitSize{128, 128} : FoldFitSize{176, 128 + (keyboard ? 200 : 0)};
}

inline FoldFitSize nokia9210WindowFit(bool open, bool keyboard, bool screenOnly) {
    if (open) return screenOnly ? FoldFitSize{640, 200} : FoldFitSize{768, 200 + (keyboard ? 248 : 0)};
    return screenOnly ? FoldFitSize{84, 48} : FoldFitSize{252, 48 + (keyboard ? 316 : 0)};
}
