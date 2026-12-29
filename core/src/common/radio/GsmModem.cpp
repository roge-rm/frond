#include "GsmModem.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <utility>

#include "SmsPdu.h"
#include "VirtualSim.h"
#include "modem/PppServer.h"

namespace frondRadio {

static bool StartsWith(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

static unsigned Number(std::string_view text) {
    if (text.empty()) return 0;
    unsigned number = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, number);
    return result.ec == std::errc{} && result.ptr == end ? number : 0;
}

// A Wavecom circuit-switched data dial: D, T or P, then a dial string with no ';' (a voice call).
static bool CircuitDataDial(std::string_view command) {
    if (command.size() < 2 || command.front() != 'D' || command.back() == ';') return false;
    command.remove_prefix(1);
    if (command.front() == 'T' || command.front() == 'P') command.remove_prefix(1);
    // Other characters are ignored, as V.250 says; the Treo 180's carrier numbers end in one.
    if (command.empty() || command.front() == '>' || StartsWith(command, "*99")) return false;
    return command.find_first_of("0123456789") != command.npos;
}

static bool MatchesNumber(std::string_view dial, std::string_view number) {
    return dial == number || dial == number.substr(1) || dial == number.substr(2);
}

GsmModem::GsmModem(std::unique_ptr<frondNet::IpNetwork> network, std::unique_ptr<CellularLink> link,
                   Protocol protocol)
    : network(std::move(network)), link(std::move(link)), protocol(protocol) {
    if (this->network)
        ppp = std::make_unique<frondModem::PppServer>(*this->network,
            frondModem::PppServer::Options{.loginPrompt = false});
}

GsmModem::~GsmModem() {
    DisconnectPeer();
}

void GsmModem::SetPower(bool enabled, uint64_t now) {
    if (powered == enabled) return;
    powered = enabled;
    // The guest enables its serial callback after releasing the baseband reset.
    readyAt = enabled && (protocol == Protocol::broadcom || protocol == Protocol::treo680 ||
                          protocol == Protocol::wavecom)
                  ? now + 1'000'000'000 : 0;
    startup = Startup::None;
    circuitConnectAt = 0;
    if (trace) std::fprintf(stderr, "%s GSM power %u\n", protocol == Protocol::deviceEmulator ? "Device Emulator" :
                            protocol == Protocol::tiPmux ? "Tungsten W" : "Treo", enabled);
    HangUp();
    EndCall(true);
    mux.Reset();
    caif.Reset();
    wavecomPacket.clear();
    pmuxPacket.clear();
    pmuxReady.fill(true);
    for (auto& waiting : pmuxWaiting) waiting.clear();
    tiSmsService = 3;
    caifChannel = 0;
    smsLength.fill(0);
    nextPeerPoll = nextMessagePoll = 0;
    open.fill(false);
    for (auto& line : lines) line.clear();
    out.clear();
    multiplexed = false;
    functionality = enabled && (protocol == Protocol::netPad || protocol == Protocol::wavecom) ? 1 : 0;
    registered = functionality == 1 && simInserted;
    attached = false;
    echo = false;
    channelEcho.fill(false);
    band = 2;
    pcmMode = 0;
    muted = false;
    operatorFormat = 0;
    callerIdEnabled = callMonitoring = smsDirect = false;
    phoneBook = "SM";
    registrationMode = packetRegistrationMode = 0;
    apn = protocol == Protocol::netPad ? "" : "frond";
}

void GsmModem::RestoreLinks() {
    // Host connections cannot be reopened from a guest snapshot.
    DisconnectPeer();
    if (ppp) ppp->HangUp();
    if (dataChannel) {
        WavecomCarrier(false);
        if (protocol == Protocol::deviceEmulator || RawData()) {
            Text(dataChannel, "\r\nNO CARRIER\r\n");
        } else {
            open[dataChannel] = false;
            Send(dataChannel, Cmux::disc | 0x10, nullptr, 0, false);
        }
        if (!RawData() && statusChannel != dataChannel) Text(statusChannel, "\r\nNO CARRIER\r\n");
        dataChannel = 0;
    }
    if (call != Call::Idle) {
        EndCall(false);
        Text(statusChannel, "\r\nNO CARRIER\r\n");
    }
    ClearEscape();
    voiceReceive.clear();
    voiceTransmit.clear();
    nextPeerPoll = nextMessagePoll = 0;
}

void GsmModem::BeforeReset() {
    if (!IoPaused()) RestoreLinks();
}

void GsmModem::Receive(uint8_t byte, uint64_t now) {
    if (!powered || IoPaused()) return;
    if (protocol == Protocol::deviceEmulator) {
        if (auto frame = caif.Receive(byte)) CaifPacket(*frame, now);
    } else if (protocol == Protocol::wavecom && multiplexed) {
        ReceiveWavecom(byte, now);
    } else if (protocol == Protocol::tiPmux && multiplexed) {
        ReceivePmux(byte, now);
    } else if (RawData() && !onlineCommand) {
        EscapeByte(byte, now);
        ppp->FromModem(&byte, 1, now);
    } else if (multiplexed) {
        if (auto frame = mux.Receive(byte)) Frame(*frame, now);
    } else {
        AtByte(0, byte, now);
    }
}

void GsmModem::Service(uint64_t now) {
    if (IoPaused()) return;
    if (readyAt && now >= readyAt) {
        readyAt = 0;
        if (protocol == Protocol::wavecom) {
            Text(0, "\r\n+WIND: 3\r\n");
            Text(0, simInserted ? "\r\n+WIND: 1\r\n" : "\r\n+WIND: 0\r\n");
            Text(0, "\r\n+WIND: 4\r\n");
        } else {
            Text(0, "*MRDY: 1\r\n");
        }
        if (trace) std::fprintf(stderr, "Treo GSM ready\n");
    }
    if (now >= nextStatusAt) {
        switch (startup) {
            case Startup::None:
                break;
            case Startup::ModuleReady:
                Text(statusChannel, "\r\n*MRDY: 1\r\n");
                startup = simInserted ? Startup::SimInserted : Startup::EmergencyReady;
                nextStatusAt = now + 50'000'000;
                break;
            case Startup::EmergencyReady:
                Text(statusChannel, "\r\n*MRDY: 2\r\n");
                startup = Startup::AtReady;
                nextStatusAt = now + 50'000'000;
                break;
            case Startup::AtReady:
                Text(statusChannel, "\r\n*MRDY: 3\r\n");
                startup = Startup::Registered;
                nextStatusAt = now + 250'000'000;
                break;
            case Startup::SimInserted:
                Text(statusChannel, "\r\n*MRDY: 4\r\n");
                // The handset can advance its SIM state on the all-commands-ready notice.
                // The 680 treats emergency-only service as a registration denial.
                startup = protocol == Protocol::treo680 ? Startup::AtReady : Startup::EmergencyReady;
                nextStatusAt = now + 50'000'000;
                break;
            case Startup::Registered:
                registered = simInserted;
                if (!registered) { startup = Startup::None; break; }
                if (protocol == Protocol::deviceEmulator) {
                    Text(statusChannel, "\r\n*EREG: 1,\"0001\",\"0001\"\r\n");
                    Text(statusChannel, "\r\n+CGREG: 1\r\n");
                } else {
                    Text(statusChannel, "\r\n+CREG: 1,\"0001\",\"0001\"\r\n");
                    Text(statusChannel, "\r\n+CGREG: 1,\"0001\",\"0001\"\r\n");
                }
                startup = Startup::None;
                break;
        }
    }
    if (circuitConnectAt && now >= circuitConnectAt) {
        circuitConnectAt = 0;
        dataChannel = circuitChannel ? circuitChannel : rawDataChannel;
        Text(circuitChannel, "\r\nCONNECT 9600\r\n");
        WavecomCarrier(true);
        ppp->Answer(now);
        nextNetworkPoll = now;
        ClearEscape();
        lastDataByteAt = now;
    }
    if (escapeAt && now >= escapeAt) {
        escapeAt = 0;
        escapePluses = 0;
        onlineCommand = true;
        Text(0, "\r\nOK\r\n");
    }
    if (!dataChannel) return;
    if (now >= nextNetworkPoll) {
        ppp->Service(now);
        nextNetworkPoll = now + 10'000'000;
    }
    if (RawData() && !multiplexed && !ppp->Carrier(now)) {
        // The network ends a data call once PPP has terminated, and the module goes back to
        // commands.
        HangUp();
        Text(0, "\r\nNO CARRIER\r\n");
        return;
    }
    if (onlineCommand) return;
    uint8_t bytes[pmuxPayload];
    // Backpressure the modem's PPP output until the UART has drained.
    if (out.size() < 1024 && (protocol != Protocol::tiPmux || pmuxReady[dataChannel])) {
        const auto size = ppp->ToModem(bytes, PayloadLimit(), now);
        if (!size) return;
        if (RawData() && multiplexed) SendWavecom(0xdd, bytes, size);
        else if (RawData()) out.insert(out.end(), bytes, bytes + size);
        else Send(dataChannel, Cmux::uih, bytes, size, false);
    }
}

// TI PMUX counts every byte except the channel byte.
void GsmModem::SendPmux(unsigned channel, uint8_t type, bool ready, const uint8_t* bytes, size_t size) {
    const auto length = size + 5;
    out.insert(out.end(), {uint8_t(channel), type, uint8_t(ready),
                           uint8_t(length >> 8), uint8_t(length)});
    if (size) out.insert(out.end(), bytes, bytes + size);
    out.push_back(0xa5);
}

void GsmModem::FlushPmux(unsigned channel) {
    auto& waiting = pmuxWaiting[channel];
    for (size_t sent = 0; sent < waiting.size(); sent += pmuxPayload)
        SendPmux(channel, 0, true, waiting.data() + sent, std::min<size_t>(waiting.size() - sent, pmuxPayload));
    waiting.clear();
}

void GsmModem::ReceivePmux(uint8_t byte, uint64_t now) {
    pmuxPacket.push_back(byte);
    if (pmuxPacket.size() < 5) return;
    const unsigned channel = pmuxPacket[0];
    const uint8_t type = pmuxPacket[1];
    const unsigned length = (unsigned(pmuxPacket[3]) << 8) | pmuxPacket[4];
    if (channel > 2 || type > 5 || pmuxPacket[2] > 1 || length < 5 || length > pmuxPayload + 5) {
        pmuxPacket.clear();
        return;
    }
    if (pmuxPacket.size() < length + 1) return;
    auto frame = std::move(pmuxPacket);
    pmuxPacket.clear();
    if (byte != 0xa5) return;
    if (trace) std::fprintf(stderr, "Tungsten W PMUX ch %u type %u flow %u len %u\n",
                            channel, type, frame[2], length - 5);
    if (channel == 0) {
        if (type == 1) {
            HangUp();
            for (unsigned i = 1; i <= 2; ++i) {
                open[i] = false;
                pmuxWaiting[i].clear();
                lines[i].clear();
                smsLength[i] = 0;
            }
            SendPmux(0, 2, false, nullptr, 0);
        }
        return;
    }
    pmuxReady[channel] = frame[2] != 0;
    if (pmuxReady[channel] && type != 2 && type != 5) FlushPmux(channel);
    switch (type) {
        case 0:
            open[channel] = true;
            if (channel == dataChannel) ppp->FromModem(frame.data() + 5, length - 5, now);
            else for (unsigned i = 5; i < length; ++i) AtByte(channel, frame[i], now);
            break;
        case 1:
            open[channel] = true;
            SendPmux(channel, 1, true, nullptr, 0);
            break;
        case 3:
        case 4:
            break;
        case 5:
            if (channel != 1) break;
            [[fallthrough]];
        case 2:
            if (channel == dataChannel) HangUp();
            open[channel] = false;
            lines[channel].clear();
            smsLength[channel] = 0;
            pmuxWaiting[channel].clear();
            SendPmux(channel, 2, false, nullptr, 0);
            break;
    }
}

// Wavecom uses a three-byte header and an eight-bit sum over the header and payload.
void GsmModem::ReceiveWavecom(uint8_t byte, uint64_t now) {
    if (wavecomPacket.empty() && byte != 0xaa && byte != 0xdd) return;
    wavecomPacket.push_back(byte);
    if (wavecomPacket.size() < 3) return;
    const size_t size = wavecomPacket[1] | ((wavecomPacket[2] & 7u) << 8);
    if (wavecomPacket.size() != size + 4) return;
    uint8_t sum = 0;
    for (size_t i = 0; i < size + 3; ++i) sum += wavecomPacket[i];
    if (sum == wavecomPacket.back()) {
        if (wavecomPacket[0] == 0xaa) {
            for (size_t i = 0; i < size; ++i) AtByte(0, wavecomPacket[i + 3], now);
        } else if (RawData() && !(wavecomPacket[2] & 0xf8)) {
            ppp->FromModem(wavecomPacket.data() + 3, size, now);
        }
    }
    wavecomPacket.clear();
}

void GsmModem::SendWavecom(uint8_t type, const uint8_t* data, size_t size, uint8_t subtype) {
    const auto low = static_cast<uint8_t>(size);
    const auto high = static_cast<uint8_t>((size >> 8) | subtype);
    uint8_t sum = type + low + high;
    out.push_back(type);
    out.push_back(low);
    out.push_back(high);
    for (size_t i = 0; i < size; ++i) {
        sum += data[i];
        out.push_back(data[i]);
    }
    out.push_back(sum);
}

void GsmModem::WavecomCarrier(bool ready) {
    if (!RawData() || !multiplexed) return;
    const uint8_t carrier = ready ? 0x40 : 0;
    SendWavecom(0xdd, &carrier, 1, 0x08);
}

bool GsmModem::PacketDataConnected() const {
    return dataChannel && ppp->IpcpOpen();
}

int GsmModem::Read() {
    if (IoPaused() || out.empty()) return -1;
    const auto byte = out.front();
    out.pop_front();
    return byte;
}

void GsmModem::SendCaif(uint8_t channel, const uint8_t* data, size_t size) {
    const auto wire = CaifFrame::Encode(channel, data, size);
    out.insert(out.end(), wire.begin(), wire.end());
}

void GsmModem::CaifPacket(const CaifFrame::Bytes& frame, uint64_t now) {
    const unsigned channel = frame[0] & 0x7f;
    if (channel == 0) {
        if (frame.size() == 3 && frame[1] == 3 && frame[2] == 1) {
            const uint8_t response[]{0x23, 1};
            SendCaif(0, response, sizeof response);
            open[0] = true;
            multiplexed = true;
        } else if (open[0] && frame.size() == 3 && frame[1] == 1 &&
                   frame[2] >= 1 && frame[2] <= 4) {
            caifChannel = frame[2];
        } else if (open[0] && frame.size() == 5 && frame[1] == 0 &&
                   frame[2] == 0x31 && frame[3] == 9 && frame[4] == 0 && caifChannel) {
            const uint8_t response[]{0x20, 0x31, 9, 0, caifChannel};
            SendCaif(0, response, sizeof response);
            open[caifChannel] = true;
            if (caifChannel == 1) statusChannel = caifChannel;
            caifChannel = 0;
        }
        return;
    }
    if (channel > 4 || !open[channel] || frame[1] != 0) return;
    if (channel == dataChannel) {
        ppp->FromModem(frame.data() + 2, frame.size() - 2, now);
    } else {
        for (size_t i = 2; i < frame.size(); ++i) AtByte(channel, frame[i], now);
    }
}

void GsmModem::Send(unsigned channel, uint8_t control, const uint8_t* payload, size_t size, bool response) {
    if (protocol == Protocol::deviceEmulator) {
        if (control == Cmux::uih && open[channel]) {
            std::vector<uint8_t> data(1, 0);
            data.insert(data.end(), payload, payload + size);
            SendCaif(uint8_t(channel | 0x80), data.data(), data.size());
        }
        return;
    }
    if (protocol == Protocol::tiPmux) {
        if (control == Cmux::uih) {
            if (pmuxReady[channel]) SendPmux(channel, 0, true, payload, size);
            else {
                auto& waiting = pmuxWaiting[channel];
                if (waiting.size() + size <= pmuxQueueLimit)
                    waiting.insert(waiting.end(), payload, payload + size);
            }
        } else if ((control & ~0x10) == Cmux::disc) {
            pmuxWaiting[channel].clear();
            SendPmux(channel, 2, false, nullptr, 0);
        }
        return;
    }
    const auto address = static_cast<uint8_t>((channel << 2) | (response ? 3 : 1));
    const auto encoded = Cmux::Encode(address, control, payload, size);
    out.insert(out.end(), encoded.begin(), encoded.end());
}

void GsmModem::Frame(const CmuxFrame& frame, uint64_t now) {
    const auto channel = frame.Channel();
    const auto poll = frame.control & 0x10;
    if (trace)
        std::fprintf(stderr, "Treo GSM mux %02x dlci %u len %zu\n",
                     frame.control, channel, frame.payload.size());
    switch (frame.Type()) {
        case Cmux::sabm:
            if (channel && !open[0]) {
                Send(channel, Cmux::dm | poll, nullptr, 0, true);
                break;
            }
            open[channel] = true;
            Send(channel, Cmux::ua | poll, nullptr, 0, true);
            if (channel && protocol == Protocol::netPad) {
                // Basic CMUX signals readiness before sending any user data on a new channel.
                const uint8_t status[] = {0xe3, 0x05, uint8_t((channel << 2) | 3), 0x8d};
                Send(0, Cmux::uih, status, sizeof(status), false);
            }
            break;
        case Cmux::disc:
            Send(channel, (open[channel] ? Cmux::ua : Cmux::dm) | poll, nullptr, 0, true);
            open[channel] = false;
            channelEcho[channel] = false;
            lines[channel].clear();
            smsLength[channel] = 0;
            if (!channel || channel == dataChannel) HangUp();
            if (!channel) {
                open.fill(false);
                channelEcho.fill(false);
                multiplexed = false;
            }
            break;
        case Cmux::uih:
            if (!open[channel]) {
                Send(channel, Cmux::dm | poll, nullptr, 0, true);
            } else if (!channel) {
                Control(frame);
            } else if (channel == dataChannel) {
                ppp->FromModem(frame.payload.data(), frame.payload.size(), now);
            } else {
                if (protocol == Protocol::netPad) {
                    std::string_view input(reinterpret_cast<const char*>(frame.payload.data()), frame.payload.size());
                    while (!input.empty()) {
                        const auto end = input.find('\r');
                        const auto command = input.substr(0, end == input.npos ? input.size() : end + 1);
                        if (channelEcho[channel] && !smsLength[channel]) {
                            std::string response;
                            for (char byte : command)
                                if (byte != '\n') response += byte;
                            Text(channel, response);
                        }
                        for (const auto byte : command) AtByte(channel, byte, now);
                        input.remove_prefix(command.size());
                    }
                } else {
                    for (const auto byte : frame.payload) AtByte(channel, byte, now);
                }
            }
            break;
    }
}

void GsmModem::Control(const CmuxFrame& frame) {
    const auto& request = frame.payload;
    if (request.size() < 2 || (request[0] & 3) != 3 ||
        !(request[1] & 1) || (request[1] >> 1) != request.size() - 2)
        return;
    auto reply = request;
    reply[0] &= ~2;
    switch (request[0] & 0xfc) {
        case 0x80: // Parameter negotiation.
            if (reply.size() != 10) return;
            reply[3] = 0; // Basic framing, no credits.
            reply[6] = std::min<unsigned>(PayloadLimit(), (reply[7] << 8) | reply[6]);
            reply[7] = 0;
            reply[9] = 0;
            break;
        case 0xe0: // V.24 modem status.
        case 0x20: // Test.
        case 0xa0: // Flow control on.
        case 0x60: // Flow control off.
            break;
        default:
            reply = {0x11, 0x03, request[0]}; // Non-supported command.
            break;
    }
    Send(0, Cmux::uih, reply.data(), reply.size(), true);
}

void GsmModem::AtByte(unsigned channel, uint8_t byte, uint64_t now) {
    auto& line = lines[channel];
    if (circuitConnectAt) {
        // Any character while the data call is being set up abandons it, and starts the next line.
        circuitConnectAt = 0;
        line.clear();
        Text(circuitChannel, "\r\nNO CARRIER\r\n");
    }
    if (smsLength[channel]) {
        SmsByte(channel, byte, now);
        return;
    }
    if (byte == '\n') return;
    if (protocol == Protocol::netPad ? !multiplexed && channelEcho[channel] : echo) {
        const char c = byte;
        Text(channel, {&c, 1});
    }
    if (byte == '\r') {
        if (!line.empty()) AtCommand(channel, line, now);
        line.clear();
    } else if (byte >= 0x20 && byte < 0x7f) {
        if (line.size() < maxLine) line.push_back(byte);
    }
}

void GsmModem::Text(unsigned channel, std::string_view text) {
    if (trace && protocol == Protocol::wavecom) {
        std::string shown;
        for (char c : text) shown += c == '\r' ? std::string("\\r") : c == '\n' ? std::string("\\n") : std::string(1, c);
        std::fprintf(stderr, "Treo GSM reply: %s\n", shown.c_str());
    }
    if (protocol == Protocol::wavecom && multiplexed) {
        SendWavecom(0xaa, reinterpret_cast<const uint8_t*>(text.data()), text.size());
        return;
    }
    if (!multiplexed) {
        out.insert(out.end(), text.begin(), text.end());
        return;
    }
    while (!text.empty()) {
        const auto size = std::min<size_t>(PayloadLimit(), text.size());
        Send(channel, Cmux::uih, reinterpret_cast<const uint8_t*>(text.data()), size, false);
        text.remove_prefix(size);
    }
}

void GsmModem::Result(unsigned channel, std::string_view extra) {
    std::string reply = "\r\n";
    if (!extra.empty()) {
        reply += extra;
        // The 680 expects the final OK in a separate result block.
        reply += protocol == Protocol::treo680 ? "\r\n\r\n" : "\r\n";
    }
    reply += "OK\r\n";
    Text(channel, reply);
}

bool GsmModem::ApplySetting(std::string_view command) {
    if ((StartsWith(command, "+CREG=") || StartsWith(command, "+CGREG=")) &&
        command.back() >= '0' && command.back() <= '2') {
        (StartsWith(command, "+CGREG") ? packetRegistrationMode : registrationMode) = command.back() - '0';
        return true;
    }
    if (command == "*MCAM=0" || command == "*MCAM=1") {
        callMonitoring = command.back() == '1';
        return true;
    }
    if (command == "+CLIP=0" || command == "+CLIP=1") {
        callerIdEnabled = command.back() == '1';
        return true;
    }
    if (command == "+CNMI=2,2,0,0,0" || command == "+CNMI=2,0,0,0,0") {
        smsDirect = command[8] == '2';
        return true;
    }
    if (command == "+CPBS=\"SM\"" || command == "+CPBS=\"ME\"" || command == "+CPBS=\"FD\"" || command == "+CPBS=\"SD\"") {
        if (command[7] == 'S') phoneBook = command[8] == 'M' ? "SM" : "SD";
        else if (command[7] == 'M') phoneBook = "ME";
        else phoneBook = "FD";
        return true;
    }
    if (protocol == Protocol::tiPmux &&
        (command == "+CNMI=2,2,0,1,0" || command == "+CNMI=2,1,0,1,0")) {
        smsDirect = command[8] == '2';
        return true;
    }
    if (protocol == Protocol::tiPmux && StartsWith(command, "+CGSMS=") && command.size() == 8 &&
        command.back() >= '0' && command.back() <= '3') {
        tiSmsService = command.back() - '0';
        return true;
    }
    if (protocol == Protocol::tiPmux && command == "+CGREG=3") {
        packetRegistrationMode = 3;
        return true;
    }
    if (protocol == Protocol::tiPmux &&
        (StartsWith(command, "+CGQREQ=1,") || StartsWith(command, "+CGQMIN=1,") ||
         StartsWith(command, "+CCLK=\"") || command == "+CRC=1" || command == "+CLIR=0" || command == "+CMER=3,0,0,2,0" ||
         command == "+CCCN=1" || command == "+CGEREP=1,0" || command == "+CBST=0,0,1"))
        return true;
    if (protocol == Protocol::deviceEmulator) {
        if (command == "+CNMI=2,2,0,1,0") {
            smsDirect = true;
            return true;
        }
        if (command == "*ECAM=1" || command == "*ECAM=0") {
            callMonitoring = command.back() == '1';
            return true;
        }
        if (command == "V0" || command == "S0=0" || command == "X3" || command == "&C1" ||
            command == "&D1" || command == "+CRC=1" || command == "+CR=1" ||
            command == "+CMUT=0" || command == "+CMER=3,,,1" || command == "*EREG=2" ||
            command == "+CSSN=0,1" || command == "+COLP=0" || command == "+CSCS=\"UTF-8\"" ||
            command == "+CGEREP=1,0" || command == "+CLIR=0" ||
            command == "*STKC=1,\"0901FF7F00000010\"" || command == "+CNMA=1")
            return true;
    }
    // The stock initialization supplies these default audio and supplementary-service settings.
    if (protocol == Protocol::wavecom &&
        (command == "&W" || command == "+CSAS" || command == "+CRES" ||
         command == "+WPCS=\"CUSTOM\"" || command == "+COLP=1" || command == "+CCWA=1" ||
         command == "+CRC=1" || command == "+CMEE=1" || command == "+SPEAKER=0" ||
         command == "+ECHO=1,5,30,8000,256,65535" || command == "+WSST=10" ||
         command == "+STSF=2,\"1F7FFFFF1F\",30,0" || command == "+STSF=1" ||
         command == "+VGR=80" || command == "+VGT=22" || command == "+CBST=0,0,1" ||
         // The Treo 180's older GSM Library sends these variants.
         command == "+STSF=2,\"1F0FFFFF1F\",30, 0" || command == "+ECHO=1,3,30,8000,256" ||
         command == "+VGT=62" || command == "+WSST=15" ||
         command == "+CNMI=2,1,0,0,0" || command == "+WIND=0" ||
         command == "+CPHS=1,1" || command == "+CPHS=1,2" || command == "+WRIM=1" ||
         command == "+SIDET=0" || command == "+W32K=1" || command == "+WMUX=1" ||
         command == "+WIND=255" || command == "+SPEAKER=1" ||
         command == "&D1" || command == "&S1" || command == "E0" || command == "E0H")) return true;
    return command == "+VGR=6" || command == "+VGT=4" || command == "*MVMIND=1" ||
           command == "*MVCHN=0" || command == "+CUSD=1" || command == "+CCWA=1" ||
           command == "+CCWE=0" || command == "+CSCS=\"GSM\"" || command == "+CSCS=\"PCCP437\"" ||
           command == "+CMGF=0";
}

std::string GsmModem::TiPacketRegistration(bool query) const {
    std::string reply = "+CGREG: ";
    if (query) reply += std::to_string(packetRegistrationMode) + ",";
    reply += registered ? "1" : "0";
    if (registered && packetRegistrationMode >= 2) reply += ",\"0001\",\"0001\"";
    if (packetRegistrationMode == 3) reply += dataChannel ? ",1" : ",0";
    return reply;
}

void GsmModem::NotifyTiRegistration(unsigned channel) {
    if (registrationMode) Text(channel, registered ? "\r\n+CREG: 1,\"0001\",\"0001\"\r\n"
                                                   : "\r\n+CREG: 0\r\n");
    if (packetRegistrationMode) Text(channel, "\r\n" + TiPacketRegistration(false) + "\r\n");
}

void GsmModem::AtCommand(unsigned channel, std::string_view command, uint64_t now) {
    if (trace) std::fprintf(stderr, protocol == Protocol::deviceEmulator ? "Device Emulator GSM AT channel %u: %.*s\n" :
                            protocol == Protocol::tiPmux ? "Tungsten W GSM AT channel %u: %.*s\n" :
                            "Treo GSM AT dlci %u: %.*s\n",
                            channel, static_cast<int>(command.size()), command.data());
    const auto first = command.find_first_not_of(' ');
    if (first == command.npos) return;
    command = command.substr(first, command.find_last_not_of(' ') - first + 1);
    std::string wavecomCommand;
    if (protocol == Protocol::wavecom) {
        wavecomCommand.assign(command);
        bool quoted = false;
        for (char& character : wavecomCommand) {
            if (character == '"') quoted = !quoted;
            else if (!quoted && character >= 'a' && character <= 'z') character -= 'a' - 'A';
        }
        command = wavecomCommand;
        // Characters before AT are skipped, like the "+++" a guest sends to leave a data call
        // that has already ended.
        if (const auto at = command.find("AT"); at != command.npos) command.remove_prefix(at);
    }
    if (!StartsWith(command, "AT")) return;
    command.remove_prefix(2);
    if (protocol == Protocol::wavecom) {
        constexpr std::string_view dataSetup = "+WSST=15,15;";
        if (StartsWith(command, "+WSST=15,15;DT*99")) command.remove_prefix(dataSetup.size());
        const bool notify = command.find("+WIND=255") != command.npos;
        const bool startMux = command.find("+WMUX=1") != command.npos;
        if (command.find(';') != command.npos && command.front() != 'D') {
            const bool updateRegistration = command.find("+CREG=") != command.npos;
            const bool updatePacketRegistration = command.find("+CGREG=") != command.npos;
            while (!command.empty()) {
                const auto end = command.find(';');
                if (!ApplySetting(command.substr(0, end))) {
                    Text(channel, "\r\nERROR\r\n");
                    return;
                }
                if (end == command.npos) break;
                command.remove_prefix(end + 1);
            }
            Result(channel);
            multiplexed |= startMux;
            if (notify) {
                Text(channel, simInserted ? "\r\n+WIND: 1\r\n" : "\r\n+WIND: 0\r\n");
            }
            if (registered && registrationMode && updateRegistration)
                Text(channel, "\r\n+CREG: 1\r\n");
            if (registered && packetRegistrationMode && updatePacketRegistration)
                Text(channel, "\r\n+CGREG: 1\r\n");
            return;
        }
        if (command == "+STSF?") {
            Result(channel, "+STSF: 0");
            return;
        }
        // The phone app's Mute: the uplink carries silence until it's turned off or the call ends.
        if (command == "+CMUT=0" || command == "+CMUT=1") {
            muted = command.back() == '1';
            Result(channel);
            return;
        }
        if (command == "+CMUT?") {
            Result(channel, muted ? "+CMUT: 1" : "+CMUT: 0");
            return;
        }
        if (command == "+COPS=0") {
            registered = functionality == 1 && simInserted;
            Result(channel);
            if (registered && registrationMode) Text(channel, "\r\n+CREG: 1\r\n");
            return;
        }
        if (command == "+CPOF") {
            registered = attached = false;
            functionality = 0;
            HangUp();
            EndCall(true);
            Result(channel);
            return;
        }
        if (command == "+CGMI" || command == "I") {
            Result(channel, "WAVECOM MODEM");
            return;
        }
        if (command == "+CGMM" || command == "+CGMR") {
            Result(channel, command == "+CGMM" ? "900P" : "430b");
            return;
        }
    }
    if (protocol == Protocol::deviceEmulator) {
        if (command == "+CGATT=0;+CFUN=0") {
            attached = false;
            command = "+CFUN=0";
        } else if (StartsWith(command, "+CMMS=1;+CMGS=")) {
            command.remove_prefix(8);
        } else if (command == "+CPMS=\"SM\",\"SM\",") {
            command = "+CPMS=\"SM\",\"SM\",\"SM\"";
        } else if (command == "+CIND?") {
            Result(channel, "+CIND: 5," + std::to_string(registered ? signal * 5 / 31 : 0) +
                ",0,0," + std::to_string(registered) + ",0,1,0,0,0,0,0");
            return;
        } else if (command == "+COPS=0" || command == "+CNMA" || command == "+CMMS=1" ||
                   (StartsWith(command, "+CLVL=") && command.size() == 7 &&
                    command.back() >= '0' && command.back() <= '7')) {
            Result(channel);
            return;
        } else if (command == "+CMUT?") {
            Result(channel, "+CMUT: 0");
            return;
        } else if (command == "+CNUM") {
            Result(channel, "+CNUM: ,\"" + std::string(LocalNumber()) + "\",145");
            return;
        } else if (command == "+CSMS?;+CPMS?") {
            const auto used = std::count_if(inbox.begin(), inbox.end(), [](const auto& pdu) { return !pdu.empty(); });
            const auto storage = "\"SM\"," + std::to_string(used) + ",20";
            Result(channel, "+CSMS: 0,1,1,1\r\n+CPMS: " + storage + "," + storage + "," + storage);
            return;
        } else if (StartsWith(command, "+CRSM=")) {
            Result(channel, "+CRSM: 148,4");
            return;
        } else if (StartsWith(command, "+COPS=3,") && command.size() == 16 &&
                   command.substr(9) == ";+COPS?" && command[8] >= '0' && command[8] <= '2') {
            operatorFormat = command[8] - '0';
            command = "+COPS?";
        }
    }
    if (!command.empty() && command.front() == '+' && command.find(';') != command.npos) {
        // One final result for a semicolon-separated sequence of AT state changes.
        while (!command.empty()) {
            const auto end = command.find(';');
            if (!ApplySetting(command.substr(0, end))) {
                Text(channel, "\r\nERROR\r\n");
                return;
            }
            if (end == command.npos) break;
            command.remove_prefix(end + 1);
        }
        Result(channel);
        return;
    }
    const bool netPad = protocol == Protocol::netPad;
    const bool ti = protocol == Protocol::tiPmux;
    const bool packetContext = netPad || protocol == Protocol::wavecom || ti;
    if (ti && command == "%PMUX=1" && !multiplexed) {
        // MuxMgr compares the full echo and result before sending a frame.
        Text(channel, "AT%PMUX=1\r\r\nOK\r\n");
        multiplexed = true;
        open[0] = true;
        statusChannel = 2;
    } else if (ti && (command == "E0V1;+CMEE=1;%RST=1" || command == "E0V1;+CMEE=1")) {
        echo = false;
        Result(channel);
    } else if (ti && command == "%NRG?") {
        Result(channel, registered ? "%NRG: 0,0,0" : "%NRG: 0,0,2");
    } else if (ti && command == "+CGREG?") {
        Result(channel, TiPacketRegistration(true));
    } else if (ti && command == "+CGQREQ?") {
        Result(channel, "+CGQREQ: 1,0,0,0,0,0");
    } else if (ti && command == "+CGQMIN?") {
        Result(channel, "+CGQMIN: 1,0,0,0,0,0");
    } else if (ti && command == "+CGSMS?") {
        Result(channel, "+CGSMS: " + std::to_string(tiSmsService));
    } else if (ti && command == "+CGSMS=?") {
        Result(channel, "+CGSMS: (0-3)");
    } else if (ti && command == "+CLVL?") {
        Result(channel, "+CLVL: 5");
    } else if (ti && command == "+CMUT?") {
        Result(channel, muted ? "+CMUT: 1" : "+CMUT: 0");
    } else if (ti && command == "+CCFC=0,2,,,1") {
        Result(channel, "+CCFC: 0,1");
    } else if (ti && command == "+CNUM") {
        Result(channel, "+CNUM: ,\"" + std::string(LocalNumber()) + "\",145");
    } else if (ti && StartsWith(command, "%SATC=1,")) {
        // The terminal profile is accepted. The virtual SIM has no proactive commands.
        Result(channel);
    } else if (ti && StartsWith(command, "%SAT")) {
        Text(channel, "\r\nERROR\r\n");
    } else if (ti && (StartsWith(command, "%RST=") || StartsWith(command, "%NRG=") ||
                      StartsWith(command, "%SLCK=") || StartsWith(command, "%SNCNT=") ||
                      StartsWith(command, "%CGDQOS="))) {
        Result(channel);
    } else if (ti && (command == "+COPS=0" || command == "+COPS=0,2")) {
        registered = functionality == 1 && simInserted;
        if (command == "+COPS=0,2") operatorFormat = 2;
        statusChannel = channel;
        Result(channel);
        NotifyTiRegistration(channel);
    } else if (netPad && command == "+CMUX=?" && !multiplexed) {
        Result(channel, "+CMUX: (0),(0),(5),(20),(10),(3),(30),(10),(2)");
    } else if (!multiplexed && command == (netPad ? "+CMUX=0,0,5,20,10,3,30,10,2" :
                                                     "+CMUX=0,0,5,31,10,3,30,10")) {
        readyAt = 0;
        Text(channel, "OK\r\n");
        multiplexed = true;
    } else if (command == "E0" || command == "E1") {
        auto& echoSetting = netPad ? channelEcho[channel] : echo;
        echoSetting = command == "E1";
        Result(channel);
    } else if (command == "*MGBAND?") {
        Result(channel, "*MGBAND: " + std::to_string(band));
    } else if (StartsWith(command, "*MGBAND=") && command.size() == 9 &&
               command.back() >= '0' && command.back() <= '9') {
        band = command.back() - '0';
        Result(channel);
    } else if (command == "+CFUN?") {
        Result(channel, "+CFUN: " + std::to_string(functionality));
    } else if (command == "+CFUN=1" || command == "+CFUN=0" || command == "+CFUN=4") {
        functionality = command.back() - '0';
        if (functionality == 1) {
            // BCM reports emergency mode, AT readiness and SIM insertion separately.
            statusChannel = channel;
            if (netPad || protocol == Protocol::wavecom || ti) {
                registered = simInserted;
            } else {
                startup = protocol == Protocol::deviceEmulator ? Startup::Registered : Startup::ModuleReady;
                nextStatusAt = now + 250'000'000;
            }
        } else {
            startup = Startup::None;
            registered = false;
            attached = false;
            HangUp();
            EndCall(true);
        }
        Result(channel);
        if (ti && functionality == 1) NotifyTiRegistration(channel);
        if (protocol == Protocol::wavecom && functionality == 1) {
            Text(channel, "\r\n+WIND: 4\r\n");
            if (registered && registrationMode) Text(channel, "\r\n+CREG: 1\r\n");
            if (registered && packetRegistrationMode) Text(channel, "\r\n+CGREG: 1\r\n");
        }
    } else if (command == "+CPIN?") {
        Result(channel, simInserted ? "+CPIN: READY" : "+CPIN: SIM PIN not inserted");
    } else if (command == "+CIMI") {
        if (simInserted) Result(channel, VirtualSim::imsi);
        else Text(channel, "\r\n+CME ERROR: 10\r\n");
    } else if (command == "*MICID?") {
        if (simInserted) Result(channel, std::string("*MICID: ") + std::string(VirtualSim::iccid));
        else Text(channel, "\r\n+CME ERROR: 10\r\n");
    } else if (command == "+CGMI" || command == "I") {
        Result(channel, netPad ? "Frond" : "Broadcom");
    } else if (command == "+CGMM") {
        Result(channel, netPad ? "GSM modem" : "BCM2132");
    } else if (command == "+CGMR") {
        Result(channel, netPad ? "Revision: 1.0" : "01.71");
    } else if (command == "+CGSN") {
        Result(channel, "000000000000000");
    } else if (command == "+CREG?" || command == "+CGREG?") {
        const bool packet = command == "+CGREG?";
        const unsigned mode = packet ? packetRegistrationMode : registrationMode;
        Result(channel, std::string(packet ? "+CGREG: " : "+CREG: ") +
            std::to_string(mode) + (registered ? ",1" : functionality == 1 ? ",2" : ",0") +
            (registered && mode == 2 ? ",\"0001\",\"0001\"" : ""));
    } else if (command == "*MQSPN") {
        Result(channel, "*MQSPN: \"" + std::string(VirtualSim::operatorName) + "\"");
    } else if (command == "*MSALS?") {
        Result(channel, "*MSALS: 0");
    } else if (command == "*MSALS=0") {
        Result(channel);
    } else if (protocol == Protocol::treo680 && command == "*MQSC?") {
        Result(channel, simInserted ? "*MQSC: 1" : "*MQSC: 0");
    } else if (protocol == Protocol::treo680 && command == "*MQPIN") {
        Result(channel, "*MQPIN: 3,10,3,10");
    } else if (command == "*MSNU?") {
        Result(channel, "*MSNU: 1,\"" + std::string(LocalNumber()) + "\",145");
    } else if (command == "+CLIP?") {
        Result(channel, callerIdEnabled ? "+CLIP: 1,1" : "+CLIP: 0,1");
    } else if (command == "+CSCA?") {
        Result(channel, "+CSCA: \"+12025550100\",145");
    } else if (command == "+CPBS?") {
        Result(channel, "+CPBS: \"" + std::string(phoneBook) + "\",0,20");
    } else if (StartsWith(command, "+CRSM=242,")) {
        Result(channel, "+CRSM: 148,4");
    } else if (command == "+CPBR=?") {
        Result(channel, "+CPBR: (1-20),20,14");
    } else if (command == "+CMGF?" || command == "+CMGF=?") {
        Result(channel, "+CMGF: 0");
    } else if (command == "+CNMI?") {
        Result(channel, smsDirect ? "+CNMI: 2,2,0,0,0" : "+CNMI: 2,0,0,0,0");
    } else if (ti && command == "+CPMS=?") {
        Result(channel, "+CPMS: (\"SM\"),(\"SM\"),(\"SM\")");
    } else if (ti && command == "+CPMS=\"SM\"") {
        const auto used = std::count_if(inbox.begin(), inbox.end(), [](const auto& pdu) { return !pdu.empty(); });
        const auto storage = std::to_string(used) + ",20";
        Result(channel, "+CPMS: " + storage + "," + storage + "," + storage);
    } else if (command == "+CPMS?" || command == "+CPMS=\"SM\",\"SM\",\"SM\"") {
        const auto used = std::count_if(inbox.begin(), inbox.end(), [](const auto& pdu) { return !pdu.empty(); });
        const auto storage = "\"SM\"," + std::to_string(used) + ",20";
        Result(channel, "+CPMS: " + storage + "," + storage + "," + storage);
    } else if (SmsCommand(channel, command)) {
        return;
    } else if (StartsWith(command, "+COPS=3,") && command.size() == 9 &&
               command.back() >= '0' && command.back() <= '2') {
        operatorFormat = command.back() - '0';
        Result(channel);
    } else if (command == "+COPS?") {
        // The Treo 680 reads up to six digits for the network code and counts quotes against that limit.
        if (registered && protocol == Protocol::treo680 && operatorFormat == 2) {
            Result(channel, "+COPS: 0,2," + std::string(VirtualSim::operatorCode));
            return;
        }
        const auto name = operatorFormat == 2 ? VirtualSim::operatorCode : VirtualSim::operatorName;
        Result(channel, registered ? "+COPS: 0," + std::to_string(operatorFormat) + ",\"" +
            std::string(name) + "\"" : "+COPS: 0");
    } else if (command == "+COPS=?") {
        Result(channel, "+COPS: (2,\"Frond\",\"Frond\",\"00101\")");
    } else if (command == "+CSQ") {
        Result(channel, functionality == 1 ? "+CSQ: " + std::to_string(signal) + ",0" : "+CSQ: 99,99");
    } else if (command == "+CGATT?") {
        Result(channel, attached ? "+CGATT: 1" : "+CGATT: 0");
    } else if (command == "+CGATT=0" || command == "+CGATT=1") {
        attached = functionality == 1 && command.back() == '1' && (!netPad || registered);
        if (packetContext && !attached) HangUp();
        Result(channel);
    } else if (packetContext && command == "+CGACT?") {
        Result(channel, dataChannel ? "+CGACT: 1,1" : "+CGACT: 1,0");
    } else if (ti && command == "+CGPADDR=1") {
        Result(channel, dataChannel ? "+CGPADDR: 1,10.0.2.15" : "+CGPADDR: 1,0.0.0.0");
    } else if (packetContext && (command == "+CGACT=0,1" || (ti && command == "+CGACT=0"))) {
        HangUp();
        Result(channel);
    } else if (command == "+CGDCONT?") {
        if (netPad && apn.empty()) Result(channel);
        else Result(channel, "+CGDCONT: 1,\"IP\",\"" + apn + "\",\"0.0.0.0\",0,0");
    } else if (netPad && StartsWith(command, "+CGDCONT=1,,\"") && command.back() == '"') {
        auto value = command.substr(std::string_view("+CGDCONT=1,,\"").size());
        if (value.empty() || value.find('"') != value.size() - 1) {
            Text(channel, "\r\nERROR\r\n");
            return;
        }
        value.remove_suffix(1);
        apn = value;
        Result(channel);
    } else if (StartsWith(command, "+CGDCONT=1,\"IP\",\"")) {
        auto value = command.substr(std::string_view("+CGDCONT=1,\"IP\",\"").size());
        apn = value.substr(0, value.find('"'));
        Result(channel);
    } else if ((channel || protocol == Protocol::wavecom) && (StartsWith(command, "D*99") || StartsWith(command, "DT*99") || StartsWith(command, "+CGDATA="))) {
        if (!registered || !ppp || dataChannel || (netPad && (!attached || apn.empty()))) {
            Text(channel, "\r\nNO CARRIER\r\n");
            return;
        }
        attached = true;
        dataChannel = channel ? channel : rawDataChannel;
        Text(channel, "\r\nCONNECT\r\n");
        WavecomCarrier(true);
        ppp->Answer(now);
        nextNetworkPoll = now;
        if (ti && packetRegistrationMode == 3 && statusChannel != channel)
            Text(statusChannel, "\r\n" + TiPacketRegistration(false) + "\r\n");
    } else if (protocol == Protocol::wavecom && CircuitDataDial(command)) {
        // GSM circuit data (the Treo 180's only data bearer): any number reaches the network's
        // dial-up PPP. CONNECT comes once the call is set up.
        if (!registered || !ppp || dataChannel || circuitConnectAt || call != Call::Idle) {
            Text(channel, "\r\nNO CARRIER\r\n");
            return;
        }
        circuitConnectAt = now + circuitCallSetup;
        circuitChannel = channel;
        if (trace) std::fprintf(stderr, "Treo GSM circuit data call\n");
    } else if (CallCommand(channel, command, now)) {
        return;
    } else if ((command == "O" || command == "O0") && onlineCommand) {
        onlineCommand = false;
        lastDataByteAt = now;
        Text(channel, "\r\nCONNECT 9600\r\n");
        return;
    } else if (command == "H" || command == "H0") {
        HangUp();
        Result(channel);
    } else if (command.empty() || command == "Z" || command == "&F" ||
               command == "V1" || command == "Q0" || StartsWith(command, "+CMEE=") || ApplySetting(command)) {
        Result(channel);
    } else {
        Text(channel, "\r\nERROR\r\n");
    }
}

bool GsmModem::SetMessagingRouter(std::shared_ptr<MessagingRouter> router, std::string_view number,
                                    MessagingCapabilities capabilities) {
    if (!router) {
        messaging.reset();
        messagingNumber.clear();
        messagingCapabilities = {};
        return true;
    }
    auto canonical = MessagingRouter::CanonicalNumber(number);
    if (canonical.empty() || !router->Configure(canonical, capabilities)) return false;
    messaging = std::move(router);
    messagingNumber = std::move(canonical);
    messagingCapabilities = capabilities;
    return true;
}

std::string_view GsmModem::LocalNumber() const {
    if (messaging) return messagingNumber;
    return link ? link->Line() : VirtualSim::number;
}

std::string GsmModem::IncomingSmsHex(const std::vector<uint8_t>& pdu) const {
    auto hex = SmsHex(pdu);
    // The stock TI decoder skips two bytes for an empty SMSC, even when the PDU has only one.
    if (protocol == Protocol::tiPmux) hex.replace(0, 2, "07912120550501F0");  // +12025550100
    return hex;
}

bool GsmModem::SmsCommand(unsigned channel, std::string_view command) {
    if (StartsWith(command, "+CMGS=")) {
        const auto length = Number(command.substr(6));
        if (!registered || !length || length > 175) {
            Text(channel, "\r\n+CMS ERROR: 304\r\n");
        } else {
            smsLength[channel] = length;
            Text(channel, "\r\n> ");
        }
        return true;
    }
    if (protocol == Protocol::tiPmux && (command == "+CMGL=0" || command == "+CMGL=4")) {
        for (size_t i = 0; i < inbox.size(); ++i) {
            const auto& pdu = inbox[i];
            if (!pdu.empty())
                Text(channel, "\r\n+CMGL: " + std::to_string(i + 1) + ",0,," + std::to_string(pdu.size() - 1) +
                              "\r\n" + IncomingSmsHex(pdu) + "\r\n");
        }
        Result(channel);
        return true;
    }
    const bool read = StartsWith(command, "+CMGR=");
    if (!read && !StartsWith(command, "+CMGD=")) return false;
    const auto index = Number(command.substr(6));
    if (!index || index > inbox.size() || inbox[index - 1].empty()) {
        Text(channel, "\r\n+CMS ERROR: 321\r\n");
        return true;
    }
    auto& pdu = inbox[index - 1];
    if (read) {
        Result(channel, "+CMGR: 0,," + std::to_string(pdu.size() - 1) + "\r\n" + IncomingSmsHex(pdu));
    } else {
        pdu.clear();
        Result(channel);
    }
    return true;
}

void GsmModem::SmsByte(unsigned channel, uint8_t byte, uint64_t now) {
    auto& text = lines[channel];
    if (byte == 0x1a) {
        const auto sms = MakeSmsDeliver(text, smsLength[channel], LocalNumber());
        using RouteResult = MessagingRouter::Result;
        auto route = RouteResult::UnknownNumber;
        if (sms && messaging)
            route = messagingCapabilities.sms ? messaging->Submit(sms->destination, MessageKind::Sms, sms->deliver)
                                              : RouteResult::Unavailable;
        if (route == RouteResult::Accepted ||
            (route == RouteResult::UnknownNumber && sms && link && MatchesNumber(sms->destination, link->PeerLine()) &&
             link->Send(CellularSignal::Sms, sms->deliver))) {
            Result(channel, "+CMGS: " + std::to_string(messageReference++ & 0xff));
            // Give the submission reply time to drain before an immediate local echo.
            if (protocol == Protocol::tiPmux) nextPeerPoll = now + 250'000'000;
        } else {
            Text(channel, "\r\n+CMS ERROR: 330\r\n");
        }
    } else if (byte == 0x1b) {
        Result(channel);
    } else {
        if (text.size() <= 352 && ((byte >= '0' && byte <= '9') ||
            (byte >= 'A' && byte <= 'F') || (byte >= 'a' && byte <= 'f')))
            text += static_cast<char>(byte);
        return;
    }
    smsLength[channel] = 0;
    text.clear();
}

bool GsmModem::PollPeer(uint64_t now) {
    if (IoPaused() || (!link && !messaging) || now < nextPeerPoll) return false;
    nextPeerPoll = now + 10'000'000;
    bool notify = false;
    if (messaging && registered && multiplexed && open[0] && statusChannel && open[statusChannel] &&
        statusChannel != dataChannel && now >= nextMessagePoll) {
        nextMessagePoll = now + messaging->PollInterval();
        for (unsigned i = 0; i < 32; ++i) {
            auto delivery = messaging->Pending(messagingNumber);
            if (!delivery || !CanAcceptSms(delivery->pdu) ||
                !messaging->Acknowledge(messagingNumber, delivery->id)) break;
            // The guest thread owns the receive buffer between reserving and filling it.
            notify |= PollMessage({CellularSignal::Sms, std::move(delivery->pdu)}, now);
        }
    }
    CellularPacket packet;
    for (unsigned i = 0; link && i < 32 && link->Receive(packet); ++i)
        if (registered && (packet.signal != CellularSignal::Sms || !messaging || messagingCapabilities.sms))
            notify |= PollMessage(packet, now);
    if ((call == Call::Incoming || call == Call::Outgoing) && callDeadline && now >= callDeadline) {
        EndCall(true);
        Text(statusChannel, "\r\nNO CARRIER\r\n");
        notify = true;
    } else if (call == Call::Incoming && now >= nextRing) {
        Ring(now);
        notify = true;
    }
    return notify;
}

bool GsmModem::CanAcceptSms(const std::vector<uint8_t>& pdu) const {
    if (pdu.size() < 12 || pdu.size() > 176 || pdu.front()) return false;
    if (smsDirect) return out.size() < 64 * 1024;
    return std::any_of(inbox.begin(), inbox.end(), [](const auto& slot) { return slot.empty(); });
}

bool GsmModem::PollMessage(const CellularPacket& packet, uint64_t now) {
    if (trace && packet.signal != CellularSignal::Voice)
        std::fprintf(stderr, "%s GSM peer event %u\n", protocol == Protocol::deviceEmulator ? "Device Emulator" :
                     protocol == Protocol::tiPmux ? "Tungsten W" : "Treo",
                     static_cast<unsigned>(packet.signal));
    switch (packet.signal) {
        case CellularSignal::Sms: {
            if (!CanAcceptSms(packet.data)) return false;
            if (smsDirect) {
                Text(statusChannel, "\r\n+CMT: ," + std::to_string(packet.data.size() - 1) +
                                     "\r\n" + IncomingSmsHex(packet.data) + "\r\n");
            } else {
                const auto slot = std::find_if(inbox.begin(), inbox.end(), [](const auto& pdu) { return pdu.empty(); });
                if (slot == inbox.end()) return false;
                *slot = packet.data;
                Text(statusChannel, "\r\n+CMTI: \"SM\"," + std::to_string(slot - inbox.begin() + 1) + "\r\n");
            }
            return true;
        }
        case CellularSignal::Call:
            if (call != Call::Idle) {
                link->Send(CellularSignal::HangUp);
                return false;
            }
            call = Call::Incoming;
            incomingCall = true;
            muted = false;  // a Mute set while idle doesn't carry into the call
            peerCall = true;
            callDeadline = now + 30'000'000'000;
            CallStatus(6);
            Ring(now);
            return true;
        case CellularSignal::Answer:
            if (call != Call::Outgoing) return false;
            call = Call::Active;
            CallStatus(3);
            // CONNECT delivers the Phone app's call-complete event.
            Text(statusChannel, "\r\nCONNECT\r\n");
            return true;
        case CellularSignal::HangUp:
            if (call == Call::Idle) return false;
            EndCall(false);
            Text(statusChannel, "\r\nNO CARRIER\r\n");
            return true;
        case CellularSignal::Voice:
            if (call != Call::Active || packet.data.size() != voiceRate / 25) return false;
            // Keep at most 100 ms of voice. A late packet should not hold up later samples.
            while (voiceReceive.size() > voiceRate * 8 / 100) voiceReceive.pop_front();
            for (size_t i = 0; i < packet.data.size(); i += 2)
                voiceReceive.push_back(static_cast<int16_t>(packet.data[i] | (packet.data[i + 1] << 8)));
            return false;
    }
    return false;
}

std::string GsmModem::DescribeCall() const {
    const bool deviceEmulator = protocol == Protocol::deviceEmulator;
    const int state = call == Call::Active ? 0 : call == Call::Outgoing ? (deviceEmulator ? 3 : 2) : 4;
    return "+CLCC: 1," + std::to_string(incomingCall) + "," + std::to_string(state) +
           ",0,0,\"" + std::string(link->PeerLine()) + "\",145" + (deviceEmulator ? ",\"\",0" : "");
}

void GsmModem::Ring(uint64_t now) {
    Text(statusChannel, protocol == Protocol::deviceEmulator ? "\r\n+CRING: VOICE\r\n" : "\r\nRING\r\n");
    if (callerIdEnabled) {
        const auto clip = "\r\n+CLIP: \"" + std::string(link->PeerLine()) + "\",145";
        Text(statusChannel, clip + (protocol == Protocol::deviceEmulator ? ",,,,0\r\n" : "\r\n"));
    }
    nextRing = now + 3'000'000'000;
}

void GsmModem::CallStatus(unsigned state, std::string_view number) {
    if (protocol == Protocol::wavecom) {
        if (state == 1 || state == 6) Text(statusChannel, "\r\n+WIND: 5,1\r\n");
        if (state == 0) Text(statusChannel, "\r\n+WIND: 6,1\r\n");
        return;
    }
    if (!callMonitoring || !registered) return;
    // The modem includes the dialled number on setup and the cause on release.
    if (protocol == Protocol::deviceEmulator) {
        if (state == 8) return;
        if (state == 6 && link) number = link->PeerLine();
        auto status = "\r\n*ECAV: 1," + std::to_string(state) + ",1";
        if (state == 0) status += ",08,016";
        if (!number.empty())
            status += ",,,\"" + std::string(number) + (number.front() == '+' ? "\",145" : "\",129");
        Text(statusChannel, status + "\r\n");
        return;
    }
    auto status = "\r\n*MCAM: 1," + std::to_string(state) + ",1,,";
    if (!number.empty()) {
        const bool international = number.front() == '+';
        if (international) number.remove_prefix(1);
        status += ',';
        status += number;
        status += international ? ",145" : ",129";
    } else if (state == 8) {
        status += "16";
    }
    Text(statusChannel, status + "\r\n");
}

void GsmModem::EndCall(bool tellPeer) {
    if (call == Call::Idle) return;
    if (tellPeer) DisconnectPeer();
    else peerCall = false;
    CallStatus(8);
    CallStatus(0);
    call = Call::Idle;
    incomingCall = false;
    callDeadline = 0;
    muted = false;
    voiceTransmit.clear();
    voiceReceive.clear();
}

void GsmModem::DisconnectPeer() {
    if (!peerCall) return;
    peerCall = false;
    link->Send(CellularSignal::HangUp);
}

void GsmModem::SendVoice(int16_t sample) {
    if (IoPaused() || !VoiceActive()) return;
    if (muted) sample = 0;
    voiceTransmit.push_back(static_cast<uint8_t>(sample));
    voiceTransmit.push_back(static_cast<uint8_t>(static_cast<uint16_t>(sample) >> 8));
    // 20 ms of 8 kHz mono, low byte first.
    if (voiceTransmit.size() == voiceRate / 25) {
        link->Send(CellularSignal::Voice, voiceTransmit);
        voiceTransmit.clear();
    }
}

int16_t GsmModem::ReceiveVoice() {
    if (IoPaused() || voiceReceive.empty()) return 0;
    const auto sample = voiceReceive.front();
    voiceReceive.pop_front();
    return sample;
}

bool GsmModem::CallCommand(unsigned channel, std::string_view command, uint64_t now) {
    if (command == "+CLCC") {
        Result(channel, call == Call::Idle ? std::string{} : DescribeCall());
    } else if (command == "*MPCM?") {
        Result(channel, "*MPCM: " + std::to_string(pcmMode));
    } else if (StartsWith(command, "*MPCM=") && command.size() == 7 &&
               command.back() >= '0' && command.back() <= '9') {
        pcmMode = command.back() - '0';
        Result(channel);
    } else if (command == "+CPAS") {
        Result(channel, call == Call::Idle ? "+CPAS: 0" :
                        call == Call::Incoming ? "+CPAS: 3" : "+CPAS: 4");
    } else if (command == "H" || command == "H0" || command == "+CHUP" ||
               (protocol == Protocol::deviceEmulator && command == "*EVH")) {
        if (call == Call::Idle && (command == "H" || command == "H0")) return false;
        EndCall(true);
        Result(channel);
    } else if (command == "A" || (protocol == Protocol::deviceEmulator && command == "*EVA")) {
        if (call == Call::Incoming && link->Send(CellularSignal::Answer)) {
            call = Call::Active;
            Result(channel);
            CallStatus(3);
        } else {
            Text(channel, "\r\nNO CARRIER\r\n");
        }
    } else if (StartsWith(command, "D") && command.size() > 1 && command.back() == ';') {
        command.remove_prefix(1);
        command.remove_suffix(1);
        if (registered && call == Call::Idle && link && MatchesNumber(command, link->PeerLine()) &&
            link->Send(CellularSignal::Call)) {
            call = Call::Outgoing;
            incomingCall = false;
            muted = false;
            peerCall = true;
            callDeadline = now + 30'000'000'000;
            if (trace) std::fprintf(stderr, "Treo GSM dialling the local peer\n");
            if (protocol == Protocol::deviceEmulator) {
                Result(channel);
                CallStatus(1, command);
                CallStatus(2);
            } else {
                CallStatus(1, command);
                Result(channel);
            }
        } else {
            Text(channel, "\r\nNO CARRIER\r\n");
        }
    } else {
        return false;
    }
    return true;
}

void GsmModem::EscapeByte(uint8_t byte, uint64_t now) {
    // Each '+' follows the one before within the guard time, the first after a guard time of quiet.
    const uint64_t quiet = now - lastDataByteAt;
    if (byte == '+' && escapePluses < 3 && (escapePluses ? quiet < escapeGuard : quiet >= escapeGuard))
        escapePluses++;
    else
        escapePluses = 0;
    lastDataByteAt = now;
    escapeAt = escapePluses == 3 ? now + escapeGuard : 0;
}

void GsmModem::HangUp() {
    ClearEscape();
    if (!dataChannel) return;
    WavecomCarrier(false);
    ppp->HangUp();
    dataChannel = 0;
}

}
