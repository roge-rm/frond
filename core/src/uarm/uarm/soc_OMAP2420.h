#ifndef FROND_SOC_OMAP2420_H
#define FROND_SOC_OMAP2420_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

template <typename T> class Savestate;
template <typename T> class SavestateLoader;
template <typename T> class SavestateProbe;
enum class ChunkType : uint32_t;
class CardBacking;
class UsbDevicePort;
class Pxa270Ohci;
struct ArmCpu;
struct NAND;
struct AudioQueue;
struct AudioInputSource;
struct AudioInputDemand;
struct CameraSource;
class NokiaIsi;
struct SerialHostHooks;

struct Omap2420FmSource {
    void* context = nullptr;
    uint32_t (*readStereo)(void*) = nullptr;  // 44.1 kHz, signed 16-bit left then right.
};

class Omap2420 {
   public:
    static constexpr uint32_t cpuHz = 330000000;
    static constexpr uint32_t ramBase = 0x80000000;
    static constexpr uint32_t ramSize = 128 * 1024 * 1024;
    static constexpr uint32_t kernelAddress = ramBase + 0x8000;

    static constexpr unsigned displayWidth = 800;
    static constexpr unsigned displayHeight = 480;

    enum class Model { n800, n810 };
    enum class Engine { automatic, exact, fast };
    struct Partition {
        std::string name;
        uint32_t offset, size, mask;
    };
    struct Access {
        uint32_t pc, address, value;
        unsigned size;
        bool write;
    };
    using UnsupportedAccess = void (*)(void*, const Access&);

    Omap2420(Model model, const std::vector<uint8_t>& kernel, std::vector<uint8_t> oneNand,
             const std::vector<Partition>& partitions, const std::string& commandLine,
             std::vector<uint8_t> otp = {}, Engine engine = Engine::automatic);
    Omap2420(Model model, const std::vector<uint8_t>& kernel, uint8_t* oneNand,
             const std::vector<Partition>& partitions, const std::string& commandLine);
    // Loads an inflated Symbian core at symbianLoad and starts it at +0x200 in SVC. The core is linked
    // at virtual 0x80000000 and keeps reserved blocks in the RAM below its load address.
    static constexpr uint32_t symbianLoad = ramBase + 0x100000;
    struct SymbianCore {
        bool sim = false;
        // Two records the E90's loader leaves in RAM for its secure side, at most certificatesMax and
        // protectedAppsMax bytes.
        std::vector<uint8_t> certificates = {}, protectedApps = {};
    };
    static constexpr uint32_t certificatesMax = 0x1000, protectedAppsMax = 0xdd00;
    Omap2420(SymbianCore, const std::vector<uint8_t>& core, std::vector<uint8_t> oneNand,
             Engine engine = Engine::automatic);
    // Takes the flash by pointer. Without one the caller attaches its file to flashStorage().
    Omap2420(SymbianCore, const std::vector<uint8_t>& core, uint8_t* oneNand, Engine engine = Engine::automatic);
    ~Omap2420();

    void reboot(const std::vector<uint8_t>& kernel, const std::vector<Partition>& partitions,
                const std::string& commandLine, bool fast, bool powerCycle);
    // Starts the E90 again with its flash, card, lid and phone memory kept.
    void rebootSymbian(SymbianCore, const std::vector<uint8_t>& core, bool powerCycle);
    // The E90's kernel has asked the PRCM for a restart and waits for it.
    bool resetRequested() const;
    NAND* flashStorage() const;
    void powerOnFlash();
    uint64_t instructions() const;
    bool canSaveLive() const;
    void saveLive(Savestate<ChunkType>& state);
    void saveLive(SavestateProbe<ChunkType>& state);
    void loadLive(SavestateLoader<ChunkType>& loader);
    bool commitLive(Omap2420& prepared);

    ArmCpu* cpu() const;
    bool setFast(bool fast);
    const uint16_t* displayPixels() const;
    const uint16_t* coverPixels() const;
    bool displayVisible() const;
    bool coverVisible() const;
    unsigned displayFrames() const;
    void setTouchRaw(unsigned x, unsigned y, bool pressed);
    bool setKey(unsigned linuxKey, bool pressed);
    bool setSlideOpen(bool open);
    bool setKeyboardLocked(bool locked);
    bool setStorage(unsigned slot, std::shared_ptr<CardBacking> backing, bool writeProtected = false);
    bool setStorageSlot(unsigned slot, bool inserted, bool writeProtected);
    void setStorageWriteProtect(unsigned slot, bool enabled);
    bool setStorageCover(unsigned slot, bool open);
    void setBatteryLevel(unsigned percent);
    bool batteryCharging() const;
    void setChargerConnected(bool connected);
    void setPowerButton(bool held);
    void forwardClock(uint64_t seconds);
    void setHeadphones(bool inserted);
    void setUsbCable(bool connected);
    bool setE90InnerKey(unsigned number, bool pressed);
    // False while the keyboard's controller holds changes the guest hasn't read.
    bool e90InnerKeyRoom() const;
    bool setE90CoverKey(unsigned row, unsigned column, bool pressed);
    void setE90LidOpen(bool open);
    bool e90LidOpen() const;
    // The phone side and the power chip's clock, null on the other boards.
    NokiaIsi* e90Phone() const;
    UsbDevicePort usbPort();
    void setUsbHostPeripheral(Pxa270Ohci* peripheral);
    void setTemperature(int milliCelsius);
    bool setAmbientLight(uint16_t broad, uint16_t infrared);
    void setAudioQueue(AudioQueue* queue);
    void setAudioInputSource(const AudioInputSource* source);
    void fenceAudioInput(bool fenced);
    AudioInputDemand audioInputDemand() const;
    void setCameraSource(const CameraSource* source);
    void fenceCameraSource(bool fenced);
    bool setCameraOpen(bool open);
    bool setCameraTurned(bool turned);
    bool setBluetooth(const std::string& endpoint, std::string& error);
    std::string bluetoothStatus() const;
    bool setWifiNetwork(bool enabled);
    bool setGpsPosition(const std::string& position);
    bool useHostGps();
    bool setGpsHostFix(const std::string& position);
    void disableGps();
    bool setFmStation(unsigned frequencyHz, Omap2420FmSource source);
    void setConsole(const SerialHostHooks& hooks);
    void setUnsupportedAccess(UnsupportedAccess callback, void* context);
    void runUntil(uint64_t end);
    uint64_t nextEvent() const;
    uint64_t cycles() const;
    uint64_t idleCycles() const;

   private:
    friend struct Omap2420SnapshotCodec;
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif
