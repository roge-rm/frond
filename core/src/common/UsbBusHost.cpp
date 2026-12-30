#include "UsbBusHost.h"
#include "HardwareLab.h"

#include "CPCrc.h"
#include "RndisHost.h"
#include "UsbDrive.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

using R = UsbPacketResult;

namespace {
// Full-speed bit times: 12 Mbit/s.
uint64_t bitsNs(uint64_t bits) { return (bits * 1000 + 11) / 12; }
// Token (SYNC, PID, ADDR, ENDP, CRC5: 32), DATAx (SYNC, PID, CRC16: 32 + 8 * bytes),
// handshake (16), a 2-bit EOP after each packet and two 2-bit inter-packet gaps.
uint64_t transactionBits(unsigned bytes) { return 32 + 32 + 8ull * bytes + 16 + 3 * 2 + 2 * 2; }
constexpr uint64_t nakBits = 32 + 16 + 2 * 2 + 2;  // token, NAK/STALL handshake
constexpr uint64_t timeoutBits = 32 + 2 + 18;      // token, bus turnaround timeout
constexpr uint64_t sofBits = 32 + 2;
constexpr uint64_t eofGuardNs = 50000;             // keep clear of the frame end

std::string hex4(uint16_t value) {
    char text[8];
    std::snprintf(text, sizeof(text), "%04x", value);
    return text;
}
uint32_t readLe32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

uint32_t readBe32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
}

void writeLe32(uint8_t* p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = uint8_t(value >> (8 * i));
}

struct StorageOperation {
    const char* name;
    unsigned length;
    uint8_t cdbSize;
    uint8_t cdb[10];
    bool output{false};
};
enum StorageCommand { inquiry, ready, capacity, readSector, senseCommand, writeSector, syncCache, readBack };
constexpr StorageOperation storageCommands[] = {
    {"INQUIRY", 36, 6, {0x12, 0, 0, 0, 36}},
    {"TEST UNIT READY", 0, 6, {0x00}},
    {"READ CAPACITY(10)", 8, 10, {0x25}},
    {"READ(10)", 512, 10, {0x28, 0, 0, 0, 0, 0, 0, 0, 1}},
    {"REQUEST SENSE", 18, 6, {0x03, 0, 0, 0, 18}},
    {"WRITE(10)", 512, 10, {0x2a, 0, 0, 0, 0, 0, 0, 0, 1}, true},
    {"SYNCHRONIZE CACHE(10)", 0, 10, {0x35}},
    {"READ(10) after write", 512, 10, {0x28, 0, 0, 0, 0, 0, 0, 0, 1}},
};
constexpr size_t ethernetHeader = 14, maxEthernetFrame = 1518, fcsBytes = 4;
constexpr size_t maxZaurusTransfer = maxEthernetFrame + fcsBytes + 1;
// Sharp 1.01 can acknowledge OUT before its network function reads the FIFOs.
constexpr uint64_t zaurusNetworkSettleNs = 4000000000;
constexpr unsigned storageCommandBytes = 31;
// Sharp storage_fd starts work after a 100-jiffy timer on configuration.
constexpr uint64_t storageSettleNs = 1500000000, storageRetryNs = 500000000;
constexpr uint64_t storageTimeoutNs = 3000000000;
constexpr uint32_t cbwSignature = 0x43425355, cswSignature = 0x53425355;

std::string printable(const uint8_t* bytes, size_t size) {
    std::string text;
    for (size_t i = 0; i < size; ++i) text += bytes[i] >= 0x20 && bytes[i] < 0x7f ? char(bytes[i]) : '.';
    return text;
}
}  // namespace

UsbBusHost::UsbBusHost(std::function<UsbDevicePort()> udc, Link link, Mode mode)
    : udc(std::move(udc)), link(std::move(link)), mode(mode) {}

const char* UsbBusHost::PhaseName(Phase phase) {
    switch (phase) {
        case Phase::detached: return "detached";
        case Phase::waitEnable: return "waiting";
        case Phase::connect: return "connecting";
        case Phase::reset: return "resetting";
        case Phase::enumerate: return "enumerating";
        case Phase::running: return "running";
        case Phase::failed: return "failed";
    }
    return "?";
}

void UsbBusHost::Message(const std::string& text) {
    if (messages.size() < 64) messages.push_back(text);
}

void UsbBusHost::Attach() {
    if (phase != Phase::detached && phase != Phase::failed) return;
    Detach();
    phase = Phase::waitEnable;
    poked = true;  // look at the UDC on the next tick
}

void UsbBusHost::Detach() {
    inRequestAt = outRequestAt = 0;
    phase = Phase::detached;
    inFlight = Token::none;
    control = {};
    sofRunning = false;
    address = pendingAddress = 0;
    attempts = 0;
    failedMasked = false;
    outPending = clearHalt = false;
    outSize = 0;
    zaurusSend.clear();
    zaurusReceive.clear();
    zaurusSent = 0;
    zaurusDiscard = false;
    bulkTimeouts = 0;
    retryAt = busyUntil = lastControlEnd = requeryAt = 0;
    poked = waitSpace = false;
    step = 0;
    inEndpoint = outEndpoint = 0;
    portFunction.clear();
    configDescriptor.clear();
    storage = {};
    inMps = outMps = 0;
    if (drive) drive->Stop();
    StopRndis();
}

uint64_t UsbBusHost::NextWake() const {
    // Without a disk the drive still answers its client, so a poke needs a tick in every phase.
    if (poked && mode == Mode::drive) return 0;
    if (phase == Phase::detached || (phase == Phase::failed && !failedMasked)) return UINT64_MAX;
    if (poked) return 0;
    if (phase == Phase::failed) return UINT64_MAX;
    if (phase == Phase::waitEnable) return UINT64_MAX;  // the UDE and UDCICR writes poke
    if (phase == Phase::connect || phase == Phase::reset) return phaseAt;
    uint64_t wake = inFlight != Token::none ? busyUntil : retryAt;
    if (pendingAddress) wake = std::min(wake, addressAt);
    auto u = udc();
    if (sofRunning && u && u.SofWanted()) wake = std::min(wake, nextSof);
    if (rndisMode && inFlight == Token::none && !control.active)
        wake = std::min(wake, std::max({std::min(intRequestAt, rndis->NextWake()), retryAt, now}));
    return wake;
}

bool UsbBusHost::LinkWaiting() const {
    if (drive) return !poked && inFlight == Token::none && !control.active && drive->ClientWaiting();
    if (!ByteLink(mode) || phase != Phase::running || !inEndpoint ||
        inFlight != Token::none || control.active || poked) return false;
    if (rndisMode) return !outPending && rndis->OutPending();
    return (!outPending && link.pending && link.pending()) || (waitSpace && link.sendSpace && link.sendSpace() >= inMps);
}

// A NAK, or nothing to send: try again 10 us after the guest next touches the UDC
// (Poke), or once the next frame has started.
void UsbBusHost::Nak() {
    nakAt = now;
    retryAt = std::max(now + nakRetryNs, nextSof + bitsNs(sofBits));
}

bool UsbBusHost::Addressed() { return udc().Address() == address; }

// Enumeration failed: reset the port and start again a little later, a few times.
void UsbBusHost::Restart(const char* why) {
    Message(std::string("usb: ") + why);
    if (mode == Mode::zaurusNetwork) {
        zaurusSend.clear();
        zaurusReceive.clear();
        zaurusSent = 0;
        zaurusDiscard = outPending = false;
        outSize = 0;
    }
    inFlight = Token::none;
    control = {};
    sofRunning = false;
    clearHalt = false;
    inEndpoint = outEndpoint = inMps = outMps = 0;
    if (mode == Mode::storageProbe) {
        storage = {};
        outPending = false;
        outSize = 0;
    }
    if (drive) {
        drive->Stop();
        outPending = false;
        outSize = 0;
    }
    StopRndis();
    if (++attempts >= maxAttempts) {
        phase = Phase::failed;
        auto u = udc();
        failedMasked = u.OnBus() && !u.Listening();
        Message("usb: gave up; unplug and plug in again to retry");
        return;
    }
    phase = Phase::connect;
    phaseAt = now + retryNs;
}

