#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

#include "CPU.h"
#include "CPCrc.h"
#include "psion5_board.h"
#include "osaris_board.h"
#include "geofox_board.h"
#include "revo_sound.h"
#include "sdcard.h"
#include "windermere_machine.h"

namespace {
struct Action {
    uint64_t ms;
    enum Kind { shot, key, tap, icon, lid, point, menu, power } kind;
    std::string name;
    int x = 0, y = 0;
    bool down = false;
};

template <typename T>
bool number(std::string_view value, T& out) {
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, out);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

template <class Icon>
bool iconPoint(const Icon& icons, std::string_view name, int& x, int& y) {
    for (const auto& icon : icons) {
        if (icon.name != name) continue;
        x = icon.x;
        y = icon.y;
        return true;
    }
    return false;
}

bool parseAction(Action::Kind kind, std::string_view arg, std::vector<Action>& actions, bool osaris, bool geofox) {
    std::string_view fields[4];
    unsigned count = 0;
    for (;;) {
        if (count == 4 || arg.empty()) return false;
        const auto split = arg.find(',');
        fields[count++] = arg.substr(0, split);
        if (split == arg.npos) break;
        arg.remove_prefix(split + 1);
    }
    const bool coordinate = kind == Action::tap || kind == Action::point;
    const bool oneEvent = kind == Action::shot || kind == Action::lid || kind == Action::point;
    const unsigned required = coordinate ? 3 : 2;
    uint32_t at, hold = 100;
    if (count < required || count > required + !oneEvent ||
        !number(fields[0], at) || (count > required && (!number(fields[required], hold) || !hold)))
        return false;
    Action a{at, kind, std::string(fields[1])};
    if (geofox && kind == Action::key) {
        const auto split = fields[1].find(':');
        if (fields[1] == "power") a.kind = Action::power;
        else if (fields[1] == "pointer-menu") a.kind = Action::menu;
        else if (split == fields[1].npos ||
                 !number(fields[1].substr(0, split), a.x) || !number(fields[1].substr(split + 1), a.y) ||
                 a.x < 0 || a.x >= int(geofoxKeys::columns) || a.y < 0 || a.y >= int(geofoxKeys::rows)) return false;
    } else if (kind == Action::key && osaris) {
        if (!osarisBoard::findKey(a.name, a.x, a.y)) return false;
    } else if (kind == Action::key) {
        const auto* key = psion5Board::findKey(a.name);
        if (!key) return false;
        a.x = key->column;
        a.y = key->row;
    }
    if (coordinate && (!number(fields[1], a.x) || !number(fields[2], a.y))) return false;
    if ((kind == Action::point && !geofox) || (geofox && (kind == Action::icon || kind == Action::lid))) return false;
    if (kind == Action::icon) {
        const bool found = osaris ? iconPoint(osarisBoard::printedIcons, fields[1], a.x, a.y)
                                  : iconPoint(psion5Board::printedIcons, fields[1], a.x, a.y);
        if (!found) return false;
        a.kind = Action::tap;
    }
    a.down = true;
    if (kind == Action::lid) {
        if (a.name != "open" && a.name != "closed") return false;
        a.down = a.name == "open";
    }
    actions.push_back(a);
    if (!oneEvent) {
        a.down = false;
        a.ms += hold;
        actions.push_back(a);
    }
    return true;
}

bool screenshot(WindermereMachine& machine, const std::string& path, uint64_t ms, bool geofox) {
    std::vector<uint8_t> pixels;
    unsigned w, h;
    if (!machine.screenGrey(pixels, w, h)) return false;
    std::ofstream file(path, std::ios::binary);
    if (!(file << "P5\n" << w << ' ' << h << "\n255\n").write(
            reinterpret_cast<const char*>(pixels.data()), pixels.size())) return false;
    file.close();
    if (!file) return false;
    std::printf("shot ms=%llu size=%ux%u contrast=%u crc=%08x\n", (unsigned long long)ms, w, h,
                machine.contrast(), crc::CRC32(pixels.data(), pixels.size()));
    if (geofox)
        std::printf("backlight=%u codec_power=%u codec_gain=%u\n",
                    machine.backlightOn(), machine.codecPowered(), machine.codecGain());
    return true;
}
}

