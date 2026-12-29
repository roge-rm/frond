#include "machine_state_archive.h"
#include "nand.h"
#include "savestate/ChunkHelper.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

struct Omap3430SnapshotCodec {
    static constexpr uint32_t version = 3;
    static constexpr uint32_t nandMemoryVersion = 1;
    static constexpr uint32_t maxBoardBytes = 72u << 20;

    template <class A, class T>
    static void value(A& ar, T& data) {
        if constexpr (std::is_same_v<T, bool>) ar.DoBool(data);
        else {
            static_assert(std::is_integral_v<T>);
            // The fixed-width type by size: long and uint64_t are different types on macOS.
            using Fixed = std::conditional_t<sizeof(T) == 8, uint64_t, std::conditional_t<sizeof(T) == 4, uint32_t,
                          std::conditional_t<sizeof(T) == 2, uint16_t, uint8_t>>>;
            auto fixed = static_cast<Fixed>(data);
            if constexpr (sizeof(T) == 1) ar.Do8(fixed);
            else if constexpr (sizeof(T) == 2) ar.Do16(fixed);
            else if constexpr (sizeof(T) == 4) ar.Do32(fixed);
            else if constexpr (sizeof(T) == 8) ar.Do64(fixed);
            if constexpr (A::loading) data = static_cast<T>(fixed);
        }
    }

    template <class A, class T, size_t N>
    static void value(A& ar, std::array<T, N>& data) {
        if constexpr (std::is_same_v<T, uint8_t>) ar.DoBuffer(data.data(), N);
        else if constexpr (std::is_same_v<T, uint16_t>) ar.DoBuffer16(data.data(), N);
        else if constexpr (std::is_same_v<T, uint32_t>) ar.DoBuffer32(data.data(), N);
        else for (auto& item : data) value(ar, item);
    }

    template <class A, class... T>
    static void fields(A& ar, T&... data) { (value(ar, data), ...); }

    template <class A, class T, class Transfer>
    static void sequence(A& ar, std::deque<T>& data, uint32_t limit, Transfer transfer) {
        uint32_t count = data.size();
        ar.Do32(count).Require(count <= limit, "N900 queue length");
        if constexpr (A::loading) data.resize(ar.ok() ? count : 0);
        for (auto& item : data) transfer(item);
    }

    template <class A, class T, class Transfer>
    static void map(A& ar, std::map<unsigned, T>& data, uint32_t limit, Transfer transfer) {
        uint32_t count = data.size();
        ar.Do32(count).Require(count <= limit, "N900 map length");
        if constexpr (A::loading) {
            data.clear();
            for (unsigned i = 0; i < count && ar.ok(); ++i) {
                uint32_t key = 0;
                ar.Do32(key);
                auto [entry, fresh] = data.try_emplace(key);
                ar.Require(fresh, "N900 map key");
                transfer(entry->second);
            }
        } else {
            for (auto& [key, value] : data) {
                uint32_t encodedKey = key;
                ar.Do32(encodedKey);
                transfer(value);
            }
        }
    }

    static bool safe(const Omap3430::Impl& b) {
        return nandControllerCanRestore(b.flash->storage()) &&
               (!b.graphics || b.graphics->canSave()) &&
               !b.wifi.router && !b.bluetooth.backend.Connected() && b.bluetooth.path.empty() &&
               !b.serial.read && !b.penDown &&
               (!b.idleUsb || b.idleUsb->cable != omap3430::MusbIdle::Cable::Data);
    }

