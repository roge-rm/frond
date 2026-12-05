// Run a Microsoft Device Emulator image and keep each UART stream.
#include <SDL.h>

#include <array>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string_view>
#include <vector>

#include "CPU.h"
#include "DeviceEmulatorInstall.h"
#include "MachineFolder.h"
#include "SessionIo.h"
#include "device_emulator_board.h"
#include "sync/SyncManager.h"
#include "device-emulator-audio.h"
#include "device-emulator-window.h"
#include "machine_state_archive.h"
#include "radio/MessagingStore.h"
#include "sync/Sha256.h"

namespace {
bool number(const char* text, uint64_t limit, uint64_t& result) {
    if (!*text || *text == '-') return false;
    char* end;
    errno = 0;
    result = std::strtoull(text, &end, 0);
    return !errno && !*end && result <= limit;
}

struct Access {
    uint32_t pc, address, value;
    unsigned size;
    bool write;
};

// Script times are instruction-budget units, including cycles spent idle.
struct Event {
    enum class Action { screen, pen, key, power, battery, speakerphone, powerState };
    uint64_t time;
    Action action;
    bool down = false;
    unsigned x = 0, y = 0;
    BatteryPower battery;
};

bool readScript(const char* path, uint64_t limit, std::vector<Event>& events) {
    std::ifstream input(path);
    if (!input) return false;
    std::string line;
    unsigned lineNumber = 0;
    while (std::getline(input, line)) {
        ++lineNumber;
        std::istringstream fields(line.substr(0, line.find('#')));
        std::string time, action, state, x, y, extra;
        if (!(fields >> time)) continue;
        Event e{};
        bool valid = number(time.c_str(), limit, e.time) && (events.empty() || e.time >= events.back().time);
        fields >> action;
        if (action == "screen") e.action = Event::Action::screen;
        else if (action == "power-state") e.action = Event::Action::powerState;
        else if (action == "battery") {
            e.action = Event::Action::battery;
            std::string spec;
            std::getline(fields, spec);
            valid &= BatteryPower::Parse(spec, e.battery);
        } else if (action == "speakerphone") {
            e.action = Event::Action::speakerphone;
            uint64_t route = 0;
            fields >> state;
            valid &= number(state.c_str(), 7, route);
            e.x = unsigned(route);
        } else {
            fields >> state;
            valid &= state == "down" || state == "up";
            e.down = state == "down";
            uint64_t value = 0;
            if (action == "pen") {
                e.action = Event::Action::pen;
                if (e.down) {
                    fields >> x >> y;
                    valid &= number(x.c_str(), UINT16_MAX, value);
                    e.x = unsigned(value);
                    valid &= number(y.c_str(), UINT16_MAX, value);
                    e.y = unsigned(value);
                }
            } else if (action == "key") {
                e.action = Event::Action::key;
                fields >> x;
                valid &= number(x.c_str(), 0x7f, value) && value;
                e.x = unsigned(value);
            } else if (action == "power") e.action = Event::Action::power;
            else valid = false;
        }
        if (!valid || fields >> extra) {
            std::fprintf(stderr, "%s:%u: invalid input event\n", path, lineNumber);
            return false;
        }
        events.push_back(e);
    }
    return input.eof();
}

bool screenshot(const deviceEmulator::Board& display, const std::filesystem::path& path) {
    std::vector<uint32_t> pixels;
    unsigned width = 0, height = 0;
    std::string error;
    if (!display.screen(pixels, width, height, error)) {
        std::fprintf(stderr, "%s: %s\n", path.c_str(), error.c_str());
        return false;
    }
    std::ofstream file(path, std::ios::binary);
    file << "P6\n" << width << ' ' << height << "\n255\n";
    for (uint32_t pixel : pixels) {
        const char rgb[] = {char(pixel >> 16), char(pixel >> 8), char(pixel)};
        file.write(rgb, sizeof rgb);
    }
    file.close();
    if (file) return true;
    std::fprintf(stderr, "Could not write %s\n", path.c_str());
    return false;
}

void printPowerState(deviceEmulator::Board& board) {
    const auto& machine = board.machine();
    const auto leds = board.notificationLeds();
    std::printf("power: %s, %u%% %s, backlight %d/1000, LEDs %u/%u, vibration %u, speakerphone %u"
                ", sleeps %" PRIu64 ", wakes %" PRIu64 ", last wake %08x\n",
                machine.asleep() ? "asleep" : "awake", board.battery().Percent(),
                board.battery().ExternalPower() ? "AC" : "battery", machine.backlightLevel(),
                unsigned(leds[0]), unsigned(leds[1]), unsigned(board.vibrating()), unsigned(board.audioRoute()),
                machine.sleepCount(), machine.wakeCount(), machine.lastWakeSources());
}

class WaveInput {
public:
    bool open(const char* path) {
        SDL_AudioSpec spec{};
        uint8_t* data = nullptr;
        uint32_t size = 0;
        if (!SDL_LoadWAV(path, &spec, &data, &size)) return false;
        std::unique_ptr<uint8_t, decltype(&SDL_FreeWAV)> wave(data, SDL_FreeWAV);
        std::unique_ptr<SDL_AudioStream, decltype(&SDL_FreeAudioStream)> stream(
            SDL_NewAudioStream(spec.format, spec.channels, spec.freq, AUDIO_S16SYS, 1, spec.freq),
            SDL_FreeAudioStream);
        if (!stream || size > INT32_MAX || SDL_AudioStreamPut(stream.get(), data, int(size)) != 0 ||
            SDL_AudioStreamFlush(stream.get()) != 0)
            return false;
        const int available = SDL_AudioStreamAvailable(stream.get());
        if (available <= 0 || available % sizeof(int16_t)) return false;
        samples.resize(size_t(available) / sizeof(int16_t));
        rate = spec.freq;
        return SDL_AudioStreamGet(stream.get(), samples.data(), available) == available;
    }

