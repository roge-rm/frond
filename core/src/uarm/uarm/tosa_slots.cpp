#include "tosa_slots.h"

#include <algorithm>
#include <cstring>

#include "mem.h"
#include "pxa_GPIO.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint32_t scoopBase[] = {0x08800000, 0x14800040};
constexpr uint32_t socketBase[] = {0x20000000, 0x30000000};
constexpr uint32_t scoopSize = 0x2c;
constexpr uint32_t socketSize = 0x10000000, spaceSize = 0x04000000;
constexpr unsigned readyPin[] = {21, 36};
constexpr unsigned cfDetect = 13, sdDetect = 9;
constexpr unsigned mainSlot = 0, jacketSlot = 1;

enum ScoopRegister { mcr, cdr, csr, cpr, ccr, irm, imr, isr, gpcr, gpwr, gprr };
constexpr uint16_t cardVoltage = 0x03, powerOutput = 0x80, powerGood = 0x8040;
constexpr uint16_t resetCard = 0x80, ioCard = 0x10;
constexpr uint16_t statusReady = 0x02, statusEmpty = 0x04, statusBatteryGood = 0x30;
constexpr uint16_t statusNoXVoltage = 0x80;
constexpr uint16_t sdPower = 0x20, sdLock = 0x10;
constexpr bool accessSize(uint_fast8_t size) { return size == 1 || size == 2 || size == 4; }
}

TosaSlots::TosaSlots(SdCardStore& main, SdCardStore& jacket)
    : sockets{{{this, &main, mainSlot}, {this, &jacket, jacketSlot}}} {}

TosaSlots::~TosaSlots() {
    if (!memory) return;
    for (auto& socket : sockets) {
        memRegionRemove(memory, scoopBase[socket.index], scoopSize, &socket);
        memRegionRemove(memory, socketBase[socket.index], socketSize, &socket);
    }
}

bool TosaSlots::Attach(ArmMem* mem, PxaGpio* pins) {
    if (memory) return false;
    memory = mem;
    gpio = pins;
    for (auto& socket : sockets) {
        if (!memRegionAdd(mem, scoopBase[socket.index], scoopSize, ScoopAccess, &socket) ||
            !memRegionAdd(mem, socketBase[socket.index], socketSize, SocketAccess, &socket)) return false;
    }
    Reset();
    return true;
}

void TosaSlots::Reset() {
    const bool sdWasPowered = SdPowered();
    for (auto& socket : sockets) {
        socket.scoop = {};
        socket.scoop[mcr] = 0x0100;
        socket.ResetCard();
    }
    UpdateDetect();
    SdPowerChanged(sdWasPowered);
}

bool TosaSlots::Socket::Inserted() const {
    return sectors && store->epoch() == epoch;
}

bool TosaSlots::Socket::Present() const {
    return Inserted() && (index == mainSlot || owner->jacketAttached);
}

bool TosaSlots::Socket::Powered() const { return Present() && (scoop[cpr] & cardVoltage); }

bool TosaSlots::Socket::Ready() const {
    return Powered() && !(scoop[ccr] & resetCard) && !config.ResetAsserted();
}

void TosaSlots::Socket::UpdateReadyPin() {
    if (!owner->gpio) return;
    const bool io = (scoop[mcr] & ioCard) || config.IoMode();
    pxaGpioSetState(owner->gpio, readyPin[index], io ? !Ready() || !ata.Irq() : Ready());
}

void TosaSlots::Socket::ResetAta() {
    ata = {};
    UpdateReadyPin();
}

void TosaSlots::Socket::ResetCard() {
    config = {};
    ResetAta();
}

CfAta::Bus TosaSlots::Socket::Bus() {
    return {sectors, writable, true, this,
            [](void* ctx, uint32_t lba, uint8_t* bytes) {
                return static_cast<Socket*>(ctx)->store->read(lba, bytes);
            },
            [](void* ctx, uint32_t lba, const uint8_t* bytes) {
                return static_cast<Socket*>(ctx)->store->write(lba, bytes);
            },
            [](void* ctx) {
                auto& socket = *static_cast<Socket*>(ctx);
                return !socket.writable || bool(socket.store->snapshot());
            },
            [](void* ctx) { static_cast<Socket*>(ctx)->UpdateReadyPin(); }};
}

void TosaSlots::UpdateDetect() {
    if (!gpio) return;
    // Only the main socket drives CF_CD. The jacket reports presence in its SCOOP.
    pxaGpioSetState(gpio, cfDetect, !sockets[mainSlot].Present());
    pxaGpioSetState(gpio, sdDetect, !sdInserted);
}

