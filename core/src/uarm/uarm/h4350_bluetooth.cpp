#include "h4350_bluetooth.h"

#include <cstdio>
#include <cstdlib>

#include "pxa_UART.h"
#include "scheduler.h"

namespace {
constexpr uint8_t success = 0;
constexpr uint8_t unknownCommand = 1;
constexpr uint8_t invalidParameters = 0x12;
constexpr uint8_t commandDisallowed = 0x0c;
constexpr unsigned maxReplies = 512;

uint8_t tiStatus(TiH4Bluetooth::Chip chip, uint16_t opcode, const uint8_t* params, size_t size) {
    const bool brf6150 = chip == TiH4Bluetooth::Chip::brf6150;
    // Parameter sizes come from each board's stock TI initialization script.
    size_t expected;
    switch (opcode) {
        case 0xfe08: expected = 14; break;
        case 0xfe21: case 0xfe37: expected = 2; break;
        case 0xfe30: expected = 4; break;
        case 0xfe38: expected = 0; break;
        case 0xff01: expected = 6; break; // Write Hardware Register
        case 0xff05: // Write Memory Block
            if (brf6150) return size == 205 ? success : invalidParameters;
            return size >= 5 && size == 5u + params[4] ? success : invalidParameters;
        case 0xff1d: expected = 5; break; // RF Power Control
        case 0xff32: expected = 8; break; // Set Debug Pins
        case 0xff36: expected = 4; break; // Update UART Baud Rate
        case 0xff61: expected = 5; break; // Write RF Register
        case 0xff66: expected = 2; break; // RF Set Power Table Value
        case 0xff0c: case 0xff6c:
            if (!brf6150) return unknownCommand;
            expected = 2;
            break;
        case 0xff83: expected = 20; break; // Go to Address
        case 0xff88: expected = 10; break; // Set RF Trimming Params
        case 0xff89: expected = 9; break; // Set RF Calibration Params
        case 0xff90: expected = brf6150 ? 3 : 6; break; // Enable RF Calibration
        default: return unknownCommand;
    }
    if (!brf6150 && (opcode & 0xff00) == 0xfe00) return unknownCommand;
    return size == expected ? success : invalidParameters;
}
}

TiH4Bluetooth::TiH4Bluetooth(PxaUart* port, GetEmuTime getTime, Chip chip)
    : uart(port), clock(getTime), chip(chip),
      trace(std::getenv(chip == Chip::brf6150 ? "FROND_X51V_BLUETOOTH_TRACE" : "FROND_H4350_BLUETOOTH_TRACE") != nullptr) {
    pxaUartSetPacing(uart, true);
    pxaUartSetFuncs(uart,
        [](void* context) { return static_cast<TiH4Bluetooth*>(context)->Read(); },
        [](uint_fast16_t v, void* context) { static_cast<TiH4Bluetooth*>(context)->Write(v); },
        [](void* context) { return static_cast<TiH4Bluetooth*>(context)->Active(); },
        [](void* context) { static_cast<TiH4Bluetooth*>(context)->Poll(); }, this);
    pxaUartSetModemInputs(uart, 0);
}

TiH4Bluetooth::~TiH4Bluetooth() {
    pxaUartSetFuncs(uart, nullptr, nullptr, nullptr, nullptr, nullptr);
}

void TiH4Bluetooth::Clear() {
    backend.Close();
    packet.clear();
    replies.clear();
    expected = nextPoll = 0;
}

void TiH4Bluetooth::SetPower(bool on) {
    if (checkpoints || powered == on) return;
    Clear();
    lastError.clear();
    powered = on;
    blocked = false;
    pxaUartSetModemInputs(uart, powered ? PXA_UART_CTS : 0);
    if (trace) std::fprintf(stderr, "%s Bluetooth power %s\n", chip == Chip::brf6150 ? "X51v" : "h4350", on ? "on" : "off");
}

void TiH4Bluetooth::Suspend() {
    if (checkpoints) return;
    Clear();
    blocked = powered;
}

void TiH4Bluetooth::BeginCheckpoint() { ++checkpoints; }

