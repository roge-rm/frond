#include "SpringboardMiniJam.h"

#include <algorithm>
#include <cmath>
#include <utility>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "../../../../../vendor/minimp3/minimp3.h"

namespace {
constexpr unsigned blockSize = 512;
constexpr unsigned maxBlockTransfer = 65535;

struct CardSize {
    unsigned count, multiplier;
};

CardSize CsdSize(size_t size) {
    const auto blocks = size / blockSize;
    for (unsigned mul = 0; mul <= 7; ++mul) {
        const auto factor = 1u << (mul + 2);
        if (blocks % factor == 0 && blocks / factor <= 4096) return {unsigned(blocks / factor), mul};
    }
    return {};
}
}

bool SpringboardMiniJam::ImageSizeValid(size_t size) {
    return size >= 4 * blockSize && size <= maxImageSize && size % blockSize == 0 && CsdSize(size).count;
}

bool SpringboardMiniJam::Mount(unsigned slot, std::vector<uint8_t> image) {
    if (slot >= images.size() || !ImageSizeValid(image.size())) return false;
    Eject(slot);
    uint32_t id = image.size();
    for (unsigned i = 0; i < blockSize; ++i) id = (id ^ image[i]) * 16777619u;
    cardId[slot] = (id & 0xffffff) | 1;
    images[slot] = std::move(image);
    return true;
}

void SpringboardMiniJam::Eject(unsigned slot) {
    if (slot >= images.size()) return;
    if (playSlot == slot) {
        playing = false;
        playStream.clear();
        playBlocks.clear();
        playOffset = 0;
    }
    initialized = false;
    images[slot].clear();
    cardId[slot] = 0;
}

void SpringboardMiniJam::Reset() {
    ready = initialized = playing = dspOn = muted = false;
    playStream.clear();
    playBlocks.clear();
    playOffset = 0;
    request.clear();
    reply.clear();
    replyOffset = 0;
}

uint8_t SpringboardMiniJam::Read(unsigned offset) {
    if (offset == 1) return ready ? 0 : 1;
    if (offset == data + 1 && replyOffset < reply.size()) return reply[replyOffset++];
    return 0xff;
}

void SpringboardMiniJam::Write(unsigned offset, uint8_t value) {
    if (offset == 0) {
        Reset();
        ready = (value & 0x80) != 0;
    } else if (offset == data && ready) {
        if (request.empty()) {
            reply.clear();
            replyOffset = 0;
        }
        request.push_back(value);
        size_t length = CommandLength(request.front());
        if (request.front() == 0x14 && request.size() >= length) length += Argument(2, 2);
        if (length > maxBlockTransfer + 8) request.clear();
        else if (request.size() == length) {
            Execute();
            request.clear();
        }
    }
}

size_t SpringboardMiniJam::CommandLength(uint8_t command) const {
    switch (command) {
        case 0x02: return 4;
        case 0x12: return 2;
        case 0x13:
        case 0x14: return 8;
        case 0x15: return 12;
        case 0x18: return 13;
        case 0x19: return 11;
        case 0x22:
            if (request.size() < 2) return 2;
            if (request[1] == 4 && request.size() >= 4 && !request[2] && (request[3] & 0xf0) == 0x90)
                return 7;
            return 2 + request[1];
        case 0x23: return request.size() >= 2 ? 2 + request[1] : 2;
        default: return 1;
    }
}

uint32_t SpringboardMiniJam::Argument(unsigned start, unsigned count) const {
    uint32_t value = 0;
    for (unsigned i = start; i < start + count; ++i) value = (value << 8) | request[i];
    return value;
}

void SpringboardMiniJam::MakeCsd(unsigned slot) {
    reply.assign(32, 0);
    if (slot >= images.size() || images[slot].empty()) return;
    const auto card = CsdSize(images[slot].size());
    const auto size = card.count - 1;
    reply[11] = cardId[slot] >> 16;
    reply[12] = cardId[slot] >> 8;
    reply[13] = cardId[slot];
    reply[16] = 0x10;
    reply[21] = 9;  // 512-byte read block.
    reply[22] = 0x80 | (size >> 10);  // The driver requires the media-ready flag.
    reply[23] = size >> 2;
    reply[24] = (size & 3) << 6;
    reply[25] = (card.multiplier >> 1) & 3;
    reply[26] = (card.multiplier & 1) << 7;
    reply[28] = 2;
    reply[29] = 0x40;  // 512-byte write block.
}

