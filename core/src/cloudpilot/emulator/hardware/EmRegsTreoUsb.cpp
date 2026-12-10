#include "EmRegsTreoUsb.h"

#include <algorithm>

#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

namespace {
using Result = UsbPacketResult;
constexpr unsigned control = 0x00, irqEnable = 0x02, irqStatus = 0x04;
constexpr unsigned mailboxIndex = 0x18, mailboxData = 0x1a;
constexpr unsigned receiveData = 0x20, receiveCount = 0x22, receiveStatus = 0x24, receiveMax = 0x26;
constexpr unsigned transmitData = 0x28, transmitCount = 0x2a, transmitStatus = 0x2c, transmitMax = 0x2e;
constexpr unsigned status = 0x32, regIndex = 0x38, indexData = 0x3a, cableStatus = 0x44;
constexpr unsigned busEnable0 = 0x46, busEnable1 = 0x48, busStatus0 = 0x4a, busStatus1 = 0x4c;
constexpr uint8 rxInterrupt = 0x08, txInterrupt = 0x10, frameInterrupt = 0x40;
constexpr uint8 rxAck = 0x02, txAck = 0x10, txValid = 0x20, fifoFlush = 0x10;
constexpr uint8 usbReady = 0x84, descriptorsReady = 0x20, zeroLengthPacket = 0x40;

uint8 PacketSize(uint8 units) { return std::clamp<unsigned>(units, 1, 8) * 8; }
}

UsbDevicePort EmRegsTreoUsb::Port() {
    static const UsbDevicePort::Operations operations{
        [](void* p) { return static_cast<EmRegsTreoUsb*>(p)->HostReset(); },
        [](void* p) { return static_cast<EmRegsTreoUsb*>(p)->HostFrame(); },
        [](void* p) { return static_cast<EmRegsTreoUsb*>(p)->Listening(); },
        [](void* p) { return static_cast<EmRegsTreoUsb*>(p)->Listening(); },
        [](void* p) { return bool(static_cast<EmRegsTreoUsb*>(p)->ReadWord(irqEnable) & frameInterrupt); },
        [](void* p) { return static_cast<EmRegsTreoUsb*>(p)->enableCount; },
        [](void* p) { return static_cast<EmRegsTreoUsb*>(p)->address; },
        [](void* p, void (*callback)(void*), void* context) {
            auto& device = *static_cast<EmRegsTreoUsb*>(p);
            device.notify = callback;
            device.notifyContext = context;
        },
        [](void* p, const uint8* bytes) { return static_cast<EmRegsTreoUsb*>(p)->Setup(bytes); },
        [](void* p, const uint8*, unsigned size) { return static_cast<EmRegsTreoUsb*>(p)->ControlOut(size); },
        [](void* p, uint8* bytes, unsigned* size) { return static_cast<EmRegsTreoUsb*>(p)->ControlIn(bytes, size); },
        [](void* p, uint8 ep, const uint8* bytes, unsigned size) {
            return static_cast<EmRegsTreoUsb*>(p)->BulkOut(ep, bytes, size);
        },
        [](void* p, uint8 ep, uint8* bytes, unsigned* size) {
            return static_cast<EmRegsTreoUsb*>(p)->BulkIn(ep, bytes, size);
        },
        [](void* p, uint8 ep, unsigned* size) { return static_cast<EmRegsTreoUsb*>(p)->PeekIn(ep, size); },
    };
    return UsbDevicePort(this, operations);
}

bool EmRegsTreoUsb::Listening() const {
    return cable && (registers[cableStatus + 1] & 1) &&
           (registers[control + 1] & usbReady) == usbReady;
}

void EmRegsTreoUsb::Signal() {
    if ((registers[irqEnable + 1] & registers[irqStatus + 1]) ||
        (registers[0x07] & registers[0x09])) {
        registers[busStatus1 + 1] |= 1;
    }
    const bool irq = (registers[busEnable0 + 1] & registers[busStatus0 + 1]) ||
                     (registers[busEnable1 + 1] & registers[busStatus1 + 1]);
    if (onInterrupt) onInterrupt(irq);
    if (notify) notify(notifyContext);
}

void EmRegsTreoUsb::ClearBus() {
    receive.Clear();
    transmit.Clear();
    mailbox.fill(0);
    registers[status + 1] &= ~1;
    response.clear();
    responseOffset = 0;
    controlActive = configured = setAddress = setConfiguration = false;
    address = 0;
    frame = 0;
}

void EmRegsTreoUsb::SetCable(bool attached) {
    if (cable == attached) return;
    cable = attached;
    if (onCable) onCable(attached);
    if (attached) {
        registers[busStatus0 + 1] |= 0x40;
        if (Listening()) ++enableCount;
    } else {
        ClearBus();
        registers[busStatus1 + 1] |= 0x40;
    }
    Signal();
}

bool EmRegsTreoUsb::HostReset() {
    if (!Listening()) return false;
    ClearBus();
    registers[busStatus0 + 1] |= 2;
    Signal();
    return true;
}

bool EmRegsTreoUsb::HostFrame() {
    if (!Listening()) return false;
    frame = (frame + 1) & 0x7ff;
    registers[irqStatus + 1] |= frameInterrupt;
    Signal();
    return true;
}

UsbPacketResult EmRegsTreoUsb::Setup(const uint8* request) {
    if (!Listening()) return Result::Disabled;
    response.clear();
    responseOffset = 0;
    controlActive = setAddress = setConfiguration = false;
    const unsigned length = request[6] | (request[7] << 8);

    if (request[0] == 0x80 && request[1] == 6 && request[2] == 0) {
        // The pull-up stays connected while firmware refreshes descriptor registers after reset.
        if (!(registers[control + 1] & descriptorsReady)) return Result::Nak;
        if (request[3] == 1) {
            response = {18, 1, 0x10, 0x01, 0, 0, 0, 8, indexed[1], indexed[0],
                        indexed[3], indexed[2], indexed[5], indexed[4], 0, 0, 0, 1};
        } else if (request[3] == 2) {
            response = {9, 2, 46, 0, 1, 1, 0, 0x80, indexed[9],
                        9, 4, 0, 0, 4, 0xff, 0, 0, 0,
                        7, 5, 1, 2, 8, 0, 0,
                        7, 5, 0x82, 3, 8, 0, registers[0x1d],
                        7, 5, 3, 2, PacketSize(registers[receiveMax + 1]), 0, 0,
                        7, 5, 0x84, 2, PacketSize(registers[transmitMax + 1]), 0, 0};
        } else {
            return Result::Stall;
        }
    } else if (request[0] == 0 && request[1] == 5 && !length && !request[3] && request[2] < 128) {
        pendingAddress = request[2];
        setAddress = true;
    } else if (request[0] == 0 && request[1] == 9 && !length && request[2] <= 1) {
        pendingConfiguration = request[2];
        setConfiguration = true;
    } else if (request[0] == 0x80 && request[1] == 8) {
        response = {uint8(configured)};
    } else if (request[0] == 0x81 && request[1] == 10) {
        response = {0};
    } else {
        return Result::Stall;
    }

    if (response.size() > length) response.resize(length);
    controlActive = true;
    return Result::Ack;
}

UsbPacketResult EmRegsTreoUsb::ControlIn(uint8* data, unsigned* size) {
    if (!Listening()) return Result::Disabled;
    if (!controlActive) return Result::Stall;
    const unsigned count = std::min<unsigned>({8, *size, unsigned(response.size()) - responseOffset});
    std::copy_n(response.begin() + responseOffset, count, data);
    responseOffset += count;
    *size = count;
    if (setAddress) {
        address = pendingAddress;
        setAddress = controlActive = false;
    }
    if (setConfiguration) {
        configured = pendingConfiguration != 0;
        if (configured) registers[busStatus1 + 1] |= 0x10;
        setConfiguration = controlActive = false;
        Signal();
    }
    return Result::Ack;
}

UsbPacketResult EmRegsTreoUsb::ControlOut(unsigned size) {
    if (!Listening()) return Result::Disabled;
    if (!controlActive || size) return Result::Stall;
    controlActive = false;
    return Result::Ack;
}

UsbPacketResult EmRegsTreoUsb::BulkOut(uint8 endpoint, const uint8* data, unsigned size) {
    if (!Listening()) return Result::Disabled;
    if (!configured || endpoint != 3 || (registers[control + 1] & 0x08)) return Result::Stall;
    if (size > receive.Free() || size > PacketSize(registers[receiveMax + 1])) return Result::Nak;
    for (unsigned i = 0; i < size; ++i) receive.Push(data[i]);
    registers[status + 1] |= rxAck;
    registers[irqStatus + 1] |= rxInterrupt;
    Signal();
    return Result::Ack;
}

UsbPacketResult EmRegsTreoUsb::PeekIn(uint8 endpoint, unsigned* size) const {
    if (!Listening()) return Result::Disabled;
    if (endpoint == 0) {
        if (!controlActive) return Result::Stall;
        *size = std::min<unsigned>(8, response.size() - responseOffset);
        return Result::Ack;
    }
    if (endpoint == 0x82) {
        if (!configured || !(registers[status + 1] & 1)) return Result::Nak;
        *size = mailbox.size();
        return Result::Ack;
    }
    if (!configured || (endpoint != 4 && endpoint != 0x84) || (registers[control + 1] & 0x10)) return Result::Stall;
    if (transmit.Size()) {
        if ((indexed[12] & 1) && !(registers[transmitStatus + 1] & txValid)) return Result::Nak;
        *size = std::min<unsigned>(transmit.Size(), PacketSize(registers[transmitMax + 1]));
    } else {
        if (!(registers[control + 1] & zeroLengthPacket)) return Result::Nak;
        *size = 0;
    }
    return Result::Ack;
}

UsbPacketResult EmRegsTreoUsb::BulkIn(uint8 endpoint, uint8* data, unsigned* size) {
    unsigned available = 0;
    const auto result = PeekIn(endpoint, &available);
    if (result != Result::Ack) return result;
    *size = std::min(*size, available);
    if (endpoint == 0x82) {
        std::copy_n(mailbox.begin(), *size, data);
        registers[status + 1] &= ~1;
        registers[irqStatus + 1] |= 0x04;
        Signal();
        return Result::Ack;
    }
    for (unsigned i = 0; i < *size; ++i) data[i] = transmit.Pop();
    if (!available) registers[control + 1] &= ~zeroLengthPacket;
    registers[transmitStatus + 1] &= ~txValid;
    registers[status + 1] |= txAck;
    registers[irqStatus + 1] |= txInterrupt;
    Signal();
    return Result::Ack;
}

void EmRegsTreoUsb::Reset(Bool hardwareReset) {
    EmRegs::Reset(hardwareReset);
    if (!hardwareReset) return;
    registers.fill(0);
    indexed = {0x04, 0xb8, 0x88, 0x21, 0x01, 0, 0x3c, 4, 0, 0xfa, 0, 0, 0};
    registers[receiveMax + 1] = registers[transmitMax + 1] = 8;
    registers[0x31] = 1;
    ClearBus();
    Signal();
}

template <typename T>
void EmRegsTreoUsb::SaveRegisters(T& state) {
    auto* chunk = state.GetChunk(ChunkType::regsTreoUsb);
    if (!chunk) return;
    chunk->Put32(1);
    chunk->PutBuffer(registers.data(), registers.size());
    chunk->PutBuffer(indexed.data(), indexed.size());
}

void EmRegsTreoUsb::Save(Savestate<ChunkType>& state) { SaveRegisters(state); }

void EmRegsTreoUsb::Save(SavestateProbe<ChunkType>& state) { SaveRegisters(state); }

