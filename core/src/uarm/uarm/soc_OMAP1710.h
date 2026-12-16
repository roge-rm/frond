#ifndef FROND_SOC_OMAP1710_H
#define FROND_SOC_OMAP1710_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

struct ArmCpu;
struct NAND;
struct AudioQueue;
struct AudioInputSource;
struct AudioInputDemand;
struct SerialHostHooks;
class UsbDevicePort;
enum class ChunkType : uint32_t;
template <class> class Savestate;
template <class> class SavestateProbe;
template <class> class SavestateLoader;

class Omap1710 {
   public:
    static constexpr uint32_t cpuHz = 252000000;
    static constexpr size_t rawNandSize = 2112 * 65536;
    static constexpr size_t maxKernelSize = 2 * 1024 * 1024;
    static constexpr unsigned displayWidth = 800;
    static constexpr unsigned displayHeight = 480;

    struct Access {
        uint32_t pc, address, value;
        unsigned size;
        bool write;
    };
    using UnsupportedAccess = void (*)(void*, const Access&);

    enum class Boot { initfs, rootfs, rootShell };
    enum class Timing { oneClock, branchRefill };

    struct Counts {
        uint64_t cycles, instructions, idleCycles;
    };

    // NAND storage belongs to the caller and is writable for the life of the board.
    Omap1710(uint8_t* nand, const uint8_t* kernel, size_t kernelSize, Boot boot = Boot::initfs,
             Timing timing = Timing::oneClock);
    ~Omap1710();

    ArmCpu* cpu() const;
    NAND* flash() const;
    void reboot(const uint8_t* kernel, size_t kernelSize, bool powerCycle = false);
    bool setFast(bool enabled);
    // The caller manages slot zero in the shared card store.
    bool mountMmc(bool writeProtected = false);
    void unmountMmc();
    void setMmcWriteProtect(bool enabled);
    void setMmcCoverOpen(bool open);
    UsbDevicePort usbPort();
    void setUsbCable(bool connected);
    void setBatteryLevel(unsigned percent);
    void setChargerConnected(bool connected);
    void setPowerButton(bool pressed);
    bool poweredOff() const;
    void setHeadphones(bool inserted);
    void updateUsbIrqs();
    void setConsole(const SerialHostHooks& hooks);
    bool setBluetooth(const std::string& path, std::string& error);
    std::string bluetoothStatus() const;
    bool setWifiNetwork(bool enabled);
    void setAudioQueue(AudioQueue* queue);
    void setAudioInput(const AudioInputSource* source);
    void setMicrophoneFence(bool fenced);
    AudioInputDemand audioInputDemand() const;
    void setUnsupportedAccess(UnsupportedAccess callback, void* context);
    const uint16_t* displayPixels() const;
    unsigned displayUpdates() const;
    bool displayOn() const;
    void setTouch(unsigned adcX, unsigned adcY, bool pressed);
    void setKey(unsigned column, unsigned row, bool pressed);
    void runUntil(uint64_t end);
    Counts counts() const;
    bool canSaveLive() const;
    void saveLive(Savestate<ChunkType>& state);
    void saveLive(SavestateProbe<ChunkType>& state);
    void loadLive(SavestateLoader<ChunkType>& loader);
    bool commitLive(Omap1710& prepared);
    bool liveMmcPresent() const;

   private:
    friend struct Omap1710SnapshotCodec;
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif
