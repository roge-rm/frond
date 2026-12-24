#ifndef FROND_SOC_OMAP1510_H
#define FROND_SOC_OMAP1510_H

#include <cstdint>
#include <string>

#include "savestate/ChunkTypeUarm.h"
#include <memory>

#include "audio_input.h"
#include "HostUartPort.h"
#include "UsbDevicePort.h"

struct AudioQueue;

template <typename Type> class Savestate;
template <typename Type> class SavestateProbe;
template <typename Type> class SavestateLoader;

struct ArmCpu;
struct ArmMem;

class Omap1510 {
   public:
    static constexpr uint32_t flashSize = 8 * 1024 * 1024;
    static constexpr uint32_t tungstenBootOffset = 0x20000;
    static constexpr uint32_t sdramSize = 16 * 1024 * 1024;
    static constexpr uint32_t cpuHz = 144000000;

    struct Access {
        uint64_t cycle;
        uint32_t pc, address, value;
        unsigned size;
        bool write, mapped;
    };
    using Trace = void (*)(void*, const Access&);

    // The board keeps the flash image for the life of the SoC.
    explicit Omap1510(uint8_t* flash, uint32_t bootOffset = 0, uint32_t dramSize = sdramSize);
    ~Omap1510();

    static constexpr unsigned screenWidth = 320;
    static constexpr unsigned screenHeight = 320;

    ArmCpu* cpu() const;
    ArmMem* bus() const;
    uint8_t* sdram();
    const uint8_t* sdram() const;
    bool readFrame(uint16_t* rgb565) const;
    uint8_t backlight() const;
    void setPen(int x, int y, bool down);
    void setKey(unsigned row, unsigned column, bool down);
    bool sliderOpen() const;
    void setSliderOpen(bool open);
    void preserveRtcFrom(const Omap1510& previous);
    // A reset leaves the internal SRAM alone. The boot code checks a signature at its top and
    // clears the storage heap without it.
    void preserveSramFrom(const Omap1510& previous);
    void setSdCard(bool inserted);
    void setSdWriteProtect(bool on);
    bool sdInserted() const;
    const char* sdIdentity() const;
    uint64_t cycles() const;
    bool stopped() const;
    uint64_t osTimerExpirations() const;
    void skippedCycles(uint64_t& idle, uint64_t& poll) const;
    void setTrace(Trace trace, void* context);
    bool enableFast();
    void step();
    void setAudioQueue(AudioQueue* queue);
    void setMicrophoneSource(const AudioInputSource* source);
    void setMicrophoneFenced(bool fenced);
    void setSerialHooks(bool infrared, const SerialHostHooks* hooks);
    void setSerialInputs(uint8_t inputs);
    HostUartMode serialMode(bool infrared) const;
    bool serialWantsInput() const;
    bool serialDtr() const;
    void kickSerial();
    void setHostIoPaused(bool paused);
    bool setBluetooth(const std::string& path, std::string& error);
    std::string bluetoothState() const;
    void preserveBluetoothFrom(Omap1510& previous, bool checkpoint);
    void preserveSerialPeerFrom(Omap1510& previous);
    UsbDevicePort usbPort();
    void setUsbCable(bool attached);
    void updateUsbIrqs();
    bool powerSleeping() const;
    AudioInputDemand microphoneDemand() const;
    void runUntil(uint64_t end);

    // Frond stores external SDRAM separately as the session's RAM.
    void Save(Savestate<ChunkType>& state);
    void Save(SavestateProbe<ChunkType>& state);
    void Load(SavestateLoader<ChunkType>& state);

   private:
    template <typename State> void SaveTo(State& state);
    template <typename Helper> void DoSaveLoad(Helper& helper, uint32_t version);
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif
