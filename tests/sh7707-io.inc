#include "sh7707_io.h"

#include <cassert>

namespace {

void testIo() {
    struct Signals {
        uint16_t sample{641};
        unsigned samples{};
        unsigned lastChannel{};
        uint8_t dac{};
        bool dacEnabled{};
        unsigned writes{};
        uint8_t byte{};
        bool irda{};
    } signals;

    Sh7707::Io io({
        &signals,
        [](void* context, unsigned channel) -> uint16_t {
            auto& state = *static_cast<Signals*>(context);
            ++state.samples;
            state.lastChannel = channel;
            return state.sample + channel;
        },
        [](void* context, unsigned channel, uint8_t sample, bool enabled) {
            auto& state = *static_cast<Signals*>(context);
            if (channel == 1) {
                state.dac = sample;
                state.dacEnabled = enabled;
            }
        },
        [](void* context, unsigned channel, uint8_t byte, bool irda) {
            auto& state = *static_cast<Signals*>(context);
            ++state.writes;
            state.lastChannel = channel;
            state.byte = byte;
            state.irda = irda;
        },
    });

    constexpr uint32_t adc = 0xa4000080;
    constexpr uint32_t dac = 0x040000a0;
    constexpr uint32_t lcd = 0xa40000c0;
    constexpr uint32_t pcc0 = 0x040000e0;
    constexpr uint32_t pcc1 = 0xa40000f0;
    constexpr uint32_t pfc = 0x04000100;
    constexpr uint32_t gpio = 0xa4000120;
    constexpr uint32_t uart0 = 0xfffffe80;
    constexpr uint32_t ir = 0x04000140;
    constexpr uint32_t uart2 = 0xa4000150;
    auto read = [&](uint32_t address, unsigned size) {
        uint32_t value = 0;
        assert(io.read(address, size, value));
        return value;
    };
    auto write = [&](uint32_t address, unsigned size, uint32_t value) {
        assert(io.write(address, size, value));
    };
    auto writeLcd = [&](unsigned index, unsigned reg, uint32_t value) {
        write(lcd, 2, index);
        write(lcd + reg, 2, value);
    };

    uint32_t value = 0;
    assert(!io.read(0xa40000c4, 2, value));
    assert(!io.read(adc, 2, value));
    assert(!io.read(ir + 8, 1, value));
    assert(!io.write(uart2 + 10, 1, 0));
    assert(!io.write(gpio + 24, 2, 0));
    assert(!io.dmaRead(adc + 2, 4, value));

    io.advance(0, 1);
    write(uart0, 1, 0x10);
    io.advance(1, 1);
    assert(read(uart0, 1) == 0);
    assert(read(uart0 + 8, 1) == 0x84);
    io.advance(1, 1);
    io.advance(0);
    write(uart0 + 8, 1, 0);
    assert(read(uart0 + 8, 1) == 0x84);

    io.advance(0, 0, 2);  // Stop SCIF2.
    assert(io.idlePeripheralLimit() == UINT64_MAX);
    write(uart2 + 4, 1, 0x80);
    assert(io.interruptPending(0x960) && io.idlePeripheralLimit() == 0);
    io.advance(0, 0, 2);
    assert(!io.interruptPending(0x960) && io.idlePeripheralLimit() == UINT64_MAX);
    io.advance(0);

    assert(read(adc + 0x12, 1) == 0x3f);
    write(adc + 0x10, 1, 0x6a);
    io.advance(40);
    assert(signals.samples == 0);
    io.advance(1);
    assert(signals.samples == 1 && signals.lastChannel == 2);
    signals.sample = 200;
    io.advance(92);
    assert(!io.interruptPending(0x980));
    io.advance(1);
    assert(io.dmaRequested(0x980));
    write(adc + 0x10, 1, 0x40);
    assert(io.interruptPending(0x980));  // ADF must be read before a CPU clear.
    assert(read(adc + 8, 1) == 160 && read(adc + 10, 1) == 0xc0);
    assert(io.dmaRead(adc + 8, 4, value) && value == 0x00c000a0);
    io.dmaAcknowledged(0x980);
    assert(!io.interruptPending(0x980));

    write(adc + 0x12, 1, 0xc0);
    write(adc + 0x10, 1, 0x5d);
    io.setAdcTrigger(false);
    io.advance(262, 0, 0x20);
    assert(!io.interruptPending(0x980));
    io.advance(261);
    assert(!io.interruptPending(0x980));
    io.advance(1);
    assert(io.interruptPending(0x980));
    assert(read(adc + 0x10, 1) == 0xfd);
    write(adc + 0x10, 1, 0x5d);
    assert(!io.interruptPending(0x980));
    assert(read(adc, 1) == 51 && read(adc + 2, 1) == 0);
    assert(read(adc + 4, 1) == 51 && read(adc + 6, 1) == 0x40);

    assert(read(dac + 4, 1) == 0x1f);
    write(dac + 2, 1, 0x70);
    write(dac + 4, 1, 0x80);
    assert(signals.dacEnabled && signals.dac == 0x70);
    io.advance(0, 0, 0x40);
    write(dac + 2, 1, 0x71);
    assert(signals.dac == 0x70);
    io.advance(0);
    assert(signals.dac == 0x71);

    using Port = Sh7707::Io::Port;
    write(pfc, 2, 0x0009);
    write(gpio, 1, 3);
    assert(io.gpioOutputMask(Port::a) == 1 && io.gpioOutput(Port::a) == 1);
    const auto pins = io.gpioPintPins();
    assert(pins.inputs == 2 && pins.levels == 3);
    io.setGpioInput(Port::a, 2, 0);
    assert(read(gpio, 1) == 1);
    write(pfc + 2, 2, 0x8000);
    const auto upperPins = io.gpioPintPins();
    assert(upperPins.inputs == 0x8002 && upperPins.levels == 0x8001);
    io.setGpioInput(Port::l, 0xff, 0x32);
    assert(read(gpio + 0x14, 1) == 0);
    write(pfc + 0x14, 2, 0x0f00);
    assert(read(gpio + 0x14, 1) == 0x30);
    assert(read(pfc + 0x16, 2) == 0xa888);

    assert(read(pcc0, 1) == 0xff);
    write(pcc0 + 2, 1, 0x20);
    write(pcc0 + 6, 1, 0x38);
    io.setCardPins(0, 0x72);
    assert(read(pcc0, 1) == 0x32);
    assert(read(pcc0 + 4, 1) == 0x38 && io.pccInterrupts(0) == 0x38);
    write(pcc0 + 4, 1, 0x80);
    assert(io.pccInterrupts(0) == 0x60);  // IREQ stays asserted in level mode.
    io.setCardPins(0, 0xf2);
    assert(io.pccInterrupts(0) == 0x40);
    write(pcc1 + 2, 1, 0xff);
    write(pcc1 + 6, 1, 0x88);
    assert(read(pcc1 + 2, 1) == 0xcf);
    io.setCardPins(1, 0xf3);
    assert(io.cardControl(1) == 0 && io.pccInterrupts(1) == 8);

    writeLcd(0, 2, 0xffff);
    assert(read(lcd + 2, 2) == 1);
    writeLcd(1, 2, 0x0338);
    writeLcd(2, 2, 0x9fa1);
    writeLcd(4, 2, 0x00f0);
    writeLcd(5, 2, 0x00ef);
    writeLcd(13, 2, 1);
    writeLcd(3, 6, 0xfa52);
    writeLcd(0, 14, 0x5000);
    writeLcd(1, 14, 0xac00);
    writeLcd(4, 14, 0x92bf);
    const auto frame = io.lcdFrame();
    assert(frame.displayOn && frame.dmaOn && frame.linearByteAddress);
    assert(frame.width == 640 && frame.height == 240 && frame.bitsPerPixel == 4);
    assert(frame.upperAddress == 0x0c005000 && frame.bytesPerScreen == 76800);
    assert(io.lcdPalette()[3] == 0x0a52);
    io.advance(0, 0, 0x10);
    assert(!io.lcdFrame().displayOn && !io.lcdFrame().dmaOn);
    io.advanceLcd(648 * 240 * 4);
    assert(!io.interruptPending(0x9a0));
    io.advance(0, 0, 0x08);
    assert(io.lcdFrame().displayOn && !io.lcdFrame().dmaOn);
    io.advanceLcd(648 * 240 * 4 - 1);
    assert(!io.interruptPending(0x9a0));
    io.advanceLcd(1);
    assert(io.interruptPending(0x9a0));
    write(lcd, 2, 13);
    assert(read(lcd + 2, 2) == 1);
    write(lcd + 2, 2, 1);
    assert(!io.interruptPending(0x9a0));
    io.advance(0);

    assert(read(uart0 + 8, 1) == 0x84);
    write(uart0 + 4, 1, 0x50);
    io.receiveSerial(0, 0x37);
    assert(io.interruptPending(0x500));
    assert(read(uart0 + 10, 1) == 0x37 && !io.interruptPending(0x500));

    assert(read(ir + 8, 2) == 0x60);
    write(ir, 1, 0x80);
    write(ir + 2, 1, 0);
    write(ir + 4, 1, 0x30);
    io.receiveSerial(1, 0xa1);
    assert(read(ir + 14, 2) == 0);
    write(ir + 6, 1, 0x93);
    io.advance(319);
    assert(signals.writes == 0 && !(read(ir + 8, 2) & 0x40));
    io.advance(1);
    assert(signals.writes == 1 && signals.lastChannel == 1 && signals.byte == 0x93 && signals.irda);
    write(ir + 4, 1, 0x50);
    io.receiveSerial(1, 0x29);
    assert(io.interruptPending(0x8a0) && io.dmaRequested(0x8a0));
    assert(read(ir + 10, 1) == 0x29 && !io.interruptPending(0x8a0));

    assert(read(uart2 + 8, 2) & 0x20);
    write(uart2 + 8, 2, 0x40);
    assert(read(uart2 + 8, 2) & 0x20);  // The empty FIFO remains below the trigger.
    write(uart2 + 2, 1, 0);
    write(uart2 + 4, 1, 0x50);
    write(uart2 + 12, 1, 0x40);
    io.receiveSerial(2, 0x44, false, true);
    assert(io.interruptPending(0x900) && !io.interruptPending(0x920));
    io.advance(479);
    assert(!io.interruptPending(0x920));
    io.advance(1);
    assert(io.interruptPending(0x920) && !io.dmaRequested(0x920));
    assert(read(uart2 + 8, 2) == 0x10e1);
    assert(read(uart2 + 10, 1) == 0x44);
    write(uart2 + 8, 2, 0x60);
    assert(!io.interruptPending(0x900) && !io.interruptPending(0x920));

    write(uart2 + 4, 1, 0xa2);
    write(uart2 + 12, 1, 0x08);
    io.setSerialCts(true);
    write(uart2 + 6, 1, 0xa6);
    io.clockSerial(2, 10);
    assert(signals.writes == 1 && read(uart2 + 14, 2) == 0x0100);
    io.setSerialCts(false);
    io.advance(320);
    assert(signals.writes == 1);  // The peripheral clock cannot advance SCK input.
    io.clockSerial(2, 10);
    assert(signals.writes == 2 && signals.lastChannel == 2 && signals.byte == 0xa6 && !signals.irda);
    assert(io.dmaRequested(0x960));
    io.dmaAcknowledged(0x960);
    assert(!io.dmaRequested(0x960));

    io.setSerialCts(true);
    write(uart2 + 12, 1, 0x38);  // Transmit trigger at one byte.
    write(uart2 + 6, 1, 0x11);
    assert(!(read(uart2 + 8, 2) & 0x40));  // TEND drops even while CTS blocks transmission.
    write(uart2 + 6, 1, 0x22);
    assert(!(read(uart2 + 8, 2) & 0x20));
    io.setSerialCts(false);
    io.clockSerial(2, 20);
    assert((read(uart2 + 8, 2) & 0x60) == 0x60);
    assert(signals.writes == 4 && signals.byte == 0x22);

    io.advance(0, 0, 2);
    assert(read(uart2 + 4, 1) == 0);
    io.enterStandby();
    assert(read(adc + 0x10, 1) == 0 && read(ir, 1) == 0);
    assert(read(dac + 2, 1) == 0x71 && signals.dacEnabled);
    assert(!io.lcdFrame().displayOn && !io.lcdFrame().dmaOn);
    io.leaveStandby();
    assert(io.lcdFrame().displayOn && io.lcdFrame().dmaOn);
    io.reset(false);
    assert(!signals.dacEnabled && read(dac + 4, 1) == 0x1f);
    assert(!io.lcdFrame().displayOn && io.lcdFrame().dmaOn && io.lcdPalette()[3] == 0x0a52);
    assert(io.pccInterrupts(0) == 0x40 && read(gpio + 0x14, 1) == 0x30);
    io.reset(true);
    assert(!io.lcdFrame().dmaOn && io.lcdPalette()[3] == 0 && io.pccInterrupts(0) == 0);
    assert(read(pcc0, 1) == 0xf2 && read(gpio + 0x14, 1) == 0);
}

}  // namespace
