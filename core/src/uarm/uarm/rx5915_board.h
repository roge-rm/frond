#ifndef FROND_RX5915_BOARD_H
#define FROND_RX5915_BOARD_H

// The HP iPAQ rx5915 around the S3C2442 machine: the mDOC H1 flash on nGCS0, the USB host and the loader's
// stand-in (rx5915_boot.h), the WM8978 codec, the SiRFstarIII GPS on UART0 and the Wi-Fi chip on SPI0. The flash belongs
// to the owner, which keeps it in the session; the chip's registers, the USB host, the panel, the codec, the GPS, the
// Wi-Fi, the next boot's type and the language go in the machine's saved state. Runs on the machine's thread.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../../common/BatteryPower.h"
#include "Bcm2045Usb.h"
#include "ds2762.h"
#include "i2cdev_WM8978.h"
#include "libertas_gspi.h"
#include "mdoc_h1.h"
#include "pxa270_OHCI.h"
#include "rx5915_boot.h"
#include "rx5915_doc_image.h"
#include "rx5915_panel.h"
#include "s3c2442_machine.h"
#include "sirf_gps.h"

class StateContainerWriter;

// The keys, by the pin each pulls low (high for the power key), and the scan code nk's interrupt handler works out from
// it (nk 0x80246550, 0x80246788). The pad has four direction lines and one on GPG14 that goes low with any press, on
// its own for the centre. The power key has no scan code.
struct Rx5915Key {
    const char* name;
    S3cGpio::Port port;
    uint8_t bit;
    uint8_t scan;
    bool activeHigh = false;
};
constexpr Rx5915Key rx5915Keys[] = {
    {"start", S3cGpio::g, 13, 0x11}, {"ok", S3cGpio::g, 12, 0x10},    {"launch", S3cGpio::g, 1, 1},
    {"gps", S3cGpio::g, 3, 2},       {"media", S3cGpio::g, 2, 3},     {"rotate", S3cGpio::f, 5, 4},
    {"record", S3cGpio::g, 4, 5},    {"power", S3cGpio::f, 4, 0, true}, {"up", S3cGpio::c, 6, 6},
    {"right", S3cGpio::c, 7, 7},     {"down", S3cGpio::b, 4, 8},      {"left", S3cGpio::h, 9, 9},
    {"action", S3cGpio::g, 14, 0xa},
};
const Rx5915Key* rx5915Key(const char* name);

// The card slot's switches (sdhc_sc2440.dll, 0x1431680 and 0x143165c): card detect is low with a card in, and write
// protect is high for a protected card. Both are high with the slot empty.
constexpr S3cGpio::Port rx5915CardDetectPort = S3cGpio::g, rx5915WriteProtectPort = S3cGpio::h;
constexpr unsigned rx5915CardDetectBit = 5, rx5915WriteProtectBit = 8;

// The panel, as the LCD controller scans it, to the touch screen's ADC readings: touch.dll (0x1441630, 0x1441570)
// takes the column from ADCDAT1 and the row from ADCDAT0, both falling, over these ranges.
constexpr unsigned rx5915PanelWidth = 320, rx5915PanelHeight = 240;
constexpr uint16_t rx5915TouchColumn(unsigned x) { return uint16_t(0x3f7 - 0x69 - (2 * x + 1) * 805 / (2 * rx5915PanelWidth)); }
constexpr uint16_t rx5915TouchRow(unsigned y) {
    return uint16_t(0x41a - 0x46 - (2 * (rx5915PanelHeight - 1 - y) + 1) * 910 / (2 * rx5915PanelHeight));
}

class Rx5915Board final : private S3c2410BoardBus {
   public:
    static S3c2442Options options();
    // An ID for a new machine, from the host's random numbers. The flash image keeps it.
    static Rx5915Doc::UniqueId newUniqueId();

    // Takes over the machine's nGCS0, reset loader and saved sections. Both must outlive the board.
    Rx5915Board(S3c2442Machine& machine, NAND* nand, Rx5915Loader loader);
    ~Rx5915Board() override;
    Rx5915Board(const Rx5915Board&) = delete;
    Rx5915Board& operator=(const Rx5915Board&) = delete;

