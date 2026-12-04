#include "sibo_condor.h"

#include <cassert>
#include <deque>
#include <iostream>
#include <vector>

namespace {
struct Peer {
    std::deque<uint8_t> in;
    std::vector<uint8_t> out;

    static uint_fast16_t read(void* context) {
        auto& q = static_cast<Peer*>(context)->in;
        if (q.empty()) return hostUartNone;
        const uint8_t byte = q.front();
        q.pop_front();
        return byte;
    }
    static void write(uint_fast16_t byte, void* context) {
        static_cast<Peer*>(context)->out.push_back(byte);
    }
};

void configure(sibo::Asic9& board, uint8_t control, uint16_t divisor) {
    board.out8(0x112, control | 3);
    board.out8(0x106, 0x83);
    board.out8(0x100, divisor);
    board.out8(0x102, divisor >> 8);
    assert(board.in8(0x100) == (divisor & 0xff));
    assert(board.in8(0x102) == divisor >> 8);
    board.out8(0x106, 3);
    board.out8(0x11a, 0x4f);
}

void mxBoard() {
    std::vector<uint8_t> rom(2 << 20);
    for (unsigned size : {1, 2}) {
        std::vector<uint8_t> ram(size << 20);
        sibo::Asic9 board(ram, rom, 1 << 20, nullptr, true, sibo::Asic9::mxHz, true);
        const uint16_t probe = size == 1 ? 0x30ee : 0x70ee;
        const auto aliasesBase = [&board](uint8_t page) {
            board.out8(0x28, page);
            board.write16(0, 0xe3e1);
            board.write16(0x60000, 0);
            return board.read16(0) == 0;
        };
        board.out8(0x32, 0xc1);
        board.out16(0x30, 0xb0ee);
        assert(aliasesBase(0x40));
        board.out16(0x30, 0x70ee);
        assert(aliasesBase(0x10) == (size == 1));
        board.out16(0x30, probe);
        assert(!aliasesBase(size == 1 ? 4 : 0x10));
        board.out8(0x28, (size << 4) - 1);
        board.write16(0x6fffe, 0x30ee);
        assert(board.read16(0x6fffe) == 0x30ee);
        board.out8(0x28, size << 4);
        assert(board.read16(0x60000) == 0xffff);

        assert(board.clockDivider() == 1);
        board.out8(0x30, 0x44);
        assert(board.in16(0x30) == ((probe & 0xff00) | 0x44));
        assert(board.clockDivider() == 3);
        board.advanceCpu(3600);
        assert(board.peripheralClockCount() == 1000);
        board.out8(0x30, 0xee);
        assert(board.clockDivider() == 1);
        board.out16(0x02, 0x0100);
        board.setDoor(true);
        assert(board.takeNmi() && (board.in8(0x04) & 4));
        board.out16(0x08, 0x0300);
        assert(board.in8(0x04) & 4);
        board.out8(0x36, 0);
        assert(!(board.in8(0x04) & 4));
        board.setDoor(false);
        assert(board.takeNmi() && (board.in8(0x04) & 4));
    }
}

void mxUarts() {
    std::vector<uint8_t> ram(2 << 20), rom(2 << 20);
    sibo::Asic9 board(ram, rom, 1 << 20, nullptr, true, sibo::Asic9::mxHz, true);
    board.out16(0x18, 0x2000);
    board.out16(0x16, 0x2fff);
    board.out8(0x14, 0);
    board.write16(0x20000, 0xbeef);
    assert(board.read16(0x20000) == 0xbeef && !board.takeNmi());
    board.write16(0x1fffe, 0xabba);
    assert(board.read16(0x1fffe) == 0 && board.takeNmi());
    board.out8(0x38, 0);
    board.out8(0x15, 0);
    sibo::MxUarts chip;
    chip.connect(board);
    Peer cable, ir;
    auto* serial = chip.serialPort();
    auto* infrared = chip.irPort();
    assert(serial->Attach(Peer::read, Peer::write, nullptr, nullptr, &cable));
    SerialHostHooks hooks{&ir, Peer::read, Peer::write};
    assert(infrared->SetHooks(&hooks));

    const auto configureUart = [&board](uint16_t port) {
        board.out8(port + 6, 0x83);
        board.out16(port, 0xff02);
        board.out8(port + 2, 0);
        assert(board.in8(port) == 2 && board.in8(port + 1) == 0xff);
        board.out8(port + 6, 3);
        board.out8(port + 4, 0x87);
        board.out8(port + 8, 3);
    };
    configureUart(0x40);
    configureUart(0x50);
    assert(!serial->ReceiverEnabled() && !infrared->PowerEnabled());
    board.out16(0x2c, 0x6000);
    assert(serial->ReceiverEnabled() && serial->Mode().baud == 115200);
    assert(!infrared->PowerEnabled());
    board.out8(0x3c, 0x32);
    assert(infrared->ReceiveEnabled() && infrared->Mode().baud == 115200);
    board.out16(0x08, 0x0300);
    assert(board.in16(0x08) == 0x0300);
    board.out8(0x42, 1);
    board.out8(0x52, 1);
    board.out8(0x40, 0xc0);
    board.out8(0x50, 0x51);
    cable.in = {0x91};
    ir.in = {0xc1};
    serial->Kick();
    infrared->Kick();
    board.advance(666);
    assert(cable.out.empty() && ir.out.empty() && board.irqVector() < 0);
    board.advance(1);
    assert(cable.out == std::vector<uint8_t>{0x51} && ir.out == std::vector<uint8_t>{0xc0});
    assert(board.in16(0x06) == 0x0300 && board.irqVector() == 0x76);
    board.acknowledgeIrq(0x76);
    assert(board.in8(0x40) == 0xc1 && board.irqVector() < 0);
    board.out8(0x0a, 0);
    assert(board.irqVector() == 0x77 && board.in8(0x50) == 0x91);
    assert(board.irqVector() < 0);
    board.out8(0x3c, 0x30);
    assert(!infrared->PowerEnabled() && serial->ReceiverEnabled());
    board.out16(0x2c, 0);
    assert(!serial->ReceiverEnabled());
}
}

