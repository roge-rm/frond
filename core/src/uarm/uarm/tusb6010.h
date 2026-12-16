#ifndef FROND_TUSB6010_H
#define FROND_TUSB6010_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>

#include "UsbDevicePort.h"

class Tusb6010 {
public:
    static constexpr unsigned window = 0xa00;
    static constexpr unsigned fifoBase = 0x600, fifoStride = 0x20;
    struct HostPeripheral {
        void* context = nullptr;
        int (*packet)(void*, unsigned, unsigned, unsigned, bool, uint8_t*, unsigned) = nullptr;
        void (*reset)(void*) = nullptr;
    };

    void setHostPeripheral(HostPeripheral port, uint64_t now) {
        if (bool(port.packet) == bool(host.packet)) { host = port; return; }
        host = port;
        clock = now;
        system[0x070 / 4] |= idChanged | (host.packet ? 0u : uint32_t(disconnect));
        hostConnected = false;
        nextHostFrame = host.packet ? now + hostFrameClocks : UINT64_MAX;
    }

    uint64_t hostDeadline() const { return std::min(nextHostFrame, otgDeadline); }

    bool tickHost(uint64_t now) {
        clock = now;
        if (now >= otgDeadline) {
            otgDeadline = UINT64_MAX;
            system[0x070 / 4] |= otgTimeout;
        }
        if (now < nextHostFrame || !host.packet) return false;
        nextHostFrame = now + hostFrameClocks;
        if (!hostRunning()) return false;
        if (!hostConnected) {
            hostConnected = true;
            system[0x070 / 4] |= connect;
        }
        if (common[1] & 8) return false; // The host is holding bus reset.
        store(common.data() + 0xc, 2, (load(common.data() + 0xc) + 1) & 0x7ff);
        if (common[0x0b] & sof) system[0x070 / 4] |= sof;
        bool dmaReady = false;
        for (unsigned i = 0; i < endpoints.size(); ++i) dmaReady = serviceHost(i) || dmaReady;
        return dmaReady;
    }

    void setPowered(bool on) {
        if (powered == on) return;
        powered = on;
        resetCore();
        interfaceControl = 0;
        system.fill(0);
        system[0x07c / 4] = ~0u ^ deviceReady;
        system[0x070 / 4] = on ? uint32_t(deviceReady) : 0u;
        if (on && cable) system[0x070 / 4] |= vbusChanged;
        if (host.packet) {
            hostConnected = false;
            if (on) system[0x070 / 4] |= idChanged;
        }
        signalHost();
    }

    void setCable(bool attached) {
        if (cable == attached) return;
        cable = attached;
        if (powered) {
            system[0x070 / 4] |= vbusChanged;
            if (!attached) system[0x070 / 4] |= disconnect;
        }
        if (listening()) ++enableCount;
        signalHost();
    }