    // Power on. False, with why, when the flash or the kernel can't be used.
    bool start(Rx5915Boot boot, std::string& why);
    // The reset button: SDRAM is kept and nothing is formatted.
    void reset();
    // A clean boot with SDRAM cleared, in which trueffs.dll formats the root store.
    void hardReset();

    // loadState checks the board's part before it changes anything. The flash must be the one saved with it.
    bool saveState(std::vector<uint8_t>& out, std::string& why) { return machine.saveState(out, why); }
    bool loadState(const uint8_t* data, size_t size, std::string& why);

    // How the OS shows its screen on the 320x240 panel, as SoC::GuestOrientation numbers it: read from the display
    // driver's own record, 0 while there is none. Changes nothing in the guest.
    unsigned orientation();

    // The loader's language, a Windows LCID, 0 when it isn't known.
    uint16_t language() const { return loader.language; }

    // The Language setting. The machine takes it at its next hard reset, as the root store holds the other language's
    // settings until then. False, with why and nothing changed, for English from a ROM the change doesn't know.
    bool english() const { return loader.english; }
    bool setEnglish(bool on, std::string& why);

    // The 16 bytes in the flash's one-time page.
    bool uniqueId(Rx5915Doc::UniqueId& id) const;

    // A key's own pin, high for up. The pad's press line follows its keys, and lets go for a moment when a second
    // direction joins or leaves, so the OAL reads the new one.
    void setKeyPin(S3cGpio::Port port, uint8_t bit, bool up);
    // External power is the battery setting's charger or the USB cable, which takes the charger's place.
    void setUsbCable(bool in);
    void setBattery(const BatteryPower& value);
    // The backlight, 0 off to 255 full.
    unsigned backlightLight() const;
    // The charge LED as SoC::Attention's colour bits (1 green, 2 red).
    uint8_t ledColour() const;
    // The lights of the radios: Wi-Fi's and the one nk blinks while only Bluetooth is on.
    bool radioLight() const;
    // The pen at a panel pixel, or up.
    void setPen(bool down, unsigned x, unsigned y);
    // Every key and the pen up, as after a start or a load.
    void releaseInput();

    // Where the GPS receiver is, as SirfGps takes it: a position of the user's, one the host gives, or none. False, with
    // nothing changed, for one that isn't a position.
    bool setGpsPosition(const std::string& text);
    bool useHostGps();
    bool setGpsHostFix(const std::string& text);
    void disableGps();
    // "off", "manual" or "host".
    const char* gpsSource() const;
    const SirfGps& gpsReceiver() const { return gps; }
    // Real time that went by with the machine closed.
    void forwardClock(uint64_t seconds) { gps.forward(seconds); }

    // Wi-Fi: whether Frond's network is on the air, and the network's frames. The guest's go to the machine's
    // wifiEthernetOut.
    void setWifiNetwork(bool on);
    void dropWifiLink() {
        wifi.dropLink();
        wifiLine();
    }
    void attachWifiSecurity(libertas::Security& ap) {
        security = &ap;
        wifi.attachSecurity(ap);
    }
    void wifiEthernetIn(const uint8_t* frame, size_t size);
    const LibertasGspi& wifiChip() const { return wifi; }

    // Bluetooth: the host's controller, empty for none, and how it stands. bluetoothReplaced drops the link after a load
    // or a reset, and a paused chip answers nothing.
    bool setBluetooth(const std::string& path, std::string& error) { return bluetooth.SetBackend(path, error); }
    std::string bluetoothState() const { return bluetooth.State(); }
    void bluetoothReplaced() { bluetooth.StateReplaced(); }
    void pauseBluetooth(bool on) { bluetooth.SetPaused(on); }

