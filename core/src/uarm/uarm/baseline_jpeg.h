#pragma once

#include <cstdint>
#include <vector>

// A baseline JPEG file (4:2:2, integer arithmetic, so the same everywhere) from RGB24 rows, top line first.
// Width and height are multiples of 16 and 8. scale is the usual quality scale in percent: 100 is quality 50, 40
// is quality 80. With thumb the file starts with an Exif block that holds a 160x120 JPEG of thumb.
std::vector<uint8_t> baselineJpeg(const uint8_t* rgb, uint32_t width, uint32_t height, uint32_t scale,
                                  const uint8_t* thumb = nullptr);
