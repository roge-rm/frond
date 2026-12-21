#ifndef FROND_SA1111_H
#define FROND_SA1111_H

#include <array>
#include <cstdint>
#include <functional>
#include <utility>

class StateWriter;
class StateReader;

class Sa1111 {
   public:
    enum class Port { a, b, c };
    struct CardPins {
        bool present = false, ready = false, writeProtect = false;
        bool vs1 = true, vs2 = true, bvd1 = false, bvd2 = false;
    };

    Sa1111();
    void reset();
    bool access(uint32_t offset, unsigned width, bool write, uint32_t& value);
    void advance(uint64_t ns);
    uint64_t nsToEvent() const;

    void setGpioInputs(Port port, uint8_t levels);
    uint8_t gpioLevels(Port port) const;
    uint8_t gpioOutputs(Port port) const;
    void setCardPins(unsigned socket, const CardPins& pins, bool detectEdge = true);
    uint32_t cardControl() const { return pccr; }
    bool cardAccess(unsigned socket, unsigned space, uint32_t offset, unsigned width, bool write, uint32_t& value);
    bool interrupt() const { return irq; }

    std::function<void(bool)> irqChanged;
    std::function<void(Port, uint8_t)> gpioChanged;
    std::function<uint16_t(uint16_t)> sspTransfer;
    std::function<bool(unsigned, unsigned, uint32_t, unsigned, bool, uint32_t&)> cardTransfer;
    std::function<void(unsigned, bool)> cardReset;
    std::function<void(bool)> dmaRequest;
    std::function<bool()> dmaGrant;
    std::function<bool(uint32_t, bool, uint32_t&)> dmaAccess;
    std::function<void(bool address, uint8_t)> l3Write;
    std::function<uint8_t()> l3Read;
    std::function<void(uint32_t)> audioOut;
    std::function<uint32_t()> audioIn;
    std::pair<uint32_t, uint32_t> audioRate() const;
    bool recording() const { return audioEnabled() && !(audioControl1 & 8); }

    void state(StateWriter& a);
    void state(StateReader& a);

   private:
    template <class A> void visitState(A& a);

    struct Fifo {
        std::array<uint32_t, 16> data{};
        unsigned head = 0, size = 0;
        bool push(uint32_t value);
        uint32_t pop();
        bool full() const { return size == data.size(); }
    };
    struct Gpio {
        uint8_t direction = 0xff, output = 0, input = 0xff;
        uint8_t sleepDirection = 0xff, sleepOutput = 0;
    };
    struct InterruptGroup {
        uint32_t raw = 0, pending = 0, wakePending = 0;
        uint32_t enable = 0, polarity = 0, wakeEnable = 0, wakePolarity = 0, test = 0;
    };
    struct AudioDma {
        std::array<uint32_t, 2> address{}, count{};
        uint32_t next = 0, remaining = 0, control = 0;
        bool active = false;
    };

    void setInterrupt(unsigned line, bool level, bool detectEdge = true);
    void pulseInterrupt(unsigned line);
    void updateIrq(bool retrigger = false);
    uint32_t interruptRegister(uint32_t offset, uint32_t value, uint32_t mask);
    uint32_t gpioRegister(uint32_t offset, uint32_t value, uint32_t mask);
    void notifyGpio(Port port, uint8_t before);

    uint32_t sspRegister(uint32_t offset, uint32_t value, uint32_t mask);
    bool sspEnabled() const;
    uint64_t sspPeriod() const;
    void sspStep();
    uint32_t sspStatus() const;
    void updateSspInterrupts();

    uint32_t audioRegister(uint32_t offset, uint32_t value, uint32_t mask);
    uint32_t dmaRegister(bool record, unsigned index, uint32_t value, uint32_t mask);
    bool audioEnabled() const;
    uint64_t audioPeriod() const;
    void audioStep();
    bool dmaReady(bool record) const;
    void dmaStep(bool record);
    void updateDmaInterrupts(bool record);
    uint32_t audioStatus() const;
    void updateAudioInterrupts();
    void resetAudio();

    bool sleeping() const { return skcr & 4; }
    uint32_t cardStatus() const;
    void schedule();
    void updateDmaRequest(bool asserted);

    uint32_t skcr = 0, smcr = 0, interruptTestSelect = 0;
    std::array<uint32_t, 9> clocks{};
    std::array<uint32_t, 73> usb{};
    std::array<std::array<uint32_t, 9>, 2> ps2{};
    std::array<Gpio, 3> gpio{};
    std::array<InterruptGroup, 2> interrupts{};
    std::array<CardPins, 2> cards{};
    uint32_t pccr = 0, pcssr = 0;
    bool irq = false, requestingDma = false;

    Fifo sspTx, sspRx, audioTx, audioRx;
    uint32_t sspControl0 = 0, sspControl1 = 0, sspSticky = 0;
    uint32_t audioControl0 = 0, audioControl1 = 0, audioControl2 = 0, audioSticky = 0;
    uint32_t l3Address = 0, l3Data = 0;
    std::array<uint32_t, 4> acLink{};
    std::array<AudioDma, 2> dma{};
    uint64_t sspNext = 0, audioNext = 0, dmaNext = 0;
};

#endif
