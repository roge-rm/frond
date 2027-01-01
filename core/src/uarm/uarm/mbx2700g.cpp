#include "mbx2700g.h"

#include <algorithm>
#include <cstring>
#include <type_traits>
#include <utility>

#include "gles_hle.h"
#include "gles_hle_state.h"
#include "imx1_graphics_gpu_gles.h"
#include "mbx2700g_gpu.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

namespace {
constexpr uint32_t stateVersion = 12;

// Intel 2700G datasheet, section 4.2.
constexpr unsigned sysReset = 0x0010, interruptPulse = 0x0014;
constexpr unsigned masterEnable = 0x0018, masterStatus = 0x001c;
constexpr unsigned systemEnable = 0x0020, systemStatus = 0x0024, systemClear = 0x0028;
constexpr unsigned pixelSource = 0x0030, clockSleep = 0x0034, corePll = 0x0038;
constexpr unsigned displayPll = 0x003c, pllStatus = 0x0040, pixelClock = 0x0048;
constexpr unsigned pixelDivisor = 0x005c, lcdConfig = 0x0060;
constexpr unsigned framePower = 0x0064, framePowerStatus = 0x0068;
constexpr unsigned frameMemorySize = 0x0300, frameMemorySelect = 0x0304;
constexpr unsigned graphicsReset = 0x00c0;
constexpr unsigned fifoStatus = 0x1012c;
constexpr unsigned savedGraphicsControlReg = 0x3084;  // Dell DDI saves this across suspend.
constexpr unsigned videoReset = 0x4080, videoInterruptStatus = 0x412c;
constexpr unsigned videoInterruptMask = 0x4130, videoInterruptClear = 0x4134;
constexpr unsigned videoPeripheralId = 0x4fe0, videoComponentId = 0x4ff0;
constexpr unsigned deviceId = 0x0ff0, memoryPower = 0x1008, memoryPowerStatus = 0x100c;
constexpr unsigned graphicsSurface = 0x2000, graphicsAddress = 0x2060, graphicsStride = 0x20c0;
constexpr unsigned videoSurface = 0x2004, videoBlend = 0x2024, videoKeyMask = 0x2044;
constexpr unsigned videoAddress = 0x2064, videoU = 0x2084, videoV = 0x20a4, videoStride = 0x20c4;
constexpr unsigned clipControl = 0x218c, scalePitch = 0x2190, verticalStart = 0x2194;
constexpr unsigned horizontalScale = 0x21b0, scaledSize = 0x21d8, cscFirst = 0x2330;
constexpr std::array<uint32_t, 5> defaultCsc{0x12a, 0x951cb, 0x3bbfc9, 0x10e92a, 0};
constexpr uint32_t videoConversion = 1u << 25, keyEnabled = 1u << 30, sourceKey = 1u << 29;
constexpr unsigned background = 0x2174, displaySync = 0x2154, horizontalTotal = 0x2158;
constexpr unsigned horizontalFront = 0x2160, verticalTotal = 0x2164;
constexpr unsigned displayStatus = 0x2178, displayEnable = 0x217c, displayInterruptControl = 0x2180;
constexpr unsigned displayLoadStatus = 0x2300, verticalLine = 0x2308, displayUpdate = 0x230c;
constexpr unsigned verticalEvent = 0x2310, horizontalDataEnable = 0x2314, verticalDataEnable = 0x2318;
constexpr unsigned outputMask = 0x231c;
constexpr uint32_t displaySources = 0x7007f;
constexpr uint32_t interruptMaster = 1u << 15, interruptVideo = 1u << 0;
constexpr uint32_t interruptDisplay = 1u << 1, interruptSystem = 1u << 3;
constexpr uint32_t hblank = 1u << 0, vevent = 1u << 2;
constexpr uint32_t syncEnabled = 1u << 31, syncReset = 1u << 29, displayBlank = 1u << 28;
constexpr uint32_t singleField = 1u << 24;
constexpr uint32_t streamEnabled = 1u << 31;
constexpr size_t onDieBytes = 704u << 10;
constexpr uint64_t refClockHz = 13'000'000, nanosPerSecond = 1'000'000'000;
constexpr uint32_t opaque = 0xff000000;
constexpr unsigned spatialResidual = 4;
constexpr std::array<unsigned, 64> zigzag{
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

// WMV9's separable eight-point transform. Rows round at three fractional
// bits and columns at seven, with the extra unit on the reflected half.
void TransformVideoBlock(std::array<int, 64>& coefficients) {
    constexpr int basis[8][8]{
        {12, 16,  16,  15,  12,   9,   6,   4},
        {12, 15,   6,  -4, -12, -16, -16,  -9},
        {12,  9,  -6, -16, -12,   4,  16,  15},
        {12,  4, -16,  -9,  12,  15,  -6, -16},
        {12, -4, -16,   9,  12, -15,  -6,  16},
        {12, -9,  -6,  16, -12,  -4,  16, -15},
        {12,-15,   6,   4, -12,  16, -16,   9},
        {12,-16,  16, -15,  12,  -9,   6,  -4},
    };
    std::array<int, 64> rows{};
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            int sum = 4;
            for (unsigned k = 0; k < 8; ++k) sum += basis[x][k] * coefficients[y * 8 + k];
            rows[y * 8 + x] = sum >> 3;
        }
    }
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            int sum = 64 + (y >= 4);
            for (unsigned k = 0; k < 8; ++k) sum += basis[y][k] * rows[k * 8 + x];
            coefficients[y * 8 + x] = sum >> 7;
        }
    }
}

unsigned ActivePixels(uint32_t timing) {
    const unsigned start = (timing >> 16) & 0xfff, end = timing & 0xfff;
    return end > start ? end - start : 0;
}

