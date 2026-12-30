#ifndef FROND_OMAP1710_BLUETOOTH_H
#define FROND_OMAP1710_BLUETOOTH_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>

#include "BluetoothBackend.h"
#include "BluetoothBootstrap.h"
#include "soc_OMAP1710.h"

struct NokiaH4Radio {
    enum class Firmware { ti, csr, bcm };
    using CsrReply = bool (*)(const uint8_t*, size_t, std::array<uint8_t, 260>&, size_t&);
    static constexpr unsigned resetGpio = 4, hostWakeGpio = 61, wakeMpuio = 2, uart = 2;
    static constexpr std::array<uint8_t, 6> address{0x18, 0x07, 0x77, 0, 0, 0x02};

    NokiaH4Radio(uint64_t clockHz = Omap1710::cpuHz, const char* deviceName = "Nokia 770",
                 std::array<uint8_t, 6> deviceAddress = address, Firmware firmware = Firmware::ti,
                 bool setBackendAddress = true, CsrReply csrReply = nullptr)
        : pollCycles(clockHz / 1000), deviceName(deviceName), deviceAddress(deviceAddress), firmware(firmware),
          setBackendAddress(setBackendAddress), csrReply(csrReply), controllerAddress(deviceAddress) {}

    bool configure(const std::string& endpoint, std::string& error) {
        if (endpoint == path) {
            error.clear();
            return true;
        }
        BluetoothBackend candidate;
        if (!endpoint.empty() && !candidate.Open(endpoint, error)) return false;
        backend.Close();
        nextPoll = UINT64_MAX;
        path = endpoint;
        failure = powered && stage == active ? "Turn Bluetooth off and on in the guest" : "";
        return true;
    }

    void setReset(bool released) {
        if (powered == released) return;
        powered = released;
        stage = negotiation;
        ctsStage = initialCts;
        bootBytes = 0;
        writePadding = readPadding = backendFrameOdd = false;
        controllerAddress = deviceAddress;
        hci.ResetToHci();
        replies.clear();
        resetLocalCommands();
        backend.Close();
        nextPoll = UINT64_MAX;
        failure.clear();
    }

    bool clearToSend(bool rts, bool awake) {
        if (!powered) return false;
        if (firmware == Firmware::bcm) return awake;
        if (ctsStage == waitRtsLow && !rts) ctsStage = waitRtsHigh;
        if (ctsStage == waitRtsHigh && rts) ctsStage = operationalCts;
        return awake && ctsStage != waitRtsHigh;
    }

    void speedChanged() {
        if (firmware == Firmware::csr && ctsStage == waitRtsHigh) ctsStage = operationalCts;
    }

    void preserveEndpoint(NokiaH4Radio& previous) {
        path = std::move(previous.path);
        previous.backend.Close();
        if (!path.empty() && powered && stage == active) failure = "Turn Bluetooth off and on in the guest";
    }

    template <typename Helper>
    void state(Helper& helper, bool loading, bool localAddressSaved) {
        uint8_t savedStage = stage, savedCts = ctsStage, savedBytes = bootBytes;
        std::array<uint8_t, replyLimit> queued{};
        uint16_t queuedBytes = replies.size();
        std::copy(replies.begin(), replies.end(), queued.begin());
        bool external = backend.Connected() || !failure.empty();
        helper.Do8(savedStage).Do8(savedCts).Do8(savedBytes).DoBool(powered)
            .DoBuffer(csrBootPacket.data(), csrBootPacket.size())
            .DoBuffer(controllerAddress.data(), controllerAddress.size())
            .DoBool(writePadding).DoBool(readPadding).DoBool(external)
            .Do16(queuedBytes).DoBuffer(queued.data(), queued.size())
            .DoBuffer(name.data(), name.size()).Do8(scan).Do8(authentication).Do8(encryption);
        if (localAddressSaved) helper.DoBuffer(deviceAddress.data(), deviceAddress.size());
        hci.Transfer(helper);
        if (!loading) return;
        stage = Startup(savedStage);
        ctsStage = Cts(savedCts);
        bootBytes = savedBytes;
        replies.assign(queued.begin(), queued.begin() + std::min<size_t>(queuedBytes, queued.size()));
        const bool validQueue = queuedBytes == replies.size();
        if (!validQueue) bootBytes = csrBootPacket.size();
        if (external) {
            readPadding = false;
            failure = "Turn Bluetooth off and on in the guest";
        }
    }

    bool valid() const {
        return stage <= active && ctsStage <= operationalCts && bootBytes < startupLength() && hci.Valid();
    }

