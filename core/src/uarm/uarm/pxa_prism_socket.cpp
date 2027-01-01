#include "pxa_prism_socket.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "SoC.h"
#include "mem.h"
#include "net/WifiRouter.h"
#include "pxa_GPIO.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint32_t ioBase = 0x20000000, attributeBase = 0x28000000, commonBase = 0x2c000000;
constexpr uint32_t windowSize = 0x04000000;
constexpr uint8_t powerLevels = 3, busOffLevel = 4, resetLevel = 8;
constexpr uint64_t pollNs = 1'000'000;
constexpr uint32_t stateVersion = 0;
}

PxaPrismSocket::PxaPrismSocket(const Pins& pins, HhePrismCf::Board board)
    : pins(pins), card(board), trace(std::getenv("FROND_WIFI_TRACE") != nullptr) {
    card.setTxSink([this](const HheWifiCf::Frame& frame) {
        if (!Wireless() || soc->networkSimulation.Frozen()) return;
        if (hostDropPending) DropHost();
        if (!router) { router = std::make_unique<frondNet::WifiRouter>(); router->Wireless(); }
        router->Input(frame.data(), frame.size(), soc->GetTime());
        pollAt = soc->GetTime();
        if (trace) std::fprintf(stderr, "Prism TX %zu bytes ethertype=%02x%02x\n", frame.size(), frame[12], frame[13]);
        Wake();
    });
}

PxaPrismSocket::~PxaPrismSocket() = default;

bool PxaPrismSocket::Attach(ArmMem* mem, PxaGpio* pxaGpio, SoC& machine, Reschedule schedule) {
    gpio = pxaGpio;
    soc = &machine;
    reschedule = schedule;
    for (unsigned pin : {pins.power[0], pins.power[1], pins.busEnable, pins.reset})
        pxaGpioSetNotif(gpio, pin, PinChanged, this);
    pxaGpioSetState(gpio, pins.irq, true);
    return memRegionAdd(mem, ioBase, windowSize, Access, this) &&
           memRegionAdd(mem, attributeBase, 2 * windowSize, Access, this);
}

bool PxaPrismSocket::Wireless() const { return soc->networkSimulation.GetMode() == NetworkSimulation::wireless; }

void PxaPrismSocket::Wake() { reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0); }

// GPIO notifications run inside a GPIO register write, so the interrupt pin waits for the device task.
void PxaPrismSocket::PinChanged(void* context, uint32_t pin, bool, bool level) {
    auto& self = *static_cast<PxaPrismSocket*>(context);
    const uint8_t inputs[] = {self.pins.power[0], self.pins.power[1], self.pins.busEnable, self.pins.reset};
    const uint8_t before = self.levels;
    for (unsigned i = 0; i < std::size(inputs); ++i)
        if (inputs[i] == pin) self.levels = (self.levels & ~(1u << i)) | (level ? 1u << i : 0);
    if (self.levels == before) return;
    if (self.trace) std::fprintf(stderr, "Prism GPIO%u=%u\n", unsigned(pin), unsigned(level));

    const bool powered = (self.levels & powerLevels) == powerLevels;
    self.card.setPowered(powered);
    if (powered && (self.levels & ~before & resetLevel)) self.card.reset();
    if (powered) {
        self.cardTime = self.soc->GetTime();
        self.card.setNetworkAvailable(self.Wireless());
    } else {
        self.DropHost();
    }
    self.irqDirty = true;
    self.Wake();
}

void PxaPrismSocket::UpdateIrq() { pxaGpioSetState(gpio, pins.irq, !card.irq()); }

void PxaPrismSocket::Advance(uint64_t now) {
    if (now > cardTime) card.advance(now - cardTime);
    cardTime = now;
}

void PxaPrismSocket::Service(uint64_t now) {
    irqDirty = false;
    Advance(now);
    if (now >= pollAt && Wireless() && router && !hostDropPending && !soc->networkSimulation.Frozen()) {
        pollAt = now + pollNs;
        router->Poll(now);
        std::vector<uint8_t> frame;
        for (unsigned i = 0; i < 16 && router->Receive(frame); ++i) {
            const bool taken = card.receive(frame);
            if (trace) std::fprintf(stderr, "Prism RX %zu bytes ethertype=%02x%02x%s\n", frame.size(),
                                    frame[12], frame[13], taken ? "" : " dropped");
        }
    }
    UpdateIrq();
}

