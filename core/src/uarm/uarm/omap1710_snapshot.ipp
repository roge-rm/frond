// This file is included after Omap1710::Impl so only the firmware-facing state is archived.
#include "machine_state_archive.h"
#include "savestate/ChunkHelper.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"

struct Omap1710SnapshotCodec {
    // Version 2 keeps the OS timer deadline in the rescaled 32 kHz units; version 1 kept it 256 times
    // larger. Memory stays at version 1.
    static constexpr uint32_t version = 2, memoryVersion = 1;
    static constexpr uint32_t maxBoardState = 4 * 1024 * 1024;

    class CheckedWriter : public StateWriter {
       public:
        using StateWriter::StateWriter;
        void Require(bool valid, const char*) { validState &= valid; }
        bool ok() const { return validState; }

       private:
        bool validState = true;
    };

    template <class A, class T, size_t N>
    static void registers(A& a, std::array<T, N>& values) {
        if constexpr (sizeof(T) == 1) a.DoBuffer(values.data(), N);
        if constexpr (sizeof(T) == 2) a.DoBuffer16(values.data(), N);
        if constexpr (sizeof(T) == 4) a.DoBuffer32(values.data(), N);
        if constexpr (sizeof(T) == 8)
            for (auto& value : values) a.Do64(value);
    }

    template <class A, class T, class Write>
    static void queue(A& a, std::deque<T>& entries, uint32_t limit, Write write) {
        uint32_t size = entries.size();
        a.Do32(size);
        a.Require(size <= limit, "OMAP1710 queue length");
        if constexpr (A::loading) entries.resize(a.ok() ? size : 0);
        for (auto& item : entries) write(item);
    }

    static bool codecActive(const Omap1710Dsp::Stream& stream) {
        bool opaque = stream.mp3 || (stream.active && stream.record);
#ifdef FROND_MAEMO_FFMPEG
        opaque |= bool(stream.decoder) || stream.codec != Omap1710Codec::none;
#endif
#ifdef FROND_MAEMO_ILBC
        opaque |= bool(stream.ilbcEncoder) || stream.ilbcRecord;
#endif
        return opaque;
    }

    static bool safe(const Omap1710::Impl& b) {
        return !b.usbCable && !b.usb.vbus && !b.bluetooth.backend.Connected() &&
            b.bluetooth.path.empty() && !b.wifi.router && !b.console.read &&
            !b.touchPressed && (b.cbus[0][0x16] & (1u << 5)) &&
            std::none_of(b.keyRows.begin(), b.keyRows.end(), [](uint8_t row) { return row != 0; }) &&
            std::none_of(b.uart.begin(), b.uart.end(), [](const auto& uart) { return uart.sir(); }) &&
            b.dsp.mp3Bytes.empty() &&
            std::none_of(b.dsp.streams.begin(), b.dsp.streams.end(), codecActive) &&
            (!b.mmc.remainingBlocks || b.mmc.present()) && nandControllerCanRestore(b.nand);
    }

    template <class A>
    static void timer(A& a, omap1::Timer& t) {
        a.Do32(t.control).Do32(t.load).Do64(t.deadline);
    }

    template <class A>
    static void gpio(A& a, GpioBank& g) {
        a.Do16(g.direction).Do16(g.output).Do16(g.input).Do16(g.wake).Do16(g.irqEnable).Do16(g.irqStatus)
            .Do32(g.sysconfig).Do32(g.edgeLow).Do32(g.edgeHigh);
    }

    template <class A>
    static void selections(A& a, std::array<int, 2>& selections) {
        for (auto& index : selections) {
            uint32_t encoded = index + 1;
            a.Do32(encoded);
            a.Require(encoded <= 32, "OMAP1710 IRQ selection");
            if constexpr (A::loading) index = a.ok() ? int(encoded) - 1 : -1;
        }
    }

