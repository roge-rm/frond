#include "h4350_wifi.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "machine_state_archive.h"
#include "mem.h"
#include "net/WifiRouter.h"
#include "pxa_GPIO.h"
#include "savestate/ChunkHelper.h"
#include "savestate/ChunkProbe.h"
#include "SoC.h"

namespace {
constexpr uint32_t ioBase = 0x20000000;
constexpr uint32_t attributeBase = 0x28000000;
constexpr uint32_t commonBase = 0x2c000000;
constexpr uint32_t windowSize = 0x04000000;
// pcmcia.dll tests this pin for READY and then arms its falling edge for IREQ.
constexpr unsigned h4350ReadyPin = 11, x51vIrqPin = 107;
constexpr uint32_t optionAddress = 0x200;
// The original EEPROM is unavailable. WinCE's CIS checksum is EE1D for this
// tuple set, which matches the ROM's Texas_Instruments-ACX100-EE1D driver key.
constexpr uint8_t cis[] = {
    0x01, 3, 0xdb, 1, 0xff,
    0x15, 28, 4, 1, 'T','e','x','a','s',' ','I','n','s','t','r','u','m','e','n','t','s',0,
                    'A','C','X','1','0','0',0,0xff,
    0x20, 4, 0x4c, 0x10, 0x53, 0x95,
    0x21, 2, 6, 0,
    0x1a, 5, 1, 1, uint8_t(optionAddress), uint8_t(optionAddress >> 8), 1,
    0x1b, 8, 0xc1, 0x41, 0x19, 1, 0xb5, 0x1e, 0x60, 0x20,
    0x14, 0,
    0xff,
};
constexpr uint32_t maxStateBytes = 1u << 20;
}

PcmciaAcxWifi::PcmciaAcxWifi(Board board) : board(board) {}

const char* PcmciaAcxWifi::Name() const { return board == Board::x51v ? "X51v" : "h4350"; }
PcmciaAcxWifi::~PcmciaAcxWifi() = default;

bool PcmciaAcxWifi::Attach(ArmMem* mem, PxaGpio* pins, SoC& machine, Reschedule schedule) {
    gpio = pins;
    soc = &machine;
    reschedule = schedule;
    chip.airSend = [this](const uint8_t* data, size_t size, unsigned channel, uint64_t now) {
        if (!apEnabled) return;
        const bool associated = ap.associated();
        ap.stationFrame(data, size, channel, now);
        if (chip.trace && associated != ap.associated())
            std::fprintf(stderr, "%s WLAN associated=%d\n", Name(), ap.associated());
    };
    chip.airTuned = [this](unsigned channel, uint64_t now) { if (apEnabled) ap.tuned(channel, now); };
    ap.toStation = [this](const uint8_t* data, size_t size, unsigned channel, uint64_t now) {
        return chip.airReceive(data, size, channel, now);
    };
    ap.ethernetOut = [this](const uint8_t* data, size_t size) {
        if (soc->networkSimulation.Frozen()) return;
        if (hostDropPending) DropHost();
        if (!router) router = std::make_unique<frondNet::WifiRouter>();
        router->Wireless();
        router->Input(data, size, soc->GetTime());
        pollAt = soc->GetTime();
    };
    if (const char* trace = std::getenv("FROND_ACX_TRACE"); trace && *trace != '0') {
        traceBus = *trace >= '2';
        chip.trace = [this](const auto& line) { std::fprintf(stderr, "%s ACX100 %s\n", Name(), line.c_str()); };
    }
    return memRegionAdd(mem, ioBase, windowSize, Access, this) &&
           memRegionAdd(mem, attributeBase, 2 * windowSize, Access, this);
}

void PcmciaAcxWifi::DropHost() {
    if (soc->networkSimulation.Frozen()) {
        hostDropPending = bool(router);
        return;
    }
    router.reset();
    pollAt = UINT64_MAX;
    hostDropPending = false;
}

std::function<void()> PcmciaAcxWifi::CaptureHostState() {
    return [this, pending = hostDropPending] { hostDropPending = pending; };
}

void PcmciaAcxWifi::SyncNetworkMode() {
    const bool enabled = soc->networkSimulation.GetMode() == NetworkSimulation::wireless;
    if (enabled != apEnabled) {
        apEnabled = enabled;
        ap.reset();
        DropHost();
    }
    // A checkpoint can reset the guest's card. Drop its router only if the
    // reset is still in effect when external I/O thaws.
    if (hostDropPending && !soc->networkSimulation.Frozen()) DropHost();
    if (NextEvent() <= soc->GetTime())
        reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
}

void PcmciaAcxWifi::ResetCard() {
    chip.reset();
    ap.reset();
    DropHost();
}

void PcmciaAcxWifi::Reset() {
    powered = resetHeld = false;
    option = 0;
    ResetCard();
    UpdatePins();
}

