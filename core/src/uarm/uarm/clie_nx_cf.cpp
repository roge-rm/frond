#include "clie_nx_cf.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <vector>

#include "SoC.h"
#include "cputil.h"
#include "mem.h"
#include "net/WifiRouter.h"
#include "pxa_GPIO.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint32_t controllerBase = 0x10000000, controllerSize = 0x48;
constexpr uint32_t ioBase = 0x20000000, attributeBase = 0x28000000, commonBase = 0x2c000000;
constexpr uint32_t windowSize = 0x04000000;
constexpr unsigned irqPin = 5;  // low while the controller has an enabled cause

enum Register : unsigned {
    status = 0x10 / 4, cause = 0x14 / 4, control = 0x24 / 4, power = 0x28 / 4,
    irqEnable = 0x2c / 4, fallingEdges = 0x30 / 4, clearCause = 0x38 / 4,
};
constexpr uint8_t readyBit = 1, cardDetectPins = 0xc0;
constexpr uint8_t outputs = 0x80, resetPin = 0x10, supply = 2;

constexpr uint64_t pollNs = 1'000'000;
constexpr uint32_t stateVersion = 0;
}

ClieNxCf::ClieNxCf(ArmMem* mem, PxaGpio* gpio, SoC& soc, Reschedule reschedule)
    : mem(mem), gpio(gpio), soc(soc), reschedule(reschedule), trace(std::getenv("FROND_CF_TRACE") != nullptr) {
    if (!memRegionAdd(mem, controllerBase, controllerSize, ControllerAccess, this) ||
        !memRegionAdd(mem, ioBase, windowSize, WindowAccess, this) ||
        !memRegionAdd(mem, attributeBase, 2 * windowSize, WindowAccess, this))
        ERR("cannot map the NX CF slot");
    wifi.setTxSink([this](const HheWifiCf::Frame& frame) {
        if (this->soc.networkSimulation.Frozen()) return;
        if (hostDropPending) DropHost();
        if (!router) { router = std::make_unique<frondNet::WifiRouter>(); router->Wireless(); }
        router->Input(frame.data(), frame.size(), this->soc.GetTime());
        pollAt = this->soc.GetTime();
        ++sent;
        if (trace) std::fprintf(stderr, "CF Wi-Fi TX %zu bytes type %02x%02x\n", frame.size(), frame[12], frame[13]);
        Wake();
    });
    UpdateLines();
}

ClieNxCf::~ClieNxCf() {
    if (!memRegionRemove(mem, controllerBase, controllerSize, this) || !memRegionRemove(mem, ioBase, windowSize, this) ||
        !memRegionRemove(mem, attributeBase, 2 * windowSize, this))
        ERR("cannot unmap the NX CF slot");
}

CfAta::Bus ClieNxCf::StorageBus() {
    return {uint32_t(sdCardStore(1).sectorCount()), !writeProtected, true, this,
            [](void* context, uint32_t sector, uint8_t* data) {
                return static_cast<ClieNxCf*>(context)->StorageInserted() && sdCardStore1Read(sector, data);
            },
            [](void* context, uint32_t sector, const uint8_t* data) {
                return static_cast<ClieNxCf*>(context)->StorageInserted() && sdCardStore1Write(sector, data);
            },
            [](void* context) {
                return static_cast<ClieNxCf*>(context)->StorageInserted() && sdCardStore(1).commit();
            },
            nullptr};
}

ClieNxCf::CardId ClieNxCf::StoreId() {
    CardId id{};
    const std::string_view text(sdCardStore(1).getId());
    std::copy_n(text.begin(), std::min(text.size(), id.size()), id.begin());
    return id;
}

bool ClieNxCf::AttachStorage() {
    const auto& store = sdCardStore(1);
    const auto sectors = store.sectorCount();
    if (!sectors || sectors > CfAta::maxSectors || !storage.attach(StorageBus())) return false;
    cardId = StoreId();
    cardEpoch = store.epoch();
    return true;
}

bool ClieNxCf::InsertStorage(bool locked) {
    // The image behind the card can change while its card is still in.
    if (card == Card::storage && !StorageInserted()) EjectStorage();
    if (card != Card::none) return false;
    writeProtected = locked;
    if (!AttachStorage()) return false;
    SetCard(Card::storage);
    return true;
}

bool ClieNxCf::StorageInserted() const { return card == Card::storage && cardEpoch == sdCardStore(1).epoch(); }

void ClieNxCf::EjectStorage() {
    if (card == Card::storage) SetCard(Card::none);
}

void ClieNxCf::SetWriteProtect(bool locked) {
    writeProtected = locked;
    storage.setWritable(!locked);
}

bool ClieNxCf::InsertWifi() {
    if (card == Card::none) SetCard(Card::wifi);
    return card == Card::wifi;
}

void ClieNxCf::EjectWifi() {
    if (card != Card::wifi) return;
    SetCard(Card::none);
    DropHost();
}

