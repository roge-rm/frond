#include "sibo_asic5.h"
#include "sibo_scanner.h"

#include <cassert>
#include <deque>
#include <iostream>
#include <vector>

namespace {
struct Peer {
    std::deque<uint8_t> input;
    std::vector<uint8_t> output;
    unsigned detached = 0;
    static uint_fast16_t read(void* context) {
        auto& in = static_cast<Peer*>(context)->input;
        if (in.empty()) return hostUartNone;
        const uint8_t byte = in.front();
        in.pop_front();
        return byte;
    }
    static void write(uint_fast16_t byte, void* context) {
        static_cast<Peer*>(context)->output.push_back(byte);
    }
    static void detach(void* context) { ++static_cast<Peer*>(context)->detached; }
};

uint8_t query(sibo::Asic9& board, uint8_t command) {
    board.out8(0x8c, command);
    return board.in8(0x8a);
}

void write(sibo::Asic9& board, uint8_t reg, uint8_t value) {
    board.out8(0x8c, 0x80 | reg);
    board.out8(0x8a, value);
}

void accessoryRom() {
    std::vector<uint8_t> ram(0x40000), boot(0x80000), rom(sibo::ThreeLink::romBytes);
    sibo::Asic9 board(ram, boot, 0x40000, nullptr, true, sibo::Asic9::oscillatorHz, false, true);
    sibo::ThreeLink link;
    rom[0x6000] = 0x11;
    rom[0x6001] = 0x22;
    rom[0x16000] = 0x33;
    rom[0x16022] = 0x44;
    link.connect(board, 7);
    link.setRom(std::move(rom));
    board.out8(0x8e, 0x70);
    assert(query(board, 0x43) == 5);
    write(board, 7, 2);
    board.out8(0x8c, 0x93);
    board.out8(0x8a, 0x60);
    board.out8(0x8a, 0x40);
    assert(query(board, 0xd0) == 0x11);
    assert(board.in8(0x8a) == 0x22);
    write(board, 7, 0);
    write(board, 3, 0x60);
    assert(query(board, 0xc0) == 0x33);
    write(board, 2, 2);
    write(board, 1, 0x22);
    assert(query(board, 0xc0) == 0x44);
    assert(query(board, 0xc0) == 0x44);
    write(board, 2, 1);
    assert(query(board, 0xc0) == 0);
}

void scannerPackets() {
    using Bytes = std::vector<uint_fast16_t>;
    sibo::WorkaboutScanner scanner;
    const auto read = [&scanner] {
        Bytes bytes;
        while (scanner.pending()) bytes.push_back(scanner.read());
        return bytes;
    };
    assert(scanner.scan("A13"));
    assert((read() == Bytes{'A', '1', '3', 13}));

    for (const auto byte : {0x04, 0xa3, 0x04, 0x00, 0xff, 0x54}) scanner.write(byte);
    assert(read().empty());
    for (const auto byte : {0x04, 0xa3, 0x04, 0x00, 0xff, 0x55}) scanner.write(byte);
    assert((read() == Bytes{0x0b, 0xa4, 0x00, 0x00, 'S', 'E', '1', '2', '2', '3', 0, 0xfd, 0xf1}));
    assert(scanner.scan("A13"));
    assert((read() == Bytes{'A', '1', '3'}));
    for (const auto byte : {0x15, 0xc6, 0x04, 0x08, 0xff, 0xee, 0x01, 0x16, 0x04,
                           0x17, 0x1e, 0x07, 0x01, 0x0b, 0x01, 0x68, 0x0d, 0x6a,
                           0x0a, 0xeb, 0x03, 0xfa, 0xf1})
        scanner.write(byte);
    assert((read() == Bytes{4, 0xd0, 0, 0, 0xff, 0x2c}));
    assert(scanner.scan("A13"));
    assert((read() == Bytes{10, 0xf3, 0, 0, 3, 'A', '1', '3', 13, 10, 0xfe, 0x44}));

    assert(scanner.scan("A13"));
    assert(scanner.read() == 10);
    scanner.write(0x04);
    scanner.write(0xa3);
    scanner.write(0x04);
    scanner.clearTransfer();
    assert(!scanner.pending());
    assert(scanner.scan("A13", true));
    assert((read() == Bytes{'A', '1', '3', 13}));
    assert(scanner.scan("A13"));
    assert((read() == Bytes{10, 0xf3, 0, 0, 3, 'A', '1', '3', 13, 10, 0xfe, 0x44}));

    for (const auto byte : {0x84, 0xe0, 0x02, 0x00, 0xfe, 0x9a}) scanner.write(byte);
    assert((read() == Bytes{0x84, 0xd0, 1, 0, 0xfe, 0xab, hostUartNone,
                           0x84, 0xf1, 1, 0, 0xfe, 0x8a, hostUartNone}));
}

void scannerHandshake(sibo::Asic9& board) {
    sibo::ThreeLink link;
    Peer peer;
    link.connect(board, 2);
    link.setScannerAttached();
    assert(link.Attach(Peer::read, Peer::write, nullptr, Peer::detach, &peer));
    board.out8(0x8e, 4);
    board.out8(0x08, 0x10);
    board.out16(0x2c, 0x0400);
    write(board, 1, 0x81);
    write(board, 2, 3);
    write(board, 8, 6);
    write(board, 11, 0xff);
    write(board, 10, 0xf7);
    write(board, 6, 1);
    link.SetInputs(hostUartCts | hostUartDsr | hostUartDcd);

    assert(query(board, 0xc8) & 1);
    peer.input = {0x91, 0xc2};
    write(board, 3, 2);
    link.Kick();
    assert(peer.input.size() == 2);
    write(board, 3, 0);
    link.Kick();
    board.advance(8000);
    assert((query(board, 0xc8) & 0x21) == 0x20);
    assert(query(board, 0xc9) == 0x91);
    board.advance(8000);
    assert((query(board, 0xc8) & 0x21) == 0x21);
    assert(query(board, 0xc9) == 0xc2);
    link.Detach();
}

}