    template <class A>
    static void clocksAndBus(A& ar, Omap3430::Impl& b) {
        fields(ar, b.cycle, b.idle, b.voltageFinish, b.irq, b.fiq, b.rngRunning, b.cm, b.prm,
               b.control, b.sdrc, b.sms, b.gpmc, b.watchdog, b.dma, b.activeDma, b.audioDma,
               b.audioDmaFrame, b.audioDmaElement);
        ar.Require(b.cycle <= UINT64_MAX / 2 - Omap3430::cpuHz && b.idle <= b.cycle, "N900 guest clocks");
        auto& ic = b.intc;
        fields(ar, ic.pending, ic.software, ic.mask, ic.routing, ic.active, ic.sysconfig, ic.protection, ic.freeze);
        for (const auto line : ic.active) ar.Require(line >= -1 && line < 96, "N900 IRQ selection");
        for (auto& t : b.timers) fields(ar, t.config, t.status, t.enable, t.wake, t.control, t.counter,
                                       t.load, t.match, t.interface, t.anchor);
        for (auto& g : b.gpio) fields(ar, g.input, g.output, g.oe, g.status1, g.status2, g.enable1,
                                     g.enable2, g.low, g.high, g.rising, g.falling, g.sysconfig,
                                     g.control, g.wake, g.debounce, g.debounceTime);
        for (auto& port : b.uart) {
            port.state(ar, 5);
            ar.Require(port.valid(), "N900 UART FIFO");
        }
        for (auto& spi : b.spi) {
            fields(ar, spi.sysconfig, spi.irqStatus, spi.irqEnable, spi.wakeup, spi.test, spi.mode);
            for (auto& c : spi.channels)
                fields(ar, c.configuration, c.control, c.tx, c.rx, c.rxValid, c.rxStream);
        }
        for (auto& bus : b.i2c) {
            unsigned selected = bus.targets.size();
            if constexpr (!A::loading)
                if (bus.peer)
                    selected = std::find(bus.targets.begin(), bus.targets.end(), bus.peer) - bus.targets.begin();
            fields(ar, bus.regs, bus.count, bus.latched, bus.active, bus.busy, bus.stop, selected);
            ar.Require(selected <= bus.targets.size() &&
                       (selected == bus.targets.size() ? !bus.active : bus.targets[selected] != nullptr),
                       "N900 I2C device");
            if constexpr (A::loading)
                if (ar.ok()) bus.peer = selected == bus.targets.size() ? nullptr : bus.targets[selected];
        }
    }

    template <class A>
    static void powerAndInput(A& ar, Omap3430::Impl& b) {
        auto& t = b.twl;
        fields(ar, t.banks, t.pointers, t.matrix, t.groundedRows, t.voltage, t.script, t.rtcEpoch,
               t.rtcAnchor, t.adcFinish, t.watchdog, t.slave, t.adcChannel, t.jackAdc, t.batteryAdc,
               t.firstByte, t.powered);
        ar.Require(t.rtcAnchor <= b.cycle && t.slave < t.banks.size() && t.adcChannel < 2, "TWL4030 selection");
        auto& c = b.charger;
        auto& f = b.fuelGauge;
        fields(ar, b.batteryCharge, b.batteryNext, c.regs, c.inputLimit, c.full, c.pointer, c.first,
               f.registers, f.pointer, f.highByte, f.firstByte, f.dataWritten, f.highByteReady);
        ar.Require(b.batteryCharge >= 0 && b.batteryCharge <= b.batteryCapacity, "N900 battery charge");
        ar.Require(f.pointer < f.registers.size(), "N900 fuel gauge register");
        auto& i = b.touch;
        fields(ar, b.touchReset, b.penDown, b.touchZ1, i.registers, i.sample, i.now, i.nextSample,
               i.penX, i.penY, i.pending, i.spiReg, i.heldKeys, i.penZ1, i.penDown, i.scanning,
               i.selected, i.spiRead, i.hasSpiCommand, i.keypadIrq);
        ar.Require(i.penX <= 4095 && i.penY <= 4095 && i.spiReg < 128, "N900 touch");
        auto& l = b.light.chip;
        fields(ar, l.registers, l.samples, l.index, l.selecting, l.alert);
        auto& a = b.acceleration;
        fields(ar, a.regs, a.axes, a.index, a.first, a.increment);
        for (auto& event : a.events) fields(ar, event.deadline, event.source, event.pending);
        ar.Require(a.index < 128, "N900 accelerometer index");
        auto& led = b.led;
        fields(ar, led.regs, led.program, led.finishTest, led.pointer, led.enabled, led.first);
        for (auto& e : led.engines)
            fields(ar, e.deadline, e.pc, e.muxStart, e.muxEnd, e.muxIndex, e.ledMask, e.loops,
                   e.rampLeft, e.rampTicks, e.rampDirection, e.triggered, e.waiting, e.waitUntil, e.running);
    }