void UsbBusHost::FailBulk(const char* why) {
    if (mode != Mode::storageProbe) return Restart(why);
    Message(std::string("usb storage: ") + why);
    storage.stage = StorageProbe::Stage::idle;
    clearHalt = outPending = false;
    outSize = 0;
}

bool UsbBusHost::ReadStringDescriptor(uint8_t index,uint16_t language) {
    if(phase!=Phase::running || control.active || inFlight != Token::none || clearHalt) return false;
    StartControl(0x80,6,uint16_t(0x0300|index),language,255, Completion::external);
    Poke();
    return true;
}

bool UsbBusHost::SelectAlternateSetting(uint8_t interface, uint8_t alternate) {
    if (mode != Mode::enumerationOnly || phase != Phase::running || control.active ||
        inFlight != Token::none || clearHalt) return false;
    StartControl(0x01, 11, alternate, interface, 0, Completion::external);
    Poke();
    return true;
}

void UsbBusHost::StartControl(uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint16_t length, Completion completion) {
    control = {};
    control.active = true;
    control.completion = completion;
    const uint8_t setup[8] = {type, request, uint8_t(value), uint8_t(value >> 8), uint8_t(index),
                              uint8_t(index >> 8), uint8_t(length), uint8_t(length >> 8)};
    std::memcpy(control.setup, setup, 8);
    // After a SOF, at least 1 ms after the previous transfer (and the address recovery).
    uint64_t earliest = std::max(lastControlEnd + frameNs, now + 1);
    if (pendingAddress) earliest = std::max(earliest, addressAt);
    control.startAt = (earliest + frameNs - 1) / frameNs * frameNs;
    const bool rndisControl = completion == Completion::rndisCommand || completion == Completion::rndisResponse;
    control.deadline = control.startAt + (rndisControl ? rndisControlTimeoutNs : controlTimeoutNs);
}

void UsbBusHost::ControlDone(Result result) {
    const auto completed = control;
    control.active = false;
    lastControlEnd = now;
    switch (completed.completion) {
        case Completion::enumeration: EnumerationStep(result); break;
        case Completion::clearHalt:
            clearHalt = false;
            if (result != Result::ok) FailBulk("could not clear a halted endpoint");
            break;
        case Completion::maxLun:
            // A device with one disk may refuse this.
            if (result == Result::ok || result == Result::stall)
                drive->Start(now, result == Result::ok && !completed.data.empty() ? completed.data[0] + 1u : 1u);
            else Restart("no answer to GET MAX LUN");
            break;
        case Completion::external: break;
        case Completion::rndisCommand:
            if (rndisMode) rndis->CommandSent(result == Result::ok, now);
            break;
        case Completion::storageCommand:
            if (result == Result::ok) StorageDataStage();
            else if (result == Result::stall) StorageResult(true, 0);
            else {
                Message("usb storage: command control transfer failed");
                storage.stage = StorageProbe::Stage::idle;
            }
            break;
        case Completion::rndisResponse:
            if (rndisMode) rndis->Response(result == Result::ok, completed.data.data(), completed.data.size(), now);
            break;
    }
    if (controlTrace) controlTrace(completed.setup, completed.data, result == Result::ok);
}

// SET_CONFIGURATION selects alternate setting zero on every interface.
bool UsbBusHost::ParseConfiguration() {
    const auto& d = configDescriptor;
    std::fill(std::begin(endpointMps), std::end(endpointMps), 0);
    std::fill(std::begin(interruptMps), std::end(interruptMps), 0);
    if (d.size() != configLength || d.size() < 9 || d[0] != 9 || d[1] != 2 ||
        (d[2] | d[3] << 8) != configLength || d[5] != configuration || !configuration || !d[4]) return false;
    bool interfaces[256]{}, activeAddresses[256]{}, addresses[256]{};
    bool alternates[256][256]{};
    unsigned interfaceCount = 0, expected = 0, endpoints = 0;
    bool haveInterface = false, active = false;
    for (size_t pos = 9; pos < d.size();) {
        if (d.size() - pos < 2 || d[pos] < 2 || d[pos] > d.size() - pos) return false;
        const auto* e = &d[pos];
        if (e[1] == 2) return false;
        if (e[1] == 4) {
            if (e[0] != 9 || e[2] >= d[4] || (haveInterface && endpoints != expected) || alternates[e[2]][e[3]]) return false;
            alternates[e[2]][e[3]] = true;
            if (!interfaces[e[2]]) { interfaces[e[2]] = true; ++interfaceCount; }
            std::fill(std::begin(addresses), std::end(addresses), false);
            haveInterface = true;
            active = e[3] == 0;
            expected = e[4];
            endpoints = 0;
        } else if (e[1] == 5) {
            if (e[0] != 7 || !haveInterface || !(e[2] & 15) || (e[2] & 0x70)) return false;
            if (addresses[e[2]]) return false;
            addresses[e[2]] = true;
            ++endpoints;
            const unsigned mps = e[4] | e[5] << 8;
            if ((e[3] & 3) == 2 && (e[3] != 2 || (mps != 8 && mps != 16 && mps != 32 && mps != 64))) return false;
            if (active) {
                if (activeAddresses[e[2]]) return false;
                activeAddresses[e[2]] = true;
                if (e[3] == 2) endpointMps[e[2]] = uint8_t(mps);
                if ((e[3] & 3) == 3 && (e[2] & 0x80) && mps && mps <= 64) interruptMps[e[2] & 15] = uint8_t(mps);
            }
        }
        pos += e[0];
    }
    if (!haveInterface || endpoints != expected || interfaceCount != d[4]) return false;
    for (unsigned i = 0; i < 256; ++i)
        if (interfaces[i] && !alternates[i][0]) return false;
    return true;
}

bool UsbBusHost::SelectEndpoints() {
    inMps = outMps = 0;
    if (!inEndpoint && !outEndpoint) return portFunction.empty();
    if (!inEndpoint || inEndpoint > 15 || !outEndpoint || outEndpoint > 15) return false;
    inMps = endpointMps[0x80 | inEndpoint];
    outMps = endpointMps[outEndpoint];
    return inMps && outMps;
}

bool UsbBusHost::SelectIpaqSerial() {
    if (vendor != 0x03f0 || product != 0x1016) return false;
    const auto& descriptor = configDescriptor;
    size_t pos = 9;
    if (pos + 9 > descriptor.size()) return false;
    const auto* iface = &descriptor[pos];
    if (iface[0] < 9 || iface[1] != 4 || iface[2] != 0 || iface[3] != 0 ||
        iface[4] != 2 || iface[5] != 0xff) return false;
    pos += iface[0];
    for (unsigned count = 0; count < 2; ++count) {
        if (pos + 7 > descriptor.size()) return false;
        const auto* ep = &descriptor[pos];
        if (ep[0] < 7 || ep[1] != 5 || ep[3] != 2) return false;
        ((ep[2] & 0x80) ? inEndpoint : outEndpoint) = ep[2] & 15;
        pos += ep[0];
    }
    return inEndpoint && outEndpoint && SelectEndpoints();
}

bool UsbBusHost::SelectSingleBulkPort(const char* function) {
    if (configDescriptor[4] != 1) return false;
    uint8_t bulkIn = 0, bulkOut = 0;
    for (uint8_t endpoint = 1; endpoint < 16; ++endpoint) {
        if (endpointMps[0x80 | endpoint]) {
            if (bulkIn) return false;
            bulkIn = endpoint;
        }
        if (endpointMps[endpoint]) {
            if (bulkOut) return false;
            bulkOut = endpoint;
        }
    }
    if (!bulkIn || !bulkOut) return false;
    inEndpoint = bulkIn;
    outEndpoint = bulkOut;
    portFunction = function;
    return true;
}