int main() {
    std::vector<uint8_t> ram(256 << 10), rom(2 << 20);
    sibo::Asic9 board(ram, rom, ram.size());
    sibo::ThreeLink link;
    link.connect(board);
    Peer peer;

    board.out8(0x8e, 0x10);
    assert(query(board, 0x43) == 0);
    assert(link.Attach(Peer::read, Peer::write, nullptr, Peer::detach, &peer));
    assert(!link.Attach(Peer::read, Peer::write, nullptr, nullptr, &peer));
    assert(query(board, 0x43) == 5);
    assert(query(board, 0x42) == 0);
    board.out8(0x8e, 0x02);
    assert(query(board, 0x43) == 0);
    board.out8(0x8e, 0x10);
    board.out8(0x08, 0x04);
    board.out16(0x2c, 0x9000);

    write(board, 2, 1);
    write(board, 8, 6);
    write(board, 11, 0xff);
    write(board, 10, 0xf7); // 9600 baud, 8N1
    assert(link.Mode().baud == 9600);
    write(board, 10, 0xfc);
    assert(link.Mode().baud == 19200);
    write(board, 10, 0xf7);
    write(board, 6, 7);
    assert(board.irqVector() == 0x7a && query(board, 0xc7) == 2);

    link.SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
    assert(query(board, 0xc7) == 6);
    assert(query(board, 0xc8) == 0x08);
    assert(query(board, 0xc7) == 2);
    write(board, 3, 6);
    uint64_t time;
    bool dtr;
    assert(link.ModemSide(time, dtr) && dtr && link.WantsInput());

    write(board, 9, 0x55);
    write(board, 9, 0xab);
    assert(query(board, 0xc8) == 0x10 && board.irqVector() == -1);
    board.advance(1000);
    board.out16(0x2c, 0x8000);
    board.advance(16000);
    assert(peer.output.empty() && !link.WantsInput());
    board.out16(0x2c, 0x9000);
    board.advance(6999);
    assert(peer.output.empty());
    board.advance(1);
    assert(peer.output == std::vector<uint8_t>{0x55});
    assert(query(board, 0xc8) == 0x18 && board.irqVector() == 0x7a);
    board.advance(8000);
    assert((peer.output == std::vector<uint8_t>{0x55, 0xab}));
    assert(query(board, 0xc8) == 0x08);

    write(board, 6, 5);
    peer.input = {0x91, 0xc2};
    link.Kick();
    board.advance(7999);
    assert(board.irqVector() == -1);
    board.advance(1);
    assert(board.irqVector() == 0x7a && query(board, 0xc7) == 1);
    board.advance(8000);
    assert(query(board, 0xc7) == 5);
    assert(query(board, 0xc8) == 0x68);
    assert(query(board, 0xc9) == 0x91 && board.irqVector() == -1);

    write(board, 9, 0xdd);
    board.out8(0x84, 0);
    board.advance(8000);
    assert(peer.output.size() == 2 && query(board, 0x43) == 5);
    assert(!link.ReceiverEnabled() && link.DisableCount() == 1);
    uint32_t drops, rises;
    assert(link.DtrEdges(drops, rises) && drops == 1 && rises == 1);
    // A reopen in the same guest slice waits for the host to clear old input.
    peer.input = {0x55};
    write(board, 2, 1);
    write(board, 8, 6);
    write(board, 3, 6);
    assert(peer.input.size() == 1);
    peer.input = {0x41};
    link.Kick();
    board.advance(8000);
    assert(query(board, 0xc8) & 0x20);
    assert(query(board, 0xc9) == 0x41);

    link.Detach();
    assert(peer.detached == 1 && query(board, 0x43) == 0 && board.irqVector() == -1);
    for (unsigned channel : {2u, 3u}) {
        link.connect(board, channel);
        assert(link.Attach(Peer::read, Peer::write, nullptr, Peer::detach, &peer));
        assert(query(board, 0x43) == 0);
        board.out8(0x8e, 1u << channel);
        assert(query(board, 0x43) == 0x0d);
        board.out8(0x08, 1u << (channel + 2));
        board.out16(0x2c, 0x100u << channel);
        write(board, 2, 3);
        write(board, 8, 6);
        write(board, 11, 0xff);
        write(board, 10, 0xf7);
        write(board, 6, 2);
        assert(board.irqVector() == int(0x7a + channel));
        write(board, 9, 0x40 + channel);
        board.advance(8000);
        assert(peer.output.back() == 0x40 + channel);
        link.Detach();
        assert(board.irqVector() == -1 && query(board, 0x43) == 0);
        board.out8(0x8e, 0x10);
    }
    accessoryRom();
    scannerPackets();
    scannerHandshake(board);
    std::cout << "ASIC5 3-Link selection, UART timing, modem lines, interrupts and reset passed\n";
}
