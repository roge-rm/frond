#include "Be300Soc.h"
#include "../../common/device/DeviceLink.h"
#include "../../mips/be300_network.h"
#include "sdcard.h"
#include "DeviceControls.h"

#include "device_profile5.h"
#include "../../mips/be300_delay.h"
#include "../../mips/be300_state.h"
// Only the BE-300 app wrapper selects these defaults. Dispatch uses labels as values.
#if defined(__GNUC__) || defined(__clang__)
#define FROND_MIPS_DISPATCH 1
#define FROND_MIPS_DISPATCH_LOOP 1
#define FROND_MIPS_MAPS 1
#define FROND_MIPS_COMPACT 1
#define FROND_MIPS_MASK_ROM 1
#endif
#include "../../mips/mips_runner.h"

namespace {
class DockStream final : public frondDevice::SerialLink {
    std::shared_ptr<be300::DockLink> link;
    frondDevice::SerialSetup settings;

   public:
    explicit DockStream(std::shared_ptr<be300::DockLink> link) : link(std::move(link)) {
        settings.dtr = settings.rts = false;
    }
    ~DockStream() override { Close(); }
    void Wake() override { link->stop(false); }
    void Close() override { link->stop(true); }
    long Read(uint8_t* data, size_t n, int ms) override { return link->read(data, n, ms); }
    long Write(const uint8_t* data, size_t n, int ms) override { return link->write(data, n, ms); }
    bool Configure(const frondDevice::SerialSetup& setup) override {
        if (!setup.speed || setup.dataBits != 8 || setup.stopBits != 1 || setup.rtsCts ||
            setup.parity != frondDevice::SerialSetup::Parity::none) return false;
        settings = setup;
        return link->configure(settings.speed, settings.dtr, settings.rts);
    }
    bool SetDtr(bool on) override { settings.dtr = on; return Configure(settings); }
    bool SetRts(bool on) override { settings.rts = on; return Configure(settings); }
};
}

std::shared_ptr<frondDevice::SerialLink> Be300Soc::OpenDock(bool usb) {
    if (Board().dock && !Board().dock->isClosed()) return {};
    auto link = std::make_shared<be300::DockLink>();
    Board().plug(link, usb);
    return std::make_shared<DockStream>(link);
}

void Be300Soc::UnplugDock() {
    if (Board().dock) Board().plug(nullptr, false);
}

struct Be300Soc::Machine {
    std::unique_ptr<Be300Network> network;
    Be300Board board;
    MipsCpu cpu{board, MipsChip::VR4131};
    MipsRunner runner;
    Be300Delay delay;
    explicit Machine(bool fast) : runner(fast ? MipsRunner::Engine::Fast : MipsRunner::Engine::Exact) {
        cpu.pclockHz = board.units.hz;
#if defined(__GNUC__) || defined(__clang__)
        auto enabled = [](const char* name) {
            const char* value = std::getenv(name);
            return !value || !std::strcmp(value, "1");
        };
        if (!enabled("FROND_MIPS_DISPATCH")) return;
        runner.enableDispatch();
        if (fast && enabled("FROND_MIPS_FAST_TIMING")) {
            runner.enableFastTiming();
            board.batchSilent = true;
        }
        if (enabled("FROND_MIPS_MASK_ROM")) runner.maskRom = board.rom;
        if (enabled("FROND_MIPS_DISPATCH_NAND")) runner.quietRead = Be300Board::quietRead;
        const bool nandWrites = enabled("FROND_MIPS_DISPATCH_WRITE");
#ifdef FROND_MIPS_DISPATCH_LOOP
        if (nandWrites) runner.quietPair = Be300Board::quietNandPair;
#endif
        if (enabled("FROND_MIPS_DISPATCH_GRAPHICS")) {
            runner.quietMappedRead = Be300Board::quietMappedRead;
#ifdef FROND_MIPS_DISPATCH_LOOP
            runner.canQuietHalfword = Be300Board::canWriteGlyph;
#endif
            runner.quietWrite = nandWrites ? Be300Board::quietDispatchWrite : Be300Board::quietGraphicsWrite;
        } else if (nandWrites) runner.quietWrite = Be300Board::quietWrite;
#endif
    }
};