void SpringboardMiniJam::Execute() {
    switch (request[0]) {
        case 0x01: {
            const unsigned fitted = (!images[0].empty() ? 1 : 0) | (!images[1].empty() ? 2 : 0);
            reply = {uint8_t(playing ? 0x20 : 0),
                     uint8_t(fitted | (initialized ? 8 : 0) | (dspOn ? 16 : 0))};
            break;
        }
        case 0x0f: reply = {3, 2}; break;
        case 0x10: initialized = false; break;
        case 0x11: initialized = true; break;
        case 0x12: MakeCsd(request[1] & 1); break;
        case 0x13:
        case 0x14: {
            auto& image = images[request[1] & 1];
            const auto count = Argument(2, 2);
            const size_t offset = Argument(4, 4);
            if (offset <= image.size() && count <= image.size() - offset) {
                if (request[0] == 0x13) reply.assign(image.begin() + offset, image.begin() + offset + count);
                else std::copy(request.begin() + 8, request.end(), image.begin() + offset);
            }
            break;
        }
        case 0x15:
            StartPlaying(request[1] & 1, size_t(Argument(7, 3)) * 256, Argument(3, 4), Argument(10, 2));
            break;
        case 0x16: {
            const auto remaining = playStream.size() - playOffset;
            const uint32_t counter = 0u - uint32_t(remaining);
            const auto block = playOffset / sectorPayload;
            const auto location = block < playBlocks.size() ? playBlocks[block] : 0;
            reply = {uint8_t(counter >> 16), uint8_t(counter >> 8), uint8_t(counter),
                     uint8_t(location >> 8), uint8_t(location)};
            break;
        }
        case 0x17: playing = false; break;
        case 0x18: {
            auto& image = images[request[1] & 1];
            size_t offset = size_t(Argument(3, 3)) * 256;
            if (offset >= image.size() || offset % blockSize) break;
            uint32_t previous = Argument(6, 3);
            const auto blocks = std::min<size_t>(Argument(9, 4), (image.size() - offset) / blockSize);
            for (size_t i = 0; i < blocks; ++i, offset += blockSize) {
                auto* raw = image.data() + offset;
                std::fill_n(raw, sectorPayload, 0);
                const uint32_t next = offset + blockSize < image.size() ? (offset + blockSize) / 256 : 0;
                for (unsigned byte = 0; byte < 3; ++byte) {
                    raw[506 + byte] = previous >> (16 - byte * 8);
                    raw[509 + byte] = next >> (16 - byte * 8);
                }
                previous = offset / 256;
            }
            break;
        }
        case 0x20: dspOn = false; playing = false; break;
        case 0x21: dspOn = true; break;
        case 0x22:
            if (request.size() == 8 && request[2] == 0x14) reply.assign(4, 0);
            if (request.size() == 6 && request[2] == 2 && request[3] == 4) reply.assign(2, 0);
            if (request.size() == 6 && request[2] == 4) reply.assign(4, 0);
            if (request.size() == 7 && request[2] == 0) {
                const unsigned reg = ((request[3] & 15) << 4) | (request[4] >> 4);
                const unsigned bits = (request[4] & 15) | (request[5] << 12) | (request[6] << 4);
                if (reg == 0xaa) muted = (bits & 1) != 0;
                if (reg == 0x6b) {
                    const int coefficient = bits >= 0x80000 ? int(bits) - 0x100000 : int(bits);
                    bass = std::clamp(15 + int(std::lround(coefficient * (15.0 / 400000))), 0, 30);
                }
            }
            break;
        case 0x23:
            if (request.size() == 5 && request[2] == 0xc2)
                volume = std::min(104u, unsigned(request[3]) + request[4]);
            break;
        case 0xa5: reply = {0x5a, 0}; break;
        case 0x5a: reply = {0xa5, 0}; break;
        default: break;
    }
}

void SpringboardMiniJam::StartPlaying(unsigned slot, size_t offset, size_t length, unsigned skip) {
    playSlot = slot;
    playStream.clear();
    playBlocks.clear();
    const auto& image = images[slot];
    length = std::min(length, (image.size() / blockSize) * sectorPayload);
    std::vector<bool> seen(image.size() / blockSize);
    // MiniJam links the last six bytes of each sector using addresses in 256-byte units.
    while (length && offset && !(offset % blockSize) && offset < image.size() && !seen[offset / blockSize]) {
        seen[offset / blockSize] = true;
        const auto* raw = image.data() + offset;
        const size_t bytes = std::min(length, size_t(sectorPayload));
        playBlocks.push_back(offset / 256);
        playStream.insert(playStream.end(), raw, raw + bytes);
        length -= bytes;
        offset = size_t((raw[509] << 16) | (raw[510] << 8) | raw[511]) * 256;
    }
    playOffset = std::min(playStream.size(), size_t(skip) * sectorPayload);
    playing = playOffset < playStream.size();
    phase = pcmIndex = pcmFrames = pcmRate = decodedFrames = 0;
    bassState = 0;
    mp3dec_init(&decoder);
}

bool SpringboardMiniJam::Decode() {
    while (playOffset < playStream.size()) {
        mp3dec_frame_info_t info{};
        const int count = mp3dec_decode_frame(&decoder, playStream.data() + playOffset, playStream.size() - playOffset,
                                              pcm.data(), &info);
        if (info.frame_bytes <= 0) break;
        playOffset += info.frame_bytes;
        if (count <= 0 || info.hz <= 0) continue;
        if (info.channels == 2) {
            for (int i = 0; i < count; ++i) pcm[i] = (int(pcm[i * 2]) + pcm[i * 2 + 1]) / 2;
        }
        pcmIndex = 0;
        pcmFrames = count;
        pcmRate = info.hz;
        ++decodedFrames;
        return true;
    }
    playing = false;
    return false;
}

void SpringboardMiniJam::Mix(std::vector<int16_t>& samples) {
    for (auto& sample : samples) {
        if (!playing || (pcmIndex >= pcmFrames && !Decode())) break;
        const double source = pcm[pcmIndex];
        bassState += 0.018 * (source - bassState);
        const double shaped = source + (double(bass) - 15) / 15 * 0.65 * bassState;
        sample = std::clamp(int(sample + (muted ? 0 : shaped * volume / 104)), -32768, 32767);
        phase += pcmRate;
        pcmIndex += phase / sampleRate;
        phase %= sampleRate;
    }
}
