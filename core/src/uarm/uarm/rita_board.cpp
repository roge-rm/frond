#include "rita_board.h"
#include "MemoryStickCard.h"
#include <type_traits>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <random>
#include <utility>

#include "CPU.h"
#include "audio_queue.h"
#include "HostUartPort.h"
#include "mem.h"
#include "machine_state_archive.h"
#include "nand.h"
#include "p900_image.h"
#include "ROM.h"
#include "RAM.h"
#include "rom_read_hook.h"

namespace {
constexpr uint32_t bluetoothPollClocks = 156'000;
constexpr uint32_t bluetoothRetryClocks = 15'600'000;
constexpr size_t bluetoothReplyCapacity = 4096;
// hci and erihci reserve two controller credits before passing the rest to the Bluetooth stack.
constexpr uint8_t bluetoothCommandCreditReserve = 2;
constexpr unsigned connectorUart = 1;
constexpr unsigned pcConnectorUart = 4;
constexpr unsigned pcConnectorDsrIrq = 36;
constexpr uint32_t pcConnectorDsrPin = 1u << 21;
// Low at start makes the P900 and P910i set their cable to Modem. High keeps PC connect.
constexpr uint32_t pcConnectorSensePin = 1u << 19;
constexpr uint32_t bluetoothPowerPin = 1u << 11;
constexpr uint32_t connectorCtsPin = 1u << 3, connectorDsrPin = 1u << 5;
constexpr unsigned connectorCtsIrq = 55;
constexpr uint32_t connectorCtsPolarity = 1u << (connectorCtsIrq - 32);
constexpr unsigned dataUart = 0; // The phone data port.
constexpr unsigned oseUart = 2;
constexpr uint32_t infraredEnable = 1u << 4;
constexpr uint32_t flashBase = 0x90000000;
constexpr uint32_t docBase = 0xb0000000;
constexpr uint32_t docSelectBytes = 32u << 20;
constexpr unsigned driveNorReadyIrq = 45;
// Medint uses the ready edge for completion. The media latency is provisional.
constexpr uint32_t driveNorOperationClocks = 32'768;
constexpr uint32_t panelData = 0x18200000;
constexpr unsigned lcdDma = 2;
constexpr uint32_t lcdDmaBit = 1u << lcdDma;
constexpr unsigned lcdDmaReg = lcdDma * 8;
constexpr uint32_t dacBase = 0x28000000;
constexpr unsigned dacIrq = 21;
constexpr uint32_t memoryStickFifo = 0x10000328;
constexpr unsigned memoryStickDma = 6, memoryStickDmaReg = memoryStickDma * 8;
constexpr unsigned memoryStickPageBytes = 512;
constexpr unsigned memoryStickSenseIrq = 48;
constexpr uint32_t memoryStickSensePin = 1u << 31;
constexpr uint32_t memoryStickSensePolarity = 1u << (memoryStickSenseIrq - 32);
constexpr unsigned p910MemoryStickIrq = 31;
constexpr uint32_t memoryStickIrqEnable = 0x20;
constexpr unsigned dacChannel(unsigned output) { return 4 - output; }
constexpr uint32_t dacPort(unsigned output) { return dacBase + output * 0x20; }
constexpr uint32_t dacEnable(unsigned output) { return 0x200u << output; }
constexpr uint32_t dacStereoEnable = 0x40;
constexpr uint32_t speakerAmplifierPin = 1u << 7;
constexpr uint32_t pwmTickClocks = 3072; // The PWM driver divides the 13 MHz clock by 256.
constexpr uint32_t audioClockHz = 156'000'000;
constexpr uint32_t hostAudioRate = 44'100;
// WM8731 codes 0x30 through 0x7f, 1 dB per step, rounded to Q16. Code 0x79 is unity.
constexpr uint32_t codecGains[] = {
    15, 16, 18, 21, 23, 26, 29, 33, 37, 41,
    46, 52, 58, 66, 74, 83, 93, 104, 117, 131,
    147, 165, 185, 207, 233, 261, 293, 328, 369, 414,
    464, 521, 584, 655, 735, 825, 926, 1039, 1165, 1308,
    1467, 1646, 1847, 2072, 2325, 2609, 2927, 3285, 3685, 4135,
    4640, 5206, 5841, 6554, 7353, 8250, 9257, 10387, 11654, 13076,
    14672, 16462, 18471, 20724, 23253, 26090, 29274, 32846, 36854, 41350,
    46396, 52057, 58409, 65536, 73533, 82505, 92572, 103868, 116541, 130762,
};
constexpr uint32_t dacUnderrun(unsigned output) { return 4u << output; }
constexpr uint32_t dacStatusMask = 0x0c;
constexpr uint32_t dmaLengthMask = 0x0fff;
constexpr unsigned dirtyBlockBytes = 512;
constexpr unsigned i2cIrq = 17;
constexpr uint32_t i2cDone = 1, i2cNack = 4;
constexpr uint32_t i2cInterrupts = i2cDone | i2cNack;
constexpr uint32_t i2cStart = 0x100, i2cStop = 0x200;
constexpr uint8_t audioCodecWrite = 0x34;
constexpr uint8_t cameraSensorWrite = 0x66;
constexpr uint32_t cameraClock = 1u << 13;
constexpr uint32_t cameraPortBase = 0x58000300;
// One address and two data bytes at a provisional 100 kHz bus clock.
constexpr uint32_t i2cTransferClocks = 27 * (156'000'000 / 100'000);
constexpr uint32_t touchSampleClocks = 156'000;  // Provisional 1 ms ADC sample period.
constexpr uint32_t displayScanClocks = 156'000'000 / 60;

bool registerAccess(uint32_t& reg, uint32_t offset, unsigned size, bool write, void* data,
                    uint32_t readOnly = 0, uint32_t readBits = 0) {
    if ((size != 1 && size != 2 && size != 4) || (offset & 3) + size > 4) return false;
    const unsigned shift = (offset & 3) * 8;
    if (write) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        const uint32_t mask = (0xffffffffu >> (32 - size * 8) << shift) & ~readOnly;
        reg = (reg & ~mask) | ((value << shift) & mask);
    } else {
        const uint32_t value = ((reg & ~readOnly) | readBits) >> shift;
        std::memcpy(data, &value, size);
    }
    return true;
}
}

RitaBoard::RitaBoard(std::vector<uint8_t> bytes, const bool* powerWaiting)
    : nor(std::move(bytes)), hostSleeping(powerWaiting) {
    traceLcd = std::getenv("FROND_P900_TRACE_LCD");
    traceAudio = std::getenv("FROND_P900_TRACE_AUDIO");
    traceUart = std::getenv("FROND_P900_TRACE_UART");
    baseband.setTrace(std::getenv("FROND_P900_TRACE_OSE"));
    traceMemoryStick = std::getenv("FROND_P900_TRACE_STICK");
    for (unsigned i = 0; i < uart.size(); ++i) uart[i].connect(uartTransmit, this, i);
    uart[oseUart].setInputs(0xb0);
}

void RitaBoard::uartTransmit(void* context, unsigned channel, uint8_t value) {
    auto& board = *static_cast<RitaBoard*>(context);
    if (board.traceUart) std::fprintf(stderr, "UART%u TX %02x\n", channel + 1, unsigned(value));
    if (channel == connectorUart && board.bluetoothPowered() && !board.bluetoothClockPaused())
        board.bluetoothTransmit(value);
    if (channel == (board.pcConnector ? pcConnectorUart : connectorUart) && board.connectorTransmit)
        board.connectorTransmit(board.connectorContext, value, board.clocks);
    if (channel == board.infraredUart() && board.infraredHooks.write && board.PowerEnabled())
        board.infraredHooks.write(value, board.infraredHooks.context);
    if (channel == dataUart) board.baseband.dataPort().receive(value, board.clocks);
    if (channel != oseUart) return;
    using Protocol = P900Baseband::Protocol;
    auto protocol = Protocol::p900;
    if (board.driveNor) protocol = Protocol::p800R1c02;
    else if (board.p910Model) protocol = Protocol::p910R5b01;
    if (board.p910Model) board.bluetoothAddress();
    const auto reply = board.baseband.oseByte(value, board.clocks, protocol);
    for (unsigned i = 0; i < reply.size; ++i) board.uart[channel].receive(reply.data[i]);
}

bool RitaBoard::connectBluetooth(const std::string& path, std::string& why) {
    if (bluetoothPath == path && bluetooth.Connected()) return true;
    bluetooth.SetAddress(bluetoothAddress());
    if (!bluetooth.Open(path, why)) return false;
    bluetoothPath = path;
    bluetoothHostLost();
    bluetoothModeChanged();
    return true;
}

void RitaBoard::disconnectBluetooth() {
    bluetoothPath.clear();
    bluetoothModeChanged();
}

void RitaBoard::moveBluetoothFrom(RitaBoard& source) {
    if (!source.bluetoothAttached()) return;
    bluetoothPath = source.bluetoothPath;
    source.disconnectBluetooth();
    bluetooth.SetAddress(bluetoothAddress());
    bluetoothModeChanged(true);
}

bool RitaBoard::bluetoothPowered() const {
    // The connector and controller share UART2. Attaching a cable selects the connector.
    return (!connectorAttached() || pcConnector) && !(portRegs[1] & bluetoothPowerPin);
}

bool RitaBoard::bluetoothClockPaused() const {
    return bluetoothPowered() && !(clockRegs[4] & (1u << (17 + connectorUart)));
}

const std::array<uint8_t, 6>& RitaBoard::bluetoothAddress() {
    if (!hasBluetoothAddress()) {
        std::random_device random;
        for (unsigned i = 0; i < 5; ++i) radioAddress[i] = uint8_t(random());
        radioAddress[5] = 0x02;
        baseband.setBluetoothAddress(radioAddress);
    }
    return radioAddress;
}

void RitaBoard::setBluetoothAddress(const std::array<uint8_t, 6>& address) {
    radioAddress = address;
    baseband.setBluetoothAddress(address);
}

template <typename A> void RitaBoard::archiveBluetooth(A& a, unsigned version) {
    a.DoBuffer(radioAddress.data(), radioAddress.size()).DoVector(bluetoothPacket, BluetoothBackend::maxFrame);
    uint32_t expected = bluetoothExpected;
    a.Do32(expected);
    const size_t size = bluetoothPacket.size();
    bool validPacket = !expected && !size;
    if (size && bluetoothPacket[0] >= 1 && bluetoothPacket[0] <= 3) {
        const bool acl = bluetoothPacket[0] == 2;
        const size_t header = acl ? 5 : 4;
        validPacket = size < header ? !expected
            : expected > size && expected == header + bluetoothPacket[3] +
                (acl ? size_t(bluetoothPacket[4]) << 8 : 0);
    }
    a.Require(validPacket &&
        (radioAddress[5] == 0x02 || radioAddress == std::array<uint8_t, 6>{}), "Rita Bluetooth state");
    if constexpr (A::loading) {
        bluetoothExpected = expected;
        baseband.setBluetoothAddress(radioAddress);
        if (!a.complete()) {
            std::vector<uint8_t> replies;
            a.DoVector(replies, bluetoothReplyCapacity);
            bluetoothReplies.assign(replies.begin(), replies.end());
        }
        if (!a.complete()) baseband.archivePhoneMode(a);
    } else {
        std::vector<uint8_t> replies(bluetoothReplies.begin(), bluetoothReplies.end());
        a.DoVector(replies, bluetoothReplyCapacity);
        baseband.archivePhoneMode(a);
    }
    if (version == 2) {
        std::vector<uint8_t> frame;
        if constexpr (!A::loading) frame.assign(bluetoothHostFrame.begin(), bluetoothHostFrame.end());
        a.DoVector(frame, BluetoothBackend::maxFrame).DoBool(bluetoothHostActive).DoBool(bluetoothFaultPending);
        if constexpr (A::loading) bluetoothHostFrame.assign(frame.begin(), frame.end());
    }
}
template void RitaBoard::archiveBluetooth(StateReader&, unsigned);
template void RitaBoard::archiveBluetooth(StateWriter&, unsigned);

void RitaBoard::bluetoothHostLost() {
    if (bluetoothHostActive) bluetoothFaultPending = true;
    bluetoothHostActive = false;
}