    // Lines about accesses the board or the chip doesn't model, stderr unless set.
    std::function<void(const std::string&)> log;
    // Each access to the chip's window: offset, size, write, the value. For traces.
    std::function<void(uint32_t, unsigned, bool, uint32_t)> docTrace;
    uint64_t docAccesses() const { return accesses; }
    const Wm8978& sound() const { return codec; }
    // The S3C2442's USB host, wired to the Bluetooth chip only.
    const Pxa270Ohci& usbHost() const { return usb; }

   private:
    bool flashAccess(uint32_t address, unsigned size, bool write, void* data) override;
    uint8_t* flashReadPage(uint32_t) override { return nullptr; }
    bool flashCacheable() const override { return false; }
    // All but what depends on the chip's busy times. It has no interrupt line. FROND_FLASH_LEAN=0 turns it off, and so does a trace, for its pcs.
    bool flashLean(uint32_t address, unsigned size, bool write) const override;
    bool flashTimed(uint32_t address, unsigned size, bool write) const;
    const char* flashRefusal() const override { return "access outside the mDOC's window or of a size it doesn't take"; }
    const char* ioRefusal() const override { return "rx5915 board access"; }
    S3cAccess ioAccess(uint32_t address, unsigned size, bool write, uint32_t& value) override;
    void boardTick(uint64_t now) override;
    void usbClock();
    // The machine's next board event: the USB host's, the pad's, the power sense's, the GPS's, the Wi-Fi's or the Bluetooth chip's.
    void scheduleTick() {
        machine.boardNextNs = std::min({machine.asleep() ? UINT64_MAX : usb.Wake(), padPressAt, powerAt, gps.wake(), wifi.wake(), bluetoothWake()});
    }
    void boot();
    // The GPS's power and reset lines from the port registers.
    void gpsPins(uint32_t acon, uint32_t adat, uint32_t jcon, uint32_t jdat);
    void gpsPins();
    // The Wi-Fi chip's power, reset and select lines from port H, and its interrupt line on GPF3.
    void wifiPins(uint32_t hcon, uint32_t hdat);
    void wifiLine();
    // The Bluetooth chip's power from port J, whether it's on the USB, and when that changes next while it starts.
    void bluetoothBus(uint64_t now);
    uint64_t bluetoothWake() const;
    void bluetoothPins(uint32_t jcon, uint32_t jdat);
    void bluetoothPins();
    // The time the satellites give, in seconds from 1970.
    int64_t gpsTime() const;
    // The power sense pin as the battery setting and the cable have it, unless a cable change is under way.
    void applyPower();
    // The loader's way out of sleep: false when its saved words don't check out.
    bool resume();
    // Whether the OS disk in flash is the English one, and making it match the setting.
    bool diskEnglish() const;
    bool applyLanguage(std::string& why);
    void say(const std::string& line) const;

    S3c2442Machine& machine;
    NAND* nand;
    MdocH1 doc;
    Pxa270Ohci usb;
    Rx5915Panel panel;
    Ds2762 gauge;
    Wm8978 codec;
    SirfGps gps;
    S3cSpi spi;
    LibertasGspi wifi;
    libertas::Security* security{};
    bool wifiLineWas{true};
    Bcm2045Usb bluetooth;
    // When the Bluetooth chip got its power, UINT64_MAX once it has started.
    uint64_t bluetoothStart{UINT64_MAX};
    BatteryPower battery;
    Rx5915Loader loader;
    // What the loader passes at the next reset or power on.
    Rx5915Boot nextBoot{Rx5915Boot::powerOn};
    std::string bootError;
    uint64_t accesses{0};
    // Halfwords moved on the flash's bus whose time isn't counted yet.
    uint32_t flashHalfwords{0};
    // Where the display driver's object is, in SDRAM words (0 not found), and when it's looked for again.
    size_t displayObject{0};
    uint64_t displaySearchAt{0};
    // The pad's keys held, as bits of rx5915Keys, when its press line goes low again and when a key last changed.
    uint32_t padHeld{0};
    uint64_t padPressAt{UINT64_MAX}, padChangedAt{0};
    // When external power is back after the cable went in or out.
    uint64_t powerAt{UINT64_MAX};
};

#endif
