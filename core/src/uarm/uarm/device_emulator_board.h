#ifndef FROND_DEVICE_EMULATOR_BOARD_H
#define FROND_DEVICE_EMULATOR_BOARD_H

#include <array>
#include <memory>
#include <optional>
#include <utility>
#include <string_view>

#include "BatteryPower.h"
#include "device_emulator_firmware.h"
#include "device_emulator_folder.h"
#include "device_emulator_nor.h"
#include "HostSerial.h"
#include "keys.h"
#include "s3c2442_machine.h"

namespace frondRadio { class GsmModem; class MessagingRouter; }

namespace frondSync { class RapiAccess; }

namespace deviceEmulator {

class Board final : private S3c2410BoardBus {
   public:
    enum class Engine { automatic, exact, fast };

    struct Options {
        unsigned ramMib = 64;
        uint16_t width = 240;
        uint16_t height = 320;
        Engine engine = Engine::automatic;
        Edition edition = Edition::professional;
        // WM5 and WM 6.x Storage size, patched into the new machine's NOR (WM 6.x) or SDRAM image (WM5).
        // A saved NOR keeps it. storageReserveMib: StorageReserveMib of the image.
        unsigned storageMib = defaultStorageMib;
        unsigned storageReserveMib = 64;
        // Pocket PC 2003 SE's keyboard driver takes Fn as 0x63; WM5 and later as 0x21.
        Os os = Os::mobile6;
    };

    // Copies the image into NOR or keeps the records needed to reload SDRAM on reset.
    static std::unique_ptr<Board> create(const BootImage& boot, const Options& options, std::string& error);
    ~Board();
    enum class NetworkAdapter : uint8_t { off, cs8900, ne2000 };
    bool setNetworkAdapter(NetworkAdapter adapter, std::string& why);
    NetworkAdapter networkAdapter() const;
    enum class SyncPort { off, dma, serial };
    void setRapiAccess(std::shared_ptr<frondSync::RapiAccess> access);
    bool setActiveSync(SyncPort port, std::string& why);
    bool setCellularRadio(std::string_view peer, bool trace, std::string& why);
    bool setCellularMessaging(std::shared_ptr<frondRadio::MessagingRouter> router, std::string_view number);
    AudioInputDemand microphoneDemand() const;
    bool reconnectActiveSync(std::string& why);
    bool setSerialLink(unsigned uart, const HostSerial::Config& config, std::string& why);
    std::string serialEndpoint(unsigned uart) const;
    bool setInfraredLink(const HostSerial::Config& config, std::string& why);
    std::string infraredEndpoint() const;
    S3c2442Machine& machine() { return *soc; }
    uint32_t frameAddress() const { return recordImage ? 0x30100000 : 0x33f00000; }
    bool screen(std::vector<uint32_t>& pixels, unsigned& width, unsigned& height, std::string& why, bool abgr = false) const;
    // Input is applied between machine runs. Stylus coordinates follow the orientation returned by screen().
    void setStylus(bool down, unsigned x, unsigned y);
    void setPowerButton(bool down);
    bool setKey(KeyId key, bool down);
    // Samsung keyboard matrix code without the release bit. False if the SPI keyboard cannot queue it.
    bool setScanCode(uint8_t scan, bool down);

    void setBattery(const BatteryPower& value) { batteryPower = value; }
    const BatteryPower& battery() const { return batteryPower; }
    // Bits 0–2 select Car Kit, Headset and Speaker.
    void setAudioRoute(uint8_t bits);
    uint8_t audioRoute() const { return registers.speakerphone; }
    std::array<bool, 2> notificationLeds() const;
    bool vibrating() const { return registers.leds[3] == 1; }
    // An empty path ejects the card. The path and live host handles belong to the frontend.
    bool setCardFolder(const std::filesystem::path& path, std::string& why);
    void setCardStore(std::unique_ptr<FolderFs> store);
    FolderFs* cardStore() const { return card.store(); }
    // Ejects and reinserts the same card, which runs its autorun again.
    void reinsertCard();

    // Between runs, with the original firmware for this board. Loading keeps the selected engine.
    bool saveState(std::vector<uint8_t>& out, std::string& why);
    bool loadState(const uint8_t* data, size_t size, std::string& why);
    void softReset();
    void hardReset();

   private:
    bool appButton(unsigned n, bool down);
    Board(const Options& options, uint32_t norSize, const BootImage& boot);
    bool flashAccess(uint32_t address, unsigned size, bool write, void* data) override;
    uint8_t* flashReadPage(uint32_t address) override;
    S3cAccess ioAccess(uint32_t address, unsigned size, bool write, uint32_t& value) override;
    S3cAccess transportAccess(uint32_t offset, unsigned size, bool write, uint32_t& value);
    void resetDevices();
    void resetSync();
    void serviceHost();
    void scheduleHost();
    S3cAccess pcCardAccess(uint32_t address, unsigned size, bool write, uint32_t& value);
    bool pcCardPowered() const;
    uint32_t networkLevels() const;
    void updateNetworkIrqs(bool sfrWrite = false);
    void serviceNetwork(uint64_t now);
    void queueDmaLineStatus(uint8_t status);
    void updateDmaInterrupt(bool sfrWrite);
    void updateSerialLines();
    void serialWrite(unsigned channel, uint8_t byte);
    void uartConfigured(unsigned channel);
    void serviceUarts(uint64_t now);
    void serviceCellular(uint64_t now);
    bool serialLinkOpen() const;
    void signalEmulServ(uint32_t event);
    void cardChanged(bool wasAttached);
    void saveBoardSections(StateContainerWriter& file);
    template <class A> void identityFields(A& a) const;

    struct Record {
        uint32_t address;
        std::vector<uint8_t> bytes;
    };
    const Options options;
    const uint32_t entry;
    const bool recordImage;
    // The OAL takes its video mode from PA 0x30020044 (BootImage::videoArgs), else the 2003 SE BOOT mailbox.
    const bool videoArgs;
    uint64_t firmwareId = 0;
    BatteryPower batteryPower;
    FolderSharing card;
    bool cardDetachPending = false;
    // Buttons 1-4 held (bit n for Button n+1): the Windows key goes down with the first and up with the last.
    uint8_t heldAppButtons = 0;
    uint64_t cardReinsertAt = UINT64_MAX;
    uint64_t syncPollAt = UINT64_MAX;
    uint64_t syncAttachAt = UINT64_MAX;
    struct Ethernet;
    std::unique_ptr<Ethernet> ethernet;
    uint64_t networkPollAt = UINT64_MAX;
    uint32_t networkIrqLevels = 0;
    std::array<uint64_t, 3> serialReceiveAt{};
    std::shared_ptr<frondSync::RapiAccess> rapiAccess;
    struct SerialSync;
    std::unique_ptr<SerialSync> sync;
    std::unique_ptr<frondRadio::GsmModem> radio;
    uint64_t voiceAt = 0;
    unsigned voiceOutputPhase = 0;
    SyncPort syncPort = SyncPort::off;
    std::array<HostByteLink, 3> serialLinks;
    struct InfraredPort;
    std::unique_ptr<InfraredPort> infrared;
    bool dmaGuestOpen = false;
    bool restoredSync = false;
    size_t dmaIncoming = 0;
    std::array<uint8_t, 0x1000> dmaPacket{};
    DeviceEmulatorNor nor;
    std::vector<Record> records;
    // WM5: the record and offset of the RAMFMD size (FindStorageVariable). storeMib is saved with the session.
    std::optional<std::pair<size_t, size_t>> recordStore;
    unsigned storeMib = defaultStorageMib;
    void patchRecordStore(unsigned mibs);
    struct Registers {
        std::array<uint8_t, 0x2000> transportBuffers{};
        std::array<uint32_t, 0x48> transportRegs{};
        std::array<uint32_t, 4> folder{};
        std::array<uint8_t, 6> leds{};
        uint32_t emulServMask = 0;
        uint32_t emulServPending = 0;
        uint64_t ledStarted = 0;
        std::array<uint8_t, 2> ledDurations{};
        uint32_t displayRotation = 0;
        uint8_t speakerphone = 0;
        uint8_t selectedAudioRoute = 0;
        uint8_t pcCardIndex = 0;
        std::array<uint8_t, 0x20> pcCardRegs{};

        template <class A> void state(A& a, bool powerState) {
            a.DoBuffer(transportBuffers.data(), transportBuffers.size())
                .DoBuffer32(transportRegs.data(), transportRegs.size())
                .DoBuffer32(folder.data(), folder.size()).DoBuffer(leds.data(), leds.size())
                .Do32(emulServMask).Do32(displayRotation).Do8(speakerphone).Do8(pcCardIndex)
                .DoBuffer(pcCardRegs.data(), pcCardRegs.size());
            if (powerState)
                a.Do32(emulServPending).Do64(ledStarted)
                    .DoBuffer(ledDurations.data(), ledDurations.size()).Do8(selectedAudioRoute);
            a.Require(displayRotation <= 3 && (speakerphone & (powerState ? ~7u : ~4u)) == 0 &&
                          selectedAudioRoute <= 7, "board registers");
        }
    };
    Registers registers;
    std::unique_ptr<S3c2442Machine> soc;
};

}  // namespace deviceEmulator

#endif
