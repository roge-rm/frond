#include "sibo_machine.h"
#include "sibo_condor.h"
#include "sibo_ssd.h"
#include "v30_disasm.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>

namespace {

std::vector<uint8_t> readRom(const char* path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto length = input.tellg();
    if (length != 0x200000 && length != 0x100000 && length != 0x80000)
        throw std::runtime_error("Expected a 512 KiB, 1 MiB or 2 MiB SIBO ROM");
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
        throw std::runtime_error("Could not read ROM");
    return bytes;
}

void screenshot(const sibo::Asic9& chip, const char* path) {
    std::ofstream output(path, std::ios::binary);
    const unsigned width = chip.lcdWidth() == 256 ? 240 : chip.lcdWidth();
    const unsigned height = chip.lcdHeight();
    output << "P5\n" << width << ' ' << height << "\n255\n";
    constexpr unsigned char levels[] = {255, 150, 0};
    std::vector<unsigned char> row(width);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x)
            row[x] = levels[unsigned(chip.pixel(x, y))];
        output.write(reinterpret_cast<const char*>(row.data()), row.size());
    }
    output.close();
    if (!output)
        throw std::runtime_error("Could not write screenshot");
}

uint64_t stepCount(const char* text) {
    char* end = nullptr;
    errno = 0;
    const auto result = std::strtoull(text, &end, 10);
    if (!result || errno || *end || *text < '0' || *text > '9')
        throw std::invalid_argument("Invalid step count");
    return result;
}

struct Trace {
    uint16_t cs, ip, ds, si, es, di, flags, romPages;
    std::array<uint8_t, 16> bytes;
};

Trace capture(sibo::Machine& machine) {
    const auto& cpu = machine.processor();
    Trace trace{cpu.s[v30::CS], cpu.ip, cpu.s[v30::DS], cpu.r[v30::SI],
                cpu.s[v30::ES], cpu.r[v30::DI], cpu.flags, uint16_t(machine.romImage().size() == 0x80000 ? 0 : machine.hardware().in16(0x2a)), {}};
    for (unsigned i = 0; i < trace.bytes.size(); ++i)
        trace.bytes[i] = machine.hardware().read8((uint32_t(trace.cs) << 4) + uint16_t(trace.ip + i));
    return trace;
}

void printTrace(const Trace& trace) {
    auto decoded = v30::disassemble(trace.bytes.data(), trace.bytes.size(), trace.ip);
    std::fprintf(stderr, "%04x:%04x  %-28s DS:SI=%04x:%04x ES:DI=%04x:%04x F=%04x ROM=%04x\n",
                 trace.cs, trace.ip, decoded.text.c_str(), trace.ds, trace.si,
                 trace.es, trace.di, trace.flags, trace.romPages);
}

struct ProbePins : sibo::Asic9::Pins {
    explicit ProbePins(bool workaboutMx) : workaboutMx(workaboutMx) {}
    bool writeExpansionLatch(uint8_t) override { return workaboutMx; }
    const bool workaboutMx;
};

int run(int argc, char* argv[]) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: %s ROM SCREENSHOT.pgm [STEPS] [--trace] [--acorn-spell IMAGE]\n", argv[0]);
        return 2;
    }
    uint64_t limit = 20000000;
    const char* spell = nullptr;
    bool traceEnabled = false;
    int arg = 3;
    if (arg < argc && argv[arg][0] != '-') limit = stepCount(argv[arg++]);
    while (arg < argc) {
        const std::string option = argv[arg++];
        if (option == "--trace") traceEnabled = true;
        else if (option == "--acorn-spell" && arg < argc && !spell) spell = argv[arg++];
        else throw std::invalid_argument("Unknown or incomplete probe option: " + option);
    }
    auto rom = readRom(argv[1]);
    const bool asic1 = rom.size() == 0x80000;
    const bool siena = rom.size() == 0x100000;
    const bool hasCondor = siena || rom[rom.size() - 3] == 0x52;
    const bool workabout = rom[rom.size() - 3] == 0x24;
    const bool workaboutMx = rom[rom.size() - 3] == 0x72;
    const bool mx = rom[rom.size() - 4] == 0x6f || workaboutMx;
    const unsigned ramMiB = siena || workabout ? 1 : 2;
    ProbePins pins(workaboutMx);
    const auto cpuHz = mx ? sibo::Asic9::mxHz : sibo::Asic9::oscillatorHz;
    sibo::Machine machine(std::move(rom), asic1 ? 0x40000 : ramMiB << 20, cpuHz, &pins, false, mx, asic1);
    sibo::Ssd card(machine.hardware());
    if (spell) {
        if (!asic1) throw std::invalid_argument("Acorn Spell requires an ASIC1 probe");
        std::string error;
        if (!card.loadAcornSpell(spell, error)) throw std::runtime_error(error);
        machine.hardware().connectSerial(1, &card);
    }
    sibo::Condor condor;
    sibo::MxUarts mxUarts;
    if (mx) mxUarts.connect(machine.hardware());
    else if (hasCondor) condor.connect(machine.hardware());
    uint8_t post = machine.hardware().postCode();
    bool completed = false;
    std::array<Trace, 32> trail{};
    uint64_t steps = 0;
    auto logTrail = [&] {
        if (!traceEnabled)
            return;
        const auto first = steps > trail.size() - 1 ? steps - (trail.size() - 1) : 0;
        for (auto i = first; i <= steps; ++i)
            printTrace(trail[i % trail.size()]);
    };

    for (; steps < limit; ++steps) {
        const uint16_t cs = machine.processor().s[v30::CS];
        const uint16_t ip = machine.processor().ip;
        if (traceEnabled)
            trail[steps % trail.size()] = capture(machine);
        try {
            const auto result = machine.step();
            if (result == v30::Result::brkem)
                throw std::runtime_error("V30 reached BRKEM");
            if (result == v30::Result::unsupported)
                throw std::runtime_error("V30 encountered an unsupported instruction");
        } catch (const std::runtime_error&) {
            if (traceEnabled)
                logTrail();
            else
                std::fprintf(stderr, "Stopped at %04x:%04x\n", cs, ip);
            screenshot(machine.hardware(), argv[2]);
            throw;
        }
        if (post != machine.hardware().postCode()) {
            post = machine.hardware().postCode();
            std::printf("POST 0x%02x at step %llu, clock %llu\n", post,
                        static_cast<unsigned long long>(steps + 1),
                        static_cast<unsigned long long>(machine.clocks()));
            std::fflush(stdout);
            completed |= post == 0xf0;
        }
        if ((asic1 || workabout || workaboutMx) && completed && machine.clocks() >= cpuHz * (asic1 ? 16ull : 8ull)) {
            ++steps;
            break;
        }
    }

    screenshot(machine.hardware(), argv[2]);
    const auto& cpu = machine.processor();
    if (mx && !workaboutMx && completed) {
        auto& chip = machine.hardware();
        const unsigned detectedKiB = chip.read16(0x6104);
        std::printf("MX RAM probe %u KiB, CPU divider %u\n", detectedKiB, chip.clockDivider());
    }
    std::printf("%llu steps, %llu clocks, PC %04x:%04x, display %ux%u\n",
                static_cast<unsigned long long>(steps), static_cast<unsigned long long>(machine.clocks()),
                cpu.s[v30::CS], cpu.ip, machine.hardware().lcdWidth(), machine.hardware().lcdHeight());
    if (traceEnabled) {
        --steps;
        logTrail();
    }
    return completed ? 0 : 1;
}

}

int main(int argc, char* argv[]) {
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
