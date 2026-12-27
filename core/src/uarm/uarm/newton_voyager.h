#ifndef FROND_NEWTON_VOYAGER_H
#define FROND_NEWTON_VOYAGER_H

#include "device_type5.h"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "HostUartPort.h"
#include "audio_input.h"
#include "memory_buffer.h"
#include "newton_keynes.h"
#include "newton_pccard.h"
#include "newton_lcd_voyager.h"

struct ArmCpu;
struct ArmMem;
struct ArmRom;
struct ArmRam;
struct PacePatch;
struct PatchDispatch;
struct SystemState;

class NewtonVoyager {
  public:
    static constexpr uint32_t cpuHz = 25000000;
    static constexpr uint32_t tickHz = 3686400;
    static constexpr uint32_t base = 0x0f000000;
    static constexpr uint32_t flashBase = 0x02000000;
    static constexpr uint32_t flashWindow = 4u << 20;

    using AdcSampleWriter = void (*)(void*, uint32_t address, uint16_t sample);
    using PcmOutput = void (*)(void*, uint32_t frame, uint32_t rate);
    explicit NewtonVoyager(DeviceType5 device = deviceTypeEmate300);
    uint32_t clockHz() const { return coreHz; }
    void setPcmOutput(PcmOutput output, void* context) {
        pcmOutput = output;
        pcmContext = context;
    }
    void setAudioInput(const AudioInputSource* source) { pcmInput = source; }
    template <class A> void audioState(A& a, uint64_t clocks);
    void setAdcMemory(AdcSampleWriter writer, void* context) {
        adcSampleWriter = writer;
        adcContext = context;
    }
    using SerialMemory = uint8_t (*)(void*, uint32_t, bool, uint8_t);
    void setSerialMemory(SerialMemory callback, void* context);
    HostUartPort& serialPort() { return serialPorts[0]; }
    HostInfraredPort& infraredPort() { return hermesPort; }
    template <class A> void serialState(A& a, uint64_t clocks);
    void setPen(int x, int y, bool down) { keynes.setPen(x, y, down); }
    void setKey(uint8_t scan, bool down);
    void setLid(bool closed);
    void setPowerKey(bool pressed);
    void setBattery(BatteryPower setting);
    void setHeadphones(bool inserted) { keynes.setHeadphones(inserted); }
    void adjustVolume(int delta) {
        keynes.setVolume(unsigned(std::clamp(int(keynes.volumeSetting()) + delta, 0, 100)));
    }
    bool insertCard(NewtonPcCard::Type type, std::vector<uint8_t> bytes, bool locked, unsigned slot = 0);
    bool ejectCard(unsigned slot = 0);
    bool reinsertCard(unsigned slot = 0);
    const NewtonPcCard& pcCard(unsigned slot = 0) const { return sockets[slot].card; }
    bool protectCard(bool locked, unsigned slot) { return sockets[slot].card.setLocked(locked); }
    template <class A> void cardState(A& a);
    const NewtonLcdVoyager& display() const { return lcd; }
    bool backlight() const { return (gpioOutput & 0x1000) != 0; }
    void setContrastControl(uint32_t value) { contrastControl = value; }
    int contrast() const { return (int(contrastControl & 0x3ff) - 0x180) / 16; }

    bool access(uint32_t address, uint_fast8_t size, bool write, void* data, uint64_t clocks);
    bool cardAccess(uint32_t address, uint_fast8_t size, bool write, void* data);
    bool accessFlash(uint32_t address, uint_fast8_t size, bool write, void* data);
    void advance(uint64_t clocks);
    uint64_t nextEventClock() const;
    void reset(uint64_t clocks, bool erase);
    template <class A> void boardState(A& a, uint64_t clocks);
    template <class A> void flashState(A& a);
    bool isLidClosed() const { return lidClosed; }
    bool irq() const;
    bool fiq() const;

  private:
    friend class NewtonVoyagerMachine;
    DeviceType5 device;
    uint32_t coreHz;
    void replaceWith(NewtonVoyager&& board);

    class SerialPort final : public HostUartPort {
      public:
        bool Attach(Read, Write, Active, Detached, void*) override;
        void Detach() override;
        bool SetInputs(uint8_t asserted) override { inputs = asserted; return true; }
        bool WantsInput() const override { return ReceiverEnabled() && !rxFull; }
        bool ReceiverEnabled() const override;
        uint32_t DisableCount() const override { return disables; }
        void Kick() override;
        HostUartMode Mode() const override;
        bool Rts() const override;
        uint32_t period() const;

        NewtonVoyager* board = nullptr;
        unsigned index = 0;
        Read read = nullptr;
        Write write = nullptr;
        Active active = nullptr;
        Detached detached = nullptr;
        void* context = nullptr;
        uint8_t inputs = 0, received = 0, sent = 0, events = 0;
        bool rxFull = false, txFull = false, opticalTx = false;
        uint64_t nextRx = 0, nextTx = 0, idle = 0;
        uint32_t disables = 0;
    };

