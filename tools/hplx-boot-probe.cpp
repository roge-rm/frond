#include "hplx_machine.h"
#include "hplx_firmware.h"
#include "sync/Sha256.h"
#include "sh3_disasm.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr unsigned powerHoldMs = 250;

struct Options {
    std::string_view rom;
    HpLx::Board board = HpLx::Board::spitfire;
    unsigned seconds = 9;
    bool oracleTiming = false;
    bool modelCost = true;
    bool fastEngine = false;
    bool tracePc = false;
    bool digest = false;
    bool timing = false;
    std::vector<uint32_t> watch;
    struct PowerPress {
        unsigned atMs;
        bool nmi;
    };
    std::vector<PowerPress> power;
    BatteryPower battery;
    std::string_view pgm;
};

template <typename T>
T number(std::string_view input, int base) {
    if (base == 16 && input.substr(0, 2) == "0x") input.remove_prefix(2);
    if (input.empty()) throw std::runtime_error("missing number");
    T result{};
    const auto end = input.data() + input.size();
    const auto parsed = std::from_chars(input.data(), end, result, base);
    if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::runtime_error("invalid number");
    return result;
}

Options parse(int argc, char** argv) {
    if (argc < 2) throw std::runtime_error(
        "usage: hplx-boot-probe ROM [--board=luke|spitfire] [--seconds=N] "
        "[--engine=exact|fast|interpreter] [--timing] [--digest] "
        "[--oracle-timing] [--trace-pc] [--watch-pc=HEX] [--pgm=FILE] "
        "[--power-at=MS] [--nmi-at=MS] [--battery=SPEC]");
    Options options;
    options.rom = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const auto equal = arg.find('=');
        const auto key = arg.substr(0, equal);
        const auto value = equal == arg.npos ? std::string_view{} : arg.substr(equal + 1);
        if (arg == "--oracle-timing") options.oracleTiming = true;
        else if (arg == "--trace-pc") options.tracePc = true;
        else if (arg == "--timing") options.timing = true;
        else if (arg == "--digest") options.digest = true;
        else if (key == "--engine" && (value == "exact" || value == "fast" || value == "interpreter")) {
            options.modelCost = value != "interpreter";
            options.fastEngine = value == "fast";
        }
        else if (key == "--board" && value == "luke") options.board = HpLx::Board::luke;
        else if (key == "--board" && value == "spitfire") options.board = HpLx::Board::spitfire;
        else if (key == "--seconds") options.seconds = number<unsigned>(value, 10);
        else if (key == "--power-at" || key == "--nmi-at")
            options.power.push_back({number<unsigned>(value, 10), key == "--nmi-at"});
        else if (key == "--battery") {
            if (!BatteryPower::Parse(std::string(value), options.battery))
                throw std::runtime_error("invalid battery setting");
        }
        else if (key == "--watch-pc") options.watch.push_back(number<uint32_t>(value, 16));
        else if (key == "--pgm" && !value.empty()) options.pgm = value;
        else throw std::runtime_error("unknown or invalid option " + std::string(arg));
    }
    if (!options.seconds) throw std::runtime_error("seconds must be positive");
    std::sort(options.power.begin(), options.power.end(),
              [](const auto& a, const auto& b) { return a.atMs < b.atMs; });
    for (size_t i = 0; i < options.power.size(); ++i) {
        const uint64_t release = uint64_t(options.power[i].atMs) + powerHoldMs;
        if (release >= uint64_t(options.seconds) * 1000 ||
            (i + 1 < options.power.size() && release >= options.power[i + 1].atMs))
            throw std::runtime_error("the 250 ms power presses must not overlap or reach the end");
    }
    return options;
}

std::vector<uint8_t> readRom(std::string_view path) {
    std::ifstream input(std::string(path), std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || static_cast<uint64_t>(size) > HpLx::dumpBytes) throw std::runtime_error("cannot open ROM or invalid size");
    std::vector<uint8_t> data(static_cast<size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(data.data()), size)) throw std::runtime_error("cannot read ROM");
    const auto bytes = HpLx::firmwareSize(data.data(), data.size());
    if (!bytes) throw std::runtime_error("expected an HP 360LX ROM or an erased-padded 32 MiB dump");
    std::printf("input SHA-256 %s\n", frondSync::Sha256Hex(data.data(), data.size()).c_str());
    if (bytes != data.size()) {
        data.resize(bytes);
        std::printf("ROM SHA-256 %s\n", frondSync::Sha256Hex(data.data(), data.size()).c_str());
    }
    return data;
}

void saveScreen(const HpLx::Machine& machine, std::string_view path) {
    std::vector<uint8_t> pixels;
    if (!machine.screen(pixels)) throw std::runtime_error("LCD has no visible frame");
    std::ofstream output(std::string(path), std::ios::binary);
    output << "P5\n" << HpLx::Machine::screenWidth << ' ' << HpLx::Machine::screenHeight << "\n255\n";
    if (!output.write(reinterpret_cast<const char*>(pixels.data()), pixels.size()))
        throw std::runtime_error("cannot write LCD image");
}

void printRegisters(const Sh3::Registers& regs) {
    std::printf("pc=%08x pr=%08x sr=%08x spc=%08x", regs.pc, regs.pr, regs.sr, regs.spc);
    for (unsigned i = 0; i < regs.r.size(); ++i) std::printf(" r%u=%08x", i, regs.r[i]);
    std::printf("\n");
}

void printDigest(const HpLx::Machine& machine, const Sh3::Cpu& cpu, uint64_t retired,
                 uint64_t exceptions) {
    std::vector<uint8_t> bytes;
    std::string reason;
    if (!machine.saveState(bytes, reason)) throw std::runtime_error(reason);
    const auto append = [&](uint64_t value) {
        for (unsigned i = 0; i < 8; ++i) bytes.push_back(uint8_t(value >> (8 * i)));
    };
    const auto& regs = cpu.registers();
    for (auto value : regs.r) append(value);
    for (auto value : regs.bank) append(value);
    for (auto value : {regs.pc, regs.sr, regs.gbr, regs.vbr, regs.ssr, regs.spc,
                       regs.mach, regs.macl, regs.pr}) append(value);
    append(machine.ticks());
    append(retired);
    append(exceptions);
    append(cpu.lastEvent());
    append(cpu.sleeping());
    append(cpu.inDelaySlot());
    const auto debug = machine.debugOutput();
    append(debug.size());
    bytes.insert(bytes.end(), debug.begin(), debug.end());
    std::vector<uint8_t> screen;
    if (machine.screen(screen)) bytes.insert(bytes.end(), screen.begin(), screen.end());
    std::printf("digest %s retired=%llu exceptions=%llu guest_ticks=%llu\n",
                frondSync::Sha256Hex(bytes.data(), bytes.size()).c_str(),
                static_cast<unsigned long long>(retired), static_cast<unsigned long long>(exceptions),
                static_cast<unsigned long long>(machine.ticks()));
}

int run(const Options& options) {
    HpLx::Machine machine(options.board, readRom(options.rom), options.oracleTiming, options.modelCost,
                          options.fastEngine);
    if (options.fastEngine && !machine.fastEngine())
        throw std::runtime_error("Fast requires Dynarmic and board timing");
    machine.setBattery(options.battery);
    auto& soc = machine.soc();
    auto& cpu = soc.cpu();
    const uint64_t hz = machine.clockHz();
    uint64_t nextTrace = 0;
    size_t debugOffset = 0;
    std::optional<uint32_t> previousPc;
    bool firstInterrupt = false, lcdOn = false, sleeping = false, powerDown = false;
    size_t powerIndex = 0;
    const auto powerTick = [&] {
        if (powerIndex == options.power.size()) return UINT64_MAX;
        return (uint64_t(options.power[powerIndex].atMs) + (powerDown ? powerHoldMs : 0)) * hz / 1000;
    };
    std::printf("board=%s timing=%s clock=%llu\n", options.board == HpLx::Board::luke ? "luke" : "spitfire",
                options.oracleTiming ? "oracle" : "board", static_cast<unsigned long long>(hz));

    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto lastSample = start;
    uint64_t retired = 0, exceptions = 0, lastRetired = 0, lastTicks = 0;
    uint64_t nextSample = hz;
    const uint64_t stop = hz * options.seconds;
    while (machine.ticks() < stop) {
        const uint32_t pc = cpu.registers().pc;
        const auto seconds = [&] { return double(machine.ticks()) / hz; };
        if (previousPc != pc && std::find(options.watch.begin(), options.watch.end(), pc) != options.watch.end()) {
            std::printf("watch t=%.6f ", seconds());
            printRegisters(cpu.registers());
        }
        if (options.tracePc && machine.ticks() >= nextTrace) {
            std::printf("t=%.2f pc=%08x lcd=%u sleep=%u\n", seconds(), pc, lcdOn, cpu.sleeping());
            nextTrace += hz / 10;
        }

        previousPc = pc;
        if (machine.ticks() >= powerTick()) {
            powerDown = !powerDown;
            const bool nmi = options.power[powerIndex].nmi;
            if (nmi) soc.setNmi(!powerDown);
            else machine.setPowerKey(powerDown);
            std::printf("%s t=%.6f %s\n", nmi ? "NMI" : "ON", seconds(), powerDown ? "down" : "up");
            if (!powerDown) ++powerIndex;
        }
        uint64_t boundary = std::min(options.timing ? nextSample : stop, powerTick());
        if (options.tracePc) boundary = std::min(boundary, nextTrace);
        const auto step = machine.step(options.watch.empty() ? boundary - machine.ticks() : 1, options.watch.empty() && !options.oracleTiming && options.modelCost);
        if (step == Sh7707::Soc::Step::retired) retired += cpu.retiredInstructions();
        exceptions += step == Sh7707::Soc::Step::exception;
        if (step == Sh7707::Soc::Step::busFault) {
            const auto& fault = *soc.busFault();
            std::fprintf(stderr, "t=%.6f pc=%08x unmapped %s%s at %08x (%u bytes)\n", seconds(), pc,
                         fault.dma ? "DMA " : "", fault.write ? "write" : "read",
                         fault.address, fault.size);
            uint32_t opcode;
            if ((pc >> 29 == 4 || pc >> 29 == 5) && machine.readPhysical(pc & 0x1fffffff, 2, opcode))
                std::fprintf(stderr, "%04x  %s\n", opcode, Sh3::disassemble(opcode, pc).c_str());
            printRegisters(cpu.registers());
            return 1;
        }
        if (!firstInterrupt && step == Sh7707::Soc::Step::exception &&
            cpu.registers().pc == cpu.registers().vbr + 0x600) {
            std::printf("first interrupt t=%.6f event=%03x pc=%08x\n", seconds(), cpu.lastEvent(),
                        cpu.registers().pc);
            firstInterrupt = true;
        }

        const auto debug = machine.debugOutput();
        if (debug.size() != debugOffset && debug.back() == '\n') {
            auto line = debug.substr(debugOffset, debug.size() - debugOffset - 1);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            std::printf("debug: %.*s\n", int(line.size()), line.data());
            debugOffset = debug.size();
        }
        if (machine.powerSleeping() != sleeping) {
            sleeping = machine.powerSleeping();
            std::printf("power t=%.6f %s\n", seconds(), sleeping ? "standby" : "awake");
        }
        const bool visible = machine.displayActive();
        if (visible != lcdOn) {
            const auto frame = soc.io().lcdFrame();
            std::printf("lcd t=%.6f on=%u %ux%u %u bpp\n", seconds(), visible, frame.width, frame.height,
                        frame.bitsPerPixel);
            lcdOn = visible;
        }

        if (options.timing && machine.ticks() >= nextSample) {
            machine.flushClocks();
            const auto now = Clock::now();
            const double host = std::chrono::duration<double>(now - lastSample).count();
            const double guest = double(machine.ticks() - lastTicks) / hz;
            const double instructions = double(retired - lastRetired) / 1e6;
            std::printf("sample t=%.3f host=%.6f rate=%.3fx guest_MIPS=%.3f host_MIPS=%.3f\n",
                        seconds(), host, guest / host, instructions / guest, instructions / host);
            lastSample = now;
            lastRetired = retired;
            lastTicks = machine.ticks();
            nextSample += hz;
        }
    }
    if (options.timing) {
        const double host = std::chrono::duration<double>(lastSample - start).count();
        const double guest = double(machine.ticks()) / hz;
        std::printf("timing engine=%s host=%.6f guest=%.6f rate=%.3fx skipped_steps=%llu loop_instructions=%llu compiled=%llu short_plan=%llu\n",
                    options.oracleTiming ? "oracle" : machine.fastEngine() ? "fast" :
                    options.modelCost ? "exact" : "interpreter",
                    host, guest, guest / host, static_cast<unsigned long long>(machine.skippedIdleSteps()),
                    static_cast<unsigned long long>(machine.skippedLoopInstructions()),
                    static_cast<unsigned long long>(machine.compiledInstructions()),
                    static_cast<unsigned long long>(machine.shortPlanInstructions()));
    }
    machine.flushClocks();
    if (options.timing)
        std::printf("clock batches steps=%llu batches=%llu\n",
                    static_cast<unsigned long long>(machine.batchedClockSteps()),
                    static_cast<unsigned long long>(machine.clockBatches()));
    if (options.digest) printDigest(machine, cpu, retired, exceptions);
    if (!options.pgm.empty()) saveScreen(machine, options.pgm);
    std::printf("end t=%.3f ", double(machine.ticks()) / hz);
    printRegisters(cpu.registers());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    try {
        return run(parse(argc, argv));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "hplx-boot-probe: %s\n", error.what());
        return 1;
    }
}