    template <class A>
    static void sound(A& ar, Omap3430::Impl& b) {
        auto& a = b.audio;
        for (auto* chip : {&a.first, &a.second}) {
            auto& c = chip->codec;
            fields(ar, chip->reset, c.registers, c.page, c.index, c.expectingIndex);
            ar.Require(c.page < c.registers.size() && c.index < 128, "N900 audio codec index");
        }
        fields(ar, a.inserted, a.mic, a.rate, a.clockRemainder, a.outputPhase, a.next, a.outputMark,
               a.headphones.regs, a.headphones.pointer, a.headphones.powered, a.headphones.firstByte,
               a.serial.regs, a.serial.side, a.serial.coefficients);
        const bool phase = a.rate ? a.next > b.cycle && a.next != UINT64_MAX &&
                                    a.clockRemainder < a.rate && a.outputPhase < a.rate :
                                    a.next == UINT64_MAX && !a.clockRemainder && !a.outputPhase;
        ar.Require(a.rate <= 192000 && phase && a.outputMark <= b.cycle &&
                   a.headphones.pointer < a.headphones.regs.size(), "N900 audio state");
        for (auto* fifo : {&a.serial.tx, &a.serial.rx}) {
            fields(ar, fifo->words, fifo->first, fifo->used);
            ar.Require(fifo->first < fifo->words.size() && fifo->used <= fifo->words.size(), "N900 audio FIFO");
        }
    }

    template <class A>
    static void displayAndCamera(A& ar, Omap3430::Impl& b) {
        auto& d = b.display;
        fields(ar, d.functionalClock, d.top, d.registers, d.active, d.pllDeadline, d.lcdDeadline,
               d.digitDeadline, d.frames, d.pllLocked, d.evenField);
        constexpr unsigned pixels = Omap3430::displayWidth * Omap3430::displayHeight;
        ar.DoVector(d.pixels, pixels).Require(d.pixels.size() == pixels, "N900 display size");
        auto& p = b.panel;
        fields(ar, p.command, p.level, p.control, p.cabc, p.index, p.reset, p.awake, p.enabled);
        for (auto& context : b.vrfb.contexts) fields(ar, context.control, context.size, context.physical);
        auto& c = b.camera;
        fields(ar, c.regs, c.mmu, c.frames, c.nextFrame, c.resizerDone, c.previewReady, c.previewSensor);
        ar.Require(c.previewSensor < c.frames.size(), "N900 camera index");
        for (auto* sensor : {&c.rear, &c.front}) {
            fields(ar, sensor->powered, sensor->cursorBytes, sensor->cursor, sensor->registers);
            ar.Require(sensor->cursorBytes <= 2, "N900 camera register");
        }
        fields(ar, c.lens.powered, c.lens.cursor, c.lens.position,
               c.flash.powered, c.flash.first, c.flash.cursor, c.flash.registers);
    }

    template <class A>
    static void modemAndDsp(A& ar, Omap3430::Impl& b) {
        auto& s = b.ssi;
        ar.DoEnum(s.link, 6);
        fields(ar, s.nextWake, s.powered, s.resetRequested, s.remoteWake, s.receiveReady,
               s.requestWords, s.epocInfoObject, s.rxSequence, s.txSequence, s.sysConfig,
               s.gddStatus, s.gddEnable, s.gddConfig, s.portEnable, s.wake, s.portRegs);
        ar.Require(s.requestWords <= s.maxPacketWords, "N900 SSI request length");
        ar.DoVector(s.request, s.maxPacketWords * 4);
        sequence(ar, s.pending, s.maxQueuedPackets, [&](auto& packet) { ar.DoVector(packet, s.maxPacketWords * 4); });
        sequence(ar, s.controlRx, s.maxQueuedPackets, [&](auto& word) { ar.Do32(word); });
        sequence(ar, s.dataRx, s.maxPacketWords, [&](auto& word) { ar.Do32(word); });
        for (unsigned base = 0; base < s.simNotified.size(); base += 64) {
            uint64_t bits = 0;
            if constexpr (!A::loading)
                for (unsigned bit = 0; bit < 64; ++bit) bits |= uint64_t(s.simNotified[base + bit]) << bit;
            ar.Do64(bits);
            if constexpr (A::loading)
                for (unsigned bit = 0; bit < 64; ++bit) s.simNotified[base + bit] = (bits >> bit) & 1;
        }
        for (auto& ch : s.dma)
            fields(ar, ch.params, ch.control, ch.irqEnable, ch.status, ch.count, ch.link,
                   ch.sourceCount, ch.destCount, ch.source, ch.dest);
        auto& iva = b.iva;
        fields(ar, iva.l2, iva.l1p, iva.l1d, iva.regs);
        for (auto& entry : iva.tlb) fields(ar, entry.cam, entry.ram);
    }