void RitaBoard::bluetoothModeChanged(bool powerSwitch) {
    auto& port = uart[connectorUart];
    const bool powered = bluetoothPowered();
    if (!bluetoothAttached() || (powerSwitch && !powered)) {
        bluetooth.Close();
        if (powered) bluetoothHostLost();
    }
    if (powerSwitch && powered && bluetoothAttached() && !bluetooth.Connected() &&
        bluetoothPacket.empty() && !bluetoothFaultPending) {
        std::string error;
        bluetooth.Open(bluetoothPath, error);
    }
    const bool linked = powered && bluetooth.Connected();
    nextBluetoothPoll = powered && bluetoothAttached() && !bluetoothClockPaused()
                         ? clocks + (linked ? bluetoothPollClocks : bluetoothRetryClocks) : 0;
    if (!powered) {
        bluetoothPacket.clear();
        bluetoothExpected = 0;
        bluetoothReplies.clear();
        bluetoothHostFrame.clear();
        bluetoothHostActive = bluetoothFaultPending = false;
    }
    if (connectorAttached() && !pcConnector) return;
    port.setInputs(powered ? hostUartCts : 0);
    if (!powered)
        port.discardExternalInput();
    if (powered && !bluetoothClockPaused()) fillBluetoothInput(false);
    intc.set(5 + connectorUart, port.irq());
    scheduleUarts();
}

void RitaBoard::bluetoothTransmit(uint8_t value) {
    if (bluetoothPacket.empty() && (value < 1 || value > 3)) return;
    bluetoothPacket.push_back(value);
    if (bluetoothPacket[0] == 2) {
        if (bluetoothPacket.size() == 5)
            bluetoothExpected = 5u + bluetoothPacket[3] + (size_t(bluetoothPacket[4]) << 8);
    } else if (bluetoothPacket.size() == 4) {
        bluetoothExpected = 4u + bluetoothPacket[3];
    }
    if (bluetoothExpected && bluetoothPacket.size() == bluetoothExpected) {
        if (!bluetoothFaultPending &&
            (bluetoothPacket[0] != 1 || !completeBluetoothCommand()) && bluetooth.Connected()) {
            bluetoothHostActive = true;
            if (!bluetooth.Write(bluetoothPacket.data(), bluetoothPacket.size()))
                bluetoothHostLost();
        }
        bluetoothPacket.clear();
        bluetoothExpected = 0;
        if (bluetoothFaultPending) fillBluetoothInput(false);
    }
}

bool RitaBoard::completeBluetoothCommand() {
    const unsigned opcode = bluetoothPacket[1] | (unsigned(bluetoothPacket[2]) << 8);
    // The older ROK version response has a status byte and 101 text bytes.
    std::array<uint8_t, 102> parameters{};
    unsigned size = 1;
    if (!p910Model && ((opcode & 0xff00) == 0xfd00 || opcode == 0xfc22)) {
        parameters[0] = 1;
    } else switch (opcode) {
        case 0xfc07:
        case 0xfc09:
            if (p910Model) {
                if (bluetooth.Connected()) return false;
                parameters[0] = 1;
            } else if (bluetoothPacket[3] != 1) {
                parameters[0] = 0x12;
            }
            // R1C02 and R5A09 wait for both baud commands before changing the divisor.
            break;
        case 0xfd0c: // Set UART baud.
        case 0xfc22: // Controller configuration writes.
        case 0xfd03:
        case 0xfd06:
        case 0xfd13:
            break;
        case 0xfd14: // Patch upload. The driver checks for the final record marker.
            if (bluetoothPacket[3]) {
                parameters[1] = bluetoothPacket[4];
                size = 2;
            } else {
                parameters[0] = 0x12; // Invalid HCI Command Parameters
            }
            break;
        case 0xfd04: // The stock memory probe distinguishes two controller revisions.
            parameters = {0, 0, 0x20, 0x11, 0x01};
            size = 5;
            break;
        case 0xfc0f:
            if (p910Model) {
                // erihci reads the major after '.' and the revision index after 'sp'.
                parameters = {0, '2', 'L', 'L', 'P', '.', '2', 's', 'p', '5'};
                size = 11;
            } else if (bluetoothPacket[3]) {
                parameters[0] = 0x12;
            } else {
                // R1C02 reads Comment. R5A09 reads the CXC number and revision.
                constexpr std::string_view p800Version = "\r\n Comment: Ericsson ROK";
                constexpr std::string_view p900Version =
                    "\r\n Generated: 2003-09-12 14:37\r\n Comment: CXC 125 29 R5D";
                const auto version = driveNor ? p800Version : p900Version;
                std::copy(version.begin(), version.end(), parameters.begin() + 1);
                size = parameters.size();
            }
            break;
        case 0x1009: {
            const auto& address = bluetoothAddress();
            std::copy(address.begin(), address.end(), parameters.begin() + 1);
            size = 7;
            break;
        }
        case 0xfc01: // The baseband supplies the board's fixed address.
            parameters[0] = 0x0c; // Command Disallowed
            break;
        case 0x0c37: // Write Link Supervision Timeout. The link keeps the host's own timeout.
            if (!bluetooth.Connected()) {
                parameters[0] = 1;
            } else if (bluetoothPacket[3] != 4) {
                parameters[0] = 0x12;
            } else {
                parameters = {0, bluetoothPacket[4], bluetoothPacket[5]};
                size = 3;
            }
            break;
        default:
            if (bluetooth.Connected()) return false;
            switch (opcode) {
                case 0x0c01: // Set Event Mask
                case 0x0c03: // Reset
                case 0x0c1a: // Write Scan Enable
                case 0x0c05: // Set Event Filter
                case 0x0c16: // Write Connection Accept Timeout
                case 0x0c18: // Write Page Timeout
                case 0x0c24: // Write Class of Device
                case 0x0c26: // Write Voice Setting
                case 0x0c31: // Set Controller To Host Flow Control
                case 0x0c33: // Host Buffer Size
                    break;
                case 0x1003: // Read Local Supported Features. No optional link features offline.
                    size = 9;
                    break;
                case 0x1005: // Read Buffer Size. Four 1021-byte ACL packets and no SCO.
                    parameters = {0, 0xfd, 0x03, 0, 4, 0, 0, 0};
                    size = 8;
                    break;
                default:
                    parameters[0] = 1; // Unknown HCI Command
                    break;
            }
    }
    fillBluetoothInput(false);
    if (!bluetoothFaultPending && bluetoothReplies.size() + size + 6 <= bluetoothReplyCapacity) {
        const uint8_t credits = bluetooth.Connected() ? bluetooth.CommandCredits() : 1 + bluetoothCommandCreditReserve;
        const std::array<uint8_t, 6> header{4, 0x0e, uint8_t(size + 3), credits,
                                           bluetoothPacket[1], bluetoothPacket[2]};
        bluetoothReplies.insert(bluetoothReplies.end(), header.begin(), header.end());
        bluetoothReplies.insert(bluetoothReplies.end(), parameters.begin(), parameters.begin() + size);
        fillBluetoothInput(false);
    } else {
        // Report an overrun at the next H4 boundary so the guest can reset the controller.
        bluetoothFaultPending = true;
        bluetooth.Close();
        bluetoothHostLost();
    }
    return true;
}

// The P800 and P900 stack sends (buffers - 1) / links data packets at a time and never sends any with one
// buffer. The virtual radio reports one but takes packets at once, so report enough for seven links.
void RitaBoard::raiseBluetoothBuffers() {
    constexpr uint8_t buffers = 8;
    const auto& frame = bluetoothHostFrame;
    if (frame.size() == 14 && frame[0] == 4 && frame[1] == 0x0e && frame[4] == 0x05 && frame[5] == 0x10 &&
        !frame[6] && !frame[11] && frame[10] < buffers)
        bluetoothHostFrame[10] = buffers;
}

void RitaBoard::fillBluetoothInput(bool fromHost) {
    auto& port = uart[connectorUart];
    if (port.internalLoopback()) return;
    while (port.receiveSpace()) {
        if (!bluetoothHostFrame.empty()) {
            port.receive(bluetoothHostFrame.front());
            bluetoothHostFrame.pop_front();
        } else if (!bluetoothReplies.empty()) {
            port.receive(bluetoothReplies.front());
            bluetoothReplies.pop_front();
        } else if (bluetoothFaultPending) {
            // The guest can abandon its write as soon as it sees the error.
            if (!bluetoothPacket.empty()) break;
            constexpr uint8_t hardwareError[]{4, 0x10, 1, 1};
            bluetoothReplies.assign(std::begin(hardwareError), std::end(hardwareError));
            bluetoothFaultPending = false;
        } else {
            if (!fromHost || !bluetooth.Pending()) break;
            // Once delivery starts, keep the whole frame on the board side of the socket.
            do {
                bluetoothHostFrame.push_back(uint8_t(bluetooth.Read()));
            } while (bluetooth.FrameInProgress());
            if (!p910Model) raiseBluetoothBuffers();
        }
    }
}

void RitaBoard::pollBluetooth() {
    // Leave room for one partial frame and the backend's bounded read batch.
    constexpr size_t reserve = BluetoothBackend::maxFrame + 4 * 4096;
    auto& port = uart[connectorUart];
    if (!bluetooth.Connected()) {
        bluetoothModeChanged(true);
        return;
    }
    bluetooth.Poll(!port.internalLoopback() && bluetooth.Pending() <= BluetoothBackend::capacity - reserve);
    if (!bluetooth.Connected()) {
        nextBluetoothPoll = clocks + bluetoothRetryClocks;
        bluetoothHostLost();
        fillBluetoothInput(false);
    } else {
        fillBluetoothInput(true);
        nextBluetoothPoll = clocks + bluetoothPollClocks;
    }
    scheduleUarts();
}

void RitaBoard::setConnector(ConnectorTransmit transmit, void* context, uint8_t inputs, bool pcConnect) {
    const bool routeChanged = bool(connectorTransmit) != bool(transmit);
    const bool dock = transmit ? pcConnect : pcConnector;
    const unsigned channel = dock ? pcConnectorUart : connectorUart;
    if (routeChanged) uart[channel].discardExternalInput();
    if (connectorTransmit && !transmit && !dock) {
        portRegs[0] |= connectorCtsPin | connectorDsrPin;
    }
    const uint8_t nextInputs = transmit ? inputs : 0;
    const bool ctsChanged = (connectorInputs ^ nextInputs) & hostUartCts;
    connectorTransmit = transmit;
    connectorContext = context;
    connectorInputs = nextInputs;
    pcConnector = transmit && pcConnect;
    if (routeChanged && !dock) bluetoothModeChanged(true);
    if (transmit || dock) {
        uart[channel].setInputs(connectorInputs);
        if (dock && !transmit && routeChanged) uart[channel].signalBreak();
        intc.set(5 + channel, uart[channel].irq());
    }
    if (dock && routeChanged) intc.set(pcConnectorDsrIrq, transmit != nullptr);
    if (!dock && ctsChanged)
        intc.set(connectorCtsIrq, bool(connectorInputs & hostUartCts) !=
                                     bool(intc.read(0x10c) & connectorCtsPolarity));
    scheduleUarts();
}

bool RitaBoard::connectorReceive(uint8_t value) {
    if (!connectorTransmit || !uart[pcConnector ? pcConnectorUart : connectorUart].receive(value)) return false;
    scheduleUarts();
    return true;
}

size_t RitaBoard::connectorReceiveSpace() const {
    return connectorAttached() ? uart[pcConnector ? pcConnectorUart : connectorUart].receiveSpace() : 0;
}

bool RitaBoard::pcConnectorBreakPending() const { return uart[pcConnectorUart].breakPending(); }

uint64_t RitaBoard::Time() {
    const uint64_t tick = uart[infraredUart()].currentClock();
    return tick / 156 * 1000 + tick % 156 * 1000 / 156;
}

bool RitaBoard::SetHooks(const SerialHostHooks* hooks) {
    if (hooks && (infraredAttached() || !hooks->read || !hooks->write || !hooks->pending))
        return false;
    if (!hooks && infraredAttached()) {
        uart[infraredUart()].discardExternalInput();
        scheduleUarts();
    }
    infraredHooks = hooks ? *hooks : SerialHostHooks{};
    return true;
}

bool RitaBoard::PowerEnabled() {
    return (clockRegs[4] & infraredClock()) && (portRegs[1] & infraredEnable);
}

bool RitaBoard::ReceiveEnabled() {
    return PowerEnabled() && !uart[infraredUart()].internalLoopback();
}

