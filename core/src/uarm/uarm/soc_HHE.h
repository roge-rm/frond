#ifndef FROND_SOC_HHE_H
#define FROND_SOC_HHE_H

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "AttentionState.h"
#include "BatteryPower.h"
#include "mmiodev_MemoryStickController.h"
#include "camera_input.h"
#include "cf_ata.h"
#include "hhe_camera_module.h"
#include "hhe_mgkey_eeprom.h"
#include "i2cdev_WM8750.h"
#include "UsbDevicePort.h"

struct ArmMem;
struct ArmRam;
struct AudioQueue;
class CsrBcspRadio;
class HheIfxRadio;
class HostInfraredPort;
class HostUartPort;
class HheWifiCf;
class HheVz90Cf;
class DiskOnChip;
class MemoryStickCard;
class MemoryStickProCard;
struct MsProStore;
struct NAND;
enum class ChunkType : uint32_t;
template <typename T> class SavestateLoader;
namespace H4350Doc { class Controller; }

class HheSoc : public MemoryStickSlot {
   public:
    static constexpr uint32_t edramBase = 0x3f800000, edramSize = 8u << 20;
    static constexpr uint32_t sramBase = 0x80170000, sramSize = 0x1000;
    static constexpr uint32_t dspRamBase = 0x90010000, dspRamSize = 0x4000;
    static constexpr uint32_t ioBase = 0x80000000;
    static constexpr uint32_t docBase = 0x80188000, docResetEntry = docBase + 4;

    struct UnknownAccess {
        uint32_t address;
        unsigned size;
        bool write;
        uint32_t value;
    };

    enum class Model { ux, th55, vz90 };

    explicit HheSoc(uint64_t uniqueId = 0, NAND* nand = nullptr, Model model = Model::ux);
    ~HheSoc() override;
    void setNand(NAND* nand);
    void traceDiskOnChip(bool enabled);
    bool setRemoteSample(bool connected, unsigned sample);
    bool hasCompactFlash() const { return bool(vz90Cf); }
    bool compactFlashInserted() const;
    bool attachCompactFlash(CfAta::Bus bus);
    void ejectCompactFlash();
    void setCompactFlashWritable(bool writable);
    void swapCompactFlashOnLoad(bool allow) { cfSwapOnLoad = allow; }
    HheSoc(const HheSoc&) = delete;
    HheSoc& operator=(const HheSoc&) = delete;

    // The bus must outlive this block, or the board must unmap it first.
    bool map(ArmMem* mem);
    void unmap();
    const std::vector<uint8_t>& edram() const { return edramBytes; }

    bool access(uint32_t pa, unsigned size, bool write, uint32_t& value);
    std::optional<UnknownAccess> takeUnknownAccess();
    void setClock(uint32_t palmSeconds);
    void forwardClock(uint64_t seconds);
    uint64_t idleAdvanceLimitNs(bool batchUart = false) const;
    uint64_t timerCountAfter(uint64_t elapsedNs) const;
    uint32_t uartFlags(unsigned port) const { return uarts[port].flags(); }
    void advance(uint64_t elapsedNs);
    // Called before a bus register access so the runner can bring the board up to the current instruction.
    void setBusSync(void (*sync)(void*), void* context) {
        busSync = sync;
        busSyncContext = context;
    }

    bool irq() const { return (mainStatus() & mainMask) != 0; }
    void setInterrupt(unsigned irq, bool asserted);
    void setExternal(unsigned line, bool asserted);
    bool takeReset();
    void resetFromIpl(bool waking = false);
    uint32_t resetReason() const { return resetCause; }
    void clearRam();
    template <typename T> void Save(T& savestate);
    void Load(SavestateLoader<ChunkType>& loader);
    bool sleeping() const { return asleep; }
    bool holding() const { return holdKey; }
    uint32_t cpuHz() const { return frequencyMHz * 1000000; }
    struct LcdScanout {
        uint32_t frame, palette, width, height, depth, secondLayer;
    };
    std::optional<LcdScanout> lcdScanout() const;
    uint8_t backlightLevel() const;
    AttentionState attention() const;
    void setAudioQueue(AudioQueue* queue) { audioQueue = queue; }
    void setAudioInput(const AudioInputSource* source) { codec.SetInputSource(source); }
    void fenceAudioInput(bool fence) { codec.FenceInput(fence); }
    AudioInputDemand audioInputDemand() const;
    void setCameraSource(const CameraSource* source);
    void fenceCameraSource(bool fence);
    uint64_t cameraFrames() const { return cameraFrame; }
    void setBattery(const BatteryPower& value, bool useCradle = true);
    void setHeadphones(bool in);
    bool attachMemoryStick(std::unique_ptr<MemoryStickCard>&& card, bool inserted) override;
    bool attachMemoryStickPro(MsProStore&& store, bool inserted, bool writeProtected = false) override;
    bool setMemoryStickInserted(bool inserted) override;
    void detachMemoryStick() override;
    bool memoryStickInserted() const override;
    void swapMemoryStickOnLoad(bool swap) override;
    void finishMemoryStickSwap() override;
    MemoryStickCard* classicMemoryStick() override;
    const MemoryStickCard* classicMemoryStick() const;
    MemoryStickProCard* memoryStickProCard() override;
    const MsProStore* proMemoryStick() const;
    uint64_t ge2dCommands() const { return geCommands; }

