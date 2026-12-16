#ifndef FROND_SOC_OMAP3430_H
#define FROND_SOC_OMAP3430_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct ArmCpu;
struct NAND;
enum class ChunkType : uint32_t;
template <class T> class Savestate;
template <class T> class SavestateLoader;
template <class T> class SavestateProbe;
struct CameraSource;
class CardBacking;
struct SerialHostHooks;
class UsbDevicePort;
struct AudioQueue;
struct AudioInputSource;
struct AudioInputDemand;
namespace maemo_gpu { class Renderer; }

class Omap3430 {
public:
    static constexpr uint32_t cpuHz = 500000000, ramBase = 0x80000000, ramSize = 256u << 20;
    static constexpr unsigned displayWidth = 800, displayHeight = 480;
    struct Partition {
        std::string name;
        uint32_t offset, size, mask;
    };
    struct BootConfig {
        std::string commandLine, hardwareBuild, noloVersion;
        uint32_t hardwareRevision;
        std::vector<Partition> partitions;
        bool probeDisconnectedUsb = true;
        bool probeCharger = true;
        bool probeFuelGauge = true;
        bool saveGraphics = false;
    };
    struct BusAccess {
        uint32_t pc, address, value;
        unsigned size;
        bool write;
    };

    Omap3430(const std::vector<uint8_t>& kernel, std::vector<uint8_t> flash,
             std::vector<uint8_t> otp, std::shared_ptr<CardBacking> emmc, const BootConfig& config);
    Omap3430(const std::vector<uint8_t>& kernel, std::vector<uint8_t> flash, std::vector<uint8_t> otp,
             std::shared_ptr<CardBacking> emmc, const BootConfig& config,
             std::unique_ptr<maemo_gpu::Renderer> graphics);
    ~Omap3430();

    ArmCpu* cpu() const;
    bool setFast(bool enabled);
    NAND* flashStorage() const;
    void reboot(const std::vector<uint8_t>& kernel, const BootConfig& config, bool fast, bool powerCycle,
                std::unique_ptr<maemo_gpu::Renderer> graphics);
    void forwardClock(uint64_t seconds);
    bool canSaveLive() const;
    bool canSaveGraphics() const;
    void saveLive(Savestate<ChunkType>& state);
    void saveLive(SavestateProbe<ChunkType>& state);
    void loadLive(SavestateLoader<ChunkType>& state);
    bool commitLive(Omap3430& prepared);
    void setSerial(const SerialHostHooks& hooks);
    void traceUnsupported(void (*trace)(void*, const BusAccess&), void* context);
    void traceBus(void (*trace)(void*, const BusAccess&), void* context);
    void setTouchRaw(unsigned x, unsigned y, bool pressed);
    bool setKey(unsigned linuxCode, bool pressed);
    void setPowerButton(bool pressed);
    bool powered() const;
    void setSlideOpen(bool open);
    bool setCameraSource(unsigned camera, const CameraSource& source);
    void fenceCameraSource(bool fenced);
    void setCameraCover(bool open);
    void setCameraButton(bool focus, bool shutter);
    bool setMicroSd(std::shared_ptr<CardBacking> card, bool writeProtected = false);
    void setMicroSdCover(bool open);
    void setMicroSdWriteProtect(bool enabled);
    void setAcceleration(int xMilliG, int yMilliG, int zMilliG);
    void setAmbientLight(uint16_t broad, uint16_t infrared);
    void setProximity(bool near);
    uint8_t ledBrightness(unsigned channel) const;
    int vibrationPwm() const;
    enum class UsbCable { none, data, charger };
    void setUsbCable(UsbCable cable);
    UsbDevicePort usbPort();
    void setBatteryLevel(unsigned percent);
    bool batteryCharging() const;
    void setHeadphones(bool inserted, bool microphone = true);
    bool setBluetooth(const std::string& endpoint, std::string& error);
    std::string bluetoothStatus() const;
    void setFmStation(unsigned khz);
    using FmInput = uint32_t (*)(void*, unsigned rate);
    using FmOutput = void (*)(void*, uint64_t clock, unsigned rate, uint32_t sample);
    void setFmInput(void* context, FmInput input);
    void setFmOutput(void* context, FmOutput output);
    bool setWifiNetwork(bool enabled);
    using InfraredOutput = void (*)(void*, uint64_t, uint32_t, unsigned);
    void setInfraredOutput(void* context, InfraredOutput output);
    void setAudioQueue(AudioQueue* queue);
    void setAudioInputSource(const AudioInputSource* source);
    void fenceAudioInput(bool fenced);
    AudioInputDemand audioInputDemand() const;
    // Raw ARGB8888 scanout. Brightness is the panel backlight level from 0 to 255.
    const std::vector<uint32_t>& displayPixels() const;
    unsigned displayBrightness() const;
    uint64_t displayFrameNumber() const;
    void runUntil(uint64_t clocks);
    uint64_t clocks() const;
    uint64_t idleClocks() const;

private:
    friend struct Omap3430SnapshotCodec;
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif
