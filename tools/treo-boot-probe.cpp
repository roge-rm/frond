#include "CPU.h"
#include "MMU.h"
#include "soc_PXA.h"
#include "sync/Sha256.h"
#include "treo650_board.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <vector>
#include <string>
#include <system_error>
#include <unistd.h>
#include <variant>

namespace {
struct Press { KeyId key; unsigned ms; };
struct Tap { int x, y; };
struct Wait { unsigned ms; };
struct Reset {};
using Action = std::variant<std::string, Press, Tap, Wait, Reset>;

constexpr uint64_t hz = 312'000'000;

void RunFor(SocPXA& soc, unsigned ms) {
    soc.Run(hz / 1000 * ms, hz);
}

void PrintIrqStatus(ArmCpu* cpu) {
    auto* memory = cpuGetMem(cpu);
    uint32_t pending = 0, match = 0;
    if (memAccess(memory, 0x40d00000, sizeof(pending), false, &pending) &&
        memAccess(memory, 0x40a00014, sizeof(match), false, &match))
        std::cout << std::hex << "irq-pending=0x" << pending << " timer-status=0x" << match
                  << " cpsr=0x" << cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) << std::dec << '\n';
}

void PrintPowerState(SocPXA& soc) {
    auto* memory = cpuGetMem(soc.GetCpu());
    const auto read = [memory](uint32_t address) {
        uint32_t value{};
        if (!memAccess(memory, address, sizeof(value), false, &value))
            throw std::runtime_error("cannot read power state");
        return value;
    };
    std::cout << "sleeping=" << soc.PowerSleeping() << " wakes=" << soc.PowerWakes()
              << " rtc=" << read(0x40900000) << " alarm=" << read(0x40900004)
              << std::hex << " pwer=0x" << read(0x40f0000c)
              << " rcsr=0x" << read(0x40f00030) << std::dec << '\n';
    std::cout << "battery-state " << soc.Battery().Describe() << '\n';
}

uint32_t PeekWord(ArmCpu* cpu, uint32_t address) {
    uint32_t word = 0;
    auto* memory = cpuGetMem(cpu);
    if (!memIsMemory(memory, address, sizeof(word)) ||
        !memAccess(memory, address, sizeof(word), false, &word))
        throw std::runtime_error("peek address must point into RAM or ROM");
    return word;
}

void WriteScreen(SocPXA& soc, const std::string& path) {
    uint32_t first = 0, last = 0;
    const auto* frame = soc.GetPendingFrame(first, last);
    if (!soc.LcdEnabled() || !frame)
        throw std::runtime_error("guest has no pending LCD frame");
    std::ofstream file(path, std::ios::binary);
    file << "P6\n320 320\n255\n";
    for (unsigned i = 0; i < 320 * 320; ++i) {
        file.put(static_cast<char>(frame[i]));
        file.put(static_cast<char>(frame[i] >> 8));
        file.put(static_cast<char>(frame[i] >> 16));
    }
    if (!file) throw std::runtime_error("cannot write screenshot: " + path);
}

void DumpBytes(const std::string& path, const uint8_t* bytes, size_t size) {
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_BINARY
    flags |= O_BINARY;
#endif
    const int fd = open(path.c_str(), flags, 0600);
    if (fd < 0)
        throw std::system_error(errno, std::generic_category(), "cannot create dump " + path);

    int writeError = 0;
    for (size_t offset = 0; offset < size;) {
        const auto written = write(fd, bytes + offset, size - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) {
            writeError = written < 0 ? errno : EIO;
            break;
        }
        offset += written;
    }
    const int closeError = close(fd) < 0 ? errno : 0;
    if (writeError)
        throw std::system_error(writeError, std::generic_category(), "cannot write dump " + path);
    if (closeError)
        throw std::system_error(closeError, std::generic_category(), "cannot close dump " + path);
}

std::vector<uint8_t> Read(const char* path, size_t size) {
    std::ifstream file(path, std::ios::binary);
    std::vector<uint8_t> bytes(size);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size) || file.peek() != EOF)
        throw std::runtime_error(std::string("wrong size or unreadable: ") + path);
    return bytes;
}
}

