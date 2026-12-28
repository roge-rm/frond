struct OmapUart {
    explicit OmapUart(uint32_t frequency, bool sirStatusIrqs = false)
        : cpuFrequency(frequency), sirStatusIrqs(sirStatusIrqs) {}

    struct Fifo {
        std::array<uint8_t, 64> bytes{};
        uint8_t head = 0, count = 0;

        bool empty() const { return count == 0; }
        void clear() { head = count = 0; }
        void push(uint8_t byte) {
            if (count < bytes.size()) {
                bytes[(head + count) % bytes.size()] = byte;
                ++count;
            }
        }
        uint8_t pop() {
            if (empty()) return 0;
            const uint8_t byte = bytes[head];
            head = (head + 1) % bytes.size();
            --count;
            return byte;
        }
        template <class Helper>
        void state(Helper& h) {
            h.DoBuffer(bytes.data(), bytes.size());
            h.Do8(head).Do8(count);
        }
        bool valid() const { return head < bytes.size() && count <= bytes.size(); }
    };

    static constexpr size_t maxFrame = frondIr::SirUnwrapper::maxFrame;
    std::array<uint8_t, 24> registers{};
    uint8_t divisorLow = 0, divisorHigh = 0, enhanced = 0, fifoControl = 0;
    uint8_t tcr = 0, tlr = 0, modem = 0, modemDelta = 0;
    Fifo rx, tx;
    std::array<uint8_t, maxFrame> irRx{}, irTx{};
    uint16_t irRxPos = 0, irRxCount = 0, irTxCount = 0, irWirePos = 0;
    uint8_t frameBofs = 0;
    frondIr::Bytes irEncoded;
    bool irEof = false, irEofPending = false, irLastRead = false, sirStarted = false;
    bool irTxDone = false;
    uint64_t txAt = 0, rxAt = 0;
    uint32_t cpuFrequency;
    bool sirStatusIrqs;
    frondIr::SirUnwrapper wire;

    bool sir() const { return (registers[8] & 7) == 1; }
    bool loopback() const { return registers[4] & 0x10; }
    bool rts() const { return registers[4] & 2; }
    bool dtr() const { return registers[4] & 1; }

    unsigned baud(bool fastClock) const {
        const unsigned divisor = divisorLow | unsigned(divisorHigh & 0x3f) << 8;
        const unsigned mode = registers[8] & 7;
        if (!divisor || (mode != 0 && mode != 1 && mode != 3)) return 0;
        // OSC_12M_SEL selects the standard-rate prescaler on the 12/48 MHz port clock.
        const unsigned clock = (registers[19] & 1 ? 1843200 : 12000000) * (fastClock ? 4 : 1);
        const unsigned sample = mode == 3 ? 13 : 16;
        return clock / (sample * divisor);
    }

    uint64_t byteCycles(unsigned speed) const {
        const unsigned lcr = registers[3];
        const unsigned bits = sir() ? 10 : 7 + (lcr & 3) + bool(lcr & 4) + bool(lcr & 8);
        return (uint64_t(cpuFrequency) * bits + speed - 1) / speed;
    }

    unsigned capacity() const { return fifoControl & 1 ? 64 : 1; }
    bool takesInput() const { return rx.count < capacity(); }
    bool takesSirFrame() const {
        return irRxPos == irRxCount && !(registers[15] & 0x20) && (!sirStatusIrqs || !irEof);
    }
    bool sirDmaEnabled() const {
        const auto control = registers[16];
        return control & 1 ? (control & 6) == 2 : fifoControl & 8;
    }

    uint8_t modemLines() const {
        if (!loopback()) return modem;
        return (rts() ? hostUartCts : 0) | (dtr() ? hostUartDsr : 0) |
            (registers[4] & 4 ? hostUartRi : 0) | (registers[4] & 8 ? hostUartDcd : 0);
    }

    void setModem(uint8_t lines) {
        const auto previous = modemLines();
        modem = lines & 0xf0;
        modemDelta |= (previous ^ modemLines()) >> 4;
    }

    uint8_t lineStatus() const {
        if (sir())
            return (irRxPos == irRxCount ? 1 : 0) | (!irEof ? 2 : 0) |
                   (irLastRead ? 0x20 : 0) | (!txAt ? 0x80 : 0);
        return (!rx.empty() ? 1 : 0) | (tx.empty() ? 0x20 : 0) |
               (!txAt && tx.empty() ? 0x40 : 0);
    }

    uint8_t readLineStatus() {
        const auto status = lineStatus();
        irLastRead = false;
        return status;
    }

    uint8_t interruptId() const {
        unsigned flags = registers[1];
        if (sir()) {
            // Helen's driver uses the last-byte interrupt to finish a transmitted frame as well.
            const bool lastByte = sirStatusIrqs && (irLastRead || irTxDone);
            return flags & ((irRxPos < irRxCount ? 1 : 0) | (irEofPending ? 0x80 : 0) | (lastByte ? 4 : 0));
        }
        if (flags & 1 && !rx.empty()) return 4;
        if (flags & 2 && tx.empty()) return 2;
        if (flags & 8 && modemDelta) return 0;
        return 1;
    }

    bool irq() const {
        if (!baud(false)) return false;
        const auto id = interruptId();
        return sir() ? id != 0 : !(id & 1);
    }

    void arm(uint64_t now, bool fastClock, bool receive) {
        const unsigned speed = baud(fastClock);
        if (!speed) return;
        if (!sir() && !txAt && !tx.empty() && (!(enhanced & 0x80) || (modemLines() & hostUartCts)))
            txAt = now + byteCycles(speed);
        if (receive && !rxAt && (sir() ? takesSirFrame() : takesInput()))
            rxAt = now + (sir() ? 1 : byteCycles(speed));
    }

    void clearRx() {
        rx.clear();
        irRxPos = irRxCount = 0;
        irEof = irEofPending = irLastRead = false;
    }

    uint8_t readRx() {
        if (!sir()) return rx.pop();
        if (irRxPos == irRxCount) return 0;
        const auto byte = irRx[irRxPos++];
        irLastRead = irRxPos == irRxCount;
        return byte;
    }

    void startSir(uint64_t now, unsigned speed) {
        const size_t length = registers[10] | unsigned(registers[11] & 0x1f) << 8;
        if (!speed || length < 2 || length > maxFrame || irTxCount != length || txAt) return;
        frameBofs = registers[18] - 1;
        irWirePos = 0;
        irTxDone = false;
        irEncoded.clear();
        txAt = now + byteCycles(speed);
    }

    void endSir() {
        irTxCount = irWirePos = 0;
        irEncoded.clear();
        sirStarted = false;
    }

    uint64_t deadline() const {
        return std::min(txAt ? txAt : UINT64_MAX, rxAt ? rxAt : UINT64_MAX);
    }

    void tick(uint64_t now, bool fastClock, const SerialHostHooks* peer) {
        const unsigned speed = baud(fastClock);
        if (!speed) { txAt = rxAt = 0; return; }
        if (txAt && now >= txAt) {
            const auto sentAt = txAt;
            txAt = 0;
            if (sir()) {
                if (irEncoded.empty()) frondIr::SirWrap(irTx.data(), irTxCount, frameBofs, irEncoded);
                if (irWirePos < irEncoded.size()) {
                    if (peer && peer->write) peer->write(irEncoded[irWirePos], peer->context);
                    ++irWirePos;
                }
                if (irWirePos < irEncoded.size()) txAt = sentAt + byteCycles(speed);
                else {
                    endSir();
                    irTxDone = sirStatusIrqs;
                }
            } else if (!tx.empty()) {
                const uint8_t byte = tx.pop();
                if (loopback()) {
                    if (rx.count < capacity()) rx.push(byte);
                } else if (peer && peer->write) peer->write(byte, peer->context);
                arm(sentAt, fastClock, false);
            }
        }
        if (!rxAt || now < rxAt) return;
        const auto receivedAt = rxAt;
        rxAt = 0;
        if (loopback() || !peer || !peer->read || (peer->pending && !peer->pending(peer->context))) return;
        if (!(sir() ? takesSirFrame() : takesInput())) return;
        if (sir()) {
            receiveSir(*peer);
        } else {
            const auto byte = peer->read(peer->context);
            if (byte != hostUartNone) rx.push(byte);
        }
        if (peer->pending && peer->pending(peer->context)) arm(receivedAt, fastClock, true);
    }

    void receiveSir(const SerialHostHooks& peer) {
        // The transmitter already paced the optical bytes. A host poll can deliver a batch.
        for (size_t i = 0; i < 2 * maxFrame + 256; ++i) {
            const auto byte = peer.read(peer.context);
            if (byte == hostUartNone) return;
            if (!wire.Feed(byte)) continue;
            const auto& frame = wire.Frame();
            std::copy(frame.begin(), frame.end(), irRx.begin());
            const uint16_t fcs = ~frondIr::Fcs16(frame.data(), frame.size());
            irRx[frame.size()] = fcs;
            irRx[frame.size() + 1] = fcs >> 8;
            irRxPos = 0;
            irRxCount = frame.size() + 2;
            irEof = irEofPending = true;
            return;
        }
    }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now, bool fastClock) {
        if ((offset & 3) || (size != 1 && size != 2 && size != 4) || offset >= 0x60) return false;
        const auto lcr = registers[3];
        const auto byte = uint8_t(value);
        const bool triggerBank = (enhanced & 0x10) && (registers[4] & 0x40);
        switch (offset) {
            case 0:
                if (lcr & 0x80) return readWrite(divisorLow, write, value);
                if (!write) value = readRx();
                else if (sir()) {
                    if (irTxCount < maxFrame && !txAt) irTx[irTxCount++] = byte;
                    if (sirStarted || !(registers[8] & 0x20)) startSir(now, baud(fastClock));
                } else if (baud(fastClock) && tx.count < capacity()) tx.push(byte);
                return true;
            case 4:
                if (lcr & 0x80) return readWrite(divisorHigh, write, value);
                return readWrite(registers[1], write, value);
            case 8:
                if (lcr == 0xbf) return readWrite(enhanced, write, value);
                if (write) {
                    fifoControl = byte & ~6;
                    if (byte & 2) clearRx();
                    if (byte & 4) {
                        tx.clear();
                        txAt = 0;
                        endSir();
                    }
                } else {
                    const auto id = interruptId();
                    value = id | (!sir() && (fifoControl & 1) ? 0xc0 : 0);
                    if (sir()) irEofPending = irTxDone = false;
                }
                return true;
            case 0x10:
                if (lcr == 0xbf) break;
                if (write) {
                    const auto previous = modemLines();
                    registers[4] = byte;
                    modemDelta |= (previous ^ modemLines()) >> 4;
                } else value = registers[4];
                return true;
            case 0x14:
                if (lcr == 0xbf) break;
                if (!write) value = readLineStatus();
                return true;
            case 0x18:
                if (triggerBank) return readWrite(tcr, write, value);
                if (lcr == 0xbf) break;
                if (!write) { value = modemLines() | modemDelta; modemDelta = 0; }
                return true;
            case 0x1c:
                if (triggerBank) return readWrite(tlr, write, value);
                break;
            case 0x20:
                if (write && ((byte ^ registers[8]) & 7)) {
                    txAt = rxAt = 0;
                    rx.clear();
                    tx.clear();
                    irRxPos = irRxCount = 0;
                    endSir();
                    irEof = irEofPending = irLastRead = irTxDone = false;
                    wire.Reset();
                }
                break;
            case 0x28:
                if (sirStatusIrqs && sir() && !write) {
                    // Read the status FIFO entry for the complete frame.
                    irEof = irEofPending = false;
                    value = 0;
                    return true;
                }
                break;
            case 0x2c:
                if (sir() && !write) {
                    if (!sirStatusIrqs) irEof = irEofPending = irLastRead = false;
                    value = 0;
                    return true;
                }
                break;
            case 0x30:
            case 0x34:
                if (sirStatusIrqs && sir() && !write) {
                    value = irEof ? (offset == 0x30 ? uint8_t(irRxCount) : irRxCount >> 8) : 0;
                    return true;
                }
                break;
            case 0x3c:
                if (sir() && write && (byte & 4)) {
                    sirStarted = true;
                    startSir(now, baud(fastClock));
                    if (sirStatusIrqs) {
                        registers[15] = byte & ~4;
                        return true;
                    }
                }
                break;
            case 0x44:
                if (!write) value = tx.count == capacity();
                return true;
            case 0x58:
                if (!write) { value = 1; return true; }
                break;
        }
        return readWrite(registers[offset / 4], write, value);
    }

    template <class Helper>
    void state(Helper& h, uint32_t version) {
        h.DoBuffer(registers.data(), registers.size());
        h.Do8(divisorLow).Do8(divisorHigh).Do8(enhanced).Do8(fifoControl);
        if (version < 5) return;
        h.Do8(tcr).Do8(tlr);
        rx.state(h);
        tx.state(h);
        h.DoBuffer(irRx.data(), irRx.size());
        h.DoBuffer(irTx.data(), irTx.size());
        h.Do16(irRxPos).Do16(irRxCount).Do16(irTxCount).Do16(irWirePos).Do8(frameBofs)
            .DoBool(irEof).DoBool(irEofPending).DoBool(irLastRead).DoBool(sirStarted).Do64(txAt).Do64(rxAt);
        if (version >= 11) h.DoBool(irTxDone);
    }

    bool valid() const {
        return rx.valid() && tx.valid() && irRxPos <= irRxCount && irRxCount <= maxFrame &&
            irTxCount <= maxFrame && irWirePos <= 2 * (irTxCount + 2) + frameBofs + 2;
    }
};