    const std::array<uint8_t, 6>& localAddress() const { return deviceAddress; }
    void setLocalAddress(const std::array<uint8_t, 6>& address) {
        deviceAddress = address;
        if (!powered) controllerAddress = address;
    }
    bool hciRunning() const { return stage == active; }
    bool pending() const { return powered && (readPadding || !replies.empty() || backend.Pending()); }
    uint_fast16_t read() {
        if (!pending()) return 0x100;
        if (readPadding) {
            readPadding = false;
            return 0;
        }
        if (backend.FrameInProgress() || replies.empty()) {
            const auto value = backend.Read();
            if (alignedH4() && value < 256) {
                backendFrameOdd = !backendFrameOdd;
                if (!backend.FrameInProgress()) {
                    readPadding = backendFrameOdd;
                    backendFrameOdd = false;
                }
            }
            return value;
        }
        const auto byte = replies.front();
        replies.pop_front();
        return byte;
    }

    void write(uint8_t byte, uint64_t now) {
        if (!powered) return;
        if (writePadding) {
            writePadding = false;
            if (byte == 0) return;
        }
        if (stage < download || (stage == download && firmware == Firmware::csr &&
                                 (bootBytes || (byte == 7 && !hci.FrameInProgress())))) {
            receiveStartup(byte);
            return;
        }
        if (firmware == Firmware::bcm && stage == download && !hci.FrameInProgress() && byte == 8)
            byte = 1;  // The BCM firmware container uses H4 type 8 for the FM setup command.
        if (!hci.Write(byte, 0, [this, now](const uint8_t* packet, size_t size) {
                send(packet, size, now);
                return true;
            }, false)) {
            hci.ResetToHci();
        }
    }

    void poll(uint64_t now) {
        if (now < nextPoll) return;
        backend.Poll();
        if (!backend.Connected()) failure = "Bluetooth controller disconnected";
        nextPoll = backend.Connected() ? now + pollCycles : UINT64_MAX;
    }

    uint64_t deadline() const { return nextPoll; }
    std::string status() const {
        if (!failure.empty()) return failure;
        if (backend.Connected()) return "connected";
        if (!powered) return "radio off";
        return stage == active ? "HCI ready" : "firmware startup";
    }

   private:
    friend struct Omap1710SnapshotCodec;
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;

    const uint64_t pollCycles;
    const char* const deviceName;
    std::array<uint8_t, 6> deviceAddress;
    const Firmware firmware;
    const bool setBackendAddress;
    const CsrReply csrReply;
    std::array<uint8_t, 6> controllerAddress;
    bool writePadding = false, readPadding = false, backendFrameOdd = false;
    enum Startup : uint8_t { negotiation, alive, download, active } stage = negotiation;
    enum Cts : uint8_t { initialCts, waitRtsLow, waitRtsHigh, operationalCts } ctsStage = initialCts;
    std::array<uint8_t, 10> bootPacket{};
    std::array<uint8_t, 12> csrBootPacket{};
    size_t bootBytes = 0;
    BluetoothBootstrap hci{false};
    BluetoothBackend backend;
    static constexpr size_t replyLimit = 512;
    std::deque<uint8_t> replies;
    std::array<uint8_t, 248> name{};
    uint8_t scan = 0, authentication = 0, encryption = 0;
    std::string path, failure;
    uint64_t nextPoll = UINT64_MAX;
    bool powered = false;

    bool alignedH4() const { return firmware != Firmware::ti; }

    void resetLocalCommands() {
        name.fill(0);
        const size_t length = std::char_traits<char>::length(deviceName);
        std::copy_n(deviceName, std::min(length, name.size() - 1), name.begin());
        scan = authentication = encryption = 0;
    }

    void reply(const uint8_t* data, size_t length) {
        if (replies.size() + length <= replyLimit) replies.insert(replies.end(), data, data + length);
    }

    // Bytes in the startup packet the current stage takes; bootBytes stays below it.
    size_t startupLength() const { return stage == negotiation ? (alignedH4() ? 12 : bootPacket.size()) : 4; }

    void receiveStartup(uint8_t byte) {
        const auto type = stage == negotiation ? 6 : 7;
        const size_t length = startupLength();
        uint8_t* packet = alignedH4() ? csrBootPacket.data() : bootPacket.data();
        if (!bootBytes && byte != type) return;
        packet[bootBytes++] = byte;
        if (bootBytes != length) return;
        bootBytes = 0;
        if (stage == negotiation) {
            packet[2] = 0x20;
            if (firmware == Firmware::bcm) {
                std::array<uint8_t, 14> response{};
                std::copy_n(packet, length, response.begin());
                response[1] = 12;
                reply(response.data(), response.size());
            } else reply(packet, length);
            ctsStage = waitRtsLow;
            stage = alive;
        } else {
            packet[2] = 0xcc;
            reply(packet, length);
            stage = download;
        }
    }

    void complete(uint16_t opcode, const uint8_t* parameters, size_t size) {
        std::array<uint8_t, 256> response{4, 0x0e, uint8_t(3 + size), 1,
                                         uint8_t(opcode), uint8_t(opcode >> 8)};
        std::copy_n(parameters, size, response.begin() + 6);
        const size_t length = size + 6;
        reply(response.data(), length + (alignedH4() && (length & 1)));
    }