int main() {
    mxBoard();
    mxUarts();
    std::vector<uint8_t> ram(256 << 10), rom(1 << 20);
    rom[0xa0000] = 0xe9;
    rom[0xffff0] = 0xea;
    sibo::Asic9 board(ram, rom, ram.size());
    sibo::Condor chip;
    chip.connect(board);
    assert(board.read8(0xa0000) == 0xe9 && board.read8(0xffff0) == 0xea);
    Peer cable, ir;
    assert(chip.Attach(Peer::read, Peer::write, nullptr, nullptr, &cable));
    SerialHostHooks hooks{&ir, Peer::read, Peer::write};
    assert(chip.irPort()->SetHooks(&hooks));
    assert(!chip.irPort()->SetHooks(&hooks));

    configure(board, 0x50, 4);
    assert(board.in8(0x11c) & 0x40);
    assert(chip.Mode().baud == 57600 && chip.ReceiverEnabled() && !chip.irPort()->ReceiveEnabled());
    chip.SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
    assert((board.in8(0x10c) & 0xf0) == (hostUartCts | hostUartDsr | hostUartDcd));
    board.out8(0x108, 3);
    assert(chip.WantsInput());
    board.out8(0x08, 0x10);
    board.out16(0x110, 0xff5a);
    assert(board.in8(0x111) == 0xff);
    board.advance(1333);
    assert(cable.out.empty() && board.irqVector() < 0);
    board.advance(1);
    assert(cable.out == std::vector<uint8_t>{0x5a} && board.irqVector() == 0x7c);
    board.out8(0x11e, 1);
    assert(board.irqVector() < 0);
    board.out8(0x102, 2);
    assert(board.irqVector() == 0x7c && board.in8(0x104) == 2);
    assert(board.in8(0x104) == 1 && board.irqVector() < 0);
    board.out8(0x102, 0);

    configure(board, 0x50, 12);
    assert(chip.Mode().baud == 19200);
    cable.in = {0x91};
    chip.Kick();
    board.advance(3999);
    assert(board.in8(0x11c) & 1);
    board.advance(1);
    assert(!(board.in8(0x11c) & 1));
    assert(!(board.in8(0x118) & 4));
    board.advance(16000);
    assert(!(board.in8(0x11c) & 0x40));
    assert(board.in8(0x118) & 4);
    assert(board.irqVector() == 0x7c && board.in8(0x110) == 0x91);
    assert(board.irqVector() < 0);

    uint32_t drops, rises;
    assert(chip.DtrEdges(drops, rises) && drops == 0 && rises == 1);
    configure(board, 0xc8, 24);
    assert(chip.DtrEdges(drops, rises) && drops == 1 && rises == 1);
    const auto disabled = chip.DisableCount();
    assert(chip.irPort()->PowerEnabled() && chip.irPort()->ReceiveEnabled());
    assert(!chip.ReceiverEnabled() && chip.irPort()->Mode().baud == 9600);
    ir.in = {0xc0, 0xc1};
    cable.in = {0xff};
    chip.irPort()->Kick();
    board.out8(0x110, 0x5e);
    board.advance(16000);
    assert(ir.out == std::vector<uint8_t>{0x5e});
    assert(cable.out.size() == 1 && cable.in.size() == 1);
    assert(board.in8(0x110) == 0xc0 && board.in8(0x110) == 0xc1);
    board.out8(0x112, 0);
    assert(!chip.irPort()->PowerEnabled() && chip.DisableCount() == disabled);
    std::cout << "PASS: Condor and ASIC9MX UART rates, FIFO timing, interrupts and infrared routing\n";
}