    bool irq() const {
        return powered && (irqStatus() & ~system[0x07c / 4]);
    }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if (offset >= window || size > window - offset || (size != 1 && size != 2 && size != 4) || (offset & (size - 1))) return false;
        if (!powered) {
            if (!write) value = ~0u;
            return true;
        }
        if (offset == 4 && size == 4) {
            if (write) interfaceControl = value;
            else value = interfaceControl;
        } else if (offset >= 0x800 && size == 4 && !(offset & 3)) {
            if (write) writeSystem(offset - 0x800, value);
            else value = readSystem(offset - 0x800);
        } else if (offset >= fifoBase && offset < 0x800) {
            const unsigned endpoint = (offset - fifoBase) / fifoStride;
            if (write) writeFifo(endpoint, size, value);
            else value = readFifo(endpoint, size);
        } else if (offset >= 0x400 && offset < fifoBase) {
            if (write) writeCore(offset - 0x400, size, value);
            else value = readCore(offset - 0x400, size);
        } else {
            if (!write) value = 0;
        }
        return true;
    }

    bool dmaReady(unsigned ep, bool write, unsigned count) const {
        if (!ep || ep >= endpoints.size()) return false;
        const auto& endpoint = endpoints[ep];
        const unsigned remaining = transferSize(ep, write);
        return remaining >= count && (write ? endpoint.txSize + count <= endpoint.tx.size()
                                           : endpoint.rxReady && endpoint.rxSize - endpoint.rxCursor >= count);
    }

    bool dmaRequest(unsigned line, unsigned endpoint, bool write) const {
        const unsigned mapped = (system[0x148 / 4] >> (line * 5)) & 31;
        return mapped == (endpoint | (write ? 16u : 0u));
    }

    void completeTxDma(unsigned ep) {
        auto& endpoint = endpoints[ep];
        if (endpoint.txSize >= (load(endpoint.regs.data()) & 0x7ff)) endpoint.txReady = true;
        system[0x050 / 4] |= 1u << ep;
        signalHost();
    }

    // The OMAP controller exposes the Mentor interrupt registers directly.
    void enableMentorSof() { system[0x07c / 4] &= ~sof; }

    bool mentorIrq() const {
        return powered && ((pendingUsb() & common[0x0b]) ||
                           (pendingTx() & load(common.data() + 6)) ||
                           (pendingRx() & load(common.data() + 8)));
    }

    uint8_t takeMentorInterruptByte(unsigned offset) {
        switch (offset) {
            case 2: case 3: {
                unsigned shift = 8 * (offset - 2);
                uint8_t status = pendingTx() >> shift;
                system[0x040 / 4] &= ~(0xffu << shift);
                return status;
            }
            case 4: case 5: {
                unsigned shift = 8 * (offset - 4);
                uint8_t status = pendingRx() >> shift;
                system[0x040 / 4] &= ~((0xffu << (shift + 15)) & 0xffff0000u);
                return status;
            }
            case 0x0a: {
                uint8_t status = pendingUsb();
                system[0x070 / 4] &= ~0xffu;
                return status;
            }
            default: return uint8_t(readCore(offset, 1));
        }
    }

    void mentorFifo(unsigned ep, unsigned size, bool write, uint32_t& value) {
        if (write) writeFifo(ep, size, value, false);
        else value = readFifo(ep, size, false);
    }

    bool mentorDmaEnabled(unsigned ep, bool transmit) const {
        return transmit ? (txcsr(ep) & 0x1000) != 0 : (rxcsr(ep) & 0x2000) != 0;
    }

    unsigned mentorDmaBytes(unsigned ep, bool transmit) const {
        if (!ep || ep >= endpoints.size() || !listening()) return 0;
        const auto& endpoint = endpoints[ep];
        if (!transmit) return endpoint.rxReady ? endpoint.rxSize - endpoint.rxCursor : 0;
        const unsigned packet = std::min(mentorPacketSize(ep, true), unsigned(endpoint.tx.size()));
        return endpoint.txReady || endpoint.txSize >= packet ? 0 : packet - endpoint.txSize;
    }

    unsigned mentorPacketSize(unsigned ep, bool transmit) const {
        return load(endpoints[ep].regs.data() + (transmit ? 0 : 4)) & 0x7ffu;
    }

    bool mentorDmaReceiveReady(unsigned ep) const { return listening() && endpoints[ep].rxReady; }
    const uint8_t* mentorDmaReceiveData(unsigned ep) const {
        const auto& endpoint = endpoints[ep];
        return endpoint.rx.data() + endpoint.rxCursor;
    }

    void mentorDmaReceive(unsigned ep, unsigned bytes, bool streaming) {
        auto& endpoint = endpoints[ep];
        endpoint.rxCursor += bytes;
        if (streaming && endpoint.rxCursor == endpoint.rxSize &&
            endpoint.rxSize == mentorPacketSize(ep, false) &&
            (load(endpoint.regs.data() + 6) & 0x8000)) {
            endpoint.rxReady = false;
            endpoint.rxSize = endpoint.rxCursor = 0;
            system[0x040 / 4] &= ~(1u << (15 + ep));
            signalHost();
        }
    }

    uint8_t* mentorDmaTransmitData(unsigned ep) {
        auto& endpoint = endpoints[ep];
        return endpoint.tx.data() + endpoint.txSize;
    }

    void mentorDmaTransmit(unsigned ep, unsigned bytes, bool streaming) {
        auto& endpoint = endpoints[ep];
        endpoint.txSize += bytes;
        if (streaming && endpoint.txSize == mentorPacketSize(ep, true) &&
            (load(endpoint.regs.data() + 2) & 0x8000)) {
            endpoint.txReady = true;
            signalHost();
        }
    }

    UsbDevicePort port() {
        static const UsbDevicePort::Operations ops{
            [](void* p) { return static_cast<Tusb6010*>(p)->busReset(); },
            [](void* p) { return static_cast<Tusb6010*>(p)->frame(); },
            [](void* p) { return static_cast<Tusb6010*>(p)->powered; },
            [](void* p) { return static_cast<Tusb6010*>(p)->listening(); },
            [](void* p) { return static_cast<Tusb6010*>(p)->sofWanted(); },
            [](void* p) { return static_cast<Tusb6010*>(p)->enableCount; },
            [](void* p) { return static_cast<Tusb6010*>(p)->common[0]; },
            [](void* p, void (*notify)(void*), void* context) {
                auto& self = *static_cast<Tusb6010*>(p);
                self.notify = notify;
                self.notifyContext = context;
            },
            [](void* p, const uint8_t* data) { return static_cast<Tusb6010*>(p)->setup(data); },
            [](void* p, const uint8_t* data, unsigned bytes) { return static_cast<Tusb6010*>(p)->out(0, data, bytes); },
            [](void* p, uint8_t* data, unsigned* bytes) { return static_cast<Tusb6010*>(p)->in(0, data, bytes, false); },
            [](void* p, uint8_t ep, const uint8_t* data, unsigned bytes) {
                return static_cast<Tusb6010*>(p)->out(ep, data, bytes);
            },
            [](void* p, uint8_t ep, uint8_t* data, unsigned* bytes) {
                return static_cast<Tusb6010*>(p)->in(ep & 0xf, data, bytes, false);
            },
            [](void* p, uint8_t ep, unsigned* bytes) {
                return static_cast<Tusb6010*>(p)->in(ep & 0xf, nullptr, bytes, true);
            },
        };
        return UsbDevicePort(this, ops);
    }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    enum Event : uint32_t {
        reset = 1 << 2, sof = 1 << 3, connect = 1 << 4, disconnect = 1 << 5, rx = 1 << 8, tx = 1 << 9,
        deviceReady = 1 << 12, idChanged = 1 << 14, vbusChanged = 1 << 15, otgTimeout = 1 << 16,
        coreEvent = 1 << 17, dmaDone = 1 << 24,
    };
    struct Endpoint {
        std::array<uint8_t, 16> regs{};
        std::array<uint8_t, 6> geometry{};
        std::array<uint8_t, 1024> rx{}, tx{};
        unsigned rxSize = 0, rxCursor = 0, txSize = 0;
        bool rxReady = false, txReady = false;
    };
    std::array<Endpoint, 16> endpoints{};
    std::array<uint8_t, 0x200> common{};
    std::array<uint32_t, 0x200 / 4> system{};
    uint32_t interfaceControl = 0, enableCount = 0;
    bool powered = false, cable = false;
    bool controlIn = false, controlDataEnd = false, controlStatusIn = false;
    static constexpr uint64_t hostFrameClocks = 330000;
    HostPeripheral host{};
    uint64_t clock = 0, nextHostFrame = UINT64_MAX, otgDeadline = UINT64_MAX;
    bool hostConnected = false;
    std::array<bool, 16> txToggle{}, rxToggle{};
    void (*notify)(void*) = nullptr;
    void* notifyContext = nullptr;

    static uint32_t load(const uint8_t* data, unsigned size = 2) {
        uint32_t value = 0;
        for (unsigned i = 0; i < size; ++i) value |= uint32_t(data[i]) << (i * 8);
        return value;
    }
    static void store(uint8_t* data, unsigned size, uint32_t value) {
        for (unsigned i = 0; i < size; ++i) data[i] = value >> (i * 8);
    }

    void signalHost() {
        if (notify) notify(notifyContext);
    }

    bool hostRunning() const { return powered && host.packet && (common[0x60] & 1); }
    bool listening() const {
        return powered && !host.packet && cable && (common[1] & 0x40);
    }
    bool sofWanted() const {
        return listening() && !(system[0x07c / 4] & sof) && (common[0x0b] & sof);
    }
    bool frame() {
        if (!listening()) return false;
        if (sofWanted()) system[0x070 / 4] |= sof;
        store(common.data() + 0xc, 2, (load(common.data() + 0xc) + 1) & 0x7ff);
        return true;
    }

    void resetCore() {
        endpoints = {};
        common = {};
        controlIn = controlDataEnd = controlStatusIn = false;
    }

    bool busReset() {
        if (!listening()) return false;
        common[0] = 0;
        controlDataEnd = controlStatusIn = false;
        for (auto& ep : endpoints) {
            ep.txReady = ep.rxReady = false;
            ep.txSize = ep.rxSize = ep.rxCursor = 0;
        }
        system[0x040 / 4] = 0;
        system[0x070 / 4] |= reset;
        return true;
    }

    uint8_t pendingUsb() const { return uint8_t(system[0x070 / 4]); }
    uint16_t pendingTx() const { return uint16_t(system[0x040 / 4]); }
    uint16_t pendingRx() const { return uint16_t((system[0x040 / 4] >> 15) & 0xfffe); }

    uint32_t irqStatus() const {
        const uint32_t pending = system[0x040 / 4] & ~system[0x04c / 4];
        const uint32_t epEvents = (pending & 0xffff ? tx : 0u) | (pending >> 16 ? rx : 0u);
        const uint32_t dmaEvent = system[0x050 / 4] & ~system[0x05c / 4] ? dmaDone : 0u;
        const uint32_t events = system[0x070 / 4] | epEvents | dmaEvent;
        return events | (events & 0x3ff ? coreEvent : 0u);
    }

    void endpointEvent(unsigned ep, bool send) {
        if (send || ep == 0) {
            if (load(common.data() + 6) & (1u << ep)) system[0x040 / 4] |= 1u << ep;
        } else if (load(common.data() + 8) & (1u << ep)) {
            system[0x040 / 4] |= 1u << (15 + ep);
        }
    }

    uint32_t readSystem(unsigned offset) const {
        switch (offset) {
            case 0x00c:
                if (host.packet) return (1u << 8) | (hostRunning() ? 0x71u : 0x80u);
                return (1u << 8) | (1u << 3) | (cable ? 0x70 : 0x80);
            case 0x014: case 0x038: case 0x080: case 0x100: return 0x30;
            case 0x070: return irqStatus();
            case 0x1d8: return 0xa596;
            case 0x1fc: return 2u << 17;
            default: return system[offset / 4];
        }
    }

    void writeSystem(unsigned offset, uint32_t value) {
        switch (offset) {
            case 0x010:
                system[offset / 4] = value;
                if (host.packet) otgDeadline = value >> 31 ? clock + hostFrameClocks : UINT64_MAX;
                break;
            case 0x028: system[0x020 / 4] &= ~value; break;
            case 0x044: system[0x040 / 4] |= value; break;
            case 0x048: system[0x040 / 4] &= ~value; break;
            case 0x054: system[0x050 / 4] |= value; break;
            case 0x058: system[0x050 / 4] &= ~value; break;
            case 0x064: system[0x060 / 4] |= value; break;
            case 0x068: system[0x060 / 4] &= ~value; break;
            case 0x074: system[0x070 / 4] |= value; break;
            case 0x078: system[0x070 / 4] &= ~value; break;
            default: system[offset / 4] = value; break;
        }
    }

    uint32_t& transferConfig(unsigned ep, bool write) {
        if (!ep) return system[0x108 / 4];
        return system[((write ? 0x10c : 0x14c) / 4) + ep - 1];
    }

    unsigned transferSize(unsigned ep, bool write) const {
        if (!ep) return system[0x108 / 4] & 0x7f;
        return system[((write ? 0x10c : 0x14c) / 4) + ep - 1] & 0x7fffffff;
    }

    void writeFifo(unsigned ep, unsigned size, uint32_t value, bool metered = true) {
        auto& endpoint = endpoints[ep];
        const unsigned bytes = std::min({size, metered ? transferSize(ep, true) : size, unsigned(endpoint.tx.size()) - endpoint.txSize});
        store(endpoint.tx.data() + endpoint.txSize, bytes, value);
        endpoint.txSize += bytes;
        if (metered) transferConfig(ep, true) -= bytes;
    }

    uint32_t readFifo(unsigned ep, unsigned size, bool metered = true) {
        auto& endpoint = endpoints[ep];
        const unsigned bytes = std::min({size, metered ? transferSize(ep, false) : size, endpoint.rxSize - endpoint.rxCursor});
        const uint32_t value = load(endpoint.rx.data() + endpoint.rxCursor, bytes);
        endpoint.rxCursor += bytes;
        if (metered) transferConfig(ep, false) -= bytes;
        return value;
    }

    uint16_t txcsr(unsigned index) const {
        const auto& ep = endpoints[index];
        uint16_t value = load(ep.regs.data() + 2);
        if (index == 0) return value | (ep.rxReady ? 1 : 0) | (ep.txReady ? 2 : 0);
        return value | (ep.txReady ? 1 : 0) | (ep.txSize ? 2 : 0);
    }
    uint16_t rxcsr(unsigned index) const {
        const auto& ep = endpoints[index];
        return load(ep.regs.data() + 6) | (ep.rxReady ? 1 : 0);
    }

    uint32_t readCore(unsigned offset, unsigned size) {
        const unsigned index = common[0x0e] & 15;
        auto& ep = endpoints[index];
        if (offset == 0x60 && size <= 2) {
            if (host.packet) return (common[0x60] & 3) | 0x44 | (hostRunning() ? 0x18 : 0);
            return (common[0x60] & 3) | 0x80 | (cable ? 0x18 : 0);
        }
        if (offset >= 0x62 && offset + size <= 0x68) return load(ep.geometry.data() + offset - 0x62, size);
        if (offset < 0x10 || offset + size > 0x20) return load(common.data() + offset, size);
        if (offset == 0x12 && size == 2) return txcsr(index);
        if (offset == 0x16 && size == 2) return rxcsr(index);
        if (offset == 0x18 && size <= 2) return ep.rxSize;
        if (!index && offset == 0x1e && size == 2) return 0x4600;
        if (!index && offset == 0x1f && size == 1) return 0x46;
        return load(ep.regs.data() + offset - 0x10, size);
    }

    void writeCore(unsigned offset, unsigned size, uint32_t value) {
        const unsigned index = common[0x0e] & 15;
        auto& ep = endpoints[index];
        if ((offset == 1 && size == 1) || (offset == 0 && size == 2)) {
            const bool wasListening = listening();
            if (size == 2) {
                common[0] = value;
                value >>= 8;
            }
            const bool resetDevice = hostRunning() && (value & 8) && !(common[1] & 8);
            common[1] = value & ~0x10u;
            if (resetDevice && host.reset) {
                host.reset(host.context);
                txToggle.fill(false);
                rxToggle.fill(false);
            }
            if (!wasListening && listening()) ++enableCount;
            if (wasListening != listening()) signalHost();
        } else if (offset >= 0x62 && offset + size <= 0x68) {
            store(ep.geometry.data() + offset - 0x62, size, value);
        } else if (offset < 0x10 || offset + size > 0x20) {
            store(common.data() + offset, size, value);
        } else if (host.packet && (offset == 0x12 || offset == 0x16) && size == 2) {
            writeHostCsr(index, offset, value);
        } else if (offset == 0x12 && size == 2) {
            if (!index) {
                if (value & 0x40) ep.rxReady = false;
                if (value & 0x100) {
                    ep.rxReady = ep.txReady = false;
                    ep.txSize = ep.rxSize = ep.rxCursor = 0;
                }
                if (value & 2) ep.txReady = true;
                if (value & 8) {
                    controlDataEnd = true;
                    controlStatusIn = !controlIn;
                }
                store(ep.regs.data() + 2, 2, (value & 0x20) ? 0x24 : (value & txcsr(0) & 4));
            } else {
                if (value & 8) { ep.txSize = 0; ep.txReady = false; }
                if (value & 1) ep.txReady = true;
                constexpr unsigned statusBits = 0xa4;
                const auto status = load(ep.regs.data() + 2) & value & statusBits;
                store(ep.regs.data() + 2, 2, (value & ~(0x4b | statusBits)) | status);
            }
            signalHost();
        } else if (offset == 0x16 && size == 2) {
            if (!(value & 1) || (value & 0x10)) ep.rxReady = false;
            constexpr unsigned statusBits = 0x44;
            const auto status = load(ep.regs.data() + 6) & value & statusBits;
            store(ep.regs.data() + 6, 2, (value & ~(0x93 | statusBits)) | status);
            signalHost();
        } else {
            store(ep.regs.data() + offset - 0x10, size, value);
        }
    }

    void writeHostCsr(unsigned index, unsigned offset, uint16_t value) {
        auto& ep = endpoints[index];
        if (offset == 0x12) {
            if ((!index && (value & 0x100)) || (index && (value & 8))) {
                ep.txSize = 0;
                ep.txReady = false;
            }
            if (!index && !(value & 1)) ep.rxReady = false;
            if (index && (value & 0x40)) txToggle[index] = false;
            if (index && (value & 0x200)) txToggle[index] = (value & 0x100) != 0;
            if (value & (index ? 1 : 2)) ep.txReady = true;
        } else {
            if (!(value & 1) || (value & 0x10)) ep.rxReady = false;
            if (value & 0x80) rxToggle[index] = false;
            if (value & 0x400) rxToggle[index] = (value & 0x200) != 0;
        }
        auto* reg = ep.regs.data() + offset - 0x10;
        const unsigned sticky = offset == 0x16 ? 0x4c : index ? 0xa4 : 0x94;
        const unsigned commandBits = offset == 0x16 ? 0x691 : index ? 0x34b : 0xd03;
        const unsigned status = load(reg) & value & sticky;
        store(reg, 2, (value & ~(sticky | commandBits)) | status);
    }

    bool serviceHost(unsigned index) {
        auto& ep = endpoints[index];
        auto* tx = ep.regs.data() + 2;
        auto* rx = ep.regs.data() + 6;
        const unsigned txFlags = load(tx);
        const unsigned rxFlags = load(rx);
        const bool send = ep.txReady;
        const bool receive = !send && !ep.rxReady && ((index ? rxFlags : txFlags) & 0x20);
        if (!send && !receive) return false;
        const unsigned endpoint = index ? (ep.regs[send ? 0xa : 0xc] & 15) : 0;
        const unsigned address = common[0x80 + index * 8 + (receive && index ? 4 : 0)] & 0x7f;
        const unsigned pid = send ? (!index && (txFlags & 8) ? 0 : 1) : 2;
        // Frond's full-speed peripherals advertise an eight-byte control endpoint.
        const unsigned maxPacket = index ? std::clamp<unsigned>(load(ep.regs.data() + 4) & 0x7ff, 1, 64) : 8;
        const unsigned bytes = send ? std::min(ep.txSize, 64u) : (!index && (txFlags & 0x40) ? 0 : maxPacket);
        const int result = host.packet(host.context, address, endpoint, pid, send ? txToggle[index] : rxToggle[index],
                                       send ? ep.tx.data() : ep.rx.data(), bytes);
        if (result == -1) return false; // NAK, try again on the next frame.
        static const bool trace = std::getenv("FROND_MAEMO_USB_LOG") != nullptr;
        if (trace) {
            std::fprintf(stderr, "USB MUSB ep=%u target=%u:%u pid=%u len=%u result=%d tx=%04x rx=%04x",
                         index, address, endpoint, pid, bytes, result, txFlags, rxFlags);
            if (pid == 0 && bytes == 8) for (unsigned i = 0; i < 8; ++i)
                std::fprintf(stderr, " %02x", ep.tx[i]);
            std::fputc('\n', stderr);
        }
        if (send) {
            unsigned status = txFlags & ~(index ? 1u : 0x4au);
            ep.txReady = false;
            if (result >= 0) {
                if (pid == 0) rxToggle[index] = true;
                txToggle[index] = !txToggle[index];
                ep.txSize = 0;
            } else status |= result == -2 ? (index ? 0x20 : 4) : (index ? 4 : 0x10);
            store(tx, 2, status);
            endpointEvent(index, true);
        } else {
            unsigned status = (index ? rxFlags : txFlags) & ~0x60u;
            if (result >= 0 && unsigned(result) <= bytes) {
                rxToggle[index] = !rxToggle[index];
                ep.rxSize = result;
                ep.rxCursor = 0;
                ep.rxReady = true;
            } else status |= result == -2 ? (index ? 0x40 : 4) : (index ? 4 : 0x10);
            store(index ? rx : tx, 2, status);
            endpointEvent(index, false);
        }
        return index && receive && ep.rxReady && (rxFlags & 0x2000);
    }

    UsbPacketResult setup(const uint8_t* data) {
        if (!listening()) return UsbPacketResult::Disabled;
        auto& ep = endpoints[0];
        if (ep.rxReady) return UsbPacketResult::Nak;
        ep.txReady = false;
        ep.txSize = 0;
        ep.regs[2] = 0;
        controlIn = (data[0] & 0x80) && (data[6] || data[7]);
        controlDataEnd = controlStatusIn = false;
        return out(0, data, 8);
    }

    UsbPacketResult out(unsigned index, const uint8_t* data, unsigned bytes) {
        if (!listening() || index >= endpoints.size()) return UsbPacketResult::Disabled;
        auto& ep = endpoints[index];
        if (index && (rxcsr(index) & 0x20)) {
            ep.regs[6] |= 0x40;
            endpointEvent(index, false);
            return UsbPacketResult::Stall;
        }
        if (!index && (txcsr(0) & 0x20)) return UsbPacketResult::Stall;
        if (index && !load(ep.regs.data() + 4)) return UsbPacketResult::Nak;
        if (ep.rxReady || bytes > ep.rx.size()) return UsbPacketResult::Nak;
        if (!index && controlIn && !bytes) {
            if (!controlDataEnd || ep.txReady) return UsbPacketResult::Nak;
            controlDataEnd = false;
        } else {
            if (bytes) std::memcpy(ep.rx.data(), data, bytes);
            ep.rxSize = bytes;
            ep.rxCursor = 0;
            ep.rxReady = true;
        }
        endpointEvent(index, false);
        return UsbPacketResult::Ack;
    }

    UsbPacketResult in(unsigned index, uint8_t* data, unsigned* bytes, bool peek) {
        if (!listening() || index >= endpoints.size()) return UsbPacketResult::Disabled;
        auto& ep = endpoints[index];
        if (txcsr(index) & (index ? 0x10 : 0x20)) {
            if (index && !peek) {
                ep.regs[2] |= 0x20;
                endpointEvent(index, true);
            }
            return UsbPacketResult::Stall;
        }
        const bool status = !index && controlStatusIn;
        if (!status && !ep.txReady) return UsbPacketResult::Nak;
        if (peek) {
            *bytes = ep.txSize;
            return UsbPacketResult::Ack;
        }
        if (*bytes < ep.txSize) return UsbPacketResult::Nak;
        if (ep.txSize) std::memcpy(data, ep.tx.data(), ep.txSize);
        *bytes = ep.txSize;
        ep.txSize = 0;
        ep.txReady = false;
        if (status) controlStatusIn = controlDataEnd = false;
        // The control IRQ for a final IN packet is raised when the host acknowledges it.
        if (index || !controlIn || !controlDataEnd) endpointEvent(index, true);
        return UsbPacketResult::Ack;
    }
};

#endif