std::string ClieNxCf::WifiState() const {
    if (card != Card::wifi) return "off";
    return std::string("wifi ") + (wifi.linkUp() ? "associated" : Powered() ? "on" : "unpowered") +
           " tx=" + std::to_string(sent) + " rx=" + std::to_string(received);
}

void ClieNxCf::Reset() {
    regs = {};
    ResetCard();
    wifi.setPowered(false);
    DropHost();
    readyLine = false;
    UpdateLines();
}

bool ClieNxCf::Powered() const { return card != Card::none && (regs[power] & supply); }

bool ClieNxCf::WindowsOpen() const { return Powered() && (regs[control] & (outputs | resetPin)) == outputs; }

// RDY in memory mode, IREQ# in I/O mode.
bool ClieNxCf::Ready() const {
    if (!WindowsOpen()) return false;
    return card == Card::wifi ? !wifi.irq() : !storage.resetAsserted() && !storage.irq();
}

void ClieNxCf::DetectChanged(bool inserted) {
    const unsigned edges = regs[fallingEdges];
    regs[cause] |= cardDetectPins & (inserted ? edges : ~edges);
}

void ClieNxCf::SetCard(Card next) {
    if (card == next) return;
    if (next == Card::none) storage.eject();
    card = next;
    wifi.setPowered(false);
    if (next == Card::wifi) sent = received = 0;
    ResetCard();
    DetectChanged(next != Card::none);
    if (card == Card::wifi) {
        wifi.setPowered(Powered());
        wifi.setNetworkAvailable(true);
        wifiTime = soc.GetTime();
    }
    UpdateLines();
}

void ClieNxCf::ResetCard() {
    storage.reset();
    wifi.reset();
}

void ClieNxCf::Wake() { reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0); }

void ClieNxCf::UpdateLines() {
    const bool ready = Ready();
    if (ready != readyLine) {
        const bool fallingEdge = regs[fallingEdges] & readyBit;
        if (ready != fallingEdge && WindowsOpen()) regs[cause] |= readyBit;
        readyLine = ready;
    }
    pxaGpioSetState(gpio, irqPin, !(regs[cause] & regs[irqEnable]));
}

void ClieNxCf::Write(unsigned index, uint8_t value) {
    if (index == clearCause) {
        regs[cause] &= ~value;
    } else if (index != status && index != cause) {
        const bool wasPowered = Powered();
        const uint8_t before = regs[index];
        regs[index] = value;
        if (Powered() != wasPowered || (index == control && (value & ~before & resetPin))) {
            ResetCard();
            if (card == Card::wifi) {
                wifi.setPowered(Powered());
                wifi.setNetworkAvailable(true);
                wifiTime = soc.GetTime();
                if (!Powered()) DropHost();
            }
        }
    }
    UpdateLines();
}

bool ClieNxCf::ControllerAccess(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& self = *static_cast<ClieNxCf*>(context);
    const uint32_t offset = address - controllerBase;
    if (offset >= controllerSize || (offset & 3)) return false;
    auto* byte = static_cast<uint8_t*>(data);
    if (write) {
        self.Write(offset / 4, *byte);
    } else {
        std::memset(data, 0, size);
        *byte = offset / 4 != status        ? self.regs[offset / 4]
                : self.card == Card::none ? cardDetectPins
                                          : uint8_t(self.Ready() ? readyBit : 0);
    }
    if (self.trace) std::fprintf(stderr, "CF reg %c %02x %02x\n", write ? 'W' : 'R', unsigned(offset), unsigned(*byte));
    return true;
}

bool ClieNxCf::WindowAccess(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& self = *static_cast<ClieNxCf*>(context);
    if (size != 1 && size != 2 && size != 4) return false;
    auto* bytes = static_cast<uint8_t*>(data);
    if (!write) std::memset(bytes, 0xff, size);
    const uint32_t offset = address & (windowSize - 1);
    if (self.WindowsOpen() && self.card == Card::storage) {
        if (address < attributeBase) {
            if (!self.storage.resetAsserted()) self.storage.io(offset, size, write, bytes);
        } else if (address < commonBase) {
            self.storage.attribute(offset, size, write, bytes, true);
        } else if (!self.storage.resetAsserted()) {
            self.storage.common(offset, size, write, bytes);
        }
        self.UpdateLines();
    } else if (self.WindowsOpen() && self.card == Card::wifi && address < commonBase) {
        uint32_t value = 0xffffffff;
        if (write) std::memcpy(&value, bytes, size);
        self.Advance(self.soc.GetTime());
        const auto before = self.NextEvent();
        // The card decodes ten attribute lines, and six I/O lines.
        const bool known = address >= attributeBase ? self.wifi.attribute(address & 0x3ff, size, write, value)
                                                    : self.wifi.access(address & 0x3f, size, write, value);
        if (!known) value = 0xffffffff;
        if (!write) std::memcpy(bytes, &value, size);
        self.UpdateLines();
        if (self.NextEvent() < before) self.Wake();
    }
    if (self.trace) {
        uint32_t value = 0;
        std::memcpy(&value, bytes, size);
        std::fprintf(stderr, "CF %c%u %08x %08x\n", write ? 'W' : 'R', unsigned(size), address, value);
    }
    return true;
}

