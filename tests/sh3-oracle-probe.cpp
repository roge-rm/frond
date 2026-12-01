#include "sh3_cpu.h"
#include "sh3_disasm.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

constexpr uint32_t flashSize = 16u << 20;
constexpr uint32_t ramBase = 0x0c000000;
constexpr uint32_t ramSize = 8u << 20;
constexpr uint32_t ramAreaSize = 64u << 20;
constexpr std::string_view traceHeader = "SH3LOCK1";
constexpr uint32_t boundaryRecord = 1, readRecord = 2, writeRecord = 3;
constexpr unsigned registerCount = 33;
constexpr unsigned pcIndex = 24, spcIndex = 32;

using RegisterWords = std::array<uint32_t, registerCount>;

struct Boundary {
    uint32_t interrupt;
    uint32_t priority;
    RegisterWords registers;
};

struct PortAccess {
    uint32_t kind;
    uint32_t address;
    uint32_t width;
    uint32_t value;
    uint32_t success;
};

[[noreturn]] void badTrace(const char* reason) {
    throw std::runtime_error(reason);
}

uint32_t readLittleWord(const uint8_t* bytes) {
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 |
           uint32_t(bytes[3]) << 24;
}

bool nextRecord(uint32_t& kind) {
    uint8_t bytes[4];
    const auto read = std::fread(bytes, 1, sizeof bytes, stdin);
    if (!read && std::feof(stdin)) return false;
    if (read != sizeof bytes) badTrace("truncated SH-3 oracle trace");
    kind = readLittleWord(bytes);
    return true;
}

template <size_t count>
std::array<uint32_t, count> readWords() {
    uint8_t bytes[count * 4];
    if (std::fread(bytes, 1, sizeof bytes, stdin) != sizeof bytes)
        badTrace("truncated SH-3 oracle record");
    std::array<uint32_t, count> words{};
    for (size_t i = 0; i < count; ++i) words[i] = readLittleWord(bytes + i * 4);
    return words;
}

RegisterWords registersOf(const Sh3::Registers& regs) {
    RegisterWords result{};
    std::copy(regs.r.begin(), regs.r.end(), result.begin());
    std::copy(regs.bank.begin(), regs.bank.end(), result.begin() + 16);
    const uint32_t special[] = {
        regs.pc, regs.pr, regs.gbr, regs.vbr, regs.mach, regs.macl, regs.sr, regs.ssr, regs.spc,
    };
    std::copy(std::begin(special), std::end(special), result.begin() + 24);
    return result;
}

const char* registerName(unsigned index) {
    static constexpr const char* names[] = {
        "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12",
        "r13", "r14", "r15", "bank0", "bank1", "bank2", "bank3", "bank4", "bank5", "bank6",
        "bank7", "pc", "pr", "gbr", "vbr", "mach", "macl", "sr", "ssr", "spc",
    };
    return names[index];
}

class Probe {
   public:
    explicit Probe(const char* romPath) : flash(flashSize, 0xff), ram(ramSize, 0), cpu({this, read, write}) {
        std::ifstream image(romPath, std::ios::binary | std::ios::ate);
        const auto size = image.tellg();
        if (size <= 0 || size > flashSize) badTrace("cannot open SH-3 probe ROM or invalid image size");
        image.seekg(0);
        if (!image.read(reinterpret_cast<char*>(flash.data()), size)) badTrace("cannot read SH-3 probe ROM");
        cpu.reset();
    }

    void run(bool expectInterrupt) {
        char header[traceHeader.size()];
        if (std::fread(header, 1, sizeof header, stdin) != sizeof header ||
            std::string_view(header, sizeof header) != traceHeader)
            badTrace("invalid SH-3 oracle trace header");

        uint32_t kind;
        bool sawReset = false, sawInterrupt = false;
        while (nextRecord(kind)) {
            if (sawInterrupt) badTrace("extra records after the first interrupt");
            if (kind == readRecord || kind == writeRecord) {
                if (!sawReset) badTrace("oracle trace starts with I/O instead of reset state");
                const auto words = readWords<4>();
                ports.push_back({kind, words[0], words[1], words[2], words[3]});
                continue;
            }
            if (kind != boundaryRecord) badTrace("unknown SH-3 oracle trace record");

            const auto words = readWords<registerCount + 2>();
            Boundary expected{words[0], words[1], {}};
            std::copy(words.begin() + 2, words.end(), expected.registers.begin());
            priorPc = cpu.registers().pc;
            if (sawReset) advance(expected);
            else if (expected.interrupt) badTrace("oracle reset is already in an interrupt handler");
            if (error) badTrace(error);
            if (portCursor != ports.size()) {
                const auto& missed = ports[portCursor];
                std::fprintf(stderr, "Missing peripheral %s at %08x (%u bytes)\n",
                             missed.kind == readRecord ? "read" : "write", missed.address, missed.width);
                badTrace("Frond did not consume the oracle I/O for this step");
            }
            compare(expected.registers);

            ports.clear();
            portCursor = 0;
            sawReset = true;
            if (expected.interrupt) {
                sawInterrupt = true;
                std::printf("First interrupt 0x%03x entered at PC %08x after %llu Frond steps\n",
                            expected.interrupt, cpu.registers().pc, static_cast<unsigned long long>(steps));
            }
            ++boundaries;
        }
        if (!sawReset || !steps || !ports.empty()) badTrace("incomplete SH-3 oracle trace");
        if (expectInterrupt && !sawInterrupt) badTrace("oracle did not reach its first interrupt");
        std::printf("Matched %llu oracle boundaries, %llu Frond steps and %llu peripheral accesses\n",
                    static_cast<unsigned long long>(boundaries), static_cast<unsigned long long>(steps),
                    static_cast<unsigned long long>(portCount));
    }

    void reportPosition() const {
        std::fprintf(stderr, "At oracle boundary %llu after Frond PC %08x (next %08x, event %03x)\n",
                     static_cast<unsigned long long>(boundaries), priorPc, cpu.registers().pc, cpu.lastEvent());
        if (fetchedOpcode)
            std::fprintf(stderr, "  %04x  %s\n", *fetchedOpcode,
                         Sh3::disassemble(*fetchedOpcode, priorPc).c_str());
    }

   private:
    static bool read(void* context, uint32_t address, unsigned width, uint32_t& value) {
        auto& probe = *static_cast<Probe*>(context);
        const bool ok = probe.access(readRecord, address, width, value);
        if (probe.captureOpcode) {
            probe.captureOpcode = false;
            if (ok && width == 2 && (address < flashSize || address - ramBase < ramAreaSize))
                probe.fetchedOpcode = uint16_t(value);
        }
        return ok;
    }

    static bool write(void* context, uint32_t address, unsigned width, uint32_t value) {
        return static_cast<Probe*>(context)->access(writeRecord, address, width, value);
    }

    bool access(uint32_t kind, uint32_t address, unsigned width, uint32_t& value) {
        if (width != 1 && width != 2 && width != 4) {
            error = "invalid width from Frond SH-3 bus";
            return false;
        }
        if (address < flashSize) {
            if (width > flashSize - address) return false;
            if (kind == readRecord) value = readBytes(flash.data() + address, width);
            return true;
        }
        if (address - ramBase < ramAreaSize) {
            const auto offset = (address - ramBase) % ramSize;
            if (width > ramSize - offset) return false;
            if (kind == readRecord) value = readBytes(ram.data() + offset, width);
            else for (unsigned i = 0; i < width; ++i) ram[offset + i] = uint8_t(value >> (i * 8));
            return true;
        }

        if (portCursor >= ports.size()) {
            std::fprintf(stderr, "Unexpected Frond peripheral %s at %08x (%u bytes)\n",
                         kind == readRecord ? "read" : "write", address, width);
            error = "unexpected SH-3 peripheral access";
            return false;
        }

        const auto& expected = ports[portCursor++];
        if (expected.kind != kind || expected.address != address || expected.width != width) {
            std::fprintf(stderr, "Frond peripheral %s at %08x (%u bytes), oracle %s at %08x (%u bytes)\n",
                         kind == readRecord ? "read" : "write", address, width,
                         expected.kind == readRecord ? "read" : "write", expected.address, expected.width);
            error = "different SH-3 peripheral access";
            return false;
        }
        const uint32_t mask = width == 4 ? UINT32_MAX : (uint32_t{1} << (width * 8)) - 1;
        if (kind == writeRecord && (value & mask) != (expected.value & mask)) {
            std::fprintf(stderr, "Peripheral write at %08x (%u bytes), Frond %08x, oracle %08x\n",
                         address, width, value & mask, expected.value & mask);
            error = "different SH-3 peripheral write value";
            return false;
        }
        if (kind == readRecord) value = expected.value & mask;
        ++portCount;
        return expected.success != 0;
    }