    template <class A>
    static void radios(A& ar, Omap3430::Impl& b) {
        auto& bt = b.bluetooth;
        ar.DoEnum(bt.stage, NokiaH4Radio::active + 1).DoEnum(bt.ctsStage, NokiaH4Radio::operationalCts + 1);
        uint32_t bootBytes = bt.bootBytes;
        fields(ar, bt.bootPacket, bt.csrBootPacket, bootBytes, bt.controllerAddress,
               bt.writePadding, bt.readPadding, bt.backendFrameOdd);
        ar.Require(bootBytes < bt.startupLength(), "N900 Bluetooth packet");
        if constexpr (A::loading) bt.bootBytes = ar.ok() ? bootBytes : 0;
        bt.hci.Transfer(ar);
        ar.Require(bt.hci.Valid(), "N900 Bluetooth protocol");
        sequence(ar, bt.replies, 4096, [&](auto& byte) { ar.Do8(byte); });
        fields(ar, bt.name, bt.scan, bt.authentication, bt.encryption, bt.nextPoll, bt.powered);
        ar.Require(bt.nextPoll == UINT64_MAX, "N900 Bluetooth host poll");

        auto& w = b.wifi;
        w.ap.state(ar);
        fields(ar, w.memory, w.registers, w.partitions, w.linkLoss, w.linkLossPending, w.nowNs, w.scanAt,
               w.pollAt, w.interrupt, w.mask, w.eventMask, w.elp, w.address, w.position, w.commandLength,
               w.channel, w.rxCounter, w.rxPending, w.txCounter, w.txResult, w.powered, w.running,
               w.selected, w.header, w.reading, w.fixed, w.rxEnabled, w.scanning);
        map(ar, w.elements, 65536, [&](auto& element) { ar.DoVector(element, 4096); });
        ar.Require(w.pollAt == UINT64_MAX && w.rxPending <= 2, "N900 Wi-Fi state");
        auto& r = b.fmRx;
        auto& t = b.fmTx;
        fields(ar, r.regs, r.tuneAt, r.station, r.rdsByte, r.pointer, r.first,
               t.packet, t.status, t.ps, t.commandAt, t.tuneAt, t.count, t.cursor, t.frequency,
               t.power, t.antenna, t.enabled, t.powered, t.stc, t.interrupt,
               b.infrared.carrierHz, b.infrared.highPermille);
        map(ar, t.property, 65536, [&](auto& property) { value(ar, property); });
        ar.Require(t.count <= t.packet.size(), "N900 FM command length");
    }

    template <class A>
    static void media(A& ar, Omap3430::Impl& b) {
        auto& n = *b.flash;
        fields(ar, n.transfer, n.mainWindow, n.bootSpare, n.dataSpare, n.addresses, n.startBuffer, n.lastCommand,
               n.sysConfig1, n.sysConfig2, n.status, n.interrupt, n.startBlock, n.readId, n.otpMode);
        ar.Require(n.startBlock < n.blocks, "OneNAND start block");
        for (auto& item : n.protection) ar.DoEnum(item, 3);
        bool external = bool(b.microSd), internal = bool(b.emmc);
        ar.FixedBool(external).FixedBool(internal);
        fields(ar, b.microSdCoverOpen, b.microSdPower);
        std::vector<uint8_t> protocol;
        if constexpr (!A::loading)
            if (b.microSd) vsdMachineSave(b.microSd.get(), protocol);
        ar.DoVector(protocol, 4096);
        if constexpr (A::loading) {
            if (ar.ok() && b.microSd)
                ar.Require(vsdMachineLoad(b.microSd.get(), protocol.data(), protocol.size()), "N900 microSD state");
            b.mmc[0].connectSd(b.microSdPower ? b.microSd.get() : nullptr);
        }
        for (auto& m : b.mmc) {
            ar.DoEnum(m.state, 11);
            fields(ar, m.busWidth, m.highSpeed, m.rca, m.sector, m.interrupt,
                   m.blockSize, m.blocks, m.cursor, m.out, m.useDma, m.registers, m.data);
            ar.Require(!m.blocks || (m.blockSize && m.blockSize <= m.data.size() && m.cursor < m.blockSize &&
                    !(m.cursor & 3) && m.cursor <= m.data.size() - 4 &&
                    (m.sdMode ? m.sd != nullptr : m.card != nullptr)), "N900 MMC transfer");
        }
    }

