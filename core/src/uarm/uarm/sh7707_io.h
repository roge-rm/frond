#pragma once

#include <array>
#include <cstdint>

namespace Sh7707 {

class Io {
   public:
    enum class Port { a, b, c, d, e, f, g, h, j, k, l, sc };

    struct Hooks {
        void* context{};
        uint16_t (*adcSample)(void*, unsigned channel){};
        void (*dacOutput)(void*, unsigned channel, uint8_t value, bool enabled){};
        void (*serialTransmit)(void*, unsigned channel, uint8_t value, bool irda){};
        void (*gpioChanged)(void*, Port port){};
        void (*infraredChanged)(void*){};
        void (*cardControlChanged)(void*, unsigned, uint8_t, uint8_t){};
    };

    struct LcdFrame {
        uint32_t upperAddress;
        uint32_t lowerAddress;
        unsigned width;
        unsigned height;
        unsigned bitsPerPixel;
        unsigned mode;
        unsigned bytesPerScreen;
        bool displayOn;
        bool dmaOn;
        bool linearByteAddress;
    };

    Io() = default;
    explicit Io(Hooks hooks) : hooks(hooks) {}

    void reset(bool powerOn);
    bool read(uint32_t address, unsigned size, uint32_t& value);
    bool write(uint32_t address, unsigned size, uint32_t value);
    void advance(uint64_t peripheralCycles, uint8_t stbcr = 0, uint8_t stbcr2 = 0);
    void advanceLcd(uint64_t busCycles);
    uint64_t idlePeripheralLimit() const;
    uint64_t idleBusLimit() const;
    uint64_t deadlineGeneration() const { return inputGeneration; }
    void enterStandby();
    void leaveStandby() { standby = false; }
    bool dmaRead(uint32_t address, unsigned size, uint32_t& value);

    uint32_t moduleInterrupts() const;
    uint64_t interruptGeneration() const { return irqGeneration; }
    bool interruptPending(uint16_t event2) const;
    struct PintPins { uint16_t levels; uint16_t inputs; };
    PintPins gpioPintPins() const { return pintPins; }
    uint16_t dmaRequests() const;
    bool dmaRequested(uint16_t event2) const;
    void dmaAcknowledged(uint16_t event2);

    void setGpioInput(Port port, uint8_t mask, uint8_t levels);
    uint8_t gpioOutput(Port port) const;
    uint8_t gpioOutputMask(Port port) const;

    // These are the pin levels in PCCnISR bit order.
    void setCardPins(unsigned socket, uint8_t levels);
    uint8_t cardControl(unsigned socket) const;
    uint8_t pccInterrupts(unsigned socket) const;
    uint16_t pccInterruptFlags() const;

    // Byte-level endpoints. External serial clocks supply bit clocks separately.
    void receiveSerial(unsigned channel, uint8_t data, bool framingError = false,
                       bool parityError = false);
    void setSerialCts(bool high) {
        if (serialCts != high) ++inputGeneration;
        serialCts = high;
    }
    bool serialRts() const;
    struct SerialMode {
        unsigned bitCycles, frameBits, format;
        bool receive, transmit, receiveRoom;
    };
    SerialMode serialMode(unsigned channel) const;
    bool infraredEnabled() const { return !standby && !serialStopped(1) && irdaMode(1); }
    uint32_t serialReceiveDisables(unsigned channel) const { return serialDisables[channel]; }
    void clockSerial(unsigned channel, uint64_t bitClocks);

    void setAdcTrigger(bool high);
    uint8_t dacLevel(unsigned channel) const { return dacData[channel]; }
    bool dacOutputEnabled(unsigned channel) const;
    LcdFrame lcdFrame() const;
    const std::array<uint16_t, 16>& lcdPalette() const { return palette; }

   private:
    struct Fifo {
        std::array<uint8_t, 16> data{};
        unsigned head{};
        unsigned count{};
        void push(uint8_t value);
        uint8_t pop();
    };