    class HermesPort final : public HostInfraredPort {
      public:
        uint64_t Time() override;
        bool SetHooks(const SerialHostHooks* hooks) override;
        bool PowerEnabled() override;
        bool ReceiveEnabled() override;
        HostUartMode Mode() override;
        void Kick() override;
        bool HostIoPaused() override { return false; }
        bool Sleeping() override { return false; }
        bool KeyboardAttached() override { return false; }

        NewtonVoyager* board = nullptr;
        SerialHostHooks hooks{};
    };

    static constexpr uint32_t hermesDataPin = 1u << 11;
    HermesPort hermesPort;
    std::array<uint8_t, 16> hermesRegisters{};
    void stepAdc(uint64_t clocks);
    bool receiveDma(unsigned index) const;
    struct AudioDma {
        uint64_t clock = 0;
        uint32_t fraction = 0;
        void schedule(uint32_t rate, uint32_t clockHz);
    };
    void stepAudio(uint64_t clocks);
    AudioDma audio;
    uint32_t audioStatus = 0;
    const AudioInputSource* pcmInput = nullptr;
    PcmOutput pcmOutput = nullptr;
    void* pcmContext = nullptr;
    void stepSerial(uint64_t clocks);
    uint8_t serialStatus(unsigned index) const;
    uint8_t uartRegister(unsigned index, unsigned reg, bool write, uint8_t value, uint64_t clocks);
    void serialDmaByte(unsigned channel, uint8_t& value, bool toMemory);
    std::array<SerialPort, 2> serialPorts;
    std::array<uint32_t, 4> serialDmaStatus{};
    SerialMemory serialMemory = nullptr;
    void* serialContext = nullptr;
    uint32_t liveInterrupts() const;
    struct Socket {
        NewtonPcCard card;
        std::array<uint32_t, 18> registers{};
        uint32_t pending = 0;
        bool ethernetRequest = false;

        uint32_t interruptStatus() const;
        void updateEthernetRequest();
        bool powered() const { return (registers[0x2c00 / 0x400] & 3) != 0; }

        template <class A> void controllerState(A& a) {
            a.DoBuffer32(registers.data(), registers.size()).Do32(pending);
        }
    };
    std::array<Socket, 2> sockets;
    uint32_t cardAbortMask = 0;
    uint32_t gpioOutput = 0, gpioPending = 0, gpioMask = 0;
    uint32_t contrastControl = 0x180;
    bool lidClosed = false, powerKey = false;
    uint64_t lidPowerUntil = 0;
    bool powerPressed() const { return powerKey || lidPowerUntil != 0; }
    NewtonLcdVoyager lcd;
    NewtonKeynes keynes;
    std::array<std::array<uint8_t, 64>, 4> serialRegisters{};
    std::deque<uint8_t> keyboardRx;
    std::array<uint32_t, 96> dmaRegisters{};
    uint32_t dmaEnabled = 0;
    AdcSampleWriter adcSampleWriter = nullptr;
    void* adcContext = nullptr;

    struct Match {
        uint32_t value = 0;
        bool armed = false;
    };

    uint64_t ticks(uint64_t clocks) const;
    uint32_t rtc(uint64_t clocks) const;
    uint64_t tickOrigin = 0, rtcOrigin = 0, lastClock = 0;
    uint32_t tickValue = 0, rtcValue = 0, pending = 0, interruptMask = 0, fiqSelect = 0;
    std::array<Match, 3> timerMatches{};
    Match rtcMatch;

    // Companion and bus registers touched by reset and kernel startup.
    static const std::array<uint32_t, 52> latches;
    std::array<uint32_t, latches.size()> registers{};
    uint32_t flashBusControl = 0;
    std::array<uint32_t, 2> busControl{};

    enum class FlashRead { array, id, status, extendedStatus };
    enum class FlashCommand { idle, loadLength, loadConfirm, loadData, writeLength, writeConfirm, erase, unlock, program };
    struct FlashWord {
        uint32_t index = 0;
        uint16_t data = 0;
    };
    struct FlashProtocol {
        std::array<FlashWord, 256> pageBuffer{};
        unsigned flashWords = 0, remaining = 0;
        FlashRead read = FlashRead::array;
        FlashCommand command = FlashCommand::idle;
    };
    void writeFlash(unsigned lane, uint32_t index, uint16_t value);
    uint16_t readFlash(unsigned lane, uint32_t index) const;
    std::vector<uint16_t> flash;
    std::array<FlashProtocol, 2> flashLanes;

};

// The eMate boot runner shares the Exact ARM core with the earlier Newton machines.
class NewtonVoyagerMachine {
  public:
    struct BusAccess {
        uint64_t clocks;
        uint32_t pc, address, value;
        uint_fast8_t size;
        bool write;
    };
    using BusTrace = void (*)(void*, const BusAccess&);

    static std::unique_ptr<NewtonVoyagerMachine> create(std::vector<uint8_t> rom, DeviceType5 device = deviceTypeEmate300);
    ~NewtonVoyagerMachine();

