// OMAP1510 USB function controller, with programmed I/O for control and bulk endpoints.
struct OmapUsbDevice {
    static constexpr unsigned endpointCount = 16;
    static constexpr unsigned packetCapacity = 64;
    static constexpr uint16_t setupSelect = 1u << 6, fifoSelect = 1u << 5, directionIn = 1u << 4;
    static constexpr uint16_t configLock = 1u << 8, dataEndian = 1u << 7, nakEnable = 1u << 4,
                              autoDecodeDisable = 1u << 3, pullup = 1u;
    static constexpr uint16_t irqFrame = 1u << 7, irqOut = 1u << 5, irqIn = 1u << 4,
                              irqState = 1u << 3, irqSetup = 1u << 2, irqOut0 = 1u << 1, irqIn0 = 1u;
    static constexpr uint16_t irqControl = irqSetup | irqOut0 | irqIn0;
    static constexpr uint16_t irqMask = irqFrame | irqOut | irqIn | irqState | irqIn0;
    static constexpr uint16_t configured = 1u << 3, addressed = 1u << 2, defaultState = 1u << 1,
                              attached = 1u, busReset = 1u << 5;

    struct Fifo {
        std::array<uint8_t, packetCapacity> data{};
        uint8_t size = 0, cursor = 0, handshake = 0;
        bool enabled = false, halted = false;

        void clear() {
            size = cursor = handshake = 0;
            enabled = false;
        }

        uint8_t pop() { return cursor < size ? data[cursor++] : 0; }

        uint16_t status(unsigned limit) const {
            return uint16_t((halted ? 0x40 : 0) | handshake | (enabled ? 4 : 0) |
                            (cursor == size ? 2 : 0) | (size - cursor == int(limit) && limit ? 1 : 0));
        }

        template <class H> void state(H& h) {
            h.DoBuffer(data.data(), data.size()).Do8(size).Do8(cursor).Do8(handshake)
                .DoBool(enabled).DoBool(halted);
        }

        bool valid() const {
            return size <= data.size() && cursor <= size &&
                   (handshake == 0 || handshake == 8 || handshake == 16 || handshake == 32);
        }
    };

    // Multiple endpoint IRQs in the same direction are acknowledged in arrival order.
    struct IrqQueue {
        std::array<uint8_t, endpointCount - 1> entries{};
        uint8_t size = 0;

        unsigned first() const { return size ? entries[0] : 0; }
        void push(unsigned ep) {
            if (size < entries.size() && std::find(entries.begin(), entries.begin() + size, ep) ==
                                             entries.begin() + size)
                entries[size++] = ep;
        }
        void pop() {
            if (!size) return;
            std::move(entries.begin() + 1, entries.begin() + size, entries.begin());
            entries[--size] = 0;
        }
        template <class H> void state(H& h) {
            h.DoBuffer(entries.data(), entries.size()).Do8(size);
        }
        bool valid() const {
            return size <= entries.size() &&
                   std::all_of(entries.begin(), entries.begin() + size,
                               [](unsigned ep) { return ep > 0 && ep < endpointCount; });
        }
    };

    std::array<Fifo, endpointCount> input{}, output{};
    std::array<uint16_t, endpointCount> txConfig{}, rxConfig{};
    std::array<uint8_t, 8> setupData{};
    IrqQueue inIrqs{}, outIrqs{};
    uint16_t selection = 0, systemConfig = 0, irqEnable = 0, irqStatus = 0;
    uint16_t deviceStatus = 0, frameNumber = 0;
    uint8_t setupCursor = 0, deviceAddress = 0, nextAddress = 0xff;
    bool clockOn = false, vbus = false, attachOnVbus = false;
    uint32_t enableCount = 0;
    void (*notify)(void*) = nullptr;
    void* notifyContext = nullptr;
    void (*resetStarted)(void*) = nullptr;
    void* resetContext = nullptr;

    bool enabled() const { return (systemConfig & pullup) && (systemConfig & configLock); }
    bool listening() const { return enabled() && clockOn && vbus; }
    bool generalIrq() const {
        // The device state interrupt uses the interface clock, including on detach.
        return ((clockOn || attachOnVbus) && (irqEnable & irqStatus & irqState)) ||
               (clockOn && (irqEnable & irqIn0) && (irqStatus & irqControl));
    }
    bool nonIsoIrq() const { return clockOn && (irqEnable & irqStatus & (irqOut | irqIn)); }
    bool isoIrq() const { return clockOn && (irqEnable & irqStatus & irqFrame); }