// An RNDIS control interface (alternate 0) with an interrupt IN endpoint, then a CDC data interface with
// bulk IN and OUT.
bool UsbBusHost::FindRndis() {
    const auto& d = configDescriptor;
    int control = -1;
    uint8_t interrupt = 0, in = 0, out = 0;
    bool data = false, active = false;
    for (size_t pos = 9; pos + 2 <= d.size() && d[pos] >= 2; pos += d[pos]) {
        const auto* e = &d[pos];
        if (e[1] == 4 && e[0] >= 9) {
            active = e[3] == 0;
            if (!active) continue;
            const bool rndisClass = (e[5] == 0xef && e[6] == 1 && e[7] == 1) || (e[5] == 2 && e[6] == 2 && e[7] == 0xff) ||
                                    (e[5] == 0xe0 && e[6] == 1 && e[7] == 3);
            if (control < 0 && rndisClass) control = e[2];
            else if (control >= 0 && !data && e[5] == 0x0a) data = true;
            else if (control >= 0 && data) break;
        } else if (e[1] == 5 && e[0] >= 7 && active && control >= 0) {
            if (!data && (e[3] & 3) == 3 && (e[2] & 0x80)) interrupt = e[2] & 15;
            if (data && e[3] == 2) ((e[2] & 0x80) ? in : out) = e[2] & 15;
        }
    }
    if (control < 0 || !interrupt || !in || !out || !interruptMps[interrupt]) return false;
    rndisInterface = uint8_t(control);
    intEndpoint = interrupt;
    intMps = interruptMps[interrupt];
    inEndpoint = in;
    outEndpoint = out;
    return SelectEndpoints();
}

// Sharp CDC SAFE MDLM puts both bulk endpoints on the same interface.
bool UsbBusHost::SelectZaurusNetwork() {
    if (vendor != 0x04dd || (product != 0x9031 && product != 0x9032 &&
                             product != 0x8005 && product != 0x8006) || configDescriptor[4] != 1) return false;
    constexpr uint8_t safeGuid[]{0x5d, 0x34, 0xcf, 0x66, 0x11, 0x18, 0x11, 0xd6,
                                 0xa2, 0x1a, 0x00, 0x01, 0x02, 0xca, 0x9a, 0x7f};
    bool mdlm = false, safe = false, crcPadBefore = false;
    uint8_t bulkIn = 0, bulkOut = 0;
    for (size_t pos = 9; pos < configDescriptor.size(); pos += configDescriptor[pos]) {
        const auto* desc = &configDescriptor[pos];
        if (desc[1] == 4) {
            mdlm = desc[3] == 0 && desc[5] == 2 && desc[6] == 0x0a && desc[7] == 0;
        } else if (mdlm && desc[1] == 0x24) {
            if (desc[0] == 21 && desc[2] == 0x12)
                safe = std::equal(std::begin(safeGuid), std::end(safeGuid), desc + 5);
            if (desc[0] == 6 && desc[2] == 0x13 && desc[3] == 0)
                crcPadBefore = desc[5] == 3;
        } else if (mdlm && desc[1] == 5 && desc[3] == 2) {
            auto& endpoint = desc[2] & 0x80 ? bulkIn : bulkOut;
            if (endpoint) return false;
            endpoint = desc[2] & 15;
        }
    }
    if (!safe || !crcPadBefore || !bulkIn || !bulkOut) return false;
    inEndpoint = bulkIn;
    outEndpoint = bulkOut;
    return SelectEndpoints();
}

// The SL-5500 puts both bulk endpoints on one CDC data alternate.
bool UsbBusHost::SelectCollieNetwork(uint8_t& dataInterface, uint8_t& alternate) {
    if (configDescriptor[4] != 2) return false;
    struct Endpoints {
        uint8_t in = 0, out = 0, inMps = 0, outMps = 0;
    } pairs[2];
    Endpoints* selected = nullptr;
    bool control = false, data = false;
    for (size_t pos = 9; pos < configDescriptor.size(); pos += configDescriptor[pos]) {
        const auto* desc = &configDescriptor[pos];
        if (desc[1] == 4) {
            selected = nullptr;
            if (desc[3] == 0 && desc[5] == 2 && desc[6] == 6) control = true;
            if (desc[5] != 0x0a || desc[3] > 1) continue;
            if (data && dataInterface != desc[2]) return false;
            data = true;
            dataInterface = desc[2];
            selected = &pairs[desc[3]];
        } else if (selected && desc[1] == 5 && desc[3] == 2) {
            const bool in = desc[2] & 0x80;
            uint8_t& endpoint = in ? selected->in : selected->out;
            if (endpoint) return false;
            endpoint = desc[2] & 15;
            (in ? selected->inMps : selected->outMps) = desc[4];
        }
    }
    if (!control || !data) return false;
    alternate = pairs[0].in && pairs[0].out ? 0 : 1;
    const auto& pair = pairs[alternate];
    if (!pair.in || !pair.out) return false;
    inEndpoint = pair.in;
    outEndpoint = pair.out;
    inMps = pair.inMps;
    outMps = pair.outMps;
    return true;
}

void UsbBusHost::FinishZaurusNetwork() {
    phase = Phase::running;
    attempts = 0;
    ++counters.enumerations;
    outRequestAt = now + zaurusNetworkSettleNs;
    Message(product == 0x8004 ? "usb: Sharp SL-5500 PC Link network configured"
                              : "usb: Sharp PC Link SAFE network configured");
}

bool UsbBusHost::ZaurusNetworkSend(const uint8_t* frame, size_t size) {
    if (!ZaurusNetworkCanSend() || !frame || size < ethernetHeader || size > maxEthernetFrame) return false;
    zaurusSend.assign(frame, frame + size);
    // PADBEFORE keeps the last OUT packet short and covers the pad with the FCS.
    const bool needsTerminator = (size + fcsBytes) % outMps == 0;
    if (product != 0x8004 && needsTerminator) zaurusSend.push_back(0);
    const uint32_t fcs = crc::CRC32(zaurusSend.data(), zaurusSend.size());
    const size_t offset = zaurusSend.size();
    zaurusSend.resize(offset + fcsBytes);
    writeLe32(zaurusSend.data() + offset, fcs);
    if (product == 0x8004 && needsTerminator) zaurusSend.push_back(0);
    zaurusSent = 0;
    Poke();
    return true;
}

void UsbBusHost::ZaurusNetworkIn(const uint8_t* data, unsigned size) {
    if (size > maxZaurusTransfer - zaurusReceive.size()) zaurusDiscard = true;
    if (!zaurusDiscard) zaurusReceive.insert(zaurusReceive.end(), data, data + size);
    if (size == inMps) return;

    const auto* frame = zaurusReceive.data();
    const size_t length = zaurusReceive.size();
    size_t payload = length >= fcsBytes ? length - fcsBytes : 0;
    auto valid = [&] {
        return payload >= ethernetHeader && payload <= maxEthernetFrame &&
               crc::CRC32(frame, payload) == readLe32(frame + payload);
    };
    if (!zaurusDiscard) {
        // Accept a one-byte USB terminator after the FCS, as used by Linux usbnet.
        if (!valid() && size == 1 && length > fcsBytes && !zaurusReceive.back()) --payload;
        if (valid() && zaurusFrameFromDevice) zaurusFrameFromDevice(frame, payload);
    }
    zaurusReceive.clear();
    zaurusDiscard = false;
}

void UsbBusHost::StopRndis() {
    if (rndisMode && rndis) rndis->Stop();
    rndisMode = false;
    intEndpoint = intMps = 0;
    intRequestAt = 0;
}

bool UsbBusHost::SelectDrive() {
    unsigned bulkIn = 0, bulkOut = 0;
    bool massStorage = false;
    for (size_t pos = 9; pos < configDescriptor.size(); pos += configDescriptor[pos]) {
        const auto* desc = &configDescriptor[pos];
        if (desc[1] == 4) {
            if (bulkIn && bulkOut) break;
            massStorage = desc[3] == 0 && desc[5] == 8 && desc[6] == 6 && desc[7] == 0x50;
            if (massStorage) storage.interface = desc[2];
        } else if (massStorage && desc[1] == 5 && desc[3] == 2) {
            (desc[2] & 0x80 ? bulkIn : bulkOut) = desc[2];
        }
    }
    if (!bulkIn || !bulkOut || endpointMps[bulkOut] < storageCommandBytes) return false;
    inEndpoint = uint8_t(bulkIn & 15);
    outEndpoint = uint8_t(bulkOut & 15);
    return SelectEndpoints();
}

bool UsbBusHost::SelectStorage() {
    if (vendor == 0x054c && product == 0x0145) return SelectClieStorage();
    const bool zaurus = vendor == 0x04dd && product == 0x9050;
    const bool maemo = vendor == 0x0421 &&
                       (product == 0x0431 || product == 0x04c3 || product == 0x0096 || product == 0x01c7);
    if ((!zaurus && !maemo) || configDescriptor[4] != 1) return false;
    unsigned bulkIn = 0, bulkOut = 0;
    bool massStorage = false;
    for (size_t pos = 9; pos < configDescriptor.size(); pos += configDescriptor[pos]) {
        const auto* desc = &configDescriptor[pos];
        if (desc[1] == 4) {
            massStorage = desc[3] == 0 && desc[5] == 8 && desc[6] == 6 && desc[7] == 0x50;
        } else if (massStorage && desc[1] == 5 && desc[3] == 2) {
            auto& ep = desc[2] & 0x80 ? bulkIn : bulkOut;
            if (ep) return false;
            ep = desc[2];
        }
    }
    if (!bulkIn || !bulkOut || endpointMps[bulkOut] < storageCommandBytes) return false;
    inEndpoint = uint8_t(bulkIn & 15);
    outEndpoint = uint8_t(bulkOut & 15);
    return SelectEndpoints();
}

bool UsbBusHost::SelectClieStorage() {
    const uint8_t* interface = nullptr;
    uint8_t bulkIn = 0, bulkOut = 0, intIn = 0;
    for (size_t pos = 9; pos < configDescriptor.size(); pos += configDescriptor[pos]) {
        const auto* desc = &configDescriptor[pos];
        if (desc[1] == 4) {
            if (interface) break;
            if (!desc[3] && desc[5] == 8 && desc[6] == 5 && desc[7] == 0) interface = desc;
        } else if (interface && desc[1] == 5) {
            if (desc[3] == 2) (desc[2] & 0x80 ? bulkIn : bulkOut) = desc[2];
            if (desc[3] == 3 && (desc[2] & 0x80)) intIn = desc[2] & 15;
        }
    }
    if (!interface || !bulkIn || !bulkOut || !intIn || interruptMps[intIn] < 2) return false;
    inEndpoint = bulkIn & 15;
    outEndpoint = bulkOut & 15;
    if (!SelectEndpoints()) return false;
    storage.cbi = true;
    storage.interface = interface[2];
    intEndpoint = intIn;
    intMps = interruptMps[intIn];
    return true;
}

bool UsbBusHost::ArmStorageWriteCheck(StorageWriteCheck check) {
    if (mode != Mode::storageProbe || phase != Phase::detached || storageWriteCheck ||
        !check.lba || check.expected == check.replacement) return false;
    storageWriteCheck = std::move(check);
    storageWriteArmed = true;
    return true;
}

void UsbBusHost::StorageReply(const uint8_t* data, unsigned size) {
    const auto& command = storageCommands[storage.command];
    const bool statusPacket = !storage.cbi && size == 13 && readLe32(data) == cswSignature;
    if (storage.stage == StorageProbe::Stage::data && !statusPacket &&
        size <= command.length - storage.received) {
        std::memcpy(storage.data + storage.received, data, size);
        storage.received += size;
        if (storage.received == command.length || size < inMps)
            storage.stage = StorageProbe::Stage::status;
        return;
    }
    if (!size) {
        storage.stage = StorageProbe::Stage::status;
        return;
    }
    if (!statusPacket || readLe32(data + 4) != storage.tag || readLe32(data + 8) > command.length || data[12] > 1) {
        Message(std::string("usb storage: invalid status for ") + command.name);
        storage.stage = StorageProbe::Stage::idle;
        return;
    }
    StorageResult(data[12] != 0, readLe32(data + 8));
}

void UsbBusHost::StorageDataStage() {
    const auto& command = storageCommands[storage.command];
    storage.stage = !command.length ? StorageProbe::Stage::status :
                    command.output ? StorageProbe::Stage::writeData : StorageProbe::Stage::data;
}

void UsbBusHost::StorageResult(bool failed, uint32_t residue) {
    const auto& command = storageCommands[storage.command];
    const auto stop = [&] (const std::string& explanation) {
        Message("usb storage: " + explanation);
        storage.stage = StorageProbe::Stage::idle;
    };
    const auto start = [&] (unsigned next, uint64_t delay = 0) {
        ++storage.tag;
        storage.command = next;
        storage.received = 0;
        outRequestAt = std::max(outRequestAt, now + delay);
        storage.deadline = outRequestAt + storageTimeoutNs;
        storage.stage = StorageProbe::Stage::command;
    };
    if (failed) {
        if (storage.command == senseCommand) return stop("REQUEST SENSE failed");
        storage.failedCommand = storage.command;
        return start(senseCommand);
    }
    if (residue || storage.received != command.length)
        return stop(std::string("incomplete data for ") + command.name);

    switch (storage.command) {
        case inquiry:
            Message("usb storage: INQUIRY " + printable(storage.data + 8, 28));
            break;
        case ready:
            Message("usb storage: medium ready");
            break;
        case capacity: {
            const auto blocks = uint64_t(readBe32(storage.data)) + 1;
            const auto blockSize = readBe32(storage.data + 4);
            Message("usb storage: " + std::to_string(blocks) + " blocks of " + std::to_string(blockSize) + " bytes");
            if (blockSize != sizeof(storage.data)) return stop("unsupported block size");
            if (storage.writingCheck && storageWriteCheck->lba >= blocks)
                return stop("write-check LBA is outside the medium");
            break;
        }
        case readSector: {
            if (storage.writingCheck) {
                if (!std::equal(storageWriteCheck->expected.begin(), storageWriteCheck->expected.end(),
                                storage.data)) return stop("write-check preimage differs");
                storageWriteArmed = false;
                return start(writeSector);
            }
            uint32_t hash = 2166136261u;
            for (uint8_t byte : storage.data) hash = (hash ^ byte) * 16777619u;
            Message("usb storage: read LBA 0, FNV-1a " + hex4(uint16_t(hash >> 16)) + hex4(uint16_t(hash)));
            storage.stage = StorageProbe::Stage::idle;
            return;
        }
        case writeSector:
            Message("usb storage: write acknowledged");
            break;
        case syncCache:
            Message("usb storage: cache synchronised");
            break;
        case readBack:
            return stop(std::equal(storageWriteCheck->replacement.begin(), storageWriteCheck->replacement.end(),
                                   storage.data) ? "write-check verified LBA " + std::to_string(storageWriteCheck->lba)
                                                 : "write-check readback differs");
        case senseCommand: {
            if ((storage.data[0] & 0x7f) != 0x70 && (storage.data[0] & 0x7f) != 0x71)
                return stop("unsupported REQUEST SENSE format");
            const unsigned key = storage.data[2] & 15, asc = storage.data[12], ascq = storage.data[13];
            char code[20];
            std::snprintf(code, sizeof(code), " %02x/%02x/%02x", key, asc, ascq);
            const std::string parse = std::string(storageCommands[storage.failedCommand].name) + " sense" + code;
            if (storage.failedCommand == syncCache && key == 5 && asc == 0x20) {
                Message("usb storage: cache synchronise unsupported by guest");
                return start(readBack);
            }
            if (storage.failedCommand != writeSector &&
                (key == 6 || (key == 2 && asc == 4)) && storage.retries < 3) {
                ++storage.retries;
                Message("usb storage: " + parse + ", retrying");
                return start(storage.failedCommand, storageRetryNs);
            }
            return stop(parse);
        }
    }
    start(storage.command + 1);
}

void UsbBusHost::EnumerationStep(Result result) {
    const auto& d = control.data;
    auto fail = [&](const char* what) {
        Restart((std::string(what) + (result == Result::stall ? " stalled" :
                                      result == Result::timeout ? " timed out" : " failed")).c_str());
    };
    switch (step) {
        case 0:  // GET_DESCRIPTOR(device, 8) at address 0
            if (result != Result::ok || d.size() < 8 ||
                (d[7] != 8 && d[7] != 16 && d[7] != 32 && d[7] != 64))
                return fail("device descriptor");
            maxPacket0 = d[7];
            step = 1;
            return StartControl(0x00, 5, deviceAddress, 0, 0);
        case 1:  // SET_ADDRESS, then 2 ms recovery (USB 2.0 9.2.6.3)
            if (result != Result::ok) return fail("SET_ADDRESS");
            pendingAddress = deviceAddress;
            addressAt = now + 2 * frameNs;
            step = 2;
            return StartControl(0x80, 6, 0x0100, 0, 18);
        case 2:
            if (result != Result::ok || d.size() < 18) return fail("device descriptor");
            vendor = uint16_t(d[8] | d[9] << 8);
            product = uint16_t(d[10] | d[11] << 8);
            step = 3;
            return StartControl(0x80, 6, 0x0200, 0, 9);
        case 3:
            if (result != Result::ok || d.size() < 9 || d[0] != 9 || d[1] != 2) return fail("configuration descriptor");
            configLength = uint16_t(d[2] | d[3] << 8);
            configuration = d[5];
            configDescriptor = d;
            if (configLength < 9 || !configuration) return fail("configuration descriptor");
            step = 4;
            return StartControl(0x80, 6, 0x0200, 0, configLength);
        case 4:
            if (d.size() < 9 || !std::equal(configDescriptor.begin(), configDescriptor.end(), d.begin()))
                return fail("inconsistent configuration header");
            configDescriptor = d;
            if (result != Result::ok || !ParseConfiguration()) return fail("configuration descriptor");
            step = 5;
            return StartControl(0x00, 9, configuration, 0, 0);
        case 5:
            if (result != Result::ok) return fail("SET_CONFIGURATION");
            if (mode == Mode::zaurusNetwork) {
                if (vendor == 0x04dd && product == 0x8004) {
                    uint8_t dataInterface = 0, alternate = 0;
                    if (!SelectCollieNetwork(dataInterface, alternate))
                        return fail("Sharp SL-5500 PC Link CDC configuration");
                    if (alternate) {
                        step = 11;
                        return StartControl(0x01, 11, alternate, dataInterface, 0);
                    }
                } else if (!SelectZaurusNetwork()) {
                    return fail("Sharp PC Link SAFE MDLM configuration");
                }
                return FinishZaurusNetwork();
            }
            if (mode == Mode::ipaqSerial) {
                if (!SelectIpaqSerial()) return fail("iPAQ USB serial interface");
                step = 8;
                // The iPAQ driver starts the direct connection when the host asserts DTR.
                return StartControl(0x21, 0x22, 1, 0, 0);
            }
            if (mode == Mode::drive) {
                phase = Phase::running;
                attempts = 0;
                ++counters.enumerations;
                const bool found = SelectDrive();
                Message("usb: enumerated " + hex4(vendor) + ":" + hex4(product) +
                        (found ? ", mass storage" : ", not a drive; start drive mode on the device"));
                if (found) StartControl(0xa1, 0xfe, 0, storage.interface, 1, Completion::maxLun);
                return;
            }
            if (mode != Mode::normal) {
                phase = Phase::running;
                attempts = 0;
                ++counters.enumerations;
                std::string description = "usb: enumerated " + hex4(vendor) + ":" + hex4(product) + ", configuration";
                constexpr char digits[] = "0123456789abcdef";
                for (uint8_t byte : configDescriptor) {
                    description += ' ';
                    description += digits[byte >> 4];
                    description += digits[byte & 15];
                }
                Message(description);
                if (mode == Mode::storageProbe) {
                    if (SelectStorage()) {
                        storage.writingCheck = storageWriteArmed;
                        storage.stage = StorageProbe::Stage::command;
                        outRequestAt = now + storageSettleNs;
                        storage.deadline = outRequestAt + storageTimeoutNs;
                    } else {
                        Message("usb storage: supported mass storage interface not found");
                    }
                }
                return;
            }
            if (rndis && FindRndis()) {
                phase = Phase::running;
                attempts = 0;
                rndisMode = true;
                intRequestAt = now;
                rndis->Start(inMps, now);
                ++counters.enumerations;
                Message("usb: enumerated " + hex4(vendor) + ":" + hex4(product) + ", RNDIS on interface " +
                        std::to_string(rndisInterface) + ", IN " + std::to_string(inEndpoint) + " OUT " +
                        std::to_string(outEndpoint) + " interrupt " + std::to_string(intEndpoint));
                return;
            }
            if ((vendor == 0x03f0 && product == 0x1016) || (vendor == 0x413c && product == 0x4005)) {
                if (!SelectSingleBulkPort("serial")) return fail("ActiveSync USB serial configuration");
                step = 8;
                return StartControl(0x21, 0x22, 1, 0, 0);  // Assert DTR to start the guest's serial handshake.
            }
            // Sony's OS 3.5 driver uses one bulk pair and the two standard queries.
            if (vendor == 0x054c && product == 0x0038) {
                if (!SelectSingleBulkPort("hotsync")) return fail("S300 HotSync configuration");
                step = 9;
                return StartControl(0x80, 8, 0, 0, 1);  // GET_CONFIGURATION
            }
            // The Epson companion chip handles control requests itself. The Treo's pair of
            // bulk FIFO endpoints identifies the HotSync connection in its descriptors.
            if (vendor == 0x082d && product == 0x0200 && endpointMps[3] && endpointMps[0x84]) {
                inEndpoint = 4;
                outEndpoint = 3;
                portFunction = "hotsync";
                intEndpoint = 2;
                intMps = interruptMps[2];
                intRequestAt = now;
                break;
            }
            step = 6;
            // GET_EXT_CONNECTION_INFORMATION, as pilot-link and the Linux visor driver ask.
            return StartControl(0xc2, 4, 0, 0, 20);
        case 6:
            inEndpoint = outEndpoint = 0;
            portFunction.clear();
            if (result == Result::ok && d.size() >= 12 && d[0]) {
                // num_ports, endpoint_numbers_different, 2 reserved, then 8 bytes per port:
                // function id (4), port, endpoint info (IN << 4 | OUT), 2 reserved.
                const unsigned ports = std::min<unsigned>(d[0], unsigned((d.size() - 4) / 8));
                unsigned chosen = 0;
                for (unsigned i = 0; i < ports; ++i)
                    if (!std::memcmp(&d[4 + 8 * i], "cnys", 4)) chosen = i;
                const uint8_t* port = &d[4 + 8 * chosen];
                portFunction = printable(port, 4);
                inEndpoint = d[1] ? port[5] >> 4 : port[4];
                outEndpoint = d[1] ? port[5] & 15 : port[4];
            } else if (result == Result::stall) {
                step = 7;
                // GET_CONNECTION_INFORMATION (Visor, Palm OS 3): pick the HotSync port.
                return StartControl(0xc2, 3, 0, 0, 18);
            }
            break;
        case 7:
            if (result == Result::ok && d.size() >= 4) {
                const unsigned ports = std::min<unsigned>(d[0] | d[1] << 8, unsigned((d.size() - 2) / 2));
                for (unsigned i = 0; i < ports; ++i)
                    if (d[2 + 2 * i] == 2) {
                        portFunction = "hotsync";
                        inEndpoint = outEndpoint = d[3 + 2 * i];
                    }
            }
            break;
        case 8:
            if (mode == Mode::ipaqSerial) {
                if (result != Result::ok) return fail("iPAQ USB serial control lines");
                portFunction = "ActiveSync";
            } else if (result != Result::ok) {
                return fail("ActiveSync USB serial line state");
            }
            break;
        case 9:
            if (result != Result::ok || d.size() != 1 || d[0] != configuration)
                return fail("S300 GET_CONFIGURATION");
            step = 10;
            return StartControl(0x81, 10, 0, 0, 1);  // GET_INTERFACE
        case 11:
            if (result != Result::ok) return fail("Sharp SL-5500 PC Link SET_INTERFACE");
            return FinishZaurusNetwork();
        case 10:
            if (result != Result::ok || d.size() != 1 || d[0] != 0) return fail("S300 GET_INTERFACE");
            break;
    }
    if (!SelectEndpoints()) return Restart("invalid bulk endpoints in port list");
    const bool wasRunning = phase == Phase::running;
    phase = Phase::running;
    attempts = 0;
    // No port named yet (the TX lists none outside HotSync at times): ask again each
    // second. The bulk endpoints are never guessed; the TX ROM faults on OUT data to an
    // endpoint it has not set up.
    if (!inEndpoint || !outEndpoint) {
        inEndpoint = outEndpoint = 0;
        requeryAt = now + 1000 * frameNs;
        if (!wasRunning) {
            ++counters.enumerations;
            Message("usb: enumerated " + hex4(vendor) + ":" + hex4(product) + ", no HotSync port yet");
        }
        return;
    }
    if (!wasRunning) ++counters.enumerations;
    Message("usb: enumerated " + hex4(vendor) + ":" + hex4(product) + ", port " +
            (portFunction.empty() ? std::string("(none)") : "'" + portFunction + "'") + " IN " +
            std::to_string(inEndpoint) + " OUT " + std::to_string(outEndpoint));
}

