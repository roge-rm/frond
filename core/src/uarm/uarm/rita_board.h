#ifndef FROND_RITA_BOARD_H
#define FROND_RITA_BOARD_H

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

#include "BluetoothBackend.h"
#include "HostUartPort.h"
#include "h4350_doc.h"
#include "rita_uart.h"
#include "MemoryStickProCard.h"
#include "audio_input.h"
#include "memory_buffer.h"
#include "p900_baseband.h"
#include "p900_flash.h"
#include "rita_intc.h"
#include "rita_timer.h"

class MemoryStickCard;
class StateReader;
class StateWriter;
struct AudioQueue;
struct ArmExactRun;
struct ArmMem;
struct ArmRam;
struct ArmRom;

class RitaBoard : private HostInfraredPort {
   public:
    explicit RitaBoard(std::vector<uint8_t> nor, const bool* powerWaiting = nullptr);
    ~RitaBoard() override;
    bool map(ArmMem* mem, uint32_t dramBytes = 16u << 20);
    bool mountDoc(std::vector<uint8_t> image);
    bool mountNorDrive(std::vector<uint8_t> image);
    const P900Flash* norDrive() const { return driveNor.get(); }
    const std::vector<uint8_t>& norImage() const { return nor.image(); }
    std::vector<uint8_t> docImage() const;
    template <typename A> void archive(A& a, uint64_t machineClock);

    NAND* docStorage() const { return docNand; }
    void advance(uint64_t clocks);
    static constexpr unsigned displayWidth = 208;
    static constexpr unsigned displayHeight = 320;
    static constexpr unsigned displayBytes = displayWidth * displayHeight * 2;
    bool attachMemoryStick(std::vector<uint8_t> image, bool writeProtected = false);
    void detachMemoryStick();
    bool memoryStickAttached() const { return memoryStick != nullptr || memoryStickPro != nullptr; }
    bool memoryStickInserted() const { return stickInserted; }
    bool setMemoryStickInserted(bool inserted);
    MemoryStickCard* classicMemoryStick() { return memoryStick.get(); }
    MemoryStickProCard* memoryStickProCard() { return memoryStickPro.get(); }
    bool attachMemoryStick(std::unique_ptr<MemoryStickCard>&& card, bool inserted);
    bool attachMemoryStickPro(MsProStore&& store, bool inserted, bool protect);
    void moveMemoryStickFrom(RitaBoard& source);
    void finishMemoryStickSwap();
    bool archiveStick(StateReader& a, RitaBoard* source, bool swap);
    void archiveStick(StateWriter& a, bool external);
    void restoreDisconnectedLinks(bool cable, bool radio, unsigned bluetoothVersion, bool pcCable = false,
                                  bool pcBreak = false);
    bool exportMemoryStick(std::vector<uint8_t>& image, bool& writeProtected) const;
    // Older sessions have no phone section.
    template <typename A> void archivePhone(A& a) { baseband.archivePhone(a, clocks); }
    void restorePhone() { baseband.restorePhone(clocks); }
    P900Baseband& phoneBaseband() { return baseband; }
    void setOfflineSim(bool present) { baseband.setOfflineSim(present); }
    bool offlineSimPresent() const { return baseband.offlineSimPresent(); }
    void setBattery(const BatteryPower& battery) { baseband.setBattery(battery); }
    const BatteryPower& batterySetting() const { return baseband.batterySetting(); }
    void setAudioQueue(AudioQueue* queue) { audioQueue = queue; }
    // The host microphone, which only phone calls use.
    void setMicrophone(const AudioInputSource* source);
    void setMicrophoneFenced(bool fenced);
    AudioInputDemand microphoneDemand() const;
    template <typename A> void archiveEmptyStick(A& a);
    template <typename A> void archiveAudio(A& a, uint64_t machineClock, unsigned version = 4);
    template <typename A> void archiveCamera(A& a);
    void setFrameRam(ArmRam* ram) { frameRam = ram; }
    const auto& panelFrame() const { return frame; }
    std::array<uint8_t, 3> panelPixelRgb(uint16_t pixel) const;
    uint32_t clocksToEvent() const;
    enum class Flip { open, closed, removed };
    void setTouch(int x, int y, bool down);
    bool setFlipKey(uint8_t scan, bool down);
    void setFlip(Flip state);
    Flip flipState() const { return flip; }
    bool jogStep(bool down);
    void setJogPressed(bool pressed);
    using ConnectorTransmit = void (*)(void*, uint8_t, uint64_t);
    void setConnector(ConnectorTransmit transmit, void* context, uint8_t inputs, bool pcConnect = false);
    bool connectorReceive(uint8_t value);
    size_t connectorReceiveSpace() const;
    bool connectorAttached() const { return connectorTransmit != nullptr; }
    bool pcConnectorAttached() const { return pcConnector; }
    bool pcConnectorBreakPending() const;
    // The endpoint must detach before the board is destroyed or replaced.
    HostInfraredPort* infraredPort() { return this; }
    bool infraredAttached() const { return infraredHooks.read || infraredHooks.write; }
    void infraredReplaced() const;
    bool hasBluetoothAddress() const { return radioAddress[5] != 0; }
    const std::array<uint8_t, 6>& bluetoothAddress();
    void setBluetoothAddress(const std::array<uint8_t, 6>& address);
    template <typename A> void archiveBluetooth(A& a, unsigned version);
    bool connectBluetooth(const std::string& path, std::string& why);
    void disconnectBluetooth();
    void moveBluetoothFrom(RitaBoard& source);
    bool bluetoothAttached() const { return !bluetoothPath.empty(); }
    void observe(ArmExactRun* run) { activeRun = run; }
    bool irq() const { return intc.irq(); }
    bool fiq() const { return intc.fiq(); }
    bool clockSleepRequested() const { return clockRegs[4] & 8; }

    struct Fault {
        uint32_t address;
        unsigned size;
        bool write;
    };
    const Fault* fault() const { return firstFault.size ? &firstFault : nullptr; }

   private:
    uint64_t Time() override;
    bool SetHooks(const SerialHostHooks* hooks) override;
    bool PowerEnabled() override;
    bool ReceiveEnabled() override;
    HostUartMode Mode() override;
    bool PreserveStreamOnModeChange() const override { return true; }
    void Kick() override;
    bool HostIoPaused() override { return false; }
    bool Sleeping() override { return hostSleeping && *hostSleeping; }
    bool KeyboardAttached() override { return false; }
    static constexpr unsigned infraredUart() { return 5; }
    static constexpr uint32_t infraredClock() { return 1u << 22; }
    void infraredModeChanged();
    void fillInfraredInput();
    bool bluetoothPowered() const;
    bool completeBluetoothCommand();
    void bluetoothHostLost();
    void fillBluetoothInput(bool fromHost);
    bool bluetoothClockPaused() const;
    void bluetoothModeChanged(bool powerSwitch = false);
    void bluetoothTransmit(uint8_t value);
    void raiseBluetoothBuffers();
    void pollBluetooth();
    static void uartTransmit(void* context, unsigned channel, uint8_t value);
    void scheduleUarts();
    static bool access(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data);
    static void readNor(void* context, uint32_t pa, uint_fast8_t size, uint8_t* data);
    static bool writeNor(void* context, uint32_t pa, uint_fast8_t size, const void* data);
    bool mmio(uint32_t pa, unsigned size, bool write, void* data);
    bool i2cAccess(uint32_t offset, unsigned size, bool write, void* data);
    bool displayAccess(uint32_t offset, unsigned size, bool write, void* data);
    bool memoryStickDmaEnabled() const;
    void resetMemoryStickTransfer();
    void updateMemoryStickSense();
    template <typename A> void archiveStickTransfer(A& a);
    bool readStick(uint8_t tpc, unsigned count);
    bool writeStick(uint8_t tpc, unsigned count);
    void finishStickRead(uint8_t tpc);
    void startMemoryStickDma();
    void finishMemoryStickDma();
    void finishMemoryStickTransfer();
    bool memoryStickAccess(uint32_t offset, unsigned size, bool write, void* data);
    bool dacAccess(uint32_t offset, unsigned size, bool write, void* data);
    uint32_t dacRate() const;
    uint32_t audioRate() const;
    uint32_t dacSampleClocks(uint32_t rate);
    void restartDac();
    void scheduleDac();
    void playDacSample();
    bool dacEnabled(unsigned output) const;
    void writeCodec(uint8_t address, uint8_t value);
    void updateCodecGain(unsigned output);
    bool audioDmaReady(unsigned output) const;
    void fillDacFifo(unsigned output);
    bool displayDmaAccess(uint32_t offset, unsigned size, bool write, void* data);
    void startDisplayTransfer();
    void finishDisplayTransfer();
    void sampleDirty(unsigned index);
    uint64_t accessClock() const;
    void latchKeypad(uint32_t result, uint8_t scan);
    bool inputAccess(std::array<uint32_t, 13>& regs, uint32_t offset, unsigned size, bool write,
                     void* data, uint32_t sample, unsigned irq);

