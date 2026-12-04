#include "sibo_3fax.h"

#include "sibo_fax_image.h"


namespace sibo {
namespace {
constexpr uint32_t romBase = 0x400000;
constexpr uint8_t dle = 0x10, etx = 0x03;
constexpr auto faxParameters = "+FDCS: 0,3,0,2,0,0,0,0\r\n";
}

ThreeFax::ThreeFax() : uart(this, [](void* context) {
    const auto clocks = static_cast<ThreeFax*>(context)->asic->peripheralClockCount();
    const uint64_t hz = Asic9::oscillatorHz;
    return (clocks / hz) * 1000000000 + clocks % hz * 1000000000 / hz;
}) {}

void ThreeFax::connect(Asic9& board, unsigned channel) {
    asic = &board;
    resetUart();
    asic->connectSerial(channel, this);
}

void ThreeFax::resetUart() {
    uart.Reset();
    command.clear();
    page.clear();
    reply.clear();
    connected = receivingPage = escaped = invalidPage = false;
    receiveAt = transmitAt = okAt = noEvent;
    uart.Attach([](void* context) -> uint_fast16_t {
        auto& bytes = static_cast<ThreeFax*>(context)->reply;
        if (bytes.empty()) return hostUartNone;
        const auto byte = bytes.front();
        bytes.pop_front();
        return byte;
    }, [](uint_fast16_t value, void* context) {
        static_cast<ThreeFax*>(context)->writeByte(uint8_t(value));
    }, [](void* context) {
        return !static_cast<ThreeFax*>(context)->reply.empty();
    }, nullptr, this);
    uart.SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
    uart.ReadRegister(6);
    asic->slaveInterrupt(false);
}

void ThreeFax::updateReceive() {
    if (!reply.empty() && uart.WantsInput()) {
        if (receiveAt == noEvent) receiveAt = asic->peripheralClockCount() + characterClocks();
    } else receiveAt = noEvent;
    asic->slaveInterrupt(uart.Irq());
    asic->serialTimingChanged();
}

uint64_t ThreeFax::characterClocks() const {
    const auto mode = uart.Mode();
    const auto lcr = mode.format;
    const unsigned bits = 1 + 5 + (lcr & 3) + (lcr & 4 ? 2 : 1) + (lcr & 8 ? 1 : 0);
    return (uint64_t(bits) * Asic9::oscillatorHz + mode.baud - 1) / mode.baud;
}

void ThreeFax::writeByte(uint8_t value) {
    const auto now = asic->peripheralClockCount();
    transmitAt = (transmitAt == noEvent ? now : std::max(now, transmitAt)) + characterClocks();
    uart.SetTransmitReady(false);
    hostByte(value);
}

void ThreeFax::advanceSerial(uint64_t now) {
    if (transmitAt <= now) {
        transmitAt = noEvent;
        uart.SetTransmitReady(true);
    }
    if (receiveAt <= now) {
        receiveAt = noEvent;
        uart.Poll();
    }
    if (okAt <= now) {
        okAt = noEvent;
        respond("\r\nOK\r\n");
    }
    updateReceive();
}

void ThreeFax::respond(std::string_view text) {
    for (const auto c : text) reply.push_back(uint8_t(c));
}

void ThreeFax::executeCommand() {
    constexpr auto ok = "\r\nOK\r\n";
    const auto starts = [&](std::string_view prefix) { return command.compare(0, prefix.size(), prefix) == 0; };
    if (starts("ATDT") || starts("ATDP")) {
        connected = true;
        page.clear();
        invalidPage = false;
        respond("\r\n+FCON\r\n+FCSI: \"Frond\"\r\n");
        respond(faxParameters);
        respond(ok);
    } else if (command == "AT+FDT" && connected) {
        receivingPage = true;
        escaped = false;
        respond("\r\n");
        respond(faxParameters);
        respond("CONNECT\r\n\x11");
    } else if ((command == "AT+FET=0" || command == "AT+FET=2") && connected) {
        std::filesystem::path saved;
        const bool wrote = !invalidPage && saveFaxPage(output, page, false, saved);
        page.clear();
        invalidPage = false;
        if (wrote && command.back() == '2') {
            connected = false;
            respond("\r\n+FHNG: 0\r\n");
            okAt = transmitAt + Asic9::oscillatorHz / 10;
        } else if (wrote) {
            respond("\r\n+FPTS: 1\r\n");
            respond(ok);
        } else {
            connected = false;
            respond("\r\nERROR\r\n+FHNG: 50\r\n");
        }
    } else if (starts("ATH") || starts("AT&F") || command == "ATZ") {
        connected = false;
        page.clear();
        invalidPage = false;
        respond(ok);
    } else if (command == "AT" || starts("ATE") || starts("ATM") ||
               command == "AT+FCLASS=2" || starts("AT+FLID=") ||
               starts("AT+FDCC=") || starts("AT+FDIS=")) {
        respond(ok);
    } else {
        respond("\r\nERROR\r\n");
    }
}

void ThreeFax::hostByte(uint8_t value) {
    if (!receivingPage) {
        if (value == '\r') {
            if (!command.empty()) executeCommand();
            command.clear();
        } else if (value != '\n' && value != 0x11 && value != 0x13 && command.size() < 200) {
            command.push_back(char(value));
        }
        return;
    }
    if (escaped) {
        escaped = false;
        if (value == etx) {
            receivingPage = false;
            // A modem reply arrives after the final data byte has left the UART.
            okAt = transmitAt + Asic9::oscillatorHz / 20;
            return;
        }
        if (value != dle) {
            invalidPage = true;
            return;
        }
    } else if (value == dle) {
        escaped = true;
        return;
    }
    if (page.size() >= maxPageBytes) invalidPage = true;
    else page.push_back(value);
}

uint8_t ThreeFax::readMemory(uint32_t at) {
    if (at >= romBase && at - romBase < rom.size()) return rom[at - romBase];
    if (at <= 0xe1 && (at & 31) == 1) {
        const auto value = uart.ReadRegister(at >> 5);
        updateReceive();
        return value;
    }
    return 0xff;
}

void ThreeFax::writeMemory(uint32_t at, uint8_t value) {
    if (at <= 0xe1 && (at & 31) == 1) {
        uart.WriteRegister(at >> 5, value);
        updateReceive();
    }
}

void ThreeFax::transmit(Frame frame, uint8_t value) {
    switch (frame) {
        case Frame::null:
            address = 0;
            control = 0;
            addressBytes = 0;
            return;
        case Frame::control:
            control = value;
            addressBytes = 0;
            if (value == 0x82) address = (address & ~15u) | ((address + 1) & 15);
            return;
        case Frame::data:
            break;
    }
    switch (control & 15) {
        case 0:
            writeMemory(address, value);
            if (control & 0x10) ++address;
            break;
        case 2:
            if (control != 0x82) address = (address & ~15u) | ((address + 1) & 15);
            break;
        case 3:
            if (!addressBytes) address = 0;
            address |= uint32_t(value) << (8 * addressBytes);
            addressBytes = (addressBytes + 1) & 3;
            break;
    }
}

uint8_t ThreeFax::receive() {
    switch (control & 0xcf) {
        case 0x46: return 0xc6;
        case 0xc1: return 0xa2;  // ASIC4 peripheral ID and healthy modem battery.
        case 0xc0: {
            const auto at = address;
            if (control & 0x10) ++address;
            return readMemory(at);
        }
        default: return 0;
    }
}

}
