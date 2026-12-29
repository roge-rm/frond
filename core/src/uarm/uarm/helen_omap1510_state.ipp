#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"

namespace {
constexpr uint32_t omapStateVersion = 10, helenRadioStateVersion = 11, helenAddressStateVersion = 12,
                   helenWakeStateVersion = 13, helenStateVersion = 14;
}

void HelenOmap1510::preserveRtcFrom(const HelenOmap1510& previous) {
    impl->rtc = previous.impl->rtc;
    impl->i2c.rtcRegisters = previous.impl->i2c.rtcRegisters;
    const auto due = impl->rtc.nextSecond;
    impl->rtc.nextSecond = due > previous.cycles() ? due - previous.cycles() : 1;
}

template <typename Helper>
void HelenOmap1510::DoSaveLoad(Helper& h, uint32_t version, bool loading) {
    auto& state = *impl;
    h.Do64(state.cycle).Do64(state.osExpirations)
        .DoBool(state.irq).DoBool(state.fiq).DoBool(state.bootWindow).Do32(state.dpll);
    for (auto* intc : {&state.level1, &state.level2}) {
        h.Do32(intc->pending).Do32(intc->mask);
        for (auto& line : intc->level) h.Do32(line);
        for (auto& active : intc->active) h.Do32(active);
    }
    const auto timer = [&](Timer& t) {
        h.Do32(t.control).Do32(t.load).Do64(t.deadline);
    };
    for (auto& t : state.mpuTimers) timer(t);
    timer(state.osTimer);

    auto& r = state.rtc;
    for (auto& part : r.now) h.Do8(part);
    for (auto& part : r.external) h.Do8(part);
    for (auto& part : r.alarm) h.Do8(part);
    h.Do8(r.control).Do8(r.status).Do8(r.interrupts).Do16(r.compensation).Do64(r.nextSecond);

    auto& i = state.i2c;
    h.Do16(i.control).Do16(i.status).Do16(i.remaining)
        .DoBool(i.addressByte).Do8(i.rtcPointer).Do8(i.codecPointer);
    for (auto& reg : i.registers) h.Do16(reg);
    h.DoBuffer(i.rtcRegisters.data(), i.rtcRegisters.size());
    h.DoBuffer(i.codecRegisters.data(), i.codecRegisters.size());

    state.uart1.state(h, version);
    state.uart3.state(h, version);

    auto& l = state.lcd;
    h.Do32(l.control).Do32(l.status).Do32(l.subpanel).Do16(l.dmaControl)
        .Do64(l.nextFrame).Do32(l.frame);
    for (auto& reg : l.timing) h.Do32(reg);
    for (auto& reg : l.dmaAddress) h.Do16(reg);

    auto& keys = state.keypad;
    h.Do16(keys.pressed).Do16(keys.columns).Do16(keys.mask).Do16(keys.status).DoBool(keys.irq);
    for (auto* pins : {&state.gpio, &state.mpuio}) {
        h.Do16(pins->inputs).Do16(pins->output).Do16(pins->direction).Do16(pins->mask)
            .Do16(pins->edge).Do16(pins->status).Do16(pins->extra).Do16(pins->event)
            .Do16(pins->debounce).Do16(pins->latch);
    }
    for (auto& reg : state.pwl) h.Do8(reg);
    h.DoBool(state.penDown).Do16(state.penX).Do16(state.penY).Do8(state.adcCommand);
    for (auto& reg : state.uWire) h.Do16(reg);
    for (auto& channel : state.dma)
        for (unsigned n = 0; n < 4; ++n) h.Do16(channel.regs[n]);
    for (auto* port : {&state.mcbsp2, &state.mcbsp3}) {
        for (auto& reg : port->registers) h.Do16(reg);
        h.DoBool(port->receiveReady);
    }
    h.DoBool(state.watchdogUnlock).Do32(state.watchdogMode)
        .Do32(state.watchdogControl).Do32(state.watchdogLoad);
    for (auto& reg : state.registers) h.Do32(reg.value);
    h.DoBuffer(state.sram.data.buffer, sramSize);
    h.DoBuffer(state.dspRam.data.buffer, dspRamSize);
    if (version >= 2)
        for (auto& mailbox : state.armToDsp)
            h.Do16(mailbox.data).Do16(mailbox.command).DoBool(mailbox.pending);
    if (version >= 3) state.dsp.state(h, version);
    if (version >= 5) state.usb.state(h);
    if (version >= 6) {
        state.bluetooth.state(h);
        h.Do8(state.uart1.modemDelta);
    }
    if (version >= 7) {
        state.sd.state(h);
        h.Do16(state.mcbsp2.received).Do16(state.mcbsp3.received);
    }
    if (version >= 9) {
        h.Do64(state.nextDma);
        for (auto& ch : state.dma) {
            for (unsigned n = 4; n < ch.regs.size(); ++n) h.Do16(ch.regs[n]);
            h.Do32(ch.source).Do32(ch.destination).Do16(ch.elements).Do16(ch.frames);
        }
    }
    if (version >= 10) {
        h.DoBool(state.inputChanged).Do64(state.idle.cycle).Do32(state.idle.cpsr).Do32(state.idle.spsr);
        for (auto& reg : state.idle.regs) h.Do32(reg);
    } else {
        state.inputChanged = false;
        state.idle = {};
    }
    if (!state.board.helen) return;
    // The CPU's own record has no place for a wait on this core.
    h.DoBool(state.savedWait).Do32(state.keypad.cover);
    auto& parts = state.extras;
    parts.uart2.state(h, version);
    h.Do8(parts.uart2.modem).Do8(parts.uart2.modemDelta).Do64(state.nextPanelWord);
    parts.keyboard.state(h);
    for (auto& panel : parts.panels.panels) panel.state(h);
    parts.mmc.state(h);
    for (auto& count : parts.stoppedCount) h.Do32(count);
    for (auto& reg : parts.registers) h.Do32(reg.value);
    bool disk = parts.disk != nullptr;
    h.DoBool(disk);
    // Whether a chip is in the socket is the machine's business, checked before this.
    if (disk && parts.disk) parts.disk->State(h, true);
    if (version >= helenStateVersion) h.Do64(state.usbResetEnd);
    else if (loading) state.usbResetEnd = UINT64_MAX;
    if (loading && version < helenWakeStateVersion) state.helenBluetoothWakeUntil = 0;
    if (version >= helenRadioStateVersion) {
        state.helenBluetooth->state(h, loading, version >= helenAddressStateVersion);
        h.Do8(state.uart1.modem);
        if (version >= helenWakeStateVersion) h.Do64(state.helenBluetoothWakeUntil);
        if (version == helenRadioStateVersion) {
            uint64_t oldResetDeadline = UINT64_MAX;
            h.Do64(oldResetDeadline);
        }
    }
}