    void poke() const { if (notify) notify(notifyContext); }

    void changeState(uint16_t state) {
        if (deviceStatus == state) return;
        deviceStatus = state;
        irqStatus |= irqState;
    }

    void clearBus() {
        input = {};
        output = {};
        inIrqs = {};
        outIrqs = {};
        irqStatus &= irqState;
        setupCursor = deviceAddress = 0;
        nextAddress = 0xff;
        selection = frameNumber = 0;
    }

    void linkChanged(bool wasListening) {
        const bool present = listening();
        const bool busAttached = attachOnVbus ? vbus : present;
        if (wasListening != present) {
            if (present) ++enableCount;
            else clearBus();
            changeState(busAttached ? attached : 0);
            poke();
        } else if (attachOnVbus && busAttached != bool(deviceStatus & attached)) {
            changeState(busAttached ? attached : 0);
            poke();
        }
    }

    void setConnection(bool clock, bool power) {
        const bool wasListening = listening();
        clockOn = clock;
        vbus = power;
        linkChanged(wasListening);
    }

    bool hostReset() {
        if (!listening()) return false;
        clearBus();
        irqEnable &= irqState;
        if (resetStarted) {
            changeState(attached | busReset);
            resetStarted(resetContext);
        } else {
            finishReset();
        }
        irqStatus |= irqState;
        return true;
    }

    void finishReset() {
        if (!listening() || (resetStarted && !(deviceStatus & busReset))) return;
        output[0].enabled = true;
        changeState(attached | defaultState);
    }

    bool hostFrame() {
        if (!listening()) return false;
        frameNumber = ((frameNumber + 1) & 0x7ff) | 0x1800;
        irqStatus |= irqFrame;
        return true;
    }

    unsigned packetSize(unsigned ep, bool in) const {
        const uint16_t config = !ep ? rxConfig[0] : (in ? txConfig[ep] : rxConfig[ep]);
        if (ep && (!(config & 0x8000) || (config & 0x0800))) return 0;
        return std::min<unsigned>(8u << ((config >> 12) & 7), packetCapacity);
    }

    Fifo& selectedFifo() {
        return (selection & directionIn ? input : output)[selection & 15];
    }

    void setSelection(uint16_t value) {
        if ((selection & fifoSelect) && (value & 0x3f) != selection)
            selectedFifo().handshake = 0;
        selection = value & 0x7f;
        if (selection & setupSelect) irqStatus &= ~irqSetup;
    }

    uint32_t dataAccess(unsigned size, bool write, uint32_t value) {
        const unsigned bytes = std::min(size, 2u);
        const bool bigEndian = (systemConfig & dataEndian) && bytes == 2;
        if (selection & setupSelect) {
            if (write) return 0;
            value = 0;
            for (unsigned i = 0; i < bytes && setupCursor < setupData.size(); ++i)
                value |= uint32_t(setupData[setupCursor++]) << (8 * (bigEndian ? 1 - i : i));
            return value;
        }
        if (!(selection & fifoSelect)) return 0;
        auto& fifo = selectedFifo();
        const bool in = selection & directionIn;
        const unsigned capacity = packetSize(selection & 15, in);
        if (write && in && !fifo.enabled) {
            for (unsigned i = 0; i < bytes && fifo.size < capacity; ++i)
                fifo.data[fifo.size++] = value >> (8 * (bigEndian ? 1 - i : i));
        } else if (!write && !in) {
            value = 0;
            for (unsigned i = 0; i < bytes; ++i)
                value |= uint32_t(fifo.pop()) << (8 * (bigEndian ? 1 - i : i));
        }
        return value;
    }

    void writeControl(uint16_t value) {
        auto& fifo = selectedFifo();
        const bool in = selection & directionIn;
        if (value & 3) fifo.clear();
        if (value & 1) fifo.halted = false;
        if (value & 0x40) fifo.halted = true;
        if (value & 0x80) fifo.halted = false;
        if (value & 4) {
            if (!in) fifo.size = fifo.cursor = 0;
            fifo.enabled = true;
        }
        poke();
    }

    void writeSystemCommand(uint16_t value) {
        if (value & 0x20) input[0].halted = output[0].halted = true;
        if (value & 8) changeState(deviceStatus | configured);
        if (value & 4) changeState(deviceStatus & ~configured);
        poke();
    }

