#include "PhoneLine.h"

#include <cmath>

#include "SmsPdu.h"

namespace frondRadio {
#if !__has_include("radio/MessagingCentre.h")
namespace {

// The peer may be dialled in full, without the plus or as a national number.
bool Matches(std::string_view dialled, std::string_view number) {
    return !number.empty() && (dialled == number || dialled == number.substr(1) || dialled == number.substr(2));
}

}

#endif

bool PhoneLine::SetMessaging(std::shared_ptr<MessagingRouter> router, std::string_view value,
                             MessagingCapabilities enabled) {
#if __has_include("radio/MessagingCentre.h")
    if (!router || !messaging.Bind(std::move(router), value, enabled)) return false;
#else
    if (!router || !router->Configure(value, enabled)) return false;
    messaging = std::move(router);
    number = MessagingRouter::CanonicalNumber(value);
    capabilities = enabled;
#endif
    pendingReceipt.reset();
    nextMessagePoll = 0;
    return true;
}

#if !__has_include("radio/MessagingCentre.h")
std::string_view PhoneLine::Number() const {
    if (!number.empty()) return number;
    return link ? link->Line() : std::string_view{};
}

#endif

MessagingRouter::Result PhoneLine::SendSms(const std::vector<uint8_t>& submit) {
    using Result = MessagingRouter::Result;
    if (submit.empty() || submit.size() < 1u + submit[0]) return Result::Unavailable;
    const auto sms = MakeSmsDeliver(SmsHex(submit), unsigned(submit.size() - 1 - submit[0]), Number());
    if (!sms) return Result::Unavailable;
#if __has_include("radio/MessagingCentre.h")
    return messaging.SendSmsResult(link, sms->destination, sms->deliver);
#else
    auto result = Result::UnknownNumber;
    if (messaging)
        result = capabilities.sms ? messaging->Submit(sms->destination, MessageKind::Sms, sms->deliver)
                                  : Result::Unavailable;
    if (result == Result::UnknownNumber && link && Matches(sms->destination, link->PeerLine()) &&
        link->Send(CellularSignal::Sms, sms->deliver))
        result = Result::Accepted;
    return result;
#endif
}

std::optional<std::vector<uint8_t>> PhoneLine::PendingSms(uint64_t now) {
    if (!inbox.empty()) {
        offered = true;
        routed.reset();
        return inbox.front();
    }
    if (!messaging || now < nextMessagePoll) return {};
#if __has_include("radio/MessagingCentre.h")
    nextMessagePoll = now + messaging.PollInterval();
    auto delivery = messaging.Pending();
#else
    nextMessagePoll = now + messaging->PollInterval();
    auto delivery = messaging->Pending(number);
#endif
    if (!delivery) return {};
    offered = true;
    routed = delivery->id;
    // A receipt can fail while the database is busy. Retry it without redelivering the message.
    if (pendingReceipt == routed) {
        AcceptSms();
        return {};
    }
    pendingReceipt.reset();
    return std::move(delivery->pdu);
}

void PhoneLine::RejectSms() {
    if (!offered) return;
    if (!routed) {
        // The paired line has no delivery history.
        AcceptSms();
        return;
    }
#if __has_include("radio/MessagingCentre.h")
    if (messaging.Reject(*routed)) RestartSms();
#else
    if (messaging && messaging->Reject(number, *routed)) RestartSms();
#endif
}

void PhoneLine::AcceptSms() {
    if (!offered) return;
    offered = false;
    if (routed) {
        pendingReceipt = routed;
        routed.reset();
#if __has_include("radio/MessagingCentre.h")
        if (!messaging.Acknowledge(*pendingReceipt)) return;
#else
        if (!messaging || !messaging->Acknowledge(number, *pendingReceipt)) return;
#endif
        pendingReceipt.reset();
    } else if (!inbox.empty()) inbox.pop_front();
    RestartSms();
}

bool PhoneLine::Dial(std::string_view dialled, uint64_t now) {
#if __has_include("radio/MessagingCentre.h")
    if (call != Call::Idle || !link.Dial(dialled)) return false;
#else
    if (call != Call::Idle || !link || !Matches(dialled, link->PeerLine()) || !link->Send(CellularSignal::Call))
        return false;
#endif
    call = Call::Outgoing;
    incoming = muted = false;
    deadline = now + ringTime;
    return true;
}

bool PhoneLine::Answer() {
#if __has_include("radio/MessagingCentre.h")
    if (call != Call::Incoming || !link.Answer()) return false;
#else
    if (call != Call::Incoming || !link->Send(CellularSignal::Answer)) return false;
#endif
    call = Call::Active;
    return true;
}

void PhoneLine::HangUp() {
    if (call == Call::Idle) return;
#if __has_include("radio/MessagingCentre.h")
    link.HangUp();
#else
    link->Send(CellularSignal::HangUp);
#endif
    End();
}

bool PhoneLine::SetHeld(bool value) {
    if (call != Call::Active) return false;
    held = value;
#if __has_include("radio/MessagingCentre.h")
    link.ClearReceivedVoice();
#else
    receive.clear();
#endif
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
#if __has_include("radio/MessagingCentre.h")
    link.ClearVoice();
#else
    transmit.clear();
    receive.clear();
#endif
}

std::optional<PhoneLine::Event> PhoneLine::Poll(uint64_t now) {
    CellularPacket packet;
#if __has_include("radio/MessagingCentre.h")
    for (unsigned i = 0; i < 32 && link.Receive(packet); ++i) {
#else
    for (unsigned i = 0; link && i < 32 && link->Receive(packet); ++i) {
#endif
        switch (packet.signal) {
        case CellularSignal::Sms:
            if (packet.data.size() >= 12 && packet.data.size() <= maxPdu && !packet.data.front() &&
#if __has_include("radio/MessagingCentre.h")
                inbox.size() < maxInbox && messaging.AcceptsSms())
#else
                inbox.size() < maxInbox && (!messaging || capabilities.sms))
#endif
                inbox.push_back(std::move(packet.data));
            break;
        case CellularSignal::Call:
            if (call != Call::Idle) {
#if __has_include("radio/MessagingCentre.h")
                link.Reject();
#else
                link->Send(CellularSignal::HangUp);
#endif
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
#if __has_include("radio/MessagingCentre.h")
            if (VoiceActive()) link.AcceptVoice(packet.data);
#else
            if (!VoiceActive() || packet.data.size() != voiceRate / 25) break;
            // Keep at most 100 ms of voice, so a late packet doesn't hold up later ones.
            while (receive.size() > voiceRate * 8 / 100) receive.pop_front();
            for (size_t n = 0; n < packet.data.size(); n += 2)
                receive.push_back(int16_t(packet.data[n] | packet.data[n + 1] << 8));
#endif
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
#if __has_include("radio/MessagingCentre.h")
    link.SendVoice(sample);
#else
    const auto bits = uint16_t(sample);
    transmit.push_back(uint8_t(bits));
    transmit.push_back(uint8_t(bits >> 8));
    // 20 ms of 8 kHz mono, low byte first.
    if (transmit.size() < voiceRate / 25) return;
    link->Send(CellularSignal::Voice, transmit);
    transmit.clear();
#endif
}

int16_t PhoneLine::ReceiveVoice() {
#if __has_include("radio/MessagingCentre.h")
    return link.ReceiveVoice();
#else
    if (receive.empty()) return 0;
    const auto sample = receive.front();
    receive.pop_front();
    return sample;
#endif
}

}