template <typename State>
void HelenOmap1510::SaveTo(State& state) {
    cpuSave(cpu(), state);
    systemStateSave(impl->state, state);
    const uint32_t version = impl->board.helen ? helenStateVersion : omapStateVersion;
    auto* chunk = state.GetChunk(ChunkType::omap1510, version);
    if (!chunk) {
        state.NotifyError();
        return;
    }
    impl->bluetooth.backend->Address(impl->bluetooth.address);
    impl->savedWait = waiting();
    SaveChunkHelper helper(*chunk);
    DoSaveLoad(helper, version, false);
}

void HelenOmap1510::Save(Savestate<ChunkType>& state) { SaveTo(state); }
void HelenOmap1510::Save(SavestateProbe<ChunkType>& state) { SaveTo(state); }

void HelenOmap1510::Load(SavestateLoader<ChunkType>& state) {
    uint32_t version;
    const uint32_t maxVersion = impl->board.helen ? helenStateVersion : omapStateVersion;
    auto* chunk = state.GetChunkOrFail(ChunkType::omap1510, maxVersion, "OMAP1510", version);
    if (!chunk) return;
    const bool hadBootWindow = impl->bootWindow;
    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper, version, true);
    const bool bluetoothPowered = impl->board.tungstenT && impl->keypad.columns & bluetoothPower;
    if (version >= 6) impl->bluetooth.powered = bluetoothPowered;
    else impl->bluetooth.setPower(bluetoothPowered, false);
    if (version < helenRadioStateVersion) impl->uart1.modem = bluetoothPowered ? hostUartCts : 0;
    if (!chunk->IsAtEnd()) {
        state.NotifyError();
        return;
    }

    bool activeDma = false;
    for (const auto& ch : impl->dma) {
        if (!ch.enabled()) continue;
        const unsigned request = ch.request();
        const bool boardRequest = impl->board.helen && (request == Impl::panelRequest || request == 14 || request == 15 ||
                                                       request == sirDmaTx || request == sirDmaRx ||
                                                       request == HelenMmc::dmaTx || request == HelenMmc::dmaRx ||
                                                       (impl->helenCamera && request == HelenCamera::request));
        if ((request != 16 && request != 17 && !boardRequest) || !ch.elements || !ch.frames) {
            state.NotifyError();
            return;
        }
        activeDma = activeDma || !boardRequest;
    }
    if (impl->board.helen) {
        const auto& parts = impl->extras;
        if ((activeDma && impl->nextDma == UINT64_MAX) || !parts.uart2.valid() || !parts.keyboard.valid() ||
            (parts.disk && !parts.disk->StateValid()) || version < omapStateVersion ||
            !impl->helenBluetooth->valid() || (impl->uart1.modem & ~hostUartCts) ||
            impl->helenBluetooth->localAddress()[5] != 2) {
            state.NotifyError();
            return;
        }
        if (parts.phone) parts.phone->services().setBluetoothAddress(impl->helenBluetooth->localAddress());
        if (parts.disk) impl->extras.disk->InvalidateReads();
    } else if (activeDma != (impl->nextDma != UINT64_MAX) || (activeDma && impl->nextDma <= impl->cycle)) {
        state.NotifyError();
        return;
    }

    const auto validSelection = [](const auto& intc) {
        return std::all_of(intc.active.begin(), intc.active.end(), [](int s) { return s >= -1 && s < 32; });
    };
    if (!validSelection(impl->level1) || !validSelection(impl->level2) || impl->lcd.frame > 1 ||
        !impl->dsp.valid() || !impl->uart1.valid() || !impl->uart3.valid() || !impl->usb.valid() ||
        !impl->bluetooth.valid() || !impl->sd.valid() || impl->uart1.modemDelta > 0x0f) {
        state.NotifyError();
        return;
    }
    if (!impl->bootWindow && hadBootWindow)
        memRegionRemove(bus(), loaderFlashBase, flashSize, impl->rom);
    else if (impl->bootWindow && !hadBootWindow &&
             !memRegionAdd(bus(), loaderFlashBase, flashSize, Impl::accessBootFlash, impl->rom)) {
        state.NotifyError();
        return;
    }

    if (version == 3 && impl->dsp.ready) {
        impl->dsp.initialiseMessages(impl->dspShared());
        for (auto& player : impl->dsp.playback)
            if (player.stream.running) player.requestAt = impl->cycle + 1;
    }
    impl->dsp.updateRequestDeadline();
    cpuLoad(cpu(), state);
    systemStateLoad(impl->state, state);
    if (impl->board.helen && impl->savedWait) cpuArm920BeginWait(cpu());
    // Older sessions always used the high level for an open slider.
    if (version < 8) setSliderOpen(true);
    impl->fault = false;
}
