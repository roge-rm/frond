#ifndef FROND_PALM_NET_CML_H
#define FROND_PALM_NET_CML_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace frondRadio::palmNet {

struct RgbaImage {
    unsigned width;
    unsigned height;
    std::vector<uint8_t> pixels;
};

using ImageLoader = std::function<std::optional<RgbaImage>(std::string_view)>;

std::vector<std::string> HtmlImageUrls(std::string_view html, std::string_view pageUrl);

// The page is UTF-8. The image loader receives resolved HTTP or HTTPS URLs.
std::optional<std::vector<uint8_t>> HtmlToCml(std::string_view html, std::string_view pageUrl,
                                             const ImageLoader& loadImage = {},
                                             size_t limit = 64 * 1024);

}  // namespace frondRadio::palmNet

#endif
