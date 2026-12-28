#ifndef FROND_SOC_OMAP1510_H
#define FROND_SOC_OMAP1510_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "savestate/ChunkTypeUarm.h"
#include <memory>

#include "audio_input.h"
#include "camera_input.h"
#include "HostUartPort.h"
#include "UsbDevicePort.h"

namespace frondRadio { class MessagingRouter; class MmsService; struct MessagingCapabilities; class GsmModem; }
struct AudioQueue;

template <typename Type> class Savestate;
template <typename Type> class SavestateProbe;
template <typename Type> class SavestateLoader;

struct ArmCpu;
struct ArmMem;

// The DAL's delay loop: LDR r1 from an MPU timer's control register, LSLS r1, #31, BMI back.
struct Omap1510DelayLoop {
    uint8_t timer, addressRegister;
    uint32_t sum;
};

// A case slider on MPUIO3, by the level it reads when open.
enum class Omap1510Slider : uint8_t { none, openLow, openHigh };

// A card slot on the MMC controller, by the level on GPIO9 that turns its supply on. The Treo 600's is on its latch.
enum class Omap1510Mmc : uint8_t { none, onHigh, onLow, onLatch };

// What differs between the Palms built round this SoC.
struct Omap1510Board {
    uint32_t cpuHz, dramSize;
    uint32_t dieId;
    // Input pins at rest.
    uint16_t gpioInputs, mpuioInputs;
    // Starts in the big card with the flash shown at its later virtual address, in place of Palm's
    // boot loader. Otherwise the CPU starts in the small card at 0.
    bool loader;
    // The Tungsten T and T2's DSP audio, slider, Bluetooth and SPI card slot.
    bool tungstenT;
    // TSC2102 touch and audio codec on uWire. Otherwise an ADS7846.
    bool tsc2102;
    // Where Palm OS maps the flash.
    uint32_t flashBase;
    Omap1510DelayLoop delay;
    Omap1510Slider slider = Omap1510Slider::none;
    // Pixels each way.
    uint16_t screen = 320;
    // An ADS7846 that reads higher towards the bottom of the panel.
    bool yPlateDown = false;
    // The Treo 600's AC'97 codec with touch on McBSP2, output latch and 6x8 keypad.
    bool treo600 = false;
    Omap1510Mmc mmc = Omap1510Mmc::none;
    // A buzzer on the tone generator and no codec.
    bool buzzer = false;
    // The Zire 71's camera.
    bool camera = false;
    // A headphone jack that reads high with a plug in, on GPIO14 or on the Treo 600 GPIO1.
    bool jack = false;
    // The host sets the battery level and charger, which is on MPUIO2 except on the Treo 600.
    bool battery = false;
    // Every GPIO pin reads as the MPU's. The Zire 21's DAL opens one more event for each other pin at every sleep.
    bool ownsPins = false;
};

inline constexpr Omap1510Board tungstenTBoard{144000000, 16u << 20, 0x1b47002f, 0x0060, 0x1000, true, true, false, 0x40000000, {1, 5, 0x265d0c70}, Omap1510Slider::openLow};
inline constexpr Omap1510Board tungstenT2Board{144000000, 32u << 20, 0x1b47002f, 0x0060, 0x1000, true, true, false, 0x40000000, {1, 5, 0x265d0c70}, Omap1510Slider::openLow};
// OMAP311. Pen up on GPIO6, no AC power on MPUIO2 and no card on MPUIO4.
inline constexpr Omap1510Board tungstenEBoard{126000000, 32u << 20, 0x3b57402f, 0x0040, 0x0014, false, false, true, 0x30000000, {0, 6, 0x3a6df0e8},
                                              Omap1510Slider::none, 320, false, false, Omap1510Mmc::onHigh, false, false, true, true};
// OMAP311. Pen up on GPIO6, no AC power on MPUIO2.
inline constexpr Omap1510Board zire21Board{126000000, 8u << 20, 0x3b57402f, 0x0040, 0x0004, false, false, false, 0x30000000, {0, 6, 0x3a6df0e8},
                                           Omap1510Slider::none, 160, false, false, Omap1510Mmc::none, true, false, false, true, true};
