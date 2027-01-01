#pragma once
#include "be300_board.h"
#include "mips_state.h"

// Restore into a fresh board with its own CPU. Discard the runner after loading.
template<class A>
void be300State(A& a, Be300Board& b, MipsCpu& cpu, bool detachStorage = false) {
    uint32_t version = b.cf.program ? 9 : 8;
    a.Do32(version).Require(version >= 1 && version <= 9, "BE-300 version");
    cpu.state(a);
    b.units.state(a);
    if constexpr (A::loading) {
        cpu.syncVr4131Config(b.units.vtDiv());
        b.raw.resize(528 * 32768);
    }
    a.Require(b.raw.size() == 528 * 32768, "BE-300 NAND")
        .DoBuffer(b.rom, sizeof b.rom).DoBuffer(b.raw.data(), b.raw.size())
        .DoBuffer(b.ram.data(), b.ram.size()).DoBuffer(b.asic.data(), b.asic.size())
        .Do32(b.command).Do32(b.address).Do32(b.addressBytes).Do32(b.column).Do32(b.page)
        .DoBuffer(b.buffer, sizeof b.buffer).Do8(b.status).Do32(b.symbols).Do64(b.parity)
        .Require(b.page < 32768 && b.addressBytes <= 3 && b.symbols <= 6, "NAND latch")
        .DoBool(b.resetRequested).Do32(b.scan).Do32(b.penX).Do32(b.penY).Do32(b.bank)
        .DoBool(b.down).Do32(b.interruptLines);
    if (version >= 2) a.Do64(b.watchdog).Do8(b.contrast).Do8(b.shift);
    if (version >= 3)
        a.Do64(b.audioClock).Do32(b.audioPhase).Do32(b.dmaBank).Do32(b.dmaOffset)
            .Do32(b.buzzerPhase).DoBool(b.doubleRate)
            .Require(b.dmaBank <= 1 && b.audioPhase < 44100 && b.audioClock < b.units.hz, "BE-300 audio");
    else b.doubleRate = b.asic[0x3c0] & 128;
    auto& e = b.eeprom;
    a.DoBuffer(e.bytes, sizeof e.bytes).Do8(e.address).Do8(e.shift).Do8(e.bits)
        .DoEnum(e.phase, 5).DoBool(e.scl).DoBool(e.sda).DoBool(e.output)
        .Require(e.bits <= 8 && b.bank <= 1, "BE-300 input");
    // The machine attaches the separately saved card before restoring its socket.
    uint32_t sectors = version >= 4 ? b.cf.bus.sectors : 0;
    if (version >= 4) a.Do32(sectors);
    a.Require(detachStorage || sectors == b.cf.bus.sectors, "BE-300 CF size");
    a.Require(version < 9 || sectors, "BE-300 CF programming without card");
    if (version >= 5) b.cf.camera.state(a);
    uint8_t expected = b.cf.link ? uint8_t(b.cf.link->kind) : 0;
    uint8_t card = version >= 7 ? expected : 0;
    if (version >= 7) a.Do8(card);
    a.Require(card == expected && (bool(sectors) + bool(card) + b.cf.camera.inserted <= 1), "BE-300 CF slot");
    if (b.cf.link) b.cf.link->state(a);
    if (sectors) {
        auto& cfg = b.cf.config;
        a.Do8(cfg.option).Do8(cfg.status).Do8(cfg.pins).Do8(cfg.copy);
        b.cf.ata.SaveLoad(a);
        a.Require(b.cf.ata.ValidTransfer(sectors), "BE-300 CF transfer");
        if (version >= 9)
            a.Do64(b.cf.program).Require(b.cf.program && b.cf.program < b.units.hz &&
                (b.cf.ata.Writing() || (b.cf.ata.PendingIrq() && !b.cf.ata.Reading())), "BE-300 CF program time");
        // An offline card move leaves the saved controller with no medium to flush.
        if (detachStorage) b.detachCf();
    }
    // The peer belongs to the host. Reopen an attached port with empty host queues.
    if (version >= 6) {
        bool attached = bool(b.dock);
        auto& u = b.uart;
        a.DoBool(attached).DoBool(b.socketEvent).Do32(b.dockClocks)
            .Do8(b.setupIndex).Do8(b.lineState)
            .DoBuffer(b.usbFifo,sizeof b.usbFifo)
            .Do8(u.ier).Do8(u.lcr).Do8(u.mcr).Do8(u.msr).Do8(u.scratch)
            .Do8(u.dll).Do8(u.dlm).DoBool(u.empty)
            .Require(!attached || b.asic[0x8010] == 8 || b.asic[0x8010] == 12, "BE-300 dock")
            .Require(b.dockClocks < 1024, "BE-300 dock clock");
        if constexpr (A::loading)
            if (attached) b.dock = std::make_shared<be300::DockLink>();
    }
    // Older sessions finished every drawing, DMA and NAND command at once.
    if (version >= 8)
        for (auto busy : {&b.drawBusy, &b.lineBusy, &b.nandBusy, &b.dmaBusy, &b.readBusy})
            a.Do64(*busy).Require(*busy < b.units.hz, "BE-300 busy time");
}