void TosaSlots::SetJacket(bool attached) {
    if (jacketAttached == attached) return;
    jacketAttached = attached;
    auto& socket = sockets[jacketSlot];
    socket.scoop[cpr] &= ~cardVoltage;
    socket.scoop[ccr] = 0;
    socket.ResetCard();
    UpdateDetect();
}

bool TosaSlots::Insert(unsigned slot, bool writeProtected) {
    if (slot >= sockets.size() || (slot == jacketSlot && !jacketAttached)) return false;
    auto& socket = sockets[slot];
    const auto count = socket.store->sectorCount();
    const auto* id = socket.store->getId();
    if (socket.Inserted() || !count || count > CfAta::maxSectors || !*id) return false;
    socket.id = {};
    std::copy_n(id, std::strlen(id), socket.id.begin());
    socket.sectors = count;
    socket.epoch = socket.store->epoch();
    socket.writable = !writeProtected;
    socket.ResetCard();
    UpdateDetect();
    return true;
}

void TosaSlots::Eject(unsigned slot) {
    if (slot >= sockets.size()) return;
    auto& socket = sockets[slot];
    socket.sectors = 0;
    socket.id = {};
    socket.writable = false;
    socket.scoop[cpr] &= ~cardVoltage;
    socket.ResetCard();
    UpdateDetect();
}

bool TosaSlots::Inserted(unsigned slot) const {
    return slot < sockets.size() && sockets[slot].Inserted();
}

void TosaSlots::SetWriteProtect(unsigned slot, bool locked) {
    if (!Inserted(slot)) return;
    auto& socket = sockets[slot];
    socket.writable = !locked;
    if (locked) socket.ata.AbortWrite(socket.Bus());
}

void TosaSlots::SetSd(bool inserted, bool writeProtected) {
    sdInserted = inserted;
    sdWriteProtected = writeProtected;
    UpdateDetect();
}

bool TosaSlots::SdPowered() const {
    return sockets[mainSlot].scoop[gpwr] & sdPower;
}

void TosaSlots::ObserveSdPower(void (*callback)(void*), void* context) {
    sdPowerCallback = callback;
    sdPowerContext = context;
}

uint16_t TosaSlots::GpioOutputs(unsigned slot) const {
    if (slot >= sockets.size()) return 0;
    const auto& scoop = sockets[slot].scoop;
    return scoop[gpcr] & scoop[gpwr];
}

void TosaSlots::ObserveOutputs(void (*callback)(void*, unsigned), void* context) {
    outputsCallback = callback;
    outputsContext = context;
}

void TosaSlots::SdPowerChanged(bool previous) {
    if (sdPowerCallback && previous != SdPowered()) sdPowerCallback(sdPowerContext);
}

bool TosaSlots::ScoopAccess(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& socket = *static_cast<Socket*>(context);
    auto& owner = *socket.owner;
    const uint32_t offset = address - scoopBase[socket.index];
    const unsigned lane = offset & 3, reg = offset / 4;
    if (!accessSize(size) || lane + size > 4) return false;
    auto* bytes = static_cast<uint8_t*>(data);
    uint16_t value = socket.scoop[reg];
    if (write) {
        if (reg == csr || reg == gprr) return true;
        const bool wasPowered = socket.Powered(), sdWasPowered = owner.SdPowered();
        for (unsigned i = 0; i < size && lane + i < 2; ++i) {
            const unsigned shift = (lane + i) * 8;
            value = (value & ~(0xffu << shift)) | (uint16_t(bytes[i]) << shift);
        }
        socket.scoop[reg] = reg == cpr ? value & ~powerGood : value;
        if (wasPowered != socket.Powered() || (reg == ccr && (value & resetCard)))
            socket.ResetCard();
        else
            socket.UpdateReadyPin();
        if ((reg == gpcr || reg == gpwr) && owner.outputsCallback)
            owner.outputsCallback(owner.outputsContext, socket.index);
        owner.SdPowerChanged(sdWasPowered);
        return true;
    }
    if (reg == csr) {
        value = socket.Present() ? statusBatteryGood | statusNoXVoltage : statusEmpty;
        if (socket.Ready()) value |= statusReady;
    } else if (reg == cpr && (value & powerOutput) && (value & cardVoltage)) {
        value |= powerGood;
    } else if (reg == gprr) {
        value = owner.GpioOutputs(socket.index);
        if (socket.index == mainSlot && owner.sdInserted && owner.sdWriteProtected) value |= sdLock;
    }
    for (unsigned i = 0; i < size; ++i) bytes[i] = uint32_t(value) >> ((lane + i) * 8);
    return true;
}