// Reserves bus time for a transaction of `bits`, handshake included.
// False if it would not fit in what is left of this frame.
bool UsbBusHost::Begin(Token token, unsigned bits) {
    const uint64_t ns = bitsNs(bits);
    if (now < lastSof + bitsNs(sofBits)) {
        retryAt = lastSof + bitsNs(sofBits);
        return false;
    }
    if (now % frameNs + ns + eofGuardNs > frameNs) {
        retryAt = nextSof + bitsNs(sofBits);
        return false;
    }
    inFlight = token;
    busyUntil = now + ns;
    if (log) log->push_back({now, now + ns});
    ++counters.transactions;
    return true;
}

bool UsbBusHost::StartTransaction() {
    auto u = udc();
    if (control.active) {
        if (now < control.startAt) {
            retryAt = control.startAt;
            return false;
        }
        if (now > control.deadline) {
            ControlDone(Result::timeout);
            return false;
        }
        switch (control.stage) {
            case Stage::setup: return Begin(Token::setup, unsigned(transactionBits(8)));
            case Stage::dataOut: {
                const unsigned length = control.setup[6] | control.setup[7] << 8;
                return Begin(Token::out0, unsigned(transactionBits(std::min<unsigned>(maxPacket0, length - unsigned(control.sent)))));
            }
            case Stage::statusOut: return Begin(Token::out0, unsigned(transactionBits(0)));
            case Stage::dataIn:
            case Stage::statusIn: {
                if (!Addressed()) return Begin(Token::in0, unsigned(timeoutBits));
                unsigned size = 0;
                const R r = u.PeekIn(0, &size);
                return Begin(Token::in0, unsigned(r == R::Ack ? transactionBits(size) : r == R::Timeout ? timeoutBits : nakBits));
            }
        }
        return false;
    }
    if (phase != Phase::running) return false;
    const bool storageMode = mode == Mode::storageProbe;
    if (storageMode && storage.stage != StorageProbe::Stage::idle && now >= storage.deadline) {
        Message(std::string("usb storage: timed out waiting for ") + storageCommands[storage.command].name);
        storage.stage = StorageProbe::Stage::idle;
        outPending = false;
        outSize = 0;
    }
    if (mode == Mode::enumerationOnly || (storageMode && storage.stage == StorageProbe::Stage::idle)) {
        retryAt = UINT64_MAX;
        return false;
    }
    if (mode == Mode::drive) {
        drive->Service(now);
        for (auto& text : drive->TakeMessages()) Message(text);
        if (drive->Failed()) {
            Restart("the drive stopped answering");
            return false;
        }
        if (!drive->Running()) {
            retryAt = UINT64_MAX;
            return false;
        }
    }
    if (rndisMode) {
        if (clearHalt) {
            StartControl(0x02, 1, 0, haltedEndpoint, 0, Completion::clearHalt);
            return false;
        }
        // EP0 first: a command to send, then a response to fetch; then the interrupt endpoint once a frame.
        std::vector<uint8_t> message;
        if (rndis->NextCommand(message, now)) {
            StartControl(0x21, 0, 0, rndisInterface, uint16_t(message.size()), Completion::rndisCommand);
            control.out = std::move(message);
            return false;
        }
        if (rndis->WantResponse(now)) {
            StartControl(0xa1, 1, 0, rndisInterface, 1025, Completion::rndisResponse);
            return false;
        }
    }
    if ((rndisMode || (vendor == 0x082d && product == 0x0200 && intMps)) && now >= intRequestAt) {
        intRequestAt = (now / frameNs + 1) * frameNs;
        inFlightEndpoint = uint8_t(0x80 | intEndpoint);
        if (!Addressed()) return Begin(Token::intIn, unsigned(timeoutBits));
        unsigned size = 0;
        const R r = u.PeekIn(inFlightEndpoint, &size);
        return Begin(Token::intIn, unsigned(r == R::Ack ? transactionBits(std::min<unsigned>(size, intMps)) : r == R::Timeout ? timeoutBits : nakBits));
    }
    if (!inEndpoint) {
        if (now < requeryAt) {
            retryAt = requeryAt;
            return false;
        }
        step = 6;
        StartControl(0xc2, 4, 0, 0, 20);
        return false;
    }
    if (clearHalt) {
        StartControl(0x02, 1, 0, haltedEndpoint, 0, Completion::clearHalt);
        return false;
    }
    if (storageMode && storage.stage == StorageProbe::Stage::command && now < outRequestAt) {
        retryAt = outRequestAt;
        return false;
    }
    if (storageMode && storage.cbi) {
        if (storage.stage == StorageProbe::Stage::command) {
            const auto& command = storageCommands[storage.command];
            StartControl(0x21, 0, 0, storage.interface, 12, Completion::storageCommand);
            control.out.resize(12, 0);
            std::copy_n(command.cdb, command.cdbSize, control.out.data());
            if (storage.writingCheck && (storage.command == readSector || storage.command == writeSector ||
                                         storage.command == readBack)) {
                for (unsigned i = 0; i < 4; ++i)
                    control.out[2 + i] = uint8_t(storageWriteCheck->lba >> (24 - 8 * i));
            }
            return false;
        }
        if (storage.stage == StorageProbe::Stage::status) {
            if (now < intRequestAt) {
                retryAt = intRequestAt;
                return false;
            }
            intRequestAt = (now / frameNs + 1) * frameNs;
            inFlightEndpoint = 0x80 | intEndpoint;
            unsigned size = 0;
            const R r = Addressed() ? u.PeekIn(inFlightEndpoint, &size) : R::Timeout;
            return Begin(Token::intIn, unsigned(r == R::Ack ? transactionBits(size) :
                                               r == R::Timeout ? timeoutBits : nakBits));
        }
    }
    if (mode == Mode::drive) {
        if (!outPending) outPending = drive->OutPacket(outPacket, outMps, outSize, now);
    } else if (!outPending && storageMode && storage.stage == StorageProbe::Stage::writeData) {
        outSize = std::min<unsigned>(outMps, storageSectorSize - storage.received);
        std::copy_n(storageWriteCheck->replacement.data() + storage.received, outSize, outPacket);
        outPending = true;
    } else if (!outPending && storageMode && storage.stage == StorageProbe::Stage::command) {
        const auto& command = storageCommands[storage.command];
        std::fill_n(outPacket, storageCommandBytes, 0);
        writeLe32(outPacket, cbwSignature);
        writeLe32(outPacket + 4, storage.tag);
        writeLe32(outPacket + 8, command.length);
        if (command.length && !command.output) outPacket[12] = 0x80;
        outPacket[14] = command.cdbSize;
        std::copy_n(command.cdb, command.cdbSize, outPacket + 15);
        if (storage.writingCheck &&
            (storage.command == readSector || storage.command == writeSector || storage.command == readBack)) {
            const uint32_t lba = storageWriteCheck->lba;
            for (unsigned i = 0; i < 4; ++i) outPacket[17 + i] = uint8_t(lba >> (24 - 8 * i));
        }
        outSize = storageCommandBytes;
        outPending = true;
    } else if (!outPending && rndisMode) {
        outPending = rndis->BulkOutPacket(outPacket, outMps, outSize);
    } else if (!outPending && ZaurusNetworkActive()) {
        outSize = unsigned(std::min<size_t>(outMps, zaurusSend.size() - zaurusSent));
        if (outSize) {
            std::copy_n(zaurusSend.begin() + zaurusSent, outSize, outPacket);
            outPending = true;
        }
    } else if (!outPending && !storageMode && link.receive) {
        outSize = unsigned(link.receive(outPacket, outMps));
        outPending = outSize != 0;
    }
    const bool wantIn = storageMode ? storage.stage == StorageProbe::Stage::data ||
                                         storage.stage == StorageProbe::Stage::status :
        mode == Mode::drive ? !outPending && drive->WantIn() :
        rndisMode || ZaurusNetworkActive() || (link.sendSpace && link.sendSpace() >= inMps);
    // A cooperative adapter may hold this request without putting an OUT token on the bus.
    const bool outReady = outPending && (!Addressed() || u.OutReady(outEndpoint,std::min<unsigned>(outSize,outMps)));
    if (outReady && now >= outRequestAt && (preferOut || !wantIn || now < inRequestAt)) {
        preferOut = false;
        inFlightEndpoint = outEndpoint;
        outFlightSize = std::min<unsigned>(outSize, outMps);
        return Begin(Token::bulkOut, unsigned(Addressed() ? transactionBits(outFlightSize) : timeoutBits));
    }
    preferOut = true;
    waitSpace = !wantIn && mode != Mode::drive;
    if (mode == Mode::drive && !wantIn && !outPending) {
        retryAt = std::max(now, drive->NextWake());
        return false;
    }
    if (!wantIn) {
        Nak();  // Service pokes once the host side has room or bytes
        if (outPending && outRequestAt > now) retryAt = std::min(retryAt, outRequestAt);
        return false;
    }
    if (now < inRequestAt) {
        retryAt = outPending && outRequestAt > now ? std::min(inRequestAt, outRequestAt) : inRequestAt;
        return false;
    }
    inFlightEndpoint = uint8_t(0x80 | inEndpoint);
    unsigned size = 0;
    const R r = Addressed() ? u.PeekIn(inFlightEndpoint, &size) : R::Timeout;
    if (r == R::Ack && size > inMps) { FailBulk("oversized bulk IN packet"); return false; }
    inFlightBytes = r == R::Ack ? int(size) : -1;
    return Begin(Token::bulkIn, unsigned(r == R::Ack ? transactionBits(size) : r == R::Timeout ? timeoutBits : nakBits));
}

