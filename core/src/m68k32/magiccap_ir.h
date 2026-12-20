#pragma once

#include <array>
#include <cstdint>
#include "HostUartPort.h"
#include "SerialHostRoute.h"

namespace MagicCap {

class Infrared {
   public:
    static constexpr uint16_t receiveReady = 0x4000;
    static constexpr uint16_t receiveComplete = 0x0200;
    static constexpr uint16_t transmitReady = 0x1000;
    static constexpr uint16_t receiveEnd = 0x0400;
    static constexpr uint16_t receiveStart = 0x0100;
    static constexpr uint16_t receiveDetected = 0x0080;
    static constexpr uint16_t remoteReady = 0x0040;
    static constexpr uint32_t baud = 38400;

    bool listen() const { return control & 0x0e00; }
    bool transmitting() const { return (control & 0x9800) == 0x9800; }
    bool receiving() const { return listen() && !transmitting() && !remote(); }
    bool powered() const { return control & 0x9e00; }
    uint16_t status() const;
    void writeControl(uint16_t value);
    void writeData(uint16_t value);
    uint16_t readData();
    void attach(const SerialHostHooks* peer);
    void reset();
    uint16_t advance(uint32_t cycles, uint32_t clockHz, uint16_t pending);
    unsigned idleClocks(unsigned grant) const;
    bool active() const { return control || txPending || rxWord; }

    template <class Archive> void session(Archive& archive) {
        archive.Do16(control).Do16(txWord).Do16(rxWord).DoBool(txPending)
            .DoBool(txTrailer).Do32(countdown)
            .Require(countdown <= 100000, "infrared transfer phase");
    }
    void restore(const Infrared& source) {
        reset();
        control = source.control;
        txWord = source.txWord;
        rxWord = source.rxWord;
        txPending = source.txPending;
        txTrailer = source.txTrailer;
        countdown = source.countdown;
    }
    void setRemoteLogger(void* context, void (*logger)(void*, uint16_t)) {
        remoteContext = context;
        remoteLogger = logger;
    }

   private:
    bool remote() const { return (control & 0x1900) == 0x0900; }
    bool receiveFrame();
    void send(uint16_t value);

    const SerialHostHooks* hooks{};
    void* remoteContext{};
    void (*remoteLogger)(void*, uint16_t){};
    uint16_t control{};
    uint16_t txWord{}, rxWord{};
    bool txPending{}, txTrailer{}, wireEscape{};
    std::array<uint8_t, 8192> frame{};
    unsigned frameSize{}, frameRead{};
    bool frameReady{}, frameOverflow{}, completePending{};
    bool wireActive{};
    unsigned countdown{};
};

}  // namespace MagicCap
