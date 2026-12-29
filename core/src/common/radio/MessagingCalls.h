#pragma once

#include <deque>
#include <utility>

#include "CellularLink.h"

namespace frondRadio {

// One line per modem, serviced on the modem thread. The default line only echoes voice.
class MessagingCalls {
public:
    static constexpr uint32_t voiceRate = 8000;

    MessagingCalls() : echo(true) {}
    explicit MessagingCalls(std::unique_ptr<CellularLink> peer) : peer(std::move(peer)) {}

    bool HasPeer() const { return bool(peer); }
    std::string_view Line() const { return peer ? peer->Line() : std::string_view{}; }
    std::string_view PeerLine() const { return peer ? peer->PeerLine() : std::string_view{}; }
    bool Receive(CellularPacket& packet) { return peer && peer->Receive(packet); }

    bool Dial(std::string_view number) {
        if (echo) return number == "2025550101";
        return Matches(number) && peer->Send(CellularSignal::Call);
    }
    bool Answer() { return peer && peer->Send(CellularSignal::Answer); }
    void Reject() {
        if (peer) peer->Send(CellularSignal::HangUp);
    }
    void HangUp() {
        Reject();
        ClearVoice();
    }
    bool SendSms(std::string_view number, const std::vector<uint8_t>& pdu) {
        return Matches(number) && peer->Send(CellularSignal::Sms, pdu);
    }

    void ClearReceivedVoice() { samples.clear(); }
    void ClearVoice() {
        transmit.clear();
        samples.clear();
        echoing = false;
    }

    // 20 ms frames of 8 kHz mono, low byte first. Keep at most 100 ms queued.
    void AcceptVoice(const std::vector<uint8_t>& frame) {
        if (frame.size() != voiceRate / 25) return;
        while (samples.size() > voiceRate * 8 / 100) samples.pop_front();
        for (size_t i = 0; i < frame.size(); i += 2)
            samples.push_back(static_cast<int16_t>(frame[i] | (frame[i + 1] << 8)));
    }

    void SendVoice(int16_t sample) {
        if (echo) {
            if (samples.size() >= voiceRate / 10) samples.pop_front();
            samples.push_back(sample);
            if (samples.size() >= voiceRate / 50) echoing = true;
        } else if (peer) {
            transmit.push_back(static_cast<uint8_t>(sample));
            transmit.push_back(static_cast<uint8_t>(static_cast<uint16_t>(sample) >> 8));
            if (transmit.size() == voiceRate / 25) {
                peer->Send(CellularSignal::Voice, transmit);
                transmit.clear();
            }
        }
    }

    int16_t ReceiveVoice() {
        if (samples.empty() || (echo && !echoing)) return 0;
        const auto sample = samples.front();
        samples.pop_front();
        if (samples.empty()) echoing = false;
        return sample;
    }

private:
    bool Matches(std::string_view dial) const {
        const auto number = PeerLine();
        return number.size() > 2 && (dial == number || dial == number.substr(1) || dial == number.substr(2));
    }

    std::unique_ptr<CellularLink> peer;
    bool echo = false, echoing = false;
    std::vector<uint8_t> transmit;
    std::deque<int16_t> samples;
};

}