    struct Serial {
        explicit Serial(bool sci = false) : status(sci ? 0x84 : 0x60) {}

        Fifo tx;
        Fifo rx;
        Fifo rxErrors;
        uint16_t status;
        uint16_t statusRead{};
        uint8_t mode{};
        uint8_t rate{0xff};
        uint8_t control{};
        uint8_t fifoControl{};
        uint8_t shiftOut{};
        uint8_t dataOut{0xff};
        uint8_t dataIn{};
        bool rxFramingError{};
        bool rxBreak{};
        uint64_t txRemaining{};
        uint64_t rxTimeout{};
    };

    struct Card {
        uint8_t pins{0xff};
        uint8_t control{};
        uint8_t change{};
        uint8_t enable{};
    };

    Hooks hooks{};
    uint64_t inputGeneration{};
    uint64_t irqGeneration{};
    std::array<Serial, 3> serial{Serial(true), Serial(), Serial()};
    bool serialCts{};
    std::array<uint32_t, 3> serialDisables{};
    std::array<Card, 2> cards{};
    std::array<uint16_t, 12> portControl{
        0, 0, 0xaaaa, 0xaaaa, 0xaaaa, 0xaaaa, 0xaaaa, 0xaaaa, 0, 0, 0, 0xa888};
    std::array<uint8_t, 12> portData{};
    std::array<uint8_t, 12> portInputs{};
    std::array<uint8_t, 12> portDriven{};
    PintPins pintPins{};

    void updatePintPins();

    uint8_t adcStatus{};
    uint8_t adcControl{0x3f};
    uint8_t adcLowLatch{};
    bool adcEndRead{};
    bool adcTrigger{true};
    uint8_t adcMode{};
    unsigned adcChannel{};
    unsigned adcRemaining{};
    unsigned adcSampleAt{};
    uint16_t adcSample{};
    std::array<uint16_t, 4> adcResults{};

    std::array<uint8_t, 2> dacData{};
    uint8_t dacControl{0x1f};
    uint8_t lcdIndex{};
    std::array<uint16_t, 7> lcdDisplay{};
    std::array<uint16_t, 16> palette{};
    std::array<uint16_t, 5> lcdDma{};
    bool lcdInterrupt{};
    bool lcdIrqEnable{};
    uint64_t lcdDot{};
    uint64_t lcdRemainder{};
    bool standby{};
    uint8_t stbcr{};
    uint8_t stbcr2{};
    uint8_t serialAccesses{};

    uint8_t gpioInputMask(Port port) const;
    uint8_t readGpio(Port port) const;
    uint8_t cardStatusChange(unsigned socket) const;
    bool readSerial(unsigned channel, unsigned reg, unsigned size, uint32_t& value);
    bool writeSerial(unsigned channel, unsigned reg, unsigned size, uint32_t value);
    bool serialStopped(unsigned channel) const;
    bool irdaMode(unsigned channel) const;
    void infraredChanged() const;
    unsigned serialBitCycles(unsigned channel) const;
    unsigned serialFrameBits(unsigned channel) const;
    bool serialTransmitReady(unsigned channel) const;
    void startSerialTransmit(unsigned channel);
    void advanceSerial(unsigned channel, uint64_t clocks);

    void startAdc();
    void advanceAdc(uint64_t clocks);
    bool adcInterrupt() const;
    void resetAdc();
    void reportDac(unsigned channel);
    struct LcdTiming {
        uint64_t frameDots;
        uint64_t retraceDot;
        unsigned cycleShift;
    };
    LcdTiming lcdTiming() const;
    uint64_t lcdDotsUntilRetrace(const LcdTiming& timing) const;
    bool readLcd(unsigned reg, uint32_t& value) const;
    bool writeLcd(unsigned reg, uint16_t value);
};

}  // namespace Sh7707
