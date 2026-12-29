#include "CdmaModem.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <utility>

#include "modem/PppServer.h"

namespace frondRadio {

namespace {
constexpr uint8_t control = 0xfa, flag = 0x7e, escape = 0x7d;

uint16_t UpdateFcs(uint16_t fcs, uint8_t byte) {
    fcs ^= byte;
    for (unsigned bit = 0; bit < 8; ++bit)
        fcs = (fcs >> 1) ^ ((fcs & 1) ? 0x8408 : 0);
    return fcs;
}

uint16_t Fcs(const uint8_t* bytes, size_t size) {
    uint16_t fcs = 0xffff;
    for (size_t i = 0; i < size; ++i) fcs = UpdateFcs(fcs, bytes[i]);
    return fcs;
}

void Trace(const char* direction, const uint8_t* bytes, size_t size) {
    std::fprintf(stderr, "Treo CDMA %s", direction);
    for (size_t i = 0; i < size; ++i) std::fprintf(stderr, " %02x", unsigned(bytes[i]));
    std::fputc('\n', stderr);
}
}

CdmaModem::CdmaModem(std::unique_ptr<frondNet::IpNetwork> network, Protocol protocol)
    : protocol(protocol), network(std::move(network)) {
    if (this->network)
        ppp = std::make_unique<frondModem::PppServer>(*this->network,
            frondModem::PppServer::Options{.loginPrompt = false});
    if (protocol == Protocol::treo300) Treo300FactoryProfiles();
}

CdmaModem::~CdmaModem() = default;

void CdmaModem::SetPower(bool enabled, uint64_t) {
    if (powered == enabled) return;
    powered = enabled;
    testCallActive = online = dataActive = escaped = dropping = false;
    line.clear();
    frame.clear();
    treo300EventSequence = 0;
    treo300Provisioning = false;
    treo300ProfileQueries = 0;
    treo300CallResult = 0;
    treo300CallAt = treo300ConnectAt = 0;
    voiceEcho.clear();
    echoing = false;
    out.clear();
    dataOut.clear();
    if (ppp) ppp->HangUp();
    if (trace) std::fprintf(stderr, "Treo CDMA power %u\n", enabled);
}

void CdmaModem::RestoreLinks() {
    voiceEcho.clear();
    echoing = false;
    if (dataActive) {
        dataOut.clear();
        DisconnectData();
    } else if (ppp) {
        // A loaded idle state can replace a live host connection.
        ppp->HangUp();
    }
}

void CdmaModem::BeforeReset() {
    if (!IoPaused()) RestoreLinks();
}

int CdmaModem::Read() {
    if (out.empty() || IoPaused()) return -1;
    const uint8_t byte = out.front();
    out.pop_front();
    return byte;
}

int CdmaModem::ReadData() {
    if (dataOut.empty() || IoPaused()) return -1;
    const uint8_t byte = dataOut.front();
    dataOut.pop_front();
    return byte;
}

void CdmaModem::ReceiveData(uint8_t byte, uint64_t now) {
    if (!powered || IoPaused()) return;
    if (treo300ConnectAt) {
        // Any character while the call is being set up abandons the dial.
        treo300ConnectAt = 0;
        Text("\r\nNO CARRIER\r\n");
        return;
    }
    if (!dataActive) {
        AtByte(byte, now);
        return;
    }
    // The Centro discards the rest of the USB transfer containing CONNECT.
    if (protocol == Protocol::centro && ppp->GetPhase() == frondModem::PppServer::Phase::Idle) {
        if (byte != 0x7e) return;
        ppp->Answer(now);
    }
    const bool up = ppp->IpcpOpen();
    ppp->FromModem(&byte, 1, now);
    if (!up && ppp->IpcpOpen()) {
        if (trace) std::fprintf(stderr, "Treo CDMA IPCP open\n");
        if (protocol == Protocol::treo700p) DataStatus(6);
        if (protocol == Protocol::centro) DataStatus(9);
    }
}

void CdmaModem::Receive(uint8_t byte, uint64_t now) {
    const bool treo300 = protocol == Protocol::treo300;
    if (!powered || IoPaused() || (frame.empty() && byte != (treo300 ? 0xc8 : control))) return;
    if (byte == flag) {
        if (!dropping && !escaped && frame.size() >= 8 && Fcs(frame.data(), frame.size()) == 0xf0b8) {
            if (treo300) Treo300Command(frame.data(), frame.size() - 2, now);
            else Command(frame.data() + 3, frame.size() - 5);
        }
        frame.clear();
        escaped = dropping = false;
        return;
    }
    if (dropping) return;
    if (!escaped && byte == escape) {
        escaped = true;
        return;
    }
    if (frame.size() == MaxFrame()) {
        dropping = true;
        return;
    }
    frame.push_back(escaped ? byte ^ 0x20 : byte);
    escaped = false;
}

void CdmaModem::Service(uint64_t now) {
    if (IoPaused()) return;
    if (treo300CallAt && now >= treo300CallAt) {
        Treo300CallEvent(treo300CallResult == 1 ? 3 : 2, treo300CallResult == 1 ? 0 : 4);
        treo300CallAt = 0;
        if (treo300CallResult == 2) treo300CallResult = 0;
    }
    if (treo300ConnectAt && now >= treo300ConnectAt) {
        treo300ConnectAt = 0;
        ConnectData(now);
    }
    if (!dataActive) return;
    if (now >= nextNetworkPoll) {
        ppp->Service(now);
        nextNetworkPoll = now + 10'000'000;
    }
    uint8_t bytes[256];
    const auto count = ppp->ToModem(bytes, std::min(sizeof(bytes), maxOutput - dataOut.size()), now);
    dataOut.insert(dataOut.end(), bytes, bytes + count);
    if (!ppp->Carrier(now)) DisconnectData();
}

std::optional<std::string> CdmaModem::DialString(const std::string& line) {
    // Walks the commands of one AT line; D takes the rest of the line as its number.
    std::string text;
    for (char c : line.substr(2))
        if (c != ' ') text.push_back(c);
    size_t i = 0;
    while (i < text.size()) {
        const char c = text[i++];
        if (c == 'D') {
            auto number = text.substr(i);
            if (!number.empty() && (number[0] == 'T' || number[0] == 'P')) number.erase(0, 1);
            if (!number.empty() && number.back() == ';') number.pop_back();
            return number;
        }
        // Extended and vendor commands run to the next ';'.
        if (c == '$' || c == '+' || c == '#' || c == '%' || c == '\\' || c == '*') {
            while (i < text.size() && text[i] != ';') ++i;
            if (i < text.size()) ++i;
            continue;
        }
        if (c == '&' && i < text.size()) ++i;
        if (c == 'S') {
            while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
            if (i < text.size() && (text[i] == '=' || text[i] == '?')) ++i;
        }
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
    }
    return std::nullopt;
}

void CdmaModem::AtByte(uint8_t byte, uint64_t now) {
    if (byte != '\r') {
        if (byte >= 32 && byte <= 126 && line.size() < maxLine)
            line.push_back(byte >= 'a' && byte <= 'z' ? byte - 'a' + 'A' : byte);
        return;
    }
    if (line.size() >= 2 && line.compare(0, 2, "AT") == 0) {
        if (trace) std::fprintf(stderr, "Treo CDMA AT %s\n", line.c_str());
        const auto dial = DialString(line);
        if (dial == "#777") {
            if (protocol == Protocol::treo300 && online && ppp) treo300ConnectAt = now + treo300CallSetup;
            else ConnectData(now);
        } else if (dial) {
            Text("\r\nNO CARRIER\r\n");
        } else {
            Text("\r\nOK\r\n");
        }
    }
    line.clear();
}

bool CdmaModem::PacketDataUp() const {
    return dataActive && ppp && ppp->IpcpOpen();
}

void CdmaModem::Treo300ReportOneX() {
    if (protocol != Protocol::treo300 || !powered) return;
    // The 1x status event carries the base station's protocol revision; NetMaster only
    // dials packet data when it is above 3 (IS-2000 is 6).
    const uint8_t oneX[3]{uint8_t(online ? 6 : 0), 0, 0};
    Treo300Event(0x0701, 0, oneX, sizeof(oneX));
}

void CdmaModem::ConnectData(uint64_t now) {
    if (!online || !ppp) {
        Text("\r\nNO CARRIER\r\n");
        return;
    }
    dataActive = true;
    DataStatus(1);
    Text("\r\nCONNECT\r\n");
    if (protocol != Protocol::centro) ppp->Answer(now);
    nextNetworkPoll = now;
    DataStatus(protocol == Protocol::treo650 ? 3 : 2);
}

void CdmaModem::Text(std::string_view text) {
    if (trace) std::fprintf(stderr, "Treo CDMA reply %.*s\n", int(text.size() - 4), text.data() + 2);
    if (dataOut.size() + text.size() <= maxOutput)
        dataOut.insert(dataOut.end(), text.begin(), text.end());
}

void CdmaModem::DataStatus(uint8_t state) {
    if (protocol == Protocol::treo300) return;
    const uint8_t group = protocol == Protocol::centro ? 0x10 : 0x66;
    // Report interface down before the physical link drops.
    if (!state && protocol == Protocol::treo700p) Send({group, 0, 0, 10, 0, 0});
    if (!state && protocol == Protocol::centro) Send({group, 0, 0, 13, 0, 0});
    Send({group, 0, 0, state, 0, 0});
}

void CdmaModem::SetSignal(uint32_t value) {
    if (value > 31 || signal == value) return;
    signal = value;
    if (online && protocol != Protocol::treo300) ReportSignal();
}

uint8_t CdmaModem::SignalMagnitude() const {
    // The Sprint firmware expects the magnitude of the negative dBm reading.
    return static_cast<uint8_t>(115 - 2 * signal);
}

void CdmaModem::ReportSignal() {
    if (protocol == Protocol::centro) {
        Send({0x15, 0, 0, 12, SignalMagnitude(), 0, 0, 0, uint8_t((signal * 5 + 30) / 31),
              0, 0, 0, 0, 0, 0, 0, 0});
        return;
    }
    Send({0x6b, 0x1c, 0, SignalMagnitude(), 0, 0, 0, 0, 0});
}

void CdmaModem::ServiceStatus(uint8_t kind) {
    uint8_t status[24]{0x65, kind, 0, kind};
    status[6] = online ? 2 : 0;
    Send(status, sizeof(status));
}

void CdmaModem::DisconnectData() {
    if (treo300ConnectAt) {
        treo300ConnectAt = 0;
        Text("\r\nNO CARRIER\r\n");
        return;
    }
    if (!dataActive) return;
    if (ppp) ppp->HangUp();
    dataActive = false;
    DataStatus(0);
    Text("\r\nNO CARRIER\r\n");
}

void CdmaModem::Send(std::initializer_list<uint8_t> bytes) {
    Send(bytes.begin(), bytes.size());
}

void CdmaModem::Send(const uint8_t* bytes, size_t size) {
    if (trace) Trace("send", bytes, size);
    const uint8_t header[] = {control, 0, 0};
    SendFrame(header, sizeof(header), bytes, size);
}

void CdmaModem::SendFrame(const uint8_t* header, size_t headerSize,
                         const uint8_t* bytes, size_t size) {
    if (out.size() + 2 * (size + headerSize + 2) + 2 > maxOutput) return;
    if (protocol == Protocol::treo300) out.push_back(flag);
    uint16_t fcs = Fcs(header, headerSize);
    auto append = [&](uint8_t byte) {
        if (byte == flag || byte == escape) {
            out.push_back(escape);
            byte ^= 0x20;
        }
        out.push_back(byte);
    };
    for (size_t i = 0; i < headerSize; ++i) append(header[i]);
    for (size_t i = 0; i < size; ++i) {
        fcs = UpdateFcs(fcs, bytes[i]);
        append(bytes[i]);
    }
    fcs ^= 0xffff;
    append(static_cast<uint8_t>(fcs));
    append(static_cast<uint8_t>(fcs >> 8));
    out.push_back(flag);
}

void CdmaModem::Treo300Send(uint8_t token, uint8_t sequence, uint16_t group, uint8_t command,
                            const uint8_t* data, size_t size) {
    const uint8_t header[] = {0xc8, token, sequence, uint8_t(group), uint8_t(group >> 8), command};
    if (trace) {
        Trace("send header", header, sizeof(header));
        if (size) Trace("send body", data, size);
    }
    SendFrame(header, sizeof(header), data, size);
}

void CdmaModem::Treo300Event(uint16_t group, uint8_t command, const uint8_t* data, size_t size) {
    Treo300Send(0xff, treo300EventSequence, group, command, data, size);
    // The guest exempts completion notices at 0xef and above from its sequence counter.
    if (command < 0xef) treo300EventSequence = treo300EventSequence >= 254 ? 0 : treo300EventSequence + 1;
}

void CdmaModem::Treo300CallEvent(uint8_t command, uint8_t reason) {
    // The stock call event reader accesses fields through byte 162, including its header.
    const uint8_t call[160]{1, reason};
    Treo300Event(0x0201, command, call, sizeof(call));
}

void CdmaModem::Treo300Command(const uint8_t* bytes, size_t size, uint64_t now) {
    if (trace) Trace("receive", bytes, size);
    const uint16_t group = bytes[3] | (uint16_t(bytes[4]) << 8);
    const uint8_t command = bytes[5];
    if (group == 0x0503 && command == 0 && size == 7) {
        online = bytes[6] != 0;
        if (!online) DisconnectData();
        Treo300Send(bytes[1], bytes[2], 0x0504, command, nullptr, 0);
    } else if (group == 0x0503 && command == 1 && size == 6) {
        // The stock library checks the revision and reads all 154 preference bytes.
        uint8_t preferences[154]{4, 0x0e, 0};
        // The virtual NAM enables packet data through the stock serial driver.
        preferences[7] = preferences[8] = 0xff;
        constexpr std::string_view carrier = "Frond";
        std::copy(carrier.begin(), carrier.end(), preferences + 23);
        constexpr uint8_t lineNumber[]{2, 10, 2, 5, 5, 5, 10, 1, 10, 10};
        preferences[133] = sizeof(lineNumber);
        std::copy(std::begin(lineNumber), std::end(lineNumber), preferences + 134);
        preferences[149] = treo300EventSequence;
        Treo300Send(bytes[1], bytes[2], 0x0504, command, preferences, sizeof(preferences));
    } else if (group == 0x0102 && command == 7 && size == 6) {
        // The service event reports the radio mode, registration and the serving system.
        const uint8_t service[14]{1, 3, uint8_t(online), 0, 0, 0, 0, 0, 1, 0};
        Treo300Event(0x0101, 0x0f, service, sizeof(service));
        Treo300ReportOneX();
    } else if (group == 0x0703) {
        Treo300ProfileCommand(bytes, size);
    } else if (group == 0x0202 && command == 0 && size == 52 && online && bytes[6] <= 32) {
        constexpr std::string_view testLine = "2025550101";
        const bool testCall = bytes[6] == testLine.size() &&
                              std::equal(testLine.begin(), testLine.end(), bytes + 7);
        Treo300CallEvent(0, 0);
        voiceEcho.clear();
        echoing = false;
        treo300CallResult = testCall ? 1 : 2;
        treo300CallAt = now + 350'000'000;
    } else if (group == 0x0202 && command == 2 && size == 6 && treo300CallResult) {
        treo300CallResult = 0;
        treo300CallAt = 0;
        Treo300CallEvent(2, 0);
    } else if (group == 0x0903 && command == 0 && size == 6) {
        const uint8_t nam[]{0, treo300Nam};
        Treo300Send(bytes[1], bytes[2], 0x0904, command, nam, sizeof(nam));
    } else if (group == 0x0902 && online) {
        if (command == 0 && size == 6) {
            treo300Provisioning = true;
        } else if (command == 1 && size == 7 && treo300Provisioning) {
            treo300Provisioning = false;
        } else if (command == 3 && size == 7 && bytes[6] <= 1 && treo300Provisioning) {
            treo300Nam = bytes[6];
        } else if (command == 2 && size == 6 && treo300Provisioning) {
            const uint8_t accepted[]{1, 0};
            Treo300Event(0x0901, 2, accepted, sizeof(accepted));
            return;
        } else {
            return;
        }
        const uint8_t accepted[]{command, 0};
        Treo300Event(0x0901, 0xf0, accepted, sizeof(accepted));
    }
}

namespace {
// Offsets in a stored Treo 300 profile, which follows the radio's profile read reply.
constexpr size_t profileName = 0, profileNaiLength = 16, profileNai = 17, profilePasswordSet = 90,
                 profilePasswordLength = 91, profilePassword = 92, profileService = 155,
                 profileServiceLength = 154, profileDialLength = 177, profileDial = 178,
                 nameSize = 15, naiSize = 72, passwordSize = 16, serviceSize = 22, dialSize = 15;

void PutText(uint8_t* bytes, size_t lengthAt, size_t at, size_t limit, std::string_view text) {
    const auto size = std::min(text.size(), limit);
    bytes[lengthAt] = size;
    std::fill(bytes + at, bytes + at + limit, 0);
    std::copy(text.begin(), text.begin() + size, bytes + at);
}
}

void CdmaModem::Treo300FactoryProfiles() {
    for (auto& profile : treo300Profiles) profile.fill(0);
    treo300ProfileValid.fill(false);
    treo300ProfileLocked.fill(false);
    // Profile 0 reaches the carrier's provisioning server; profile 1 is the ordinary 1x data
    // account. The network takes any NAI and password.
    auto add = [this](size_t index, std::string_view name, std::string_view nai) {
        auto* profile = treo300Profiles[index].data();
        std::copy(name.begin(), name.begin() + std::min(name.size(), nameSize), profile + profileName);
        PutText(profile, profileNaiLength, profileNai, naiSize, nai);
        PutText(profile, profileServiceLength, profileService, serviceSize, name);
        PutText(profile, profileDialLength, profileDial, dialSize, "#777");
        treo300ProfileValid[index] = treo300ProfileLocked[index] = true;
    };
    add(0, "Provisioning", "provisioning@frond.invalid");
    add(1, "Sprint PCS", "2025550100@frond.invalid");
    treo300ActiveProfile = 1;
}

void CdmaModem::Treo300ProfileReply(uint8_t token, uint8_t sequence, uint8_t command,
                                    uint8_t status, uint8_t index) {
    uint8_t reply[2 + treo300ProfileSize]{status, index};
    if (index < treo300ProfileCount)
        std::copy(treo300Profiles[index].begin(), treo300Profiles[index].end(), reply + 2);
    Treo300Send(token, sequence, 0x0704, command, reply, sizeof(reply));
}

void CdmaModem::Treo300ProfileCommand(const uint8_t* bytes, size_t size) {
    const uint8_t token = bytes[1], sequence = bytes[2], command = bytes[5];
    const uint8_t* data = bytes + 6;
    const size_t length = size - 6;
    // Replies carry a status byte first; zero is success, the stock library treats others as
    // radio errors.
    constexpr uint8_t ok = 0, failed = 1;
    auto status = [&](uint8_t value) {
        const uint8_t reply[1]{value};
        Treo300Send(token, sequence, 0x0704, command, reply, sizeof(reply));
    };
    switch (command) {
        case 3: {
            if (length) return;
            if (treo300ProfileQueries < 2) ++treo300ProfileQueries;
            // Validity per profile, then whether one is active and its index, then the names.
            uint8_t list[13 + treo300ProfileCount * nameSize + 6]{};
            for (size_t i = 0; i < treo300ProfileCount; ++i) {
                list[i] = treo300ProfileValid[i];
                if (treo300ProfileValid[i])
                    std::copy_n(treo300Profiles[i].begin() + profileName, nameSize, list + 13 + i * nameSize);
            }
            list[11] = treo300ActiveProfile < treo300ProfileCount && treo300ProfileValid[treo300ActiveProfile];
            list[12] = treo300ActiveProfile;
            Treo300Send(token, sequence, 0x0704, command, list, sizeof(list));
            break;
        }
        case 2:
            if (length != 1) return;
            if (data[0] >= treo300ProfileCount || !treo300ProfileValid[data[0]])
                Treo300ProfileReply(token, sequence, command, failed, data[0]);
            else
                Treo300ProfileReply(token, sequence, command, ok, data[0]);
            break;
        case 0:
        case 1: {
            // Write or copy: the request holds the profile without its name.
            if (length < 96 || data[0] >= treo300ProfileCount) {
                Treo300ProfileReply(token, sequence, command, failed, 0xff);
                return;
            }
            const uint8_t index = data[0];
            auto& profile = treo300Profiles[index];
            if (!treo300ProfileValid[index]) {
                profile.fill(0);
                constexpr std::string_view name = "Temporary";
                std::copy(name.begin(), name.end(), profile.begin() + profileName);
            }
            profile[15] = data[1];
            PutText(profile.data(), profileNaiLength, profileNai, naiSize,
                    std::string_view(reinterpret_cast<const char*>(data + 3), std::min<size_t>(data[2], naiSize)));
            if (command == 0 && length >= 199) {
                profile[89] = data[75];
                profile[profilePasswordSet] = data[76];
                PutText(profile.data(), profilePasswordLength, profilePassword, passwordSize,
                        std::string_view(reinterpret_cast<const char*>(data + 78), std::min<size_t>(data[77], passwordSize)));
                if (data[148])
                    PutText(profile.data(), profileServiceLength, profileService, serviceSize,
                            std::string_view(reinterpret_cast<const char*>(data + 149), std::min<size_t>(data[148], serviceSize)));
            }
            treo300ProfileValid[index] = true;
            Treo300ProfileReply(token, sequence, command, ok, index);
            break;
        }
        case 4:
            if (length != 1) return;
            if (data[0] < treo300ProfileCount && treo300ProfileValid[data[0]] && !treo300ProfileLocked[data[0]]) {
                treo300ProfileValid[data[0]] = false;
                treo300Profiles[data[0]].fill(0);
                status(ok);
            } else {
                status(failed);
            }
            break;
        case 5:
        case 6:
        case 7: {
            // Replace the NAI, password or service name: index, length, then a fixed-size field.
            const size_t limit = command == 5 ? naiSize : command == 6 ? passwordSize : serviceSize;
            if (length != 2 + limit) return;
            if (data[0] >= treo300ProfileCount || !treo300ProfileValid[data[0]]) {
                status(failed);
                return;
            }
            const std::string_view text(reinterpret_cast<const char*>(data + 2), std::min<size_t>(data[1], limit));
            auto* profile = treo300Profiles[data[0]].data();
            if (command == 5) PutText(profile, profileNaiLength, profileNai, naiSize, text);
            if (command == 6) {
                PutText(profile, profilePasswordLength, profilePassword, passwordSize, text);
                profile[profilePasswordSet] = !text.empty();
            }
            if (command == 7) PutText(profile, profileServiceLength, profileService, serviceSize, text);
            status(ok);
            break;
        }
        case 8:
            // Lock or unlock: index and a six-digit lock code; any code opens it.
            if (length != 7) return;
            status(data[0] < treo300ProfileCount && treo300ProfileValid[data[0]] ? ok : failed);
            break;
    }
}

void CdmaModem::Command(const uint8_t* bytes, size_t size) {
    if (trace) Trace("receive", bytes, size);
    const unsigned command = bytes[0] | unsigned(bytes[1]) << 8 | unsigned(bytes[2]) << 16;
    const bool centro = protocol == Protocol::centro;
    if (command == 0 && online && (centro || protocol == Protocol::treo700p)) {
        if (size != (centro ? 309 : 273) || bytes[4] != 4) return;
        constexpr std::string_view testLine = "2025550101";
        const bool echo = bytes[centro ? 198 : 164] == testLine.size() &&
                          std::equal(testLine.begin(), testLine.end(), bytes + (centro ? 117 : 100));
        uint8_t event[256]{uint8_t(centro ? 0x0d : 0x64)};
        // Reserve both frames, including escaped headers, checksums and delimiters.
        if (out.size() + 2 * (2 * (sizeof(event) + 5) + 2) > maxOutput) return;
        event[centro ? 7 : 8] = 1;
        Send(event, sizeof(event));
        testCallActive = echo;
        voiceEcho.clear();
        echoing = false;
        event[1] = echo ? 6 : 3;
        Send(event, sizeof(event));
        return;
    }
    if (testCallActive && command == 0x0200) {
        if (size != (centro ? 40 : 9) || bytes[3] != 1 || bytes[4] != 1) return;
        uint8_t event[256]{uint8_t(centro ? 0x0d : 0x64), 3};
        event[centro ? 7 : 8] = 1;
        testCallActive = false;
        Send(event, sizeof(event));
        return;
    }
    if (centro && command != 0x0108 && command != 0x0203) {
        switch (command) {
            case 0x0109:  // audio profile, 32-bit result
                if (size == 7) Send({0x23, 0, 0, 0, 0, 0, 0});
                break;
            case 0x0303: {
                if (size != 3) return;
                // Six profile statuses and their IPv4 addresses.
                uint8_t profiles[33]{0x1d, 3, 0, 0, 0, 10, 10, 10, 10};
                Send(profiles, sizeof(profiles));
                break;
            }
            case 0x0307: {
                if (size != 15 || bytes[7] != 3) return;
                // Parameter 3 is the location privacy setting.
                uint8_t location[19]{0x14, 1, 0};
                location[11] = 3;
                Send(location, sizeof(location));
                break;
            }
            case 0x1008: {
                if (size != 6) return;
                // The 128-byte NV value is followed by a two-byte status.
                uint8_t item[135]{0x22, 9, 0, bytes[3], bytes[4]};
                Send(item, sizeof(item));
                break;
            }
            case 0x1408:  // test alive
                Send({0x22, 1, 0, 0});
                break;
            case 0x1308:  // hardware power
                Send({0x22, 0, 0, 0});
                break;
            case 0x0002:
                if (size != 4 || (bytes[3] != 0 && bytes[3] != 5)) return;
                online = bytes[3] == 5;
                if (!online) {
                    testCallActive = false;
                    DisconnectData();
                }
                Send({0x0f, 0, 0, 0, bytes[3]});
                break;
            case 0x0208:
                if (size != 3 || !online) return;
                ReportSignal();
                break;
            case 0x0502: {
                if (size != 3) return;
                // The Centro reads the mode at byte 8 and a flag at 0x23a.
                uint8_t phone[0x23b]{0x0f, 0x0c, 0, 0x0c};
                phone[8] = 2;
                Send(phone, sizeof(phone));
                break;
            }
            case 0x000b: {
                if (size != 3) return;
                // Network state reply 2 includes a final word at payload offset 0x6f.
                uint8_t state[0x74]{0x18, 2, 0};
                state[7] = online ? 2 : 0;
                state[10] = online ? 2 : 0;
                Send(state, sizeof(state));
                break;
            }
        }
        return;
    }
    switch (command) {
        case 0x7a07:  // audio profile, accepted
            if (protocol == Protocol::treo700p && size == 4) Send({0xcf, 0x14, 0, 1});
            break;
        case 0x7907:
            Send({0xcf, 0x13, 0, 0});
            break;
        case 0x7807:
            Send({0xcf, 0x12, 0, 0});
            break;
        case 0x0001: {
            const unsigned onlineMode = protocol == Protocol::treo700p ? 5 : 3;
            if (size != 4 || (bytes[3] != 0 && bytes[3] != onlineMode)) return;
            online = bytes[3] == onlineMode;
            if (!online) {
                testCallActive = false;
                DisconnectData();
            }
            Send({0x65, 0, 0, 0, 0, bytes[3]});
            break;
        }
        case 0x0501: {
            if (protocol != Protocol::treo700p || size != 3) return;
            // The 700p and 755p read the mode preference and phone flags through byte 32.
            uint8_t phone[33]{0x65, 0x0c, 0, 0x0c};
            phone[9] = 2;
            Send(phone, sizeof(phone));
            break;
        }
        case 0x000a: {
            if (protocol != Protocol::treo700p || size != 3) return;
            // Network state includes the serving system and EVDO fields through byte 62.
            uint8_t networkState[64]{0x6e, 2, 0, 2};
            networkState[8] = online ? 2 : 0;
            Send(networkState, sizeof(networkState));
            break;
        }
        case 0x0108:
            if (!centro) return;
            [[fallthrough]];
        case 0x6607: {
            // The USB phones read extended preferences through 0x14b or 0x147.
            const bool treo700 = protocol == Protocol::treo700p;
            const size_t length = treo700 ? 0x14c : centro ? 0x148 : 0x5b;
            const bool verizon = centro && verizonCentro && verizonCentro();
            const uint8_t revision = treo700 ? 0x33 : verizon ? 0x18 : 0x16;
            uint8_t preferences[0x14c]{uint8_t(centro ? 0x22 : 0xcf), uint8_t(centro ? 2 : 3), 0, revision};
            constexpr std::string_view carrier = "Frond";
            constexpr std::string_view number = "2025550100";
            std::copy(carrier.begin(), carrier.end(), preferences + 9);
            // The later phones take the operator banner from the extended preferences.
            if (centro || treo700)
                std::copy(carrier.begin(), carrier.end(), preferences + (centro ? 0x60 : 0x61));
            preferences[0x22] = number.size();
            std::copy(number.begin(), number.end(), preferences + 0x23);
            Send(preferences, length);
            break;
        }
        case 0x7507: {
            if (size != 133) return;
            uint8_t nv[133]{0xcf, 0x0f, 0, bytes[3], bytes[4]};
            Send(nv, sizeof(nv));
            break;
        }
        case 0x6707:
            if (size == 3) Send({0xcf, 4, 0, SignalMagnitude(), 0, 0, 0, 0, 0});
            break;
        case 0x6507:
            if (size == 6 && bytes[3] && online) {
                ServiceStatus(8);
                ReportSignal();
            }
            break;
        case 0x0904:
            if (size == 10) Send({0xcc, 4, 0, 0, 0, 0, 0, 0, 0, 0});
            break;
        case 0x0306:
            // The stock location preference callback reads a 32-bit value at offset seven.
            if (size == 7) Send({0x6a, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0});
            break;
        case 0x0302: {
            if (size != 3) return;
            // Seven PDP profile status bytes followed by their four-byte addresses.
            // Sprint uses profile 0 for provisioning and profile 1 for ordinary data.
            uint8_t profiles[38]{0xca, 3, 0, 0, 0, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a};
            Send(profiles, sizeof(profiles));
            break;
        }
        case 0x0203:
            if (!centro) return;
            [[fallthrough]];
        case 0x0202: {
            if (size != 4) return;
            const uint8_t group = centro ? 0x1d : 0xca;
            if (bytes[3] > 1) {
                Send({group, 2, 0, 0x0a});
                break;
            }
            // The Centro reads 62 bytes at 0x1e5, the 700p reads through 0x15c.
            uint8_t profile[0x223]{group, 2, 0};
            constexpr std::string_view networkIdentity = "frond@local";
            profile[8] = bytes[3];
            profile[9] = networkIdentity.size();
            std::copy(networkIdentity.begin(), networkIdentity.end(), profile + 10);
            Send(profile, centro ? sizeof(profile) : protocol == Protocol::treo700p ? 0x15d : 0x8c);
            break;
        }
        case 0x0701:
            if (size == 3) ServiceStatus(0x0f);
            break;
    }
}

void CdmaModem::SendVoice(int16_t sample) {
    if (IoPaused()) return;
    if (!VoiceActive()) {
        voiceEcho.clear();
        echoing = false;
        return;
    }
    // Keep at most 100 ms, as the GSM peer link does.
    if (voiceEcho.size() >= voiceRate / 10) voiceEcho.pop_front();
    voiceEcho.push_back(sample);
    if (voiceEcho.size() >= voiceRate / 50) echoing = true;
}

int16_t CdmaModem::ReceiveVoice() {
    if (IoPaused() || !VoiceActive() || !echoing || voiceEcho.empty()) return 0;
    const auto sample = voiceEcho.front();
    voiceEcho.pop_front();
    if (voiceEcho.empty()) echoing = false;
    return sample;
}

}
