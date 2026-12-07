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

uint8_t tiStatus(uint16_t opcode, const uint8_t* params, size_t size) {
    // Parameter sizes come from the public TI post-load script and its DLL.
    size_t expected;
    switch (opcode) {
        case 0xff01: expected = 6; break; // Write Hardware Register
        case 0xff05: // Write Memory Block
            return size >= 5 && size == 5u + params[4] ? success : invalidParameters;
        case 0xff1d: expected = 5; break; // RF Power Control
        case 0xff32: expected = 8; break; // Set Debug Pins
        case 0xff36: expected = 4; break; // Update UART Baud Rate
        case 0xff61: expected = 5; break; // Write RF Register
        case 0xff66: expected = 2; break; // RF Set Power Table Value
        case 0xff83: expected = 20; break; // Go to Address
        case 0xff88: expected = 10; break; // Set RF Trimming Params
        case 0xff89: expected = 9; break; // Set RF Calibration Params
        case 0xff90: expected = 6; break; // Enable RF Calibration
        default: return unknownCommand;
    }
    return size == expected ? success : invalidParameters;
}
}

H4350Bluetooth::H4350Bluetooth(PxaUart* port, GetEmuTime getTime)
    : uart(port), clock(getTime), trace(std::getenv("FROND_H4350_BLUETOOTH_TRACE") != nullptr) {
    pxaUartSetPacing(uart, true);
    pxaUartSetFuncs(uart,
        [](void* context) { return static_cast<H4350Bluetooth*>(context)->Read(); },
        [](uint_fast16_t v, void* context) { static_cast<H4350Bluetooth*>(context)->Write(v); },
        [](void* context) { return static_cast<H4350Bluetooth*>(context)->Active(); },
        [](void* context) { static_cast<H4350Bluetooth*>(context)->Poll(); }, this);
    pxaUartSetModemInputs(uart, 0);
}

H4350Bluetooth::~H4350Bluetooth() {
    pxaUartSetFuncs(uart, nullptr, nullptr, nullptr, nullptr, nullptr);
}

void H4350Bluetooth::Clear() {
    backend.Close();
    packet.clear();
    replies.clear();
    expected = nextPoll = 0;
}

void H4350Bluetooth::SetPower(bool on) {
    if (checkpoints || powered == on) return;
    Clear();
    lastError.clear();
    powered = on;
    blocked = false;
    pxaUartSetModemInputs(uart, powered ? PXA_UART_CTS : 0);
    if (trace) std::fprintf(stderr, "h4350 Bluetooth power %s\n", on ? "on" : "off");
}

void H4350Bluetooth::Suspend() {
    if (checkpoints) return;
    Clear();
    blocked = powered;
}

void H4350Bluetooth::BeginCheckpoint() { ++checkpoints; }

void H4350Bluetooth::EndCheckpoint(bool sleeping) {
    if (checkpoints && !--checkpoints && sleeping) Suspend();
}

bool H4350Bluetooth::SetBackend(const std::string& socket, std::string& error) {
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

std::string H4350Bluetooth::State() const {
    if (socketPath.empty()) return "off";
    if (!lastError.empty()) return "disconnected: " + lastError;
    if (!powered) return "configured; radio off";
    if (blocked) return "configured; turn Bluetooth off and on in Windows Mobile";
    return backend.Connected() ? "connected" : "configured";
}

bool H4350Bluetooth::Active() const {
    return !checkpoints && powered && !blocked && (!replies.empty() || backend.Connected());
}

void H4350Bluetooth::Poll() {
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

uint_fast16_t H4350Bluetooth::Read() {
    if (!Active() || !pxaUartHwReceiveReady(uart)) return UART_CHAR_NONE;
    if (backend.FrameInProgress() || replies.empty()) return backend.Read();
    const auto value = replies.front();
    replies.pop_front();
    return value;
}

void H4350Bluetooth::Write(uint_fast16_t value) {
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

void H4350Bluetooth::Complete(uint16_t opcode, uint8_t status) {
    const uint8_t event[]{4, 0x0e, 4, 1, uint8_t(opcode), uint8_t(opcode >> 8), status};
    if (replies.size() + sizeof(event) > maxReplies) {
        Suspend();
        return;
    }
    replies.insert(replies.end(), std::begin(event), std::end(event));
}

void H4350Bluetooth::Packet() {
    if (packet[0] == 1) {
        const uint16_t opcode = packet[1] | (uint16_t(packet[2]) << 8);
        if (trace) std::fprintf(stderr, "h4350 Bluetooth HCI %04x (%u bytes)\n", opcode, packet[3]);
        if ((opcode & 0xfc00) == 0xfc00) {
            const auto status = tiStatus(opcode, packet.data() + 4, packet[3]);
            if (trace && status)
                std::fprintf(stderr, "h4350 Bluetooth vendor status %02x\n", status);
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