int main(int argc, char** argv) {
    try {
        bool fast = false, trace = false, digest = false, powerState = false;
        std::optional<uint32_t> palmEpoch;
        std::optional<BatteryPower> battery;
        uint64_t cycles = 50'000'000;
        std::vector<uint32_t> gates;
        std::vector<Action> actions;
        std::string flashDump, ramDump;
        std::vector<uint32_t> peek, peekVirtual;
        int i = 1;
        for (; i < argc && argv[i][0] == '-'; ++i) {
            const std::string option = argv[i];
            if (option == "--trace") trace = true;
            else if (option == "--digest") digest = true;
            else if (option == "--power-state") powerState = true;
            else if (option == "--engine" && i + 1 < argc) {
                const std::string engine = argv[++i];
                if (engine != "exact" && engine != "fast") throw std::runtime_error("unknown engine");
                fast = engine == "fast";
            } else if (option == "--cycles" && i + 1 < argc) {
                cycles = std::stoull(argv[++i]);
            } else if (option == "--dump-flash" && i + 1 < argc) {
                flashDump = argv[++i];
            } else if (option == "--dump-ram" && i + 1 < argc) {
                ramDump = argv[++i];
            } else if (option == "--screenshot" && i + 1 < argc) {
                actions.emplace_back(std::string(argv[++i]));
            } else if (option == "--tap" && i + 2 < argc) {
                const int x = std::stoi(argv[++i]);
                const int y = std::stoi(argv[++i]);
                if (x < 0 || x >= 320 || y < 0 || y >= 320)
                    throw std::runtime_error("tap outside the Treo display");
                actions.emplace_back(Tap{x, y});
            } else if ((option == "--key" && i + 1 < argc) ||
                       (option == "--hold-key" && i + 2 < argc)) {
                const auto n = std::stoul(argv[++i]);
                if (n <= keyInvalid || n >= keyIdCount) throw std::runtime_error("key ID out of range");
                const auto ms = option == "--hold-key" ? std::stoul(argv[++i]) : 100;
                if (!ms || ms > 60'000) throw std::runtime_error("key hold must be between 1 and 60000 ms");
                actions.emplace_back(Press{static_cast<KeyId>(n), static_cast<unsigned>(ms)});
            } else if (option == "--reset") {
                actions.emplace_back(Reset{});
            } else if (option == "--wait-ms" && i + 1 < argc) {
                const auto ms = std::stoul(argv[++i]);
                if (ms > 60'000) throw std::runtime_error("wait above one minute");
                actions.emplace_back(Wait{static_cast<unsigned>(ms)});
            } else if (option == "--battery" && i + 1 < argc) {
                BatteryPower parsed;
                if (!BatteryPower::Parse(argv[++i], parsed)) throw std::runtime_error("invalid battery setting");
                battery = parsed;
            } else if (option == "--palm-epoch" && i + 1 < argc) {
                const auto epoch = std::stoull(argv[++i]);
                if (epoch > UINT32_MAX) throw std::runtime_error("Palm epoch seconds out of range");
                palmEpoch = static_cast<uint32_t>(epoch);
            } else if (option == "--peek" && i + 1 < argc) {
                peek.push_back(std::stoul(argv[++i], nullptr, 0));
            } else if (option == "--peek-virtual" && i + 1 < argc) {
                peekVirtual.push_back(std::stoul(argv[++i], nullptr, 0));
            } else if (option == "--until-pc" && i + 1 < argc) {
                gates.push_back(std::stoul(argv[++i], nullptr, 0));
            } else {
                throw std::runtime_error("unknown option: " + option);
            }
        }
        if (argc - i != 2)
            throw std::runtime_error("usage: treo-boot-probe [--engine exact|fast] [--trace] [--digest] [--power-state] [--battery SETTING] [--palm-epoch SECONDS] [--cycles N] [--screenshot PATH] [--tap X Y] [--key ID] [--hold-key ID MS] [--wait-ms N] [--reset] [--dump-flash PATH] [--dump-ram PATH] [--until-pc ADDRESS] [--peek ADDRESS] [--peek-virtual ADDRESS] IPL FLASH");

        if (gates.empty() && actions.empty()) gates.push_back(0xa1700000);
        if (!cpuSetFastEngine(fast)) throw std::runtime_error("Fast engine unavailable");
        auto ipl = Read(argv[i], 2048);
        auto flash = Read(argv[i + 1], DiskOnChip::imageSize);
        SocPXA soc(deviceTypeTreo650, 32u << 20, ipl.data(), ipl.size(), flash.data(), flash.size(), -1, 2);
        auto& board = *soc.TreoBoard();
        board.SetTrace(trace);
        auto* cpu = soc.GetCpu();
        soc.SetFollowCoreClock(true);
        if (battery && !soc.SetBattery(*battery)) throw std::runtime_error("the Treo battery cannot be set");
        if (palmEpoch && !memAccess(cpuGetMem(cpu), 0x40900000, sizeof(*palmEpoch), true, &*palmEpoch))
            throw std::runtime_error("cannot set the Palm RTC");


        constexpr uint64_t traceInterval = 100'000;
        size_t nextGate = 0;
        bool irqSeen = false;
        while (cycles && !board.FailedAddress()) {
            const auto slice = std::min(cycles, traceInterval);
            const auto gate = gates.empty() ? 0 : gates[nextGate];
            const bool reached = !gates.empty() && soc.RunToNativePc(gate, gate, slice, hz);
            if (gates.empty()) soc.Run(slice, hz);
            if (trace) {
                std::cerr << "ns=" << soc.GetTime() << " pc=0x" << std::hex << cpuGetRegExternal(cpu, 15);
                for (int reg = 0; reg < 16; ++reg)
                    std::cerr << " r" << std::dec << reg << "=0x" << std::hex << cpuGetRegExternal(cpu, reg);
                std::cerr << " cpsr=0x" << cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) << std::dec << '\n';
            }
            if (reached) {
                std::cout << "reached=0x" << std::hex << gate << std::dec << " ns=" << soc.GetTime() << '\n';
                if (gate == 0x00000018 || gate == 0xffff0018) {
                    irqSeen = true;
                    PrintIrqStatus(cpu);
                } else if (irqSeen) {
                    PrintIrqStatus(cpu);
                }
                if (++nextGate == gates.size()) break;
            }
            cycles -= slice;
        }
        for (auto address : peek)
            std::cout << std::hex << "mem[0x" << address << "]=0x" << PeekWord(cpu, address) << std::dec << '\n';
        for (auto address : peekVirtual) {
            const auto result = mmuTranslateInspect(cpuGetMMU(cpu), address, false);
            if (!MMU_TRANSLATE_RESULT_OK(result)) throw std::runtime_error("virtual peek address could not be translated");
            std::cout << std::hex << "virt[0x" << address << "]=0x" << PeekWord(cpu, MMU_TRANSLATE_RESULT_PA(result)) << std::dec << '\n';
        }
        std::cout << "pc=0x" << std::hex << cpuGetRegExternal(cpu, 15);
        if (!gates.empty()) std::cout << " target=0x" << gates.back();
        if (board.FailedAddress()) std::cout << " unsupported-mmio=0x" << board.FailedAddress();
        std::cout << std::dec << " ns=" << soc.GetTime() << '\n';
        for (const auto& action : actions) {
            if (board.FailedAddress() || nextGate != gates.size()) break;
            if (const auto* shot = std::get_if<std::string>(&action)) {
                WriteScreen(soc, *shot);
            } else if (const auto* tap = std::get_if<Tap>(&action)) {
                soc.PenDown(tap->x, tap->y);
                RunFor(soc, 250);
                soc.PenUp();
                RunFor(soc, 300);
            } else if (const auto* press = std::get_if<Press>(&action)) {
                soc.KeyDown(press->key);
                RunFor(soc, press->ms);
                soc.KeyUp(press->key);
                RunFor(soc, 200);
            } else if (const auto* wait = std::get_if<Wait>(&action)) {
                RunFor(soc, wait->ms);
            } else {
                soc.Reset();
            }
        }
        if (!actions.empty()) {
            std::cout << "final-pc=0x" << std::hex << cpuGetRegExternal(cpu, 15);
            if (board.FailedAddress()) std::cout << " unsupported-mmio=0x" << board.FailedAddress();
            std::cout << std::dec << " ns=" << soc.GetTime() << '\n';
        }
        if (digest) {
            const auto ram = soc.GetMemoryData();
            std::cout << "ram-sha256=" << frondSync::Sha256Hex(
                static_cast<const uint8_t*>(ram.data), ram.size) << '\n';

            uint64_t blocks = 0, instructions = 0, idleSkips, idleCycles, delaySkips, delayCycles, pollSkips, pollCycles;
            cpuJitExecutionCounts(cpu, &blocks, &instructions);
            cpuJitIdleSkips(&idleSkips, &idleCycles);
            cpuJitDelaySkips(&delaySkips, &delayCycles);
            cpuJitPollSkips(&pollSkips, &pollCycles);
            std::cout << "jit-instructions=" << instructions
                      << " idle-skips=" << idleSkips << " idle-cycles=" << idleCycles
                      << " delay-skips=" << delaySkips << " delay-cycles=" << delayCycles
                      << " poll-skips=" << pollSkips << " poll-cycles=" << pollCycles << '\n';
        }
        if (powerState) PrintPowerState(soc);
        if (nextGate != gates.size() || board.FailedAddress()) return 1;
        if (!flashDump.empty()) DumpBytes(flashDump, flash.data(), flash.size());
        if (!ramDump.empty()) {
            const auto ram = soc.GetMemoryData();
            DumpBytes(ramDump, static_cast<const uint8_t*>(ram.data), ram.size);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
