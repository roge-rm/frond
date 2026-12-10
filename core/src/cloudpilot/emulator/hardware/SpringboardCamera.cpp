#include "SpringboardCamera.h"

#include <algorithm>
#include <utility>

#include "savestate/Chunk.h"

namespace {
constexpr uint16_t serialClock = 1;
constexpr uint16_t serialOut = 2;
constexpr uint16_t serialIn = 4;
constexpr uint16_t serialDrive = 8;

uint8_t Luminance(const uint8_t* px) {
    return (77u * px[0] + 150u * px[1] + 29u * px[2] + 128) >> 8;
}
}

void SpringboardCamera::SetSource(Capture source, Encode jpeg) {
    capture = std::move(source);
    encode = std::move(jpeg);
}

void SpringboardCamera::Reset() {
    control = bus = 0;
    address = 0;
    registers.fill(0);
    serialPage = serialRegister = serialDevice = serialByte = serialBit = serialWord = 0;
    serialActive = serialOutput = false;
    pixels.clear();
    rgb.clear();
    frameNumber = 0;
}

uint16_t SpringboardCamera::Read(unsigned offset) {
    switch (offset) {
        case 0: return control;
        case 2: return address;
        case 4: return address >> 16;
        case 8: return ReadPixels();
        case 10: return 0;  // The captured frame is ready for the next read.
        case 12: return bus | (serialOutput ? serialIn : 0);
        case 14: return 0xffff;
        default: return 0xffff;
    }
}

void SpringboardCamera::Write(unsigned offset, uint16_t value) {
    switch (offset) {
        case 0:
            if ((control ^ value) & 3) pixels.clear();
            control = value;
            break;
        case 2: address = (address & 0xffff0000) | value; break;
        case 4: address = (address & 0xffff) | (uint32_t(value) << 16); break;
        case 10:
            if (value & 1) {
                pixels.clear();
                ++frameNumber;
                if (control & 1) BuildPixels();
            }
            break;
        case 12: Clock(value); break;
        default: break;
    }
}

void SpringboardCamera::Clock(uint16_t value) {
    const bool wasClock = bus & serialClock;
    const bool clock = value & serialClock;
    const bool wasData = bus & serialOut;
    const bool data = value & serialOut;
    const bool drive = value & serialDrive;
    bus = value & ~serialIn;

    if (drive && clock && wasClock && wasData != data) {
        serialActive = !data;
        serialWord = serialBit = serialByte = 0;
        serialOutput = false;
        return;
    }
    if (!serialActive || wasClock || !clock) return;

    if (serialBit == 8) {
        serialOutput = serialDevice != 0xa0 && serialDevice != 0xa1;
        serialBit = serialByte = 0;
        if (serialWord != 255) ++serialWord;
        if (serialDevice == 0xa1 && serialWord > 2) ++serialRegister;
        return;
    }
    if (serialWord && serialDevice == 0xa1 && !drive) {
        const auto sensorAddress = uint8_t(serialRegister + (serialWord == 2));
        const auto index = 256 * serialPage + sensorAddress;
        // The JPEG controller's busy and error flags clear when the frame is ready.
        const uint8_t response = serialRegister == 0x0c ? registers[index] & ~0xc0 : registers[index];
        serialOutput = response & (0x80 >> serialBit);
    } else if (drive) {
        serialByte = (serialByte << 1) | data;
        if (serialBit == 7) {
            if (!serialWord) serialDevice = serialByte;
            else if (serialWord == 1) serialRegister = serialByte;
            else if (serialDevice == 0xa0 && serialRegister == 0xfe) serialPage = serialByte & 0xf;
            else if (serialDevice == 0xa0) registers[256 * serialPage + serialRegister++] = serialByte;
        }
    }
    ++serialBit;
}

void SpringboardCamera::BuildPixels() {
    const bool jpeg = control & 1;
    const unsigned width = jpeg ? 640 : PreviewWidth;
    const unsigned height = jpeg ? 480 : PreviewHeight;
    rgb.resize(width * height * 3);
    if (capture) capture(width, height, frameNumber, rgb);
    else std::fill(rgb.begin(), rgb.end(), 0);

    if (jpeg) {
        if (encode) pixels = encode(width, height, rgb);
        if (pixels.size() < 2 || pixels.size() > MaxPixels) pixels = {0xff, 0xd9};
        if (pixels.size() & 1) pixels.push_back(0);
        return;
    }

    const bool grey = control & 2;
    pixels.resize(PreviewWidth * PreviewHeight * (grey ? 1 : 4) / 2);
    if (grey) {
        for (unsigned i = 0; i < pixels.size(); ++i)
            // The guest's 4-bit grayscale palette runs from white to black.
            pixels[i] = ((255 - Luminance(&rgb[i * 6])) & 0xf0) | ((255 - Luminance(&rgb[i * 6 + 3])) >> 4);
    } else {
        for (unsigned i = 0; i < rgb.size() / 3; ++i) {
            const auto* px = &rgb[i * 3];
            const uint16_t value = (uint16_t(px[0] & 0xf8) << 8) | (uint16_t(px[1] & 0xfc) << 3) | (px[2] >> 3);
            pixels[2 * i] = value >> 8;
            pixels[2 * i + 1] = value;
        }
    }
}

uint16_t SpringboardCamera::ReadPixels() {
    if (pixels.empty()) BuildPixels();
    unsigned offset = address;
    if (!(control & 1)) {
        const unsigned rowBytes = control & 2 ? PreviewWidth / 2 : PreviewWidth * 2;
        const unsigned x = address % RowStride;
        offset = x < rowBytes ? address / RowStride * rowBytes + x : MaxPixels;
    }
    address += 2;
    if (offset >= pixels.size() - 1) return 0xffff;
    return (uint16_t(pixels[offset]) << 8) | pixels[offset + 1];
}

bool SpringboardCamera::Load(Chunk& chunk) {
    control = chunk.Get16();
    address = chunk.Get32();
    bus = chunk.Get16();
    serialPage = chunk.Get8();
    serialRegister = chunk.Get8();
    serialDevice = chunk.Get8();
    serialByte = chunk.Get8();
    serialBit = chunk.Get8();
    serialWord = chunk.Get8();
    serialActive = chunk.GetBool();
    serialOutput = chunk.GetBool();
    frameNumber = chunk.Get64();
    const auto size = chunk.Get32();
    if (size > MaxPixels || (size & 1) || serialBit > 8 || serialPage > 15) return false;
    pixels.resize(size);
    chunk.GetBuffer(registers.data(), registers.size());
    chunk.GetBuffer(pixels.data(), pixels.size());
    return !chunk.HasError();
}
