#include "CdmaModem.h"

#include <algorithm>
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

CdmaModem::CdmaModem(std::unique_ptr<frondNet::IpNetwork> network) : network(std::move(network)) {
    if (this->network)
        ppp = std::make_unique<frondModem::PppServer>(*this->network,
            frondModem::PppServer::Options{.loginPrompt = false});
}

CdmaModem::~CdmaModem() = default;

void CdmaModem::SetPower(bool enabled, uint64_t) {
    if (powered == enabled) return;
    powered = enabled;
    online = dataActive = escaped = dropping = false;
    line.clear();
    frame.clear();
    out.clear();
    dataOut.clear();
    if (ppp) ppp->HangUp();
    if (trace) std::fprintf(stderr, "Treo CDMA power %u\n", enabled);
}

void CdmaModem::RestoreLinks() {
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
    if (dataActive) ppp->FromModem(&byte, 1, now);
    else AtByte(byte, now);
}

void CdmaModem::Receive(uint8_t byte, uint64_t) {
    if (!powered || IoPaused() || (frame.empty() && byte != control)) return;
    if (byte == flag) {
        if (!dropping && !escaped && frame.size() >= 8 && Fcs(frame.data(), frame.size()) == 0xf0b8)
            Command(frame.data() + 3, frame.size() - 5);
        frame.clear();
        escaped = dropping = false;
        return;
    }
    if (dropping) return;
    if (!escaped && byte == escape) {
        escaped = true;
        return;
    }
    if (frame.size() == maxFrame) {
        dropping = true;
        return;
    }
    frame.push_back(escaped ? byte ^ 0x20 : byte);
    escaped = false;
}

void CdmaModem::Service(uint64_t now) {
    if (!dataActive || IoPaused()) return;
    if (now >= nextNetworkPoll) {
        ppp->Service(now);
        nextNetworkPoll = now + 10'000'000;
    }
    uint8_t bytes[256];
    const auto count = ppp->ToModem(bytes, std::min(sizeof(bytes), maxOutput - dataOut.size()), now);
    dataOut.insert(dataOut.end(), bytes, bytes + count);
    if (!ppp->Carrier(now)) DisconnectData();
}

void CdmaModem::AtByte(uint8_t byte, uint64_t now) {
    if (byte != '\r') {
        if (byte >= 32 && byte <= 126 && line.size() < maxLine)
            line.push_back(byte >= 'a' && byte <= 'z' ? byte - 'a' + 'A' : byte);
        return;
    }
    if (line.size() >= 2 && line.compare(0, 2, "AT") == 0) {
        if (trace) std::fprintf(stderr, "Treo CDMA AT %s\n", line.c_str());
        if (line == "ATD#777" || line == "ATDT#777" || line == "ATDP#777") {
            if (online && ppp) {
                dataActive = true;
                DataStatus(1);
                Text("\r\nCONNECT\r\n");
                ppp->Answer(now);
                nextNetworkPoll = now;
                DataStatus(3);
            } else {
                Text("\r\nNO CARRIER\r\n");
            }
        } else if (line.compare(0, 3, "ATD") == 0) {
            Text("\r\nNO CARRIER\r\n");
        } else {
            Text("\r\nOK\r\n");
        }
    }
    line.clear();
}

void CdmaModem::Text(std::string_view text) {
    if (dataOut.size() + text.size() <= maxOutput)
        dataOut.insert(dataOut.end(), text.begin(), text.end());
}

void CdmaModem::DataStatus(uint8_t state) {
    Send({0x66, 0, 0, state, 0, 0});
}

void CdmaModem::SetSignal(uint32_t value) {
    if (value > 31 || signal == value) return;
    signal = value;
    if (online) ReportSignal();
}

uint8_t CdmaModem::SignalMagnitude() const {
    // The Sprint firmware expects the magnitude of the negative dBm reading.
    return static_cast<uint8_t>(115 - 2 * signal);
}

void CdmaModem::ReportSignal() {
    Send({0x6b, 0x1c, 0, SignalMagnitude(), 0, 0, 0, 0, 0});
}

void CdmaModem::ServiceStatus(uint8_t kind) {
    uint8_t status[24]{0x65, kind, 0, kind};
    status[6] = online ? 2 : 0;
    Send(status, sizeof(status));
}

void CdmaModem::DisconnectData() {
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
    if (out.size() + 2 * (size + 5) + 1 > maxOutput) return;
    if (trace) Trace("send", bytes, size);
    const uint8_t header[] = {control, 0, 0};
    uint16_t fcs = Fcs(header, sizeof(header));
    auto append = [&](uint8_t byte) {
        if (byte == flag || byte == escape) {
            out.push_back(escape);
            byte ^= 0x20;
        }
        out.push_back(byte);
    };
    for (auto byte : header) append(byte);
    for (size_t i = 0; i < size; ++i) {
        fcs = UpdateFcs(fcs, bytes[i]);
        append(bytes[i]);
    }
    fcs ^= 0xffff;
    append(static_cast<uint8_t>(fcs));
    append(static_cast<uint8_t>(fcs >> 8));
    out.push_back(flag);
}

void CdmaModem::Command(const uint8_t* bytes, size_t size) {
    if (trace) Trace("receive", bytes, size);
    const unsigned command = bytes[0] | unsigned(bytes[1]) << 8 | unsigned(bytes[2]) << 16;
    switch (command) {
        case 0x7907:
            Send({0xcf, 0x13, 0, 0});
            break;
        case 0x7807:
            Send({0xcf, 0x12, 0, 0});
            break;
        case 0x0001:
            if (size != 4 || (bytes[3] != 0 && bytes[3] != 3)) return;
            online = bytes[3] == 3;
            if (!online) DisconnectData();
            Send({0x65, 0, 0, 0, 0, bytes[3]});
            break;
        case 0x6607: {
            // The handset expects the interface revision and reads preferences through offset 0x5a.
            uint8_t preferences[0x5b]{0xcf, 3, 0, 0x16};
            constexpr std::string_view carrier = "Frond";
            constexpr std::string_view number = "2025550100";
            std::copy(carrier.begin(), carrier.end(), preferences + 9);
            preferences[0x22] = number.size();
            std::copy(number.begin(), number.end(), preferences + 0x23);
            Send(preferences, sizeof(preferences));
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
        case 0x0202: {
            if (size != 4) return;
            if (bytes[3] > 1) {
                Send({0xca, 2, 0, 0x0a});
                break;
            }
            uint8_t profile[0x8c]{0xca, 2, 0};
            constexpr std::string_view networkIdentity = "frond@local";
            profile[8] = bytes[3];
            profile[9] = networkIdentity.size();
            std::copy(networkIdentity.begin(), networkIdentity.end(), profile + 10);
            Send(profile, sizeof(profile));
            break;
        }
        case 0x0701:
            if (size == 3) ServiceStatus(0x0f);
            break;
    }
}

}
