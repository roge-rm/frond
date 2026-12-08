#ifndef FROND_IPAQ210_NAND_IMAGE_H
#define FROND_IPAQ210_NAND_IMAGE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ipaq210Nand {
constexpr size_t pageData = 2048;
constexpr size_t pageSpare = 64;
constexpr size_t pageSize = pageData + pageSpare;
constexpr size_t pagesPerBlock = 64;
constexpr size_t blocks = 2048;
constexpr size_t imageBlocks = 417;
constexpr size_t imageBytes = imageBlocks * pagesPerBlock * pageSize;
constexpr size_t flashBytes = blocks * pagesPerBlock * pageSize;

constexpr size_t eccOffset = 40;  // Offset in the spare area.
constexpr size_t eccBytes = pageSpare - eccOffset;
using PageEcc = std::array<uint8_t, eccBytes>;

// Frond's DFC Hamming code for a page of 2048 data bytes.
PageEcc calculatePageEcc(const uint8_t* data);

constexpr char firmwareSha256[] = "63307c8532f515389ac830d39d9bd5f05bc57fcc60800fc928566bce6c29f121";
}

// Build a NAND store from the extracted HP update. Each page has data followed by spare bytes.
// On a rejected image flash is unchanged.
bool ipaq210NandImage(const uint8_t* image, size_t size, std::vector<uint8_t>& flash, std::string& error);

#endif
