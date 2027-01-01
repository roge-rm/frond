#pragma once
// The window sizes of a machine that folds shut, open and closed, for the desktop to fit a scale to.
// survey-art checks them against deviceControlsWidth and deviceControlsHeight.

struct FoldFitSize { int width, height; };

inline FoldFitSize nokia9300WindowFit(bool open, bool keyboard, bool screenOnly) {
    if (open) return screenOnly ? FoldFitSize{640, 200} : FoldFitSize{826, 200 + (keyboard ? 264 : 0)};
    return screenOnly ? FoldFitSize{128, 128} : FoldFitSize{194, 128 + (keyboard ? 264 : 0)};
}

inline FoldFitSize nokia9500WindowFit(bool open, bool keyboard, bool screenOnly) {
    if (open) return screenOnly ? FoldFitSize{640, 200} : FoldFitSize{808, 200 + (keyboard ? 260 : 0)};
    return screenOnly ? FoldFitSize{128, 128} : FoldFitSize{188, 128 + (keyboard ? 269 : 0)};
}

inline FoldFitSize nokia9210WindowFit(bool open, bool keyboard, bool screenOnly) {
    if (open) return screenOnly ? FoldFitSize{640, 200} : FoldFitSize{768, 200 + (keyboard ? 248 : 0)};
    return screenOnly ? FoldFitSize{84, 48} : FoldFitSize{126, 48 + (keyboard ? 158 : 0)};
}

inline FoldFitSize nokiaE90WindowFit(bool open, bool keyboard, bool screenOnly) {
    if (open) return screenOnly ? FoldFitSize{800, 352} : FoldFitSize{1062, 352 + (keyboard ? 416 : 0)};
    return screenOnly ? FoldFitSize{240, 320} : FoldFitSize{332, 320 + (keyboard ? 361 : 0)};
}