HostUartMode RitaBoard::Mode() {
    const auto& port = uart[infraredUart()];
    const bool optical = ReceiveEnabled();
    return {port.baud(), port.format(), optical, optical};
}

void RitaBoard::fillInfraredInput() {
    auto& port = uart[infraredUart()];
    if (!infraredHooks.read || !ReceiveEnabled()) return;
    // Queue a bounded batch so the UART can pace arrivals between frontend polls.
    unsigned budget = 64;
    while (budget-- && port.receiveSpace() && infraredHooks.pending(infraredHooks.context)) {
        const auto value = infraredHooks.read(infraredHooks.context);
        if (value > UINT8_MAX) break;
        port.receive(uint8_t(value));
    }
}

void RitaBoard::Kick() {
    fillInfraredInput();
    scheduleUarts();
}

void RitaBoard::infraredModeChanged() {
    if (!infraredAttached()) return;
    if (!ReceiveEnabled()) uart[infraredUart()].discardExternalInput();
    if (infraredHooks.modeChanged) infraredHooks.modeChanged(infraredHooks.context);
}

void RitaBoard::infraredReplaced() const {
    if (infraredHooks.replaced) infraredHooks.replaced(infraredHooks.context);
}

void RitaBoard::scheduleUarts() {
    uint32_t until = UINT32_MAX;
    for (unsigned i = 0; i < uart.size(); ++i) {
        if (i == connectorUart && bluetoothClockPaused()) continue;
        until = std::min(until, uart[i].clocksToEvent());
    }
    nextUartEvent = until == UINT32_MAX ? UINT64_MAX : clocks + until;
}

uint32_t RitaBoard::clocksToEvent() const {
    uint32_t clocksUntil = baseband.clocksToEvent(clocks);
    if (nextDriveNor) clocksUntil = std::min<uint64_t>(clocksUntil, nextDriveNor - clocks);
    if (nextUartEvent != UINT64_MAX)
        clocksUntil = std::min(clocksUntil, uint32_t(nextUartEvent - clocks));
    if (nextBluetoothPoll) clocksUntil = std::min(clocksUntil, uint32_t(nextBluetoothPoll - clocks));
    if (nextI2c) clocksUntil = std::min(clocksUntil, uint32_t(nextI2c - clocks));
    if (nextTouch) clocksUntil = std::min(clocksUntil, uint32_t(nextTouch - clocks));
    if (jogNext) clocksUntil = std::min(clocksUntil, uint32_t(jogNext - clocks));
    if (nextDisplayScan) clocksUntil = std::min(clocksUntil, uint32_t(nextDisplayScan - clocks));
    if (nextDisplay) clocksUntil = std::min(clocksUntil, uint32_t(nextDisplay - clocks));
    if (nextDac) clocksUntil = std::min(clocksUntil, uint32_t(nextDac - clocks));
    if (nextVoice) clocksUntil = std::min(clocksUntil, nextVoice > clocks ? uint32_t(nextVoice - clocks) : 1u);
    if (nextMemoryStickDma) clocksUntil = std::min(clocksUntil, uint32_t(nextMemoryStickDma - clocks));
    return clocksUntil;
}

RitaBoard::~RitaBoard() {
    detachMemoryStick();
    doc.reset();
    if (docNand) nandDestroy(docNand);
    memoryBufferRelease(&docPage);
    romRelease(flash);
}

bool RitaBoard::mountNorDrive(std::vector<uint8_t> image) {
    if (nor.size() != p900Image::p800CoreNorBytes || driveNor ||
        image.size() != p900Image::p800DriveNorBytes || doc || flash) return false;
    driveNor = std::make_unique<P900Flash>(std::move(image), P900Flash::Geometry::uniformDrive);
    return true;
}

bool RitaBoard::mountDoc(std::vector<uint8_t> image) {
    if (driveNor || nor.size() != p900Image::norBytes) return false;
    const auto geometry = image.size() == H4350Doc::clieRawBytes
                              ? H4350Doc::Geometry::p910 : H4350Doc::Geometry::h4350;
    if (doc || (image.size() != H4350Doc::rawBytes && image.size() != H4350Doc::clieRawBytes) ||
        !memoryBufferAllocate(&docPage, MEMORY_BUFFER_GRANULARITY)) return false;
    docNand = H4350Doc::InitNand(nullptr, image.size(), &docPage, {[](void*, uint32_t) {}, nullptr}, geometry);
    if (!docNand || !nandReplaceData(docNand, std::move(image))) {
        if (docNand) nandDestroy(docNand);
        docNand = nullptr;
        memoryBufferRelease(&docPage);
        return false;
    }
    // This controller completes raw NAND operations in its register callbacks.
    nandPeriodic(docNand);
    doc = std::make_unique<H4350Doc::Controller>(docNand, geometry);
    return true;
}

std::vector<uint8_t> RitaBoard::docImage() const {
    if (!docNand) return {};
    const auto data = nandGetData(docNand);
    const auto* bytes = static_cast<const uint8_t*>(data.data);
    return bytes ? std::vector<uint8_t>(bytes, bytes + data.size) : std::vector<uint8_t>{};
}

template <typename A> void RitaBoard::archive(A& a, uint64_t machineClock) {
    a.Do64(clocks).Require(clocks == machineClock, "Rita clock");
    intc.archive(a);
    timer.archive(a);
    nor.archive(a);
    auto words = [&](auto& values) { a.DoBuffer32(std::data(values), std::size(values)); };
    auto bytes = [&](auto& values) { a.DoBuffer(std::data(values), std::size(values)); };
    words(clockRegs);
    words(clockScratch);
    words(touchRegs);
    a.Do64(nextTouch).Do32(touchResult).Do32(keypadResult).Do8(heldScan).DoEnum(flip, 3)
        .DoBool(jogPhase).DoBool(jogPressed).Do64(jogNext);
    words(keypadRegs);
    words(i2cRegs);
    a.Do64(nextI2c).Do8(i2cBytes).Do8(i2cAddress).Do32(i2cResult);
    words(dramRegs);
    words(staticRegs);
    words(uartPower);
    for (auto& port : uart) port.archive(a, clocks);
    baseband.archive(a, clocks);
    a.Do64(nextDisplay).Do64(nextDisplayScan);
    bytes(frame);
    bytes(dirtySnapshot);
    a.Do32(displaySource).Do32(displayOffset).Do32(displayTransferBytes).Do8(panelCommand);
    bytes(panelValues);
    words(displayTiming);
    words(displayFifo);
    words(extRegs);
    words(portRegs);
    a.Do32(memoryStickConfig).Do32(memoryStickStatus);
    words(panelRegs);
    words(panelControl);
    words(dmaRegs);
    words(dmaGlobal);
    a.Do32(dmaControl);
    words(dacControl);
    a.Do32(audioRoute);
    auto deadline = [&](uint64_t when) {
        return !when || (when > clocks && when - clocks <= UINT32_MAX);
    };
    a.Require(deadline(nextTouch) && deadline(jogNext) && deadline(nextI2c) && deadline(nextDisplay) &&
                  deadline(nextDisplayScan) && clocks <= UINT64_MAX - UINT32_MAX, "Rita deadline");
    a.Require(!nextDisplay || (displaySource >= 0xd0000000 && displayOffset <= displayBytes &&
                 displayTransferBytes <= displayBytes - displayOffset &&
                 frameRam && ramResolveAddress(frameRam, displaySource, displayTransferBytes)), "Rita display transfer");
    if (driveNor) {
        driveNor->archive(a);
        a.Do64(nextDriveNor).Do32(p800DisplayPower)
            .Require(deadline(nextDriveNor) && driveNor->busy() == bool(nextDriveNor),
                     "Rita NOR ready deadline");
    }
    bool hasDoc = doc != nullptr;
    a.FixedBool(hasDoc);
    if (doc) {
        doc->State(a);
        a.Require(doc->StateValid(), "DiskOnChip controller");
        const auto data = nandGetData(docNand);
        a.DoBuffer(data.data, data.size);
    }
}

template void RitaBoard::archive(StateWriter&, uint64_t);
template void RitaBoard::archive(StateReader&, uint64_t);

template <typename A> void RitaBoard::archiveEmptyStick(A& a) {
    a.Do32(memoryStickControl).Do16(memoryStickCommand).Do16(memoryStickOffset)
        .DoBool(memoryStickDone).DoBool(memoryStickError);
    a.Require(memoryStickOffset <= (memoryStickCommand & 0x3ff), "Rita Memory Stick cursor");
}
template void RitaBoard::archiveEmptyStick(StateWriter&);
template void RitaBoard::archiveEmptyStick(StateReader&);


namespace {
template <typename A, typename S> void archiveStickCard(A& a, S& state) {
    a.DoBuffer(state.reg.data(), state.reg.size()).DoBuffer(state.page.data(), state.page.size())
        .Do32(state.readStart).Do32(state.readSize).Do32(state.writeStart).Do32(state.writeSize)
        .Do32(state.operation);
    if constexpr (std::is_same_v<S, MemoryStickCard::State>) a.Do32(state.bufferFlags);
    else a.Do32(state.address).Do32(state.remaining).Do32(state.open).Do32(state.loaded);
}
}

template <typename A> void RitaBoard::archiveStickTransfer(A& a) {
    archiveEmptyStick(a);
    a.DoBool(stickInserted).DoBuffer(memoryStickBuffer.data(), memoryStickBuffer.size())
        .Do64(nextMemoryStickDma).Do32(memoryStickDmaAddress);
    if (nextMemoryStickDma) {
        const bool read = memoryStickCommand == 0x2200;
        a.Require(stickInserted && (read || memoryStickCommand == 0xd200) &&
                      nextMemoryStickDma > clocks && nextMemoryStickDma - clocks <= (read ? 256 : 128) &&
                      !(memoryStickDmaAddress & (read ? 1 : 3)) && frameRam &&
                      ramResolveAddress(frameRam, memoryStickDmaAddress, memoryStickPageBytes),
                  "Rita Memory Stick DMA");
    }
}

void RitaBoard::archiveStick(StateWriter& a, bool external) {
    archiveStickTransfer(a);
    uint8_t kind = memoryStickPro ? 3 : external ? 2 : 1;
    a.Do8(kind);
    if (memoryStickPro) {
        auto sectors = memoryStickPro->Sectors();
        a.Do32(sectors).DoBool(memoryStickPro->writeProtected);
        archiveStickCard(a, memoryStickPro->state);
    } else {
        auto megabytes = uint32_t(memoryStick->media.Shape().megabytes);
        bool protect = memoryStick->media.WriteProtected();
        a.Do32(megabytes).DoBool(protect);
        archiveStickCard(a, memoryStick->state);
        if (!external) {
            std::vector<uint8_t> image;
            memoryStick->media.CopyImage(image);
            a.DoVector(image, MemoryStickMedia::maxImageBytes);
        }
    }
}

bool RitaBoard::archiveStick(StateReader& a, RitaBoard* source, bool swap) {
    archiveStickTransfer(a);
    uint8_t kind = 0;
    uint32_t size = 0;
    bool protect = false;
    a.Do8(kind).Do32(size).DoBool(protect);
    if (kind == 3) {
        MemoryStickProCard::State state;
        archiveStickCard(a, state);
        auto* card = source ? source->memoryStickPro.get() : nullptr;
        if (!a.complete() || !p910Model ||
            (!swap && (!card || card->Sectors() != size ||
                       !MemoryStickProCard::Valid(state, size, card->AttributeSectors())))) return false;
        if (!swap) {
            card->state = state;
            card->writeProtected = protect;
        }
    } else if (kind == 1 || kind == 2) {
        MemoryStickCard::State state;
        archiveStickCard(a, state);
        const auto* geometry = frondMsGeometry::byMegabytes(size);
        if (!geometry || (!swap && !MemoryStickCard::Valid(state, *geometry))) return false;
        if (kind == 1) {
            std::vector<uint8_t> image;
            a.DoVector(image, geometry->PhysicalBytes());
            if (!a.complete() || image.size() != geometry->PhysicalBytes()) return false;
            if (!swap) {
                memoryStick = std::make_unique<MemoryStickCard>();
                if (memoryStick->media.Attach(std::move(image), protect) != MemoryStickMedia::Result::ok)
                    return false;
                memoryStick->state = state;
                return true;
            }
        } else if (!swap) {
            auto* card = source ? source->memoryStick.get() : nullptr;
            if (!a.complete() || !card || card->media.Shape().megabytes != size) return false;
            card->state = state;
            card->media.SetWriteProtected(protect);
        }
    } else return false;
    if (!a.complete()) return false;
    if (source) moveMemoryStickFrom(*source);
    if (swap) {
        stickInserted = false;
        nextMemoryStickDma = 0;
    }
    return true;
}