    void setPen(unsigned x, unsigned y, bool down);
    void setKey(unsigned keyId, bool down);
    bool queueKeyboardScancode(uint8_t code);

    bool setBluetooth(const std::string& endpoint, std::string& error);
    std::string bluetoothState() const;
    HostUartPort* serialPort();
    HostInfraredPort* infraredPort();
    UsbDevicePort usbDevicePort();
    void setUsbCable(bool attached);
    bool usbCableAttached() const { return usbCable; }

    void attachWifi();
    void setWifiNetwork(bool available);
    HheWifiCf* wifiCard() { return wifi.get(); }
    bool receiveWifi(const std::vector<uint8_t>& frame);
    using CfTrace = std::function<void(uint32_t address, unsigned width, bool write, uint32_t value, bool ok)>;
    CfTrace traceCf;

    bool receiveUart(unsigned port, uint8_t byte);
    using UartTransmit = std::function<void(unsigned port, uint8_t byte, bool sir)>;
    UartTransmit transmitUart;

   private:
    template <typename H> void State(H& helper, uint32_t version);
    bool StateValid() const;

    struct Fifo {
        std::array<uint8_t, 16> bytes{};
        unsigned head = 0, count = 0;
        bool push(uint8_t byte, unsigned limit);
        uint8_t pop();
    };

    struct Uart {
        uint32_t errors = 0, irLp = 0, divisor = 0, fraction = 0;
        uint32_t line = 0, control = 0x300, levels = 0x12, mask = 0, dma = 0;
        bool timeout = false;
        Fifo rx, tx;
        uint64_t txNs = 0, rxNs = 0;
        uint8_t sending = 0;

        unsigned depth() const { return line & 0x10 ? 16 : 1; }
        uint64_t bitNs() const;
        uint64_t characterNs() const;
        uint32_t rawIrq() const;
        uint32_t flags() const;
        bool access(uint32_t offset, bool write, uint32_t& value);
    };

