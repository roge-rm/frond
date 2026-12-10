#include "SpringboardNetwork.h"

SpringboardNetwork::SpringboardNetwork(Kind kind) : kind(kind) {
    if (kind == Kind::phone)
        radio = std::make_unique<frondRadio::GsmModem>(nullptr, frondRadio::CellularLink::TestLine());
}

void SpringboardNetwork::Reset() {
    Select(false);
    if (radio) radio->SetPower(false, now);
}

void SpringboardNetwork::Select(bool enabled) {
    if (selected == enabled) return;
    selected = enabled;
    modem.SetPower(enabled, now);
    modem.SetDTR(enabled, now);
}

void SpringboardNetwork::Service(uint64_t time) {
    now = time;
    if (selected) modem.Service(now);
    if (radio && radio->Powered()) {
        radio->Service(now);
        radio->PollPeer(now);
    }
}

uint16_t SpringboardNetwork::ReadRegister(unsigned offset) {
    switch (offset) {
        case 0: return static_cast<uint16_t>(kind);
        case 2:
            return (selected ? 1 : 0) | (Online() ? 2 : 0) |
                   (radio && radio->VoiceActive() ? 4 : 0) | (radio && radio->Pending() ? 8 : 0);
        case 4:
            if (radio && radio->Pending()) return radio->Read();
            return 0xffff;
        default: return 0xffff;
    }
}

void SpringboardNetwork::WriteRegister(unsigned offset, uint16_t value) {
    if (offset == 2 && value <= 1) Select(value);
    else if (offset == 4 && radio && value <= 0xff) radio->Receive(value, now);
    else if (offset == 6 && radio && value <= 1) radio->SetPower(value, now);
}

bool SpringboardNetwork::Read(long& size, void* data) {
    size = modem.Read(static_cast<uint8_t*>(data), size);
    return size != 0;
}

bool SpringboardNetwork::Write(long& size, const void* data) {
    modem.Write(static_cast<const uint8_t*>(data), size, now);
    return true;
}

size_t SpringboardNetwork::BytesPending() {
    return modem.Available();
}
