#include "nokia_xbus.h"

#include <utility>

namespace {
constexpr uint8_t typeReset = 0x01, typeConnect = 0x10, typeData = 0x20, typeAck = 0x30, typePing = 0xf0;
// The phone counts its own data frames from the set bit, the computer from the clear one.
constexpr uint8_t sequenceBit = 8;
constexpr unsigned maxTries = 6;
// The computer's driver uses 150 ms and six tries for its own frames.
constexpr unsigned ackTimeoutMs = 150;
constexpr unsigned connectIntervalMs = 100;
// The driver needs about 2 ms after its pulse before it can take a frame.
constexpr unsigned startDelayMs = 10;
constexpr unsigned turnaroundUs = 50;
}

uint8_t NokiaXbus::crc(const uint8_t* bytes, size_t size) {
    uint8_t value = 0;
    while (size--) {
        value ^= *bytes++;
        for (unsigned bit = 0; bit < 8; ++bit) value = value & 0x80 ? value << 1 ^ 0x07 : value << 1;
    }
    return value;
}

void NokiaXbus::setReceiver(Receive callback, void* context) {
    receive = callback;
    receiveContext = context;
}

void NokiaXbus::setRequest(bool high, uint64_t now) {
    const bool fell = request && !high;
    request = high;
    if (fell) start(now);
}

void NokiaXbus::start(uint64_t now) {
    state = State::connecting;
    txSequence = sequenceBit;
    rxSequence = 0;
    waitingForAck = false;
    headSize = payloadLeft = 0;
    readyAt = UINT64_MAX;
    in.clear();
    out.clear();
    sent = 0;
    queue.clear();
    timer = now + clockHz * startDelayMs / 1000;
}

std::vector<uint8_t>& NokiaXbus::header(uint8_t type, uint8_t first, uint8_t second) {
    out.push_back({type, first, second});
    out.back().push_back(crc(out.back().data(), 3));
    return out.back();
}

uint8_t NokiaXbus::read(uint64_t now) {
    const uint8_t byte = out.front()[sent++];
    if (sent == out.front().size()) {
        out.pop_front();
        sent = 0;
    }
    // The wait for an acknowledgement starts once the frame has gone.
    if (out.empty() && waitingForAck) timer = now + clockHz * ackTimeoutMs / 1000;
    return byte;
}

void NokiaXbus::write(uint8_t byte, uint64_t now) {
    if (state == State::off) return;
    in.push_back(byte);
    take(now);
}

// Up to the end of the next header or payload.
void NokiaXbus::take(uint64_t now) {
    while (ready() && !in.empty()) {
        const uint8_t byte = in.front();
        in.pop_front();
        if (payloadLeft) {
            if (message.size() < messageSize) message.push_back(byte);
            if (!--payloadLeft) readyAt = now + clockHz * turnaroundUs / 1000000;
            continue;
        }
        // A reset is a single byte with no CRC.
        if (!headSize && byte == typeReset) continue;
        head[headSize++] = byte;
        if (headSize < head.size()) continue;
        if (crc(head.data(), 3) == head[3]) {
            readyAt = now + clockHz * turnaroundUs / 1000000;
        } else {
            // Look for a header that starts one byte later.
            head = {head[1], head[2], head[3], 0};
            headSize = 3;
        }
    }
}

void NokiaXbus::frame(uint64_t now) {
    switch (head[0] & ~sequenceBit) {
        case typeConnect:
            header(typeAck, typeConnect, 0);
            state = State::up;
            txSequence = sequenceBit;
            rxSequence = 0;
            waitingForAck = false;
            timer = UINT64_MAX;
            queue.clear();
            break;
        case typeAck:
            if (waitingForAck && head[1] == (typeData | txSequence)) {
                txSequence ^= sequenceBit;
                waitingForAck = false;
                timer = UINT64_MAX;
                queue.pop_front();
                transmit(now);
            }
            break;
        case typePing:
            header(typeAck, typePing, 0);
            break;
        case typeData:
            if (state != State::up) break;
            messageSize = size_t(head[1]) << 8 | head[2];
            // An odd message is followed by one filler byte.
            payloadLeft = (messageSize + 1) & ~size_t(1);
            frameSequence = head[0] & sequenceBit;
            message.clear();
            if (!payloadLeft) payload(now);
            break;
    }
}

void NokiaXbus::payload(uint64_t now) {
    header(typeAck, typeData | frameSequence, 0);
    // A repeat of the last frame is acknowledged again and dropped.
    if (frameSequence != rxSequence) return;
    rxSequence ^= sequenceBit;
    if (receive) receive(receiveContext, message.data(), message.size(), now);
}

void NokiaXbus::send(std::vector<uint8_t> bytes, uint64_t now) {
    if (state != State::up || bytes.empty() || bytes.size() > UINT16_MAX) return;
    queue.push_back(std::move(bytes));
    transmit(now);
}

void NokiaXbus::transmit(uint64_t now) {
    if (waitingForAck || queue.empty()) return;
    waitingForAck = true;
    tries = maxTries;
    dataFrame(now);
}

void NokiaXbus::dataFrame(uint64_t now) {
    --tries;
    const auto& bytes = queue.front();
    auto& data = header(typeData | txSequence, bytes.size() >> 8, bytes.size());
    data.insert(data.end(), bytes.begin(), bytes.end());
    if (bytes.size() & 1) data.push_back(0);
    timer = now + clockHz * ackTimeoutMs / 1000;
}

void NokiaXbus::tick(uint64_t now) {
    if (now >= readyAt) {
        readyAt = UINT64_MAX;
        if (headSize) {
            headSize = 0;
            frame(now);
        } else payload(now);
        take(now);
    }
    if (now < timer) return;
    if (state == State::connecting) {
        timer = now + clockHz * connectIntervalMs / 1000;
        if (out.empty()) header(typeConnect, 0, 0);
    } else if (state == State::up && waitingForAck) {
        timer = now + clockHz * ackTimeoutMs / 1000;
        // Frames the computer hasn't taken yet aren't repeated.
        if (!out.empty()) return;
        if (tries) dataFrame(now);
        else start(now);
    } else timer = UINT64_MAX;
}