void RitaBoard::restoreDisconnectedLinks(bool cable, bool radio, unsigned bluetoothVersion, bool pcCable,
                                          bool pcBreak) {
    if (cable) {
        uart[connectorUart].discardExternalInput();
        uart[connectorUart].setInputs(0);
        intc.set(5 + connectorUart, uart[connectorUart].irq());
        portRegs[0] |= connectorCtsPin | connectorDsrPin;
    }
    if (pcCable || pcBreak) {
        auto& port = uart[pcConnectorUart];
        if (pcCable) {
            port.discardExternalInput();
            port.setInputs(0);
            intc.set(pcConnectorDsrIrq, false);
        }
        port.signalBreak();
        intc.set(5 + pcConnectorUart, port.irq());
    }
    if (radio && bluetoothVersion < 2) {
        // Legacy sessions lack the remaining bytes of a host frame already on the UART.
        const unsigned channel = bluetoothVersion ? connectorUart : 0;
        uart[channel].discardExternalInput();
        uart[channel].setInputs(0);
        intc.set(5 + channel, uart[channel].irq());
        bluetoothReplies.clear();
    }
    if (cable || radio || !bluetoothVersion) {
        bluetoothHostLost();
        bluetoothModeChanged();
    }
    const auto& port = uart[connectorUart];
    if (!bluetoothVersion && !p910Model && !cable && bluetoothPowered() && !bluetoothClockPaused() &&
        port.idleInMode(115200, 3, 0x41, 0x0f, 0)) {
        // The older drivers leave UART2 in this mode while waiting for the dropped Reset.
        constexpr uint8_t resetComplete[]{4, 0x0e, 4, 1 + bluetoothCommandCreditReserve, 3, 0x0c, 0};
        bluetoothReplies.assign(std::begin(resetComplete), std::end(resetComplete));
        fillBluetoothInput(false);
    }
    scheduleUarts();
}

template <typename A> void RitaBoard::archiveAudio(A& a, uint64_t machineClock, unsigned version) {
    a.Do64(nextDac).Do32(dacResamplePhase);
    for (auto& output : dacOutput) {
        a.Do8(output.head).Do8(output.count).DoBool(output.played);
        for (auto& sample : output.fifo) a.Do16(sample);
        a.Require(output.head < dacFifoSamples && output.count <= dacFifoSamples, "Rita DAC FIFO");
    }
    if (version >= 2) {
        a.Do8(codecAddress);
        for (auto& volume : codecVolume) {
            a.Do8(volume);
            a.Require(volume <= 0x7f, "Rita codec volume");
        }
    } else if constexpr (A::loading) {
        // Version 1 stored the I²C controller state, without the codec's write-only volume.
        codecAddress = 0;
        codecVolume.fill(0x79);
    }
    if (version >= 3) {
        a.Do64(pwmStart).Do16(pwmPeriod).Do8(pwmDuty);
        a.Require(pwmPeriod ? (pwmStart <= machineClock && pwmDuty && pwmDuty < pwmPeriod && nextDac)
                            : (!pwmStart && !pwmDuty), "Rita PWM state");
    } else if constexpr (A::loading) {
        pwmStart = pwmPeriod = pwmDuty = 0;
    }
    if (version >= 4) {
        a.Do16(codecSampling).Do32(dacClockPhase);
        a.Require(codecSampling <= 0x1ff, "Rita codec sampling control");
    } else if constexpr (A::loading) {
        codecSampling = 0;
        dacClockPhase = 0;
        a.Require(dacResamplePhase < 32'000, "Rita legacy audio phase");
        if (a.ok()) dacResamplePhase = dacResamplePhase * audioRate() / 32'000;
    }
    const uint32_t rate = audioRate();
    a.Require(nextDac ? (rate && nextDac > machineClock &&
                             nextDac - machineClock <= (audioClockHz + rate - 1) / rate &&
                             dacResamplePhase < rate && dacClockPhase < rate)
                      : (!dacResamplePhase && !dacClockPhase), "Rita audio clock");
    if constexpr (A::loading) {
        if (!a.ok()) return;
        for (unsigned output = 0; output < codecVolume.size(); ++output) updateCodecGain(output);
        // Older sessions could save armed audio DMA without a deadline.
        if (!nextDac) {
            for (unsigned output = 0; output < dacOutput.size(); ++output)
                if ((dacControl[0] & dacStereoEnable) && audioDmaReady(output)) {
                    scheduleDac();
                    break;
                }
        }
    }
}
template void RitaBoard::archiveAudio(StateWriter&, uint64_t, unsigned);
template void RitaBoard::archiveAudio(StateReader&, uint64_t, unsigned);

template <typename A> void RitaBoard::archiveCamera(A& a) {
    a.DoBuffer32(cameraPort.data(), cameraPort.size())
        .DoBuffer(cameraSensor.data(), cameraSensor.size())
        .Do32(cameraControl).Do8(cameraI2cRegister);
}
template void RitaBoard::archiveCamera(StateWriter&);
template void RitaBoard::archiveCamera(StateReader&);

bool RitaBoard::map(ArmMem* mem, uint32_t dramBytes) {
    if (dramBytes != 16u << 20 && dramBytes != 32u << 20) return false;
    const uint32_t dramEnd = 0xd0000000 + dramBytes;
    // The P910 board configuration has 32 MiB SDRAM.
    p910Model = dramBytes == (32u << 20);
    // Euart1 drains 32 bytes on the receive trigger at FCR 0x41.
    uart[connectorUart].setRxLevel1(32);
    // The P900 and P910i drain 16 bytes on the trigger at FCR 0x01, the P800 48 at 0x81.
    uart[dataUart].setRxLevel0(16);
    uart[dataUart].setRxLevel2(48);
    uart[pcConnectorUart].setRxLevel1(32);
    uart[infraredUart()].setRxLevel1(32);
    // UART6 uses divisor 48 at 9600 baud and divisor 4 at 115200 baud.
    uart[infraredUart()].setBaudBase(460800);
    uart[infraredUart()].restartRxTimeoutOnDivisorChange();
    bluetooth.SetCommandCreditReserve(bluetoothCommandCreditReserve);
    bluetoothModeChanged();
    if (nor.size() != (driveNor ? p900Image::p800CoreNorBytes : p900Image::norBytes)) return false;
    const auto norBytes = static_cast<uint32_t>(nor.size());
    flash = romInit(mem, flashBase, nor.data(), norBytes);
    if (!flash) return false;
    romSetReadHook(flash, flashBase, flashBase + norBytes, readNor, this);
    romSetWriteHook(flash, writeNor, this);
    // Keep all holes observable. The callback stops the probe on the first unknown access.
    return memRegionAdd(mem, 0, 0x68000000, access, this) &&
           memRegionAdd(mem, 0x68010000, flashBase - 0x68010000, access, this) &&
           memRegionAdd(mem, flashBase + norBytes, 0xd0000000 - flashBase - norBytes, access, this) &&
           memRegionAdd(mem, dramEnd, UINT32_MAX - dramEnd, access, this);
}

void RitaBoard::advance(uint64_t now) {
    clocks = now;
    if (nextDriveNor && now >= nextDriveNor) {
        nextDriveNor = 0;
        driveNor->setBusy(false);
        intc.set(driveNorReadyIrq, true);
    }
    if (nextI2c && now >= nextI2c) {
        nextI2c = 0;
        i2cRegs[1] |= i2cResult;
        intc.set(i2cIrq, (i2cRegs[1] & i2cRegs[2] & i2cInterrupts) != 0);
    }
    if (nextDisplay && now >= nextDisplay) finishDisplayTransfer();
    if (nextMemoryStickDma && now >= nextMemoryStickDma) finishMemoryStickDma();
    while (nextDac && now >= nextDac) playDacSample();
    if (nextDisplayScan && now >= nextDisplayScan) {
        nextDisplayScan += displayScanClocks;
        bool dirty = false;
        for (unsigned index = 8; index < displayFifo.size(); ++index) {
            sampleDirty(index);
            dirty |= displayFifo[index] != 0;
        }
        if (!nextDisplay && dirty) intc.set(11, true);
    }
    if (nextTouch && now >= nextTouch) {
        nextTouch = 0;
        intc.set(23, true);
    }
    if (jogNext && now >= jogNext) {
        jogNext = 0;
        jogPhase = !jogPhase;
        intc.set(42, true);
    }
    timer.advance(now, intc);
    if (now >= nextUartEvent || uartIrqsCleared) {
        for (unsigned i = 0; i < uart.size(); ++i) {
            if (i == connectorUart && bluetoothClockPaused()) uart[i].pauseClock(now);
            else uart[i].advance(now);
            intc.set(5 + i, uart[i].irq());
        }
        uartIrqsCleared = false;
        fillInfraredInput();
        if ((!bluetoothReplies.empty() || !bluetoothHostFrame.empty() || bluetoothFaultPending) &&
            bluetoothPowered() && !bluetoothClockPaused())
            fillBluetoothInput(false);
        scheduleUarts();
    } else {
        // No UART edge is due. Keep register accesses at the board's current clock.
        for (unsigned i = 0; i < uart.size(); ++i) {
            if (i == connectorUart && bluetoothClockPaused()) uart[i].pauseClock(now);
            else uart[i].stampClock(now);
        }
    }
    if (nextBluetoothPoll && now >= nextBluetoothPoll) pollBluetooth();
    const auto reply = baseband.advance(now);
    if (reply.size) {
        for (unsigned i = 0; i < reply.size; ++i) uart[oseUart].receive(reply.data[i]);
        scheduleUarts();
    }
    auto& data = baseband.dataPort();
    if (data.active() && now >= data.nextPoll()) {
        const auto bytes = data.advance(now, uart[dataUart].receiveSpace());
        for (const uint8_t value : bytes) {
            if (traceUart) std::fprintf(stderr, "UART%u RX %02x\n", dataUart + 1, unsigned(value));
            uart[dataUart].receive(value);
        }
        if (!bytes.empty()) scheduleUarts();
    }
    if (nextVoice || voiceActive()) pollVoice(now);
}

bool RitaBoard::access(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
    auto& board = *static_cast<RitaBoard*>(context);
    if (auto* run = board.activeRun) {
        run->stopAfter = true;
        if (const uint32_t passed = run->stretch) {
            // UART times count from here in both engines. No event is due inside a run.
            run->accBefore -= passed;
            run->stretch = 0;
            board.advance(board.clocks + passed);
        }
    }
    if (board.mmio(pa, size, write, data)) return true;
    if (!board.firstFault.size) board.firstFault = {pa, size, write};
    return false;
}

void RitaBoard::readNor(void* context, uint32_t pa, uint_fast8_t size, uint8_t* data) {
    auto& board = *static_cast<RitaBoard*>(context);
    if (board.nor.access(pa - flashBase, size, false, data)) return;
    if (board.activeRun) board.activeRun->stopAfter = true;
    std::memset(data, 0xff, size);
    if (!board.firstFault.size) board.firstFault = {pa, size, false};
}

bool RitaBoard::writeNor(void* context, uint32_t pa, uint_fast8_t size, const void* data) {
    uint16_t value = 0;
    if (size == sizeof(value)) std::memcpy(&value, data, sizeof(value));
    return access(context, pa, size, true, &value);
}

bool RitaBoard::mmio(uint32_t pa, unsigned size, bool write, void* data) {
    if (traceAudio && write && size <= 4 &&
        (pa == 0x50000030 || (pa >= 0x50000100 && pa < 0x5000010c) ||
         pa == 0x50000604 || (pa >= 0x58000800 && pa <= 0x58000900) ||
         (pa >= dacBase + 0x40 && pa < dacBase + 0x48))) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        std::fprintf(stderr, "Rita audio %llu W%u %08x %08x\n",
                     static_cast<unsigned long long>(accessClock()), size, pa, value);
    }
    if (traceLcd &&
        ((pa >= 0x580005fc && pa < 0x58000760 && (write || pa < 0x58000720)) || (pa > 0x70000000 && pa < 0x70000200) ||
         (write && pa >= 0x50000200 && pa < 0x50000314) ||
         pa == 0x18000000 || pa == 0x18200000 || pa == 0x20000000 || (pa >= 0x28000040 && pa < 0x28000048))) {
        uint32_t value = 0;
        if (write && size <= 4) std::memcpy(&value, data, size);
        std::fprintf(stderr, "LCD %llu %c%u %08x %08x\n", (unsigned long long)accessClock(),
                     write ? 'W' : 'R', size, pa, value);
    }
    if (pa >= docBase && pa - docBase < docSelectBytes) {
        if (doc) return H4350Doc::Controller::Access(doc.get(), pa - docBase, size, write, data);
        if (driveNor) {
            P900Flash::Event event;
            if (!driveNor->access(pa - docBase, size, write, data, &event)) return false;
            if (event == P900Flash::Event::finishedWrite) {
                driveNor->setBusy(true);
                intc.set(driveNorReadyIrq, false);
                nextDriveNor = accessClock() + driveNorOperationClocks;
            } else if (event == P900Flash::Event::clearedStatus) {
                if (nextDriveNor) driveNor->setBusy(true);
                intc.set(driveNorReadyIrq, false);
            }
            return true;
        }
    }
    if (pa < nor.size()) return nor.access(pa, size, write, data);
    if (pa >= flashBase && pa - flashBase < nor.size())
        return nor.access(pa - flashBase, size, write, data);
    if (pa >= 0x50000000 && pa < 0x50001000) {
        const uint32_t offset = pa - 0x50000000;
        if (offset < clockRegs.size() * 4) {
            auto& reg = clockRegs[offset / 4];
            const uint32_t old = reg;
            if (!registerAccess(reg, offset, size, write, data, offset < 4 ? 4 : 0, offset < 4 ? 4 : 0))
                return false;
            if (write && offset / 4 == 12 && old != reg) restartDac();
            if (write && offset / 4 == 4 && ((old ^ reg) & infraredClock())) {
                infraredModeChanged();
                scheduleUarts();
            }
            if (write && offset / 4 == 4 && ((old ^ reg) & (1u << (17 + connectorUart))))
                bluetoothModeChanged();
            return true;
        }
        if (offset >= 0x700 && offset < 0x714)
            return registerAccess(clockScratch[(offset - 0x700) / 4], offset, size, write, data,
                                  offset >= 0x710 ? 0x400 : 0,
                                  offset >= 0x710 && (timer.read(8, clocks) & 1) ? 0x400 : 0);
        if (offset >= 0x800 && offset < 0x834)
            return inputAccess(touchRegs, offset - 0x800, size, write, data, touchResult, 23);
        if (offset >= 0x900 && offset < 0x934)
            return inputAccess(keypadRegs, offset - 0x900, size, write, data, keypadResult, 26);
        if (offset >= 0x100 && offset < 0x10c) {
            const bool uart2Connector = connectorAttached() && !pcConnector;
            const uint32_t inputMask = memoryStickSensePin | (1u << 18) | 5u |
                                       connectorCtsPin | (uart2Connector ? connectorDsrPin : 0) |
                                       (pcConnector ? pcConnectorDsrPin | pcConnectorSensePin : 0);
            uint32_t inputs = ((flip == Flip::closed) ? (1u << 18) : 0) |
                                    (jogPressed ? 0 : 4u) | uint32_t(jogPhase);
            // Low with a card in the slot.
            if (!stickInserted) inputs |= memoryStickSensePin;
            // Euart1 reads the connector's CTS and DSR as active-low GPIO inputs.
            if (uart2Connector && !(connectorInputs & hostUartCts)) inputs |= connectorCtsPin;
            if (uart2Connector && !(connectorInputs & hostUartDsr)) inputs |= connectorDsrPin;
            if (!uart2Connector && !bluetoothPowered()) inputs |= connectorCtsPin;
            if (pcConnector && (connectorInputs & hostUartDsr)) inputs |= pcConnectorDsrPin;
            if (pcConnector) inputs |= pcConnectorSensePin;
            auto& reg = portRegs[(offset - 0x100) / 4];
            const uint32_t old = reg;
            if (!registerAccess(reg, offset, size, write, data,
                                offset < 0x104 ? inputMask : 0, offset < 0x104 ? inputs : 0))
                return false;
            if (write && offset / 4 == 0x104 / 4 && ((old ^ reg) & bluetoothPowerPin))
                bluetoothModeChanged(true);
            if (write && offset / 4 == 0x104 / 4 && ((old ^ reg) & infraredEnable)) {
                if (traceUart) std::fprintf(stderr, "UART6 optical power %s\n", reg & infraredEnable ? "on" : "off");
                infraredModeChanged();
                scheduleUarts();
            }
            return true;
        }
        // The P800 video driver writes its display power latch as a halfword.
        if (driveNor && offset == 0x600 && size == 2)
            return registerAccess(p800DisplayPower, pa, size, write, data);
        if (offset == 0x604 && write && size == 4) {
            uint32_t value;
            std::memcpy(&value, data, sizeof(value));
            const auto period = uint16_t(value >> 8);
            const auto duty = uint8_t(value);
            pwmPeriod = (value >> 31) && duty && duty < period ? period : 0;
            pwmDuty = pwmPeriod ? duty : 0;
            pwmStart = pwmPeriod ? accessClock() : 0;
            scheduleDac();
            return true;
        }
        if ((size == 1 || size == 2 || size == 4) && (offset & 3) + size <= 4) {
            const uint32_t aligned = offset & ~3u;
            const unsigned shift = (offset & 3) * 8;
            const uint32_t mask = (0xffffffffu >> (32 - size * 8)) << shift;
            uint32_t value = 0;
            if (write) {
                std::memcpy(&value, data, size);
                value <<= shift;
            }
            if ((aligned >= 0x200 && aligned <= 0x214) ||
                (aligned >= 0x300 && aligned <= 0x314)) {
                const unsigned index = aligned - 0x200;
                if (write) {
                    const uint32_t previous = intc.read(index);
                    const uint32_t next = value | (previous & ~mask);
                    intc.write(index, next);
                    if (index == 4 && (next & 0x7e0)) uartIrqsCleared = true;
                    // Exyin switches the flip input to the opposite level after each transition.
                    if (index == 0x10c) {
                        intc.set(43, (flip == Flip::closed) == bool(next & (1u << (43 - 32))));
                        // Euart1 switches the CTS interrupt to the opposite level.
                        if ((connectorAttached() && !pcConnector) || ((previous ^ next) & connectorCtsPolarity))
                            intc.set(connectorCtsIrq, bool(connectorInputs & hostUartCts) !=
                                                         bool(next & connectorCtsPolarity) &&
                                                         connectorAttached() && !pcConnector);
                        if (stickInserted) updateMemoryStickSense();
                        // For an empty slot, only a physical removal can raise the interrupt.
                        else if (!(next & memoryStickSensePolarity)) intc.set(memoryStickSenseIrq, false);
                    }
                    // The stock FIFO handler masks the interrupt to consume its notification.
                    if (index == 0 && ((previous & ~next) & (1u << 11))) intc.set(11, false);
                    if (index == 0x100 && pcConnector && ((previous & ~next) & (1u << 4)))
                        intc.set(pcConnectorDsrIrq, false);
                } else value = intc.read(index);
            } else if ((aligned >= 0x400 && aligned <= 0x420) ||
                       (aligned == 0x500 || aligned == 0x504 || aligned == 0x514 ||
                        aligned == 0x518 || aligned == 0x53c)) {
                const unsigned index = aligned - 0x400;
                if (write) timer.write(index, value, mask, intc);
                else value = timer.read(index, clocks);
            } else {
                return false;
            }
            if (!write) {
                value >>= shift;
                std::memcpy(data, &value, size);
            }
            return true;
        }
        return false;
    }
    if (pa >= dacBase && pa < dacBase + 0x48)
        return dacAccess(pa - dacBase, size, write, data);
    if (pa >= 0x70000000 && pa < 0x70000200)
        return displayDmaAccess(pa - 0x70000000, size, write, data);
    if (pa >= 0x78000000 && pa < 0x78000034)
        return registerAccess(dramRegs[(pa - 0x78000000) / 4], pa, size, write, data);
    if (pa >= 0x80000000 && pa < 0x80000020)
        return registerAccess(staticRegs[(pa - 0x80000000) / 4], pa, size, write, data);
    if (pa >= 0x58000900 && pa < 0x58000904)
        return registerAccess(audioRoute, pa, size, write, data);
    if (pa >= 0x58000800 && pa < 0x58000814)
        return i2cAccess(pa - 0x58000800, size, write, data);
    if (pa >= 0x58000000 && pa < 0x580000c0) {
        const uint32_t offset = pa - 0x58000000;
        if (size != 1 || (offset & 3)) return false;
        const unsigned index = offset >> 5;
        const unsigned reg = (offset >> 2) & 7;
        auto& byte = *static_cast<uint8_t*>(data);
        if (write) {
            if (traceUart && reg) std::fprintf(stderr, "UART%u W%u %02x\n", index + 1, reg, unsigned(byte));
            auto& port = uart[index];
            if (index == infraredUart() && infraredAttached() && reg == 4 &&
                (byte & 0x10) && !port.internalLoopback())
                port.discardExternalInput();
            if (index == connectorUart && bluetoothAttached() && reg == 4 &&
                (byte & 0x10) && !port.internalLoopback()) {
                port.discardExternalInput();
                while (bluetooth.FrameInProgress()) bluetooth.Read();
                bluetoothHostFrame.clear();
                bluetoothReplies.clear();
                bluetoothPacket.clear();
                bluetoothExpected = 0;
            }
            port.write(reg, byte);
            if (index == infraredUart() && reg <= 4) infraredModeChanged();
        } else {
            byte = uart[index].read(reg);
            if (traceUart && index == infraredUart() && reg == 5 && (byte & 2))
                std::fprintf(stderr, "UART6 RX overrun\n");
        }
        intc.set(5 + index, uart[index].irq());
        scheduleUarts();
        return true;
    }
    if (pa >= 0x580000cc && pa < 0x580000d4)
        return registerAccess(uartPower[(pa - 0x580000cc) / 4], pa, size, write, data);
    if (pa >= cameraPortBase && pa - cameraPortBase < cameraPort.size() * 4)
        return registerAccess(cameraPort[(pa - cameraPortBase) / 4], pa, size, write, data);
    if (pa >= 0x5800047c && pa < 0x58000480)
        return registerAccess(cameraControl, pa, size, write, data);
    if (pa >= 0x580005fc && pa < 0x58000620)
        return registerAccess(displayTiming[(pa - 0x580005fc) / 4], pa, size, write, data);
    if (pa >= 0x58000700 && pa < 0x58000760)
        return displayAccess(pa - 0x58000700, size, write, data);
    if (pa >= 0x10000300 && pa < 0x1000032c)
        return memoryStickAccess(pa - 0x10000300, size, write, data);
    if (pa >= 0x10000100 && pa < 0x10000184)
        return registerAccess(extRegs[(pa - 0x10000000) / 4], pa, size, write, data);
    if (pa >= 0x180000e0 && pa < 0x18000100)
        return registerAccess(panelRegs[(pa - 0x180000e0) / 4], pa, size, write, data);
    if (pa == 0x18000000 && size == 1 && write) {
        panelCommand = *static_cast<uint8_t*>(data);
        return true;
    }
    if (pa == panelData && size == 1) {
        auto& byte = *static_cast<uint8_t*>(data);
        // The high bits of the bootstrap's status read identify the panel.
        if (!write) byte = panelCommand == 0x28 ? 0 : panelValues[panelCommand];
        else {
            panelValues[panelCommand] = byte;
            if (panelCommand == 0) {
                // The stock driver enables pixels with bit 6 of panel register 0.
                if ((byte & 0x40) && !nextDisplayScan) nextDisplayScan = accessClock() + displayScanClocks;
                else if (!(byte & 0x40)) nextDisplayScan = 0;
            }
        }
        return true;
    }
    if (pa == 0x20000000 && write) return size <= 4;
    if (pa >= 0x30000000 && pa < 0x3000000c)
        return registerAccess(panelControl[(pa - 0x30000000) / 4], pa, size, write, data);
    return false;
}


