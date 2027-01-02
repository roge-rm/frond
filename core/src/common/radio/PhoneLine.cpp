#include "PhoneLine.h"

#include <cmath>

#include "SmsPdu.h"

namespace frondRadio {

bool PhoneLine::SetMessaging(std::shared_ptr<MessagingRouter> router, std::string_view value,
                             MessagingCapabilities enabled) {
    if (!router || !messaging.Bind(std::move(router), value, enabled)) return false;
    if (routed && !routed->restored) RestartSms();
    else nextMessagePoll = 0;
    if (pendingReceipt && (!pendingReceipt->restored || pendingReceipt->number != messaging.Number()))
        pendingReceipt.reset();
    return true;
}


MessagingRouter::Result PhoneLine::SendSms(const std::vector<uint8_t>& submit) {
    using Result = MessagingRouter::Result;
    if (submit.empty() || submit.size() < 1u + submit[0]) return Result::Unavailable;
    const auto sms = MakeSmsDeliver(SmsHex(submit), unsigned(submit.size() - 1 - submit[0]), Number());
    if (!sms) return Result::Unavailable;
    return messaging.SendSmsResult(link, sms->destination, sms->deliver);
}

std::optional<std::vector<uint8_t>> PhoneLine::PendingSms(uint64_t now) {
    if (!inbox.empty()) {
        offered = true;
        routed.reset();
        return inbox.front();
    }
    if (!messaging || now < nextMessagePoll) return {};
    nextMessagePoll = now + messaging.PollInterval();
    auto delivery = messaging.Pending();
    if (!delivery) return {};
    offered = true;
    routed = RoutedSms{std::string(messaging.Number()), delivery->id, delivery->pdu};
    // A receipt can fail while the database is busy. Retry it without redelivering the message.
    if (pendingReceipt && pendingReceipt->number == routed->number &&
        pendingReceipt->id == routed->id && pendingReceipt->pdu == routed->pdu) {
        AcceptSms();
        return {};
    }
    pendingReceipt.reset();
    return std::move(delivery->pdu);
}

void PhoneLine::AcceptSms() {
    if (!offered) return;
    offered = false;
    if (routed) {
        pendingReceipt = std::move(routed);
        routed.reset();
        // A restored ID could belong to a different mailbox. PendingSms
        // checks the destination and complete PDU against the live queue first.
        if (pendingReceipt->restored || !messaging.Acknowledge(pendingReceipt->id)) return;
        pendingReceipt.reset();
    } else if (!inbox.empty()) inbox.pop_front();
    RestartSms();
}

void PhoneLine::RejectSms() {
    if (!offered) return;
    if (!routed) AcceptSms();
    else if (routed->restored || messaging.Reject(routed->id)) RestartSms();
}

bool PhoneLine::Dial(std::string_view dialled, uint64_t now) {
    if (call != Call::Idle || !link.Dial(dialled)) return false;
    call = Call::Outgoing;
    incoming = muted = false;
    deadline = now + ringTime;
    return true;
}

bool PhoneLine::Answer() {
    if (call != Call::Incoming || !link.Answer()) return false;
    call = Call::Active;
    return true;
}

void PhoneLine::HangUp() {
    if (call == Call::Idle) return;
    link.HangUp();
    End();
}

bool PhoneLine::SetHeld(bool value) {
    if (call != Call::Active) return false;
    held = value;
    link.ClearReceivedVoice();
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
    link.ClearVoice();
}

std::optional<PhoneLine::Event> PhoneLine::Poll(uint64_t now) {
    CellularPacket packet;
    for (unsigned i = 0; i < 32 && link.Receive(packet); ++i) {
        switch (packet.signal) {
        case CellularSignal::Sms:
            if (packet.data.size() >= 12 && packet.data.size() <= maxPdu && !packet.data.front() &&
                inbox.size() < maxInbox && messaging.AcceptsSms())
                inbox.push_back(std::move(packet.data));
            break;
        case CellularSignal::Call:
            if (call != Call::Idle) {
                link.Reject();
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
            if (VoiceActive()) link.AcceptVoice(packet.data);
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
            tone += std::sin(float(tonePhase[i]) * float(6.283185307179586 / voiceRate));
            tonePhase[i] = uint16_t((tonePhase[i] + toneHertz[i]) % voiceRate);
        }
        sample = int16_t(tone * 8000);
    }
    link.SendVoice(sample);
}

int16_t PhoneLine::ReceiveVoice() {
    return link.ReceiveVoice();
}

}