    static uint32_t readBytes(const uint8_t* bytes, unsigned width) {
        uint32_t value = 0;
        for (unsigned i = 0; i < width; ++i) value |= uint32_t(bytes[i]) << (i * 8);
        return value;
    }

    void advance(const Boundary& expected) {
        // Code in the test RAM or ROM fetches from the bus before any other read. The 0x7f
        // cache RAM window and P4 can fetch internally and cannot use that observation.
        captureOpcode = priorPc < 0x7f000000 || (priorPc >= 0x80000000 && priorPc < 0xe0000000);
        fetchedOpcode.reset();
        const bool t = cpu.registers().sr & 1;
        const auto result = cpu.step();
        captureOpcode = false;
        ++steps;

        // The oracle groups taken branches with their slots. It also groups untaken BF/S and BT/S
        // with the next instruction. On SH-3 that instruction runs outside a delay slot.
        const uint32_t expectedPc = expected.registers[expected.interrupt ? spcIndex : pcIndex];
        const bool conditionalFallthrough = fetchedOpcode &&
            ((*fetchedOpcode & 0xff00) == (t ? 0x8f00 : 0x8d00));
        const bool groupedUntaken = conditionalFallthrough && !cpu.inDelaySlot() &&
                                    result == Sh3::StepResult::retired &&
                                    cpu.registers().pc == priorPc + 2 && expectedPc == priorPc + 4;
        if (cpu.inDelaySlot() || groupedUntaken) {
            cpu.step();
            ++steps;
        }
        if (expected.interrupt) {
            if (expected.interrupt > 0xfff || !expected.priority || expected.priority > 16)
                badTrace("invalid first interrupt in SH-3 oracle trace");
            cpu.setInterrupt(uint16_t(expected.interrupt), expected.priority);
            if (cpu.step() != Sh3::StepResult::exception || cpu.lastEvent() != expected.interrupt)
                badTrace("Frond did not take the oracle interrupt");
            cpu.clearInterrupt();
        }
    }

    void compare(const RegisterWords& expected) const {
        const auto actual = registersOf(cpu.registers());
        if (actual == expected) return;
        for (unsigned i = 0; i < actual.size(); ++i) {
            if (actual[i] != expected[i])
                std::fprintf(stderr, "  %s Frond %08x, oracle %08x\n", registerName(i), actual[i], expected[i]);
        }
        badTrace("SH-3 register mismatch");
    }

    std::vector<uint8_t> flash;
    std::vector<uint8_t> ram;
    Sh3::Cpu cpu;
    std::vector<PortAccess> ports;
    size_t portCursor{0};
    uint32_t priorPc{0};
    std::optional<uint16_t> fetchedOpcode;
    bool captureOpcode{false};
    uint64_t boundaries{0}, steps{0}, portCount{0};
    const char* error{nullptr};
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || (argc == 3 && std::strcmp(argv[2], "--register-check-only"))) {
        std::fprintf(stderr, "usage: %s ROM [--register-check-only] < oracle-trace\n", argv[0]);
        return 2;
    }
    try {
        Probe probe(argv[1]);
        try {
            probe.run(argc == 2);
        } catch (const std::exception&) {
            probe.reportPosition();
            throw;
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
