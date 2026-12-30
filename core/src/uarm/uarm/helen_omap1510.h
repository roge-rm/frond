#ifndef FROND_HELEN_OMAP1510_H
#define FROND_HELEN_OMAP1510_H

#include <cstdint>
#include <string>

#include "savestate/ChunkTypeUarm.h"
#include <memory>

#include "audio_input.h"
#include "HostUartPort.h"
#include "UsbDevicePort.h"

struct AudioQueue;
class DiskOnChip;
class HelenCover;
struct HelenMmc;
class NokiaCmt;
class NokiaDsp;
struct CameraSource;
class StateWriter;
class StateReader;

template <typename Type> class Savestate;
template <typename Type> class SavestateProbe;
template <typename Type> class SavestateLoader;

struct ArmCpu;
struct ArmMem;

// What differs between the boards built round this SoC.
struct HelenOmap1510Board {
    uint32_t cpuHz, dramSize;
    uint32_t dieId;
    // Input pins at rest.
    uint16_t gpioInputs, mpuioInputs;
    // Starts in the big card with the flash shown at its later virtual address, in place of Palm's
    // boot loader.
    bool loader;
    // The Tungsten T and T2's DSP audio, slider, Bluetooth and SPI card slot.
    bool tungstenT;
    // Nokia's Series 80 board: starts in SDRAM at entry, no NOR, the keyboard controller on I2C and
    // two panels on uWire.
    bool helen = false;
    uint32_t entry = 0;
    uint16_t screenWidth = 320, screenHeight = 320;
    bool helen9500 = false, helen9300i = false;
};

inline constexpr HelenOmap1510Board helenTungstenTBoard{144000000, 16u << 20, 0x1b47002f, 0x0060, 0x1000, true, true};
inline constexpr HelenOmap1510Board helenTungstenT2Board{144000000, 32u << 20, 0x1b47002f, 0x0060, 0x1000, true, true};
// The keyboard controller's interrupt is idle low on MPUIO2. The phone is awake on MPUIO3, the
// battery cover is closed on MPUIO7 and no card is in the slot on GPIO4.
inline constexpr HelenOmap1510Board helenBoard{150000000, 64u << 20, 0x1b47002f, 0x0010, 0x0000, false, false,
                                          true, 0x10600000, 640, 200};
inline constexpr HelenOmap1510Board helen9500Board = [] {
    auto board = helenBoard;
    board.helen9500 = true;
    board.mpuioInputs |= 1u << 1;  // ACX100 IRQ is idle high.
    return board;
}();

inline constexpr HelenOmap1510Board helen9300iBoard = [] {
    auto board = helenBoard;
    board.helen9300i = true;
    return board;
}();

class HelenOmap1510 {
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
    explicit HelenOmap1510(uint8_t* flash, uint32_t bootOffset = 0, uint32_t dramSize = sdramSize);
    explicit HelenOmap1510(const HelenOmap1510Board& board);
    ~HelenOmap1510();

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
    void preserveRtcFrom(const HelenOmap1510& previous);
    // A reset leaves the internal SRAM alone. The boot code checks a signature at its top and
    // clears the storage heap without it.
    void preserveSramFrom(const HelenOmap1510& previous);
    void setSdCard(bool inserted);
    void setSdWriteProtect(bool on);
    bool sdInserted() const;
    const char* sdIdentity() const;
    uint64_t cycles() const;
    bool stopped() const;
    uint64_t osTimerExpirations() const;
    bool waiting() const;
    // Passes the time of a wait for interrupt up to end. False if the CPU isn't in one.
    bool passWait(uint64_t end);
    void skippedCycles(uint64_t& idle, uint64_t& poll) const;
    void setTrace(Trace trace, void* context);
    bool enableFast();
    void step();
    // earlier is the clocks the machine ran before this SoC, for the marks in the queue.
    void setAudioQueue(AudioQueue* queue, uint64_t earlier = 0);
    // The Helen board's sound tasks.
    NokiaDsp& helenSound();
    void setMicrophoneSource(const AudioInputSource* source);
    void setMicrophoneFenced(bool fenced);
    void setSerialHooks(bool infrared, const SerialHostHooks* hooks);
    void saveHelenWifi(StateWriter& archive);
    void loadHelenWifi(StateReader& archive);
    void saveHelenCamera(StateWriter& archive);
    void loadHelenCamera(StateReader& archive);
    void setHelenCameraSource(const CameraSource* source);
    void setSerialInputs(uint8_t inputs);
    HostUartMode serialMode(bool infrared) const;
    bool serialWantsInput() const;
    bool serialDtr() const;
    void kickSerial();
    void setHostIoPaused(bool paused);
    bool setBluetooth(const std::string& path, std::string& error);
    std::string bluetoothState() const;
    void preserveBluetoothFrom(HelenOmap1510& previous, bool checkpoint);
    void preserveSerialPeerFrom(HelenOmap1510& previous);
    UsbDevicePort usbPort();
    // The flash on chip select 0 of the Series 80 board. The board keeps it.
    void setDiskOnChip(DiskOnChip* chip);
    // The phone processor on UART2 of the Helen board. The caller owns it.
    void setPhone(NokiaCmt* phone);
    // Opens or closes the Helen board's lid.
    void setHelenLid(bool open);
    bool helenLidOpen() const;
    // Its cover screen (helen_cover.h).
    HelenCover& helenCover();
    const HelenCover& helenCover() const;
    // The card in store 0 goes into the Helen board's slot. False if its size doesn't fit an MMC card.
    bool insertHelenCard(bool locked);
    void ejectHelenCard();
    HelenMmc& helenCard();
    // The battery cover, which is also the card slot's door.
    void setHelenBatteryCover(bool open);
    bool helenBatteryCoverOpen() const;
    // A key of the Helen board's keyboard by its controller number. It takes 16 changes at most until the
    // guest reads them.
    void pressHelenKey(unsigned number, bool down);
    unsigned helenKeysWaiting() const;
    // The Helen board asked to start again. Nothing runs after that. Its owner makes a new one.
    bool restarting() const;
    uint64_t restartClock() const;
    uint64_t frameCycles() const;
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
    template <typename Helper> void DoSaveLoad(Helper& helper, uint32_t version, bool loading);
    void runExact(uint64_t end);
    void setHelenCardPin(bool present);
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif
