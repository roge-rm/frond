#ifndef FROND_NEWTON_RUNT_H
#define FROND_NEWTON_RUNT_H

#include <array>
#include <cstdint>

#include "BatteryPower.h"
#include "newton_lcd_a.h"
#include "newton_pccard.h"
#include "newton_scc85c30.h"

class NewtonRunt {
  public:
    NewtonRunt(bool lindy = false, bool dante = false) : lcd(lindy), dante(dante) {}

    bool isDante() const { return dante; }

    static constexpr uint32_t base = 0x01400000;
    static constexpr uint32_t auxiliaryBase = 0x70000000;
    static constexpr uint32_t cpuHz = 20'000'000;
    static constexpr uint32_t timerHz = 2'000'000;

    bool access(uint32_t pa, uint_fast8_t size, bool write, void* data, uint64_t clocks);
    void advance(uint64_t clocks);
    uint64_t nextEventClock() const;
    void reset(uint64_t clocks);

    template <class A> void state(A& a, uint64_t clocks) {
        a.Do32(pending).Do32(enabled).Do32(config).Do32(outputControl).Do32(adcControl);
        a.Do32(rtcSeconds).Do64(rtcWritten).Do64(lastTick);
        a.DoBuffer32(matches.data(), matches.size()).Do32(armed);
        lcd.state(a);
        a.Do32(adcResult).Do64(adcComplete);
        a.DoBuffer32(sound.data(), sound.size()).DoBuffer32(socket.data(), socket.size());
        uint32_t x = penX, y = penY;
        a.Do32(x).Do32(y).DoBool(penDown);
        a.Require(x < NewtonLcdA::width && y < lcd.touchHeight(), "pen position");
        if (x < NewtonLcdA::width && y < lcd.touchHeight()) { penX = int(x); penY = int(y); }
        a.Do32(lcdReset).Do8(peripheralReset).Do32(busConfig).Do32(busTiming).Do32(busControl);
        if (dante) a.Do32(rtcAlarm).DoBool(rtcAlarmArmed);
        a.Require(rtcWritten <= clocks && lastTick <= clocks / (cpuHz / timerHz) &&
                  (armed & ~0x1cu) == 0 && adcResult < 4096, "Runt clock and ADC");
    }
    template <class A> void serialState(A& a) { scc.state(a); }
    template <class A> void localTalkState(A& a) {
        scc.localTalkState(a);
        a.Do32(serialTimer).DoBool(serialTimerArmed);
        for (auto& channel : serialDma) channel.state(a);
    }
    template <class A> void infraredState(A& a) {
        a.Do32(infraredLatch);
        scc.infraredState(a);
        updateInfraredTransmit();
    }
    using DmaByte = bool (*)(void*, uint32_t, bool, uint8_t&);
    void setDmaMemory(DmaByte access, void* context) {
        dmaByte = access;
        dmaContext = context;
    }
    NewtonScc85c30& localTalk() { return scc; }
    HostUartPort& serialPort() { return scc.port(); }
    HostUartPort& infraredPort() { return scc.infraredPort(); }
    void detachSerial() { scc.detach(); }
    void restoreLegacySound(uint64_t clocks);
    using PcmOutput = void (*)(void*, uint32_t);
    void setPcmOutput(PcmOutput output, void* context) {
        pcmOutput = output;
        pcmContext = context;
    }
    template <class A> void audioState(A& a, uint64_t clocks) {
        a.Do32(soundDmaAddress).Do32(soundRemaining).Do32(soundBeforeTail).Do32(soundResample);
        a.Do64(soundNextSample).DoBool(soundTailTransfer);
        a.Require(soundRemaining <= 0x1000 && soundBeforeTail <= soundRemaining && soundResample < cpuHz &&
                  (soundNextSample != 0) == (soundRemaining != 0) &&
                  (!soundNextSample || (soundNextSample > clocks && soundNextSample - clocks <= soundSampleClocks)),
                  "Runt sound DMA");
    }
    bool insertCard(NewtonPcCard::Type type, std::vector<uint8_t> image, bool locked) {
        if (!card.insert(type, std::move(image), locked)) return false;
        cardEvents |= cardChange;
        return true;
    }
    bool ejectCard() {
        if (!card.present()) return false;
        card.eject();
        // The direct removal line stays enabled while the socket masks insertion.
        pending |= cardRemovalIrq;
        cardEvents |= cardChange;
        return true;
    }
    bool reinsertCard() {
        if (!card.reinsert()) return false;
        cardEvents |= cardChange;
        return true;
    }
    const NewtonPcCard& pcCard() const { return card; }
    bool protectCard(bool locked) { return card.setLocked(locked); }
    template <class A> void pcCardState(A& a) {
        card.state(a);
        a.Do32(cardEvents).DoBuffer32(socketExtra.data(), socketExtra.size()).Do32(cardBusTiming);
        a.Require(!(cardEvents & ~cardChange), "Newton socket events");
    }
    bool irq() const;
    bool fiq() const;


    void setBattery(BatteryPower setting) {
        setting.charging = false;
        battery = setting;
    }
    const BatteryPower& batterySetting() const { return battery; }
    void setBackupBattery(unsigned percent) { backupLevel = percent <= 100 ? percent : 100; }
    unsigned backupBatteryLevel() const { return backupLevel; }
    void pressPower() { pending |= 0x10000; }
    void setPen(int x, int y, bool down);
    bool displayPowered() const { return (outputControl & 0x103) != 0x100; }
    bool backlightOn() const { return dante && (outputControl & 0x10); }
    const NewtonLcdA& display() const { return lcd; }

  private:
    static constexpr uint32_t cardChange = 0x10, cardIrq = 0x2000, cardRemovalIrq = 0x8000;
    bool cardPowered() const { return (socket[9] & 1) != 0; }
    uint32_t boardIrqs() const { return pending | (((cardEvents | (card.irq() ? 2u : 0u)) & busControl) ? cardIrq : 0); }
    uint32_t interrupts() const { return boardIrqs() | (scc.irq() ? 0x800 : 0); }
    static constexpr uint64_t soundSampleClocks = 908;
    enum SoundRegister { soundControl, soundCommand, soundAddress, soundCount,
                         soundStart, soundLength, soundTail, soundRegisterCount };
    void startSound(uint32_t address, uint32_t words, uint32_t beforeTail, uint64_t clocks, bool tailTransfer);
    void stopSound();
    void advanceSound(uint64_t clocks);
    bool soundAccess(uint32_t offset, bool write, uint32_t& value, uint64_t clocks);
    void serviceSerialDma();
    void updateInfraredTransmit();
    void startAdc(uint8_t command, uint64_t clocks);
    bool word(uint32_t offset, bool write, uint32_t& value, uint64_t clocks);

    uint32_t pending = 0, enabled = 0, config = 0, outputControl = 0, adcControl = 0;
    uint32_t rtcSeconds = 0;
    uint64_t rtcWritten = 0;
    uint64_t lastTick = 0;
    std::array<uint32_t, 3> matches{};
    uint32_t armed = 0;
    NewtonLcdA lcd;
    bool dante = false;
    uint32_t rtcAlarm = 0;
    bool rtcAlarmArmed = false;
    NewtonScc85c30 scc;
    BatteryPower battery{BatteryPower::Mode::maximum, 100, false};
    unsigned backupLevel = 100;
    uint32_t adcResult = 0;
    uint64_t adcComplete = 0;
    struct SerialDma {
        enum Register {
            control = 0, rxBase = 1, rxAddress = 3, rxCount = 5, rxWrap = 7, rxPartial = 9, registerCount = 13
        };
        std::array<uint32_t, registerCount> reg{};
        template <class A> void state(A& a) { a.DoBuffer32(reg.data(), reg.size()); }
    };
    std::array<SerialDma, 2> serialDma{};
    DmaByte dmaByte = nullptr;
    void* dmaContext = nullptr;
    uint32_t serialTimer = 0;
    bool serialTimerArmed = false;
    std::array<uint32_t, soundRegisterCount> sound{};
    uint32_t soundDmaAddress = 0, soundRemaining = 0, soundBeforeTail = 0, soundResample = 0;
    uint64_t soundNextSample = 0;
    bool soundTailTransfer = false;
    PcmOutput pcmOutput = nullptr;
    void* pcmContext = nullptr;
    std::array<uint32_t, 12> socket{};
    std::array<uint32_t, 4> socketExtra{};
    NewtonPcCard card;
    uint32_t cardEvents = 0, cardBusTiming = 0;
    int penX = 0, penY = 0;
    bool penDown = false;
    uint32_t infraredLatch = 0;
    uint32_t lcdReset = 0;
    uint8_t peripheralReset = 0;
    uint32_t busConfig = 0, busTiming = 0, busControl = 0;
};

#endif