Be300Soc::Be300Soc(bool fast) : machine(new Machine(fast)), fast(fast) {
    ramSize = deviceProfile5(GetDeviceType())->minRam;
    displayConfiguration = deviceConfigurationDisplayConfigForDevice(GetDeviceType(), GetDisplayMode());
    SetBattery(battery);
}
Be300Soc::~Be300Soc() { UnplugDock(); CameraInput(nullptr); }

bool Be300Soc::CompactFlashInserted() const { return machine->board.cf.bus.sectors != 0; }
bool Be300Soc::AccessoryInserted() const { return machine->board.cf.link || machine->board.cf.camera.inserted; }

bool Be300Soc::InsertCompactFlash(bool protect) {
    auto& b = Board();
    auto& store = sdCardStore(1);
    const auto sectors = store.sectorCount();
    if (b.cf.occupied() || !store.initialized() || !*store.getId() || !sectors || sectors > CfAta::maxSectors) return false;
    b.cf.bus = {uint32_t(sectors), !protect, true, &store,
        [](void*, uint32_t n, uint8_t* data) { return sdCardStore(1).read(n,data); },
        [](void*, uint32_t n, const uint8_t* data) { return sdCardStore(1).write(n,data); },
        [](void*) { return bool(sdCardStore(1).snapshot()); }, nullptr};
    b.asic[0xa008] = 1;
    b.asic[0xa03c] = 2;
    b.interrupt(0,true);
    return true;
}

void Be300Soc::EjectCompactFlash() {
    if (CompactFlashInserted()) Board().ejectCf();
}

bool Be300Soc::CameraInput(const CameraSource* source) {
    auto& camera = Board().cf.camera;
    if (!camera.inserted) return false;
    if (!source) { camera.fence(true); camera.disarm(); }
    camera.source = source ? *source : CameraSource{};
    camera.fence(!source);
    return true;
}

bool Be300Soc::CardCommand(const std::string& command, const std::string& arg, std::string& result) {
    const bool modem = command == "cf-modem", ethernet = command == "cf-network";
    const bool camera = command == "cf-camera";
    const std::string in = ethernet ? "ne2000" : "in", out = ethernet ? "off" : "out";
    if ((!modem && !ethernet && !camera) || (!arg.empty() && arg != in && arg != out)) {
        result = "Invalid card command.";
        return false;
    }
    auto& b = Board();
    auto kind = modem ? Be300Communications::Modem : Be300Communications::Ethernet;
    const bool active = camera ? b.cf.camera.inserted : b.cf.link && b.cf.link->kind == kind;
    if (arg == in && active && machine->network && !machine->network->card.service)
        if (!machine->network->start(result)) return false;
    if (arg == in && !active) {
        if (b.cf.occupied()) {
            result = "Eject the current CF card first.";
            return false;
        }
        if (camera) b.insertCamera({});
        else {
            auto card = std::make_unique<Be300Network>(kind);
            if (!card->start(result)) return false;
            b.insertCommunications(card->card);
            machine->network = std::move(card);
        }
    } else if (arg == out && active) {
        if (camera) b.cf.camera.fence(true);
        if (!b.ejectCf()) return false;
        machine->network.reset();
    }
    result = arg.empty() ? (active ? in : out) : arg;
    return true;
}
Be300Board& Be300Soc::Board() { return machine->board; }
MipsCpu& Be300Soc::Cpu() { return machine->cpu; }
uint64_t Be300Soc::CoreHz() const { return machine->board.units.hz; }
DisplayMode Be300Soc::GetDisplayMode() { return deviceProfile5(GetDeviceType())->defaultDisplay; }
Buffer Be300Soc::GetRomData() { return {sizeof Board().rom, Board().rom}; }

std::unique_ptr<Be300Soc> Be300Soc::Create(const Bytes& rom, const Bytes& nand, bool fast) {
    std::unique_ptr<Be300Soc> soc(new Be300Soc(fast));
    auto& b = soc->Board();
    if (rom.size() != sizeof b.rom || be300Image::import(rom,nand,b.raw) != be300Image::Image::ce3)
        return {};
    std::copy(rom.begin(), rom.end(), b.rom);
    return soc;
}

std::unique_ptr<Be300Soc> Be300Soc::ForRestore(const Bytes& rom, bool fast) {
    if (!be300Image::validRom(rom)) return {};
    std::unique_ptr<Be300Soc> soc(new Be300Soc(fast));
    std::copy(rom.begin(), rom.end(), soc->Board().rom);
    return soc;
}

bool Be300Soc::SetBattery(const BatteryPower& value) {
    battery = value;
    Board().battery(value.Percent(), value.ExternalPower());
    return true;
}
void Be300Soc::Reset() {
    UnplugDock();
    SoC::Reset();
    Board().key(Be300Board::Power, false);
    releasePower = 0;
    Board().resetSwitch(Cpu());
    rtcFraction = 0;
    machine->delay = {};
}
void Be300Soc::HardReset() {
    Reset();
    Board().key(Be300Board::Power, true);
    releasePower = ns + 500000000;
}
void Be300Soc::ForwardClock(uint64_t seconds) {
    auto& u = Board().units;
    uint64_t ticks = seconds * 32768;
    if (PowerSleeping() && u.alarmTicks() && u.alarmTicks() <= ticks) {
        ticks -= u.alarmTicks();
        if (Board().wakeAlarm(Cpu())) ++wakes;
    }
    Board().forwardTicks(ticks);
}
bool Be300Soc::PowerSleeping() const { return machine->cpu.cp0.power == MipsCpu::Hibernate; }
void Be300Soc::OnWakeup() { if (Board().wakePower(Cpu())) ++wakes; }

uint64_t Be300Soc::Run(uint64_t limit, uint64_t) {
    auto& b = Board();
    auto& c = Cpu();
    if (b.dock && b.dock->isClosed()) UnplugDock();
    PumpInput();
    auto& r = machine->runner;
    uint64_t done = 0;
    const auto hz = CoreHz();
    r.batchPage = [](uint32_t page) {
        return page != (0x9fc00510u & ~1023u) && page != (0x80f027d4u & ~1023u);
    };
    r.clockBudget = [&] { return b.clockBudget(c, done < limit ? limit - done : 0); };
    r.canBatch = [&](uint32_t pc, unsigned count) {
        unsigned span = count + 8;
        return done + span < limit && 0x9fc00510u - pc > count*4 &&
               0x80f027d4u - pc > count*4 && b.quiet(c, span);
    };
    auto after = [&](uint32_t, MipsCpu::Fault, uint64_t cycles) {
        done += cycles;
        auto before = c.cost.cycles;
        b.advance(c, cycles);
        if (c.cost.cycles > before) done += c.cost.cycles - before;
        if (c.pc == 0x9fc00510 || c.pc == 0x80f027d4) {
            before = c.cost.cycles;
            if (limit > done) machine->delay.skip(b,c,std::min<uint64_t>((limit-done)/3, 65536));
            done += c.cost.cycles - before;
        }
        return done < limit && !PowerSleeping() && !c.trace && CoreHz() == hz;
    };
    while (done < limit && CoreHz() == hz) {
        if (PowerSleeping()) {
            // The ROM uses a short alarm to latch the clock divider at first boot.
            auto ticks = b.units.alarmTicks();
            const auto available = std::min<uint64_t>(limit - done, hz);
            auto wait = available * 32768 + rtcFraction;
            if (!ticks || ticks > wait / hz) {
                b.forwardTicks(wait / hz);
                rtcFraction = wait % hz;
                done += available;
                continue;
            }
            done += (ticks * hz - rtcFraction + 32767) / 32768;
            rtcFraction = 0;
            if (b.wakeAlarm(c)) ++wakes;
        } else if (c.cp0.power != MipsCpu::Running) {
            auto pc = c.pc;
            auto before = c.cost.cycles;
            if (c.cp0.power == MipsCpu::Standby) c.cost.cycles += 16;
            auto fault = c.stepSystem();
            after(pc, fault, c.cost.cycles - before);
        } else {
            r.run(c, 32768, after);
        }
    }
    r.clockBudget = {};
    r.canBatch = {};
    r.batchPage = {};
    fraction += done * 1000000000ull;
    ns += fraction / hz;
    fraction %= hz;
    if (releasePower && ns >= releasePower) {
        b.key(Be300Board::Power, false);
        releasePower = 0;
    }
    return done;
}

