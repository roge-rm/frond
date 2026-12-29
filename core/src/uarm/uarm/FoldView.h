#pragma once

// A machine that folds shut with a second screen on its cover, and the size of the screen in use.
struct FoldView {
    bool open;
    int width, height;
    bool operator==(const FoldView& other) const { return open == other.open && width == other.width && height == other.height; }
    bool operator!=(const FoldView& other) const { return !(*this == other); }
};