bool KnownRegister(unsigned offset) {
    // Retain the display configuration banks the OAL and display driver program.
    if (offset <= 0x78 || (offset >= 0x1000 && offset <= 0x102c)) return true;
    if (offset >= videoPeripheralId && offset <= videoComponentId + 12) return true;
    if ((offset >= 0x218c && offset <= 0x21a8) || (offset >= 0x21b0 && offset <= 0x21d8)) return true;
    if ((offset >= 0x2200 && offset <= 0x2240) ||
        (offset >= 0x2250 && offset <= 0x2290) ||
        (offset >= 0x2330 && offset <= 0x2340)) return true;
    switch (offset) {
        case graphicsReset: case 0x0200: case 0x0204: case 0x0210: case 0x0214: case 0x0218:
        case 0x0220: case 0x0224: case 0x0228: case deviceId:
        case frameMemorySize: case frameMemorySelect: case fifoStatus: case savedGraphicsControlReg:
        case videoReset: case videoInterruptStatus: case videoInterruptMask: case videoInterruptClear:
        case graphicsSurface: case 0x2004: case 0x2008: case 0x200c:
        case 0x2020: case 0x2024: case 0x2040: case 0x2044:
        case graphicsAddress: case 0x2064: case 0x2080: case 0x2084: case 0x20a0: case 0x20a4:
        case graphicsStride: case 0x20c4:
        case 0x2100: case 0x2110: case 0x2120: case 0x2130: case 0x2140: case 0x2150:
        case displaySync: case horizontalTotal: case 0x215c: case horizontalFront:
        case verticalTotal: case 0x2168: case 0x216c: case 0x2170: case background:
        case displayStatus: case displayEnable: case displayInterruptControl:
        case 0x2184: case 0x2188: case displayLoadStatus: case 0x2304: case verticalLine:
        case displayUpdate: case verticalEvent: case horizontalDataEnable:
        case verticalDataEnable: case outputMask:
            return true;
        default:
            return false;
    }
}

constexpr uint32_t UnpackRgb565(uint16_t colour) {
    auto red = (colour >> 11) & 31;
    auto green = (colour >> 5) & 63;
    auto blue = colour & 31;
    red = (red << 3) | (red >> 2);
    green = (green << 2) | (green >> 4);
    blue = (blue << 3) | (blue >> 2);
    return opaque | (blue << 16) | (green << 8) | red;
}

// Each byte supplies different bits of green, including the repeated high bits.
constexpr auto rgb565 = [] {
    struct Colours {
        uint32_t low[256], high[256];
    } colours{};
    for (unsigned i = 0; i < 256; ++i) {
        colours.low[i] = UnpackRgb565(i);
        colours.high[i] = UnpackRgb565(i << 8);
    }
    return colours;
}();

uint32_t SwizzleRgb888(uint32_t colour) {
    return opaque | ((colour & 0xff) << 16) | (colour & 0xff00) | ((colour >> 16) & 0xff);
}

// The WMV9 luma quarter-pixel filter uses four taps on each fractional axis.
template <typename Sample>
int QuarterPixel(Sample sample, int x, int y, unsigned fx, unsigned fy, int rounding) {
    constexpr int taps[4][4] = {
        {0, 1, 0, 0},
        {-4, 53, 18, -3},
        {-1, 9, 9, -1},
        {-3, 18, 53, -4},
    };
    constexpr unsigned shifts[]{0, 6, 4, 6};
    const auto horizontal = [&](int row) {
        int sum = 0;
        for (unsigned tap = 0; tap < 4; ++tap) sum += taps[fx][tap] * sample(x + int(tap) - 1, row);
        return sum;
    };
    if (!fx && !fy) return sample(x, y);
    if (!fy) return (horizontal(y) + (1 << (shifts[fx] - 1)) - rounding) >> shifts[fx];

    int sum = 0;
    if (!fx) {
        for (unsigned tap = 0; tap < 4; ++tap) sum += taps[fy][tap] * sample(x, y + int(tap) - 1);
        return (sum + (1 << (shifts[fy] - 1)) - (1 - rounding)) >> shifts[fy];
    }

    const unsigned firstShift = shifts[fx] + shifts[fy] - 7;
    for (unsigned col = 0; col < 4; ++col) {
        int vertical = 0;
        for (unsigned tap = 0; tap < 4; ++tap)
            vertical += taps[fy][tap] * sample(x + int(col) - 1, y + int(tap) - 1);
        const int intermediate = (vertical + (1 << (firstShift - 1)) + rounding - 1) >> firstShift;
        sum += taps[fx][col] * intermediate;
    }
    return (sum + 64 - rounding) >> 7;
}

// Distance from the current phase to the next occurrence, excluding the current instant.
uint64_t NextEvent(uint64_t phase, uint64_t offset, uint64_t period) {
    return phase < offset ? offset - phase : period - phase + offset;
}
}  // namespace

class Mbx2700gVideo {
   public:
    // pvrvadd.dll uses a register bank at 0x3000 and separate motion and residual ports.
    static constexpr unsigned registerBase = 0x3000, registerEnd = 0x30a0;
    uint32_t interruptStatus{};

    static bool IsRegister(unsigned reg) {
        switch (reg - registerBase) {
            case 0: case 0x10: case 0x14: case 0x18: case 0x20: case 0x24:
            case 0x50: case 0x80: case 0x88: case 0x90: case 0xa0:
                return true;
            default:
                return false;
        }
    }

    uint32_t Read(unsigned reg) const {
        switch (reg - registerBase) {
            case 0x50:
                return ((commands.count + 1) / 2 << 6) | ((residuals.count + 1) / 2 << 13);
            default:
                return registers[(reg - registerBase) / 4];
        }
    }

    bool Write(unsigned reg, uint32_t value) {
        switch (reg - registerBase) {
            case 0:
                if (value & 1) *this = {};
                break;
            case 0x80: case 0x50: case 0xa0:
                return false;
            case 0x88:
                registers[0x80 / 4] &= ~value;
                break;
            default:
                registers[(reg - registerBase) / 4] = value;
                break;
        }
        return true;
    }

    bool Submit(bool residual, uint32_t value, std::vector<uint8_t>& memory, Mbx2700gGpu* gpu, bool& frameDirty) {
        if (residual ? !SubmitResidual(value) : !commands.Push(value)) return false;
        while (commands.count) {
            const uint32_t command = commands.words[0];
            if ((format & ~0x40u) == 0x314 && !source && !blocks && (command >> 20) == 0x1d0) {
                // The driver queues the same destination three times for a macroblock filled by the CPU.
                if (commands.count < 3) break;
                if (commands.words[1] != command || commands.words[2] != command) return false;
                commands.Consume(3);
                format = 0;
                continue;
            }
            if (IsResidualCommand(command) && !ResidualReady()) break;
            if (!Exec(command, memory, gpu, frameDirty)) return false;
            commands.Consume(1);
        }
        return true;
    }