void EmRegsTreoUsb::Load(SavestateLoader<ChunkType>& state) {
    auto* chunk = state.GetChunk(ChunkType::regsTreoUsb);
    if (!chunk || chunk->Get32() != 1) {
        state.NotifyError();
        return;
    }
    chunk->GetBuffer(registers.data(), registers.size());
    chunk->GetBuffer(indexed.data(), indexed.size());
    if (chunk->HasError() || !chunk->IsAtEnd()) state.NotifyError();
    ClearBus();
    registers[irqStatus + 1] = registers[status + 1] = registers[busStatus0 + 1] = 0;
    registers[busStatus1 + 1] = 0;
    Signal();
}

void EmRegsTreoUsb::SetSubBankHandlers() {
    SetHandler((ReadFunction)&EmRegsTreoUsb::ReadRegister,
               (WriteFunction)&EmRegsTreoUsb::WriteRegister, Base, GetAddressRange());
}

emuptr EmRegsTreoUsb::GetAddressStart() { return Base; }

uint32 EmRegsTreoUsb::GetAddressRange() { return registers.size(); }

uint8* EmRegsTreoUsb::GetRealAddress(emuptr at) { return registers.data() + at - Base; }

uint8 EmRegsTreoUsb::ReadWord(unsigned offset) {
    const auto value = registers[offset + 1];
    switch (offset) {
        case receiveData: return receive.Pop();
        case receiveCount: return receive.Size();
        case receiveStatus: return (value & 0x0c) | (receive.Size() ? 0 : 1) | (receive.Free() ? 0 : 2);
        case transmitCount: return transmit.Size();
        case transmitStatus: return (value & 0x28) | (transmit.Size() ? 0 : 1) | (transmit.Free() ? 0 : 2);
        case 0x34: return frame >> 8;
        case 0x36: return frame;
        case indexData: return indexed[registers[regIndex + 1] & 15];
        case irqStatus: return (value & 0xfe) | ((registers[0x07] & registers[0x09]) ? 1 : 0);
        case cableStatus: return (value & 1) | (cable ? 2 : 0);
        case 0x4e: return registers[busStatus0 + 1] & registers[busEnable0 + 1];
        case 0x50: return registers[busStatus1 + 1] & registers[busEnable1 + 1];
        default: return value;
    }
}

void EmRegsTreoUsb::WriteWord(unsigned offset, uint8 value) {
    uint8& reg = registers[offset + 1];
    switch (offset) {
        case irqStatus:
        case 0x08:
        case busStatus0:
        case busStatus1:
            reg &= ~value;
            break;
        case status:
            reg = (reg & ~value & 0xfe) | (value & 1);
            break;
        case receiveStatus:
            if (value & fifoFlush) receive.Clear();
            reg &= ~(value & 0x0c);
            break;
        case mailboxData:
            mailbox[registers[mailboxIndex + 1]++ & 7] = value;
            break;
        case transmitData:
            if (transmit.Free()) transmit.Push(value);
            else registers[transmitStatus + 1] |= 8;
            break;
        case transmitStatus:
            if (value & fifoFlush) transmit.Clear();
            reg = (reg & ~value & 8) | (value & txValid);
            break;
        case indexData: indexed[registers[regIndex + 1] & 15] = value; break;
        default: reg = value; break;
    }
}

uint32 EmRegsTreoUsb::ReadRegister(emuptr at, int size) {
    const auto offset = at - Base;
    if (size == 4) return (uint32(ReadWord(offset)) << 16) | ReadWord(offset + 2);
    if (size == 1 && !(offset & 1)) return 0;
    return ReadWord(offset & ~1);
}

void EmRegsTreoUsb::WriteRegister(emuptr at, int size, uint32 value) {
    const bool wasListening = Listening();
    const auto offset = at - Base;
    if (size == 4) WriteWord(offset, value >> 16);
    if (size != 1 || (offset & 1)) WriteWord((offset & ~1) + (size == 4 ? 2 : 0), value);
    if (Listening() && !wasListening) ++enableCount;
    Signal();
}