    MemoryBuffer docPage{};
    NAND* docNand = nullptr;
    std::unique_ptr<H4350Doc::Controller> doc;
    std::unique_ptr<P900Flash> driveNor;
    uint64_t nextDriveNor = 0;
    uint32_t p800DisplayPower = 0;
    P900Flash nor;
    ArmRom* flash = nullptr;
    RitaIntc intc;
    RitaTimer timer;
    std::array<uint32_t, 23> clockRegs{};
    std::array<uint32_t, 5> clockScratch{};
    std::array<uint32_t, 13> touchRegs{};
    uint64_t nextTouch = 0;
    uint32_t touchResult = 0x80000000, keypadResult = 0x80000000;
    uint8_t heldScan = 0;
    bool p910Model = false;
    Flip flip = Flip::open;
    bool jogPhase = false, jogPressed = false;
    uint64_t jogNext = 0;
    std::array<uint32_t, 13> keypadRegs{};
    std::array<uint32_t, 5> i2cRegs{};
    uint64_t nextI2c = 0;
    uint8_t i2cBytes = 0, i2cAddress = 0;
    uint8_t codecAddress = 0;
    uint16_t codecSampling = 0;
    std::array<uint8_t, 2> codecVolume{0x79, 0x79};
    std::array<uint32_t, 2> codecGain{65536, 65536};
    uint64_t pwmStart = 0;
    uint16_t pwmPeriod = 0;
    uint8_t pwmDuty = 0;
    uint32_t i2cResult = 0;
    std::array<uint32_t, 76> cameraPort{};
    std::array<uint8_t, 46> cameraSensor{};
    uint32_t cameraControl = 0;
    uint8_t cameraI2cRegister = 0;
    std::array<uint32_t, 13> dramRegs{};
    std::array<uint32_t, 8> staticRegs{};
    std::array<uint32_t, 2> uartPower{};
    std::array<RitaUart, 6> uart;
    SerialHostHooks infraredHooks{};
    BluetoothBackend bluetooth;
    std::array<uint8_t, 6> radioAddress{};
    std::string bluetoothPath;
    std::vector<uint8_t> bluetoothPacket;
    std::deque<uint8_t> bluetoothReplies, bluetoothHostFrame;
    bool bluetoothHostActive = false, bluetoothFaultPending = false;
    size_t bluetoothExpected = 0;
    uint64_t nextBluetoothPoll = 0;
    const bool* hostSleeping;
    uint64_t nextUartEvent = UINT64_MAX;
    bool uartIrqsCleared = false;
    P900Baseband baseband;
    ConnectorTransmit connectorTransmit = nullptr;
    void* connectorContext = nullptr;
    uint8_t connectorInputs = 0;
    bool pcConnector = false;
    bool traceLcd = false;
    bool traceAudio = false;
    uint64_t nextDisplay = 0, nextDisplayScan = 0;
    ArmRam* frameRam = nullptr;
    std::array<uint8_t, displayBytes> frame{}, dirtySnapshot{};
    uint32_t displaySource = 0, displayOffset = 0, displayTransferBytes = 0;
    uint8_t panelCommand = 0;
    std::array<uint8_t, 256> panelValues{};
    bool traceUart = false;
    std::array<uint32_t, 9> displayTiming{};
    std::array<uint32_t, 24> displayFifo{};
    std::array<uint32_t, 0x184 / 4> extRegs{};
    std::array<uint32_t, 3> portRegs{};
    uint32_t memoryStickConfig = 0, memoryStickStatus = 0;
    std::unique_ptr<MemoryStickCard> memoryStick;
    std::unique_ptr<MemoryStickProCard> memoryStickPro;
    bool stickInserted = false;
    std::array<uint8_t, 0x3ff> memoryStickBuffer{};
    uint16_t memoryStickCommand = 0, memoryStickOffset = 0;
    uint32_t memoryStickControl = 0, memoryStickDmaAddress = 0;
    uint64_t nextMemoryStickDma = 0;
    bool memoryStickDone = false, memoryStickError = false;
    bool traceMemoryStick = false;
    uint32_t panelRegs[8]{}, panelControl[3]{};
    std::array<uint32_t, 64> dmaRegs{};
    std::array<uint32_t, 7> dmaGlobal{};
    uint32_t dmaControl = 0;
    std::array<uint32_t, 2> dacControl{};
    uint32_t audioRoute = 0;
    static constexpr unsigned dacFifoSamples = 16;
    struct DacOutput {
        std::array<uint16_t, dacFifoSamples> fifo{};
        uint8_t head = 0;
        uint8_t count = 0;
        bool played = false;
    };
    std::array<DacOutput, 2> dacOutput{};
    uint64_t nextDac = 0;
    uint32_t dacClockPhase = 0;
    uint32_t dacResamplePhase = 0;
    AudioQueue* audioQueue = nullptr;
    // The baseband carries call voice to the speaker and microphone by itself, at 8 kHz.
    void pollVoice(uint64_t now);
    bool voiceActive() const { return baseband.phoneLine().VoiceActive(); }
    const AudioInputSource* microphone = nullptr;
    bool microphoneFenced = false;
    int voiceSample = 0;
    uint32_t voicePhase = 0;
    uint64_t nextVoice = 0;
    uint64_t clocks = 0;
    ArmExactRun* activeRun = nullptr;
    Fault firstFault{};
};

#endif
