#pragma once
// The Handspring Visor EZ family's window sizes the desktop fits a scale to: the 160x160 LCD, the
// 60 silkscreen rows and the 62-row strip below. A test checks them against deviceControlsWidth,
// deviceControlsHeight and the silkscreen's height.

enum class VisorModel { visor, visorDeluxe, visorSolo };

struct VisorFitSize { int width, height; };

// Every model has the same body; only its colour changes.
inline VisorFitSize visorWindowFit(VisorModel model) {
    (void)model;
    return {160, 160 + 60 + 62};
}