    AudioInputSource source() {
        return {this, [](void* context, AudioInputRoute, uint32_t numerator, uint32_t denominator) {
            return static_cast<WaveInput*>(context)->pull(numerator, denominator);
        }};
    }

private:
    int16_t pull(uint32_t numerator, uint32_t denominator) {
        if (!numerator || position >= double(samples.size())) return 0;
        const auto index = size_t(position);
        const int16_t next = index + 1 < samples.size() ? samples[index + 1] : 0;
        const int16_t result = int16_t(samples[index] + (next - samples[index]) * (position - index));
        if (numerator != lastNumerator || denominator != lastDenominator) {
            step = double(rate) * denominator / numerator;
            lastNumerator = numerator;
            lastDenominator = denominator;
        }
        position += step;
        return result;
    }

    std::vector<int16_t> samples;
    int rate = 0;
    uint32_t lastNumerator = 0, lastDenominator = 0;
    double position = 0, step = 0;
};

class WaveOutput {
public:
    bool open(const std::filesystem::path& path) {
        file.open(path, std::ios::binary);
        std::array<char, 44> placeholder{};
        file.write(placeholder.data(), placeholder.size());
        return bool(file);
    }

    static void push(void* context, uint32_t packed) {
        auto& self = *static_cast<WaveOutput*>(context);
        self.block[self.used++] = SDL_SwapLE32(packed);
        if (self.used == self.block.size()) self.flush();
    }

