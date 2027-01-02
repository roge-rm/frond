#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "radio/MessagingCentre.h"

namespace frondRadio {

// A telephone line for basebands that don't talk AT: messages, one call and its voice.
// It knows nothing of the guest's protocol. Times are guest nanoseconds.
class PhoneLine {
public:
    enum class Call : uint8_t { Idle, Outgoing, Incoming, Active };
    enum class Event : uint8_t { Ringing, Answered, Ended };

    explicit PhoneLine(std::unique_ptr<CellularLink> link = {}) : link(std::move(link)) {}
    ~PhoneLine() { HangUp(); }
    PhoneLine(const PhoneLine&) = delete;
    PhoneLine& operator=(const PhoneLine&) = delete;

    void SetLink(std::unique_ptr<CellularLink> value) {
        HangUp();
        link = MessagingCentre::Calls(std::move(value));
    }
    bool SetMessaging(std::shared_ptr<MessagingRouter> router, std::string_view number,
                      MessagingCapabilities capabilities);
    bool Linked() const { return link.HasPeer(); }
    bool Connected() const { return Linked() || messaging; }
    std::string_view Number() const { return messaging ? messaging.Number() : link.Line(); }
    std::string_view PeerNumber() const { return link.PeerLine(); }

    // An SMS-SUBMIT with its service centre in front, as SmsPdu has it.
    MessagingRouter::Result SendSms(const std::vector<uint8_t>& submit);
    // The next SMS-DELIVER. It stays first until the guest has taken it.
    std::optional<std::vector<uint8_t>> PendingSms(uint64_t now);
    void AcceptSms();
    void RejectSms();
    bool RoutedSmsOffered() const { return offered && routed.has_value(); }
    bool ReceiptPending() const { return pendingReceipt.has_value(); }
    bool ReceiptBusy() const { return pendingReceipt && !pendingReceipt->restored; }
    void ClearMessages() {
        inbox.clear();
        pendingReceipt.reset();
        RestartSms();
    }
    // Restart polling on the guest's new clock and offer any pending message again.
    void RestartSms() {
        offered = false;
        routed.reset();
        nextMessagePoll = 0;
    }
    // After a reset, the messages from the peer that the guest hadn't taken.
    void KeepMessages(const PhoneLine& old) { inbox = old.inbox; }
    void KeepReceipt(const PhoneLine& old) { pendingReceipt = old.pendingReceipt; }

    // Boards that save a delivery in progress call this after State. A receipt
    // can be outstanding alongside an offer from a paired phone.
    template <typename Helper>
    bool RoutedState(Helper& helper, bool awaitingReply) {
        bool delivering = awaitingReply && RoutedSmsOffered(), accepted = ReceiptPending();
        helper.DoBool(delivering).DoBool(accepted);
        if (delivering && (!awaitingReply || (offered && Helper::loading) || accepted)) return false;
        if (!delivering && !accepted) return true;
        auto& message = delivering ? routed : pendingReceipt;
        if constexpr (Helper::loading) {
            message.emplace(RoutedSms{});
            message->restored = true;
            if (delivering) offered = true;
        }
        uint32_t size = message->pdu.size();
        helper.DoString(message->number, 16).Do64(message->id).Do32(size);
        if (size < 12 || size > maxPdu || !message->id || message->number.empty() ||
            MessagingRouter::CanonicalNumber(message->number) != message->number) return false;
        message->pdu.resize(size);
        helper.DoBuffer(message->pdu.data(), size);
        return message->pdu.front() == 0;
    }

    Call State() const { return call; }
    bool Incoming() const { return incoming; }
    bool Dial(std::string_view number, uint64_t now);
    bool Answer();
    void HangUp();
    // The link has no held calls, so a call on hold only stops carrying voice.
    bool SetHeld(bool value);
    bool Held() const { return held; }
    std::optional<Event> Poll(uint64_t now);
    static constexpr uint64_t pollInterval = 10'000'000;

    static constexpr uint32_t voiceRate = 8000;
    bool VoiceActive() const { return call == Call::Active && !held; }
    void SetMuted(bool value) { muted = value; }
    // The tone of a key goes to the other end in place of the microphone until it is 0.
    bool SetKeyTone(char key);
    void SendVoice(int16_t sample);
    int16_t ReceiveVoice();

    // Messages from the peer that the guest hasn't taken. Other router messages stay in the router,
    // and a call ends when its session closes.
    template <typename Helper>
    bool State(Helper& helper) {
        uint32_t count = inbox.size();
        helper.Do32(count);
        if (count > maxInbox) return false;
        inbox.resize(count);
        for (auto& pdu : inbox) {
            uint32_t size = pdu.size();
            helper.Do32(size);
            if (size > maxPdu) return false;
            pdu.resize(size);
            if (size) helper.DoBuffer(pdu.data(), size);
        }
        // Keep the old fields for saved machines. Row IDs belong to the live mailbox.
        bool peerOffer = offered && !routed;
        bool fromRouter = false;
        uint64_t id = 0;
        helper.DoBool(peerOffer).DoBool(fromRouter).Do64(id);
        if constexpr (Helper::loading) {
            RestartSms();
            pendingReceipt.reset();
            offered = peerOffer && !fromRouter && !inbox.empty();
        }
        return true;
    }

private:
    void End();
    static constexpr size_t maxInbox = 32, maxPdu = 176;
    static constexpr uint64_t ringTime = 30'000'000'000;
    MessagingCentre::Calls link;
    MessagingCentre::Radio messaging;
    std::deque<std::vector<uint8_t>> inbox;
    struct RoutedSms {
        std::string number;
        uint64_t id = 0;
        std::vector<uint8_t> pdu;
        bool restored = false;
    };
    std::optional<RoutedSms> routed, pendingReceipt;
    bool offered = false;
    uint64_t nextMessagePoll = 0;
    Call call = Call::Idle;
    bool incoming = false, muted = false, held = false;
    std::array<uint16_t, 2> toneHertz{}, tonePhase{};
    uint64_t deadline = 0;
};

}