void UsbBusHost::FinishTransaction() {
    auto u = udc();
    const Token token = inFlight;
    inFlight = Token::none;
    const bool addressed = Addressed();
    auto nak = [&] {
        control.errors = 0;
        ++counters.naks;
        Nak();
        // A NAK retry must not postpone the other direction's next request.
        if (token == Token::bulkIn && outPending && outRequestAt > now)
            retryAt = std::min(retryAt, outRequestAt);
        if (token == Token::bulkOut && link.sendSpace && link.sendSpace() >= inMps && inRequestAt > now)
            retryAt = std::min(retryAt, inRequestAt);
        // Nothing but NAKs on a standard request for a while: the device may have missed
        // the SETUP. Vendor requests (the Palm port list) can take a TX several hundred
        // ms, and a new SETUP would start them over. So would Windows Mobile's first descriptor
        // when it is busy, and the iPAQ 210's driver never answers after that.
        if (!rndis && control.active && control.stage != Stage::setup && !(control.setup[0] & 0x60) &&
            now >= control.setupAt + setupRetryNs) {
            ++counters.setupRetries;
            char text[96];
            std::snprintf(text, sizeof(text), "usb: no answer on EP0 to %02x/%02x %ums after its SETUP, sending it again",
                          control.setup[0], control.setup[1], unsigned((now - control.setupAt) / frameNs));
            Message(text);
            control.stage = Stage::setup;
            control.data.clear();
            control.sent = 0;
        }
    };
    // A device can miss a token while reallocating its FIFOs. Retry the transaction
    // on a later frame, with at most three consecutive transmission errors.
    auto timeout = [&] {
        if (++control.errors >= 3) return ControlDone(Result::timeout);
        retryAt = std::max(now + nakRetryNs, nextSof + bitsNs(sofBits));
    };
    switch (token) {
        case Token::none: return;
        case Token::setup: {
            if (!addressed) return timeout();
            const R r = u.Setup(control.setup);
            if (r == R::Timeout) return timeout();
            if (r != R::Ack) return ControlDone(Result::error);
            control.errors = 0;
            control.setupAt = now;
            const unsigned length = control.setup[6] | control.setup[7] << 8;
            control.stage = (control.setup[0] & 0x80) ? (length ? Stage::dataIn : Stage::statusIn)
                                                      : (length ? Stage::dataOut : Stage::statusIn);
            return;
        }
        case Token::out0: {
            if (!addressed) return timeout();
            const bool status = control.stage == Stage::statusOut;
            const unsigned length = control.setup[6] | control.setup[7] << 8;
            const unsigned n = status ? 0 : std::min<unsigned>(maxPacket0, length - unsigned(control.sent));
            const R r = u.Out(status ? nullptr : control.out.data() + control.sent, n);
            if (r == R::Nak) return nak();
            if (r == R::Stall) return ControlDone(Result::stall);
            if (r == R::Timeout) return timeout();
            if (r != R::Ack) return ControlDone(Result::error);
            control.errors = 0;
            if (status) return ControlDone(Result::ok);
            control.sent += n;
            if (control.sent >= length) control.stage = Stage::statusIn;
            return;
        }
        case Token::in0: {
            if (!addressed) return timeout();
            unsigned size = 0;
            R r = u.PeekIn(0, &size);
            uint8_t data[64];
            if (r == R::Nak) return nak();
            if (r == R::Ack && size > maxPacket0) return ControlDone(Result::error);
            r = u.In(data, &size);  // ACK, or the STALL handshake
            if (r == R::Nak) return nak();
            if (r == R::Stall) return ControlDone(Result::stall);
            if (r == R::Timeout) return timeout();
            if (r != R::Ack) return ControlDone(Result::error);
            control.errors = 0;
            if (size > maxPacket0) return ControlDone(Result::error);
            if (control.stage == Stage::statusIn) return ControlDone(size ? Result::error : Result::ok);
            const unsigned length = control.setup[6] | control.setup[7] << 8;
            control.data.insert(control.data.end(), data, data + size);
            if (control.data.size() > length) return ControlDone(Result::error);
            if (size < maxPacket0 || control.data.size() == length) control.stage = Stage::statusOut;
            return;
        }
        case Token::bulkIn: {
            uint8_t data[64];
            unsigned size = 0;
            if (addressed && u.PeekIn(inFlightEndpoint, &size) == R::Ack) {
                if (size > inMps || size > sizeof(data)) return FailBulk("oversized bulk IN packet");
                // Data queued during a NAK needs a new transaction with time for the data packet.
                if (int(size) > inFlightBytes) {
                    nak();
                    Poke();
                    return;
                }
            }
            const R r = !addressed ? R::Timeout :
                        std::exchange(frondLab::Current().usb.stall, false) ? R::Stall :
                        u.EpIn(inFlightEndpoint, data, &size);
            if (r == R::Ack) {
                bulkTimeouts = 0;
                if (size > inMps) return FailBulk("oversized bulk IN packet");
                counters.bytesIn += size;
                if (rndisMode) {
                    // RNDIS transfers run packet after packet, ending on a short one.
                    rndis->BulkInPacket(data, size);
                    inRequestAt = now;
                    return;
                }
                if (ZaurusNetworkActive()) {
                    ZaurusNetworkIn(data, size);
                    inRequestAt = now + frameNs;
                    return;
                }
                if (mode == Mode::drive) {
                    drive->InPacket(data, size, inMps);
                    inRequestAt = now;
                    return;
                }
                if (mode == Mode::storageProbe) StorageReply(data, size);
                else if (size) link.send(data, size);
                // Host software policy: retire this one-packet request and resubmit later. Windows Mobile's USB serial
                // driver starts the next packet without waiting for the last, so there a request is always ready.
                inRequestAt = bulkInAtOnce || portFunction == "serial" ? now : now + frameNs;
                return;
            }
            if (r == R::Nak) return nak();
            if (r == R::Stall) {
                clearHalt = true;
                haltedEndpoint = inFlightEndpoint;
                if (mode == Mode::drive) {
                    outPending = false;
                    outSize = 0;
                    drive->Stalled();
                }
                return;
            }
            if (++bulkTimeouts >= 100) FailBulk("the bulk IN endpoint stopped answering");
            else retryAt = now + nakRetryNs;
            return;
        }
        case Token::intIn: {
            uint8_t data[64];
            unsigned size = 0;
            // The packet size is the guest's (up to 120 bytes on the S3C2442): check it before copying.
            if (addressed && u.PeekIn(inFlightEndpoint, &size) == R::Ack && (size > intMps || size > sizeof(data)))
                return Restart("oversized interrupt IN packet");
            const R r = addressed ? u.EpIn(inFlightEndpoint, data, &size) : R::Timeout;
            if (r == R::Ack) {
                if (size > intMps) return Restart("oversized interrupt IN packet");
                if (rndisMode) rndis->Notification(data, size, now);
                if (storage.cbi && storage.stage == StorageProbe::Stage::status) {
                    if (size != 2) {
                        Message("usb storage: invalid CBI status");
                        storage.stage = StorageProbe::Stage::idle;
                    } else {
                        // UFI status reports sense codes. INQUIRY and REQUEST SENSE leave them alone.
                        StorageResult(data[0] && storage.command != inquiry && storage.command != senseCommand, 0);
                    }
                }
                return;
            }
            // A NAK here leaves the bulk endpoints free for the rest of the frame.
            if (r == R::Nak) { ++counters.naks; return; }
            if (r == R::Stall) {
                clearHalt = true;
                haltedEndpoint = inFlightEndpoint;
            }
            return;
        }
        case Token::bulkOut: {
            const R r = !addressed ? R::Timeout :
                        std::exchange(frondLab::Current().usb.stall, false) ? R::Stall :
                        u.EpOut(inFlightEndpoint, outPacket, outFlightSize);
            if (r == R::Ack) {
                bulkTimeouts = 0;
                // Give the stock iPAQ USB serial driver time to drain its receive buffer.
                const uint64_t interval = mode == Mode::ipaqSerial ? 8 * frameNs : frameNs;
                outRequestAt = rndisMode || mode == Mode::drive ? now : now + interval;
                if (ZaurusNetworkActive()) {
                    zaurusSent += outFlightSize;
                    if (zaurusSent == zaurusSend.size()) {
                        zaurusSent = 0;
                        zaurusSend.clear();
                    }
                }
                counters.bytesOut += outFlightSize;
                outSize -= outFlightSize;
                std::memmove(outPacket, outPacket + outFlightSize, outSize);
                outPending = outSize != 0;
                if (mode == Mode::storageProbe && !outPending) {
                    if (storage.stage == StorageProbe::Stage::writeData) {
                        storage.received += outFlightSize;
                        if (storage.received == storageSectorSize) storage.stage = StorageProbe::Stage::status;
                    } else {
                        StorageDataStage();
                    }
                }
                return;
            }
            if (r == R::Nak) return nak();
            if (r == R::Stall) {
                clearHalt = true;
                haltedEndpoint = inFlightEndpoint;
                if (mode == Mode::drive) {
                    outPending = false;
                    outSize = 0;
                    drive->Stalled();
                }
                return;
            }
            if (++bulkTimeouts >= 100) FailBulk("the bulk OUT endpoint stopped answering");
            else retryAt = now + nakRetryNs;
            return;
        }
    }
}

