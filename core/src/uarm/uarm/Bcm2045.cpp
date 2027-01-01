#include "Bcm2045.h"

#include <cstdio>
#include <cstdlib>
#include <random>

#include "pxa_UART.h"

namespace {
constexpr uint8_t command = 1, acl = 2, sco = 3, event = 4;
constexpr uint16_t readLocalVersion = 0x1001;
constexpr uint16_t downloadMinidriver = 0xfc2e, writeRam = 0xfc4c, launchRam = 0xfc4e;
constexpr uint8_t success = 0, unknownCommand = 1, commandDisallowed = 0x0c, invalidParameters = 0x12;
constexpr size_t maxReplies = 256;

bool trace() {
    static const bool enabled = std::getenv("FROND_IPAQ210_BT_LOG") != nullptr;
    return enabled;
}
}

void Bcm2045::Attach(PxaUart* port) {
    uart = port;
    pxaUartSetFuncs(uart, [](void* data) { return static_cast<Bcm2045*>(data)->Read(); },
                    [](uint_fast16_t value, void* data) {
                        if (value <= UINT8_MAX) static_cast<Bcm2045*>(data)->Write(uint8_t(value));
                    }, nullptr, nullptr, this);
}

bool Bcm2045::SetBackend(const std::string& endpoint, Address& address, std::string& error) {
    if (endpoint == path) {
        error.clear();
        return true;
    }
    if (!endpoint.empty()) {
        BluetoothBackend candidate;
        if (!candidate.Open(endpoint, error)) return false;
        if (address == Address{}) {
            std::random_device random;
            for (size_t i = 0; i < address.size() - 1; ++i) address[i] = uint8_t(random());
            address.back() = 0x02;
        }
    }
    path = endpoint;
    StateReplaced(powered, address);
    error.clear();
    return true;
}

std::string Bcm2045::State() const {
    if (path.empty()) return "off";
    if (!failure.empty()) return "disconnected: " + failure;
    if (!powered) return "configured; radio off";
    if (blocked) return palm ? "configured; turn Bluetooth off and on" : "configured; turn Bluetooth off and on in Windows Mobile";
    return backend.Connected() ? "connected" : "configured";
}

void Bcm2045::ResetLink() {
    backend.Close();
    frame.clear();
    frameSize = 0;
    replies.clear();
    firmware = Firmware::rom;
    patchRecords = patchBytes = 0;
    nextPoll = 0;
    failure.clear();
}

void Bcm2045::SetPower(bool power) {
    powered = power;
    if (uart) pxaUartSetModemInputs(uart, powered && !path.empty() ? PXA_UART_CTS : 0);
}

void Bcm2045::StateReplaced(bool power, const Address& address) {
    ResetLink();
    if (address != Address{}) backend.SetAddress(address);
    SetPower(power);
    blocked = power && !path.empty();
}

void Bcm2045::Poll(bool power, uint64_t now) {
    if (power != powered) {
        ResetLink();
        SetPower(power);
        blocked = false;
        if (trace()) std::fprintf(stderr, "BCM2045 radio %s\n", power ? "on" : "off");
    }
    if (!backend.Connected() || now < nextPoll) return;
    nextPoll = now + 1000000;
    const auto pending = backend.Pending();
    backend.Poll();
    if (trace() && backend.Pending() > pending)
        std::fprintf(stderr, "BCM2045 queued %zu HCI bytes, RTS %u\n", backend.Pending(),
                     !uart || pxaUartHostReceiveReady(uart));
    if (!backend.Connected()) {
        ResetLink();
        failure = palm ? "controller disconnected; turn Bluetooth off and on"
                       : "controller disconnected; turn Bluetooth off and on in Windows Mobile";
        blocked = true;
    }
}

bool Bcm2045::EnsureController() {
    if (backend.Connected()) return true;
    if (backend.Open(path, failure)) return true;
    blocked = true;
    return false;
}

uint_fast16_t Bcm2045::Read() {
    if (!powered || blocked || (uart && !pxaUartHostReceiveReady(uart))) return UART_CHAR_NONE;
    if (backend.FrameInProgress() || replies.empty()) {
        uint16_t completed;
        const auto byte = backend.Read(&completed);
        if (trace() && completed) std::fprintf(stderr, "BCM2045 HCI completion %04x\n", completed);
        return byte;
    }
    const auto byte = replies.front();
    replies.pop_front();
    return byte;
}