    bool finish() {
        flush();
        std::array<uint8_t, 44> header{'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',
                                       16,0,0,0,1,0,2,0,0,0,0,0,0,0,0,0,4,0,16,0,'d','a','t','a'};
        const auto put32 = [&](size_t offset, uint32_t value) {
            const uint32_t little = SDL_SwapLE32(value);
            std::memcpy(header.data() + offset, &little, sizeof little);
        };
        put32(4, 36 + bytes);
        put32(24, S3c2442Machine::deviceEmulatorAudioRate);
        put32(28, S3c2442Machine::deviceEmulatorAudioRate * 4);
        put32(40, bytes);
        file.seekp(0);
        file.write(reinterpret_cast<const char*>(header.data()), header.size());
        file.close();
        return bool(file);
    }

private:
    void flush() {
        const auto count = uint32_t(used * sizeof(block[0]));
        if (count > UINT32_MAX - 36 - bytes) file.setstate(std::ios::failbit);
        if (file && count) {
            file.write(reinterpret_cast<const char*>(block.data()), count);
            bytes += count;
        }
        used = 0;
    }
    std::ofstream file;
    std::array<uint32_t, 4096> block{};
    size_t used = 0;
    uint32_t bytes = 0;
};

int usage() {
    std::fprintf(stderr, "usage: device-emulator-boot IMAGE OUTPUT [--ram MiB] [--instructions N] "
                         "[--engine exact|fast] [--checkpoint PC]... [--digest] [--trace-mmio] [--history N]\n"
                         "    [--screen] [--script FILE | --interactive]\n"
                         "    [--load-state FILE] [--save-state] [--reset soft|hard]\n"
                         "    [--battery SPEC] [--speakerphone 0..7] [--power-state]\n"
                         "    SPEC: max or level N or host N, followed by optional charging or battery\n"
                         "    Speakerphone bits: 1 car kit, 2 headset, 4 speaker\n"
                         "    [--audio-in WAV] [--audio-out] (replay only)\n"
                         "    [--machine-folder DIR | --card-folder DIR] [--install CAB]\n"
                         "    [--network off|cs8900|ne2000] [--activesync dma|serial --sync-root DIR]\n"
                         "    [--cellular off|local|PORT:PEER] [--trace-cellular]\n"
                         "    [--messaging-folder DIR --messaging-machine ID]\n"
                         "    [--uart0 ENDPOINT] [--uart1 ENDPOINT] [--uart2 ENDPOINT | --irda ENDPOINT]\n"
                         "    ENDPOINT: off, pty, tcp:PORT or unix:PATH. --serial-port also selects UART0.\n");
    return 2;
}
}

