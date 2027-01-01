#ifndef FROND_JORNADA720_BOARD_H
#define FROND_JORNADA720_BOARD_H

#include <bitset>
#include <deque>

#include "BatteryPower.h"
#include "jornada_cards.h"
#include "sa1110_wince_machine.h"
#include "sa1111.h"
#include "s1d13506.h"
#include "uda1344.h"

class Jornada720Board final : public Sa1110WinCeMachine::Board {
   public:
    explicit Jornada720Board(bool expandedRam = false);

    static std::unique_ptr<Sa1110WinCeMachine> create(std::vector<uint8_t> flash, unsigned ramMiB,
                                                      std::string& error);
    void reset(Sa11x0& soc, Sa11x0::Reset cause) override;
    bool staticZero(unsigned chip, uint32_t offset, unsigned width) const override;
    bool staticAccess(unsigned chip, uint32_t offset, uint16_t config, unsigned width, bool write,
                      uint32_t& value) override;
    bool cardAccess(unsigned socket, Sa11x0::CardSpace space, uint32_t offset, unsigned width,
                    bool write, uint32_t& value) override;
    void bindCardStore(unsigned socket, SdCardStore& store) { cards.bindStorage(socket, store); }
    void allowCompactFlashSwap(bool allow) { cards.allowCompactFlashSwap(allow); }
    bool insertCard(unsigned socket, SdCardStore& store, bool writeProtected);
    bool insertPcCard(JornadaCards::Type type);
    void ejectCard(unsigned socket);
    JornadaCards::Type cardType(unsigned socket) const { return cards.type(socket); }
    std::string cardDescription(unsigned socket) const { return cards.describe(socket); }
    void gpioChanged(Sa11x0& soc, uint32_t address) override;
    uint16_t sspTransfer(uint16_t word, uint64_t left) override;
    void advance(uint64_t ns, Sa11x0& soc) override;
    uint64_t nsToEvent() const override;
    bool supportsState() const override { return true; }
    void save(StateWriter& a) const override;
    bool load(StateReader& a) override;
    void stateReplaced() override;
    void setBattery(const BatteryPower& value);
    bool setKey(unsigned scan, bool down);
    bool setPen(unsigned x, unsigned y, bool down);
    bool setAlarmButton(bool down);
    bool setSmartCardInserted(bool inserted);
    enum class AlarmLed : uint8_t { off = 0, on = 1, blink = 3 };
    AlarmLed alarmLedMode() const { return alarmLed; }
    bool lcdPowered() const override;
    bool backlightEnabled() const;
    unsigned backlightLevel() const;
    int panelContrast() const;
    void setHeadphones(bool inserted);
    AudioInputDemand audioInputDemand() const override;
    void frame(std::vector<uint16_t>& rgb565) const;

   private:
    template <class A> void state(A& a);
    void applyBattery(bool detectEdge);
    void signalSmartCard();
    void selectEeprom(bool selected);
    uint16_t eepromTransfer(uint16_t word);
    void refreshCard(unsigned socket, bool detectEdge = true);
    void refreshCards();

    bool expandedRam;
    BatteryPower battery;
    Sa11x0* soc = nullptr;
    Sa1111 companion;
    S1d13506 display;
    Uda1344 codec;
    JornadaCards cards;
    bool headphones = false, micEnabled = false;
    uint8_t mcuCommand = 0, mcuIndex = 0;
    bool mcuSelected = false, smartCardInserted = false, smartCardChanged = false;
    uint8_t smartCardAtrRemaining = 0;
    uint64_t smartCardAtrNs = 0;
    std::bitset<128> heldKeys;
    std::deque<uint8_t> keyEvents;
    uint8_t keysRemaining = 0;
    unsigned penX = 0, penY = 0;
    bool penDown = false;
    uint64_t penSampleNs = 0;
    std::array<uint8_t, 8> touchSamples{};
    uint8_t brightness = 0, contrast = 0;
    bool backlightOn = false, contrastOn = false;
    AlarmLed alarmLed = AlarmLed::off;
    bool alarmButton = false;

    std::array<uint8_t, 256> eeprom{};
    std::array<uint8_t, 16> eepromPage{};
    unsigned eepromPhase = 0;
    uint8_t eepromOpcode = 0, eepromAddress = 0, eepromPageOffset = 0, eepromProtection = 0;
    uint64_t eepromBusyNs = 0;
    bool eepromSelected = false, eepromWriteEnable = false, eepromPending = false;
};

#endif