uint64_t PxaPrismSocket::NextEvent() const {
    if (irqDirty) return 0;
    const uint64_t idle = card.idleAdvanceLimitNs();
    const uint64_t poll = router && !hostDropPending && !soc->networkSimulation.Frozen() ? pollAt : UINT64_MAX;
    return std::min(idle == UINT64_MAX ? UINT64_MAX : cardTime + idle, poll);
}

void PxaPrismSocket::SyncNetworkMode() {
    if (hostDropPending && !soc->networkSimulation.Frozen()) DropHost();
    const uint64_t before = NextEvent();
    const bool interrupting = card.irq();
    if (!Wireless() && router) DropHost();
    if (before == UINT64_MAX) cardTime = soc->GetTime();
    card.setNetworkAvailable(Wireless());
    if (card.irq() != interrupting) irqDirty = true;
    if (NextEvent() < before) Wake();
}

void PxaPrismSocket::DropHost() {
    if (soc->networkSimulation.Frozen()) {
        hostDropPending = bool(router);
        return;
    }
    router.reset();
    pollAt = UINT64_MAX;
    hostDropPending = false;
}

std::function<void()> PxaPrismSocket::CaptureHostState() {
    return [this, pending = hostDropPending] { hostDropPending = pending; };
}

bool PxaPrismSocket::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& self = *static_cast<PxaPrismSocket*>(context);
    if (size != 1 && size != 2 && size != 4) return false;
    uint32_t value = 0xffffffff;
    if (write) std::memcpy(&value, data, size);

    if (address < commonBase && !(self.levels & (busOffLevel | resetLevel))) {
        if (self.card.idleAdvanceLimitNs() == UINT64_MAX) self.cardTime = self.soc->GetTime();
        // The card decodes ten attribute lines, and six I/O lines once its COR selects I/O.
        const bool known = address >= attributeBase
            ? self.card.attribute(address & 0x3ff, size, write, value)
            : self.card.access(address & 0x3f, size, write, value);
        if (!known && !write) value = 0xffffffff;
        self.UpdateIrq();
        if (self.card.idleAdvanceLimitNs() != UINT64_MAX) self.Wake();
    }
    if (!write) std::memcpy(data, &value, size);
    return true;
}

template <typename S>
void PxaPrismSocket::Save(S& state) {
    auto* chunk = state.GetChunk(ChunkType::pxaPrismSocket, stateVersion);
    if (!chunk) return;
    SaveChunkHelper helper(*chunk);
    auto bytes = card.save();
    uint32_t size = bytes.size();
    helper.Do8(levels).Do64(cardTime).Do32(size).DoBuffer(bytes.data(), size);
}

template <typename S>
void PxaPrismSocket::Load(S& loader) {
    // The host connections stay for a checkpoint or a refused load. SocPXA::StateReplaced drops them for a new session.
    // Sessions from before the card had an empty socket.
    if (!loader.HasChunk(ChunkType::pxaPrismSocket)) {
        levels = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const uint8_t inputs[] = {pins.power[0], pins.power[1], pins.busEnable, pins.reset};
            if (pxaGpioGetState(gpio, inputs[i]) == PxaGpioStateHigh) levels |= 1u << i;
        }
        card.setPowered(false);
        card.setPowered((levels & powerLevels) == powerLevels);
        irqDirty = true;
        return;
    }
    auto* chunk = loader.GetChunkOrFail(ChunkType::pxaPrismSocket, stateVersion, "Prism socket");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    uint32_t size = 0;
    helper.Do8(levels).Do64(cardTime).Do32(size);
    std::vector<uint8_t> bytes(std::min<uint32_t>(size, HheWifiCf::maxSnapshotBytes));
    if (size != bytes.size() || levels > 15) {
        loader.NotifyError();
        return;
    }
    helper.DoBuffer(bytes.data(), size);
    if (chunk->HasError() || !card.load(bytes.data(), size)) loader.NotifyError();
    irqDirty = true;
}

template void PxaPrismSocket::Save(Savestate<ChunkType>&);
template void PxaPrismSocket::Save(SavestateProbe<ChunkType>&);
template void PxaPrismSocket::Load(SavestateLoader<ChunkType>&);
