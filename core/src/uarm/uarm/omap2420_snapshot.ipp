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
    static constexpr uint32_t e90Version = 2;  // 2 adds the DSP's sleep.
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
        if (cpuArm1136FetchPending(b.core.get())) return false;
        if (b.e90 && (b.e90->wifi.radio.router || b.e90->bluetooth.backend.Connected() ||
                      !b.e90->bluetooth.path.empty())) return false;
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
        constexpr unsigned pixels = Omap2420Display::width * Omap2420Display::height;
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
    static void bus(A& ar, Omap2420I2c& i) {
        fields(ar, i.menelaus.registers, i.menelaus.index, i.menelaus.expectingIndex, i.selectedRadio,
               i.selectedCamera, i.selectedKeyboard, i.selectedCodec, i.selectedTemperature, i.selectedLight,
               i.regs, i.control, i.ie, i.latched, i.count, i.slaveAddress, i.active, i.busy, i.resetDone,
               i.stopAfterTransfer);
        ar.Require((!i.selectedRadio || i.radio) && (!i.selectedCamera || i.camera) &&
                   (!i.selectedKeyboard || i.keyboard) && (!i.selectedCodec || i.codec) &&
                   (!i.selectedTemperature || i.temperature) && (!i.selectedLight || i.light), "I2C target");
    }

    template <class A>
    static void power(A& ar, Omap2420::Impl& b) {
        for (auto& i : b.i2c) bus(ar, i);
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
        cardHost(ar, b, b.mmc);
    }

    template <class A>
    static void cardHost(A& ar, Omap2420::Impl& b, Omap1710Mmc& m) {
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
    static void interrupts(A& ar, omap2420::Interrupts& ic) {
        fields(ar, ic.pending, ic.software, ic.mask, ic.routing, ic.active, ic.sysconfig, ic.protection, ic.freeze);
        for (auto line : ic.active) ar.Require(line >= -1 && line < 96, "IRQ selection");
    }

    template <class A>
    static void pins(A& ar, omap2420::Gpio& g) {
        fields(ar, g.input, g.output, g.oe, g.status1, g.status2, g.enable1, g.enable2, g.low, g.high, g.rising,
               g.falling, g.sysconfig, g.control, g.wake, g.debounce, g.debounceTime);
    }

    template <class A>
    static void serialPort(A& ar, omap2420::McSpi& spi) {
        fields(ar, spi.sysconfig, spi.irqStatus, spi.irqEnable, spi.wakeup, spi.test, spi.mode);
        for (auto& c : spi.channels) fields(ar, c.configuration, c.control, c.tx, c.rx, c.rxValid, c.rxStream);
    }

    template <class A>
    static void board(A& ar, Omap2420::Impl& b) {
        fields(ar, b.cycle, b.idle, b.irq, b.fiq, b.prcm, b.systemControl, b.sdrc, b.sti, b.gpmc, b.dma,
               b.mmcDmaAt, b.pendingMmcDma, b.touchReset, b.wifiSelected, b.wifiNow);
        ar.Require(b.cycle <= UINT64_MAX - Omap2420::cpuHz && b.idle <= b.cycle, "Guest clocks");
        interrupts(ar, b.intc);
        for (auto& t : b.timers) fields(ar, t.config, t.status, t.enable, t.wake, t.control, t.counter, t.load,
                                       t.match, t.interface, t.anchor);
        for (auto& g : b.gpio) pins(ar, g);
        for (auto& port : b.uart) {
            port.state(ar, 5);
            ar.Require(port.valid(), "UART FIFO");
        }
        for (auto& spi : b.spi) serialPort(ar, spi);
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

    // The link to the phone side. The packets are whole words.
    template <class A>
    static void modem(A& ar, omap3430::Ssi& s) {
        ar.DoEnum(s.link, 6);
        fields(ar, s.nextWake, s.powered, s.resetRequested, s.remoteWake, s.receiveReady, s.requestWords,
               s.e90Announced, s.e90HeaderRead, s.e90TxReady, s.sysConfig, s.gddStatus, s.gddEnable, s.gddConfig,
               s.portEnable, s.wake, s.portRegs);
        using Ssi = omap3430::Ssi;
        constexpr unsigned packetBytes = Ssi::maxPacketWords * 4;
        ar.DoVector(s.request, packetBytes);
        ar.Require((s.link == Ssi::Link::waiting || s.link == Ssi::Link::active) && s.requestWords <= s.maxPacketWords &&
                   s.request.size() % 4 == 0 && s.request.size() + s.requestWords * 4 <= packetBytes, "modem request");
        sequence(ar, s.pending, s.maxQueuedPackets, [&](auto& packet) {
            ar.DoVector(packet, packetBytes);
            ar.Require(!packet.empty() && packet.size() % 4 == 0, "modem packet");
        });
        // An answer can go past the limit that new control words wait at.
        sequence(ar, s.controlRx, s.maxQueuedPackets * 2, [&](auto& word) { ar.Do32(word); });
        sequence(ar, s.dataRx, s.maxPacketWords, [&](auto& word) { ar.Do32(word); });
        for (auto& ch : s.dma)
            fields(ar, ch.params, ch.control, ch.irqEnable, ch.status, ch.count, ch.link,
                   ch.sourceCount, ch.destCount, ch.source, ch.dest);
    }

    template <class A>
    static void dspBridge(A& ar, NokiaE90DspBridge& d, uint32_t version, uint64_t now) {
        constexpr uint32_t limit = 4096;
        fields(ar, d.held, d.running, d.sync, d.nextEnv, d.config, d.irqEnable, d.due, d.playChannel,
               d.playBuffers, d.playNode);
        ar.Require(!(d.held && d.running) && d.playChannel >= d.answerChannel && d.playChannel <= 9, "DSP channel");
        if (version >= 2) fields(ar, d.restAt, d.asleep, d.timerOff);
        else d.restAt = d.running ? now : UINT64_MAX;
        ar.Require(d.running || (d.restAt == UINT64_MAX && !d.asleep && !d.timerOff), "DSP sleep");
        sequence(ar, d.mail, limit, [&](auto& word) { ar.Do32(word); });
        sequence(ar, d.answers, limit, [&](auto& answer) { value(ar, answer); });
        sequence(ar, d.replies, limit, [&](auto& reply) { value(ar, reply); });
        sequence(ar, d.playing, limit, [&](auto& buffer) { fields(ar, buffer.end, buffer.last); });
    }

    // What only the E90's board has. Its two panels, keyboard, phone side and radios are apart from the N8x0's.
    template <class A>
    static void e90(A& ar, Omap2420::Impl& b, uint32_t version = e90Version) {
        auto& io = *b.e90;
        fields(ar, b.vrfb, b.mbxTranslation, io.cycle, io.claimed, io.cover.held, io.cover.open, io.keyLineAt,
               io.keysWaiting, io.cardSwitchHigh);
        ar.Require(io.cycle <= b.cycle && io.keyLineAt <= io.cycle + Omap2420::cpuHz / 500 &&
                   io.keysWaiting <= io.keyboard.bytes.size() &&
                   io.cardSwitchHigh == bool(io.card), "E90 inputs");
        interrupts(ar, io.intc);
        for (auto& bank : io.gpio) pins(ar, bank);
        io.keyboard.state(ar);
        ar.Require(io.keyboard.valid(), "E90 keyboard");
        bus(ar, io.i2c);
        fields(ar, io.i2c.selectedE90Keyboard);

        auto& d = io.display;
        display(ar, d, b.mem.get());
        const auto coverPixels = d.cover.size();
        ar.DoVector(d.cover, coverPixels);
        ar.Require(d.cover.size() == coverPixels, "cover panel size");
        fields(ar, d.dispcResetBusy, d.panelGamma, d.panelAccess);
        auto& cover = io.coverPanel;
        fields(ar, cover.command, cover.format, cover.gamma, cover.access, cover.index, cover.awake, cover.on,
               cover.tearing);

        auto& w = io.wifi;
        serialPort(ar, w.spi);
        fields(ar, w.powerReady, w.nowNs, w.settled, w.selected, w.manualSelect, w.selectLow);
        radios(ar, io.bluetooth, w.radio);
        io.uart.state(ar, 5);
        ar.Require(io.uart.valid(), "E90 UART FIFO");

        modem(ar, io.ssi);
        io.phone.archiveE90(ar, b.cycle);
        auto& tone = io.tone;
        fields(ar, tone.end);
        ar.DoVector(tone.ended, 12);
        ar.Require(tone.ended.size() == (tone.end == UINT64_MAX ? 0 : 12), "phone tone");
        cardHost(ar, b, io.mmc);
        if (version >= 2) value(ar, b.ivaIdle);
        dspBridge(ar, b.e90Dsp, version, b.cycle);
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
        if (live.e90) e90(check, live);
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
        if (!b.e90) return;
        bytes.clear();
        e90(writer, b);
        auto* e90Chunk = state.GetChunk(ChunkType::omap2420E90, e90Version);
        if (bytes.size() > maxBoardBytes || !e90Chunk) { state.NotifyError(); return; }
        SaveChunkHelper(*e90Chunk).Do32(bytes.size()).DoBuffer(bytes.data(), bytes.size());
    }

    // A chunk that is a size and that many bytes.
    static bool contents(Chunk& chunk, std::vector<uint8_t>& bytes) {
        const auto size = chunk.Get32();
        if (chunk.HasError() || size > maxBoardBytes) return false;
        bytes.resize(size);
        chunk.GetBuffer(bytes.data(), bytes.size());
        return !chunk.HasError() && chunk.IsAtEnd();
    }

    static void load(Omap2420::Impl& b, SavestateLoader<ChunkType>& loader) {
        uint32_t boardVersion = 0, foundMemoryVersion = 0;
        auto* boardChunk = loader.GetChunkOrFail(ChunkType::omap2420, version, "OMAP2420 board", boardVersion);
        auto* memoryChunk = loader.GetChunkOrFail(ChunkType::omap2420Memory, memoryVersion, "OMAP2420 memory", foundMemoryVersion);
        if (!boardChunk || !memoryChunk || boardVersion < 1 || foundMemoryVersion != memoryVersion) {
            loader.NotifyError();
            return;
        }
        std::vector<uint8_t> bytes;
        if (!contents(*boardChunk, bytes)) { loader.NotifyError(); return; }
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
        if (b.e90) {
            uint32_t found = 0;
            auto* e90Chunk = loader.GetChunkOrFail(ChunkType::omap2420E90, e90Version, "Nokia E90 board", found);
            if (!e90Chunk || !found || found > e90Version || !contents(*e90Chunk, bytes)) { loader.NotifyError(); return; }
            StateReader e90Reader(bytes.data(), bytes.size());
            e90(e90Reader, b, found);
            if (!e90Reader.complete()) { loader.NotifyError(); return; }
        } else if (loader.HasChunk(ChunkType::omap2420E90)) {
            loader.NotifyError();
            return;
        }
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
    return Omap2420SnapshotCodec::safe(*impl) && Omap2420SnapshotCodec::restorable(*impl);
}
void Omap2420::saveLive(Savestate<ChunkType>& state) { Omap2420SnapshotCodec::save(*impl, state); }
void Omap2420::saveLive(SavestateProbe<ChunkType>& state) { Omap2420SnapshotCodec::save(*impl, state); }
void Omap2420::loadLive(SavestateLoader<ChunkType>& state) { Omap2420SnapshotCodec::load(*impl, state); }

bool Omap2420::commitLive(Omap2420& prepared) {
    if (!Omap2420SnapshotCodec::commit(*impl, *prepared.impl)) return false;
    impl.swap(prepared.impl);
    return true;
}
