#ifndef FROND_JORNADA820_BOARD_H
#define FROND_JORNADA820_BOARD_H

#include <bitset>
#include <deque>

#include "jornada820_battery.h"
#include "pxa270_OHCI.h"
#include "jornada_cards.h"
#include "sa1101_vga.h"
#include "sa1110_wince_machine.h"

class Jornada820Board final : public Sa1110WinCeMachine::Board {
   public:
    static std::unique_ptr<Sa1110WinCeMachine> create(std::vector<uint8_t> image, std::string& error);

    void reset(Sa11x0& soc, Sa11x0::Reset cause) override;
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
    bool socAccess(uint32_t address, unsigned width, bool write, uint32_t& value) override;
    uint16_t sspTransfer(uint16_t value, uint64_t) override;
    // SSP matrix code and relative PS/2 motion. Positive dy moves down on the LCD.
    bool setKey(uint8_t scan, bool down);
    void setBattery(const BatteryPower& value);
    bool attachUsbMouse(bool attached);
    bool moveUsbMouse(int dx, int dy, unsigned buttons);
    std::string usbMouseStatus() const;
    void bindMachine(Sa1110WinCeMachine& machine) override;
    void stateReplaced() override;
    bool movePointer(int dx, int dy, bool left, bool right);

    void advance(uint64_t ns, Sa11x0& soc) override;
    uint64_t nsToEvent() const override;
    bool lcdPowered() const override;
    unsigned backlightLevel() const;
    int panelContrast() const;
    bool vgaFrame(Sa11x0::Frame& frame) const;
    AudioInputDemand audioInputDemand() const override;
    bool supportsState() const override { return true; }
    void save(StateWriter& a) const override;
    bool load(StateReader& a) override;

   private:
    bool companionAccess(uint32_t offset, unsigned width, bool write, uint32_t& value);
    bool usbAccess(uint32_t offset, bool write, uint32_t& value);
    void refreshUsbBus();
    void setUsbInterrupt(bool asserted);
    uint32_t vgaClock() const;
    void refreshVgaInterrupt();
    bool trackpadAccess(uint32_t offset, bool write, uint32_t& value);
    void trackpadCommand(uint8_t command);
    uint16_t codecAccess(unsigned index, bool write, uint16_t value);
    uint16_t audioTransfer(uint16_t sample, bool play, bool record, uint32_t clock, uint32_t divide);
    void updateCompanionIrq(bool acknowledge);
    void refreshCards(bool detectEdge = true);
    uint32_t cardStatus() const;
    uint32_t cardInterruptLevels() const;

    Sa11x0* soc = nullptr;
    BatteryPower battery;
    Jornada820Battery batteryTelemetry;
    JornadaCards cards;
    uint32_t post = 0;
    std::array<uint32_t, 2> enables{}, polarity{}, pending{};
    std::array<uint8_t, 2> gpioOut{}, gpioDir{0xff, 0x7f}, gpioSleep{};
    std::array<uint16_t, 16> codec{};
    uint32_t skcr = 0, skpcr = 0, skcdr = 0, smcr = 0, snpr = 0;
    uint8_t interruptTestSelect = 0;
    uint32_t videoMemoryControl = 0x100, videoFifoControl = 0x20;
    Sa1101Vga vga;
    bool vgaIrq = false;
    uint32_t dac1 = 0, dac2 = 0, pccr = 0, pcssr = 0;
    bool companionIrq = false;
    uint32_t cardIrqLevels = 0x78000000;
    uint16_t keypadX = 0xff, keypadY = 0xffff;
    Sa1110WinCeMachine* machine = nullptr;
    std::shared_ptr<Pxa270Ohci> usbHost;
    bool usbInterrupt = false;
    uint32_t usbReset = 3, usbTest = 0;
    std::array<uint32_t, 22> usbRegs{0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x2edf, 0, 0, 0, 0x628, 1};
    static constexpr size_t inputQueueLimit = 64;
    std::deque<uint8_t> keyEvents, pointerBytes;
    std::bitset<128> heldKeys;
    bool trackpadReporting = false, trackpadRemote = false;
    uint8_t pointerButtons = 0;
    uint8_t keyboardCommandBytes = 0, keyboardReplyOffset = 3;
    uint8_t trackpadControl = 0, trackpadDiv = 0, trackpadPrecount = 0;
    uint8_t trackpadParameter = 0, trackpadReplyOffset = 0, trackpadReplySize = 0, trackpadLastReply = 0;
    std::array<uint8_t, 4> trackpadReply{};
};

#endif