    void clearIrqs(uint16_t value) {
        irqStatus &= ~(value & ~irqSetup);
        if (value & irqOut) outIrqs.pop();
        if (value & irqIn) inIrqs.pop();
        if (outIrqs.first()) irqStatus |= irqOut;
        if (inIrqs.first()) irqStatus |= irqIn;
    }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if ((offset & 3) || (size != 1 && size != 2 && size != 4)) return false;
        if (offset >= 0x80 && offset <= 0xfc) {
            const bool in = offset >= 0xc0;
            const unsigned ep = (offset - (in ? 0xc0 : 0x80)) / 4;
            if (in && !ep) {
                if (!write) value = 0;
            } else if (!write || !(systemConfig & configLock)) {
                readWrite((in ? txConfig : rxConfig)[ep], write, value);
            }
            return true;
        }

        switch (offset) {
            case 0x00:
                if (!write) value = 0x21;
                return true;
            case 0x04:
                if (write) setSelection(value);
                else value = selection;
                return true;
            case 0x08:
                value = dataAccess(size, write, value);
                return true;
            case 0x0c:
                if (write) writeControl(value);
                else value = 0;
                return true;
            case 0x10:
                if (!write) value = selectedFifo().status(packetSize(selection & 15, selection & directionIn));
                return true;
            case 0x14:
                if (!write) value = selectedFifo().size - selectedFifo().cursor;
                return true;
            case 0x18:
                if (write) {
                    const bool wasListening = listening();
                    systemConfig = value & 0x1df;
                    linkChanged(wasListening);
                } else value = systemConfig;
                return true;
            case 0x1c:
                if (write) writeSystemCommand(value);
                else value = 0;
                return true;
            case 0x20:
                if (!write) value = deviceStatus;
                return true;
            case 0x24:
                if (!write) value = frameNumber;
                return true;
            case 0x28:
                if (write) {
                    irqEnable = value & irqMask;
                    poke();
                } else value = irqEnable;
                return true;
            case 0x2c:
                if (!write) value = 0;  // DMA interrupt enables are unused by the Palm driver.
                return true;
            case 0x30:
                if (write) clearIrqs(value);
                else value = irqStatus;
                return true;
            case 0x34:
                if (!write) value = outIrqs.first() << 8 | inIrqs.first();
                return true;
            case 0x38:
                if (!write) value = 0;
                return true;
        }
        return false;
    }

    void complete(unsigned ep, bool in, UsbPacketResult result) {
        auto& fifo = (in ? input : output)[ep];
        if (result == UsbPacketResult::Nak && !(systemConfig & nakEnable)) return;
        fifo.handshake = result == UsbPacketResult::Ack ? 8 : result == UsbPacketResult::Nak ? 16 : 32;
        if (ep) (in ? inIrqs : outIrqs).push(ep);
        irqStatus |= ep ? (in ? irqIn : irqOut) : (in ? irqIn0 : irqOut0);
    }

    UsbPacketResult setup(const uint8_t* data) {
        if (!listening()) return UsbPacketResult::Disabled;
        input[0] = {};
        output[0] = {};
        irqStatus &= ~irqControl;
        setupCursor = 0;
        nextAddress = 0xff;

        // The hardware answers SET_ADDRESS and latches it after the status packet.
        if (!(systemConfig & autoDecodeDisable) && data[0] == 0 && data[1] == 5 &&
            data[2] <= 127 && !data[3] && !data[4] && !data[5] && !data[6] && !data[7]) {
            nextAddress = data[2];
            input[0].enabled = true;
        } else {
            std::copy_n(data, setupData.size(), setupData.begin());
            irqStatus |= irqSetup;
        }
        return UsbPacketResult::Ack;
    }

    UsbPacketResult outResult(unsigned ep, unsigned size) const {
        if (!listening()) return UsbPacketResult::Disabled;
        const auto capacity = packetSize(ep, false);
        if (ep && (!(deviceStatus & configured) || !capacity)) return UsbPacketResult::Timeout;
        if (output[ep].halted) return UsbPacketResult::Stall;
        if (size > capacity) return UsbPacketResult::Timeout;
        return output[ep].enabled ? UsbPacketResult::Ack : UsbPacketResult::Nak;
    }

    UsbPacketResult out(unsigned ep, const uint8_t* data, unsigned size) {
        const auto result = outResult(ep, size);
        if (result == UsbPacketResult::Ack) {
            auto& fifo = output[ep];
            if (size) std::copy_n(data, size, fifo.data.begin());
            fifo.size = size;
            fifo.cursor = 0;
            fifo.enabled = false;
        }
        if (result == UsbPacketResult::Ack || result == UsbPacketResult::Nak || result == UsbPacketResult::Stall)
            complete(ep, false, result);
        return result;
    }

    UsbPacketResult peekIn(unsigned ep, unsigned* size) const {
        if (!listening()) return UsbPacketResult::Disabled;
        if (ep && (!(deviceStatus & configured) || !packetSize(ep, true))) return UsbPacketResult::Timeout;
        const auto& fifo = input[ep];
        if (fifo.halted) return UsbPacketResult::Stall;
        if (!fifo.enabled) return UsbPacketResult::Nak;
        *size = fifo.size;
        return UsbPacketResult::Ack;
    }

    UsbPacketResult in(unsigned ep, uint8_t* data, unsigned* size) {
        const auto result = peekIn(ep, size);
        if (result == UsbPacketResult::Ack) {
            auto& fifo = input[ep];
            std::copy_n(fifo.data.begin(), *size, data);
            fifo.clear();
            if (!ep && nextAddress != 0xff) {
                deviceAddress = nextAddress;
                nextAddress = 0xff;
                changeState(attached | defaultState | (deviceAddress ? addressed : 0));
                return result;
            }
        }
        if (result == UsbPacketResult::Ack || result == UsbPacketResult::Nak || result == UsbPacketResult::Stall)
            complete(ep, true, result);
        return result;
    }

    UsbDevicePort port() {
        static const UsbDevicePort::Operations operations{
            [](void* p) { return static_cast<OmapUsbDevice*>(p)->hostReset(); },
            [](void* p) { return static_cast<OmapUsbDevice*>(p)->hostFrame(); },
            [](void* p) { return static_cast<OmapUsbDevice*>(p)->enabled(); },
            [](void* p) { return static_cast<OmapUsbDevice*>(p)->listening(); },
            [](void* p) { return bool(static_cast<OmapUsbDevice*>(p)->irqEnable & irqFrame); },
            [](void* p) { return static_cast<OmapUsbDevice*>(p)->enableCount; },
            [](void* p) { return static_cast<OmapUsbDevice*>(p)->deviceAddress; },
            [](void* p, void (*callback)(void*), void* context) {
                auto& usb = *static_cast<OmapUsbDevice*>(p);
                usb.notify = callback;
                usb.notifyContext = context;
            },
            [](void* p, const uint8_t* data) { return static_cast<OmapUsbDevice*>(p)->setup(data); },
            [](void* p, const uint8_t* data, unsigned size) {
                return static_cast<OmapUsbDevice*>(p)->out(0, data, size);
            },
            [](void* p, uint8_t* data, unsigned* size) {
                return static_cast<OmapUsbDevice*>(p)->in(0, data, size);
            },
            [](void* p, uint8_t ep, const uint8_t* data, unsigned size) {
                return static_cast<OmapUsbDevice*>(p)->out(ep & 15, data, size);
            },
            [](void* p, uint8_t ep, uint8_t* data, unsigned* size) {
                return static_cast<OmapUsbDevice*>(p)->in(ep & 15, data, size);
            },
            [](void* p, uint8_t ep, unsigned* size) {
                return static_cast<OmapUsbDevice*>(p)->peekIn(ep & 15, size);
            },
            [](void* p, uint8_t ep, unsigned size) {
                return static_cast<OmapUsbDevice*>(p)->outResult(ep & 15, size) != UsbPacketResult::Nak;
            },
        };
        return UsbDevicePort(this, operations);
    }

    template <class H> void state(H& h) {
        for (auto& fifo : input) fifo.state(h);
        for (auto& fifo : output) fifo.state(h);
        for (auto& config : txConfig) h.Do16(config);
        for (auto& config : rxConfig) h.Do16(config);
        h.DoBuffer(setupData.data(), setupData.size());
        inIrqs.state(h);
        outIrqs.state(h);
        h.Do16(selection).Do16(systemConfig).Do16(irqEnable).Do16(irqStatus)
            .Do16(deviceStatus).Do16(frameNumber).Do8(setupCursor).Do8(deviceAddress).Do8(nextAddress)
            .DoBool(clockOn).DoBool(vbus).Do32(enableCount);
    }

    bool valid() const {
        const auto validFifo = [](const Fifo& fifo) { return fifo.valid(); };
        return selection <= 0x7f && setupCursor <= setupData.size() &&
               deviceAddress < 128 && (nextAddress < 128 || nextAddress == 0xff) &&
               inIrqs.valid() && outIrqs.valid() && std::all_of(input.begin(), input.end(), validFifo) &&
               std::all_of(output.begin(), output.end(), validFifo);
    }
};