    template <typename Helper> void State(Helper& helper, uint32_t version) {
        helper.DoBuffer32(registers.data(), registers.size()).DoBool(started).Do32(format).Do32(source)
            .Do32(blocks).DoBuffer32(residualBlock.data(), residualBlock.size());
        commands.State(helper);
        residuals.State(helper);
        helper.Do32(interruptStatus);
        if (version >= 5) {
            helper.Do32(coefficientMode).Do32(coefficientPosition).Do32(coefficientCount)
                .DoBuffer32(coefficients.data(), coefficients.size());
            transformed.State(helper);
        } else {
            coefficientMode = spatialResidual;
            coefficientPosition = coefficientCount = 0;
            coefficients.fill(0);
            transformed = {};
        }
        if (version >= 6) helper.Do32(intraBlocks);
        else intraBlocks = 0;
    }

    bool StateValid() const {
        return commands.count <= commands.words.size() && residuals.count <= residuals.words.size() &&
               (format == 0 || IsPredictionFormat(format)) && blocks < 16 && coefficientMode <= spatialResidual &&
               coefficientPosition <= 64 && coefficientCount < 64 &&
               transformed.count <= transformed.words.size() && transformed.count % 32 == 0 &&
               !(intraBlocks & ~blocks);
    }

   private:
    template <size_t Capacity> struct Fifo {
        std::array<uint32_t, Capacity> words{};
        uint32_t count{};

        bool Push(uint32_t value) {
            if (count == words.size()) return false;
            words[count++] = value;
            return true;
        }

        void Consume(unsigned number) {
            std::move(words.begin() + number, words.begin() + count, words.begin());
            count -= number;
            std::fill_n(words.begin() + count, number, 0);
        }

        template <typename Helper> void State(Helper& helper) {
            helper.Do32(count).DoBuffer32(words.data(), words.size());
        }
    };

    static bool IsPredictionFormat(uint32_t value) {
        value &= ~0x40u;
        return value == 0x28 || value == 0x15 || value == 0x16 || value == 0x328 || value == 0x314;
    }

    static bool IsResidualCommand(uint32_t value) {
        value &= ~0x28u;
        return value == 0x10000000 || value == 0x10000082;
    }

    static int SignExtend(unsigned value, unsigned sign) {
        return int((value & (sign * 2 - 1)) ^ sign) - int(sign);
    }

    bool SubmitResidual(uint32_t word) {
        // Dell sends the coefficient scan selection through the residual aperture.
        if (!coefficientCount && (word & ~0x6000u) == 0x8000) {
            coefficientMode = (word >> 13) & 3;
            return true;
        }
        if (coefficientMode == spatialResidual) return residuals.Push(word);

        // Scan 0 carries a run length and scan 3 carries the position directly.
        // Both carry the signed coefficient in the high half and end of block in bit zero.
        if (word & 0xff80u || (coefficientMode != 0 && coefficientMode != 3)) return false;
        const bool last = word & 1;
        if (last && transformed.count > transformed.words.size() - 32) return false;
        if (!last && coefficientCount == 63) return false;
        const unsigned position = (word >> 1) & 63;
        const unsigned index = coefficientMode == 0 ? coefficientPosition + position : position;
        if (index >= coefficients.size()) return false;
        coefficients[coefficientMode == 0 ? zigzag[index] : index] = word >> 16;
        if (coefficientMode == 0) coefficientPosition = index + 1;
        ++coefficientCount;
        if (!last) return true;

        std::array<int, 64> block{};
        for (unsigned i = 0; i < block.size(); ++i) block[i] = SignExtend(coefficients[i], 0x8000);
        TransformVideoBlock(block);
        for (unsigned i = 0; i < 32; ++i)
            transformed.Push(uint16_t(block[i * 2]) | (uint32_t(uint16_t(block[i * 2 + 1])) << 16));
        coefficients.fill(0);
        coefficientPosition = coefficientCount = 0;
        return true;
    }

    bool ResidualReady() const {
        return (coefficientMode == spatialResidual ? residuals.count : transformed.count) >= 32;
    }

    void TakeResidual(unsigned block) {
        if (coefficientMode == spatialResidual) {
            std::copy_n(residuals.words.begin(), 32, residualBlock.begin() + block * 32);
            residuals.Consume(32);
        } else {
            std::copy_n(transformed.words.begin(), 32, residualBlock.begin() + block * 32);
            transformed.Consume(32);
        }
    }

    bool Exec(uint32_t command, std::vector<uint8_t>& memory, Mbx2700gGpu* gpu, bool& frameDirty) {
        if (!started && command == 0x1a800000) {
            started = true;
            return true;
        }
        if (!format) {
            if (command == 0x78000000) {
                registers[0x80 / 4] |= 2;
                return true;
            }
            if (!IsPredictionFormat(command)) return false;
            format = command;
            return true;
        }
        if (command == 0x08000000 && !source) return true;
        if (command >> 28 == 12 && !source) {
            source = command;
            return true;
        }
        if (IsResidualCommand(command)) {
            const unsigned block = ((command >> 3) & 1) | ((command >> 4) & 2);
            const bool intra = command & 0x80;
            if ((blocks & (1u << block)) || ((format & 3) && block) || (!intra && !source)) return false;
            TakeResidual(block);
            blocks |= 1u << block;
            if (intra) intraBlocks |= 1u << block;
            return true;
        }
        const unsigned plane = format & 3;
        if ((command & 0xfff00000) != (plane ? 0x1a800000u : 0x1d000000u)) return false;
        const bool hasReference = source != 0;
        if (!hasReference && intraBlocks != (plane ? 1u : 15u)) return false;
        if ((format & ~0x40u) == 0x314 && hasReference) return false;
        if (!DrawMacroblock(command, plane, memory, gpu)) return false;
        format = source = blocks = intraBlocks = 0;
        residualBlock.fill(0);
        frameDirty = true;
        return true;
    }