void Bcm2045::Write(uint8_t byte) {
    if (!powered || blocked || path.empty()) return;
    if (frame.empty() && byte != command && byte != acl && byte != sco) return;
    frame.push_back(byte);
    if (frame.size() == 4 && frame[0] != acl) frameSize = 4 + frame[3];
    if (frame.size() == 5 && frame[0] == acl) frameSize = 5 + frame[3] + (size_t(frame[4]) << 8);
    if (!frameSize || frameSize != frame.size()) return;
    ProcessFrame();
    frame.clear();
    frameSize = 0;
}

void Bcm2045::Complete(uint16_t opcode, uint8_t status) { Reply(opcode, &status, 1); }

void Bcm2045::Reply(uint16_t opcode, const uint8_t* params, size_t size) {
    // Leave room for the two raw bytes after the minidriver completion.
    if (replies.size() + 6 + size > maxReplies - 2) {
        ResetLink();
        failure = palm ? "radio reply queue full; turn Bluetooth off and on"
                       : "radio reply queue full; turn Bluetooth off and on in Windows Mobile";
        blocked = true;
        return;
    }
    const uint8_t header[] = {event, 0x0e, uint8_t(3 + size), 1, uint8_t(opcode), uint8_t(opcode >> 8)};
    replies.insert(replies.end(), std::begin(header), std::end(header));
    replies.insert(replies.end(), params, params + size);
}

void Bcm2045::ProcessFrame() {
    if (frame[0] == command) {
        const uint16_t opcode = frame[1] | (uint16_t(frame[2]) << 8);
        const auto length = frame[3];
        if (trace() && opcode != writeRam) std::fprintf(stderr, "BCM2045 HCI %04x (%u bytes)\n", opcode, length);
        switch (opcode) {
            case readLocalVersion: {
                // Bluetooth 2.0, Broadcom manufacturer ID and BCM2045 B2 revision.
                const uint8_t version[] = {success, 3, 0, 0, 3, 0x0f, 0, 0x0b, 0x42};
                if (length == 0) Reply(opcode, version, sizeof(version));
                else Complete(opcode, invalidParameters);
                return;
            }
            case downloadMinidriver:
                if (length) Complete(opcode, invalidParameters);
                else {
                    firmware = Firmware::downloading;
                    patchRecords = patchBytes = 0;
                    Complete(opcode, success);
                    // The stock ROM loader on a UART reads two raw bytes after the HCI completion.
                    if (uart && !blocked) { replies.push_back('4'); replies.push_back('1'); }
                }
                return;
            case writeRam:
                if (length <= 4) Complete(opcode, invalidParameters);
                else if (firmware != Firmware::downloading) Complete(opcode, commandDisallowed);
                else {
                    ++patchRecords;
                    patchBytes += length - 4;
                    Complete(opcode, success);
                }
                return;
            case launchRam:
                if (length != 4) Complete(opcode, invalidParameters);
                else if (firmware != Firmware::downloading || !patchRecords) Complete(opcode, commandDisallowed);
                else {
                    firmware = Firmware::loaded;
                    Complete(opcode, success);
                    if (trace()) std::fprintf(stderr, "BCM2045 loaded %u patch records (%u bytes)\n", patchRecords, patchBytes);
                }
                return;
            case 0xfc18: Complete(opcode, length == 6 ? success : invalidParameters); return; // UART baud rate
            case 0xfc1c: // PCM interface
            case 0xfc1e: Complete(opcode, length == 5 ? success : invalidParameters); return; // PCM data format
            case 0xfc22: Complete(opcode, length == 1 ? success : invalidParameters); return; // SCO time slot
            case 0xfc27: Complete(opcode, length == 10 ? success : invalidParameters); return; // Sleep mode
            case 0xfc41: Complete(opcode, length == 8 ? success : invalidParameters); return; // Wi-Fi coexistence
        }
        // Palm sends Write_BD_ADDR to the provider after patching the controller.
        if ((opcode & 0xfc00) == 0xfc00 && !(palm && opcode == 0xfc01 && length == 6)) {
            Complete(opcode, unknownCommand);
            return;
        }
    }
    if (frame[0] == sco) return;
    if (!EnsureController()) return;
    if (!backend.Write(frame.data(), frame.size())) {
        ResetLink();
        failure = palm ? "controller send failed; turn Bluetooth off and on"
                       : "controller send failed; turn Bluetooth off and on in Windows Mobile";
        blocked = true;
    }
}