int main(int argc, char** argv) {
    using namespace deviceEmulator;
    if (argc < 3) return usage();

    uint64_t requestedRam = 0, instructions = 100000000, history = 0;
    bool digest = false, traceMmio = false, screen = false, interactive = false;
    bool saveState = false, powerState = false, dumpAudio = false;
    const char* inputAudio = nullptr;
    std::optional<BatteryPower> battery;
    std::optional<uint8_t> route;
    const char* script = nullptr;
    const char* statePath = nullptr;
    const char* cellular = nullptr;
    const char* messagingFolder = nullptr;
    const char* messagingMachine = nullptr;
    bool traceCellular = false;
    const char* machineFolder = nullptr;
    const char* cardFolder = nullptr;
    const char* installCab = nullptr;
    const char* syncRoot = nullptr;
    std::optional<Board::NetworkAdapter> network;
    Board::SyncPort syncPort = Board::SyncPort::off;
    std::array<HostSerial::Config, 3> serialPorts;
    HostSerial::Config irPort;
    enum class Reset { none, soft, hard };
    auto reset = Reset::none;
    auto engine = Board::Engine::automatic;
    std::vector<uint32_t> checkpoints;
    for (int i = 3; i < argc; ++i) {
        const std::string_view option = argv[i];
        if (option == "--trace-cellular") {
            traceCellular = true;
            continue;
        }
        if (option == "--trace-mmio") {
            traceMmio = true;
            continue;
        }
        if (option == "--digest") {
            digest = true;
            continue;
        }
        if (option == "--screen") {
            screen = true;
            continue;
        }
        if (option == "--save-state") {
            saveState = true;
            continue;
        }
        if (option == "--audio-out") {
            dumpAudio = true;
            continue;
        }
        if (option == "--power-state") {
            powerState = true;
            continue;
        }
        if (option == "--interactive") {
            interactive = true;
            continue;
        }
        if (i + 1 == argc) return usage();
        uint64_t value;
        if (option == "--script") script = argv[i + 1];
        else if (option == "--load-state") statePath = argv[i + 1];
        else if (option == "--cellular") cellular = argv[i + 1];
        else if (option == "--messaging-folder") messagingFolder = argv[i + 1];
        else if (option == "--messaging-machine") messagingMachine = argv[i + 1];
        else if (option == "--machine-folder") machineFolder = argv[i + 1];
        else if (option == "--card-folder") cardFolder = argv[i + 1];
        else if (option == "--install") installCab = argv[i + 1];
        else if (option == "--sync-root") syncRoot = argv[i + 1];
        else if (option == "--activesync") {
            const std::string_view name = argv[i + 1];
            if (name == "dma") syncPort = Board::SyncPort::dma;
            else if (name == "serial") syncPort = Board::SyncPort::serial;
            else return usage();
        } else if (option == "--network") {
            const std::string_view name = argv[i + 1];
            if (name == "off") network = Board::NetworkAdapter::off;
            else if (name == "cs8900") network = Board::NetworkAdapter::cs8900;
            else if (name == "ne2000") network = Board::NetworkAdapter::ne2000;
            else return usage();
        } else if (option == "--serial-port" || option == "--uart0" || option == "--uart1" ||
                   option == "--uart2" || option == "--irda") {
            auto& port = option == "--irda" ? irPort : serialPorts[option == "--serial-port" ? 0 : option.back() - '0'];
            if (!HostSerial::Parse(argv[i + 1], port) || port.kind == HostSerial::Kind::syncManager)
                return usage();
        }
        else if (option == "--audio-in") inputAudio = argv[i + 1];
        else if (option == "--battery") {
            if (!BatteryPower::Parse(argv[i + 1], battery.emplace())) return usage();
        } else if (option == "--speakerphone" && number(argv[i + 1], 7, value)) {
            route = uint8_t(value);
        } else if (option == "--reset") {
            const std::string_view name = argv[i + 1];
            if (name == "soft") reset = Reset::soft;
            else if (name == "hard") reset = Reset::hard;
            else return usage();
        } else if (option == "--engine") {
            const std::string_view name = argv[i + 1];
            if (name == "exact") engine = Board::Engine::exact;
            else if (name == "fast") engine = Board::Engine::fast;
            else return usage();
        } else if (option == "--ram" && number(argv[i + 1], 256, value) && value >= 64) requestedRam = value;
        else if (option == "--instructions" && number(argv[i + 1], UINT64_MAX / 2, value)) instructions = value;
        else if (option == "--checkpoint" && number(argv[i + 1], UINT32_MAX, value)) checkpoints.push_back(uint32_t(value));
        else if (option == "--history" && number(argv[i + 1], 1024, value)) history = value;
        else return usage();
        ++i;
    }

    if (bool(messagingFolder) != bool(messagingMachine)) return usage();
    if ((machineFolder && cardFolder) || (installCab && !machineFolder && !cardFolder)) return usage();
    if ((syncPort != Board::SyncPort::off) != bool(syncRoot) ||
        (syncPort == Board::SyncPort::serial && serialPorts[0].kind != HostSerial::Kind::off) ||
        (irPort.kind != HostSerial::Kind::off && serialPorts[2].kind != HostSerial::Kind::off)) return usage();
    std::vector<Event> events;
    if (interactive && (script || !checkpoints.empty() || inputAudio || dumpAudio)) return usage();
    if (script && (!checkpoints.empty() || !readScript(script, instructions, events))) return usage();

    std::ifstream input(argv[1], std::ios::binary | std::ios::ate);
    const auto inputSize = input.tellg();
    if (inputSize <= 0 || inputSize > (128 << 20)) {
        std::fprintf(stderr, "Could not open the Device Emulator image or its size is invalid\n");
        return 1;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(inputSize));
    if (!input.seekg(0) || !input.read(reinterpret_cast<char*>(bytes.data()), inputSize)) {
        std::fprintf(stderr, "Could not read the Device Emulator image\n");
        return 1;
    }
    std::string error;
    const auto* profile = Identify(bytes.data(), bytes.size(), error);
    BootImage boot;
    if (!profile || !PlanBoot(bytes.data(), bytes.size(), boot, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    const unsigned ramMib = requestedRam ? unsigned(requestedRam) : profile->ramMib;
    if (history && engine == Board::Engine::fast) return usage();
    if (history) engine = Board::Engine::exact;
    const Board::Options options{ramMib, uint16_t(profile->width), uint16_t(profile->height), engine, profile->edition};
    auto board = Board::create(boot, options, error);
    if (!board) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    const uint32_t entry = boot.entry;
    boot.spans.clear();
    std::vector<uint8_t>().swap(bytes);

    if (cellular && std::string_view(cellular) != "off") {
        if (profile->model != Model::phone || profile->os == Os::mobile653 ||
            profile->os == Os::pocketPc2003Se) {
            std::fprintf(stderr, "This firmware has no Device Emulator GSM driver\n");
            return 1;
        }
        if (!board->setCellularRadio(cellular, traceCellular, error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
    }
    if (statePath) {
        std::ifstream state(statePath, std::ios::binary | std::ios::ate);
        const auto size = state.tellg();
        // Room for the largest SDRAM, NOR and NAND images and archive metadata.
        if (size <= 0 || size > (512 << 20)) {
            std::fprintf(stderr, "%s: could not open state or its size is invalid\n", statePath);
            return 1;
        }
        std::vector<uint8_t> data(static_cast<size_t>(size));
        if (!state.seekg(0) || !state.read(reinterpret_cast<char*>(data.data()), size)) {
            std::fprintf(stderr, "%s: could not read state\n", statePath);
            return 1;
        }
        if (!board->loadState(data.data(), data.size(), error)) {
            std::fprintf(stderr, "%s: %s\n", statePath, error.c_str());
            return 1;
        }
    }
    if (cellular && std::string_view(cellular) == "off") board->setCellularRadio("off", false, error);
    if (network && !board->setNetworkAdapter(*network, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    if (reset == Reset::soft) board->softReset();
    if (reset == Reset::hard) board->hardReset();
    if (battery) board->setBattery(*battery);
    if (route) board->setAudioRoute(*route);
    if (messagingFolder) {
        const auto store = frondRadio::MessagingStore::Open(messagingFolder);
        const auto number = store ? store->Register(messagingMachine, {true, false}) : std::string{};
        if (number.empty() || !store->Acquire(number) || !board->setCellularMessaging(store, number)) {
            std::fprintf(stderr, "Messaging Centre is unavailable for this session\n");
            return 1;
        }
    }

    if (syncRoot) {
        frondSync::SyncOptions syncOptions;
        syncOptions.root = syncRoot;
        syncOptions.profile = "Default";
        auto& manager = frondSync::SyncManager::Get();
        manager.Configure(syncOptions);
        manager.SetListener([](const std::string& status) {
            std::fprintf(stderr, "ActiveSync %s\n", status.c_str());
        });
        if (!board->setActiveSync(syncPort, error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
    }
    for (unsigned channel = 0; channel < serialPorts.size(); ++channel) {
        if (serialPorts[channel].kind == HostSerial::Kind::off) continue;
        if (!board->setSerialLink(channel, serialPorts[channel], error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        std::printf("COM%u %s\n", channel + 1, board->serialEndpoint(channel).c_str());
    }
    if (irPort.kind != HostSerial::Kind::off) {
        if (!board->setInfraredLink(irPort, error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        std::printf("IrDA %s\n", board->infraredEndpoint().c_str());
    }
    std::fflush(stdout);

    WaveInput waveInput;
    if (inputAudio && !waveInput.open(inputAudio)) {
        std::fprintf(stderr, "%s: could not load audio WAV (%s)\n", inputAudio, SDL_GetError());
        return 1;
    }
    const auto inputSource = waveInput.source();
    WaveOutput waveOutput;

    const std::filesystem::path output(argv[2]);
    std::error_code ec;
    // Keep every run's logs, even if a later run fails.
    if (!std::filesystem::create_directory(output, ec)) {
        std::fprintf(stderr, "%s: %s\n", argv[2], ec ? ec.message().c_str() : "output directory already exists");
        return 1;
    }
    std::array<std::ofstream, 3> uart;
    for (unsigned i = 0; i < uart.size(); ++i) {
        uart[i].open(output / ("uart" + std::to_string(i) + ".log"), std::ios::binary);
        if (!uart[i]) return 1;
    }
    auto& machine = board->machine();
    if (inputAudio) machine.microphone = &inputSource;
    if (dumpAudio) {
        if (!waveOutput.open(output / "audio.wav")) {
            std::fprintf(stderr, "Could not open %s\n", (output / "audio.wav").c_str());
            return 1;
        }
        attachPcmOutput(machine, WaveOutput::push, &waveOutput);
    }
    machine.uartSink = [&](unsigned channel, uint8_t byte) { uart[channel].put(char(byte)); };
    if (history) machine.keepHistory(history);
    if (machineFolder || cardFolder) {
        const auto folder = cardFolder ? std::filesystem::path(cardFolder) :
            std::filesystem::path(machineFolder) / frondMachine::storageCardDirectory;
        std::error_code cardError;
        if (machineFolder) std::filesystem::create_directory(folder, cardError);
        if (cardError ||
            !board->setCardFolder(folder, error) ||
            (installCab && !stageCardInstall(folder, installCab, error))) {
            const auto message = cardError ? cardError.message() : error;
            std::fprintf(stderr, "%s: %s\n", folder.string().c_str(), message.c_str());
            return 1;
        }
        if (installCab) std::puts("CAB copied to Storage Card.");
    }

    std::array<Access, 256> trace{};
    uint64_t accesses = 0;
    unsigned logged = 0;
    machine.mmioTrace = [&](uint32_t pc, uint32_t address, unsigned size, bool write, uint32_t value) {
        if (traceMmio) trace[accesses++ % trace.size()] = {pc, address, value, size, write};
        if (address < 0x500f0000 || address >= 0x50100000) return;
        const unsigned device = address < 0x500f4000 ? 0 : address < 0x500f5000 ? 1 :
                                address < 0x500fffc0 ? 2 : address < 0x500fffd0 ? 3 :
                                address < 0x500ffff0 ? 4 : 5;
        if (logged & (1u << device)) return;
        logged |= 1u << device;
        std::printf("board MMIO %08x at pc %08x\n", address, pc);
    };
    std::printf("%s, %u MiB SDRAM, %ux%u, %s entry %08x\n",
                profile->id, ramMib, profile->width, profile->height, machine.fastEngine() ? "Fast" : "Exact", entry);
    const auto start = machine.retired() + machine.idleCycles();
    const auto spent = [&] { return machine.retired() + machine.idleCycles() - start; };
    S3c2442Stop stop = S3c2442Stop::running;
    bool passed = true;
    if (interactive) {
        passed = RunWindow(*board, *profile) == 0;
    } else if (checkpoints.empty()) {
        unsigned shots = 0;
        for (const auto& event : events) {
            const auto elapsed = spent();
            if (event.time > elapsed) {
                stop = machine.run(event.time - elapsed);
                if (stop != S3c2442Stop::budget) {
                    passed = false;
                    break;
                }
            }
            switch (event.action) {
                case Event::Action::screen:
                    passed = screenshot(*board, output / ("screen-" + std::to_string(++shots) + ".ppm"));
                    break;
                case Event::Action::pen:
                    board->setStylus(event.down, event.x, event.y);
                    break;
                case Event::Action::key:
                    passed = board->setScanCode(uint8_t(event.x), event.down);
                    if (!passed) std::fprintf(stderr, "Keyboard did not accept scan code %02x\n", event.x);
                    break;
                case Event::Action::power:
                    board->setPowerButton(event.down);
                    break;
                case Event::Action::battery:
                    board->setBattery(event.battery);
                    break;
                case Event::Action::speakerphone:
                    board->setAudioRoute(uint8_t(event.x));
                    break;
                case Event::Action::powerState:
                    printPowerState(*board);
                    break;
            }
            if (!passed) break;
        }
        if (passed) {
            const auto elapsed = spent();
            if (instructions >= elapsed) stop = machine.run(instructions - elapsed);
            passed = stop == S3c2442Stop::budget;
        }
    } else {
        for (const uint32_t checkpoint : checkpoints) {
            const auto elapsed = spent();
            if (elapsed >= instructions || !machine.setPcStops(&checkpoint, 1)) {
                passed = false;
                break;
            }
            stop = machine.run(instructions - elapsed);
            if (stop != S3c2442Stop::pcStop) {
                passed = false;
                break;
            }
            std::printf("checkpoint %08x at %" PRIu64 " instructions\n", checkpoint, machine.retired());
            machine.leavePcStop();
        }
    }
    std::printf("%s at pc %08x, %" PRIu64 " instructions, %" PRIu64 " ns, %" PRIu64 " watchdog resets\n",
                stop == S3c2442Stop::pcStop ? "checkpoint reached" : machine.stopText().c_str(),
                machine.pc(), machine.retired(), machine.nanoseconds(), machine.watchdogResets());
    std::printf("Dynarmic retired %" PRIu64 ", lean retired %" PRIu64 "\n", machine.jitRetired(), machine.leanRetired());
    std::printf("Delay skipped %" PRIu64 " instructions in %" PRIu64 " spans\n",
                machine.delaySkipRetired(), machine.delaySkips());
    machine.microphone = nullptr;
    machine.pcmSink = {};
    if (dumpAudio && !waveOutput.finish()) {
        std::fprintf(stderr, "Could not write %s\n", (output / "audio.wav").c_str());
        passed = false;
    }
    if (powerState) printPowerState(*board);
    if (screen) passed = screenshot(*board, output / "screen.ppm") && passed;
    if (saveState && passed) {
        std::vector<uint8_t> data;
        const auto path = output / "state.bin";
        if (!board->saveState(data, error)) {
            std::fprintf(stderr, "%s: %s\n", path.c_str(), error.c_str());
            passed = false;
        } else if (!frondSession::writeAtomicFrond(path, data.data(), data.size())) {
            std::fprintf(stderr, "%s: could not write state\n", path.c_str());
            passed = false;
        }
    }
    if (digest && passed) {
        auto* cpu = machine.cpu();
        std::vector<uint8_t> registers, blocks;
        StateWriter regs(registers), sfr(blocks);
        for (unsigned reg = 0; reg < 16; ++reg) {
            auto value = cpuGetRegisters(cpu)[reg];
            regs.Do32(value);
        }
        auto cpsr = cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR);
        auto spsr = cpuGetRegExternal(cpu, ARM_REG_NUM_SPSR);
        auto pid = cpuGetPid(cpu);
        regs.Do32(cpsr).Do32(spsr).Do32(pid);
        machine.intc.state(sfr);
        machine.pwm.state(sfr);
        machine.rtc.state(sfr);
        // Clean dirty Exact data into SDRAM after the final checkpoint.
        cpuArm920LeanReset(cpu);
        std::printf("digest: retired %" PRIu64 " cycles %" PRIu64 " idle %" PRIu64 "\n"
                    "digest: registers %s\ndigest: sdram %s\ndigest: sfr %s\n",
                    machine.retired(), machine.cycles(), machine.idleCycles(),
                    frondSync::Sha256Hex(registers.data(), registers.size()).c_str(),
                    frondSync::Sha256Hex(machine.sdram(), size_t(ramMib) << 20).c_str(),
                    frondSync::Sha256Hex(blocks.data(), blocks.size()).c_str());
    }
    if (traceMmio) {
        std::ofstream log(output / "mmio.log");
        if (!log) return 1;
        for (auto i = accesses > trace.size() ? accesses - trace.size() : 0; i < accesses; ++i) {
            const auto& item = trace[i % trace.size()];
            char line[100];
            std::snprintf(line, sizeof line, "%08x %c %08x/%u %08x\n",
                          item.pc, item.write ? 'W' : 'R', item.address, item.size, item.value);
            log << line;
        }
    }
    if (history) {
        std::ofstream log(output / "pcs.log");
        if (!log) return 1;
        for (const auto pc : machine.recentPcs()) log << std::hex << pc << '\n';
    }
    for (auto& stream : uart) {
        stream.close();
        if (!stream) passed = false;
    }
    return passed ? 0 : 1;
}