bool RitaBoard::i2cAccess(uint32_t offset, unsigned size, bool write, void* data) {
    const unsigned index = offset / 4;
    auto& reg = i2cRegs[index];
    if (!write || index >= 3) return registerAccess(reg, offset, size, write, data);
    uint32_t value = 0;
    if (!registerAccess(value, offset, size, true, data)) return false;
    if (index == 0) {
        if ((offset & 3) || size < 2 || nextI2c) return true;
        if (value & i2cStart) {
            i2cBytes = 1;
            i2cAddress = uint8_t(value);
        } else if (i2cBytes && i2cBytes < 4) {
            if (i2cBytes == 1) {
                if (i2cAddress == cameraSensorWrite) cameraI2cRegister = uint8_t(value);
                if (i2cAddress == audioCodecWrite) codecAddress = uint8_t(value);
            }
            ++i2cBytes;
        }
        if (value & i2cStop) {
            i2cResult = i2cNack;
            if (i2cBytes == 3 && i2cAddress == audioCodecWrite) {
                writeCodec(codecAddress, uint8_t(value));
                i2cResult = i2cDone;
            }
            if (i2cBytes == 3 && i2cAddress == cameraSensorWrite && (clockRegs[4] & cameraClock) &&
                cameraI2cRegister < cameraSensor.size()) {
                cameraSensor[cameraI2cRegister] = uint8_t(value);
                i2cResult = i2cDone;
            }
            i2cBytes = 0;
            nextI2c = accessClock() + i2cTransferClocks;
        }
        return true;
    }
    // Status is write-one-to-clear. Control bits 0 and 2 enable the corresponding IRQ.
    if (index == 1) reg &= ~value;
    else registerAccess(reg, offset, size, true, data);
    intc.set(i2cIrq, (i2cRegs[1] & i2cRegs[2] & i2cInterrupts) != 0);
    return true;
}

bool RitaBoard::attachMemoryStick(std::vector<uint8_t> image, bool writeProtected) {
    auto card = std::make_unique<MemoryStickCard>();
    if (card->media.Attach(std::move(image), writeProtected) != MemoryStickMedia::Result::ok) return false;
    return attachMemoryStick(std::move(card), true);
}

bool RitaBoard::attachMemoryStick(std::unique_ptr<MemoryStickCard>&& card, bool inserted) {
    detachMemoryStick();
    card->Reset();
    memoryStick = std::move(card);
    if (inserted) setMemoryStickInserted(true);
    return true;
}

bool RitaBoard::attachMemoryStickPro(MsProStore&& store, bool inserted, bool protect) {
    if (!p910Model) return false;
    detachMemoryStick();
    memoryStickPro = std::make_unique<MemoryStickProCard>();
    memoryStickPro->Attach(std::move(store), protect);
    if (inserted) setMemoryStickInserted(true);
    return true;
}

void RitaBoard::resetMemoryStickTransfer() {
    memoryStickCommand = memoryStickOffset = 0;
    memoryStickDone = memoryStickError = false;
    nextMemoryStickDma = 0;
    if (p910Model) intc.set(p910MemoryStickIrq, false);
}

bool RitaBoard::setMemoryStickInserted(bool inserted) {
    if (!memoryStickAttached() || stickInserted == inserted) return false;
    stickInserted = inserted;
    resetMemoryStickTransfer();
    if (memoryStick) memoryStick->Reset();
    if (memoryStickPro) memoryStickPro->Reset();
    if (inserted) portRegs[0] &= ~memoryStickSensePin;
    else portRegs[0] |= memoryStickSensePin;
    if (clocks) updateMemoryStickSense();
    return true;
}

void RitaBoard::detachMemoryStick() {
    if (stickInserted) setMemoryStickInserted(false);
    memoryStick.reset();
    if (memoryStickPro) {
        if (memoryStickPro->store.release) memoryStickPro->store.release();
        memoryStickPro.reset();
    }
}

void RitaBoard::moveMemoryStickFrom(RitaBoard& source) {
    memoryStick = std::move(source.memoryStick);
    memoryStickPro = std::move(source.memoryStickPro);
    source.stickInserted = false;
    source.nextMemoryStickDma = 0;
}

void RitaBoard::finishMemoryStickSwap() {
    stickInserted = false;
    portRegs[0] |= memoryStickSensePin;
    resetMemoryStickTransfer();
    updateMemoryStickSense();
}

void RitaBoard::updateMemoryStickSense() {
    // The stock driver arms the PIC for the opposite level of GPIO bit 31.
    intc.set(memoryStickSenseIrq, stickInserted != bool(intc.read(0x10c) & memoryStickSensePolarity));
}

bool RitaBoard::readStick(uint8_t tpc, unsigned count) {
    return memoryStickPro ? memoryStickPro->TpcRead(tpc, memoryStickBuffer.data(), count)
                          : memoryStick->TpcRead(tpc, memoryStickBuffer.data(), count);
}

bool RitaBoard::writeStick(uint8_t tpc, unsigned count) {
    return memoryStickPro ? memoryStickPro->TpcWrite(tpc, memoryStickBuffer.data(), count)
                          : memoryStick->TpcWrite(tpc, memoryStickBuffer.data(), count);
}

void RitaBoard::finishStickRead(uint8_t tpc) {
    if (memoryStickPro) memoryStickPro->FinishRead(tpc);
    else memoryStick->FinishRead(tpc);
}

bool RitaBoard::exportMemoryStick(std::vector<uint8_t>& image, bool& writeProtected) const {
    if (!memoryStick || memoryStick->media.CopyImage(image) != MemoryStickMedia::Result::ok) return false;
    writeProtected = memoryStick->media.WriteProtected();
    return true;
}

bool RitaBoard::memoryStickAccess(uint32_t offset, unsigned size, bool write, void* data) {
    if (traceMemoryStick && write && size <= 4) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        std::fprintf(stderr, "MS %llu W +%02x/%u %08x\n",
                     static_cast<unsigned long long>(accessClock()), offset, size, value);
    }
    const unsigned length = memoryStickCommand & 0x3ff;
    const uint8_t tpc = memoryStickCommand >> 12;
    const bool fromCard = (tpc & 8) == 0;
    // The P910 polls this bit before each host-to-card write as well as reads.
    const bool fifoReady = stickInserted && (fromCard || p910Model) && !memoryStickError &&
                           memoryStickOffset < length;
    if (offset >= 4 && offset < 8) {
        const uint32_t readOnly = stickInserted ? 0x4180 : 0x80;
        if (!registerAccess(memoryStickConfig, offset, size, write, data, readOnly, fifoReady ? 0x4000 : 0))
            return false;
        uint32_t value = 0;
        if (write && offset == 4) std::memcpy(&value, data, size);
        if (stickInserted && write && !memoryStickDmaEnabled())
            nextMemoryStickDma = 0;
        if (p910Model && write && (!(memoryStickConfig & memoryStickIrqEnable) || (value & 0x80)))
            intc.set(p910MemoryStickIrq, false);
        if (value & 0x80) {
            memoryStickCommand = memoryStickOffset = 0;
            memoryStickDone = memoryStickError = false;
            nextMemoryStickDma = 0;
        }
        return true;
    }
    if (offset >= 0x0c && offset < 0x10) {
        if (!stickInserted && !memoryStickDone)
            return registerAccess(memoryStickStatus, offset, size, write, data, 0x400);
        constexpr uint32_t statusMask = 0xc700;
        uint32_t status = (stickInserted ? 0x400 : 0) | (memoryStickDone ? 0x8000 : 0) |
                          (stickInserted && (memoryStickPro ? memoryStickPro->Interrupt() : memoryStick->Interrupt()) ? 0x4000 : 0);
        if (memoryStickError) status |= fromCard ? 0x200 : 0x100;
        if (!registerAccess(memoryStickStatus, offset, size, write, data, statusMask, status))
            return false;
        // MEDMS reads the completion byte to acknowledge the controller interrupt.
        const unsigned byte = offset & 3;
        if (p910Model && !write && byte <= 1 && byte + size > 1)
            intc.set(p910MemoryStickIrq, false);
        return true;
    }
    if (offset >= 0x10 && offset < 0x14)
        return registerAccess(memoryStickControl, offset, size, write, data);
    if (offset == 0 && size == 2) {
        if (!write) {
            std::memcpy(data, &memoryStickCommand, size);
            return true;
        }
        std::memcpy(&memoryStickCommand, data, size);
        memoryStickOffset = 0;
        const unsigned count = memoryStickCommand & 0x3ff;
        const uint8_t command = memoryStickCommand >> 12;
        memoryStickDone = false;
        if (p910Model) intc.set(p910MemoryStickIrq, false);
        memoryStickError = !stickInserted || !count || ((command & 8) == 0 &&
            !readStick(command, count));
        memoryStickDone = memoryStickError;
        nextMemoryStickDma = 0;
        startMemoryStickDma();
        return true;
    }
    if ((offset != 8 && offset != 0x28) || (size != 1 && size != 2)) return false;
    if (!stickInserted) {
        if (!write) std::memset(data, 0xff, size);
        return true;
    }
    uint16_t value = 0;
    if (write) std::memcpy(&value, data, size);
    if (write == fromCard || memoryStickOffset >= length || memoryStickError) {
        memoryStickDone = memoryStickError = true;
    } else {
        const unsigned bytes = std::min(size, length - memoryStickOffset);
        for (unsigned i = 0; i < bytes; ++i) {
            auto& byte = memoryStickBuffer[memoryStickOffset++];
            if (write) byte = value >> (8 * i);
            else value |= uint16_t(byte) << (8 * i);
        }
        if (memoryStickOffset == length) {
            if (write) memoryStickError = !writeStick(tpc, length);
            else finishStickRead(tpc);
            finishMemoryStickTransfer();
            if (traceMemoryStick)
                std::fprintf(stderr, "MS TPC %x size %u int %02x ok %u\n", unsigned(tpc), length,
                             unsigned((memoryStickPro ? memoryStickPro->Interrupt() : memoryStick->Interrupt())), unsigned(!memoryStickError));
        }
    }
    if (!write) std::memcpy(data, &value, size);
    return true;
}

bool RitaBoard::dacAccess(uint32_t offset, unsigned size, bool write, void* data) {
    if (offset == 0 || offset == 0x20) {
        if (!write || (size != 2 && size != 4)) return false;
        auto& output = dacOutput[offset / 0x20];
        uint32_t pcm = 0;
        std::memcpy(&pcm, data, size);
        for (unsigned sample = 0; sample < size / 2 && output.count < dacFifoSamples; ++sample) {
            output.fifo[(output.head + output.count++) % dacFifoSamples] = uint16_t(pcm >> (16 * sample));
        }
        scheduleDac();
        return true;
    }
    if (offset >= 0x40 && offset < 0x44) {
        if (!registerAccess(dacControl[0], offset, size, write, data)) return false;
        if (write) scheduleDac();
        return true;
    }
    if (offset < 0x44 || offset >= 0x48) return false;
    if (!write) {
        if (traceAudio)
            std::fprintf(stderr, "Rita audio %llu DAC status %08x pc=%08x\n",
                         static_cast<unsigned long long>(accessClock()), dacControl[1], activeRun ? activeRun->pc : 0);
        return registerAccess(dacControl[1], offset, size, false, data);
    }
    uint32_t clear = 0;
    if (!registerAccess(clear, offset, size, true, data)) return false;
    dacControl[1] &= ~(clear & dacStatusMask);
    intc.set(dacIrq, dacControl[1] & dacStatusMask);
    return true;
}

bool RitaBoard::dacEnabled(unsigned output) const {
    return dacControl[0] & (dacStereoEnable | dacEnable(output));
}

void RitaBoard::writeCodec(uint8_t address, uint8_t value) {
    const unsigned reg = address >> 1;
    if (reg == 0x0f && !value && !(address & 1)) {
        codecVolume.fill(0x79);
        codecGain.fill(65536);
        const uint32_t oldRate = audioRate();
        codecSampling = 0;
        if (audioRate() != oldRate) restartDac();
    } else if (reg == 2 || reg == 3) {
        // WM8731 output volume registers address left first. Bit 8 updates both channels.
        const unsigned output = 3 - reg;
        codecVolume[output] = value & 0x7f;
        updateCodecGain(output);
        if (address & 1) {
            codecVolume[1 - output] = codecVolume[output];
            codecGain[1 - output] = codecGain[output];
        }
    } else if (reg == 8) {
        const uint32_t oldRate = audioRate();
        codecSampling = uint16_t(address & 1) << 8 | value;
        if (audioRate() != oldRate) restartDac();
    }
}

void RitaBoard::updateCodecGain(unsigned output) {
    const uint8_t volume = codecVolume[output];
    codecGain[output] = volume < 0x30 ? 0 : codecGains[volume - 0x30];
}

bool RitaBoard::audioDmaReady(unsigned output) const {
    const uint32_t* regs = &dmaRegs[dacChannel(output) * 8];
    const uint32_t words = regs[3] & dmaLengthMask;
    return frameRam && dacRate() && dacEnabled(output) &&
           (dmaControl & 1) && (regs[4] & 1) && words &&
           (regs[3] & 0x1c0000) == 0x80000 && regs[1] == dacPort(output) &&
           (regs[0] & 3) == 0 && ramResolveAddress(frameRam, regs[0], words * 4);
}

void RitaBoard::fillDacFifo(unsigned output) {
    auto& fifo = dacOutput[output];
    const unsigned freeWords = (dacFifoSamples - fifo.count) / 2;
    if (!freeWords || !audioDmaReady(output)) return;
    uint32_t* regs = &dmaRegs[dacChannel(output) * 8];
    const unsigned words = std::min(freeWords, regs[3] & dmaLengthMask);
    const auto* bytes = static_cast<const uint8_t*>(ramResolveAddress(frameRam, regs[0], words * 4));
    for (unsigned word = 0; word < words; ++word) {
        uint32_t pcm;
        std::memcpy(&pcm, bytes + word * sizeof(pcm), sizeof(pcm));
        fifo.fifo[(fifo.head + fifo.count++) % dacFifoSamples] = uint16_t(pcm);
        fifo.fifo[(fifo.head + fifo.count++) % dacFifoSamples] = uint16_t(pcm >> 16);
    }
    regs[0] += words * 4;
    regs[3] -= words;
    // DMA completes when the last word reaches the FIFO, while queued samples still play.
    if (!(regs[3] & dmaLengthMask)) {
        if (traceAudio)
            std::fprintf(stderr, "Rita audio %llu DMA %u complete, %u samples queued\n",
                         static_cast<unsigned long long>(nextDac), dacChannel(output), unsigned(fifo.count));
        // The controller clears a channel's enable bit at the end of its transfer.
        regs[4] &= ~1u;
        dmaGlobal[1] |= 1u << dacChannel(output);
        intc.set(0, true);
    }
}

uint32_t RitaBoard::dacRate() const {
    // Esdrv selects the rate in codec register 8. The SoC divider distinguishes 16 and 32 kHz.
    if (clockRegs[12] == 0x1000d) return 32'000;
    if (clockRegs[12] != 0x1001a) return 0;
    switch (codecSampling) {
        case 0:      return 16'000; // Sessions without saved codec sampling control.
        case 0x19:   return 16'000;
        case 0x1d:   return 48'000;
        case 0x3f:   return 44'100;
        case 0x41:   return 12'000;
        case 0x59:   return 8'000;
        case 0x5d:   return 24'000;
        case 0x63:   return 11'025;
        case 0x7f:   return 22'050;
        default: return 0;
    }
}

uint32_t RitaBoard::audioRate() const {
    const uint32_t rate = dacRate();
    return rate ? rate : pwmPeriod ? 32'000 : 0;
}

uint32_t RitaBoard::dacSampleClocks(uint32_t rate) {
    const uint32_t phase = audioClockHz + dacClockPhase;
    dacClockPhase = phase % rate;
    return phase / rate;
}

void RitaBoard::restartDac() {
    nextDac = 0;
    dacClockPhase = dacResamplePhase = 0;
    scheduleDac();
}

void RitaBoard::scheduleDac() {
    const uint32_t rate = audioRate();
    bool pending = pwmPeriod != 0;
    for (unsigned output = 0; output < dacOutput.size(); ++output) {
        auto& fifo = dacOutput[output];
        const bool enabled = dacEnabled(output);
        if (!enabled) fifo.played = false;
        if (enabled)
            pending |= fifo.count || fifo.played || audioDmaReady(output);
    }
    if (!pending || !rate) {
        nextDac = 0;
        dacClockPhase = dacResamplePhase = 0;
    } else if (!nextDac) {
        nextDac = accessClock() + dacSampleClocks(rate);
    }
}

void RitaBoard::setMicrophone(const AudioInputSource* source) {
    if (microphone && microphone->disarm) microphone->disarm(microphone->context);
    microphone = source;
    if (microphone && microphoneFenced && microphone->fence) microphone->fence(microphone->context, true);
}

void RitaBoard::setMicrophoneFenced(bool fenced) {
    if (microphoneFenced == fenced) return;
    microphoneFenced = fenced;
    if (microphone && microphone->fence) microphone->fence(microphone->context, fenced);
}

AudioInputDemand RitaBoard::microphoneDemand() const {
    return {voiceActive(), microphoneFenced, AudioInputRoute::internalMic, frondRadio::PhoneLine::voiceRate, 1};
}

static uint32_t addVoice(uint32_t stereo, int voice) {
    const auto add = [voice](uint32_t sample) {
        return uint32_t(uint16_t(std::clamp(int16_t(uint16_t(sample)) + voice, -32768, 32767)));
    };
    return add(stereo) | add(stereo >> 16) << 16;
}

void RitaBoard::pollVoice(uint64_t now) {
    if (!voiceActive()) {
        nextVoice = 0;
        voiceSample = 0;
        voicePhase = 0;
        return;
    }
    if (now < nextVoice) return;
    auto& line = baseband.phoneLine();
    nextVoice = now + audioClockHz / line.voiceRate;
    line.SendVoice(microphone && microphone->pull && !microphoneFenced
        ? microphone->pull(microphone->context, AudioInputRoute::internalMic, line.voiceRate, 1) : 0);
    voiceSample = line.ReceiveVoice();
    // The phone's own sound carries the voice while it plays.
    if (nextDac) return;
    voicePhase += hostAudioRate;
    for (; voicePhase >= line.voiceRate; voicePhase -= line.voiceRate)
        if (audioQueue) audioQueuePush(audioQueue, addVoice(0, voiceSample));
}

void RitaBoard::playDacSample() {
    const uint32_t dac = dacRate();
    const uint32_t rate = dac ? dac : 32'000;
    uint32_t stereo = 0;
    const bool pulse = pwmPeriod && nextDac >= pwmStart;
    bool played = pulse;
    int pwm = 0;
    if (pulse) {
        const auto phase = ((nextDac - pwmStart) / pwmTickClocks) % pwmPeriod;
        // Remove the DC offset. The PWM output level is provisional.
        pwm = (int(phase < pwmDuty) * 4096) - 4096 * pwmDuty / pwmPeriod;
    }
    for (unsigned output = 0; output < dacOutput.size(); ++output) {
        auto& fifo = dacOutput[output];
        int sample = pwm;
        if (dac && dacEnabled(output)) {
            fillDacFifo(output);
            if (fifo.count) {
                if (portRegs[1] & speakerAmplifierPin)
                    sample += int64_t(int16_t(fifo.fifo[fifo.head])) * codecGain[output] / 65536;
                fifo.played = played = true;
                fifo.head = (fifo.head + 1) % dacFifoSamples;
                --fifo.count;
            } else if (fifo.played) {
                dacControl[1] |= dacUnderrun(output);
                intc.set(dacIrq, true);
                if (traceAudio)
                    std::fprintf(stderr, "Rita audio %llu DAC lane %u underrun, PIC enable=%08x pending=%08x\n",
                                 static_cast<unsigned long long>(nextDac), output, intc.read(0), intc.read(8));
                fifo.played = false;
            }
        }
        // DAC +0x00 is right and +0x20 is left. The host packs left first.
        stereo |= uint32_t(uint16_t(std::clamp(sample, -32768, 32767))) << (16 * (1 - output));
    }
    if (played) {
        // The host queue takes 44,100-Hz stereo frames. Hold each guest sample for its frame.
        dacResamplePhase += hostAudioRate;
        while (dacResamplePhase >= rate) {
            if (audioQueue) audioQueuePush(audioQueue, voiceSample ? addVoice(stereo, voiceSample) : stereo);
            dacResamplePhase -= rate;
        }
    }
    nextDac += dacSampleClocks(rate);
    scheduleDac();
}

bool RitaBoard::displayDmaAccess(uint32_t offset, unsigned size, bool write, void* data) {
    if (traceMemoryStick && stickInserted && write && size <= 4) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        std::fprintf(stderr, "MS %llu DMA +%03x/%u %08x\n",
                     static_cast<unsigned long long>(accessClock()), offset, size, value);
    }
    if (offset >= 0x100 && offset < 0x200) {
        const unsigned index = (offset - 0x100) / 4;
        // The display channel's busy bit belongs to the engine.
        const unsigned channel = index / 8;
        const bool control = index % 8 == 4;
        const bool audio = channel == dacChannel(0) || channel == dacChannel(1);
        const uint32_t busyMask = control && (channel == lcdDma || channel == memoryStickDma || audio) ? 0x20000 : 0;
        const bool busy = (channel == lcdDma && nextDisplay) ||
            (channel == memoryStickDma && nextMemoryStickDma) || (audio && audioDmaReady(4 - channel));
        if (!registerAccess(dmaRegs[index], offset, size, write, data, busyMask,
                            busy ? busyMask : 0)) return false;
        if (write && index == lcdDmaReg + 4) startDisplayTransfer();
        if (write && channel == memoryStickDma) {
            if (control) startMemoryStickDma();
            else if (index % 8 < 4) nextMemoryStickDma = 0;
        }
        if (write && audio) scheduleDac();
        return true;
    }
    if (offset == 0x30) {
        if (!registerAccess(dmaControl, offset, size, write, data)) return false;
        if (write) {
            scheduleDac();
            if (!(dmaControl & 1)) nextMemoryStickDma = 0;
        }
        return true;
    }
    if (offset == 0x1c && !write) {
        uint32_t busy = nextDisplay ? lcdDmaBit : 0;
        if (nextMemoryStickDma) busy |= 1u << memoryStickDma;
        for (unsigned output = 0; output < dacOutput.size(); ++output) {
            if (audioDmaReady(output)) busy |= 1u << dacChannel(output);
        }
        return registerAccess(busy, offset, size, false, data);
    }
    if (offset > 0x18 || size != 4 || (offset & 3)) return false;
    if (write) {
        uint32_t bits;
        std::memcpy(&bits, data, sizeof(bits));
        if (offset == 8) dmaGlobal[1] &= ~bits;
        else if (offset == 0x10) dmaGlobal[3] &= ~bits;
        else return false;
        intc.set(0, (dmaGlobal[1] | dmaGlobal[3]) != 0);
        return true;
    }
    uint32_t value = offset == 0 ? dmaGlobal[1] | dmaGlobal[3] : dmaGlobal[offset / 4];
    if (traceAudio && offset <= 4 && (value & 0x18))
        std::fprintf(stderr, "Rita audio %llu DMA status %08x pc=%08x\n",
                     static_cast<unsigned long long>(accessClock()), value, activeRun ? activeRun->pc : 0);
    std::memcpy(data, &value, sizeof(value));
    return true;
}

bool RitaBoard::memoryStickDmaEnabled() const {
    // P910 MEDMS leaves the slot at config 0x25 for long data transfers.
    return (memoryStickConfig & 0x10) ||
           (p910Model && memoryStickConfig == 0x25 &&
            (memoryStickCommand == 0x2200 || memoryStickCommand == 0xd200));
}

void RitaBoard::startMemoryStickDma() {
    const auto* const regs = dmaRegs.data() + memoryStickDmaReg;
    constexpr unsigned readBeats = memoryStickPageBytes / 2;
    constexpr unsigned writeBeats = memoryStickPageBytes / 4;
    // MEDMS uses halfwords from the FIFO and words to the FIFO.
    const bool read = regs[4] == 0xd011 && memoryStickCommand == 0x2200 &&
        regs[0] == memoryStickFifo && regs[3] == (0x8b448000 | readBeats);
    const bool write = regs[4] == 0xca01 && memoryStickCommand == 0xd200 &&
        regs[1] == memoryStickFifo && regs[3] == (0x87281000 | writeBeats);
    if (!read && !write) {
        nextMemoryStickDma = 0;
        return;
    }
    const uint32_t address = regs[read ? 1 : 0];
    if (nextMemoryStickDma || !stickInserted || !(dmaControl & 1) || !memoryStickDmaEnabled() ||
        memoryStickDone || memoryStickOffset || !frameRam || (address & (read ? 1 : 3)) ||
        !ramResolveAddress(frameRam, address, memoryStickPageBytes))
        return;
    memoryStickDmaAddress = address;
    // One clock per DMA beat until we can measure the physical controller.
    nextMemoryStickDma = accessClock() + (read ? readBeats : writeBeats);
}

