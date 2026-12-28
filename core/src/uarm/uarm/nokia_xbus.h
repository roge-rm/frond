#ifndef FROND_NOKIA_XBUS_H
#define FROND_NOKIA_XBUS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

// The phone's end of the Xbus link, the serial link between the phone and the computer in Nokia's
// two-processor phones. It starts the link, acknowledges frames and repeats its own until they are
// acknowledged. What the messages mean is up to the receiver.
//
// Every frame starts with four bytes: a type, two bytes that depend on it and a CRC-8.
class NokiaXbus {
   public:
    using Receive = void (*)(void* context, const uint8_t* message, size_t size, uint64_t now);

    // Times are in clocks of the given rate.
    explicit NokiaXbus(uint64_t clockHz) : clockHz(clockHz) {}
    void setReceiver(Receive callback, void* context);

    // The computer's request line. Its driver pulses it high once when it starts, and the phone answers
    // by starting the link.
    void setRequest(bool high, uint64_t now);
    // Bytes from the computer, and to it. read() is only valid while pending().
    void write(uint8_t byte, uint64_t now);
    bool pending() const { return !out.empty(); }
    // Part of a frame has gone. The rest follows without a new wake-up.
    bool midFrame() const { return sent != 0; }
    uint8_t read(uint64_t now);
    // The computer's CTS. It goes off after each header and each payload and comes back once the phone has
    // taken it in. The computer's driver waits for that before it calls the transfer done.
    bool ready() const { return readyAt == UINT64_MAX; }
    // Queues a message of up to 65535 bytes. Drops it while the link is down.
    void send(std::vector<uint8_t> message, uint64_t now);

    bool connected() const { return state == State::up; }
    bool canSendData() const { return connected() && ready() && out.empty() && !waitingForAck && !headSize && !payloadLeft; }
    // The next time tick() has something to do. A tick while bytes still wait means the computer slept
    // through the last wake-up.
    uint64_t deadline() const { return timer < readyAt ? timer : readyAt; }
    void tick(uint64_t now);

    // The link's place in its conversation, for StateWriter and StateReader.
    template <class A> void archive(A& a);

    static uint8_t crc(const uint8_t* bytes, size_t size);

   private:
    enum class State : uint8_t { off, connecting, up };
    std::vector<uint8_t>& header(uint8_t type, uint8_t first, uint8_t second);
    void start(uint64_t now);
    void take(uint64_t now);
    void frame(uint64_t now);
    void payload(uint64_t now);
    void transmit(uint64_t now);
    void dataFrame(uint64_t now);

    uint64_t clockHz;
    Receive receive = nullptr;
    void* receiveContext = nullptr;
    State state = State::off;
    uint8_t txSequence = 0, rxSequence = 0, frameSequence = 0;
    bool waitingForAck = false, request = false;
    unsigned tries = 0;
    uint64_t timer = UINT64_MAX, readyAt = UINT64_MAX;
    std::array<uint8_t, 4> head{};
    size_t headSize = 0, messageSize = 0, payloadLeft = 0;
    std::deque<uint8_t> in;
    std::vector<uint8_t> message;
    std::deque<std::vector<uint8_t>> out;
    size_t sent = 0;
    std::deque<std::vector<uint8_t>> queue;
};

template <class A> void NokiaXbus::archive(A& a) {
    constexpr uint32_t queueLimit = 4096, messageLimit = 70000;
    const auto size = [&](size_t& value) {
        uint64_t n = value;
        a.Do64(n);
        value = size_t(n);
    };
    const auto list = [&](std::deque<std::vector<uint8_t>>& all) {
        uint32_t count = uint32_t(all.size());
        a.Do32(count).Require(count <= queueLimit, "phone link queue");
        if (!a.ok()) return;
        all.resize(count);
        for (auto& bytes : all) a.DoVector(bytes, messageLimit).Require(!bytes.empty(), "phone link message");
    };
    a.DoEnum(state, 3).Do8(txSequence).Do8(rxSequence).Do8(frameSequence).DoBool(waitingForAck).DoBool(request)
        .Do32(tries).Do64(timer).Do64(readyAt).DoBuffer(head.data(), head.size());
    size(headSize);
    size(messageSize);
    size(payloadLeft);
    std::vector<uint8_t> waiting(in.begin(), in.end());
    a.DoVector(waiting, messageLimit).DoVector(message, messageLimit);
    in.assign(waiting.begin(), waiting.end());
    list(out);
    size(sent);
    list(queue);
    a.Require(headSize <= head.size() && payloadLeft <= messageLimit && (!sent || (!out.empty() && sent < out.front().size())) &&
                  (!waitingForAck || !queue.empty()), "phone link");
}

#endif