    void setBusTrace(BusTrace callback, void* context) { trace = callback; traceContext = context; }
    uint32_t step();
    bool runTo(uint64_t target);
    uint64_t frameDigest(uint64_t seed, uint64_t (*hash)(uint64_t, const void*, size_t)) const;
    void reset(bool erase, bool bootFromVector = false);
    std::vector<uint8_t> firmware() const;
    bool saveState(std::vector<uint8_t>& out, std::string& why);
    bool loadState(const uint8_t* data, size_t size, std::string& why);
    HostUartPort& serialPort() { return voyager.serialPort(); }
    HostInfraredPort& infraredPort() { return voyager.infraredPort(); }
    bool isLidClosed() const { return voyager.isLidClosed(); }
    void setPen(int x, int y, bool down) {
        if (hasKeyboard()) voyager.setPen(x, y, down);
        else voyager.setPen(y, width() - 1 - x, down);
        updateIrq();
    }
    void setPowerKey(bool down) { voyager.setPowerKey(down); updateIrq(); }
    void setPcmOutput(NewtonVoyager::PcmOutput output, void* context) { voyager.setPcmOutput(output, context); }
    void setAudioInput(const AudioInputSource* source) { voyager.setAudioInput(source); }
    void setKey(uint8_t scan, bool down) { voyager.setKey(scan, down); updateIrq(); }
    void setLid(bool closed) { voyager.setLid(closed); updateIrq(); }
    void setBattery(BatteryPower setting) { voyager.setBattery(setting); updateIrq(); }
    void setHeadphones(bool inserted) { voyager.setHeadphones(inserted); }
    void adjustVolume(int delta) { voyager.adjustVolume(delta); }
    bool insertCard(NewtonPcCard::Type type, std::vector<uint8_t> bytes, bool locked, unsigned slot = 0) {
        if (!voyager.insertCard(type, std::move(bytes), locked, cardIndex(slot))) return false;
        updateIrq();
        return true;
    }
    bool ejectCard(unsigned slot = 0) {
        if (!voyager.ejectCard(cardIndex(slot))) return false;
        updateIrq();
        return true;
    }
    bool reinsertCard(unsigned slot = 0) {
        if (!voyager.reinsertCard(cardIndex(slot))) return false;
        updateIrq();
        return true;
    }
    const NewtonPcCard& pcCard(unsigned slot = 0) const { return voyager.pcCard(cardIndex(slot)); }
    bool protectCard(bool locked, unsigned slot) { return voyager.protectCard(locked, cardIndex(slot)); }
    bool selectCardSlot(unsigned slot) {
        if (slot < 1 || slot > (hasKeyboard() ? 1u : 2u)) return false;
        selectedCardSlot = slot - 1;
        return true;
    }
    void setContrast(int adjustment);
    void adjustContrast(int delta) { setContrast(panelContrast + delta); }
    void render(uint32_t* pixels) const;
    uint32_t pc() const;
    uint32_t cpsr() const;
    uint64_t clocks() const;
    uint32_t clockHz() const { return voyager.clockHz(); }
    uint32_t ramBytes() const { return dram.size; }
    bool hasKeyboard() const { return voyager.device == deviceTypeEmate300; }
    int width() const { return hasKeyboard() ? NewtonLcdVoyager::width : NewtonLcdVoyager::height; }
    int height() const { return hasKeyboard() ? NewtonLcdVoyager::height : NewtonLcdVoyager::width; }
    bool readRamWord(uint32_t address, uint32_t& value) const;
    bool stopped() const { return busStopped; }
    BusAccess stopAccess() const { return fault; }

  private:
    explicit NewtonVoyagerMachine(DeviceType5 device) : voyager(device) {}
    unsigned cardIndex(unsigned slot) const { return slot ? slot - 1 : selectedCardSlot; }
    void updateIrq();
    static bool boardAccess(void*, uint32_t, uint_fast8_t, bool, void*);
    static void adcSample(void*, uint32_t address, uint16_t sample);
    static uint8_t serialByte(void*, uint32_t address, bool write, uint8_t value);
    static bool contrastAccess(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool romMirror(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool dramMirror(void*, uint32_t, uint_fast8_t, bool, void*);

    NewtonVoyager voyager;
    std::vector<uint8_t> romBytes;
    MemoryBuffer dram{};
    ArmMem* mem = nullptr;
    ArmCpu* cpu = nullptr;
    ArmRom* rom = nullptr;
    ArmRam* ram = nullptr;
    PatchDispatch* patches = nullptr;
    std::unique_ptr<PacePatch> pace;
    SystemState* systemState = nullptr;
    BusTrace trace = nullptr;
    void* traceContext = nullptr;
    bool busStopped = false, irqRaised = false, fiqRaised = false, runningBatch = false;
    BusAccess fault{};
    unsigned selectedCardSlot = 0;
    int panelContrast = 0;
    uint32_t romCrc = 0;
};

#endif