    template <class A>
    static void usb(A& ar, omap3430::MusbIdle& device) {
        for (auto& ch : device.dma) fields(ar, ch.address, ch.count, ch.control);
        fields(ar, device.wrapper, device.dmaStatus, device.phy, device.phyEnabled, device.ulpiAddress,
               device.ulpiData, device.ulpiControl);
        ar.DoEnum(device.cable, 3);
        auto& u = device.core;
        for (auto& ep : u.endpoints) {
            fields(ar, ep.regs, ep.geometry, ep.rx, ep.tx, ep.rxSize, ep.rxCursor, ep.txSize, ep.rxReady, ep.txReady);
            ar.Require(ep.rxSize <= ep.rx.size() && ep.rxCursor <= ep.rxSize && ep.txSize <= ep.tx.size(), "N900 USB FIFO");
        }
        fields(ar, u.common, u.system, u.interfaceControl, u.enableCount, u.powered, u.cable,
               u.controlIn, u.controlDataEnd, u.controlStatusIn, u.clock, u.txToggle, u.rxToggle,
               u.nextHostFrame, u.otgDeadline, u.hostConnected);
        ar.Require(!u.hostConnected && device.cable != omap3430::MusbIdle::Cable::Data, "N900 USB host link");
    }

    template <class A>
    static void board(A& ar, Omap3430::Impl& b) {
        clocksAndBus(ar, b);
        powerAndInput(ar, b);
        sound(ar, b);
        displayAndCamera(ar, b);
        modemAndDsp(ar, b);
        radios(ar, b);
        media(ar, b);
        bool hasUsb = bool(b.idleUsb), hasGraphics = bool(b.graphics);
        ar.FixedBool(hasUsb).FixedBool(hasGraphics);
        if (b.idleUsb) usb(ar, *b.idleUsb);
        ar.Require(safe(b), "N900 external link or graphics history");
        if (b.graphics) b.graphics->state(ar);
    }

    template <class A>
    static void memory(A& ar, Omap3430::Impl& b) {
        for (auto* bank : {&b.dram, &b.sram}) ar.DoBuffer(bank->data.buffer, bank->data.size);
    }

    // The reader would take this board back. Writing leaves the board as it was.
    static bool restorable(const Omap3430::Impl& b) {
        StateCheck check;
        auto& live = const_cast<Omap3430::Impl&>(b);
        board(check, live);
        value(check, live.flash->bootLoadPending);
        value(check, live.flash->pendingErase);
        return check.ok();
    }

    template <class S>
    static void save(Omap3430::Impl& b, S& state) {
        if (!safe(b) || !restorable(b)) { state.NotifyError(); return; }
        std::vector<uint8_t> bytes;
        StateWriter writer(bytes);
        board(writer, b);
        value(writer, b.flash->bootLoadPending);
        value(writer, b.flash->pendingErase);
        if (bytes.size() > maxBoardBytes) { state.NotifyError(); return; }
        auto* boardChunk = state.GetChunk(ChunkType::omap3430, version);
        auto* memoryChunk = state.GetChunk(ChunkType::omap3430Memory, nandMemoryVersion);
        if (!boardChunk || !memoryChunk) { state.NotifyError(); return; }
        SaveChunkHelper boardState(*boardChunk), memoryState(*memoryChunk);
        boardState.Do32(bytes.size()).DoBuffer(bytes.data(), bytes.size());
        memory(memoryState, b);
        cpuSave(b.core.get(), state);
        systemStateSave(b.state.get(), state);
        nandSave(b.flash->storage(), state);
    }

