#include "be300_image.h"
#include "sync/Sha256.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <filesystem>

namespace be300Image {
namespace {
using Symbols = std::array<unsigned, 6>;

// The ROM reverses each ten-bit symbol before using x^10 + x^3 + 1.
// In NAND order this is a right shift with feedback at bits 9 and 6.
struct Field {
    unsigned power[2046]{}, log[1024]{};
    static constexpr uint64_t mask = (1ull << 60) - 1;
    uint64_t feedback[4][1024]{};
    explicit Field(bool reflected) {
        unsigned v = 1;
        for (unsigned i = 0; i < 1023; ++i) {
            power[i] = power[i+1023] = v;
            log[v] = i;
            if (reflected) v = (v >> 1) ^ ((v & 1) ? 0x240 : 0);
            else v = (v << 1) ^ ((v & 512) ? 0x409 : 0);
        }
        Symbols generator{1};
        for (unsigned r = 0; r < 6; ++r) {
            for (int i = 5; i > 0; --i)
                generator[i] = generator[i-1] ^ mul(generator[i], power[r]);
            generator[0] = mul(generator[0], power[r]);
        }
        // Pack six ten-bit symbols and advance each possible input by up to three zeros.
        for (unsigned n = 0; n < 1024; ++n)
            for (unsigned j = 0; j < 6; ++j)
                feedback[0][n] |= uint64_t(mul(n, generator[j])) << (10 * j);
        for (unsigned k = 1; k < 4; ++k)
            for (unsigned n = 0; n < 1024; ++n) {
                auto bits = feedback[k-1][n];
                feedback[k][n] = ((bits << 10) & mask) ^ feedback[0][bits >> 50];
            }
    }
    unsigned mul(unsigned a, unsigned b) const {
        return a && b ? power[log[a]+log[b]] : 0;
    }
    unsigned div(unsigned a, unsigned b) const {
        return a ? power[log[a]+1023-log[b]] : 0;
    }
};
const Field gf(true);

uint64_t unpack(const uint8_t* page) {
    uint64_t bits = 0;
    for (int i = 527; i >= 520; --i) bits = bits << 8 | page[i];
    return bits;
}

void pack(uint8_t* page, uint64_t bits) {
    for (int i = 520; i < 528; ++i, bits >>= 8) page[i] = bits;
}

Symbols syndromes(const uint8_t* page) {
    Symbols s{};
    const auto bits = unpack(page);
    for (unsigned r = 0; r < 6; ++r) {
        for (unsigned i = 0; i < 520; ++i) s[r] = gf.mul(s[r], gf.power[r]) ^ page[i];
        for (int j = 5; j >= 0; --j) s[r] = gf.mul(s[r], gf.power[r]) ^ ((bits >> (10*j)) & 1023);
    }
    return s;
}

bool flip(uint8_t* p, unsigned exponent, unsigned v) {
    if (exponent < 6) pack(p, unpack(p) ^ (uint64_t(v) << (10*exponent)));
    else if (v < 256) p[525-exponent] ^= v;
    else return false;
    return true;
}

uint64_t parity(const uint8_t* page, const Field& field) {
    uint64_t bits = 0;
    for (unsigned i = 0; i < 520; i += 4) {
        bits = ((bits << 40) & Field::mask) ^
               field.feedback[3][page[i] ^ (bits >> 50)] ^
               field.feedback[2][page[i+1] ^ ((bits >> 40) & 1023)] ^
               field.feedback[1][page[i+2] ^ ((bits >> 30) & 1023)] ^
               field.feedback[0][page[i+3] ^ ((bits >> 20) & 1023)];
    }
    return bits;
}

// Old sessions can contain both synthetic spare bytes and guest writes.
// Accept only the exact parity or erased free page made by that encoder.
bool legacy(const uint8_t* page) {
    static const Field old(false);
    if (page[512] == 0xaa && page[513] == 0x55 &&
        std::all_of(page+514,page+528,[](uint8_t b){ return b == 255; }) &&
        std::all_of(page,page+512,[](uint8_t b){ return b == 255; })) return true;
    return parity(page, old) == unpack(page);
}
}

uint64_t remainder(const uint8_t* page, uint64_t input) {
    // The guest computes the six syndromes from this remainder itself.
    auto bits = parity(page, gf) ^ input;
    if (bits && input == (unpack(page) & ((1ull << 60) - 1)) && legacy(page)) return 0;
    return bits;
}

void encode(uint8_t* page) {
    pack(page, parity(page, gf));
}

int correct(uint8_t* page) {
    const auto s = syndromes(page);
    if (s == Symbols{} || legacy(page)) return 0;
    // For two errors, successive syndromes follow a second-order recurrence.
    unsigned det = gf.mul(s[0], s[2]) ^ gf.mul(s[1], s[1]);
    unsigned a = 0, b = 0;
    if (det) {
        a = gf.div(gf.mul(s[0],s[3]) ^ gf.mul(s[1],s[2]), det);
        b = gf.div(gf.mul(s[1],s[3]) ^ gf.mul(s[2],s[2]), det);
    } else if (s[0]) a = gf.div(s[1],s[0]);
    else return -1;
    unsigned roots[2]{}, count = 0;
    for (unsigned i = 0; i < 526; ++i)
        if (gf.mul(gf.power[i], gf.power[i] ^ a) == b) roots[count++] = i;
    if (count != (det ? 2u : 1u) || (det && !a)) return -1;
    uint8_t copy[pageSize];
    std::memcpy(copy,page,pageSize);
    unsigned v = det ? gf.div(s[1] ^ gf.mul(s[0],gf.power[roots[1]]),a) : s[0];
    if (!flip(copy,roots[0],v) || (det && !flip(copy,roots[1],s[0]^v)) ||
        syndromes(copy) != Symbols{}) return -1;
    std::memcpy(page,copy,pageSize);
    return count;
}

bool validRom(const Bytes& rom) {
    return rom.size() == 16384 && frondSync::Sha256Hex(rom.data(),rom.size()) ==
        "dcef0dc4b672596a4021a4e005d149835761a5906634028e7f5a4f008f31c9f3";
}

static Image inspect(const Bytes& rom, const Bytes& nand, Bytes* raw) {
    using frondSync::Sha256Hex;
    if (!validRom(rom)) return Image::invalid;
    if (nand.size() == 16777216 && Sha256Hex(nand.data(),nand.size()) ==
        "cfafca7f1bdcdd82f9a9980b4a684a9830562c8b8f19bc1287131c83a674d6ec") return Image::modified;
    Bytes logical;
    const bool spare = nand.size() == pageSize * pages;
    if (spare) {
        logical.resize(logicalBlocks * 16384);
        std::array<bool,logicalBlocks> seen{};
        for (unsigned i = 0; i < pages; i += 32) {
            auto block = nand.data() + i * pageSize;
            auto tag = block + 512;
            if (tag[0] != 0xaa || tag[1] != 0x55 || tag[2] != 15) continue;
            unsigned n = tag[4] + 256u * tag[5];
            if (tag[6] || tag[7] || n >= logicalBlocks || seen[n]) return Image::invalid;
            seen[n] = true;
            for (unsigned j = 0; j < 32; ++j)
                std::memcpy(logical.data()+16384*n+512*j,block+j*pageSize,512);
        }
        if (std::find(seen.begin(),seen.end(),false) != seen.end()) return Image::invalid;
    }
    const auto& data = spare ? logical : nand;
    if (data.size() != logicalBlocks * 16384) return Image::invalid;
    // A unit dump may have different user files after the system partition.
    auto hash = Sha256Hex(data.data(),data.size());
    // CE 3.0 platform releases 002203 and 002202 share a partition boundary.
    const auto ce3 = Sha256Hex(data.data(), 0x3b4000);
    Image kind;
    if (hash == "991eedecd555265618b575b41ee7f55efc1f65361bbdc632d054cb4c4e02d516" ||
        ce3 == "5926ee29ac83eb5fcbfde08b495e3ec73733fcc32927e48bd6f7db6aca3619f6" ||
        ce3 == "a1388b3692a400b8fa9546177d47a751190e98a195da93c6bab221c0a7ac9e19")
        kind = Image::ce3;
    else if (hash == "5406ccdb075239aaa4f95b82a7d8bc07a5f4fac78dfa1ad4145dac1d633e01fd" ||
        Sha256Hex(data.data(),0x39c000) == "4cff8fd342a35de20d372a1f8abd5c07e03cd120b81fbb42a18b7b164deff326")
        kind = Image::net;
    else return Image::invalid;
    if (!raw) return kind;
    if (spare) *raw = nand;
    else {
        Bytes built(pageSize * pages,0xff);
        for (unsigned i = 0; i < pages; ++i) {
            auto p = built.data()+pageSize*i;
            p[512] = 0xaa;
            p[513] = 0x55;
            if (i/32 < logicalBlocks) {
                std::memcpy(p,data.data()+512*i,512);
                p[514] = 15;
                for (int j = 0; j < 4; ++j) p[516+j] = (i/32) >> (8*j);
            }
            encode(p);
        }
        raw->swap(built);
    }
    return kind;
}

Image import(const Bytes& rom, const Bytes& nand, Bytes& raw) {
    return inspect(rom, nand, &raw);
}

bool acceptsFiles(const std::string& rom, const std::string& nand) {
    auto read = [](const std::string& path, bool boot) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(std::filesystem::u8path(path), error)) return Bytes{};
        std::ifstream stream(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
        auto size = stream.tellg();
        if (boot ? size != 16384 : (size != logicalBlocks * 16384 && size != pages * pageSize))
            return Bytes{};
        Bytes bytes(static_cast<size_t>(size));
        if (!stream.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return Bytes{};
        return bytes;
    };
    const auto boot = read(rom, true);
    return nand.empty() ? validRom(boot) : inspect(boot, read(nand, false), nullptr) == Image::ce3;
}
}
