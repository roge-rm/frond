#ifndef FROND_P900_PHONE_H
#define FROND_P900_PHONE_H

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include "radio/PhoneLine.h"
#include "radio/SimLock.h"
#include "radio/SimPhoneBook.h"

// The Ereq phone services of the Sony Ericsson P800, P900 and P910.
class P900Phone {
   public:
    struct Request {
        uint8_t service;
        uint16_t signal;
        const uint8_t* data;
        unsigned size;
        std::string_view model;  // The name the phone gives itself.
        uint8_t channel = 0;     // Where the reply goes.
        uint8_t operator[](unsigned i) const { return i < size ? data[i] : 0; }
    };
    struct Message {
        uint16_t signal = 0;
        std::vector<uint8_t> data;
        uint32_t delay = 0;  // Clocks until it is told.
        // Set for the later answer to a request, which goes to its channel and names its service.
        uint8_t channel = 0;
        uint8_t service = 0;
    };
    // A reply signal for requests that only tell the phone something.
    static constexpr uint16_t noReply = 0xffff;
    // The reply has signal 0 when the service doesn't know this request.
    Message request(const Request& request, bool hasCard, bool registered);
    // A signal for a message waiting on the line, if the phone isn't still busy with one.
    Message incomingSms(uint64_t clocks);
    // What the line and the phone's own call requests have to tell the phone since the last time.
    std::vector<Message> callEvents(uint64_t clocks);
    void endCall();
    void endContext();
    bool contextActive() const { return contextOpen; }
    // An asked for connection is there, and the state of the connection.
    static constexpr uint16_t contextDone = 0x2171, contextEvent = 0xc486;
    void countData(uint32_t sent, uint32_t received) { dataCount = {sent, received}; }
    // The phone's software starts and says itself when it can take messages.
    // A call from a loaded session still has to be ended after its line is gone.
    bool lineReady() const { return line.Connected() || guestCall; }
    void restarted() { turnedOn(); messageRoom = false; smsDeadline = 0; endCall(); guestCall = contextOpen = false; calls.clear(); }
    // The radio goes on, so the card and the phone want their codes again.
    void turnedOn() { card.Reset(); phoneLocked = phoneLock == lockAtPowerOn; }
    // What a reset leaves: the card and, unless it is a master reset, the phone's own settings.
    void keepFrom(const P900Phone& old, bool master);
    // The card gives the network its details once its PIN has been entered.
    bool cardReady() const { return card.CardState() == frondRadio::SimLock::State::Ready; }
    // The card's state as the phone knows it, 4 for ready.
    uint8_t cardState() const;
    frondRadio::PhoneLine& phoneLine() { return line; }
    const frondRadio::PhoneLine& phoneLine() const { return line; }
    static uint64_t nanoseconds(uint64_t clocks) { return clocks / 156 * 1000; }
    template <typename A> void archive(A& a, uint64_t clocks) {
        a.Do8(attachMode).Do8(messageBearer).Do8(messageReference).Do64(smsDeadline).DoBool(messageRoom)
            .DoBuffer(lineFlags.data(), lineFlags.size()).DoBuffer(messageSettings.data(), messageSettings.size());
        a.Require(attachMode <= 1 && messageBearer <= 1 && smsDeadline <= clocks + smsTimeout, "P-series phone settings");
        for (auto& store : stores)
            for (auto& entry : store) {
                a.DoVector(entry, recordBytes);
                a.Require(entry.empty() || entry.size() == recordBytes, "P-series stored message");
            }
        a.DoBool(guestCall);
        a.Require(line.State(a), "P-series phone line");
    }
    template <typename A> void archiveLocks(A& a) {
        a.Require(card.Archive(a), "P-series card codes");
        a.Do8(phoneLock).DoBool(phoneLocked).DoBuffer(phoneCode.data(), phoneCode.size());
        a.Require(phoneLock <= 3, "P-series phone lock");
    }
    template <typename A> void archiveContext(A& a) { a.DoBool(contextOpen); }
    template <typename A> void archiveSettings(A& a) {
        a.Do8(signal).Require(signal <= maxSignal, "P-series phone signal");
        for (auto& byte : channels) a.Do8(byte);
        a.Require(channels[0] <= maxChannels, "P-series phone channels");
        a.Require(phoneBook.Archive(a), "P-series card phone book");
    }
    // The signal as a GSM modem gives it, 0 to 31. True when the bars change.
    bool setSignal(unsigned value);
    unsigned signalStrength() const { return signal; }
    uint8_t signalBars() const { return uint8_t((signal + 5) / 6 > 5 ? 5 : (signal + 5) / 6); }
    static constexpr unsigned maxSignal = 31, maxChannels = 20;
    // The states of the phone's, the card's and another phone book, 4 for ready.
    std::vector<uint8_t> phoneBookState() const { return {0, uint8_t(cardReady() ? 4 : 0), 0}; }
    // What the network tells the phone when its radio goes on or off.
    std::vector<Message> networkStatus(bool registered) const;

   private:
    Message messageRequest(const Request& request, bool hasCard, bool registered);
    Message callRequest(const Request& request, bool registered);
    void callEnded(uint8_t cause);
    Message packetRequest(const Request& request, bool registered);
    void tellContext(uint8_t status, uint32_t delay = 0);
    static constexpr uint8_t contextId = 1;
    bool contextOpen = false;
    uint8_t signal = maxSignal;
    // The network news channels to listen to, a count and two bytes each.
    std::array<uint8_t, 1 + 2 * maxChannels> channels{};
    std::array<uint32_t, 2> dataCount{};  // Bytes sent and received.
    static constexpr uint32_t laterClocks = 78'000'000;
    Message storeRequest(const Request& request);
    Message cardLockRequest(const Request& request);
    Message phoneLockRequest(const Request& request);
    Message phoneBookRequest(const Request& request, bool hasCard);
    frondRadio::SimLock card;
    frondRadio::SimPhoneBook phoneBook;
    // The phone's own lock: 0 off, 1 at power on, 2 when the card changes.
    static constexpr uint8_t lockAtPowerOn = 1;
    static constexpr unsigned codeBytes = 9;  // Digits as text, ended by 0.
    uint8_t phoneLock = 0;
    bool phoneLocked = false;
    std::array<char, codeBytes> phoneCode{'0', '0', '0', '0'};
    // A message as the phone and the card keep it: status, service centre and TPDU.
    static constexpr unsigned recordBytes = 0xb2;
    static constexpr uint64_t smsTimeout = 2 * 156'000'000ull;
    frondRadio::PhoneLine line;
    // The line carries one call. A call the phone has when a session opens has ended.
    static constexpr uint8_t callId = 1;
    static constexpr unsigned numberBytes = 33;
    bool guestCall = false;
    uint64_t dialled = 0;  // The time of the last look at the line.
    std::vector<Message> calls;
    uint8_t attachMode = 0;
    uint8_t messageBearer = 0;
    uint8_t messageReference = 0;
    uint64_t smsDeadline = 0;  // When the phone has taken the last message, 0 for none.
    bool messageRoom = false;
    std::array<uint8_t, 4> lineFlags{};
    std::array<uint8_t, 0x32> messageSettings = defaultMessageSettings();
    std::array<std::array<std::vector<uint8_t>, 10>, 2> stores;
    static std::array<uint8_t, 0x32> defaultMessageSettings();
};

#endif