    static void load(Omap3430::Impl& b, SavestateLoader<ChunkType>& loader) {
        uint32_t boardVersion = 0, memoryVersion = 0;
        auto* boardChunk = loader.GetChunkOrFail(ChunkType::omap3430, version, "N900 board", boardVersion);
        auto* memoryChunk = loader.GetChunkOrFail(ChunkType::omap3430Memory, nandMemoryVersion, "N900 memory", memoryVersion);
        if (!boardChunk || !memoryChunk || boardVersion < 1 || memoryVersion != nandMemoryVersion) {
            loader.NotifyError();
            return;
        }
        const auto size = boardChunk->Get32();
        if (size > maxBoardBytes) { loader.NotifyError(); return; }
        std::vector<uint8_t> bytes(size);
        boardChunk->GetBuffer(bytes.data(), bytes.size());
        StateReader reader(bytes.data(), bytes.size());
        board(reader, b);
        b.flash->bootLoadPending = false;
        if (boardVersion >= 2) value(reader, b.flash->bootLoadPending);
        b.flash->pendingErase.fill(OmapOneNand::blocks);
        if (boardVersion >= 3) value(reader, b.flash->pendingErase);
        for (auto queued : b.flash->pendingErase)
            if (queued > OmapOneNand::blocks) { loader.NotifyError(); return; }
        if (!reader.complete() || !boardChunk->IsAtEnd()) {
            std::fprintf(stderr, "Nokia N900 board state: %s\n", reader.detail() ? reader.detail() : "invalid length");
            loader.NotifyError();
            return;
        }
        LoadChunkHelper memoryState(*memoryChunk);
        memory(memoryState, b);
        if (!memoryChunk->IsAtEnd()) { loader.NotifyError(); return; }
        cpuLoad(b.core.get(), loader);
        systemStateLoad(b.state.get(), loader);
        nandLoad(b.flash->storage(), loader);
        if (!nandControllerCanRestore(b.flash->storage())) loader.NotifyError();
    }

    static bool keepStorage(Omap3430::Impl& live, Omap3430::Impl& next) {
        auto& current = *live.flash;
        auto& restored = *next.flash;
        MemoryBuffer page{};
        page.buffer = restored.transfer.data();
        page.size = restored.transfer.size();
        if (!nandRestoreController(current.nand, restored.nand, page)) return false;
        std::swap(current.nand, restored.nand);
        current.image.swap(restored.image);
        current.otp.swap(restored.otp);
        return true;
    }

    static void retainClock(Omap3430::Impl& live, Omap3430::Impl& next) {
        next.twl.rtcEpoch = live.twl.rtcEpoch + int64_t((live.cycle - live.twl.rtcAnchor) / Omap3430::cpuHz);
    }

    static void advanceClock(Omap3430::Impl& b, uint64_t seconds) {
        constexpr uint64_t maxElapsed = 100u * 366 * 24 * 60 * 60;
        b.twl.rtcEpoch += int64_t(std::min(seconds, maxElapsed));
    }
};

NAND* Omap3430::flashStorage() const { return impl->flash->storage(); }
bool Omap3430::canSaveLive() const {
    return Omap3430SnapshotCodec::safe(*impl) && Omap3430SnapshotCodec::restorable(*impl);
}
void Omap3430::saveLive(Savestate<ChunkType>& state) { Omap3430SnapshotCodec::save(*impl, state); }
void Omap3430::saveLive(SavestateProbe<ChunkType>& state) { Omap3430SnapshotCodec::save(*impl, state); }
void Omap3430::loadLive(SavestateLoader<ChunkType>& state) { Omap3430SnapshotCodec::load(*impl, state); }
void Omap3430::forwardClock(uint64_t seconds) { Omap3430SnapshotCodec::advanceClock(*impl, seconds); }

bool Omap3430::commitLive(Omap3430& prepared) {
    if (!Omap3430SnapshotCodec::keepStorage(*impl, *prepared.impl)) return false;
    impl.swap(prepared.impl);
    return true;
}

void Omap3430::reboot(const std::vector<uint8_t>& kernel, const BootConfig& config, bool fast, bool powerCycle,
                      std::unique_ptr<maemo_gpu::Renderer> renderer) {
    auto next = std::make_unique<Impl>(kernel, std::vector<uint8_t>{}, std::vector<uint8_t>{},
                                      impl->emmc, config, std::move(renderer));
    Omap3430SnapshotCodec::retainClock(*impl, *next);
    next->batteryCharge = impl->batteryCharge;
    next->updateBattery();
    next->flash.swap(impl->flash);
    impl.swap(next);
    if (powerCycle) impl->flash->powerOn();
    else impl->flash->warmReset();
    setFast(fast);
}