void PcmciaAcxWifi::SetLines(bool power, bool reset) {
    if (powered == power && resetHeld == reset) return;
    powered = power;
    resetHeld = reset;
    option = 0;
    ResetCard();
    UpdatePins();
    if (chip.trace) std::fprintf(stderr, "%s WLAN power=%d reset=%d\n", Name(), power, reset);
}

void PcmciaAcxWifi::UpdatePins() {
    const auto pin = board == Board::x51v ? x51vIrqPin : h4350ReadyPin;
    pxaGpioSetState(gpio, pin, Live() && !chip.irq());
}

void PcmciaAcxWifi::Service(uint64_t now) {
    if (!Live()) return;
    chip.advance(now);
    if (apEnabled && router && now >= pollAt && !hostDropPending &&
        !soc->networkSimulation.Frozen()) {
        pollAt = now + 1000000;
        router->Poll(now);
        std::vector<uint8_t> frame;
        for (unsigned i = 0; i < 64 && router->Receive(frame); ++i)
            ap.ethernetIn(frame.data(), frame.size(), now);
    }
    if (apEnabled) ap.advance(now, chip.listening() == WifiAccessPoint::channelNumber());
    UpdatePins();
}

uint64_t PcmciaAcxWifi::NextEvent() const {
    if (!Live()) return UINT64_MAX;
    if (!apEnabled) return chip.nextEvent();
    const uint64_t poll = soc->networkSimulation.Frozen() || hostDropPending ? UINT64_MAX : pollAt;
    return std::min({poll, chip.nextEvent(), ap.nextEvent(chip.listening() == WifiAccessPoint::channelNumber())});
}

bool PcmciaAcxWifi::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& self = *static_cast<PcmciaAcxWifi*>(context);
    if (size != 1 && size != 2 && size != 4) return false;
    const uint32_t offset = address & (windowSize - 1);
    const uint64_t now = self.soc->GetTime();
    uint32_t value = 0xffffffff;
    if (write) std::memcpy(&value, data, size);

    if (address >= attributeBase && address < commonBase) {
        if (!write) {
            for (unsigned i = 0; i < size; ++i) {
                const unsigned lane = offset + i;
                if ((lane & 1) || !self.Live()) continue;
                if (lane / 2 < sizeof cis)
                    value = (value & ~(0xffu << (i * 8))) | uint32_t(cis[lane / 2]) << (i * 8);
                else if (lane == optionAddress)
                    value = (value & ~(0xffu << (i * 8))) | uint32_t(self.option) << (i * 8);
            }
        } else if (self.powered && !self.resetHeld && offset == optionAddress) {
            if ((self.option ^ value) & 0x80) self.ResetCard();
            self.option = uint8_t(value);
            self.UpdatePins();
        }
    } else if (self.Live() && offset < 0x1000) {
        const uint64_t previous = self.NextEvent();
        if (write) self.chip.write(offset, size, value, now);
        else value = self.chip.read(offset, size, now);
        self.Service(now);
        if (self.NextEvent() < previous)
            self.reschedule.rescheduleCb(self.reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
    }

    if (!write) std::memcpy(data, &value, size);
    if (self.traceBus && (offset & ~3u) != 0x18)
        std::fprintf(stderr, "%s WLAN %c%u %08x %08x\n", self.Name(), write ? 'W' : 'R', unsigned(size), address, value);
    return true;
}

template <typename H> void PcmciaAcxWifi::Save(H& helper) {
    std::vector<uint8_t> bytes;
    if (powered) {
        StateWriter archive(bytes);
        archive.Do8(option);
        chip.state(archive);
        ap.state(archive);
    }
    helper.Do32(bytes.size());
    if (!bytes.empty()) helper.DoBuffer(bytes.data(), bytes.size());
}

template <typename H> bool PcmciaAcxWifi::Load(H& helper, bool present, bool power, bool reset) {
    powered = power;
    resetHeld = reset;
    option = 0;
    chip.reset();
    ap.reset();
    if (present) {
        uint32_t size{};
        helper.Do32(size);
        if (size > maxStateBytes || bool(size) != powered) return false;
        if (size) {
            std::vector<uint8_t> bytes(size);
            helper.DoBuffer(bytes.data(), size);
            StateReader archive(bytes.data(), size);
            archive.Do8(option);
            chip.state(archive);
            ap.state(archive);
            if (!archive.complete()) return false;
        }
    }
    apEnabled = soc->networkSimulation.GetMode() == NetworkSimulation::wireless;
    if (!apEnabled) ap.reset();
    UpdatePins();
    return true;
}

template void PcmciaAcxWifi::Save(SaveChunkHelper<Chunk>&);
template void PcmciaAcxWifi::Save(SaveChunkHelper<ChunkProbe>&);
template bool PcmciaAcxWifi::Load(LoadChunkHelper<Chunk>&, bool, bool, bool);