bool Be300Soc::Save() {
    saved.clear();
    StateWriter w(saved);
    w.Do64(ns).Do64(fraction).Do64(wakes).Do64(releasePower).Do64(rtcFraction);
    // Attach the saved controller only to the same external medium.
    uint32_t marker = 0xbe300001;
    uint8_t link = Board().cf.link ? uint8_t(Board().cf.link->kind) : 0;
    w.Do32(marker).Do8(link).DoString(CompactFlashInserted() ? sdCardStore(1).getId() : "", SD_CARD_ID_MAX_LEN);
    be300State(w,Board(),Cpu());
    return true;
}

bool Be300Soc::Load(size_t size, void* bytes) {
    if (!bytes || !size) return false;
    auto next = std::make_unique<Machine>(fast);
    const bool detachStorage = cfSwapOnLoad && !CompactFlashInserted();
    next->board.cf.bus = Board().cf.bus;

    uint64_t time{}, remainder{}, wakeCount{}, release{}, phase{};
    StateReader reader(static_cast<const uint8_t*>(bytes),size);
    reader.Do64(time).Do64(remainder).Do64(wakeCount).Do64(release).Do64(phase);
    uint32_t marker{};
    if (size < 44) return false;
    std::memcpy(&marker, static_cast<uint8_t*>(bytes)+40, sizeof marker);
    if (marker == 0xbe300001) {
        uint8_t link{};
        std::string identity;
        reader.Do32(marker).Do8(link).DoString(identity, SD_CARD_ID_MAX_LEN);
        if ((!detachStorage && identity != (CompactFlashInserted() ? sdCardStore(1).getId() : "")) ||
            link > Be300Communications::Modem) return false;
        if (link) {
            // Keep the restored guest card offline until an explicit host reconnect.
            next->network = std::make_unique<Be300Network>(Be300Communications::Kind(link));
            next->board.cf.link = &next->network->card;
        }
    } else if (CompactFlashInserted()) return false;
    be300State(reader,next->board,next->cpu,detachStorage);
    if (!reader.complete() || phase >= CoreHz() || remainder >= next->board.units.hz ||
        std::memcmp(Board().rom,next->board.rom,sizeof Board().rom)) return false;
    CameraInput(nullptr);
    UnplugDock();
    machine = std::move(next);
    UnplugDock();
    SyncAudio();
    redraw = true;
    // Host input ends at restore. Only the timed hard reset holds Power across a save.
    SoC::Reset();
    jammedKey = keyInvalid;
    releaseJammedKeyAt = 0;
    auto& board = Board();
    if (board.down) board.touch(0, 0, false);
    board.store(&board.asic[0xa044], 2, 0);
    board.key(Be300Board::Power, release > time);
    penUntil = 0;
    std::fill_n(keyUntil, std::size(keyUntil), 0);
    ns = time;
    fraction = remainder;
    wakes = wakeCount;
    rtcFraction = phase;
    releasePower = release;
    SetBattery(battery);
    return true;
}