    static bool docAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data);
    static bool ioAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data);
    bool registers(uint32_t pa, bool write, uint32_t& value);
    bool cfAccess(uint32_t pa, unsigned size, bool write, uint32_t& value);
    void updateCfIrq();
    bool interruptRegisters(uint32_t offset, bool write, uint32_t& value);
    bool timerRegisters(uint32_t offset, bool write, uint32_t& value);
    bool rtcRegisters(uint32_t offset, bool write, uint32_t& value);
    bool i2cRegisters(uint32_t offset, bool write, uint32_t& value);
    bool cameraRegisters(uint32_t offset, bool write, uint32_t& value);
    void advanceCamera(uint64_t elapsedNs);
    bool transferCameraFrame();
    bool powerRegisters(uint32_t offset, bool write, uint32_t& value);
    bool usbRegisters(uint32_t offset, bool write, uint32_t& value);
    bool usbDmaRegisters(uint32_t offset, bool write, uint32_t& value);
    void updateUsbIrq();
    void resetUsbBus();
    void resetUsbDma();
    void transferUsbDma(unsigned channel);
    bool usbConnected() const;
    bool usbListening() const;
    void updateUsbConnection(bool wasConnected);
    UsbPacketResult usbSetup(const uint8_t* data);
    UsbPacketResult usbOut(unsigned ep, const uint8_t* data, unsigned size);
    UsbPacketResult usbIn(unsigned ep, uint8_t* data, unsigned* size, bool peek);
    bool memoryStickRegisters(uint32_t offset, unsigned size, bool write, uint32_t& value);
    void updateMemoryStickIrq();
    bool memoryStickDmaRegisters(uint32_t offset, bool write, uint32_t& value);
    void transferMemoryStickDma();
    bool adcRegisters(uint32_t offset, bool write, uint32_t& value);
    bool keyRegisters(uint32_t offset, bool write, uint32_t& value);
    bool jogRegisters(uint32_t offset, bool write, uint32_t& value);
    struct AudioDma {
        uint32_t position = 0;
        unsigned buffer = 0, drain = 0;
        uint64_t fraction = 0;
    };

    uint32_t audioRate() const;
    bool audioRunning(unsigned channel) const;
    void advanceAudioDma(unsigned channel, uint64_t elapsedNs);
    void advanceSound(uint64_t elapsedNs);
    void updateAudioIrq();
    bool audioRegisters(uint32_t offset, bool write, uint32_t& value);
    bool desRegisters(uint32_t offset, bool write, uint32_t& value);
    bool dspRegisters(uint32_t offset, bool write, uint32_t& value);
    void updateDspIrq();
    void resetDspStream();
    void dspReply(unsigned code, unsigned status = 0, uint16_t first = 0, uint16_t second = 0);
    void nextDspReply();
    void dspCommand(uint32_t command);
    void advanceDspCapture(uint64_t elapsedNs);
    void queueDspPlaybackData();
    void finishDspPlaybackData();
    uint32_t nextDspPlaybackFrame();
    void startDspPlayback();
    void stopDspPlayback();
    void finishDspCapture();
    void dspPlaybackRequest();

    struct MemoryStickHost;
    std::unique_ptr<MemoryStickHost> memoryStick;
    struct DspStream;
    std::unique_ptr<DspStream> dsp;

    bool lcdRegisters(uint32_t offset, bool write, uint32_t& value);
    bool geRegisters(uint32_t offset, bool write, uint32_t& value);
    using GePacket = std::array<uint32_t, 8>;
    void geList(uint32_t address);
    void geFinish(uint32_t status);
    bool geExecute(const GePacket& packet);
    bool geRaster(const GePacket& packet);
    bool geYuv(const GePacket& packet);
    struct UartHost;
    bool hasBluetooth() const { return bluetooth || ifxBluetooth; }
    bool th55BtResetOnBit3() const;
    bool bluetoothPowered() const;
    bool bluetoothCanReceive() const;
    void resetBluetooth();
    bool bluetoothReady() const;
    void bluetoothPinsChanged();
    void advanceBluetooth();
    std::unique_ptr<CsrBcspRadio> bluetooth;
    std::unique_ptr<HheIfxRadio> ifxBluetooth;
    uint64_t bluetoothNextNs = 0;
    bool bluetoothCts = false;

    std::unique_ptr<UartHost> uartHost;
    uint64_t uartHostTimeNs = 0;

    std::unique_ptr<HheWifiCf> wifi;
    std::array<uint8_t, 16> cfSlot{};
    void advanceUart(unsigned port, uint64_t elapsedNs);
    void updateUartIrq(unsigned port);
    void updateRtcIrq();
    uint32_t powerInputs() const;
    uint32_t batterySample() const;
    uint32_t mainStatus() const;
    void wakeIf(bool event);

    void (*busSync)(void*) = nullptr;
    void* busSyncContext = nullptr;
    ArmMem* busMemory = nullptr;
    ArmRam* edramRegion = nullptr;
    ArmRam* sramRegion = nullptr;
    ArmRam* dspRamRegion = nullptr;
    std::vector<uint8_t> edramBytes;
    std::array<uint8_t, sramSize> sramBytes{};
    std::array<uint32_t, edramSize / 32768> edramDirty{};
    uint32_t sramDirty = 0;
    std::array<uint8_t, dspRamSize> dspRamBytes{};
    uint32_t dspRamDirty = 0;

    std::unique_ptr<H4350Doc::Controller> doc;
    std::unique_ptr<DiskOnChip> vz90Doc;
    std::unique_ptr<HheVz90Cf> vz90Cf;
    bool cfSwapOnLoad = false;
    std::optional<UnknownAccess> unknown;
    std::array<Uart, 4> uarts;
    std::array<uint32_t, 4> subLine{}, subMask{};
    uint32_t mainLine = 0, mainMask = 0, fastMask = 0;
    uint32_t extLine = 0, extStatus = 0, extMask = 0;
    uint32_t timerControl = 0, timerEnable = 0, timerCompare = 0, timerCounter = 0;
    std::array<uint32_t, 2> auxiliaryTimerControl{};
    uint64_t timerFraction = 0;
    bool timerPending = false;
    uint32_t rtcSeconds = 0x93a80, rtcAlarm = 0, rtcEnable = 0, rtcWake = 0, rtcControl = 0x80;
    bool rtcPending = false;
    uint64_t rtcFraction = 0;
    uint32_t wdControl = 0, wdConfig = 0, wdCounter = 0;
    uint32_t wdRemaining = 0;
    uint64_t wdFraction = 0;
    bool resetRequested = false, asleep = false;
    uint32_t codeMHz = 123, frequencyMHz = 123, clockGates = 0, resetCause = 0, wakeMask = 0;
    uint32_t powerTransition = 0, sleepControl = 0, sleepRequest = 0;
    uint64_t uniqueId;
    const bool th55, vz90;
    bool uniqueReady = false;
    std::array<uint32_t, 12> i2c{};
    uint8_t i2cAddress = 0;
    bool i2cFirstByte = true;
    unsigned i2cReadRemaining = 0;
    HheCameraModule cameraModule;
    HheIndexedCameraModule th55CameraModule;
    HheMgkeyEeprom mgkeyEeprom;
    std::array<uint32_t, 8> camera{};
    uint64_t cameraFrame = 0;
    uint64_t cameraRemainingNs = 0;
    uint32_t cameraDmaAddress = 0, cameraDmaPixels = 0;
    CameraSource cameraSource;
    unsigned cameraFences = 0;
    std::vector<uint8_t> cameraRgb;
    uint8_t i2cOutput = 0xff, i2cWriteByte = 0;
    std::array<uint8_t, 4> vz90Gpio{0xff, 0xff, 0, 0xff};
    uint8_t vz90GpioIndex = 0, vz90OledBrightness = 100;
    bool vz90I2cFirstData = true;
    bool vz90RemoteConnected = false;
    uint16_t vz90RemoteSample = 0;
    bool i2cWritePending = false, i2cOutputWritten = false;
    Fifo keyboard;
    uint32_t usbControl = 0, usbPullUp = 0;
    struct UsbDma {
        uint32_t address = 0, peer = 0, length = 0, config = 0, status = 0;
        bool active = false;
    };
    struct UsbController {
        std::array<uint32_t, 10> control{};
        std::array<std::array<uint32_t, 21>, 5> endpoints{};
        std::array<UsbDma, 2> dma{};
        uint32_t status = 0, mask = 0, configured = 0, enableCount = 0;
        uint8_t address = 0, request = 0, requestValue = 0;
        bool standardStatus = false;
    } usb;
    bool usbCable = true;
    void (*usbNotify)(void*) = nullptr;
    void* usbNotifyContext = nullptr;
    uint32_t memoryStickControl = 0, memoryStickMode = 0;
    uint32_t adcCommand = 0, penIrq = 0;
    uint16_t penX = 0, penY = 0;
    bool penDown = false, penPending = false;
    std::array<uint32_t, 13> keys{};
    uint32_t keyState = 0, jogControl = 0;
    bool holdKey = false;
    Fifo jogNotches;
    std::array<uint32_t, 6> tone{};
    AudioQueue* audioQueue = nullptr;
    Wm8750 codec;
    std::array<uint8_t, 2> codecBytes{};
    uint8_t codecByteCount = 0;
    uint64_t toneFraction = 0;
    uint32_t tonePhase = 0;
    uint32_t backlightDuty = 0xff;
    std::array<uint32_t, 16> audio{};
    std::array<AudioDma, 2> audioDma{};
    uint32_t audioFrame = 0;
    uint32_t dspBanks = 0, dspBankControl = 0;
    std::array<uint32_t, 2> dspAudioPosition{};
    std::array<uint32_t, 15> dspMailbox{};
    uint16_t dspPendingReply = 0;
    uint32_t desControl = 0, desMode = 0;
    std::array<uint32_t, 8> desWords{};
    uint32_t geControl = 0, geStatus = 0, geListAddress = 0, geDebugRegister = 0;
    uint32_t geFifoWords = 0, geListWords = 0;
    GePacket geFifo{};
    unsigned geFifoCount = 0;
    uint64_t geCommands = 0;
    std::array<uint32_t, 13> lcd{};
    std::optional<uint32_t> frameOffset;
    uint32_t secondLayerOffset = 0;
    std::array<uint32_t, 12> systemGpio{};
    BatteryPower battery{BatteryPower::Mode::maximum, 100, false};
    bool cradled = false, headphones = false;
    std::array<std::array<uint32_t, 12>, 11> gpio{};
    std::array<uint32_t, 19> bus{};
    std::array<uint32_t, 18> power{}, gates{}, clocks{}, pll0{}, pll1{};
    std::array<uint32_t, 18> speed{};
    std::array<uint32_t, 32> sdram{};
};

#endif
