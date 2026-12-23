#ifndef FROND_NOKIA_ISI_H
#define FROND_NOKIA_ISI_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <vector>

// The phone side of Nokia's ISI messages. It takes a request and sends the answers and indications a phone
// would, whatever link carries them. It has no radio.
class NokiaIsi {
   public:
    using Send = void (*)(void* context, std::vector<uint8_t> message, uint64_t now);

    // Where a message keeps its fields. The length is low byte first and counts from toObject.
    static constexpr size_t media = 0, toDevice = 1, fromDevice = 2, resource = 3, length = 4, toObject = 6,
                            fromObject = 7, transaction = 8, messageId = 9, header = 10;

    // Times are in clocks of the given rate.
    explicit NokiaIsi(uint64_t clockHz) : clockHz(clockHz) {}
    void setSender(Send callback, void* context);
    // The phone's own clock, in seconds since the start of 2000. Without one it says its time isn't set.
    void setClock(uint32_t seconds, uint64_t now) { clockSet = seconds - now / clockHz; }

    // With the VirtualSim or with no SIM. Set it before the computer starts.
    void setSim(bool inserted) { sim = inserted; }

    void receive(const uint8_t* message, size_t size, uint64_t now);

   private:
    struct Request;
    void reply(const Request& request, uint8_t id, std::vector<uint8_t> data);
    void state(const Request& request);
    void clock(const Request& request);
    void memory(const Request& request);
    void security(const Request& request);
    void card(const Request& request);
    void registration(const Request& request);
    void audio(const Request& request);
    void energy(const Request& request);
    void information(const Request& request);

    uint64_t clockHz;
    Send send = nullptr;
    void* sendContext = nullptr;
    std::optional<uint32_t> clockSet;
    // The records the computer keeps in the phone's permanent memory, by group and number.
    std::map<uint16_t, std::vector<uint8_t>> records;
    std::map<uint8_t, uint8_t> settings;
    bool sim = false;
};

#endif
