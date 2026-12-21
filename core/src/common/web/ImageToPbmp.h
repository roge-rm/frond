#pragma once

// Web images into the Palm bitmaps Blazer 2 draws (image/vnd.palm.pbmp, a plain BitmapType).
// PNG, JPEG and GIF (first frame) are decoded with stb_image, shrunk to fit Blazer's page,
// put on white where they're see-through, then reduced to the depth Blazer asked for with
// Floyd-Steinberg dithering:
//   1, 2, 4 bits: greys, version 1 bitmaps, 0 is white;
//   8 bits colour: the Palm OS system palette, version 2;
//   16 bits colour: RGB 565 direct colour, version 2.
// Image data comes from any web site: sizes are checked before decoding and every buffer is
// sized from the checked numbers. Runs on the web service's worker.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace frondWeb {

struct PbmpLimits {
    int maxWidth{153};   // Blazer's page width on a 160-pixel screen
    int maxHeight{200};  // keeps a 16-bit bitmap under 64 KB
    int maxSide{8192};   // larger images aren't decoded
    uint64_t maxPixels{4'000'000};
};

// Empty if the data isn't an image that can be read within the limits.
std::string ImageToPbmp(std::string_view data, bool colour, int depth, const PbmpLimits& limits = {});

// A small crossed box for an image that couldn't be loaded.
std::string BrokenImagePbmp(bool colour, int depth);

// PNG, JPEG or GIF by their first bytes, whatever the content type says.
bool LooksLikeImage(std::string_view data);

// The Palm OS 3.5 system palette, 0xRRGGBB, for 8-bit bitmaps without a colour table.
uint32_t PalmPaletteColour(int index);

}  // namespace frondWeb