    template <class A>
    static void bluetooth(A& a, Brf6150& radio) {
        a.DoEnum(radio.stage, Brf6150::active + 1).DoEnum(radio.ctsStage, Brf6150::operationalCts + 1);
        registers(a, radio.bootPacket);
        uint32_t bootBytes = radio.bootBytes;
        a.Do32(bootBytes);
        a.Require(bootBytes < radio.startupLength(), "OMAP1710 Bluetooth boot size");
        if constexpr (A::loading) radio.bootBytes = a.ok() ? bootBytes : 0;
        radio.hci.Transfer(a);
        a.Require(radio.hci.Valid(), "OMAP1710 Bluetooth protocol");
        queue(a, radio.replies, 4096, [&](auto& byte) { a.Do8(byte); });
        registers(a, radio.name);
        a.Do8(radio.scan).Do8(radio.authentication).Do8(radio.encryption)
            .Do64(radio.nextPoll).DoBool(radio.powered);
        a.Require(radio.nextPoll == UINT64_MAX, "external Bluetooth poll in live Nokia state");
    }

    template <class A>
    static void wifi(A& a, Cx3110x& radio) {
        radio.accessPoint.state(a);
        queue(a, radio.packets, Cx3110x::maxPackets,
              [&](auto& packet) { a.DoVector(packet, Cx3110x::maxTransfer); });
        queue(a, radio.dmaInput, Cx3110x::maxTransfer / 2, [&](auto& word) { a.Do16(word); });
        a.DoVector(radio.writeBytes, Cx3110x::maxTransfer);
        a.Do64(radio.clockNs).Do64(radio.routerPoll).Do64(radio.scanDone)
            .Do32(radio.scanFrequency).Do32(radio.enabledInterrupts).Do32(radio.interrupts).Do32(radio.uploaded)
            .Do32(radio.channel).Do32(radio.address).Do32(radio.position).Do32(radio.rxPosition)
            .Do16(radio.dmaLength).DoBool(radio.powered).DoBool(radio.selected).DoBool(radio.running)
            .DoBool(radio.header).DoBool(radio.directionRead).DoBool(radio.readLength);
        a.Require(radio.routerPoll == UINT64_MAX && radio.address <= 0x7f &&
                  radio.position <= Cx3110x::maxTransfer &&
                  (radio.packets.empty() ? radio.rxPosition == 0 : radio.rxPosition <= radio.packets.front().size()),
                  "OMAP1710 wireless state");
    }

    template <class A>
    static void mmc(A& a, Omap1710Mmc& mmc) {
        bool present = mmc.present();
        a.DoBool(present).DoBool(mmc.powered).DoBool(mmc.writing)
            .Do32(mmc.remainingBlocks).Do32(mmc.blockLength).Do32(mmc.cursor);
        registers(a, mmc.block);
        registers(a, mmc.regs);
        a.Require(mmc.remainingBlocks <= 2048 && mmc.blockLength <= mmc.block.size() &&
                  mmc.cursor <= mmc.blockLength &&
                  (!mmc.remainingBlocks || (present && mmc.blockLength && mmc.cursor < mmc.blockLength)),
                  "OMAP1710 MMC transfer");

        std::vector<uint8_t> card;
        if constexpr (!A::loading) {
            if (present) vsdMachineSave(mmc.card, card);
        }
        a.DoVector(card, 2048);
        if constexpr (A::loading) {
            if (!a.ok()) return;
            if (!present) {
                a.Require(card.empty(), "OMAP1710 absent MMC state");
                return;
            }
            // Mount sets up callbacks and identifies the current backing without touching its bytes.
            const auto remaining = mmc.remainingBlocks;
            a.Require(mmc.mount(false), "OMAP1710 MMC backing");
            mmc.remainingBlocks = remaining;
            if (a.ok()) a.Require(vsdMachineLoad(mmc.card, card.data(), card.size()), "OMAP1710 MMC protocol");
        }
    }

    template <class A>
    static void dsp(A& a, Omap1710Dsp& d) {
        for (auto& entry : d.entries) registers(a, entry);
        registers(a, d.registers);
        queue(a, d.replies, 4096, [&](auto& reply) { a.Do16(reply.command).Do16(reply.data); });
        registers(a, d.taskAddresses);
        for (auto& held : d.bufferHeld) a.DoBool(held);
        for (auto& stream : d.streams) {
            a.Do32(stream.map).Do32(stream.words).Do32(stream.rate).Do32(stream.channels).Do32(stream.frameSamples)
                .Do32(stream.phase).Do64(stream.next)
                .DoEnum(stream.sampleFormat, 3).DoBool(stream.active).DoBool(stream.record)
                .DoBool(stream.creditPending).DoBool(stream.endPending).DoBool(stream.endOk);
            a.Require(stream.words <= 0xffff && stream.rate && stream.rate <= 192000 &&
                      stream.channels && stream.channels <= 2 && stream.frameSamples <= 800 &&
                      stream.phase < stream.rate && !(stream.active && stream.record),
                      "OMAP1710 PCM stream");
        }
        a.Do16(d.icrMask).Do64(d.nextAudio).Do16(d.sendData).Do32(d.replySequence)
            .DoBool(d.microphoneFenced);
    }

