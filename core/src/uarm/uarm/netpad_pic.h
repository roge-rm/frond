#ifndef FROND_NETPAD_PIC_H
#define FROND_NETPAD_PIC_H

#include <array>
#include <cstdint>

class NetPadPic {
   public:
    enum class Pack { liIon, niMh };
    struct Power {
        Pack pack = Pack::liIon;
        unsigned mainMv = 8100, backupMv = 3000, remainingMah = 800;
        int temperatureC = 25;
        bool mains = false, charging = false;
    };

    explicit NetPadPic(bool version247 = false) : version247(version247) {}
    void setPower(const Power& power);
    const Power& power() const { return powerIn; }
    unsigned capacityMah() const;
    uint16_t adc(unsigned channel) const;
    void setBoardOptions(bool transflective, bool scanner);
    void drive(bool clockReleased, bool dataReleased);
    template <class A> void capture(A& a) {
        a.DoEnum(bus, 5).DoBool(scl).DoBool(sda).DoBool(pullDown)
            .DoBool(addressByte).DoBool(reading).DoBool(addressed).DoBool(ackClock).DoBool(masterAck)
            .DoBool(waitingForData).DoBool(irq).DoBool(bootloader).DoBool(resetVector)
            .Do32(bits).Do32(reprogramBytes).Do32(bootloaderBytes)
            .Do8(shift).Do8(command).Do8(cursor).Do8(control[0]).Do8(control[1])
            .Do8(batteryBank).Do8(batteryIndex).Do8(batteryRequest).Do8(batterySample)
            .DoBuffer(eeprom.data(), eeprom.size()).DoBool(batteryChanged)
            .DoEnum(powerIn.pack, 2).Do32(powerIn.mainMv).Do32(powerIn.backupMv).Do32(powerIn.remainingMah)
            .DoBool(powerIn.mains).DoBool(powerIn.charging);
        uint32_t temperature = uint32_t(powerIn.temperatureC);
        a.Do32(temperature);
        if constexpr (A::loading) powerIn.temperatureC = int32_t(temperature);
        a.Require(bits <= 8 && powerIn.remainingMah <= capacityMah() &&
                      powerIn.temperatureC >= -40 && powerIn.temperatureC <= 85 &&
                      (!powerIn.charging || (powerIn.mains && powerIn.remainingMah < capacityMah() &&
                       powerIn.temperatureC >= 0 && powerIn.temperatureC <= 45)), "PIC phase and battery");
    }
    bool dataHigh() const { return sda && !pullDown; }
    bool interrupt() const { return irq; }

   private:
    enum class Bus { idle, receive, slaveAck, send, masterAck };
    void receive(uint8_t byte);
    uint8_t reply();
    uint8_t readBattery();
    void writeData(uint8_t byte);
    void start();
    void stop();
    void rise();
    void fall();

    bool version247;
    Bus bus = Bus::idle;
    bool scl = true, sda = true, pullDown = false;
    bool addressByte = false, reading = false, addressed = false, ackClock = false, masterAck = false;
    bool waitingForData = false, irq = false, bootloader = false, resetVector = false;
    unsigned bits = 0, reprogramBytes = 0, bootloaderBytes = 0;
    uint8_t shift = 0, command = 0, cursor = 0;
    uint8_t control[2]{};
    uint8_t batteryBank = 0, batteryIndex = 0, batteryRequest = 0, batterySample = 0;
    std::array<uint8_t, 256> eeprom{};
    Power powerIn;
    bool batteryChanged = false;
};

#endif
