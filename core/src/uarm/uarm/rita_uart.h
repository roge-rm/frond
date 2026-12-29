#ifndef FROND_RITA_UART_H
#define FROND_RITA_UART_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

class RitaUart {
   public:
    using Transmit = void (*)(void*, unsigned, uint8_t);

    void connect(Transmit callback, void* context, unsigned channel);
    void setBaudBase(uint32_t rate) { baudBase = rate; }
    void setRxLevel0(unsigned count) { rxLevel0 = count; }
    void setRxLevel1(unsigned count) { rxLevel1 = count; }
    void setRxLevel2(unsigned count) { rxLevel2 = count; }
    void restartRxTimeoutOnDivisorChange() { restartRxTimeout = true; }
    bool receive(uint8_t value);
    size_t receiveSpace() const { return wireCapacity - rxWire.size(); }
    void setInputs(uint8_t inputs);
    void signalBreak() { lineBreak = true; }
    bool breakPending() const { return lineBreak; }
    void discardExternalInput();
    bool irq() const { return interrupt() != 1; }
    bool externalInputPending() const { return !rxWire.empty(); }
    bool idleInMode(uint32_t rate, uint8_t line, uint8_t fifo, uint8_t interrupts, uint8_t modem) const {
        return baud() == rate && lcr == line && fifoControl == fifo && ier == interrupts && mcr == modem &&
               rx.empty() && rxWire.empty() && tx.empty();
    }
    bool internalLoopback() const { return mcr & 0x10; }
    uint64_t currentClock() const { return clocks; }
    uint32_t baud() const { return baudBase / (divisor ? divisor : 1); }
    uint8_t format() const { return lcr & 0x3f; }
    void advance(uint64_t now);
    void pauseClock(uint64_t now);
    void stampClock(uint64_t now) { clocks = now; }
    uint32_t clocksToEvent() const;
    uint8_t read(unsigned reg);
    void write(unsigned reg, uint8_t value);
    template <typename A> void archive(A& a, uint64_t now) {
        a.Do64(clocks).Do64(nextRx).Do64(nextTx).Do64(lastRx).Do16(divisor)
            .Do8(ier).Do8(lcr).Do8(mcr).Do8(fifoControl).Do8(scratch)
            .Do8(inputs).Do8(modemStatus).DoBool(txIrq).DoBool(overrun);
        archiveQueue(a, rx, capacity());
        archiveQueue(a, rxWire, wireCapacity);
        archiveQueue(a, tx, capacity());
        a.Require(clocks == now && lastRx <= clocks && (!nextTx || (!tx.empty() && nextTx > clocks)) &&
                      (rxWire.empty() || nextRx > clocks), "UART deadlines");
    }

   private:
    template <typename A>
    static void archiveQueue(A& a, std::deque<uint8_t>& queue, unsigned limit) {
        std::vector<uint8_t> values;
        if (!A::loading) values.assign(queue.begin(), queue.end());
        a.DoVector(values, limit);
        if (A::loading && a.ok()) queue.assign(values.begin(), values.end());
    }

    uint32_t baudBase = 921600;
    static constexpr size_t wireCapacity = 4096;
    unsigned capacity() const { return fifoControl & 1 ? 64 : 1; }
    unsigned threshold() const;
    uint64_t byteClocks() const;
    uint8_t interrupt() const;
    void updateModem();
    void armTransmit();

    std::deque<uint8_t> rx, rxWire, tx;
    uint64_t clocks = 0, nextRx = 0, nextTx = 0, lastRx = 0;
    uint16_t divisor = 1;
    uint8_t ier = 0, lcr = 0, mcr = 0, fifoControl = 0, scratch = 0;
    uint8_t inputs = 0, modemStatus = 0;
    unsigned rxLevel0 = 1, rxLevel1 = 16, rxLevel2 = 32;
    bool txIrq = true, overrun = false;
    bool restartRxTimeout = false;
    bool lineBreak = false;
    Transmit transmit = nullptr;
    void* context = nullptr;
    unsigned channel = 0;
};

#endif