    template <class A>
    static void board(A& a, Omap1710::Impl& b) {
        a.Do64(b.cycle).Do64(b.instructions).Do64(b.idleCycles).Do64(b.nextEvent)
            .DoBool(b.ioAccessed).DoBool(b.irq).DoBool(b.fiq).DoBool(b.poweredOff).DoBool(b.branchTiming);
        a.Require(b.cycle <= UINT64_MAX - Omap1710::cpuHz && b.instructions <= b.cycle && b.idleCycles <= b.cycle,
                  "OMAP1710 guest clocks");
        for (auto& i : b.interrupts) {
            a.Do32(i.pending).Do32(i.mask);
            registers(a, i.level);
            selections(a, i.active);
        }
        selections(a, b.cascadeBank);
        for (auto source : b.cascadeBank) a.Require(source < 4, "OMAP1710 cascade bank");
        a.Do64(b.rtcNext).Do32(b.rtcDay).Do32(b.rtcHour).Do32(b.rtcMinute).Do32(b.rtcSecond)
            .Do64(b.nextAdcSample).Do16(b.adcResult).Do32(b.batteryVoltageAdc).DoBool(b.batteryLevelSet)
            .Do16(b.rtcTemperatureShutdown);
        a.Require(b.rtcDay <= 65535 && b.rtcHour < 24 && b.rtcMinute < 60 && b.rtcSecond < 60,
                  "OMAP1710 RTC");
        b.usb.state(a);
        a.Do64(b.usbResetEnd).DoBool(b.usbCable).DoBool(b.charger);
        a.Require(b.usb.valid(), "OMAP1710 USB controller");
        mmc(a, b.mmc);
        registers(a, b.otg);
        for (auto& port : b.mcbsp) registers(a, port);
        dsp(a, b.dsp);
        registers(a, b.mpui);
        for (auto& uart : b.uart) {
            uart.state(a, 5);
            a.Do8(uart.modem).Do8(uart.modemDelta);
            a.Require(uart.valid(), "OMAP1710 UART");
        }
        bluetooth(a, b.bluetooth);
        wifi(a, b.wifi);
        for (auto& bank : b.gpio) gpio(a, bank);
        for (auto& t : b.mpuTimers) timer(a, t);
        timer(a, b.osTimer);
        registers(a, b.mpuio);
        registers(a, b.keyRows);
        for (auto& chip : b.cbus) registers(a, chip);
        a.Do32(b.cbusBits).Do32(b.cbusHeader).Do16(b.cbusWord);
        registers(a, b.uWire);
        a.Do16(b.uWireTx).DoBool(b.uWireReady);
        registers(a, b.display.pixels);
        registers(a, b.display.sossi);
        registers(a, b.display.dma);
        registers(a, b.display.hwa);
        a.Do64(b.display.deadline).Do32(b.display.frames).Do32(b.display.idIndex)
            .Do32(b.display.command).Do32(b.display.dataIndex);
        registers(a, b.panelRead);
        a.Do32(b.panelReadIndex).DoBool(b.panelAwake).DoBool(b.panelEnabled).DoBool(b.panelSelfTest);
        a.Do32(b.touchX).Do32(b.touchY).Do32(b.touchResult).Do32(b.touchReadIndex)
            .DoBool(b.touchPressed).DoBool(b.penIrqEnabled).DoBool(b.touchPressureHigh);
        a.Require(b.panelReadIndex <= b.panelRead.size() && b.touchX <= 4095 && b.touchY <= 4095 &&
                  b.touchReadIndex <= 2 && b.touchResult <= (4095u << 3), "OMAP1710 panel or touchscreen state");
        registers(a, b.pinMux);
        registers(a, b.i2c);
        registers(a, b.codec);
        for (auto& registersForTimer : b.gpTimers) registers(a, registersForTimer);
        registers(a, b.ulpd);
        registers(a, b.dspClocks);
        a.Do16(b.dspCkctl).Do16(b.secureClock);
        registers(a, b.clkm);
        registers(a, b.tc);
        registers(a, b.nandRegs);
        registers(a, b.nandEcc);
        a.Do32(b.eccBytes).Do32(b.eccRow).Do8(b.nandCommand).Do8(b.eccColumns).Do64(b.nandReadyAt);
        bool writeFailed = nandLastOperationFailed(b.nand);
        a.DoBool(writeFailed);
        if constexpr (A::loading) nandSetLastOperationFailed(b.nand, writeFailed);
        for (auto& channel : b.dma) registers(a, channel);
        registers(a, b.dmaGlobal);
        registers(a, b.dmaDone);
        a.Do16(b.dpll);
        a.Require(safe(b), "external or unsupported Nokia 770 state");
    }

