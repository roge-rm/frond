#pragma once
// The Handspring Visor family's window sizes the desktop fits a scale to: the 160x160 LCD, the
// 60 silkscreen rows and the strip below, 62 rows on the Visor body and 66 on the Edge. A test
// checks them against deviceControlsWidth, deviceControlsHeight and the silkscreen's height.

enum class VisorModel { visor, visorDeluxe, visorSolo, visorPlatinum, visorPrism, visorNeo, visorPro, visorEdge };

struct VisorFitSize { int width, height; };

// Every model but the Edge has the same body; only its colour changes.
inline VisorFitSize visorWindowFit(VisorModel model) {
    return {160, 160 + 60 + (model==VisorModel::visorEdge ? 66 : 62)};
}
