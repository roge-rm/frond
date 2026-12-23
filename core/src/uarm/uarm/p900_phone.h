#ifndef FROND_P900_PHONE_H
#define FROND_P900_PHONE_H

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include "radio/PhoneLine.h"

// The Ereq phone services of the Sony Ericsson P800, P900 and P910.
class P900Phone {
   public:
    struct Request {
        uint8_t service;
        uint16_t signal;
        const uint8_t* data;
        unsigned size;
        std::string_view model;  // The name the phone gives itself.
        uint8_t operator[](unsigned i) const { return i < size ? data[i] : 0; }
    };
    struct Message {
        uint16_t signal = 0;
        std::vector<uint8_t> data;
    };
    // A reply signal for requests that only tell the phone something.
    static constexpr uint16_t noReply = 0xffff;
    // The reply has signal 0 when the service doesn't know this request.
    Message request(const Request& request, bool card, bool registered);
    // A signal for a message waiting on the line, if the phone isn't still busy with one.
    Message incomingSms(uint64_t clocks);
    // What the line and the phone's own call requests have to tell the phone since the last time.
    std::vector<Message> callEvents(uint64_t clocks);
    void endCall();
    // The phone's software starts and says itself when it can take messages.
    // A call from a loaded session still has to be ended after its line is gone.
    bool lineReady() const { return line.Connected() || guestCall; }
    void restarted() { messageRoom = false; smsDeadline = 0; endCall(); guestCall = false; calls.clear(); }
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
    // What the network tells the phone when its radio goes on or off.
    std::vector<Message> networkStatus(bool registered) const;

   private:
    Message messageRequest(const Request& request, bool card, bool registered);
    Message callRequest(const Request& request, bool registered);
    void callEnded(uint8_t cause);
    Message storeRequest(const Request& request);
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
