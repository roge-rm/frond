// The host links stay outside the saved board. A provisional board reads every
// section before it takes over the live NAND backing.
#include "machine_state_archive.h"
#include "memory_buffer.h"
#include "nand.h"
#include "savestate/ChunkHelper.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

struct Omap2420SnapshotCodec {
    static constexpr uint32_t version = 4;
    static constexpr uint32_t memoryVersion = 1;
    static constexpr uint32_t maxBoardBytes = 4u << 20;

    template <class A, class T>
    static void value(A& ar, T& data) {
        if constexpr (std::is_same_v<T, bool>) ar.DoBool(data);
        else {
            static_assert(std::is_integral_v<T>);
            auto fixed = std::make_unsigned_t<T>(data);
            if constexpr (sizeof(T) == 1) ar.Do8(fixed);
            else if constexpr (sizeof(T) == 2) ar.Do16(fixed);
            else if constexpr (sizeof(T) == 4) ar.Do32(fixed);
            else if constexpr (sizeof(T) == 8) ar.Do64(fixed);
            if constexpr (A::loading) data = T(fixed);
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

    template <class A, class T, class Item>
    static void sequence(A& ar, std::deque<T>& data, uint32_t limit, Item transfer) {
        uint32_t count = data.size();
        ar.Do32(count).Require(count <= limit, "OMAP2420 queue length");
        if constexpr (A::loading) data.resize(ar.ok() ? count : 0);
        for (auto& item : data) transfer(item);
    }

    static bool safe(const Omap2420::Impl& b) {
        const auto opaque = [](const Omap1710Dsp::Stream& stream) {
            bool active = stream.mp3 || (stream.active && stream.record);
#ifdef FROND_MAEMO_FFMPEG
            active |= bool(stream.decoder) || stream.codec != Omap1710Codec::none;
#endif
#ifdef FROND_MAEMO_ILBC
            active |= bool(stream.ilbcEncoder) || stream.ilbcRecord;
#endif
            return active;
        };
        return b.flash && nandControllerCanRestore(b.flash->nand) &&
            !b.wifi.router && !b.bluetooth.backend.Connected() && b.bluetooth.path.empty() &&
            !b.serial.read && !b.usb.cable && !b.usb.notify && !b.usb.host.packet && !b.gps.enabled() && !b.fmSource.readStereo &&
            !b.camera.source.pull && !b.input.penDown &&
            b.dsp.mp3Bytes.empty() && std::none_of(b.dsp.streams.begin(), b.dsp.streams.end(), opaque);
    }

    template <class A>
    static void radios(A& ar, NokiaH4Radio& bt, Cx3110x& wifi) {
        ar.DoEnum(bt.stage, NokiaH4Radio::active + 1).DoEnum(bt.ctsStage, NokiaH4Radio::operationalCts + 1);
        uint32_t bootBytes = bt.bootBytes;
        fields(ar, bt.bootPacket, bt.csrBootPacket, bootBytes, bt.controllerAddress,
               bt.writePadding, bt.readPadding, bt.backendFrameOdd);
        ar.Require(bootBytes < bt.startupLength(), "CSR packet size");
        if constexpr (A::loading) bt.bootBytes = ar.ok() ? bootBytes : 0;
        bt.hci.Transfer(ar);
        ar.Require(bt.hci.Valid(), "Bluetooth protocol");
        sequence(ar, bt.replies, 4096, [&](auto& byte) { ar.Do8(byte); });
        fields(ar, bt.name, bt.scan, bt.authentication, bt.encryption, bt.nextPoll, bt.powered);
        ar.Require(bt.nextPoll == UINT64_MAX, "External Bluetooth poll");

        wifi.accessPoint.state(ar);
        sequence(ar, wifi.packets, Cx3110x::maxPackets,
                 [&](auto& packet) { ar.DoVector(packet, Cx3110x::maxTransfer); });
        sequence(ar, wifi.dmaInput, Cx3110x::maxTransfer / 2, [&](auto& word) { ar.Do16(word); });
        ar.DoVector(wifi.writeBytes, Cx3110x::maxTransfer);
        fields(ar, wifi.clockNs, wifi.routerPoll, wifi.scanDone, wifi.scanFrequency, wifi.enabledInterrupts,
               wifi.interrupts, wifi.uploaded, wifi.channel, wifi.address, wifi.position, wifi.rxPosition,
               wifi.dmaLength, wifi.powered, wifi.selected, wifi.running, wifi.header, wifi.directionRead,
               wifi.readLength);
        ar.Require(wifi.routerPoll == UINT64_MAX && wifi.address <= 0x7f &&
                   wifi.position <= Cx3110x::maxTransfer &&
                   (wifi.packets.empty() ? wifi.rxPosition == 0 : wifi.rxPosition <= wifi.packets.front().size()),
                   "Wireless transfer");
    }

    template <class A>
    static void audio(A& ar, Omap2420::Impl& b) {
        auto& dsp = b.dsp;
        fields(ar, dsp.entries, dsp.mmu24Registers, dsp.registers);
        for (auto& entry : dsp.mmu24Entries) fields(ar, entry.cam, entry.ram);
        sequence(ar, dsp.replies, 4096, [&](auto& reply) { fields(ar, reply.command, reply.data); });
        fields(ar, dsp.taskAddresses, dsp.bufferHeld);
        for (auto& stream : dsp.streams) {
            fields(ar, stream.map, stream.words, stream.rate, stream.channels, stream.frameSamples,
                   stream.phase, stream.next, stream.active, stream.record, stream.creditPending,
                   stream.endPending, stream.endOk, stream.pcmV4, stream.captureStarting);
            ar.DoEnum(stream.sampleFormat, 3);
            ar.Require(stream.words <= 0xffff && stream.rate && stream.rate <= 192000 &&
                       stream.channels && stream.channels <= 2 && stream.frameSamples <= 800 &&
                       stream.phase < stream.rate && !(stream.active && stream.record), "DSP stream");
        }
        fields(ar, dsp.icrMask, dsp.nextAudio, dsp.sendData, dsp.replySequence, dsp.audioPowered,
               b.dspMailbox.config, b.dspMailbox.irqEnable, b.eac.registers,
               b.aic33.registers, b.aic33.page, b.aic33.index, b.aic33.expectingIndex, b.aicReset, b.dspIpi);
        ar.Require(b.aic33.page < b.aic33.registers.size() && b.aic33.index < 128, "AIC33 index");
    }

    template <class A>
    static void display(A& ar, Omap2420Display& d, ArmMem* memory) {
        fields(ar, d.dss, d.dispc, d.rfbi, d.blizzard, d.transferDeadline, d.completedFrames, d.transferPending,
               d.transferActive, d.blizzardIndex, d.rfbiReadData, d.directPixel, d.panelSelected, d.panelAwake,
               d.panelOn, d.panelDiagnostic, d.panelCommand, d.panelReadIndex, d.panelFormat);
        const unsigned pixels = Omap2420Display::width * d.panelHeight();
        ar.DoVector(d.screen, pixels).DoVector(d.transferPixels, pixels);
        ar.Require(d.screen.size() == pixels && d.directPixel <= pixels, "LCD bounds");
        if constexpr (A::loading) d.transferMem = d.transferActive || d.transferPending ? memory : nullptr;
    }

    template <class A>
    static void input(A& ar, NokiaN8x0Input& i) {
        fields(ar, i.registers, i.sample, i.now, i.nextSample, i.penX, i.penY, i.pending, i.spiReg,
               i.heldKeys, i.penDown, i.scanning, i.selected, i.spiRead, i.hasSpiCommand, i.keypadIrq);
        ar.Require(i.penX <= 4095 && i.penY <= 4095 && i.spiReg < 128 &&
                   (!i.penDown || i.penX), "Touch bounds");
        auto& k = i.lm8323;
        fields(ar, k.held, k.fifo, k.lastFifo, k.portSelect, k.portState, k.fifoSize, k.byteIndex,
               k.command, k.interrupts, k.error, k.config, k.keySize, k.clock, k.expectingCommand);
        ar.Require(k.fifoSize <= k.fifo.size(), "Keypad FIFO");
    }

    template <class A>
    static void power(A& ar, Omap2420::Impl& b) {
        for (auto& i : b.i2c) {
            fields(ar, i.menelaus.registers, i.menelaus.index, i.menelaus.expectingIndex, i.selectedRadio,
                   i.selectedCamera, i.selectedKeyboard, i.selectedCodec, i.selectedTemperature, i.selectedLight,
                   i.regs, i.control, i.ie, i.latched, i.count, i.slaveAddress, i.active, i.busy, i.resetDone,
                   i.stopAfterTransfer);
            ar.Require((!i.selectedRadio || i.radio) && (!i.selectedCamera || i.camera) &&
                       (!i.selectedKeyboard || i.keyboard) && (!i.selectedCodec || i.codec) &&
                       (!i.selectedTemperature || i.temperature) && (!i.selectedLight || i.light), "I2C target");
        }
        auto& t = b.temperature;
        fields(ar, t.temperature, t.limits, t.config, t.index, t.selecting, t.highByte, t.alert);
        ar.Require(t.index < 4, "TMP105 register");
        auto& l = b.light;
        fields(ar, l.registers, l.samples, l.index, l.selecting, l.alert);
        auto& f = b.fm;
        fields(ar, f.interrupts, f.frequency, f.control, f.test, f.position);
        auto& c = b.cbus;
        fields(ar, c.retu, c.tahvo, c.nextAdcSample, c.nextCurrentSample, c.currentSample, c.retuRegulators,
               c.batteryAdc, c.charger, c.elapsedSeconds, c.day, c.hour, c.minute, c.second, c.bits,
               c.header, c.word, c.previousClock, c.output);
        ar.Require(c.elapsedSeconds <= b.cycle / Omap2420::cpuHz && c.day < 256 && c.hour < 24 &&
                   c.minute < 60 && c.second < 60 && c.bits <= 25 &&
                   (c.nextAdcSample == UINT64_MAX || c.adcPeriod()), "Retu time");
    }

    template <class A>
    static void usb(A& ar, Tusb6010& u) {
        for (auto& ep : u.endpoints) {
            fields(ar, ep.regs, ep.geometry, ep.rx, ep.tx, ep.rxSize, ep.rxCursor, ep.txSize, ep.rxReady, ep.txReady);
            ar.Require(ep.rxSize <= ep.rx.size() && ep.rxCursor <= ep.rxSize && ep.txSize <= ep.tx.size(), "USB FIFO");
        }
        fields(ar, u.common, u.system, u.interfaceControl, u.enableCount, u.powered, u.cable,
               u.controlIn, u.controlDataEnd, u.controlStatusIn, u.clock, u.txToggle, u.rxToggle);
    }

    template <class A>
    static void camera(A& ar, Omap2420::Impl& b) {
        auto& s = b.cameraSensor;
        fields(ar, s.powered, s.selecting, s.registers, s.index);
        auto& c = b.camera;
        ar.DoEnum(c.format.format, 4);
        fields(ar, c.format.yuvOrder, c.format.width, c.format.height, c.format.frameNs);
        ar.DoVector(c.frame, 640 * 480 * 2);
        fields(ar, c.dmaAt, c.frameStart, c.frameClocks, c.frameNumber, c.frameOffset, c.active,
               c.config, c.gpo, c.coreConfig, c.coreControl, c.coreIrq, c.coreIrqEnable, c.dmaControl, c.xclk,
               c.dmaConfig, c.dmaFifo, c.mmuConfig, c.irqStatuses, c.irqEnables, c.channels);
        ar.Require(c.active >= -1 && c.active < int(c.channels.size()) &&
                   (c.active >= 0 || c.dmaAt == c.inactive) && c.format.width <= 640 &&
                   c.format.height <= 480 && c.format.yuvOrder < 4 &&
                   c.frameOffset <= c.frame.size(), "Camera transfer");
    }

    template <class A>
    static void media(A& ar, Omap2420::Impl& b) {
        auto& n = *b.flash;
        fields(ar, n.transfer, n.mainWindow, n.bootSpare, n.dataSpare, n.addresses, n.startBuffer, n.lastCommand,
               n.sysConfig1, n.sysConfig2, n.status, n.interrupt, n.startBlock, n.readId, n.otpMode);
        ar.Require(n.startBlock < n.blocks, "OneNAND start block");
        for (auto& item : n.protection) ar.DoEnum(item, 3);
        for (auto& socket : b.storage) {
            bool inserted = bool(socket.card);
            ar.FixedBool(inserted);
            fields(ar, socket.powered);
            std::vector<uint8_t> protocol;
            if constexpr (!A::loading) {
                if (inserted) vsdMachineSave(socket.card.get(), protocol);
            }
            ar.DoVector(protocol, 4096);
            if constexpr (A::loading) {
                if (ar.ok() && inserted)
                    ar.Require(vsdMachineLoad(socket.card.get(), protocol.data(), protocol.size()), "MMC card protocol");
            }
        }
        auto& m = b.mmc;
        int index = -1;
        if (m.slotCard) index = m.slotCard == b.storage[0].card.get() ? 0 : 1;
        fields(ar, index, m.externalSlot, m.powered, m.writing, m.remainingBlocks, m.blockLength, m.cursor,
               m.block, m.regs);
        ar.Require(index >= -1 && index < 2 && m.blockLength <= m.block.size() &&
                   m.cursor <= m.blockLength && m.remainingBlocks <= 2048 &&
                   (index < 0 || b.storage[index].card), "MMC transfer");
        if constexpr (A::loading) {
            if (ar.ok()) m.slotCard = index < 0 ? nullptr : b.storage[index].card.get();
        }
    }

    template <class A>
    static void board(A& ar, Omap2420::Impl& b) {
        fields(ar, b.cycle, b.idle, b.irq, b.fiq, b.prcm, b.systemControl, b.sdrc, b.sti, b.gpmc, b.dma,
               b.mmcDmaAt, b.pendingMmcDma, b.touchReset, b.wifiSelected, b.wifiNow);
        ar.Require(b.cycle <= UINT64_MAX - Omap2420::cpuHz && b.idle <= b.cycle, "Guest clocks");
        auto& ic = b.intc;
        fields(ar, ic.pending, ic.software, ic.mask, ic.routing, ic.active, ic.sysconfig, ic.protection, ic.freeze);
        for (auto line : ic.active) ar.Require(line >= -1 && line < 96, "IRQ selection");
        for (auto& t : b.timers) fields(ar, t.config, t.status, t.enable, t.wake, t.control, t.counter, t.load,
                                       t.match, t.interface, t.anchor);
        for (auto& g : b.gpio) fields(ar, g.input, g.output, g.oe, g.status1, g.status2, g.enable1, g.enable2,
                                     g.low, g.high, g.rising, g.falling, g.sysconfig, g.control, g.wake,
                                     g.debounce, g.debounceTime);
        for (auto& port : b.uart) {
            port.state(ar, 5);
            ar.Require(port.valid(), "UART FIFO");
        }
        for (auto& spi : b.spi) {
            fields(ar, spi.sysconfig, spi.irqStatus, spi.irqEnable, spi.wakeup, spi.test, spi.mode);
            for (auto& c : spi.channels) fields(ar, c.configuration, c.control, c.tx, c.rx, c.rxValid, c.rxStream);
        }
        audio(ar, b);
        power(ar, b);
        display(ar, b.display, b.mem.get());
        input(ar, b.input);
        usb(ar, b.usb);
        camera(ar, b);
        radios(ar, b.bluetooth, b.wifi);
        media(ar, b);
        ar.Require(safe(b), "External link or active decoder");
    }

    template <class A>
    static void memory(A& ar, Omap2420::Impl& b) {
        for (auto* memory : {&b.dram, &b.sram, &b.dspRam}) ar.DoBuffer(memory->data.buffer, memory->data.size);
    }
    // The reader would take this board back. Writing leaves the board as it was.
    static bool restorable(const Omap2420::Impl& b) {
        auto& live = const_cast<Omap2420::Impl&>(b);
        StateCheck check;
        board(check, live);
        value(check, live.fm.available);
        value(check, live.flash->bootLoadPending);
        value(check, live.flash->pendingErase);
        return check.ok();
    }

    template <class S>
    static void save(Omap2420::Impl& b, S& state) {
        if (!restorable(b)) { state.NotifyError(); return; }
        std::vector<uint8_t> bytes;
        StateWriter writer(bytes);
        board(writer, b);
        value(writer, b.fm.available);
        value(writer, b.flash->bootLoadPending);
        value(writer, b.flash->pendingErase);
        if (bytes.size() > maxBoardBytes) { state.NotifyError(); return; }
        auto* boardChunk = state.GetChunk(ChunkType::omap2420, version);
        auto* memoryChunk = state.GetChunk(ChunkType::omap2420Memory, memoryVersion);
        if (!boardChunk || !memoryChunk) { state.NotifyError(); return; }
        SaveChunkHelper boardState(*boardChunk), memoryState(*memoryChunk);
        boardState.Do32(bytes.size()).DoBuffer(bytes.data(), bytes.size());
        memory(memoryState, b);
        cpuSave(b.core.get(), state);
        systemStateSave(b.state.get(), state);
        nandSave(b.flash->nand, state);
    }

    static void load(Omap2420::Impl& b, SavestateLoader<ChunkType>& loader) {
        uint32_t boardVersion = 0, foundMemoryVersion = 0;
        auto* boardChunk = loader.GetChunkOrFail(ChunkType::omap2420, version, "OMAP2420 board", boardVersion);
        auto* memoryChunk = loader.GetChunkOrFail(ChunkType::omap2420Memory, memoryVersion, "OMAP2420 memory", foundMemoryVersion);
        if (!boardChunk || !memoryChunk || boardVersion < 1 || foundMemoryVersion != memoryVersion) {
            loader.NotifyError();
            return;
        }
        const auto size = boardChunk->Get32();
        if (size > maxBoardBytes) { loader.NotifyError(); return; }
        std::vector<uint8_t> bytes(size);
        boardChunk->GetBuffer(bytes.data(), bytes.size());
        StateReader reader(bytes.data(), bytes.size());
        board(reader, b);
        if (boardVersion >= 2) value(reader, b.fm.available);
        b.flash->bootLoadPending = false;
        if (boardVersion >= 3) value(reader, b.flash->bootLoadPending);
        b.flash->pendingErase.fill(OmapOneNand::blocks);
        if (boardVersion >= 4) value(reader, b.flash->pendingErase);
        for (auto queued : b.flash->pendingErase)
            if (queued > OmapOneNand::blocks) { loader.NotifyError(); return; }
        if (!reader.complete() || !boardChunk->IsAtEnd()) { loader.NotifyError(); return; }
        LoadChunkHelper memoryState(*memoryChunk);
        memory(memoryState, b);
        if (!memoryChunk->IsAtEnd()) { loader.NotifyError(); return; }
        cpuLoad(b.core.get(), loader);
        systemStateLoad(b.state.get(), loader);
        nandLoad(b.flash->nand, loader);
        if (!nandControllerCanRestore(b.flash->nand)) loader.NotifyError();
    }

    static bool commit(Omap2420::Impl& live, Omap2420::Impl& next) {
        auto& current = *live.flash;
        auto& restored = *next.flash;
        MemoryBuffer page{};
        page.buffer = restored.transfer.data();
        page.size = restored.transfer.size();
        if (!nandRestoreController(current.nand, restored.nand, page)) return false;
        std::swap(current.nand, restored.nand);
        return true;
    }
};

bool Omap2420::canSaveLive() const {
    return !impl->e90 && Omap2420SnapshotCodec::safe(*impl) && Omap2420SnapshotCodec::restorable(*impl);
}
void Omap2420::saveLive(Savestate<ChunkType>& state) { Omap2420SnapshotCodec::save(*impl, state); }
void Omap2420::saveLive(SavestateProbe<ChunkType>& state) { Omap2420SnapshotCodec::save(*impl, state); }
void Omap2420::loadLive(SavestateLoader<ChunkType>& state) { Omap2420SnapshotCodec::load(*impl, state); }

bool Omap2420::commitLive(Omap2420& prepared) {
    if (!Omap2420SnapshotCodec::commit(*impl, *prepared.impl)) return false;
    impl.swap(prepared.impl);
    return true;
}
