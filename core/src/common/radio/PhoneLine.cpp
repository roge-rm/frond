#include "PhoneLine.h"

#include <cmath>

#include "SmsPdu.h"

namespace frondRadio {
namespace {

// The peer may be dialled in full, without the plus or as a national number.
bool Matches(std::string_view dialled, std::string_view number) {
    return !number.empty() && (dialled == number || dialled == number.substr(1) || dialled == number.substr(2));
}

}

bool PhoneLine::SetMessaging(std::shared_ptr<MessagingRouter> router, std::string_view value,
                             MessagingCapabilities enabled) {
    if (!router || !router->Configure(value, enabled)) return false;
    messaging = std::move(router);
    number = MessagingRouter::CanonicalNumber(value);
    capabilities = enabled;
    nextMessagePoll = 0;
    return true;
}

std::string_view PhoneLine::Number() const {
    if (!number.empty()) return number;
    return link ? link->Line() : std::string_view{};
}

MessagingRouter::Result PhoneLine::SendSms(const std::vector<uint8_t>& submit) {
    using Result = MessagingRouter::Result;
    if (submit.empty() || submit.size() < 1u + submit[0]) return Result::Unavailable;
    const auto sms = MakeSmsDeliver(SmsHex(submit), unsigned(submit.size() - 1 - submit[0]), Number());
    if (!sms) return Result::Unavailable;
    auto result = Result::UnknownNumber;
    if (messaging)
        result = capabilities.sms ? messaging->Submit(sms->destination, MessageKind::Sms, sms->deliver)
                                  : Result::Unavailable;
    if (result == Result::UnknownNumber && link && Matches(sms->destination, link->PeerLine()) &&
        link->Send(CellularSignal::Sms, sms->deliver))
        result = Result::Accepted;
    return result;
}

std::optional<std::vector<uint8_t>> PhoneLine::PendingSms(uint64_t now) {
    if (!inbox.empty()) {
        offered = true;
        routed.reset();
        return inbox.front();
    }
    if (!messaging || now < nextMessagePoll) return {};
    nextMessagePoll = now + messaging->PollInterval();
    auto delivery = messaging->Pending(number);
    if (!delivery) return {};
    offered = true;
    routed = delivery->id;
    return std::move(delivery->pdu);
}

void PhoneLine::AcceptSms() {
    if (!offered) return;
    offered = false;
    nextMessagePoll = 0;
    if (routed) {
        if (messaging) messaging->Acknowledge(number, *routed);
    } else if (!inbox.empty()) inbox.pop_front();
    routed.reset();
}

bool PhoneLine::Dial(std::string_view dialled, uint64_t now) {
    if (call != Call::Idle || !link || !Matches(dialled, link->PeerLine()) || !link->Send(CellularSignal::Call))
        return false;
    call = Call::Outgoing;
    incoming = muted = false;
    deadline = now + ringTime;
    return true;
}

bool PhoneLine::Answer() {
    if (call != Call::Incoming || !link->Send(CellularSignal::Answer)) return false;
    call = Call::Active;
    return true;
}

void PhoneLine::HangUp() {
    if (call == Call::Idle) return;
    link->Send(CellularSignal::HangUp);
    End();
}

bool PhoneLine::SetHeld(bool value) {
    if (call != Call::Active) return false;
    held = value;
    receive.clear();
    return true;
}

bool PhoneLine::SetKeyTone(char key) {
    static constexpr std::string_view keys = "123A456B789C*0#D";
    static constexpr uint16_t rows[] = {697, 770, 852, 941}, columns[] = {1209, 1336, 1477, 1633};
    toneHertz = tonePhase = {};
    if (!key) return true;
    const auto at = keys.find(key);
    if (at == keys.npos) return false;
    toneHertz = {rows[at / 4], columns[at % 4]};
    return true;
}

void PhoneLine::End() {
    call = Call::Idle;
    incoming = muted = held = false;
    SetKeyTone(0);
    transmit.clear();
    receive.clear();
}

std::optional<PhoneLine::Event> PhoneLine::Poll(uint64_t now) {
    CellularPacket packet;
    for (unsigned i = 0; link && i < 32 && link->Receive(packet); ++i) {
        switch (packet.signal) {
        case CellularSignal::Sms:
            if (packet.data.size() >= 12 && packet.data.size() <= maxPdu && !packet.data.front() &&
                inbox.size() < maxInbox && (!messaging || capabilities.sms))
                inbox.push_back(std::move(packet.data));
            break;
        case CellularSignal::Call:
            if (call != Call::Idle) {
                link->Send(CellularSignal::HangUp);
                break;
            }
            call = Call::Incoming;
            incoming = true;
            deadline = now + ringTime;
            return Event::Ringing;
        case CellularSignal::Answer:
            if (call != Call::Outgoing) break;
            call = Call::Active;
            return Event::Answered;
        case CellularSignal::HangUp:
            if (call == Call::Idle) break;
            End();
            return Event::Ended;
        case CellularSignal::Voice:
            if (!VoiceActive() || packet.data.size() != voiceRate / 25) break;
            // Keep at most 100 ms of voice, so a late packet doesn't hold up later ones.
            while (receive.size() > voiceRate * 8 / 100) receive.pop_front();
            for (size_t n = 0; n < packet.data.size(); n += 2)
                receive.push_back(int16_t(packet.data[n] | packet.data[n + 1] << 8));
            break;
        }
    }
    if ((call == Call::Incoming || call == Call::Outgoing) && now >= deadline) {
        HangUp();
        return Event::Ended;
    }
    return {};
}

void PhoneLine::SendVoice(int16_t sample) {
    if (!VoiceActive()) return;
    if (muted) sample = 0;
    if (toneHertz[0]) {
        float tone = 0;
        for (unsigned i = 0; i < 2; ++i) {
            tone += std::sin(float(tonePhase[i]) * float(2 * M_PI / voiceRate));
            tonePhase[i] = uint16_t((tonePhase[i] + toneHertz[i]) % voiceRate);
        }
        sample = int16_t(tone * 8000);
    }
    const auto bits = uint16_t(sample);
    transmit.push_back(uint8_t(bits));
    transmit.push_back(uint8_t(bits >> 8));
    // 20 ms of 8 kHz mono, low byte first.
    if (transmit.size() < voiceRate / 25) return;
    link->Send(CellularSignal::Voice, transmit);
    transmit.clear();
}

int16_t PhoneLine::ReceiveVoice() {
    if (receive.empty()) return 0;
    const auto sample = receive.front();
    receive.pop_front();
    return sample;
}

}
