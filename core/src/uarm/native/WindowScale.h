#pragma once

#include <cmath>
#include <cstdlib>
#include <string>

// A --window-scale value: any number from 1 to 8 (the desktop sends quarter steps times the screen's scale).
inline bool parseWindowScale(const std::string& value, float& scale) {
    char* end = nullptr;
    const float parsed = std::strtof(value.c_str(), &end);
    if (value.empty() || end != value.c_str() + value.size() || !std::isfinite(parsed) || parsed < 1.f || parsed > 8.f) return false;
    scale = parsed;
    return true;
}

// Window sizes are logical pixels; reserve space for the window frame.
inline float fittingWindowScale(int width, int height, int availableWidth, int availableHeight) {
    for (int quarters = 8; quarters > 4; --quarters) {
        const float scale = quarters / 4.f;
        if (width * scale + 16 <= availableWidth && height * scale + 48 <= availableHeight)
            return scale;
    }
    return 1.f;
}