void UsbBusHost::Tick(uint64_t nowNs) {
    now = nowNs;
    ++counters.ticks;
    if (poked) {
        poked = false;
        if (retryAt > now) retryAt = std::max(now, nakAt + nakRetryNs);
    }
    if (drive && phase != Phase::running) drive->Service(now);  // a client gets errors while there is no disk
    if (phase == Phase::failed && failedMasked && udc().Listening()) Attach();
    if (phase == Phase::detached || phase == Phase::failed) return;
    auto u = udc();
    if (!u) return;
    // The device has to listen for the reset and EP0 until the reset is sent (see pxa270UdcHostListening).
    const bool present = phase == Phase::waitEnable || phase == Phase::connect ? u.Listening() : u.OnBus();
    const bool reconnected = phase != Phase::waitEnable && u.EnableCount() != enableCount;
    if (!present || reconnected) {
        if (phase != Phase::waitEnable) {
            Message(present ? "usb: the device left the bus and came back" : "usb: the device left the bus; waiting");
            const unsigned pendingSize = outPending && ByteLink(mode) ? outSize : 0;
            Detach();
            outSize = pendingSize;
            outPending = outSize != 0;
            phase = Phase::waitEnable;
        }
        if (!present) return;
    }
    switch (phase) {
        case Phase::waitEnable:
            enableCount = u.EnableCount();
            phase = Phase::connect;
            phaseAt = now + connectNs;
            return;
        case Phase::connect:
            if (now < phaseAt) return;
            // Port reset: the UDC drops its address and configuration at once; the host
            // waits out the reset and recovery before its first SETUP.
            if (!u.Reset()) return;
            address = pendingAddress = 0;
            maxPacket0 = 8;
            phase = Phase::reset;
            phaseAt = now + resetNs;
            sofRunning = true;
            lastSof = now / frameNs * frameNs;
            nextSof = lastSof + frameNs;
            retryAt = 0;
            return;
        default: break;
    }
    if (inFlight != Token::none && now >= busyUntil) FinishTransaction();
    if (!Running()) return;  // a restart from FinishTransaction
    if (sofRunning && now >= nextSof) {
        // Frames slept through still count in UDCFNR, which wraps at 2048.
        const uint64_t frames = (now - lastSof) / frameNs;
        const uint64_t count = frames % 2048 ? frames % 2048 : 2048;
        for (uint64_t i = 0; i < count; ++i) u.Frame();
        counters.frames += frames;
        lastSof = now / frameNs * frameNs;
        nextSof = lastSof + frameNs;
    }
    if (pendingAddress && now >= addressAt) {
        address = pendingAddress;
        pendingAddress = 0;
    }
    if (phase == Phase::reset) {
        if (now < phaseAt) return;
        phase = Phase::enumerate;
        step = 0;
        StartControl(0x80, 6, 0x0100, 0, 8);
        control.deadline = control.startAt + firstAnswerNs;
    }
    if (inFlight != Token::none || now < retryAt) return;
    // A step that only prepares (a new control transfer) may start at once.
    for (unsigned i = 0; i < 2 && inFlight == Token::none && now >= retryAt && Running(); ++i)
        if (StartTransaction()) break;
}
