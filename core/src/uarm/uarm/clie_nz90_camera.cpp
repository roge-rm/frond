#include "clie_nz90_camera.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "baseline_jpeg.h"

namespace {
constexpr uint8_t deviceDescriptor[18] = {18, 1, 0x10, 0x01, 0, 0, 0, 64, 0x06, 0x16, 0x52, 0x20, 0, 1, 0, 0, 0, 1};
constexpr uint8_t configurationDescriptor[39] = {
    9, 2, 39, 0,    1, 1, 0,  0xc0, 0,  // self powered
    9, 4, 0,  0,    3, 0xff, 0, 0,  0,
    7, 5, 0x81, 3, 8,  0, 1,
    7, 5, 0x82, 2, 64, 0, 0,
    7, 5, 0x03, 2, 64, 0, 0,
};
constexpr uint8_t languages[4] = {4, 3, 0x09, 0x04};
constexpr uint64_t millisecond = 1000000;
// In a report's time until its request is over, with the delay in the other bits.
constexpr uint64_t held = 1ull << 63;
enum : uint8_t { ready = 0x02 };
// The report's event bits while a picture is taken.
// CLIE Camera S makes the picture's folder on a Memory Stick at closed, and CamLib writes into it soon after filed.
enum : uint8_t { accepted = 0x40, closed = 0x20, shutter = 0x10, taken = 0x02, filed = 0x08 };
}  // namespace

ClieNz90Camera::ClieNz90Camera(GetEmuTime time, std::function<bool()> powered, Picture picture)
    : time(time), powered(std::move(powered)), picture(std::move(picture)),
      trace(std::getenv("FROND_NZ90_CAMERA_TRACE") != nullptr) {}

void ClieNz90Camera::Reset() {
    BusReset();
    registers.fill(0);
    viewfinderAt = 0;
    DropFiles();
}

void ClieNz90Camera::DropFiles() {
    files.clear();
    blockAt = blockLeft = blockReport = 0;
}

void ClieNz90Camera::DropOldest() {
    if (!files.empty()) files.erase(files.begin());
    blockAt = blockLeft = blockReport = 0;
}

uint32_t ClieNz90Camera::BlockBytes() const {
    const uint32_t size = FileSize();
    return blockAt < size ? std::min(blockLeft, size - blockAt) : 0;
}

void ClieNz90Camera::BusReset() {
    address = nextAddress = configured = 0;
    request = {};
    received = replySize = replySent = stalled = 0;
    reportCount = 0;
    blockAt = blockLeft = blockReport = 0;
    // The camera loses its settings with its power.
    if (!powered()) {
        registers.fill(0);
        viewfinderAt = 0;
        DropFiles();
    }
}

unsigned ClieNz90Camera::RegisterSize(unsigned number) {
    switch (number) {
        case 0x04: case 0x05: case 0x11: case 0x30: case 0x31: case 0x34: case 0x35: case 0x36: case 0x37:
        case 0x38: case 0x39: case 0x46: case 0x47: return 2;
        case 0x0a: case 0x16: case 0x17: case 0x23: return 4;
        case 0x13: return 5;
        case 0x29: case 0x2a: case 0x2d: return 6;
        case 0x0e: case 0x12: return 8;
        case 0x3e: case 0x3f: return 0;
        default: return 1;
    }
}

int ClieNz90Camera::Setup(unsigned to, const uint8_t packet[8]) {
    if (to != address) return silent;
    ReleaseReports();
    std::memcpy(request.data(), packet, 8);
    received = replySize = replySent = stalled = 0;
    const unsigned length = request[6] | request[7] << 8;
    if ((request[0] & 0x80) || !length) {
        if (request[0] & 0x40) Vendor();
        else Standard();
        replySize = std::min(replySize, length);
    }
    return 0;
}

void ClieNz90Camera::Reply(const uint8_t* data, unsigned size) {
    replySize = std::min<unsigned>(size, reply.size());
    std::memcpy(reply.data(), data, replySize);
}

void ClieNz90Camera::Standard() {
    const unsigned value = request[2] | request[3] << 8;
    if (trace)
        std::fprintf(stderr, "camera request %02x %02x value %04x length %u\n", request[0], request[1], value,
                     request[6] | request[7] << 8);
    switch (request[1]) {
        case 0:
        case 10: {
            const uint8_t zero[2]{};
            Reply(zero, request[1] ? 1 : 2);
            break;
        }
        case 1:
        case 3:
        case 11: break;
        case 5: nextAddress = value & 0x7f; break;
        case 6:
            if (value >> 8 == 1) Reply(deviceDescriptor, sizeof(deviceDescriptor));
            else if (value >> 8 == 2) Reply(configurationDescriptor, sizeof(configurationDescriptor));
            else if (value == 0x300) Reply(languages, sizeof(languages));
            else stalled = 1;
            break;
        case 8: {
            const uint8_t value = uint8_t(configured);
            Reply(&value, 1);
            break;
        }
        case 9: configured = value & 0xff; break;
        default: stalled = 1; break;
    }
}

void ClieNz90Camera::Send(uint64_t delay, uint16_t code, uint8_t events, uint8_t registerNumber) {
    if (reportCount == reports.size()) return;
    // CamLib tells the app about an event only while the camera isn't ready.
    const uint8_t state = events && code == 0xb003 ? 0 : ready;
    Queue({held | delay, {state, events, 0, uint8_t(code >> 8), uint8_t(code), registerNumber, 0, 0}});
}

void ClieNz90Camera::Queue(Report report) {
    unsigned slot = reportCount++;
    for (; slot && reports[slot - 1].at > report.at; --slot) reports[slot] = reports[slot - 1];
    reports[slot] = report;
}

// A request's reports are timed from the end of its status stage. The ROM's driver doesn't keep the USB chip's
// interrupt out while it sets up a stage, so a report in the middle of a request can spoil the chip's registers.
void ClieNz90Camera::ReleaseReports() {
    const auto waiting = reports;
    const uint32_t count = std::exchange(reportCount, 0);
    for (uint32_t i = 0; i < count; ++i)
        Queue({waiting[i].at & held ? Now() + (waiting[i].at & ~held) : waiting[i].at, waiting[i].data});
}

void ClieNz90Camera::Capture() {
    std::vector<uint8_t> rgb, thumb;
    // CLIE Camera S sets the size in register 0x22 and the quality in 0x20: standard, fine or economy.
    uint32_t width = 1600, height = 1200;
    switch (registers[0x22 * 8]) {
        case 0: width = 320; height = 240; break;
        case 1: width = 320; height = 480; break;
        case 2: width = 640; height = 480; break;
        case 3: width = 800; height = 600; break;
        case 5: width = 1280; height = 960; break;
        case 7: height = 1072; break;
        default: break;
    }
    const uint8_t quality = registers[0x20 * 8];
    const uint32_t scale = quality == 1 ? 20 : quality == 2 ? 80 : 40;
    picture(width, height, rgb);
    picture(160, 120, thumb);
    auto file = baselineJpeg(rgb.data(), width, height, scale, thumb.data());
    // CamLib reads whole 16 bit words.
    if (file.size() & 1) file.push_back(0);
    files.push_back(std::move(file));
}

void ClieNz90Camera::Vendor() {
    const uint16_t code = uint16_t(request[1] << 8 | request[2]);
    const unsigned number = request[3];
    if (trace) {
        std::fprintf(stderr, "camera %04x register %02x index %02x%02x length %u", code, number,
                     request[5], request[4], request[6] | request[7] << 8);
        for (unsigned i = 0; i < received && i < 16; ++i) std::fprintf(stderr, " %02x", reply[i]);
        std::fprintf(stderr, "\n");
    }
    switch (code) {
        case 0xb9ff: {
            uint8_t data[9]{uint8_t(number)};
            if (number == 0x12) {
                const uint32_t size = FileSize();
                for (unsigned i = 0; i < 4; ++i) data[5 + i] = uint8_t(size >> (24 - 8 * i));
            } else {
                std::memcpy(data + 1, &registers[number * 8], 8);
            }
            Reply(data, 1 + RegisterSize(number));
            Send(millisecond, code, 0, uint8_t(number));
            return;
        }
        case 0xb9fe: {
            const unsigned written = received ? reply[0] : number;
            if (received > 1) std::memcpy(&registers[written * 8], &reply[1], std::min(received - 1, 8u));
            // CLIE Camera S sets the viewfinder's place on the screen after this. A picture before then spoils
            // its heap, as the ROM copies it with no lines.
            if (written == 0x0f) viewfinderAt = registers[0x0f * 8] ? Now() + 500 * millisecond : 0;
            Send(millisecond, code, 0, uint8_t(written));
            return;
        }
        case 0xb003:
            Send(millisecond, code, 0);
            // No room for another picture or its reports. CamLib never has more than 9 waiting.
            if (files.size() == maxFiles || reportCount + 5 > reports.size()) return;
            Capture();
            Send(20 * millisecond, code, accepted);
            Send(70 * millisecond, code, closed);
            Send(120 * millisecond, code, shutter);
            Send(200 * millisecond, code, taken);
            Send(1500 * millisecond, code, filed);
            return;
        case 0xb500: {
            uint32_t at = 0, size = 0;
            for (unsigned i = 0; i < 4; ++i) {
                at = at << 8 | reply[i];
                size = size << 8 | reply[4 + i];
            }
            blockAt = std::min(at, FileSize());
            blockLeft = std::min(size, FileSize() - blockAt);
            blockReport = 1;
            return;
        }
        case 0xb502: Send(millisecond, code, taken); return;
        case 0xb505: DropOldest(); break;
    }
    if (request[0] & 0x80) replySize = std::min<uint32_t>(request[6] | request[7] << 8, uint32_t(reply.size()));
    Send(millisecond, code, 0);
}

bool ClieNz90Camera::InReady(unsigned to, unsigned endpoint) const {
    if (to != address) return true;
    if (endpoint == 1) return reportCount && Now() >= reports[0].at;
    if (endpoint == 2) return BlockBytes() != 0;
    return true;
}

int ClieNz90Camera::In(unsigned to, unsigned endpoint, uint8_t* data, unsigned size) {
    if (to != address) return silent;
    if (endpoint == 0) {
        if (stalled) return stall;
        if (!(request[0] & 0x80)) {
            // The status stage: a new address starts to count after it.
            if (request[0] == 0 && request[1] == 5) address = nextAddress;
            ReleaseReports();
            return 0;
        }
        const unsigned moved = std::min<unsigned>(size, replySize - replySent);
        std::memcpy(data, &reply[replySent], moved);
        replySent += moved;
        return int(moved);
    }
    if (!InReady(to, endpoint)) return nak;
    if (endpoint == 1) {
        const unsigned moved = std::min(size, 8u);
        std::memcpy(data, reports[0].data.data(), moved);
        if (trace)
            std::fprintf(stderr, "camera report %02x %02x %02x %02x%02x %02x\n", data[0], data[1], data[2], data[3],
                         data[4], data[5]);
        std::move(reports.begin() + 1, reports.end(), reports.begin());
        --reportCount;
        return int(moved);
    }
    if (endpoint == 2) {
        const unsigned moved = std::min<unsigned>(size, BlockBytes());
        std::memcpy(data, &files.front()[blockAt], moved);
        blockAt += moved;
        blockLeft -= moved;
        if (!blockLeft && blockReport) {
            blockReport = 0;
            Send(millisecond, 0xb500, 0);
            ReleaseReports();
        }
        return int(moved);
    }
    return stall;
}

int ClieNz90Camera::Out(unsigned to, unsigned endpoint, const uint8_t* data, unsigned size) {
    if (to != address) return silent;
    if (endpoint) return endpoint == 3 ? 0 : static_cast<int>(stall);
    if (stalled) return stall;
    if (request[0] & 0x80) {
        ReleaseReports();
        return 0;
    }
    const unsigned length = request[6] | request[7] << 8;
    const unsigned moved = std::min<unsigned>(size, uint32_t(reply.size()) - received);
    std::memcpy(&reply[received], data, moved);
    received += moved;
    if (received >= length) {
        if (request[0] & 0x40) Vendor();
        else Standard();
    }
    return 0;
}