    void localCommand(uint16_t opcode, const uint8_t* parameters, size_t length) {
        uint8_t result[249]{};
        size_t size = 1;
        switch (opcode) {
            case 0x1001:  // Version and manufacturer.
                result[1] = result[4] = alignedH4() ? 3 : 2;
                result[5] = firmware == Firmware::bcm ? 15 : firmware == Firmware::csr ? 10 : 13;
                size = 9;
                break;
            case 0x1003:  // Classic radio features.
                result[1] = 0x04;
                size = 9;
                break;
            case 0x1005:  // ACL and SCO buffer sizes.
                result[1] = 0xfd;
                result[2] = 3;
                result[4] = 4;
                size = 8;
                break;
            case 0x1009:
                std::copy(controllerAddress.begin(), controllerAddress.end(), result + 1);
                size = 7;
                break;
            case 0x0c03:
                resetLocalCommands();
                break;
            case 0x0c13:
                if (length == name.size()) std::copy_n(parameters, length, name.begin());
                else result[0] = 0x12;
                break;
            case 0x0c14:
                std::copy(name.begin(), name.end(), result + 1);
                size = sizeof(result);
                break;
            case 0x0c19: case 0x0c1f: case 0x0c21:
                result[1] = opcode == 0x0c19 ? scan : opcode == 0x0c1f ? authentication : encryption;
                size = 2;
                break;
            case 0x0c1a: case 0x0c20: case 0x0c22:
                if (length == 1) {
                    auto& setting = opcode == 0x0c1a ? scan : opcode == 0x0c20 ? authentication : encryption;
                    setting = parameters[0];
                } else result[0] = 0x12;
                break;
            case 0x0c01: case 0x0c05: case 0x0c16: case 0x0c18: case 0x0c24: case 0x0c26:
            case 0x0c31: case 0x0c33:
                break;
            case 0x0c23:  // Device class.
                size = 4;
                break;
            case 0x0c25:  // Voice setting.
                size = 3;
                break;
            case 0x0401: {  // Inquiry with no peers.
                const uint8_t events[]{4, 0x0f, 4, 0, 1, 1, 4, 4, 1, 1, 0};
                if (alignedH4()) {
                    const uint8_t padded[]{4, 0x0f, 4, 0, 1, 1, 4, 0, 4, 1, 1, 0};
                    reply(padded, sizeof(padded));
                } else reply(events, sizeof(events));
                return;
            }
            default: result[0] = 1; break;
        }
        complete(opcode, result, size);
    }

    void send(const uint8_t* packet, size_t size, uint64_t now) {
        const uint16_t opcode = packet[0] == 1 ? packet[1] | (packet[2] << 8) : 0;
        if (alignedH4()) writePadding = size & 1;
        if (firmware == Firmware::bcm && stage == download && opcode) {
            const uint8_t ok = 0;
            if (opcode == 0xfc01 && size == 10)
                std::copy_n(packet + 4, controllerAddress.size(), controllerAddress.begin());
            complete(opcode, &ok, 1);
            if (opcode == 0xfc18) stage = active;
            return;
        }
        if (stage == download && (opcode & 0xfc00) == 0xfc00) {
            if (firmware == Firmware::csr) {
                // The stock driver writes PSKEY_BDADDR before warm reset.
                if (size >= 29 && packet[15] == 1 && !packet[16])
                    controllerAddress = {packet[23], packet[24], packet[21], packet[25], packet[27], packet[28]};
                if (csrReply) {
                    std::array<uint8_t, 260> response{};
                    size_t length = 0;
                    if (csrReply(packet, size, response, length)) {
                        reply(response.data(), length);
                        return;
                    }
                }
                // The final warm-reset command has no completion event.
                if (size >= 13 && !(packet[9] | packet[10]) && packet[11] == 2 && packet[12] == 0x40) return;
                const uint8_t response[14]{4, 0xff, 11};
                reply(response, sizeof(response));
            } else {
                const uint8_t ok = 0;
                complete(opcode, &ok, 1);
            }
            return;
        }
        stage = active;
        if (!failure.empty()) return;
        if (path.empty()) {
            if (opcode) localCommand(opcode, packet + 4, size - 4);
            return;
        }
        if (!backend.Connected()) {
            if (setBackendAddress) backend.SetAddress(controllerAddress);
            if (backend.Open(path, failure)) nextPoll = now + pollCycles;
        }
        if (backend.Connected() && backend.Write(packet, size)) return;
        if (failure.empty()) failure = "Bluetooth controller write failed";
        nextPoll = UINT64_MAX;
    }
};

using Brf6150 = NokiaH4Radio;

#endif
