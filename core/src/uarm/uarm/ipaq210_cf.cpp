#include "ipaq210_cf.h"

#include "mem.h"
#include "pxa3xx_Registers.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr uint32_t windowBytes = 0x800000;
constexpr uint32_t ioBase = ipaq210Boot::CfSocket::base + windowBytes;
// Status bits pcc_quicklogic.dll reads: card busy and card missing. ASSUMPTION: bit 2, which the driver
// only copies into its socket state, reads as battery good while a card is in.
constexpr uint16_t busy = 1u << 1, batteryGood = 1u << 2, empty = 1u << 4;

bool validSize(uint_fast8_t size, uint32_t address) {
    return (size == 1 || size == 2 || size == 4) && !(address & (size - 1));
}

bool trace() {
    static const bool on = std::getenv("FROND_IPAQ210_CF_TRACE");
    return on;
}
}

bool ipaq210Boot::CfSocket::Attach(ArmMem* memory, Pxa3xxRegisters& board) {
    registers = &board;
    UpdatePins();
    return memRegionAdd(memory, base, windowBytes, RegisterAccess, this) &&
           memRegionAdd(memory, ioBase, size - windowBytes, CardAccess, this);
}

uint16_t ipaq210Boot::CfSocket::Status() const {
    if (!Present()) return empty | busy;
    return (Ready() ? 0 : busy) | batteryGood;
}

bool ipaq210Boot::CfSocket::RegisterAccess(void* context, uint32_t address, uint_fast8_t size, bool write,
                                           void* buffer) {
    auto& socket = *static_cast<CfSocket*>(context);
    if (!validSize(size, address)) return false;
    const uint32_t offset = (address - base) & 0xf;
    const unsigned shift = (offset & 3) * 8;
    uint16_t* reg = nullptr;
    uint32_t value = 0;
    switch (offset & ~3u) {
        case 0: value = socket.Status(); break;
        case 4: reg = &socket.control; break;
        case 8: reg = &socket.events; break;
        default: reg = &socket.spare; break;
    }
    if (reg) value = *reg;
    if (write) {
        uint32_t data = 0;
        std::memcpy(&data, buffer, size);
        if (trace()) std::fprintf(stderr, "QL CF write %02x = %08x (%u)\n", offset, data, unsigned(size));
        if (!reg) return true;
        const uint32_t lanes = (UINT32_MAX >> ((4 - size) * 8)) << shift;
        const uint16_t old = *reg;
        *reg = uint16_t((value & ~lanes) | ((data << shift) & lanes));
        if (reg == &socket.control) {
            const bool lostPower = (old & powerBit) && !(socket.control & powerBit);
            const bool reset = !(old & resetBit) && (socket.control & resetBit);
            if (lostPower || reset) socket.ResetCard();
            else socket.UpdatePins();
        }
    } else {
        value >>= shift;
        std::memcpy(buffer, &value, size);
        if (trace()) {
            // The driver polls the status; only its changes are worth a line.
            static uint32_t lastStatus = ~0u;
            if (offset) std::fprintf(stderr, "QL CF read %02x -> %08x\n", offset, value);
            else if (value != lastStatus) std::fprintf(stderr, "QL CF status %08x\n", lastStatus = value);
        }
    }
    return true;
}

bool ipaq210Boot::CfSocket::CardAccess(void* context, uint32_t address, uint_fast8_t size, bool write,
                                       void* buffer) {
    auto& socket = *static_cast<CfSocket*>(context);
    if (!validSize(size, address)) return false;
    auto* bytes = static_cast<uint8_t*>(buffer);
    const uint32_t window = (address - ioBase) / windowBytes;
    const uint32_t offset = (address - ioBase) % windowBytes;
    if (!write) std::memset(bytes, 0xff, size);
    if (window == 1) {
        for (unsigned i = 0; i < size; ++i) {
            const auto byte = socket.Attribute(offset + i, write, bytes[i]);
            if (!write) bytes[i] = byte;
        }
    } else if (window == 0) {
        socket.Io(offset, size, write, bytes);
    } else {
        socket.Common(offset, size, write, bytes);
    }
    if (trace()) {
        uint32_t value = 0;
        std::memcpy(&value, bytes, size);
        std::fprintf(stderr, "QL CF %s %c %06x (%u) %08x\n", write ? "write" : "read", "iam"[window], offset,
                     unsigned(size), value);
    }
    return true;
}

uint8_t ipaq210Boot::CfSocket::Attribute(uint32_t offset, bool write, uint8_t value) {
    if (!Powered() || (control & resetBit) || (offset & 1)) return 0xff;
    const bool configRegister = offset >= CfConfig::base && offset <= CfConfig::base + 6;
    if (ethernet && !configRegister) {
        if (!Ready()) return 0xff;
        return card == Card::socketLpe ? SpitzCfEthernet::SocketLpeAttribute(offset)
                                       : SpitzCfEthernet::Attribute(offset);
    }
    const auto result = config.Attribute(offset, write, value, true, Ready(),
                                         ethernet ? ethernet->Irq() : ata.PendingIrq(), false, true);
    if (write && offset == CfConfig::base) {
        if (config.ResetAsserted()) {
            ata = {};
            if (ethernet) ethernet->Reset();
        }
        UpdatePins();
    }
    return result;
}