bool Be300Soc::LcdEnabled() { return !PowerSleeping() && (Board().asic[0xc2c] & 1); }
void Be300Soc::SyncAudio() { Board().setAudioQueue(pcmEnabled && !pcmSuspended ? audioQueue : nullptr); }

void Be300Soc::SetKey(KeyId key, bool held) {
    using B = Be300Board;
    auto& b = Board();
    const int icon = int(key) - int(casioBe300IconKey(0));
    if (icon >= 0 && icon < casioBe300IconCount) {
        b.touch((2 * icon + 1) * 240 / 14, 352, held);
        return;
    }
    switch (key) {
        case keyIdHome: b.key(B::Menu, held); break;
        case keyIdSelect:
        case keyIdHard1: b.key(B::Ok, held); break;
        case keyIdBack: b.key(B::Escape, held); break;
        case keyIdLeft: b.key(B::Left, held); break;
        case keyIdRight: b.key(B::Right, held); break;
        case keyIdUp: b.key(B::Up, held); break;
        case keyIdDown: b.key(B::Down, held); break;
        case keyIdPower:
            b.key(B::Power, held);
            if (held && PowerSleeping()) OnWakeup();
            break;
        default: break;
    }
}

void Be300Soc::JamKey(KeyId key, uint32_t ms) {
    SetKey(jammedKey, false);
    jammedKey = key;
    releaseJammedKeyAt = ns + uint64_t(ms) * 1000000;
    SetKey(key, true);
}

void Be300Soc::PumpInput() {
    if (jammedKey != keyInvalid && ns >= releaseJammedKeyAt) {
        SetKey(jammedKey, false);
        jammedKey = keyInvalid;
    }
    while (keyEventQueue->GetSize()) {
        const auto event = keyEventQueue->Peek();
        const auto id = unsigned(event.key);
        if (id < std::size(keyUntil)) {
            if (!event.keyDown && ns < keyUntil[id]) break;
            keyUntil[id] = ns + (id >= keyIdKeyboard ? 150000000 : 50000000);
        }
        SetKey(event.key, event.keyDown);
        keyEventQueue->Pop();
    }
    // Hold short taps across at least two 45 ms scans.
    while (penEventQueue->GetSize()) {
        const auto event = penEventQueue->Peek();
        if (!event.penDown && ns < penUntil) break;
        if (event.penDown && !Board().down) penUntil = ns + 150000000;
        Board().touch(event.x, event.y, event.penDown);
        penEventQueue->Pop();
        if (!event.penDown) break;
    }
}

uint32_t* Be300Soc::GetPendingFrame(uint32_t& first, uint32_t& last) {
    auto& b = Board();
    if (redraw || ns >= nextFrame || panel != LcdEnabled()) {
        panel = LcdEnabled();
        nextFrame = ns + 16666667;
        // Reflective LCD remains visible with the backlight off.
        const int light = 75 + 36 * b.brightness();
        const int slope = 256 + 2 * std::clamp(int(b.contrast) - 0xc1, -64, 64);
        auto channel = [&](int v) {
            return unsigned(std::clamp(128 + (v - 128) * slope / 256, 0, 255) * light / 255);
        };
        for (unsigned y = 0; y < 320; ++y) {
            bool changed = redraw;
            for (unsigned x = 0; x < 240; ++x) {
                unsigned p = b.pixel(x, y);
                unsigned colour = panel ? 0xff000000u | channel((p >> 11) * 255 / 31) |
                    (channel((p >> 5 & 63) * 255 / 63) << 8) |
                    (channel((p & 31) * 255 / 31) << 16) : 0xff000000u;
                auto& out = pixels[240*y + x];
                changed |= out != colour;
                out = colour;
            }
            if (changed) {
                dirtyFirst = std::min(dirtyFirst, y);
                dirtyLast = std::max(dirtyLast, y);
            }
        }
        ClearFramebufferDirty();
        redraw = false;
    }
    if (dirtyFirst > dirtyLast) return nullptr;
    first = dirtyFirst;
    last = dirtyLast;
    return pixels;
}
