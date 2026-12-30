#pragma once
#include <cstdint>
#include <vector>
#include <string>

namespace be300Image {
using Bytes = std::vector<uint8_t>;
constexpr unsigned pageSize = 528, pages = 32768, logicalBlocks = 1004;
enum class Image { invalid, ce3, net, modified };

bool acceptsFiles(const std::string& rom, const std::string& nand = {});
bool validRom(const Bytes& rom);
Image import(const Bytes& rom, const Bytes& nand, Bytes& raw);
uint64_t remainder(const uint8_t* page, uint64_t input);
void encode(uint8_t* page);
// Returns the number of corrected symbols, or -1 for an uncorrectable page.
int correct(uint8_t* page);
}