bool TosaSlots::SocketAccess(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& socket = *static_cast<Socket*>(context);
    if (!accessSize(size)) return false;
    auto* bytes = static_cast<uint8_t*>(data);
    const uint32_t relative = address - socketBase[socket.index];
    const unsigned space = relative / spaceSize;
    uint32_t offset = relative % spaceSize;
    if (space == 2) {
        for (unsigned i = 0; i < size; ++i) {
            const auto value = socket.config.Attribute(offset + i, write, write ? bytes[i] : 0,
                socket.Powered() && !(socket.scoop[ccr] & resetCard), socket.Ready(),
                socket.ata.PendingIrq(), false, true);
            if (!write) bytes[i] = value;
        }
        if (write && offset <= CfConfig::base && CfConfig::base - offset < size) {
            if (socket.config.ResetAsserted()) socket.ResetAta();
            else socket.UpdateReadyPin();
        }
        return true;
    }
    const unsigned mode = socket.config.IoMode();
    if (space == 3 && !mode && (offset & ~0x3ffu) == 0x400) offset &= 1;
    if (space == 0 && mode == 1) offset &= 0xf;
    if (space == 0 && (mode == 2 || mode == 3)) {
        const uint32_t task = mode == 2 ? 0x1f0 : 0x170;
        if (offset - task < 8) offset -= task;
        else if (offset - (task + 0x206) < 2) offset = offset - (task + 0x206) + 0xe;
        else offset = UINT32_MAX;
    }
    const bool taskFile = (space == 0 && mode >= 1 && mode <= 3) || (space == 3 && !mode);
    if (!taskFile || !socket.Ready() || offset > 0xf) {
        if (!write) std::memset(bytes, 0xff, size);
        return true;
    }
    const auto bus = socket.Bus();
    if (write || size == 1 || offset == 0 || offset == 8 || offset == 9) {
        socket.ata.Access(bus, offset, size, write, bytes);
    } else {
        // Stock PXA IDE reads the aligned halfword and selects the byte addressed.
        for (unsigned i = 0; i < size; ++i) {
            if (offset + i <= 0xf) socket.ata.Access(bus, offset + i, 1, false, bytes + i);
            else bytes[i] = 0xff;
        }
    }
    return true;
}

template <typename T> void TosaSlots::Socket::State(T& helper) {
    helper.DoBuffer16(scoop.data(), scoop.size());
    config.SaveLoad(helper);
    ata.SaveLoad(helper);
}

template <typename T> void TosaSlots::Save(T& state) {
    auto* chunk = state.GetChunk(ChunkType::tosaSlots, 0);
    if (!chunk) return;
    SaveChunkHelper helper(*chunk);
    helper.DoBool(jacketAttached);
    for (auto& socket : sockets) {
        auto saved = socket;
        if (!saved.Inserted()) {
            saved.sectors = 0;
            saved.id = {};
            saved.config = {};
            saved.ata = {};
        }
        helper.Do32(saved.sectors).DoBuffer(saved.id.data(), saved.id.size());
        saved.State(helper);
    }
}

void TosaSlots::Load(SavestateLoader<ChunkType>& loader, bool resetting) {
    if (!loader.HasChunk(ChunkType::tosaSlots)) {
        for (auto& socket : sockets) socket.ResetCard();
        UpdateDetect();
        return;
    }
    auto* chunk = loader.GetChunkOrFail(ChunkType::tosaSlots, 0, "Tosa card slots");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    bool attached{};
    helper.DoBool(attached);
    auto restored = sockets;
    for (auto& socket : restored) {
        uint32_t sectors{};
        CardId id{};
        helper.Do32(sectors).DoBuffer(id.data(), id.size());
        socket.State(helper);
        const bool present = socket.Inserted();
        const bool same = present ? sectors == socket.sectors && id == socket.id
                                  : !sectors && id == CardId{};
        const bool maySwap = socket.index == mainSlot && mainSwapOnLoad && (!sectors || !present);
        if (chunk->HasError() || (!same && !resetting && !maySwap) ||
            (same && !socket.ata.ValidTransfer(socket.sectors))) {
            loader.NotifyError();
            return;
        }
        if (!same) {
            socket.scoop[cpr] &= ~cardVoltage;
            socket.config = {};
            socket.ata = {};
        }
    }
    sockets = restored;
    if (!resetting) jacketAttached = attached;
    for (auto& socket : sockets) {
        if (!socket.writable) socket.ata.AbortWrite(socket.Bus());
        socket.UpdateReadyPin();
    }
    UpdateDetect();
}

template void TosaSlots::Save(Savestate<ChunkType>&);
template void TosaSlots::Save(SavestateProbe<ChunkType>&);