void ipaq210Boot::CfSocket::Io(uint32_t offset, unsigned size, bool write, uint8_t* bytes) {
    const unsigned mode = config.IoMode();
    if (!Ready() || !mode) return;
    if (ethernet) {
        const auto send = [](void* context, const uint8_t* frame, size_t count) {
            auto& socket = *static_cast<CfSocket*>(context);
            if (socket.transmit) socket.transmit(socket.transmitContext, frame, count);
        };
        // The 8390 data port decodes eight bytes from 0x10 and the reset port eight from 0x18.
        const unsigned port = offset & 0x1f;
        if (port >= 0x10) {
            ethernet->Access(port >= 0x18 ? 0x1f : 0x10, write, bytes, size, send, this);
        } else {
            for (unsigned i = 0; i < size && port + i < 0x10; ++i)
                ethernet->Access(port + i, write, bytes + i, 1, send, this);
        }
        UpdatePins();
        return;
    }
    if (card != Card::storage) return;
    if (mode == 1) {
        offset &= 0xf;
    } else if (mode == 2 || mode == 3) {
        // The card decodes ten address lines; atadisk.dll reaches 0x3f6 at 0x83f6 in the window.
        offset &= 0x3ff;
        const uint32_t task = mode == 2 ? 0x1f0 : 0x170;
        if (offset - task < 8) offset -= task;
        else if (offset - (task + 0x206) < 2) offset = offset - (task + 0x206) + 0xe;
        else return;
    } else {
        return;
    }
    const auto bus = AtaBus();
    if (offset == 0 || offset == 8 || offset == 9 || size == 1) {
        ata.Access(bus, offset, size, write, bytes);
    } else {
        for (unsigned i = 0; i < size && offset + i < 16; ++i) ata.Access(bus, offset + i, 1, write, bytes + i);
    }
    UpdatePins();
}

void ipaq210Boot::CfSocket::Common(uint32_t offset, unsigned size, bool write, uint8_t* bytes) {
    // Memory mode: the task file at 0 and a data window at 0x400.
    if (!Ready() || card != Card::storage || config.IoMode()) return;
    if ((offset & ~0x3ffu) == 0x400) offset &= 1;
    if (offset > 0xf) return;
    const auto bus = AtaBus();
    if (offset == 0 || offset == 8 || offset == 9 || size == 1) {
        ata.Access(bus, offset, size, write, bytes);
    } else {
        for (unsigned i = 0; i < size && offset + i < 16; ++i) ata.Access(bus, offset + i, 1, write, bytes + i);
    }
    UpdatePins();
}

CfAta::Bus ipaq210Boot::CfSocket::AtaBus() {
    return {backing.sectors, backing.writable, true, this,
            [](void* context, uint32_t lba, uint8_t* data) {
                const auto& bus = static_cast<CfSocket*>(context)->backing;
                return bus.read && bus.read(bus.context, lba, data);
            },
            [](void* context, uint32_t lba, const uint8_t* data) {
                const auto& bus = static_cast<CfSocket*>(context)->backing;
                return bus.writable && bus.write && bus.write(bus.context, lba, data);
            },
            [](void* context) {
                const auto& bus = static_cast<CfSocket*>(context)->backing;
                return bus.flush && bus.flush(bus.context);
            },
            [](void* context) { static_cast<CfSocket*>(context)->UpdatePins(); }};
}

bool ipaq210Boot::CfSocket::CardIrq() const {
    if (!Ready() || !config.IoMode()) return false;
    return ethernet ? ethernet->Irq() : ata.Irq();
}

void ipaq210Boot::CfSocket::UpdatePins() {
    if (!registers) return;
    for (const auto pin : detectPins) registers->SetGpioInput(pin, !Present());
    if (irqChanged) irqChanged(irqContext);
}

void ipaq210Boot::CfSocket::ResetCard() {
    config = {};
    ata = {};
    if (ethernet) ethernet->Reset();
    UpdatePins();
}

void ipaq210Boot::CfSocket::Reset() {
    control = events = spare = 0;
    ResetCard();
}

bool ipaq210Boot::CfSocket::InsertStorage(CfAta::Bus bus) {
    if (Present() || !bus.sectors || bus.sectors > CfAta::maxSectors || !bus.read || !bus.write || !bus.flush)
        return false;
    backing = bus;
    card = Card::storage;
    ResetCard();
    return true;
}

bool ipaq210Boot::CfSocket::InsertEthernet(Card kind) {
    if (Present() || (kind != Card::socketLpe && kind != Card::ethernet)) return false;
    ethernet.emplace();
    card = kind;
    ResetCard();
    return true;
}

void ipaq210Boot::CfSocket::Eject() {
    card = Card::none;
    backing = {};
    ethernet.reset();
    ResetCard();
}

void ipaq210Boot::CfSocket::SetWritable(bool writable) {
    backing.writable = writable;
    if (!writable && card == Card::storage) ata.AbortWrite(AtaBus());
}

bool ipaq210Boot::CfSocket::Receive(const uint8_t* frame, size_t count) {
    if (!ethernet || !Ready()) return false;
    const bool taken = ethernet->Receive(frame, count);
    UpdatePins();
    return taken;
}

void ipaq210Boot::CfSocket::Restore(const CfAta::Bus* bus) {
    card = savedCard;
    if (card == Card::storage) {
        if (bus && bus->sectors && bus->sectors <= CfAta::maxSectors) {
            backing = *bus;
        } else {
            card = Card::none;
            backing = {};
            config = {};
            ata = {};
        }
    } else {
        backing = {};
    }
    UpdatePins();
}
