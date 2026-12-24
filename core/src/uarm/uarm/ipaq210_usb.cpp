#include "ipaq210_usb.h"

#include <algorithm>
#include <cstring>

namespace ipaq210Boot {
namespace {
constexpr uint32_t bit(unsigned index) { return 1u << index; }
constexpr uint32_t globalInterrupt = bit(0), txEmptyLevel = bit(7);
constexpr uint32_t otg = bit(2), sof = bit(3), rxLevel = bit(4), txEmpty = bit(5);
constexpr uint32_t busReset = bit(12), enumerationDone = bit(13);
constexpr uint32_t inEndpoint = bit(18), outEndpoint = bit(19);
constexpr uint32_t disconnect = bit(29), sessionRequest = bit(30);
constexpr uint32_t softDisconnect = bit(1);
constexpr uint32_t epActive = bit(15), stall = bit(21);
constexpr uint32_t clearNak = bit(26), setNak = bit(27), nakStatus = bit(17);
constexpr uint32_t epDisable = bit(30), epEnable = bit(31);
constexpr uint32_t transferComplete = bit(0), endpointDisabled = bit(1);
constexpr uint32_t setupDone = bit(3), inTokenEmpty = bit(4), fifoEmpty = bit(7);
constexpr uint32_t packetCountStep = bit(19);
constexpr unsigned rxOut = 2, rxOutDone = 3, rxSetupDone = 4, rxSetup = 6;

uint32_t merge(uint32_t original, uint32_t data, uint32_t lanes) {
    return (original & ~lanes) | (data & lanes);
}
}

void QuickLogicUsb::Attach(void (*changed)(void*), void* context) {
    irqChanged = changed;
    irqContext = context;
}

void QuickLogicUsb::UpdateIrq() const {
    if (irqChanged) irqChanged(irqContext);
}

void QuickLogicUsb::BusChanged() {
    UpdateIrq();
    if (notify) notify(notifyContext);
}

bool QuickLogicUsb::Listening() const {
    return vbus && !(deviceControl & softDisconnect) && !(clockControl & 3);
}

void QuickLogicUsb::SetVbus(bool present) {
    if (vbus == present) return;
    const bool listening = Listening();
    vbus = present;
    if (present) interrupts |= sessionRequest;
    else {
        interrupts |= disconnect;
        otgInterrupts |= bit(2);  // B session ended
        resetPending = addressPending = false;
        address = 0;
        deviceConfig &= ~(0x7fu << 4);
        ClearFifos();
    }
    if (!listening && Listening()) ++enableCount;
    BusChanged();
}

bool QuickLogicUsb::HostReset() {
    if (!Listening()) return false;
    deviceConfig &= ~(0x7fu << 4);
    address = 0;
    addressPending = false;
    frame = 0;
    deviceStatus = 0;
    for (auto* endpoints : {&in, &out})
        for (auto& ep : *endpoints) {
            ep.control &= ~(epEnable | stall);
            ep.interrupts = 0;
        }
    ClearFifos();
    interrupts |= busReset;
    resetPending = true;
    UpdateIrq();
    return true;
}

bool QuickLogicUsb::HostFrame() {
    if (!Listening()) return false;
    frame = (frame + 1) & 0x3fff;
    if (resetPending) {
        resetPending = false;
        deviceStatus = 6;  // Full-speed enumeration on the 48 MHz PHY.
        interrupts |= enumerationDone;
    }
    if (interruptMask & sof) interrupts |= sof;
    UpdateIrq();
    return true;
}

uint32_t QuickLogicUsb::EndpointInterrupts(unsigned ep, bool input) const {
    const auto& endpoint = (input ? in : out)[ep];
    return endpoint.interrupts | (input && (endpoint.control & epEnable) && !tx[ep].count ? fifoEmpty : 0);
}

uint32_t QuickLogicUsb::ActiveEndpoints() const {
    uint32_t active = 0;
    for (unsigned ep = 0; ep < endpointCount; ++ep) {
        if (EndpointInterrupts(ep, true) & (inMask | ((inEmptyMask & bit(ep)) ? fifoEmpty : 0)))
            active |= bit(ep);
        if (EndpointInterrupts(ep, false) & outMask) active |= bit(ep + 16);
    }
    return active;
}

unsigned QuickLogicUsb::TxFifoWordsFree() const {
    unsigned used = 0;
    for (const auto& fifo : tx) used += (fifo.count + 3) / 4;
    const unsigned depth = txFifoSize >> 16;
    return depth - std::min(depth, used);
}

// GAHBCFG picks whether the interrupt waits for a half empty or a completely empty FIFO.
bool QuickLogicUsb::TxFifoEmpty() const {
    const unsigned depth = txFifoSize >> 16;
    return TxFifoWordsFree() >= (ahbConfig & txEmptyLevel ? depth : depth - depth / 2);
}

uint32_t QuickLogicUsb::InterruptStatus() const {
    if (!(ahbConfig & globalInterrupt) && !interruptMask && !vbus) return interrupts;
    const uint32_t active = ActiveEndpoints() & epMask;
    return interrupts | (otgInterrupts ? otg : 0) | (rxStatusCount ? rxLevel : 0) |
        (TxFifoEmpty() ? txEmpty : 0) | (active & 0xffff ? inEndpoint : 0) | (active >> 16 ? outEndpoint : 0);
}

bool QuickLogicUsb::Irq() const {
    return (ahbConfig & globalInterrupt) && (InterruptStatus() & interruptMask);
}

bool QuickLogicUsb::StateValid() const {
    if (rxStatusHead >= rxStatuses.size() || rxStatusCount > rxStatuses.size() ||
        rxRead >= rxData.size() || rxCount > rxData.size() || frame > 0x3fff || address > 127) return false;
    return std::all_of(tx.begin(), tx.end(), [](const auto& fifo) { return fifo.count <= fifo.data.size(); });
}

void QuickLogicUsb::ClearFifos() {
    rxStatusHead = rxStatusCount = rxRead = rxCount = 0;
    for (auto& fifo : tx) fifo.count = 0;
}

void QuickLogicUsb::Reset() {
    const bool present = vbus;
    QuickLogicUsb initial;
    initial.Attach(irqChanged, irqContext);
    initial.notify = notify;
    initial.notifyContext = notifyContext;
    initial.vbus = present;
    initial.enableCount = enableCount;
    *this = initial;
}

uint32_t QuickLogicUsb::ReadEndpoint(unsigned ep, bool input, unsigned offset) const {
    const auto& endpoint = (input ? in : out)[ep];
    switch (offset) {
        case 0x00: return endpoint.control;
        case 0x08: return EndpointInterrupts(ep, input);
        case 0x10: return endpoint.size;
        case 0x14: return endpoint.dma;
        case 0x18: return input ? (fifoBytes - tx[ep].count) / 4 : 0;
        default: return 0;
    }
}

void QuickLogicUsb::WriteEndpoint(unsigned ep, bool input, unsigned offset, uint32_t data, uint32_t lanes) {
    auto& endpoint = (input ? in : out)[ep];
    switch (offset) {
        case 0x00: {
            auto control = merge(endpoint.control, data, lanes);
            if (data & setNak) control |= nakStatus;
            if (data & clearNak) control &= ~nakStatus;
            if (data & epDisable) {
                control &= ~epEnable;
                endpoint.interrupts |= endpointDisabled;
            }
            endpoint.control = control & ~(setNak | clearNak | epDisable);
            if (input && (data & epDisable)) tx[ep].count = 0;
            break;
        }
        case 0x08: endpoint.interrupts &= ~data; break;
        case 0x10: endpoint.size = merge(endpoint.size, data, lanes); break;
        case 0x14: endpoint.dma = merge(endpoint.dma, data, lanes); break;
        default: break;
    }
}

uint32_t QuickLogicUsb::Read(uint32_t offset) {
    if (offset >= 0x1000) {
        uint32_t data = 0;
        for (unsigned i = 0; i < 4 && rxCount; ++i, --rxCount) {
            data |= uint32_t(rxData[rxRead]) << (8 * i);
            rxRead = (rxRead + 1) % rxData.size();
        }
        return data;
    }
    if (offset >= 0x900 && offset < 0x900 + endpointCount * 0x20)
        return ReadEndpoint((offset - 0x900) / 0x20, true, offset % 0x20);
    if (offset >= 0xb00 && offset < 0xb00 + endpointCount * 0x20)
        return ReadEndpoint((offset - 0xb00) / 0x20, false, offset % 0x20);
    if (offset >= 0x104 && offset < 0x104 + endpointFifoSizes.size() * 4)
        return endpointFifoSizes[(offset - 0x104) / 4];
    switch (offset) {
        case 0x00: return otgControl | bit(16) | (vbus ? bit(19) : 0);
        case 0x04: return otgInterrupts;
        case 0x08: return ahbConfig;
        case 0x0c: return usbConfig;
        case 0x10: return bit(31);  // AHB idle. Soft reset and FIFO flush complete immediately.
        case 0x14: return InterruptStatus();
        case 0x18: return interruptMask;
        case 0x1c:
        case 0x20: {
            if (!rxStatusCount) return 0;
            const auto status = rxStatuses[rxStatusHead];
            if (offset == 0x20) {
                rxStatusHead = (rxStatusHead + 1) % rxStatuses.size();
                --rxStatusCount;
                // In slave mode the endpoint interrupt follows its RX FIFO status.
                // The guest drains one status per interrupt before handling the endpoint.
                const unsigned kind = (status >> 17) & 15;
                if (kind == rxSetupDone) out[0].interrupts |= setupDone;
                if (kind == rxOutDone) out[status & 15].interrupts |= transferComplete;
                UpdateIrq();
            }
            return status;
        }
        case 0x24: return rxFifoSize;
        case 0x28: return txFifoSize;
        // The guest fills the FIFO until this has no room left, then waits for the empty interrupt.
        case 0x2c: return bit(16) * 8 | TxFifoWordsFree();
        case 0x40: return 0x4f542000;
        case 0x44: return 0;  // Bidirectional endpoints.
        case 0x48: return bit(19) | ((endpointCount - 1) << 10) | (1 << 8);  // Dynamic FIFO, FS PHY.
        case 0x4c: return (fifoBytes / 4) << 16 | 0x84;  // FIFO depth, packet/transfer counter widths.
        case 0x50: return 0;
        case 0x440: return hostPort;
        case 0x800: return deviceConfig;
        case 0x804: return deviceControl;
        case 0x808: return deviceStatus | (frame << 8);
        case 0x810: return inMask;
        case 0x814: return outMask;
        case 0x818: return ActiveEndpoints();
        case 0x81c: return epMask;
        case 0x834: return inEmptyMask;
        case 0xe00: return clockControl;
        default: return 0;
    }
}

void QuickLogicUsb::Write(uint32_t offset, uint32_t data, uint32_t lanes) {
    const auto set = [data, lanes](uint32_t& reg) { reg = merge(reg, data, lanes); };
    if (offset >= 0x1000) {
        const unsigned index = offset / 0x1000 - 1;
        if (index >= tx.size()) return;
        auto& fifo = tx[index];
        for (unsigned i = 0; i < 4 && fifo.count < fifo.data.size(); ++i)
            if (lanes & (0xffu << (i * 8))) fifo.data[fifo.count++] = data >> (i * 8);
        return;
    }
    if (offset >= 0x900 && offset < 0x900 + endpointCount * 0x20) {
        WriteEndpoint((offset - 0x900) / 0x20, true, offset % 0x20, data, lanes);
        return;
    }
    if (offset >= 0xb00 && offset < 0xb00 + endpointCount * 0x20) {
        WriteEndpoint((offset - 0xb00) / 0x20, false, offset % 0x20, data, lanes);
        return;
    }
    if (offset >= 0x104 && offset < 0x104 + endpointFifoSizes.size() * 4) {
        set(endpointFifoSizes[(offset - 0x104) / 4]);
        return;
    }
    switch (offset) {
        case 0x00: set(otgControl); otgControl &= ~(bit(16) | bit(19)); break;
        case 0x04: otgInterrupts &= ~data; break;
        case 0x08: set(ahbConfig); break;
        case 0x0c: set(usbConfig); break;
        case 0x10:
            if (data & bit(0)) Reset();
            if (data & bit(4)) rxStatusHead = rxStatusCount = rxRead = rxCount = 0;
            if (data & bit(5)) {
                const auto fifo = (data >> 6) & 0x1f;
                if (fifo == 0x10) for (auto& entry : tx) entry.count = 0;
                else if (fifo < tx.size()) tx[fifo].count = 0;
            }
            break;
        case 0x14: interrupts &= ~data; break;
        case 0x18: set(interruptMask); break;
        case 0x24: set(rxFifoSize); break;
        case 0x28: set(txFifoSize); break;
        case 0x440: set(hostPort); hostPort &= 0x1080; break;
        case 0x800:
            set(deviceConfig);
            if (!addressPending) address = (deviceConfig >> 4) & 0x7f;
            break;
        case 0x804: set(deviceControl); deviceControl &= 0x7ff; break;
        case 0x810: set(inMask); break;
        case 0x814: set(outMask); break;
        case 0x81c: set(epMask); break;
        case 0x834: set(inEmptyMask); break;
        case 0xe00: set(clockControl); clockControl &= 3; break;
        default: break;
    }
}

bool QuickLogicUsb::Access(uint32_t offset, uint_fast8_t size, bool write, void* buffer) {
    if ((size != 1 && size != 2 && size != 4) || offset % size) return false;
    const auto address = offset & ~3u;
    const auto shift = (offset & 3u) * 8;
    if (write) {
        const bool listening = Listening();
        uint32_t data = 0;
        std::memcpy(&data, buffer, size);
        Write(address, data << shift, (UINT32_MAX >> ((4 - size) * 8)) << shift);
        if (!listening && Listening()) ++enableCount;
        BusChanged();
    } else {
        const auto data = Read(address) >> shift;
        std::memcpy(buffer, &data, size);
    }
    return true;
}

void QuickLogicUsb::PushRx(unsigned ep, unsigned status, const uint8_t* data, unsigned size) {
    rxStatuses[(rxStatusHead + rxStatusCount++) % rxStatuses.size()] = ep | (size << 4) | (status << 17);
    const unsigned padded = (size + 3) & ~3u;
    for (unsigned i = 0; i < padded; ++i)
        rxData[(rxRead + rxCount++) % rxData.size()] = i < size ? data[i] : 0;
}

unsigned QuickLogicUsb::PacketSize(unsigned ep, bool input) const {
    const auto control = (input ? in : out)[ep].control;
    return ep ? (control & 0x7ff) : 64 >> (control & 3);
}

UsbPacketResult QuickLogicUsb::Setup(const uint8_t* data) {
    if (!Listening()) return UsbPacketResult::Disabled;
    if (rxStatusCount + 2 > rxStatuses.size() || rxCount + 8 > rxData.size()) return UsbPacketResult::Nak;
    in[0].control &= ~(stall | epEnable);
    out[0].control &= ~(stall | epEnable);
    tx[0].count = 0;
    addressPending = data[0] == 0 && data[1] == 5;  // SET_ADDRESS takes effect after its status packet.
    PushRx(0, rxSetup, data, 8);
    PushRx(0, rxSetupDone, nullptr, 0);
    UpdateIrq();
    return UsbPacketResult::Ack;
}

void QuickLogicUsb::CompletePacket(unsigned ep, bool input, unsigned size) {
    auto& endpoint = (input ? in : out)[ep];
    constexpr uint32_t sizeMask = packetCountStep - 1;
    const auto remaining = endpoint.size & sizeMask;
    const auto left = remaining - std::min(remaining, size);
    endpoint.size = (endpoint.size & ~sizeMask) | left;
    if (endpoint.size & (0x3ffu << 19)) endpoint.size -= packetCountStep;
    if (left && size == PacketSize(ep, input) && (endpoint.size & (0x3ffu << 19))) return;
    endpoint.control &= ~epEnable;
    if (input) endpoint.interrupts |= transferComplete;
}

UsbPacketResult QuickLogicUsb::Out(unsigned ep, const uint8_t* data, unsigned size) {
    if (!Listening() || ep >= out.size()) return UsbPacketResult::Disabled;
    auto& endpoint = out[ep];
    if (endpoint.control & stall) return UsbPacketResult::Stall;
    if (!(endpoint.control & epEnable) || (endpoint.control & nakStatus)) return UsbPacketResult::Nak;
    // EP0 in slave mode receives the whole packet into its FIFO, even when DOEPTSIZ0
    // still holds the setup buffer's length.
    if (size > PacketSize(ep, false) || (ep && size > (endpoint.size & (packetCountStep - 1))))
        return UsbPacketResult::Nak;
    if (rxStatusCount + 2 > rxStatuses.size() || rxCount + ((size + 3) & ~3u) > rxData.size())
        return UsbPacketResult::Nak;
    PushRx(ep, rxOut, data, size);
    CompletePacket(ep, false, size);
    if (!(endpoint.control & epEnable)) PushRx(ep, rxOutDone, nullptr, 0);
    UpdateIrq();
    return UsbPacketResult::Ack;
}

UsbPacketResult QuickLogicUsb::PeekIn(unsigned ep, unsigned* size) const {
    if (!Listening() || ep >= in.size()) return UsbPacketResult::Disabled;
    const auto& endpoint = in[ep];
    if (endpoint.control & stall) return UsbPacketResult::Stall;
    if (!(endpoint.control & epEnable) || (endpoint.control & nakStatus)) return UsbPacketResult::Nak;
    const unsigned packet = std::min(PacketSize(ep, true), endpoint.size & (packetCountStep - 1));
    if (packet > tx[ep].count) return UsbPacketResult::Nak;
    *size = packet;
    return UsbPacketResult::Ack;
}

UsbPacketResult QuickLogicUsb::In(unsigned ep, uint8_t* data, unsigned* size) {
    unsigned packet = 0;
    const auto result = PeekIn(ep, &packet);
    if (result != UsbPacketResult::Ack) {
        if (result == UsbPacketResult::Nak) {
            in[ep].interrupts |= inTokenEmpty;
            UpdateIrq();
        }
        return result;
    }
    if (packet > *size) return UsbPacketResult::Unsupported;
    auto& fifo = tx[ep];
    if (packet) std::memcpy(data, fifo.data.data(), packet);
    const unsigned drained = std::min((packet + 3) & ~3u, fifo.count);
    std::memmove(fifo.data.data(), fifo.data.data() + drained, fifo.count - drained);
    fifo.count -= drained;
    *size = packet;
    CompletePacket(ep, true, packet);
    if (!ep && !packet && addressPending) {
        address = (deviceConfig >> 4) & 0x7f;
        addressPending = false;
    }
    UpdateIrq();
    return UsbPacketResult::Ack;
}

UsbDevicePort QuickLogicUsb::Port() {
    static const UsbDevicePort::Operations ops{
        [](void* p) { return static_cast<QuickLogicUsb*>(p)->HostReset(); },
        [](void* p) { return static_cast<QuickLogicUsb*>(p)->HostFrame(); },
        [](void* p) { return static_cast<QuickLogicUsb*>(p)->Listening(); },
        [](void* p) { return static_cast<QuickLogicUsb*>(p)->Listening(); },
        [](void* p) { return static_cast<QuickLogicUsb*>(p)->Listening(); },
        [](void* p) { return static_cast<QuickLogicUsb*>(p)->enableCount; },
        [](void* p) { return static_cast<QuickLogicUsb*>(p)->address; },
        [](void* p, void (*fn)(void*), void* context) {
            auto& usb = *static_cast<QuickLogicUsb*>(p);
            usb.notify = fn;
            usb.notifyContext = context;
        },
        [](void* p, const uint8_t* data) { return static_cast<QuickLogicUsb*>(p)->Setup(data); },
        [](void* p, const uint8_t* data, unsigned size) { return static_cast<QuickLogicUsb*>(p)->Out(0, data, size); },
        [](void* p, uint8_t* data, unsigned* size) { return static_cast<QuickLogicUsb*>(p)->In(0, data, size); },
        [](void* p, uint8_t ep, const uint8_t* data, unsigned size) {
            return static_cast<QuickLogicUsb*>(p)->Out(ep & 0x7f, data, size);
        },
        [](void* p, uint8_t ep, uint8_t* data, unsigned* size) { return static_cast<QuickLogicUsb*>(p)->In(ep & 0x7f, data, size); },
        [](void* p, uint8_t ep, unsigned* size) { return static_cast<QuickLogicUsb*>(p)->PeekIn(ep & 0x7f, size); },
    };
    return UsbDevicePort(this, ops);
}
}