int main(int argc, char** argv) {
    const char* romPath = nullptr;
    const char* tracePath = nullptr;
    const char* cardPath = nullptr;
    const char* cardOutPath = nullptr;
    bool mains = false;
    std::optional<bool> fast;
    bool digest = false, run = false;
    std::vector<Action> actions;
    std::vector<std::pair<Action::Kind, std::string_view>> actionArgs;
    uint32_t seconds = 8;
    std::optional<uint32_t> geofoxRamMiB;
    bool osaris = false, geofox = false;
    unsigned languageIndex = 0, keyboardIndex = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--osaris") osaris = true;
        else if (arg == "--geofox") geofox = true;
        else if (arg == "--ram" && i + 1 < argc) {
            uint32_t ram;
            if (!number(std::string_view(argv[++i]), ram) || (ram != 4 && ram != 16)) return 2;
            geofoxRamMiB = ram;
        }
        else if (arg == "--digest") digest = true;
        else if (arg == "--run") run = true;
        else if (arg == "--mains") mains = true;
        else if (arg == "--cf" && i + 1 < argc) cardPath = argv[++i];
        else if (arg == "--cf-out" && i + 1 < argc) cardOutPath = argv[++i];
        else if ((arg == "--shot" || arg == "--tap" || arg == "--point" || arg == "--key" || arg == "--icon" || arg == "--case") && i + 1 < argc) {
            const auto kind = arg == "--shot" ? Action::shot : arg == "--tap" ? Action::tap :
                              arg == "--icon" ? Action::icon : arg == "--case" ? Action::lid :
                              arg == "--point" ? Action::point : Action::key;
            actionArgs.emplace_back(kind, argv[++i]);
            run = true;
        }
        else if (arg == "--locale" && i + 1 < argc) {
            const std::string_view locale = argv[++i];
            const auto comma = locale.find(',');
            if (comma == locale.npos || !number(locale.substr(0, comma), languageIndex) || languageIndex > 7 ||
                !number(locale.substr(comma + 1), keyboardIndex) || keyboardIndex > 7) return 2;
        }
        else if (arg == "--trace" && i + 1 < argc) tracePath = argv[++i];
        else if (arg == "--engine" && i + 1 < argc) {
            const std::string_view engine = argv[++i];
            if (engine != "exact" && engine != "fast") return 2;
            fast = engine == "fast";
        } else if (arg == "--seconds" && i + 1 < argc) {
            const std::string_view time = argv[++i];
            const auto parsed = std::from_chars(time.data(), time.data() + time.size(), seconds);
            if (parsed.ec != std::errc{} || parsed.ptr != time.data() + time.size() || !seconds) return 2;
        } else if (arg.substr(0, 2) == "--" || romPath) return 2;
        else romPath = argv[i];
    }
    for (const auto& [kind, value] : actionArgs) {
        if (!parseAction(kind, value, actions, osaris, geofox)) {
            std::fprintf(stderr, "Invalid action: %.*s\n", int(value.size()), value.data());
            return 2;
        }
    }
    if ((osaris && geofox) || (!geofox && geofoxRamMiB) || (geofox && keyboardIndex > 1)) return 2;
    const auto geofoxRam = geofoxRamMiB ? *geofoxRamMiB << 20 : geofoxBoard::defaultRam;
    const auto board = geofox ? geofoxBoard::options(keyboardIndex != 0, geofoxRam) :
                       osaris ? osarisBoard::options() : psion5Board::options(languageIndex, keyboardIndex);
    if (!romPath) {
        std::fprintf(stderr, "usage: eiger-boot-probe [--osaris|--geofox] [--engine exact|fast] [--seconds N] [--run] [--cf IMAGE [--cf-out IMAGE]] [--mains] [--digest] [--trace FILE] [--locale LANGUAGE,KEYBOARD]\n"
                             "       [--case MS,open|closed] [--shot MS,PGM] [--tap MS,X,Y[,HOLD_MS]] [--key MS,NAME[,HOLD_MS]] [--icon MS,NAME[,HOLD_MS]] ROM\n"
                             "       Geofox: [--ram 4|16] [--point MS,X,Y] [--key MS,COL:ROW|power|pointer-menu[,HOLD_MS]]\n");
        return 2;
    }
    if (cardOutPath && !cardPath) {
        std::fprintf(stderr, "--cf-out requires --cf\n");
        return 2;
    }
    std::ifstream input(romPath, std::ios::binary | std::ios::ate);
    const auto bytes = board.romChipBytes + board.cs1Bytes();
    if (!input || input.tellg() != bytes) {
        std::fprintf(stderr, "Expected a %s ROM\n", geofox ? "8 MiB Geofox" : osaris ? "8 MiB Osaris" : "6 MiB Series 5");
        return 2;
    }
    std::vector<uint8_t> rom(bytes);
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(rom.data()), rom.size())) return 2;
    std::string error;
    auto machine = fast ? WindermereMachine::create(board, std::move(rom), *fast, error)
                        : WindermereMachine::create(board, std::move(rom), error);
    if (!machine) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    if (fast.value_or(false) && !machine->fastEngine()) {
        std::fprintf(stderr, "Eiger Fast is not available\n");
        return 2;
    }

    if (mains) {
        revoPower::Inputs power;
        power.mains = true;
        power.battery = 3000;
        power.reference = 1000;
        machine->setPower(power);
    }
    if (cardPath) {
        std::ifstream card(cardPath, std::ios::binary | std::ios::ate);
        const auto size = card.tellg();
        if (!card || size <= 0 || size % 512 || uint64_t(size) > uint64_t(CfAta::maxSectors) * 512) {
            std::fprintf(stderr, "Expected a raw CompactFlash image\n");
            return 2;
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        card.seekg(0);
        if (!card.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) return 2;
        sdCardStore(1).initializeWithBytes(std::move(bytes), "FROND-PROBE-CF-00000000000000000");
        if (!machine->insertCompactFlash(false)) return 1;
    }
    unsigned buzzerFrames = 0, microphoneSamples = 0;
    if (geofox) {
        machine->microphoneSample = [&] {
            ++microphoneSamples;
            return WinCodec::silence;
        };
    }
    RevoSpeaker speaker;
    if (osaris) {
        speaker.out = [&](uint32_t frame) { buzzerFrames += frame != 0; };
        speaker.attach(machine->soc, [] { return 0; },
                       [&] { return !machine->inStandby(); }, [&] { return machine->fixedBuzzer(); });
    }

    const auto closeTrace = [](std::FILE* file) { std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(closeTrace)> trace(
        tracePath ? std::fopen(tracePath, "w") : nullptr, closeTrace);
    if (tracePath && !trace) { std::perror(tracePath); return 2; }

    auto regsCrc = [&] {
        const auto* regs = reinterpret_cast<const uint8_t*>(cpuGetRegisters(machine->cpu()));
        return crc::CRC32(regs, 16 * sizeof(uint32_t));
    };
    auto dramCrc = [&] { return crc::CRC32(machine->dram(), machine->dramBytes()); };
    uint32_t tickPc = 0, tickCpsr = 0, tickRegs = 0, tickDram = 0;
    uint64_t tickNs = 0, previousAcks = 0;
    machine->mmioTrace = [&](uint32_t pc, uint32_t address, unsigned size, bool write, uint32_t value) {
        if (trace) std::fprintf(trace.get(), "%llu %08x %c%u %08x %08x\n",
                                (unsigned long long)machine->nanoseconds(), pc, write ? 'W' : 'R', size, address, value);
        if (!tickPc && write && address == Eiger::base + Eiger::tickEoi) {
            const uint64_t acks = machine->soc.tickAcks;
            if (acks == previousAcks) return;
            previousAcks = acks;
            const auto cpsr = cpuGetRegExternal(machine->cpu(), ARM_REG_NUM_CPSR);
            if ((cpsr & ARM_SR_M) != ARM_SR_MODE_IRQ) return;
            tickPc = pc;
            tickCpsr = cpsr;
            tickNs = machine->nanoseconds();
            if (digest) {
                tickRegs = regsCrc();
                tickDram = dramCrc();
            }
        }
    };

    std::stable_sort(actions.begin(), actions.end(), [](const Action& a, const Action& b) { return a.ms < b.ms; });
    if (!actions.empty() && actions.back().ms > uint64_t(seconds) * 1000) {
        std::fprintf(stderr, "An action falls after the end of the run\n");
        return 2;
    }
    const uint64_t hz = machine->runHz();
    const uint64_t budget = uint64_t(seconds) * hz;
    auto next = actions.begin();
    while (run || !tickPc) {
        if (next != actions.end() && machine->cycles() >= (next->ms * hz + 999) / 1000) {
            const auto& a = *next++;
            if (a.kind == Action::key) machine->setKey(a.x, a.y, a.down);
            else if (a.kind == Action::tap) machine->setPen(a.down, a.x, a.y);
            else if (a.kind == Action::lid) machine->setCaseOpen(a.down);
            else if (a.kind == Action::point) machine->setPointerPosition(a.x, a.y);
            else if (a.kind == Action::menu) machine->setPointerMenu(a.down);
            else if (a.kind == Action::power) machine->setPowerKey(a.down);
            else {
                if (!screenshot(*machine, a.name, a.ms, geofox)) {
                    std::fprintf(stderr, "Could not save screen to %s\n", a.name.c_str());
                    return 1;
                }
                if (digest) std::printf("shot reg_crc=%08x dram_crc=%08x\n", regsCrc(), dramCrc());
            }
            continue;
        }
        if (machine->cycles() >= budget) break;
        const uint64_t event = next == actions.end() ? budget : (next->ms * hz + 999) / 1000;
        const auto stop = machine->run(std::min<uint64_t>(1024, event - machine->cycles()));
        if (osaris) speaker.advanceTo(machine->nanoseconds());
        if (stop != WinStop::budget) break;
    }
    if (trace) {
        const bool failed = std::fflush(trace.get()) != 0 || std::ferror(trace.get());
        if (failed) { std::perror(tracePath); return 2; }
    }
    std::printf("pc=%08x cpsr=%08x cycles=%llu idle=%llu time_ns=%llu tick_acks=%llu %s\n",
                machine->pc(), cpuGetRegExternal(machine->cpu(), ARM_REG_NUM_CPSR),
                (unsigned long long)machine->cycles(), (unsigned long long)machine->idleCycles(),
                (unsigned long long)machine->nanoseconds(), (unsigned long long)machine->soc.tickAcks,
                machine->stopText().c_str());
    if (osaris) std::printf("buzzer_frames=%u backlight=%u\n", buzzerFrames, machine->backlightOn());
    if (geofox) std::printf("microphone_samples=%u\n", microphoneSamples);
    if (tickPc) std::printf("first enabled tick acknowledged at pc=%08x cpsr=%08x time_ns=%llu\n",
                            tickPc, tickCpsr, (unsigned long long)tickNs);
    if (digest) {
        if (tickPc) std::printf("tick_reg_crc=%08x tick_dram_crc=%08x\n", tickRegs, tickDram);
        std::printf("reg_crc=%08x dram_crc=%08x\n", regsCrc(), dramCrc());
    }
    std::fprintf(stderr, "poll_skips=%llu poll_clocks=%llu\n",
                 (unsigned long long)machine->pollSkips(), (unsigned long long)machine->pollSkipClocks());
    if (machine->fastEngine())
        std::fprintf(stderr, "jit_retired=%llu\n", (unsigned long long)machine->jitRetired());
    if (!tickPc || machine->stopInfo().stop != WinStop::budget) return 1;
    if (cardOutPath) {
        const auto card = sdCardStore(1).data();
        // The input image is a fixture, so only create a new file.
        std::FILE* output = std::fopen(cardOutPath, "wbx");
        if (!output) { std::perror(cardOutPath); return 2; }
        const bool written = card.data && std::fwrite(card.data, 1, card.size, output) == card.size;
        if (std::fclose(output) != 0 || !written) {
            std::fprintf(stderr, "Could not save CompactFlash to %s\n", cardOutPath);
            return 2;
        }
    }
    return 0;
}