void RitaBoard::finishMemoryStickTransfer() {
    memoryStickDone = true;
    if (p910Model && (memoryStickConfig & memoryStickIrqEnable)) intc.set(p910MemoryStickIrq, true);
}

void RitaBoard::finishMemoryStickDma() {
    nextMemoryStickDma = 0;
    if (memoryStickOffset || memoryStickDone) return;
    const bool read = memoryStickCommand == 0x2200;
    if (read) {
        for (unsigned offset = 0; offset < memoryStickPageBytes; offset += 2) {
            uint16_t word = memoryStickBuffer[offset] | (uint16_t(memoryStickBuffer[offset + 1]) << 8);
            ramAccessF<2, true>(frameRam, memoryStickDmaAddress + offset, &word);
        }
        finishStickRead(2);
    } else {
        for (unsigned offset = 0; offset < memoryStickPageBytes; offset += 4) {
            uint32_t word = 0;
            ramAccessF<4, false>(frameRam, memoryStickDmaAddress + offset, &word);
            for (unsigned byte = 0; byte < 4; ++byte)
                memoryStickBuffer[offset + byte] = word >> (8 * byte);
        }
        memoryStickError = !writeStick(0xd, memoryStickPageBytes);
    }
    memoryStickOffset = memoryStickPageBytes;
    finishMemoryStickTransfer();
    auto* const regs = dmaRegs.data() + memoryStickDmaReg;
    regs[read ? 1 : 0] = memoryStickDmaAddress + memoryStickPageBytes;
    regs[3] &= ~dmaLengthMask;
    regs[4] &= ~1u;
    dmaGlobal[1] |= 1u << memoryStickDma;
    intc.set(0, true);
    if (traceMemoryStick)
        std::fprintf(stderr, "MS DMA %s %u bytes at %llu\n", read ? "read" : "write", memoryStickPageBytes,
                     static_cast<unsigned long long>(clocks));
}

void RitaBoard::startDisplayTransfer() {
    if (nextDisplay || !(dmaControl & 1) || !(dmaRegs[lcdDmaReg + 4] & 1) ||
        !(displayFifo[4] & 1) || dmaRegs[lcdDmaReg + 1] != panelData ||
        panelCommand != 0x0b || !displayFifo[2]) return;

    const uint32_t start = displayFifo[5];
    const uint32_t end = displayFifo[6];
    const uint32_t source = dmaRegs[lcdDmaReg];
    const uint32_t words = displayFifo[2];
    if (!frameRam || source < start || source >= end || words > (end - source) / 4 ||
        source - start >= displayBytes || words > (displayBytes - (source - start)) / 4 ||
        !ramResolveAddress(frameRam, source, words * 4)) return;

    displaySource = source;
    displayOffset = source - start;
    displayTransferBytes = words * 4;
    // One clock per word is provisional until we can measure the physical controller.
    nextDisplay = accessClock() + words;
}

std::array<uint8_t, 3> RitaBoard::panelPixelRgb(uint16_t pixel) const {
    if (driveNor)
        return {uint8_t(((pixel >> 8) & 15) * 17), uint8_t(((pixel >> 4) & 15) * 17),
                uint8_t((pixel & 15) * 17)};
    return {uint8_t((pixel >> 11) * 255 / 31), uint8_t(((pixel >> 5) & 63) * 255 / 63),
            uint8_t((pixel & 31) * 255 / 31)};
}

void RitaBoard::finishDisplayTransfer() {
    const void* bytes = ramResolveAddress(frameRam, displaySource, displayTransferBytes);
    if (bytes) std::memcpy(frame.data() + displayOffset, bytes, displayTransferBytes);
    nextDisplay = 0;
    displayFifo[4] &= ~1u;
    dmaRegs[lcdDmaReg + 4] &= ~1u;
    dmaGlobal[1] |= lcdDmaBit;
    intc.set(0, true);
    intc.set(11, true);
    if (traceLcd) std::fprintf(stderr, "LCD completed %u bytes at %llu\n",
                               displayTransferBytes, (unsigned long long)clocks);
}

bool RitaBoard::displayAccess(uint32_t offset, unsigned size, bool write, void* data) {
    const unsigned index = offset / 4;
    if (index >= 8) {
        auto& dirty = displayFifo[index];
        if (write) {
            uint32_t clear = 0;
            if (!registerAccess(clear, offset, size, true, data)) return false;
            dirty &= ~clear;
            return true;
        }
        sampleDirty(index);
        return registerAccess(dirty, offset, size, false, data);
    }
    const uint32_t ready = index == 0 ? 0x10 : 0;
    if (!registerAccess(displayFifo[index], offset, size, write, data, ready, ready)) return false;
    if (write && index == 4) startDisplayTransfer();
    return true;
}

void RitaBoard::sampleDirty(unsigned index) {
    auto& dirty = displayFifo[index];
    const unsigned firstBlock = (index - 8) * 32;
    const uint32_t start = displayFifo[5];
    if (frameRam && displayFifo[6] >= start && displayFifo[6] - start == displayBytes) {
        const auto* pixels = static_cast<const uint8_t*>(ramResolveAddress(frameRam, start, displayBytes));
        if (pixels) {
            for (unsigned bit = 0; bit < 32 && firstBlock + bit < displayBytes / dirtyBlockBytes; ++bit) {
                const unsigned off = (firstBlock + bit) * dirtyBlockBytes;
                if (std::memcmp(pixels + off, dirtySnapshot.data() + off, dirtyBlockBytes)) {
                    std::memcpy(dirtySnapshot.data() + off, pixels + off, dirtyBlockBytes);
                    dirty |= 1u << bit;
                }
            }
        }
    }
}


uint64_t RitaBoard::accessClock() const {
    return clocks + (activeRun ? activeRun->accBefore : 0);
}

bool RitaBoard::inputAccess(std::array<uint32_t, 13>& regs, uint32_t offset, unsigned size,
                            bool write, void* data, uint32_t sample, unsigned irq) {
    const unsigned index = offset / 4;
    const uint32_t old = regs[index];
    const uint32_t readOnly = index == 4 ? 0xffffffffu : 0;
    if (!registerAccess(regs[index], offset, size, write, data, readOnly, index == 4 ? sample : 0))
        return false;
    if (!write && index == 4) {
        const bool newTouchSample = irq == 23 && !(sample >> 31) && (regs[2] & 1);
        intc.set(irq, false);
        if (newTouchSample && !nextTouch) nextTouch = accessClock() + touchSampleClocks;
    }
    if (write && index == 2 && ((old ^ regs[index]) & 1)) {
        intc.set(irq, regs[index] & 1);
        if (irq == 23 && !(regs[index] & 1)) nextTouch = 0;
    }
    return true;
}

void RitaBoard::setTouch(int x, int y, bool down) {
    x = std::clamp(x, 0, int(displayWidth) - 1);
    y = std::clamp(y, 0, int(displayHeight) - 1);
    // Invert the stock Exyin default calibration to supply 10-bit ADC values.
    const uint32_t rawX = (x * 65536 + 2'176'426 + 17'450) / 17'451;
    const uint32_t rawY = (22'867'567 - y * 65536) / 24'899;
    const bool changed = ((touchResult >> 31) == 0) != down;
    touchResult = (down ? 0 : 0x80000000) | (rawX << 16) | rawY;
    if (changed) intc.set(22, true);
    if (!down) nextTouch = 0;
    if (touchRegs[2] & 1) intc.set(23, true);
}

bool RitaBoard::setFlipKey(uint8_t scan, bool down) {
    struct Key { uint8_t scan; uint16_t high, low; };
    // Scan code and ADC ladder pairs from the stock keypad driver's table.
    static constexpr Key keys[] = {
        {0xb3, 0xab, 600}, {0xa7, 341, 806}, {0xae, 512, 806}, {0xad, 683, 806},
        {'1', 341, 600}, {'2', 341, 400}, {'3', 341, 202},
        {'4', 512, 600}, {'5', 512, 400}, {'6', 512, 202},
        {'7', 683, 600}, {'8', 683, 400}, {'9', 683, 202},
        {0x85, 853, 600}, {'0', 853, 400}, {0x7f, 853, 202},
        {0xb1, 0, 1023}, {0xac, 1023, 1023}, {0xb2, 0, 0},
    };
    // P910i R5B01 ekeypad.dll selects a different ADC table for each flip position.
    static constexpr Key p910FaceKeys[] = {
        {0xb3, 772, 238}, {0xa7, 594, 238}, {0xae, 238, 238}, {0xad, 416, 238},
        {'1', 238, 416}, {'2', 238, 594}, {'3', 238, 772},
        {'4', 772, 416}, {'5', 416, 594}, {'6', 594, 772},
        {'7', 416, 416}, {'8', 594, 594}, {'9', 416, 772},
        {0x85, 594, 416}, {'0', 772, 594}, {0x7f, 772, 772},
        {0xb1, 0, 1023}, {0xac, 1023, 1023}, {0xb2, 0, 0},
    };
    static constexpr Key p910ThumbKeys[] = {
        {'Q', 839, 177}, {'W', 177, 309}, {'E', 177, 441}, {'R', 309, 441},
        {'T', 177, 574}, {'Y', 309, 574}, {'U', 707, 574}, {'I', 839, 707},
        {'O', 839, 839}, {'P', 707, 839},
        {'A', 707, 177}, {'S', 309, 309}, {'D', 839, 309}, {'F', 441, 441},
        {'G', 839, 441}, {'H', 441, 574}, {'J', 839, 574}, {'K', 707, 707},
        {'L', 574, 839}, {0x01, 441, 839},
        {0x79, 574, 177}, {'Z', 441, 309}, {'X', 707, 309}, {'C', 574, 441},
        {'V', 707, 441}, {'B', 574, 574}, {'N', 177, 707}, {'M', 574, 707},
        {0x7a, 309, 839}, {0x03, 177, 839},
        {0x12, 574, 309}, {0x05, 309, 707}, {0x19, 441, 707},
        {0xb1, 0, 1023}, {0xac, 1023, 1023}, {0xb2, 0, 0},
    };
    const auto find = [scan](const auto& table) -> const Key* {
        const auto key = std::find_if(std::begin(table), std::end(table), [scan](const Key& k) {
            return k.scan == scan;
        });
        return key == std::end(table) ? nullptr : key;
    };
    if (down && flip == Flip::removed) return false;
    const auto* key = p910Model ? (flip == Flip::closed ? find(p910FaceKeys) : find(p910ThumbKeys))
                                : find(keys);
    if (!key) return false;
    if (!down && heldScan != scan) return true;
    const uint32_t result = (down ? 0 : 0x80000000) | (uint32_t(key->high) << 16) | key->low;
    latchKeypad(result, down ? scan : 0);
    return true;
}

void RitaBoard::latchKeypad(uint32_t result, uint8_t scan) {
    keypadResult = result;
    heldScan = scan;
    intc.set(25, true);
    if (keypadRegs[2] & 1) intc.set(26, true);
}

void RitaBoard::setFlip(Flip state) {
    if (flip == state) return;
    if (heldScan) {
        if (p910Model) latchKeypad(keypadResult | 0x80000000, 0);
        else if (state != Flip::closed) setFlipKey(heldScan, false);
    }
    const bool edge = (flip == Flip::closed) != (state == Flip::closed);
    flip = state;
    if (edge) intc.set(43, true);
}

bool RitaBoard::jogStep(bool down) {
    if (jogNext) return false;
    jogPhase = down;
    intc.set(42, true);
    // The driver reads both phases for one step. Leave 1 ms between edges.
    jogNext = clocks + 156'000;
    return true;
}

void RitaBoard::setJogPressed(bool pressed) {
    if (jogPressed == pressed) return;
    jogPressed = pressed;
    intc.set(54, true);
}