    bool DrawMacroblock(uint32_t command, unsigned plane, std::vector<uint8_t>& memory, Mbx2700gGpu* gpu) const {
        const size_t pitch = size_t(registers[0x24 / 4]) * 8;
        const auto dimensions = registers[0x20 / 4];
        const unsigned lumaWidth = dimensions & 0x7ff, lumaHeight = (dimensions >> 11) & 0x7ff;
        if (!lumaWidth || !lumaHeight || pitch < lumaWidth || pitch > 4096) return false;
        const unsigned width = plane ? (lumaWidth + 1) / 2 : lumaWidth;
        const unsigned height = plane ? (lumaHeight + 1) / 2 : lumaHeight;
        const unsigned size = plane ? 8 : 16;
        const unsigned x = command & 0x7ff, y = (command >> 11) & 0x1ff;
        if (x >= width || y >= height) return false;

        // U and V share one row of chroma storage at the luma pitch.
        const size_t planeOffset = plane ? pitch * lumaHeight + (plane == 2 ? pitch / 2 : 0) : 0;
        const size_t first = size_t(registers[0x14 / 4]) * 8 + planeOffset;
        const size_t last = first + (height - 1) * pitch + width;
        const size_t destination = size_t(registers[0x10 / 4]) * 8 + planeOffset;
        if (last > memory.size() || destination + (height - 1) * pitch + width > memory.size()) return false;
        const int sx = SignExtend(source, 0x2000), sy = SignExtend(source >> 14, 0x2000);
        const bool quarterPel = (format & 0x300) == 0x300;
        const unsigned shift = quarterPel ? 2 : 1;
        const int tx = sx >> shift, ty = sy >> shift;
        const unsigned fx = unsigned(sx) & ((1u << shift) - 1), fy = unsigned(sy) & ((1u << shift) - 1);
        const int rounding = (format >> 6) & 1;
        const unsigned columns = std::min(size, width - x), rows = std::min(size, height - y);
        const auto sample = [&](int px, int py) {
            return memory[first + size_t(std::clamp(py, 0, int(height - 1))) * pitch +
                          std::clamp(px, 0, int(width - 1))];
        };
        if (gpu && source) gpu->Read(first, last);
        for (unsigned py = 0; py < rows; ++py) {
            const size_t line = destination + (y + py) * pitch + x;
            if (gpu) gpu->Write(line, line + columns);
            for (unsigned px = 0; px < columns; ++px) {
                const int row = ty + int(py), col = tx + int(px);
                const unsigned block = ((px >> 3) | ((py >> 3) << 1));
                int value = 128;
                if (!(intraBlocks & (1u << block))) {
                    value = quarterPel
                                ? std::clamp(QuarterPixel(sample, col, row, fx, fy, rounding), 0, 255)
                                : (sample(col, row) + sample(col + fx, row) + sample(col, row + fy) +
                                   sample(col + fx, row + fy) + 2 - rounding) / 4;
                }
                if (blocks & (1u << block)) {
                    const unsigned index = (py & 7) * 8 + (px & 7);
                    value += SignExtend(residualBlock[block * 32 + index / 2] >> ((index & 1) * 16), 0x8000);
                }
                memory[line + px] = uint8_t(std::clamp(value, 0, 255));
            }
        }
        return true;
    }

    std::array<uint32_t, (registerEnd - registerBase) / 4 + 1> registers{};
    std::array<uint32_t, 128> residualBlock{};
    Fifo<62> commands;
    Fifo<126> residuals;
    Fifo<128> transformed;
    std::array<uint32_t, 64> coefficients{};
    bool started{};
    uint32_t format{}, source{}, blocks{}, intraBlocks{}, coefficientMode{spatialResidual};
    uint32_t coefficientPosition{}, coefficientCount{};
};

Mbx2700g::Mbx2700g()
    : video(std::make_unique<Mbx2700gVideo>()), memory(memoryBytes), frame(width * height) {
    Reset(0);
    gleshle::SetLocalMemory(
        this,
        [](void* owner, uint32_t pa, const void* data, uint32_t bytes) {
            return static_cast<Mbx2700g*>(owner)->WriteLocal(pa, data, bytes);
        },
        [](void* owner) { static_cast<Mbx2700g*>(owner)->frameDirty = true; });
}

Mbx2700g::~Mbx2700g() { gleshle::SetLocalMemory(nullptr, nullptr, nullptr); }

bool Mbx2700g::WriteLocal(uint32_t pa, const void* data, uint32_t bytes) {
    const uint32_t offset = pa - memoryBase;
    if (pa < memoryBase || offset > memory.size() || bytes > memory.size() - offset) return false;
    if (gpu) gpu->Write(offset, offset + bytes);
    std::memcpy(memory.data() + offset, data, bytes);
    return true;
}

bool Mbx2700g::EnableHostGpu() {
    if (gpu) return true;
    gleshle::ResolveLocal(0, ~0u);
    const char* mode = std::getenv("FROND_X51V_GPU");
    if (!mode || (std::strcmp(mode, "on") && std::strcmp(mode, "diff") && std::strcmp(mode, "1"))) return false;

    const uint32_t banks[] = {memoryBytes, 0};
    std::string error;
    auto backend = imx1MakeGraphicsGpuBackend(banks, error, true);
    if (!backend) {
        std::fprintf(stderr, "x51v gpu: off, %s\n", error.c_str());
        return false;
    }
    gpu = std::make_unique<Mbx2700gGpu>(std::move(backend), memory.data(), memory.size(),
                                       std::strcmp(mode, "diff") == 0);
    return true;
}

void Mbx2700g::Reset(uint64_t now) {
    gleshle::ResolveLocal(0, ~0u);
    gleshle::ResetContexts();
    if (gpu) {
        gpu->Read(0, memory.size());
        gpu->Write(0, memory.size());
    }
    std::fill(memory.begin(), memory.end(), 0);
    backlight = 255;
    ResetRegisters(now);
}

void Mbx2700g::ResetRegisters(uint64_t now) {
    registers.fill(0);
    drawing = {};
    graphics3d.Reset();
    *video = {};
    videoInterruptEnable = 0;
    savedGraphicsControl = 0;
    Reg(interruptPulse) = 0x96;
    Reg(corePll) = Reg(displayPll) = 0xfc4;
    Reg(pixelDivisor) = 1;
    Reg(lcdConfig) = 1;
    Reg(framePower) = 7;
    Reg(0x0008) = 0x03fdffe0;
    Reg(0x1014) = 0xec9;
    Reg(0x1018) = 0x52272;
    Reg(0x101c) = 1552;
    Reg(0x1024) = 0x03fdffff;
    Reg(videoAddress) = 0x01000000;
    std::copy(defaultCsc.begin(), defaultCsc.end(), registers.begin() + cscFirst / 4);
    Reg(0x2188) = 0x18383808;
    scanStart = lastSync = now;
    frameDirty = true;
    framePending = false;
}