// OMAP310. Pen up on GPIO6, slider closed on MPUIO3, no AC power on MPUIO2 and no card on MPUIO4.
inline constexpr Omap1510Board zire71Board{144000000, 16u << 20, 0x1b47002f, 0x0040, 0x0014, false, false, false, 0x30000000, {0, 6, 0x3a6df0e8},
                                           Omap1510Slider::openHigh, 320, true, false, Omap1510Mmc::onLow, false, true, true, true};
// OMAP1510. Runs its own boot card from 0. No headset on GPIO1, the ringer switch at sound on GPIO7 and no lock on
// GPIO12. The radio's inputs rest high.
inline constexpr Omap1510Board treo600Board{144000000, 32u << 20, 0x1b47002f, 0xef7d, 0xffff, false, false, false, 0x40000000, {0, 4, 0x058161d8},
                                            Omap1510Slider::none, 160, false, true, Omap1510Mmc::onLatch, false, false, true, true};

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
    Omap1510(uint8_t* flash, const Omap1510Board& board);
    ~Omap1510();

    // The largest screen. The board says how much of it is used.
    static constexpr unsigned screenWidth = 320;
    static constexpr unsigned screenHeight = 320;

    ArmCpu* cpu() const;
    ArmMem* bus() const;
    uint8_t* sdram();
    const uint8_t* sdram() const;
    bool readFrame(uint16_t* rgb565) const;
    // Whether the panel shows what's in last, which then holds what it shows now.
    struct LcdFrame { uint32_t control = 0; std::vector<uint8_t> bytes; };
    bool sameFrame(LcdFrame& last) const;
    uint8_t backlight() const;
    void setPen(int x, int y, bool down);
    void setKey(unsigned row, unsigned column, bool down);
    bool sliderOpen() const;
    void setSliderOpen(bool open);
    void preserveRtcFrom(const Omap1510& previous);
    // A reset leaves the internal SRAM alone. The boot code checks a signature at its top and
    // clears the storage heap without it.
    void preserveSramFrom(const Omap1510& previous);
    // A reset that keeps RAM reports itself as warm.
    void setWarmReset();
    void setSdCard(bool inserted);
    void setSdWriteProtect(bool on);
    // The host card a loaded session had is back.
    void remountSd();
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
    void setCameraSource(const CameraSource* source, bool fenced);
    void setMicrophoneSource(const AudioInputSource* source);
    void setMicrophoneFenced(bool fenced);
    void setSerialHooks(bool infrared, const SerialHostHooks* hooks);
    void setSerialInputs(uint8_t inputs);
    HostUartMode serialMode(bool infrared) const;
    bool serialWantsInput() const;
    bool serialDtr() const;
    void kickSerial();
    // Whether the infrared receiver can take a keyboard packet now, then the packet's 6 bytes.
    bool infraredKeyboardReady() const;
    void receiveInfraredKeyboard(const uint8_t* packet);
    void setHostIoPaused(bool paused);
    bool setBluetooth(const std::string& path, std::string& error);
    std::string bluetoothState() const;
    bool SetTreoMessaging(std::shared_ptr<frondRadio::MessagingRouter> router,
                          std::shared_ptr<frondRadio::MmsService> mms, std::string_view number,
                          frondRadio::MessagingCapabilities capabilities);
    frondRadio::GsmModem* phone() const;
    void preservePhoneFrom(Omap1510& previous, bool checkpoint, bool reset);
    void preserveBluetoothFrom(Omap1510& previous, bool checkpoint);
    void preserveSerialPeerFrom(Omap1510& previous);
    UsbDevicePort usbPort();
    void setUsbCable(bool attached);
    void updateUsbIrqs();
    void setHeadphones(bool in);
    // The Treo 600's ringer switch.
    bool silent() const;
    void setSilent(bool on);
    // The Treo 600's light behind the keys.
    bool keyboardLight() const;
    void setBattery(unsigned percent, bool charger);
    bool lcdEnabled() const;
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
