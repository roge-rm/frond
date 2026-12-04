#pragma once

#include "v30_cpu.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace sibo {

class UnmappedAsic9Port : public std::runtime_error {
public:
    UnmappedAsic9Port(uint16_t port, bool write);

    const uint16_t port;
    const bool write;
};

class SerialSlave {
public:
    enum class Frame { null, control, data };

    virtual void transmit(Frame frame, uint8_t value) = 0;
    virtual uint8_t receive() = 0;
    virtual uint64_t serialEvent() const { return std::numeric_limits<uint64_t>::max(); }
    virtual void advanceSerial(uint64_t) {}
    virtual void setSerialClock(bool, uint64_t) {}
    virtual ~SerialSlave() = default;
};

class ExpansionIo {
public:
    virtual uint8_t read(unsigned reg) = 0;
    virtual void write(unsigned reg, uint8_t value) = 0;
    virtual uint64_t deadline() const = 0;
    virtual void advance(uint64_t now) = 0;
    virtual void configureMx(uint16_t, uint8_t) {}
protected:
    ~ExpansionIo() = default;
};

class Asic9 final : public v30::Bus {
public:
    static constexpr uint32_t oscillatorHz = 7680000;
    static constexpr uint32_t mxHz = 27648000;

    enum class Interrupt : uint8_t {
        codec, tick, slave, external0, external1, external2, frc1, frc2, mxUartA, mxUartB
    };
    enum class Shade : uint8_t { white, grey, black };

    struct Pins {
        virtual ~Pins() = default;
        virtual uint16_t portAB(uint8_t columns) { (void)columns; return 0; }
        virtual uint8_t keyboardColumn(unsigned) { return 0; }
        virtual uint16_t portCD() { return 0; }
        virtual void driveAB(uint16_t, uint16_t) {}
        virtual bool writeExpansionLatch(uint8_t) { return false; }
        virtual uint8_t powerInputs() const { return 0; }
        virtual void driveCD(uint16_t, uint16_t) {}
        virtual void tone(int16_t, uint64_t) {}
        virtual void buzzer(bool, uint64_t) {}
        virtual uint8_t record() { return 0xd5; } // A-law silence
        virtual void play(uint8_t, uint64_t) {}
    };

    // RAM, ROM and the optional pins and slaves are owned by the board.
    // ASIC9 RAM is fitted in up to four banks of the same size.
    Asic9(std::vector<uint8_t>& ram, const std::vector<uint8_t>& rom,
          unsigned ramBankBytes, Pins* pins = nullptr, bool cold = true,
          uint32_t cpuHz = oscillatorHz, bool mx = false, bool asic1 = false);

    // Advance elapsed time in 7.68 MHz oscillator clocks.
    void advance(uint64_t clocks);
    uint64_t clocksToEvent() const;
    uint64_t cpuClockCount() const { return cpuTicks; }
    void advanceCpu(uint64_t clocks);
    void beginCpuStep() { repeatDivider = clockDivider(); }
    bool blockWritesAllowed() const { return !protection; }
    bool standbyArmed() const;
    unsigned clockDivider() const {
        if (asic1) return 2;
        return mx ? ((mxMemoryControl & 0xff) == 0x44 ? 3 : 1) : (control & 1 ? 1 : 2);
    }
    int irqVector() const;
    bool takeNmi();
    void externalInterrupt(unsigned input, bool active);
    void mxUartInterrupt(bool uartB, bool active);
    void slaveInterrupt(bool active);
    void setMains(bool present);
    void setBattery(bool present, bool critical);
    void setDoor(bool open);
    void setKeyboard(bool active, bool wake);
    void setKeyboard(bool active) { setKeyboard(active, active); }
    // Channel indices 0 through 4 match ASIC9 channel bits. ASIC2 uses channels 0 through 7.
    void connectSerial(unsigned channel, SerialSlave* slave);
    // After the host synchronizes the board and changes the UART deadline.
    void serialTimingChanged();
    void connectExpansionIo(ExpansionIo* io);

    uint8_t postCode() const { return post; }
    bool lcdEnabled() const;
    unsigned lcdWidth() const;
    unsigned lcdHeight() const;
    Shade pixel(unsigned x, unsigned y) const;
    uint64_t synchronizedClocks() const { return peripheralClocks; }
    uint64_t peripheralClockCount() const { return peripheralClocks + deferredClocks; }
    bool recording() const;
    unsigned lcdBias() const { return bootLatch & 15; }

    uint8_t read8(uint32_t address) override;
    uint16_t read16(uint32_t address) override;
    void write8(uint32_t address, uint8_t value) override;
    void write16(uint32_t address, uint16_t value) override;
    uint8_t in8(uint16_t port) override;
    void out8(uint16_t port, uint8_t value) override;
    uint16_t in16(uint16_t port) override;
    void out16(uint16_t port, uint16_t value) override;
    void acknowledgeIrq(unsigned vector) override;
    unsigned waitStates(bool io) const override;
    bool advanceRepeat(v30::Cpu& cpu, unsigned clocks) override;
    const uint8_t* romPage(uint32_t address) const override;
    bool blockIoSafe(uint16_t port, bool write) const override;
    void advanceBlock(unsigned clocks) override;
    bool busy() override { return serialClocks > deferredClocks; }

private:
    struct Clock {
        uint32_t phase = 0;
        uint64_t elapse(uint64_t clocks, uint32_t period);
    };
    struct Counter {
        Clock clock;
        uint16_t value = 0;
        uint16_t reload = 0;
        uint64_t count(uint64_t pulses, bool prescale);
        uint64_t untilZero(unsigned period, bool prescale) const;
    };

    std::vector<uint8_t>& ram;
    const std::vector<uint8_t>& rom;
    const unsigned ramBankBytes;
    const unsigned ramBanks;
    unsigned ramWindowShift = 16;
    unsigned ramOffsetMask = 0xffff;
    const uint32_t rateDivisor;
    const uint32_t rateMultiplier;
    uint32_t clockRemainder = 0;
    unsigned repeatDivider = 2;
    uint64_t cpuTicks = 0;
    uint64_t deferredClocks = 0;
    uint64_t nextEvent = oscillatorHz / 32;
    Pins* const pins;
    std::array<SerialSlave*, 8> slaves{};
    ExpansionIo* expansionIo = nullptr;
    const bool mx, asic1;
    std::array<uint8_t, 4> indexedAsic2{};
    uint8_t asic2Index = 0, keySelect = 0, asic2Control = 0;
    uint8_t powerControl = 0, powerDac = 16;
    bool coldStart = false, onKey = false, resetFlagAsic2 = true;
    std::array<unsigned, 2> toneHz{}, tonePhase{};
    unsigned tickPeriod() const;
    void setTone(uint8_t code);
    void renderTone(uint64_t samples);
    unsigned frcPeriod() const;
    bool frcPrescale() const;
    bool selected(unsigned channel) const;
    bool continuousClock(unsigned channel) const;
    unsigned frameClocks() const;
    void updateSerialClocks();
    uint8_t readAsic2(uint16_t port);
    void writeAsic2(uint16_t port, uint8_t value);
    uint16_t mxMemoryControl = 0x00ee;
    std::array<uint16_t, 7> mxRegisters{};
    Clock tickClock, rtcClock, codecClock;
    uint64_t peripheralClocks = 0;
    uint64_t watchdogDeadline = 3 * (oscillatorHz / 4);
    Counter frc1, frc2;
    uint32_t rtc = 0;
    uint8_t post = 0;
    uint16_t control = 0, extra = 0, status;
    uint16_t lcdSize = 0, lcdControl = 0, pump = 0;
    uint16_t ramPages = 0, romPages = 0;
    uint16_t protectLower = 0, protectUpper = 0;
    uint16_t dataAB = 0, dataCD = 0, directionAB = 0, directionCD = 0;
    bool protection = false, pendingNmi = false, buzzerLevel = false;
    bool doorOpen = false, slaveLine = false;
    bool batteryPresent = true, criticalBattery = false, batteryNmiWaiting = false;
    uint16_t pending = 0, mask = 0, inService = 0;
    std::array<uint8_t, 16> codec{};
    unsigned codecHead = 0, codecSize = 0;
    uint8_t bootLatch = 0;
    uint8_t channelSelect = 0, serialControl = 0, serialData = 0;
    uint32_t serialClocks = 0;

    uint64_t clocksToPeripheralEvent() const;
    void synchronize();
    void elapse(uint64_t clocks);
    uint32_t translated(uint32_t address) const;
    bool rejectWrite(uint32_t mapped);
    size_t ramIndex(uint32_t address) const;
    uint8_t readRam(uint32_t address) const;
    uint16_t readPort(uint16_t port, uint16_t lanes);
    void writePort(uint16_t port, uint16_t value, uint16_t lanes);
    void setStatus(uint16_t bit, bool active);
    void raiseNmi(uint16_t bit);
    void updateAsic2DoorNmi();
    void checkBatteryNmi();
    void setInterrupt(Interrupt interrupt, bool active);
    void sound(uint64_t samples);
    uint8_t popCodec();
    void pushCodec(uint8_t sample);
    uint8_t columns() const;
    void driveBuzzer(bool level, uint64_t clocks);
    void transmit(SerialSlave::Frame frame, uint8_t value);
    uint8_t receive();
};

}