void TiH4Bluetooth::EndCheckpoint(bool sleeping) {
    if (checkpoints && !--checkpoints && sleeping) Suspend();
}

bool TiH4Bluetooth::SetBackend(const std::string& socket, std::string& error) {
    if (checkpoints) {
        error = "Bluetooth cannot change during temporary guest work.";
        return false;
    }
    error.clear();
    if (socket == socketPath) return true;
    BluetoothBackend candidate;
    if (!socket.empty() && !candidate.Open(socket, error)) return false;
    Clear();
    socketPath = socket;
    lastError.clear();
    blocked = powered;
    pxaUartKick(uart);
    return true;
}

std::string TiH4Bluetooth::State() const {
    if (socketPath.empty()) return "off";
    if (!lastError.empty()) return "disconnected: " + lastError;
    if (!powered) return "configured; radio off";
    if (blocked) return "configured; turn Bluetooth off and on in Windows Mobile";
    return backend.Connected() ? "connected" : "configured";
}

bool TiH4Bluetooth::Active() const {
    return !checkpoints && powered && !blocked && (!replies.empty() || backend.Connected());
}

void TiH4Bluetooth::Poll() {
    if (checkpoints || !backend.Connected()) return;
    const auto now = clock.getTimeF(clock.userdata);
    if (!backend.Queued() && now < nextPoll) return;
    nextPoll = now + 1_msec;
    backend.Poll();
    if (!backend.Connected()) {
        lastError = "Bluetooth controller disconnected; turn Bluetooth off and on in Windows Mobile.";
        Suspend();
    }
}

uint_fast16_t TiH4Bluetooth::Read() {
    if (!Active() || !pxaUartHwReceiveReady(uart)) return UART_CHAR_NONE;
    if (backend.FrameInProgress() || replies.empty()) return backend.Read();
    const auto value = replies.front();
    replies.pop_front();
    return value;
}

void TiH4Bluetooth::Write(uint_fast16_t value) {
    if (checkpoints || !powered || blocked) return;
    if (value > 0xff) {
        packet.clear();
        expected = 0;
        return;
    }
    if (packet.empty() && (value < 1 || value > 3)) return;
    packet.push_back(static_cast<uint8_t>(value));
    if (packet.size() == 4 && packet[0] != 2) expected = 4u + packet[3];
    if (packet.size() == 5 && packet[0] == 2) expected = 5u + packet[3] + (size_t(packet[4]) << 8);
    if (expected && packet.size() == expected) {
        Packet();
        packet.clear();
        expected = 0;
    }
}

void TiH4Bluetooth::Complete(uint16_t opcode, uint8_t status) {
    const uint8_t event[]{4, 0x0e, 4, 1, uint8_t(opcode), uint8_t(opcode >> 8), status};
    if (replies.size() + sizeof(event) > maxReplies) {
        Suspend();
        return;
    }
    replies.insert(replies.end(), std::begin(event), std::end(event));
}

void TiH4Bluetooth::Packet() {
    if (packet[0] == 1) {
        const uint16_t opcode = packet[1] | (uint16_t(packet[2]) << 8);
        if (trace) std::fprintf(stderr, "%s Bluetooth HCI %04x (%u bytes)\n",
                                chip == Chip::brf6150 ? "X51v" : "h4350", opcode, packet[3]);
        if ((opcode & 0xfc00) == 0xfc00) {
            const auto status = tiStatus(chip, opcode, packet.data() + 4, packet[3]);
            if (trace && status)
                std::fprintf(stderr, "%s Bluetooth vendor status %02x\n", chip == Chip::brf6150 ? "X51v" : "h4350", status);
            Complete(opcode, status);
            return;
        }
        if (socketPath.empty()) {
            Complete(opcode, commandDisallowed);
            return;
        }
    }
    if (socketPath.empty()) return;
    if (!backend.Connected() && !backend.Open(socketPath, lastError)) {
        Suspend();
        return;
    }
    if (!backend.Write(packet.data(), packet.size())) {
        lastError = "Bluetooth controller transmit queue is full.";
        Suspend();
    }
}
