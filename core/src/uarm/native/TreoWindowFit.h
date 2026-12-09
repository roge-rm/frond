#pragma once
// The Handspring Treo 90, 180, 180g, 270 and 300 window sizes the desktop fits a scale to: the
// 160x160 LCD and the strip below, on the 90, 180, 270 and 300 107 rows with the keyboard or 39
// with it hidden, and on the 180g the 60 silkscreen rows and 39 strip rows, keyboard or not. A
// test checks them against deviceControlsWidth, deviceControlsHeight and the silkscreen's height.

enum class TreoFitModel { treo90, treo180, treo180g, treo270, treo300 };

struct TreoFitSize { int width, height; };

inline TreoFitSize treoWindowFit(TreoFitModel model, bool keyboard) {
    return {160, 160 + (model==TreoFitModel::treo180g ? 60 + 39 : keyboard ? 107 : 39)};
}
