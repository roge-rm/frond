#ifndef FROND_STORAGE_ZAURUS_LC_FONTS_H
#define FROND_STORAGE_ZAURUS_LC_FONTS_H

#include <cstdint>
#include <vector>

// Look-alike Zaurus LC Fonts for machines without a CS0 dump, made by tools/make-zaurus-lcfonts.py
// from M+ BITMAP FONTS, Shinonome and Noto Sans CJK JP (see licences/).
namespace frondZaurusLcFonts {

// Pixel heights, in the order of Sharp's CS0 resource table.
inline constexpr int heights[] = {10, 12, 16, 18, 20, 24, 36};

// The seven QPF files, lcfont_{height * 10}_50_t10.qpf in `heights` order. Decodes about 3.5 MB
// each call; throws std::runtime_error if the bundled data is damaged.
std::vector<std::vector<uint8_t>> qpfs();

}  // namespace frondZaurusLcFonts

#endif
