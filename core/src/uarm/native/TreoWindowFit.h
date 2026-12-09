#pragma once
// The Handspring Treo 90, 180, 180g, 270 and 300 window sizes the desktop fits a scale to: the
// 160x160 LCD and the strip below, 107 rows with the keyboard on the 90, 180, 270 and 300, and on
// the 180g the 60 silkscreen rows and 39 strip rows. A test checks them against
// deviceControlsWidth, deviceControlsHeight and the silkscreen's height.

enum class TreoFitModel { treo90, treo180, treo180g, treo270, treo300 };

struct TreoFitSize { int width, height; };

inline TreoFitSize treoWindowFit(TreoFitModel model) {
    return {160, 160 + (model==TreoFitModel::treo180g ? 60 + 39 : 107)};
}