bool Mbx2700g::AccessSlave(uint32_t offset, uint_fast8_t size, bool write, const void* data) {
    if ((Reg(clockSleep) & 1) || !write || offset >= 0x1000 || (offset & 3) || size != 4)
        return false;
    uint32_t word;
    std::memcpy(&word, data, sizeof(word));
    if (word == 0xf0000000 && drawing.AtPacketStart()) {
        video->interruptStatus |= 0x400;
        return true;
    }
    gleshle::ResolveLocal(0, ~0u);
    return drawing.Submit(word, memory.data(), memory.size(), frameDirty, gpu.get());
}

bool Mbx2700g::Access3d(uint32_t address, uint_fast8_t size, bool write, const void* data) {
    if ((Reg(clockSleep) & 1) || !write || size != 4 || (address & 3)) return false;
    uint32_t word;
    std::memcpy(&word, data, sizeof(word));
    if ((address & ~0xfffu) == Mbx2700g3d::serviceKick) {
        if (word > 1) return false;
        // The second FIFO marks primitive boundaries. The driver requests its IRQ at 0x412c.
        if (word) graphics3d.EndPrimitive();
        else graphics3d.RestartPrimitive();
    } else {
        video->interruptStatus |= graphics3d.Submit(word);
    }
    return true;
}

bool Mbx2700g::AccessVideoFifo(uint32_t address, uint_fast8_t size, bool write, const void* data) {
    if ((Reg(clockSleep) & 1) || !write || size != 4 || (address & 3)) return false;
    uint32_t word;
    std::memcpy(&word, data, sizeof(word));
    gleshle::ResolveLocal(0, ~0u);
    return video->Submit(address >= videoResidualBase, word, memory, gpu.get(), frameDirty);
}

bool Mbx2700g::AccessMemory(uint32_t offset, uint_fast8_t size, bool write, void* data) {
    if ((Reg(clockSleep) & 1) || !size || size > memory.size() || offset > memory.size() - size) return false;
    const bool sleeping = offset < onDieBytes ? (Reg(framePower) & 3) >= 2 : (Reg(memoryPower) & 3) != 0;
    if (sleeping) {
        if (!write) std::memset(data, 0xff, size);
        return true;
    }
    gleshle::ResolveLocal(memoryBase + offset, memoryBase + offset + size);
    if (write) {
        if (gpu) gpu->Write(offset, offset + size);
        std::memcpy(memory.data() + offset, data, size);
        frameDirty = true;
    } else {
        if (gpu) gpu->Read(offset, offset + size);
        std::memcpy(data, memory.data() + offset, size);
    }
    return true;
}

bool Mbx2700g::AccessRegister(uint32_t offset, uint_fast8_t size, bool write, void* data, uint64_t now) {
    const auto reg = offset & ~3u;
    if (Mbx2700g3d::IsRegister(reg)) {
        if ((Reg(clockSleep) & 1) || size != 4 || reg != offset) return false;
        if (write) {
            uint32_t value;
            std::memcpy(&value, data, 4);
            gleshle::ResolveLocal(0, ~0u);
            video->interruptStatus |= graphics3d.Write(reg, value, memory.data(), memory.size(), gpu.get(), frameDirty);
        } else {
            const uint32_t value = graphics3d.Read(reg);
            std::memcpy(data, &value, 4);
        }
        return true;
    }
    if (Mbx2700gVideo::IsRegister(reg)) {
        if ((Reg(clockSleep) & 1) || size != 4 || offset != reg) return false;
        uint32_t value;
        if (write) {
            std::memcpy(&value, data, 4);
            return video->Write(reg, value);
        }
        value = video->Read(reg);
        std::memcpy(data, &value, 4);
        return true;
    }
    // The stock driver also reads individual 16-bit timing fields.
    const bool halfword = size == 2 && (offset & 1) == 0 && reg >= 0x2000 && reg < 0x2400;
    if ((!halfword && (size != 4 || offset != reg)) || !KnownRegister(reg)) return false;
    if (Reg(clockSleep) & 1) return false;
    AdvanceDisplay(now);

    const unsigned shift = (offset & 2) * 8;
    if (write) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        if (halfword) {
            const uint32_t mask = 0xffffu << shift;
            value = (ReadRegister(reg, now) & ~mask) | (value << shift);
        }
        if (reg == savedGraphicsControlReg) savedGraphicsControl = value;
        else if (reg == videoInterruptMask) videoInterruptEnable = value;
        else if (reg == videoInterruptStatus) video->interruptStatus |= value;
        else if (reg == videoInterruptClear) video->interruptStatus &= ~value;
        else if (reg == videoReset) {
            if (value) {
                videoInterruptEnable = 0;
                video->interruptStatus = 0;
            }
        } else {
            if (reg == frameMemorySize || reg >= registers.size() * 4) return false;
            WriteRegister(reg, value, now);
        }
    } else {
        const auto value = ReadRegister(reg, now) >> shift;
        std::memcpy(data, &value, size);
    }
    return true;
}

uint32_t Mbx2700g::ReadRegister(unsigned offset, uint64_t now) const {
    if (offset >= videoPeripheralId && offset <= videoComponentId + 12) {
        // The DDI identifies the MPEG decoder during start-up.
        constexpr uint8_t videoId[]{0x30, 0x09, 0, 0, 0x0d, 0xf0, 0x05, 0xb1};
        return videoId[(offset - videoPeripheralId) / 4];
    }
    switch (offset) {
        case masterStatus:
            return MasterStatus();
        case systemStatus:
            return Reg(systemStatus) | ((Reg(systemStatus) & Reg(systemEnable)) ? interruptMaster : 0);
        case systemClear:
        case 0x0070: case 0x0074:
            return 0;
        case framePowerStatus: {
            const auto mode = Reg(framePower) & 3;
            return mode < 2 ? 6 : mode == 2 ? 5 : 3;
        }
        case memoryPowerStatus:
            return Reg(memoryPower) & 3;
        case frameMemorySize:
            return 3;  // The 2700G5 has 704 KiB of on-die frame memory.
        case savedGraphicsControlReg:
            return savedGraphicsControl;
        case videoInterruptMask:
            return videoInterruptEnable;
        case videoInterruptStatus:
            return video->interruptStatus;
        case videoReset: case videoInterruptClear:
            return 0;
        case fifoStatus:
            return 0;  // The software engine consumes the FIFO as it is written.
        case deviceId:
            return 0x01727189;
        case displayLoadStatus:
            return 1u << 23;  // No display register load in progress.
        case verticalLine: {
            const uint64_t line = LinePeriod();
            return line && now >= scanStart ? ((now - scanStart) / line) % (Reg(verticalTotal) & 0xfff) : 0;
        }
        default:
            return Reg(offset);
    }
}

