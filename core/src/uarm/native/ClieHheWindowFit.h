#pragma once
// The Handheld Engine CLIEs' window sizes the desktop fits a scale to: the LCD, the jog tab and the
// strip below it. A test checks them against deviceControlsWidth and deviceControlsHeight.

enum class ClieHhe { ux50, ux40, th55, vz90 };

struct ClieHheFitSize { int width, height; };

// jogHidden: the jog tab is off. Otherwise the tab is beside the LCD and adds 38 across, except
// on a UX with its keyboard shown, where it always sits left of the base and the strip shrinks to
// fit beside it, rounded up. The UX strip is all keyboard below its first 130 rows. The TH55 and
// VZ90 have no silkscreen or keyboard to put the tab beside, so jogBesideKeyboard changes nothing.
inline ClieHheFitSize clieHheWindowFit(ClieHhe model, bool keyboard, bool jogHidden, bool jogBesideKeyboard) {
    constexpr int tab = 38;
    const bool ux = model == ClieHhe::ux50 || model == ClieHhe::ux40;
    const int lcdWidth = model == ClieHhe::th55 ? 320 : 480, lcdHeight = model == ClieHhe::th55 ? 480 : 320;
    const int strip = ux ? (keyboard ? 419 : 130) : model == ClieHhe::th55 ? 100 : 198;
    if (jogHidden) return {lcdWidth, lcdHeight + strip};
    (void)jogBesideKeyboard;
    if (ux && keyboard)
        return {lcdWidth, lcdHeight + (strip * (lcdWidth - tab) + lcdWidth - 1) / lcdWidth};
    return {lcdWidth + tab, lcdHeight + strip};
}
