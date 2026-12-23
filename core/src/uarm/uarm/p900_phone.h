#ifndef FROND_P900_PHONE_H
#define FROND_P900_PHONE_H

#include <cstdint>
#include <deque>
#include <vector>

// The Ereq phone services of the Sony Ericsson P800, P900 and P910.
class P900Phone {
   public:
    struct Request {
        uint8_t service;
        uint16_t signal;
        const uint8_t* data;
        unsigned size;
        uint8_t operator[](unsigned i) const { return i < size ? data[i] : 0; }
    };
    struct Message {
        uint16_t signal = 0;
        std::vector<uint8_t> data;
    };
    // A reply signal for requests that only tell the phone something.
    static constexpr uint16_t noReply = 0xffff;
    // The reply has signal 0 when the service doesn't know this request.
    Message request(const Request& request, bool card);
    template <typename A> void archive(A& a) { a.Do8(attachMode).Require(attachMode <= 1, "P-series attach mode"); }
    // What the network tells the phone when its radio goes on or off.
    std::vector<Message> networkStatus(bool registered) const;

   private:
    uint8_t attachMode = 0;
};

#endif