void ClieNxCf::Advance(uint64_t now) {
    if (now > wifiTime) wifi.advance(now - wifiTime);
    wifiTime = now;
}

void ClieNxCf::Service(uint64_t now) {
    if (card != Card::wifi) return;
    Advance(now);
    if (now >= pollAt && router && !hostDropPending && !soc.networkSimulation.Frozen()) {
        pollAt = now + pollNs;
        router->Poll(now);
        std::vector<uint8_t> frame;
        for (unsigned i = 0; i < 16 && router->Receive(frame); ++i) {
            const bool taken = wifi.receive(frame);
            received += taken;
            if (trace) std::fprintf(stderr, "CF Wi-Fi RX %zu bytes type %02x%02x%s\n", frame.size(), frame[12],
                                    frame[13], taken ? "" : " dropped");
        }
    }
    UpdateLines();
}

uint64_t ClieNxCf::NextEvent() const {
    if (card != Card::wifi) return UINT64_MAX;
    const uint64_t idle = wifi.idleAdvanceLimitNs();
    const uint64_t poll = router && !hostDropPending && !soc.networkSimulation.Frozen() ? pollAt : UINT64_MAX;
    return std::min(idle == UINT64_MAX ? UINT64_MAX : wifiTime + idle, poll);
}

void ClieNxCf::SyncNetworkMode() {
    if (hostDropPending && !soc.networkSimulation.Frozen()) DropHost();
}

void ClieNxCf::DropHost() {
    if (soc.networkSimulation.Frozen()) {
        hostDropPending = bool(router);
        return;
    }
    router.reset();
    pollAt = UINT64_MAX;
    hostDropPending = false;
}

std::function<void()> ClieNxCf::CaptureHostState() {
    return [this, pending = hostDropPending] { hostDropPending = pending; };
}

template <typename S>
void ClieNxCf::Save(S& state) {
    auto* chunk = state.GetChunk(ChunkType::clieNxCf, stateVersion);
    if (!chunk) return;
    SaveChunkHelper helper(*chunk);
    auto kind = uint8_t(card);
    helper.Do8(kind).DoBuffer(regs.data(), regs.size()).DoBool(readyLine);
    if (card == Card::storage) {
        helper.DoBuffer(cardId.data(), cardId.size());
        storage.saveLoadSectors(helper);
        storage.saveLoadCard(helper);
    } else if (card == Card::wifi) {
        auto bytes = wifi.save();
        uint32_t size = bytes.size();
        helper.Do64(wifiTime).Do32(size).DoBuffer(bytes.data(), size);
    }
}

template <typename L>
bool ClieNxCf::Load(L& loader) {
    auto* chunk = loader.GetChunkOrFail(ChunkType::clieNxCf, stateVersion, "CF slot");
    if (!chunk) return false;
    LoadChunkHelper helper(*chunk);
    const bool storageHere = StorageInserted();
    uint8_t kind = 0;
    helper.Do8(kind).DoBuffer(regs.data(), regs.size()).DoBool(readyLine);
    if (kind > uint8_t(Card::wifi)) return false;

    if (Card(kind) == Card::storage) {
        CardId savedId{};
        SonyCfStorage saved;
        helper.DoBuffer(savedId.data(), savedId.size());
        saved.saveLoadSectors(helper);
        saved.saveLoadCard(helper);
        if (chunk->HasError() || !saved.validState()) return false;
        storage.eject();
        card = Card::storage;
        const bool sameCard = savedId == StoreId();
        const bool attached = (storageHere || sameCard) && AttachStorage();
        if (attached && sameCard && saved.sectorsInState() == uint32_t(sdCardStore(1).sectorCount())) {
            storage.restoreCard(saved);
        } else {
            if (attached && !swapOnLoad) return false;
            // The card was changed or taken out while the machine was closed.
            card = attached ? Card::storage : Card::none;
            DetectChanged(false);
            if (attached) DetectChanged(true);
        }
    } else {
        const bool added = Card(kind) == Card::none && storageHere && swapOnLoad;
        if (!added) storage.eject();
        else storage.reset();
        card = added ? Card::storage : Card(kind);
        if (added) DetectChanged(true);
        if (card == Card::wifi) {
            uint32_t size = 0;
            helper.Do64(wifiTime).Do32(size);
            if (chunk->HasError() || size > HheWifiCf::maxSnapshotBytes) return false;
            std::vector<uint8_t> bytes(size);
            helper.DoBuffer(bytes.data(), size);
            if (chunk->HasError() || !wifi.load(bytes.data(), size)) return false;
        }
    }
    if (card != Card::wifi) wifi.setPowered(false);
    if (chunk->HasError()) return false;
    UpdateLines();
    return true;
}

template void ClieNxCf::Save(Savestate<ChunkType>&);
template void ClieNxCf::Save(SavestateProbe<ChunkType>&);
template bool ClieNxCf::Load(SavestateLoader<ChunkType>&);
