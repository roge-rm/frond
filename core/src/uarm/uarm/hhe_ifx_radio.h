#ifndef HHE_IFX_RADIO_H
#define HHE_IFX_RADIO_H

#include <cstdint>
#include <deque>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "BluetoothBackend.h"

// Infineon UART-6W control events stay on the board. A local H4 controller
// endpoint handles standard HCI and data frames.
class HheIfxRadio {
public:
    bool SetBackend(const std::string& endpoint, std::string& error) {
        error.clear();
        if (endpoint == path) return true;
        BluetoothBackend candidate;
        if (!candidate.Open(endpoint, error)) return false;
        path = endpoint;
        StateReplaced(powered);
        return true;
    }

    void StateReplaced(bool power) {
        Clear();
        failure.clear();
        powered = blocked = power;
        guestWake = false;
    }

    void SetPins(bool power, bool wake) {
        if (power != powered) {
            Clear();
            failure.clear();
            powered = power;
            blocked = false;
            if (power) Event(0x00);
        }
        if (powered && wake && !guestWake) radioSleeping = false;
        guestWake = wake;
    }

    void Tick(uint64_t now) {
        if (!backend.Connected() || now < nextPoll) return;
        nextPoll = now + 1000000;
        backend.Poll();
        if (!backend.Connected()) {
            Fail("controller disconnected");
            return;
        }
        if (backend.Pending()) radioSleeping = false;
    }

    bool Cts() const { return powered && !blocked && !radioSleeping; }
    bool WakeHost() const { return powered && !blocked && hostSleeping && backend.Pending(); }
    bool HasWire() const {
        return powered && !blocked &&
               (!replies.empty() || backend.FrameInProgress() || (!hostSleeping && backend.Pending()));
    }

    uint16_t Read() {
        if (backend.FrameInProgress() || (replies.empty() && !hostSleeping)) return backend.Read();
        if (replies.empty()) return 0x100;
        const auto byte = replies.front();
        replies.pop_front();
        return byte;
    }

    void Write(uint8_t byte) {
        if (!powered || blocked) return;
        if (frame.empty() && (byte < 1 || byte > 3)) return;
        frame.push_back(byte);
        if (frame.size() == 4 && frame[0] != 2) frameSize = 4u + frame[3];
        if (frame.size() == 5 && frame[0] == 2) frameSize = 5u + frame[3] + (size_t(frame[4]) << 8);
        if (frameSize && frame.size() == frameSize) {
            ProcessFrame();
            frame.clear();
            frameSize = 0;
        }
    }

    std::string State() const {
        if (!failure.empty()) return "disconnected: " + failure;
        if (!powered) return "configured; radio off";
        if (blocked) return "configured; turn Bluetooth off and on";
        return backend.Connected() ? "connected" : "configured";
    }

private:
    void Clear() {
        backend.Close();
        frame.clear();
        frameSize = 0;
        replies.clear();
        nextPoll = 0;
        lpmEnabled = hostSleeping = radioSleeping = false;
    }

    void Fail(std::string reason) {
        Clear();
        failure = std::move(reason);
        blocked = true;
    }

    void Queue(std::initializer_list<uint8_t> packet) {
        if (replies.size() + packet.size() > 512) {
            Fail("radio reply queue is full");
            return;
        }
        replies.insert(replies.end(), packet);
    }

    void Event(uint8_t event) { Queue({4, 0xff, 1, event}); }

    void Complete(uint16_t opcode, uint8_t status) {
        Queue({4, 0x0e, 4, 1, uint8_t(opcode), uint8_t(opcode >> 8), status});
    }

    void ProcessFrame() {
        if (frame[0] == 1) {
            const uint16_t opcode = frame[1] | (uint16_t(frame[2]) << 8);
            const unsigned length = frame[3];
            switch (opcode) {
                case 0xfc07:
                    if (length != 1 || frame[4] > 1) {
                        Complete(opcode, 0x12);
                        return;
                    }
                    lpmEnabled = frame[4] != 0;
                    Complete(opcode, 0);
                    return;
                case 0xfc0b:
                case 0xfc0c:
                    if (length) {
                        Complete(opcode, 0x12);
                        return;
                    }
                    hostSleeping = opcode == 0xfc0b;
                    radioSleeping = hostSleeping && lpmEnabled && !guestWake && !backend.Pending();
                    Complete(opcode, 0);
                    return;
            }
            if ((opcode & 0xfc00) == 0xfc00) {
                Complete(opcode, 1);
                return;
            }
        }

        if (!backend.Connected() && !backend.Open(path, failure)) {
            Fail(failure);
            return;
        }
        if (!backend.Write(frame.data(), frame.size())) Fail("controller transmit queue is full");
    }

    BluetoothBackend backend;
    std::string path, failure;
    std::vector<uint8_t> frame;
    std::deque<uint8_t> replies;
    size_t frameSize{};
    uint64_t nextPoll{};
    bool powered{}, blocked{}, guestWake{}, lpmEnabled{}, hostSleeping{}, radioSleeping{};
};

#endif