    template <class A>
    static void memory(A& a, Omap1710::Impl& b) {
        for (auto* mem : {&b.dram, &b.sram, &b.dspRam, &b.nandPage})
            a.DoBuffer(mem->data.buffer, mem->data.size);
    }

    template <class S>
    static void save(Omap1710::Impl& b, S& state) {
        std::vector<uint8_t> bytes;
        CheckedWriter writer(bytes);
        board(writer, b);
        if (!writer.ok() || bytes.size() > maxBoardState) { state.NotifyError(); return; }
        auto boardChunk = state.GetChunk(ChunkType::omap1710, version);
        auto ramChunk = state.GetChunk(ChunkType::omap1710Memory, memoryVersion);
        if (!boardChunk || !ramChunk) { state.NotifyError(); return; }
        SaveChunkHelper boardHelper(*boardChunk), ramHelper(*ramChunk);
        boardHelper.Do32(bytes.size()).DoBuffer(bytes.data(), bytes.size());
        memory(ramHelper, b);
        cpuSave(b.core, state);
        systemStateSave(b.state, state);
        nandSave(b.nand, state);
    }

    static void load(Omap1710::Impl& b, SavestateLoader<ChunkType>& loader) {
        uint32_t boardVersion, ramVersion;
        auto* boardChunk = loader.GetChunkOrFail(ChunkType::omap1710, version, "OMAP1710 board", boardVersion);
        auto* ramChunk = loader.GetChunkOrFail(ChunkType::omap1710Memory, memoryVersion, "OMAP1710 memory", ramVersion);
        if (!boardChunk || !ramChunk || boardVersion < 1 || ramVersion != memoryVersion) {
            loader.NotifyError();
            return;
        }
        uint32_t size = boardChunk->Get32();
        if (size > maxBoardState) { loader.NotifyError(); return; }
        std::vector<uint8_t> bytes(size);
        boardChunk->GetBuffer(bytes.data(), bytes.size());
        StateReader reader(bytes.data(), bytes.size());
        board(reader, b);
        if (boardVersion < 2) {
            reader.Require(b.osTimer.deadline % 256 == 0, "OMAP1710 OS timer");
            b.osTimer.deadline /= 256;
        }
        if (!reader.complete() || !boardChunk->IsAtEnd()) { loader.NotifyError(); return; }
        LoadChunkHelper ramHelper(*ramChunk);
        memory(ramHelper, b);
        if (!ramChunk->IsAtEnd()) { loader.NotifyError(); return; }
        cpuLoad(b.core, loader);
        systemStateLoad(b.state, loader);
        nandLoad(b.nand, loader);
        if (!nandControllerCanRestore(b.nand)) loader.NotifyError();
    }
};

bool Omap1710::canSaveLive() const { return Omap1710SnapshotCodec::safe(*impl); }
void Omap1710::saveLive(Savestate<ChunkType>& state) { Omap1710SnapshotCodec::save(*impl, state); }
void Omap1710::saveLive(SavestateProbe<ChunkType>& state) { Omap1710SnapshotCodec::save(*impl, state); }
void Omap1710::loadLive(SavestateLoader<ChunkType>& loader) { Omap1710SnapshotCodec::load(*impl, loader); }

bool Omap1710::commitLive(Omap1710& prepared) {
    if (!nandRestoreController(impl->nand, prepared.impl->nand, prepared.impl->nandPage.data)) return false;
    std::swap(impl->nand, prepared.impl->nand);
    impl.swap(prepared.impl);
    return true;
}
bool Omap1710::liveMmcPresent() const { return impl->mmc.present(); }