void Mbx2700g::WriteRegister(unsigned offset, uint32_t value, uint64_t now) {
    if (offset == masterStatus || offset == framePowerStatus || offset == deviceId ||
        offset == memoryPowerStatus || offset == displayLoadStatus || offset == verticalLine) return;
    if (offset == sysReset) {
        if (value & 1) ResetRegisters(now);
        return;
    }
    if (offset == graphicsReset) {
        // Dell pulses this reset on wake while retaining the local display memory.
        if (value & 1) {
            drawing = {};
            graphics3d.Reset();
        }
        Reg(graphicsReset) = value & 1;
        return;
    }
    if (offset == systemClear) {
        Reg(systemStatus) &= ~(value & 0xf);
        return;
    }
    if (offset == pllStatus) {
        Reg(pllStatus) &= value | ~0xau;
        return;
    }
    if (offset == 0x0070 || offset == 0x0074) {
        const auto pins = value & Reg(0x006c) & 3;
        if (offset == 0x0070) Reg(0x0078) |= pins;
        else Reg(0x0078) &= ~pins;
        return;
    }

    const auto old = std::exchange(Reg(offset), value);
    if (offset == displayStatus || offset == displayEnable) Reg(offset) &= displaySources;
    if (offset == systemStatus || offset == systemEnable) Reg(offset) &= 0xf;
    if (offset == displaySync && (value & syncReset)) Reg(displayStatus) = 0;
    if (offset == corePll || offset == displayPll) {
        const uint32_t lock = offset == corePll ? 4 : 1;
        Reg(pllStatus) = (Reg(pllStatus) & ~lock) | ((value & 1) ? lock : 0);
        if ((old & 1) && !(value & 1)) Reg(pllStatus) |= lock << 1;
    }
    if ((offset == memoryPower || offset == framePower) && (value & 3) == 3) {
        const size_t first = offset == framePower ? 0 : onDieBytes;
        const size_t end = offset == framePower ? onDieBytes : memory.size();
        gleshle::ResolveLocal(memoryBase + first, memoryBase + end);
        if (gpu) {
            gpu->Read(first, end);
            gpu->Write(first, end);
        }
        std::fill(memory.begin() + first, memory.begin() + end, 0);
    }
    if (offset == pixelSource || offset == displayPll || offset == pixelClock ||
        offset == pixelDivisor || offset == horizontalTotal || offset == verticalTotal ||
        (offset == displaySync && ((old ^ value) & (syncEnabled | syncReset)))) {
        if (old != value) scanStart = lastSync = now;
    }
    if (old != value && offset != displayStatus && offset != displayEnable) frameDirty = true;
}

uint32_t Mbx2700g::MasterStatus() const {
    uint32_t sources = 0;
    if (video->interruptStatus & videoInterruptEnable) sources |= interruptVideo;
    if (Reg(displayStatus) & Reg(displayEnable)) sources |= interruptDisplay;
    if (Reg(systemStatus) & Reg(systemEnable)) sources |= interruptSystem;
    const auto enabled = Reg(masterEnable);
    return sources | ((enabled & interruptMaster) && (enabled & sources) ? interruptMaster : 0);
}

bool Mbx2700g::InterruptAsserted() const {
    return !(Reg(clockSleep) & 1) && (MasterStatus() & interruptMaster);
}

bool Mbx2700g::PanelEnabled() const {
    // LCD1 is the built-in panel.
    return LinePeriod() && !(Reg(displaySync) & displayBlank) &&
           (Reg(lcdConfig) & 0x90000) == 0x80000;
}

uint64_t Mbx2700g::LinePeriod() const {
    const auto timing = Reg(displaySync);
    const auto htotal = Reg(horizontalTotal) & 0xfff;
    if ((timing & (syncEnabled | syncReset)) != syncEnabled || !(Reg(pixelClock) & 1) ||
        (Reg(clockSleep) & 1) || !htotal || !(Reg(verticalTotal) & 0xfff)) return 0;

    uint64_t multiplier = 1;
    uint64_t divisor = std::max(1u, Reg(pixelDivisor) & 0x1ff);
    const auto pll = Reg(displayPll);
    if ((Reg(pixelSource) & 3) == 1 && (pll & 1)) {
        multiplier = std::max(1u, (pll >> 7) & 63);
        divisor *= std::max(1u, (pll >> 4) & 7) << ((pll >> 1) & 7);
    }
    const auto rate = refClockHz * multiplier;
    return (htotal * nanosPerSecond * divisor + rate - 1) / rate;
}

void Mbx2700g::AdvanceDisplay(uint64_t now) {
    const auto line = LinePeriod();
    if (!line || now <= lastSync) return;
    const auto total = Reg(verticalTotal) & 0xfff;
    const auto period = line * total;
    const auto phase = (lastSync - scanStart) % period;
    const auto elapsed = now - lastSync;
    lastSync = now;

    const auto eventLine = (Reg(verticalEvent) >> 16) & 0xfff;
    if (eventLine < total && elapsed >= NextEvent(phase, line * eventLine, period))
        Reg(displayStatus) |= vevent;

    const auto blankPixel = (Reg(horizontalFront) >> 16) & 0xfff;
    const auto pixels = Reg(horizontalTotal) & 0xfff;
    if (blankPixel < pixels) {
        const auto blankAt = line * blankPixel / pixels;
        const auto irqControl = Reg(displayInterruptControl);
        const auto irqLine = irqControl & 0xfff;
        if (irqControl & 0x10000) {
            if (irqLine < total && elapsed >= NextEvent(phase, irqLine * line + blankAt, period))
                Reg(displayStatus) |= hblank;
        } else if (elapsed >= NextEvent(phase % line, blankAt, line)) {
            Reg(displayStatus) |= hblank;
        }
    }

    if (elapsed < period - phase) return;
    if ((Reg(displaySync) & singleField) && !(Reg(displayUpdate) & 1)) return;
    Reg(displayUpdate) &= ~1u;
    if (frameDirty) Scanout();
}

void Mbx2700g::SetBacklight(uint8_t level) {
    if (backlight == level) return;
    backlight = level;
    frameDirty = true;
}

void Mbx2700g::Tick(uint64_t now) {
    AdvanceDisplay(now);
    if (frameDirty && !PanelEnabled()) {
        std::fill(frame.begin(), frame.end(), opaque);
        frameDirty = false;
        framePending = true;
    }
}

void Mbx2700g::Scanout() {
    frameDirty = false;
    framePending = true;
    if (!PanelEnabled()) {
        std::fill(frame.begin(), frame.end(), opaque);
        return;
    }

    const auto surface = Reg(graphicsSurface);
    const auto address = Reg(graphicsAddress);
    const auto strideAddress = Reg(graphicsStride);
    const unsigned x = (strideAddress >> 11) & 0x7ff, y = strideAddress & 0x7ff;
    const size_t pitch = ((strideAddress >> 22) + 1) * 16;
    const size_t base = (address & 0x7fffff) * 16;
    const unsigned panelWidth = std::min(width, ActivePixels(Reg(horizontalDataEnable)));
    const unsigned panelHeight = std::min(height, ActivePixels(Reg(verticalDataEnable)));
    const uint32_t output = Reg(outputMask);
    const uint32_t mask = output & 0xffffff;
    const uint32_t maskValue = (output & (1u << 31)) ? mask : 0;
    const bool graphics = (address & streamEnabled) && ((surface >> 27) & 15) == 7 && x < panelWidth && y < panelHeight;
    const auto rows = graphics ? std::min(panelHeight - y, (surface & 0x7ff) + 1) : 0;
    const auto columns = graphics ? std::min({panelWidth - x, ((surface >> 11) & 0x7ff) + 1, unsigned(pitch / 2)}) : 0;
    const size_t last = rows ? base + (rows - 1) * pitch + columns * 2 : base;
    const bool video = Reg(videoAddress) & streamEnabled;
    const bool videoFirst = ((Reg(videoAddress) >> 24) & 3) < ((address >> 24) & 3);
    // Skip the background only when the graphics plane will write every pixel.
    if (video || rows != height || columns != width || last > memory.size() ||
        (base < onDieBytes && (Reg(framePower) & 3) >= 2) ||
        (last > onDieBytes && (Reg(memoryPower) & 3) != 0))
        std::fill(frame.begin(), frame.end(), SwizzleRgb888(Reg(background)));
    if (videoFirst) ScanoutVideo(panelWidth, panelHeight);

    if (graphics) {
        gleshle::ResolveLocal(memoryBase + base, memoryBase + last);
        if (gpu) gpu->Read(base, last);
        for (unsigned row = 0; row < rows; ++row) {
            const size_t source = base + row * pitch;
            const size_t end = source + columns * 2;
            if (end > memory.size() || (source < onDieBytes && (Reg(framePower) & 3) >= 2) ||
                (end > onDieBytes && (Reg(memoryPower) & 3) != 0)) continue;
            auto* dst = frame.data() + (row + y) * width + x;
            for (unsigned col = 0; col < columns; ++col) {
                const auto* src = memory.data() + source + col * 2;
                dst[col] = rgb565.low[src[0]] | rgb565.high[src[1]];
            }
        }
    }
    if (!videoFirst) ScanoutVideo(panelWidth, panelHeight);
    if (mask) {
        for (auto& pixel : frame) pixel = (pixel & ~mask) | maskValue;
    }
    if (backlight != 255) {
        for (auto& pixel : frame)
            pixel = opaque | (((pixel >> 16) & 255) * backlight / 255 << 16) |
                    (((pixel >> 8) & 255) * backlight / 255 << 8) | ((pixel & 255) * backlight / 255);
    }
}

void Mbx2700g::ScanoutVideo(unsigned panelWidth, unsigned panelHeight) {
    const auto address = Reg(videoAddress);
    if (!(address & streamEnabled)) return;

    const auto surface = Reg(videoSurface), stride = Reg(videoStride);
    const unsigned format = (surface >> 27) & 15;
    const bool planar = format == 9;
    if (!planar && format < 12) return;
    const unsigned srcWidth = ((surface >> 11) & 0x7ff) + 1, srcHeight = (surface & 0x7ff) + 1;
    const unsigned x = (stride >> 11) & 0x7ff, y = stride & 0x7ff;
    if (x >= panelWidth || y >= panelHeight) return;

    const size_t pitch = ((stride >> 22) + 1) * 16;
    const size_t base = (address & 0x7fffff) * 16;
    const auto uAddress = Reg(videoU);
    const size_t uBase = (uAddress & 0xffffff) * 8, vBase = (Reg(videoV) & 0xffffff) * 8;
    const size_t uvPitch = (uAddress >> 31) ? (pitch / 2 + 15) & ~size_t(15) : pitch;
    const auto planeReady = [&](size_t first, size_t rowPitch, unsigned rows, unsigned bytes) {
        const size_t end = first + (rows - 1) * rowPitch + bytes;
        return bytes <= rowPitch && end <= memory.size() &&
               (first >= onDieBytes || (Reg(framePower) & 3) < 2) &&
               (end <= onDieBytes || (Reg(memoryPower) & 3) == 0);
    };
    const unsigned packedBytes = ((srcWidth + 1) / 2) * 4;
    if (!planeReady(base, pitch, srcHeight, planar ? srcWidth : packedBytes)) return;
    if (planar && (!planeReady(uBase, uvPitch, (srcHeight + 1) / 2, (srcWidth + 1) / 2) ||
                   !planeReady(vBase, uvPitch, (srcHeight + 1) / 2, (srcWidth + 1) / 2))) return;
    gleshle::ResolveLocal(0, ~0u);
    if (gpu) {
        gpu->Read(base, base + (srcHeight - 1) * pitch + (planar ? srcWidth : packedBytes));
        if (planar) {
            const auto chromaSpan = ((srcHeight - 1) / 2) * uvPitch + (srcWidth + 1) / 2;
            gpu->Read(uBase, uBase + chromaSpan);
            gpu->Read(vBase, vBase + chromaSpan);
        }
    }

    const auto clip = Reg(clipControl), scale = Reg(scalePitch), hscale = Reg(horizontalScale);
    const unsigned skipX = (clip >> 16) & 0x7ff, skipY = clip & 0x7ff;
    if (skipX >= srcWidth || skipY >= srcHeight) return;
    constexpr unsigned one = 2048;
    const unsigned hstep = ((scale & (1u << 31)) || !(hscale & 0x7fff))
                               ? one : (hscale & 0x7fff) << ((hscale >> 15) & 1);
    const unsigned vstep = ((scale & (1u << 30)) || !(scale & 0xffff)) ? one : scale & 0xffff;
    const auto dimensions = Reg(scaledSize);
    const unsigned outWidth = dimensions ? ((dimensions >> 16) & 0x7ff) + 1 : srcWidth - skipX;
    const unsigned outHeight = dimensions ? (dimensions & 0x7ff) + 1 : srcHeight - skipY;
    const unsigned xfrac = (hscale >> 16) & (one - 1), yfrac = Reg(verticalStart) & (one - 1);

    const uint32_t key = SwizzleRgb888(Reg(videoBlend)), keyMask = SwizzleRgb888(Reg(videoKeyMask)) & 0xffffff;
    const auto matchesKey = [&](uint32_t pixel) { return ((pixel ^ key) & keyMask) == 0; };
    int coefficients[9];
    for (unsigned i = 0; i < 9; ++i) {
        const int field = (Reg(cscFirst + 4 * (i / 2)) >> (11 * (i % 2))) & 0x7ff;
        coefficients[i] = (field ^ 0x400) - 0x400;
    }

    for (unsigned dy = 0; dy < std::min(panelHeight - y, outHeight); ++dy) {
        const unsigned sy = std::min(srcHeight - 1, skipY + (dy * vstep + yfrac) / one);
        const auto* line = memory.data() + base + sy * pitch;
        auto* output = frame.data() + (y + dy) * width + x;
        for (unsigned dx = 0; dx < std::min(panelWidth - x, outWidth); ++dx) {
            if ((address & (keyEnabled | sourceKey)) == keyEnabled && !matchesKey(output[dx])) continue;
            const unsigned sx = std::min(srcWidth - 1, skipX + (dx * hstep + xfrac) / one);
            unsigned luma, u, v;
            if (planar) {
                luma = line[sx];
                const size_t uvOffset = (sy / 2) * uvPitch + sx / 2;
                u = memory[uBase + uvOffset];
                v = memory[vBase + uvOffset];
            } else {
                const auto* pair = line + (sx / 2) * 4;
                const unsigned yIndex = format < 14 ? 1 : 0;
                const unsigned uIndex = ((format & 1) * 2) + (1 - yIndex);
                luma = pair[yIndex + (sx & 1) * 2];
                u = pair[uIndex];
                v = pair[uIndex ^ 2];
            }

            uint32_t pixel = opaque | (v << 16) | (u << 8) | luma;
            if (surface & videoConversion) {
                pixel = opaque;
                for (unsigned channel = 0; channel < 3; ++channel) {
                    const auto* c = coefficients + channel * 3;
                    const int value = c[0] * (int(luma) - 16) + c[1] * (int(u) - 128) + c[2] * (int(v) - 128);
                    pixel |= unsigned(std::clamp((value + 128) / 256, 0, 255)) << (channel * 8);
                }
            }
            if ((address & (keyEnabled | sourceKey)) != (keyEnabled | sourceKey) || !matchesKey(pixel))
                output[dx] = pixel;
        }
    }
}

template <typename H> void Mbx2700g::State(H& helper) {
    helper.DoBuffer32(registers.data(), registers.size()).Do64(scanStart).Do64(lastSync)
        .DoBuffer(memory.data(), memory.size());
}

template <typename T> void Mbx2700g::Save(T& savestate) {
    auto* chunk = savestate.GetChunk(ChunkType::mbx2700g, stateVersion);
    if (!chunk) {
        savestate.NotifyError();
        return;
    }
    gleshle::ResolveLocal(0, ~0u);
    if constexpr (std::is_same_v<T, Savestate<ChunkType>>) {
        if (gpu) gpu->Read(0, memory.size());
    }
    SaveChunkHelper helper(*chunk);
    State(helper);
    drawing.State(helper);
    helper.Do32(videoInterruptEnable).Do32(savedGraphicsControl);
    drawing.ExtendedState(helper);
    video->State(helper, 6);
    if (!graphics3d.State(helper, stateVersion)) savestate.NotifyError();
    drawing.ClipState(helper);
    gleshle::Save(savestate);
}

void Mbx2700g::Load(SavestateLoader<ChunkType>& loader) {
    uint32_t version = 0;
    auto* chunk = loader.GetChunkOrFail(ChunkType::mbx2700g, stateVersion, "2700G", version);
    if (!chunk) return;
    gleshle::ResolveLocal(0, ~0u);
    if (gpu) {
        gpu->Read(0, memory.size());
        gpu->Write(0, memory.size());
    }
    LoadChunkHelper helper(*chunk);
    State(helper);
    if (version >= 1) {
        drawing.State(helper);
        helper.Do32(videoInterruptEnable);
    } else {
        drawing = {};
        videoInterruptEnable = 0;
    }
    savedGraphicsControl = 0;
    if (version >= 2) helper.Do32(savedGraphicsControl);
    if (version >= 3) drawing.ExtendedState(helper);
    else drawing.RestoreLegacyState();
    if (version >= 4) video->State(helper, version);
    else {
        *video = {};
        auto csc = registers.begin() + cscFirst / 4;
        // Early sessions used zeroes before the colour space defaults were modelled.
        if (std::all_of(csc, csc + defaultCsc.size(), [](uint32_t value) { return value == 0; }))
            std::copy(defaultCsc.begin(), defaultCsc.end(), csc);
    }
    if (version < 7) graphics3d.Reset();
    else if (!graphics3d.State(helper, version)) loader.NotifyError();
    if (version >= 9) drawing.ClipState(helper);
    else drawing.RestoreLegacyClip();
    if (scanStart > lastSync || !drawing.StateValid() || !video->StateValid()) loader.NotifyError();
    frameDirty = true;
    framePending = false;
    gleshle::Load(loader);
}

template void Mbx2700g::Save(Savestate<ChunkType>&);
template void Mbx2700g::Save(SavestateProbe<ChunkType>&);
