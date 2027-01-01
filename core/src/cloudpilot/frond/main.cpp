#include "net/WifiLab.h"
#include "EmBattery.h"
#include "HardwareControls.h"
#include "../emulator/hardware/handera/EmTRGModem.h"
#include "HostNotifications.h"
#include "sync/PimRecord.h"
#include "web/CurlFetcher.h"
#include "web/WebService.h"
#include "BackgroundJob.h"
#include "PortablePublication.h"
#include "EmBankRegs.h"
#include "EmRegsSZLP168.h"
#include "EmSZMmc.h"
#include "UsbDanaPort.h"
#include "EmRegsVZHandEra330.h"
#include "EmRegsUsbD12.h"
#include "EmRegsEZVisor.h"
#include "EmRegs328PalmVII.h"
#include "EmRegsEZPalmVII.h"
#include "EmRegsEZPalmVIIx.h"
#include "EmRegsVZPalmI705.h"
#include "EmRegsVZVisor.h"
#include "EmRegsTreoUsb.h"
#include "EmRegsVZTreo.h"
#include "EmRegsVZAtlantiC.h"
#include "EmRegsAcerDSP.h"
#include "EmRegsMediaQ11xx.h"
#include "EmRegsFMSound.h"
#include "EmRegsSonyDSP.h"
#include "EmRegsSZClie.h"
#include "EmRegsSZRedwood.h"
#include "EmRegsLCDCtrlT2.h"
#include "EmRegsVZPegModena.h"
#include "EmRegsVZPegN700C.h"
#include "EmRegsVZPegVenice.h"
#include "EmSonyVzClie.h"
#include "UsbPrinterRuntime.h"
#include "UsbWifiRuntime.h"
#include "dana_wireless5.h"
#include "UsbHostBridge.h"
#ifndef _WIN32
#include <sys/syscall.h>
#endif
// frond-68k: the runner for DragonBall (68k) devices, built on Cloudpilot's core. It checks a ROM,
// runs a ROM or saved session in a window with the LCD, silkscreen and button bar, or headless for
// a set number of guest seconds, and takes console commands on stdin, or the desktop's commands on
// its control socket.

#include <SDL.h>
#include "SdlInput.h"
#include <SDL_image.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <dlfcn.h>
#endif

#include <atomic>
#include <chrono>
#include <charconv>
#include <csignal>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <array>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "../../uarm/native/DeviceControls.h"
#include "../../uarm/native/HostCamera.h"
#include "../../uarm/native/SdlMicrophone.h"
#include "radio/CallVoice.h"
#include "../../uarm/native/ShortcutKeys.h"
#include "DanaX11Keys.h"
#include "PortableKeyboardKeys.h"
#include "../../uarm/native/WindowId.h"
#include "../../uarm/native/WindowLayout.h"
#include "../../uarm/native/DanaView.h"
#include "ButtonEvent.h"
#include "PeripheralGuards.h"
#include "Chars.h"
#include "SysEvent.h"
#include "DbBackup.h"
#include "DbExporter.h"
#include "DbInstaller.h"
#include "DesktopMatches.h"
#include "radio/PalmNetCml.h"
#include "EmBankROM.h"
#include "EmBusTiming.h"
#include "DebugSupport.h"
#include "Debugger.h"
#include "EmCommon.h"
#include "Platform.h"
#include "EmCPU68K.h"
#include "EmDevice.h"
#include "EmHAL.h"
#include "EmMemory.h"
#include "EmPalmOS.h"
#include "EmPatchMgr.h"
#include "EmROMReader.h"
#include "EmSession.h"
#include "ROMStubs.h"
#include "EmSubroutine.h"
#include "Marshal.h"
#include "device/ApplicationCommands.h"
#include "device/ReplacementGuard.h"
#include "ExternalStorage.h"
#include "RuntimeCards.h"
#include "Peripherals.h"
#include "EmRegsSpringboard.h"
#include "EmSPISlaveSD.h"
#include "savestate/SavestateLoader.h"
#include "EmSystemState.h"
#include "Feature.h"
#include "PalmClipboard.h"
#include "GdbStub.h"
#include "HostLink.h"
#include "../../common/build_flags.h"
#include "../../common/sync/SyncManager.h"
#include "HostTransport.h"
#include "IrPhoneTransport.h"
#include "ModemTransport.h"
#include "Lcd.h"
#include "Miscellaneous.h"
#include "zip.h"
#include "PenEvent.h"
#include "Sound.h"
#include "RawFingers.h"
#include "Touch.h"
#include "Controllers68k.h"
#include "device_profile5.h"
#include "speed_setting5.h"
#include "session/session_file5.h"

using namespace std;

#ifdef __ANDROID__
void frondGuestAttentionChanged(int ledColour, bool vibrate, bool lamp);
void frondTreoLidChanged(bool open);
#endif

namespace {

#if defined(__linux__) && !defined(__ANDROID__)
// Xlib's XErrorEvent; X11/Xlib.h can't be included beside the Palm headers.
struct XError {
    int type;
    void* display;
    unsigned long resource;
    unsigned long serial;
    unsigned char code, request, minor;
};
using XErrorHandler = int (*)(void*, XError*);
XErrorHandler previousXErrorHandler = nullptr;

// A window that's already gone, like one the desktop held while it embedded the Palm, gives
// BadWindow (3) or BadDrawable (9). Xlib's default handler ends the process for them, so they're
// logged and ignored.
int IgnoreGoneWindow(void* display, XError* error) {
    if (error->code == 3 || error->code == 9) {
        // The first few only, since drawing to a gone window repeats every frame.
        static int logged = 0;
        if (logged++ < 8)
            cerr << "x11: ignored " << (error->code == 3 ? "BadWindow" : "BadDrawable") << " for 0x" << hex
                 << error->resource << dec << " (request " << int(error->request) << ")" << endl;
        return 0;
    }
    return previousXErrorHandler ? previousXErrorHandler(display, error) : 0;
}

// Call after SDL's video starts, so this sits in front of SDL's own handler.
void IgnoreGoneXWindows() {
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver || strcmp(driver, "x11") != 0) return;
    // SDL loaded libX11 itself; this only finds it.
    void* x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_NOLOAD);
    if (!x11) return;
    if (auto set = reinterpret_cast<XErrorHandler (*)(XErrorHandler)>(dlsym(x11, "XSetErrorHandler")))
        previousXErrorHandler = set(IgnoreGoneWindow);
    dlclose(x11);
}
#else
void IgnoreGoneXWindows() {}
#endif

// Frond's session metadata for 68k machines. The savestate blob follows Cloudpilot's pin, so a
// session from another pin is refused rather than half loaded.
constexpr const char* kSessionFormat = "frond-68k 1";
constexpr const char* kCloudpilotPin = "cloudpilot 064d5d5";
// Uncapped runs the CPU this many times faster than the real clock, with timers on real time. Faster runs it
// its multiplier times faster the same way, up to kMaxFasterFactor; 8x would be the same as Uncapped.
constexpr double kUncappedFactor = 8;
constexpr double kMaxFasterFactor = 4;

using Speed = SpeedSetting5;

// The 68k's speed settings: SpeedSetting5's without 8x, which is Uncapped's speed here.
constexpr const char* kSpeedChoices68k = "original|1.5x|2x|3x|4x|uncapped";
constexpr const char* kSpeed8x68k = "8x is Uncapped's speed on the 68k; use uncapped";
bool ParseSpeed68k(const string& text, Speed& out) {
    Speed parsed;
    if (!Speed::Parse(text, parsed)) return false;
    if (parsed.kind == Speed::Kind::faster && parsed.Multiplier() > kMaxFasterFactor) return false;
    out = parsed;
    return true;
}
bool IsSpeed8x(const string& text) {
    Speed parsed;
    return Speed::Parse(text, parsed) && parsed.kind == Speed::Kind::faster && parsed.Multiplier() > kMaxFasterFactor;
}

struct Options {
    string image;
    optional<string> danaView;
    string refused;  // an ARM-only option given, refused with its own message
    string device;
    bool checkOnly{false};
    double runFor{0};
    optional<string> framebufferOutput;
    optional<string> inputReplay;
    Speed speed{};
    optional<int> contrast;
    float windowScale{2};
    bool sound{true};
    bool disableRumble{false};
    bool clipboard{false};
    optional<string> controllerMap;  // --controller-map, as ControllerMap.h encodes it
    optional<string> audioOutput;
    bool toneLog{false};
    bool irRemoteTrace{false};
    optional<string> pa1TracePath;
    string serial{"off"};
    string irda{"off"};
    // The USB cradle's host side (T415): where pilot-link reaches the HotSync port.
    string usb{"off"};
    // The modem's HotSync link: where a call to the HotSync number goes.
    string modemSync{"off"};
    // The sync manager: its folder, a profile over the handheld's assigned one, this machine's key
    // and the user name a new handheld gets.
    bool syncNetwork{false};
    string syncFolder, syncProfile, syncMachine, syncUser;
    string sdAttach[2];
    string msAttach, springboardAttach, springboardLocation, workFolder;
    bool cardSwap{false};
    bool testCfModem{false};
    uint16_t gdbPort{0};
    bool smooth{false};
    optional<string> desktopSocket;
    // Where the session is saved when the desktop's socket goes without a quit.
    optional<string> saveOnDisconnect;
    // A fitted window (Android, or --window-fit) places the device by WindowLayout in the background colour.
    WindowFit fit{WindowFit::none};
    float fixedScale{1.f};
    // --window-hidden: the desktop embeds the window and maps it, or asks for window-show.
    bool windowHidden{false};
    uint32_t windowBackground{0};
    int audioPeriod{512};
    // Where a jog side panel goes (T415): hidden, left of the LCD, or beside the silkscreen and buttons.
    optional<JogPlacement> jog;
    bool hideButtons{false};  // start without the button bar art
    // The Treo Blazer's web pages (SPIN): on, local sites blocked, the cookie jar's file.
    frondWeb::WebPagesSettings webPages;
};

void usage() {
    cerr << "usage: frond-68k [--rom] FILE [--device NAME] [--check-rom] [--run-for SECONDS]\n"
            "                 [--framebuffer-output PNG] [--input-replay FILE] [--speed original|1.5x|2x|3x|4x|uncapped]\n"
            "                 [--contrast 0-100] [--window-scale 1-8] [--hide-buttons] [--no-sound] [--no-rumble] [--clipboard] [--audio-output WAV]\n"
            "                 [--controller-map KEY:BUTTON,...|none]\n"
            "                 [--pa1-trace NEW_CSV] [--trace-ir-remote]\n"
            "                 [--tone-log] [--serial off|pty|tcp:PORT|unix:PATH|sync|modem|ppp] [--usb off|pty|tcp:PORT|unix:PATH|sync]\n"
            "                 [--irda off|pty|tcp:PORT|unix:PATH|phone|printer|sync] [--modem-sync off|pty|tcp:PORT|unix:PATH|sync]\n"
            "                 [--sync-folder DIR] [--sync-profile NAME] [--sync-machine KEY] [--sync-user NAME] [--sync-network]\n"
            "                 [--test-cf-modem] [--gdb PORT] [--smooth-lcd] [--desktop-socket PATH] [--save-on-disconnect FILE]\n"
            "                 [--springboard-attach FILE] [--springboard-location LAT,LON|host]\n"
            "                 [--dana-view \"keyboard=auto zoom=2 pointer=touch\"]\n"
            "                 [--window-fit fit|whole|fill|fixed:SCALE] [--window-hidden] [--window-background RRGGBB] [--audio-period FRAMES]\n"
            "                 [--battery \"max|level N|host N [charging|battery]\"] (default max charging)\n"
            "                 [--no-web-pages] [--web-block-local] [--web-cookies FILE]\n"
            "FILE is a ROM or a saved session. --run-for runs headless for that many guest seconds.\n"
            "The desktop's ARM-only options are taken and ignored."
         << endl;
}

bool readFile(const string& path, vector<uint8_t>& data, size_t limit = 600u << 20) {
    ifstream in(path, ios::binary | ios::ate);
    if (!in) return false;
    const auto end = in.tellg();
    if (end <= 0 || size_t(end) > limit) return false;
    data.resize(size_t(end));
    in.seekg(0);
    return bool(in.read(reinterpret_cast<char*>(data.data()), data.size()));
}

// Writes through a flushed temporary file, so a failed write never leaves half a file.
bool writeFile(const string& path, const void* data, size_t size) {
    // A temporary of its own beside the file, named so the desktop clears one a crash left.
    string temporary = path + ".tmp-XXXXXX";
    const int file = mkstemp(temporary.data());
    if (file < 0) return false;
    fchmod(file, 0644);
    const auto* bytes = static_cast<const char*>(data);
    bool ok = true;
    while (ok && size) {
        const auto n = write(file, bytes, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false;
        else { bytes += n; size -= size_t(n); }
    }
    if (ok && fsync(file) < 0) ok = false;
    if (close(file) < 0) ok = false;
    if (!ok || rename(temporary.c_str(), path.c_str()) != 0) {
        remove(temporary.c_str());
        return false;
    }
    return true;
}

// A card header ID as text; headers before version 5 have none.
string fourCc(uint32_t value) {
    if (!value) return "none";
    string text;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const char c = char(value >> shift);
        text += c >= 0x20 && c < 0x7f ? c : '?';
    }
    return text;
}

// The Cloudpilot device ID for a 68k profile.
const char* cloudpilotDevice(const DeviceProfile5& profile) { return deviceProfileCloudpilotId5(profile.deviceType); }

// --any-firmware: with --device, a ROM that fails the identity checks is taken as that device's.
static bool gAnyFirmware = false;

// A ROM the machine can run: the frontends' header check, then Cloudpilot's full check. Returns
// an error, or "" with profile set. deviceName, if given, must name a 68k profile.
string checkRom(const uint8_t* rom, size_t size, const string& deviceName, const DeviceProfile5*& profile,
                ostream* details, bool anyFirmware) {
    const auto header = deviceProfileInspect68kRom5(size, [&](uint64_t at, uint8_t* out, size_t count) {
        if (at > size || count > size - at) return false;
        memcpy(out, rom + at, count);
        return true;
    });
    if (!header.hasHeader && !header.upstream.model.empty())
        return string(header.upstream.model) + ": unsupported 68k ROM (word-swapped dump)";
    if (!header.hasHeader) return "not a 68k Palm ROM";
    // --any-firmware with --device takes the named profile for a ROM the identity checks don't know.
    const bool any = anyFirmware && !deviceName.empty();
    if (header.visorPlatinumRom && !any)
        return "Visor 3.52 is a Visor Platinum ROM. Use the Visor Deluxe 3.1H ROM.";
    if (!header.upstream.model.empty() && !header.profile && !any)
        return string(header.upstream.model) + ": unsupported 68k ROM";
    if (!header.profile && !any)
        return "unsupported 68k ROM (card header version " + to_string(header.headerVersion) + ")";
    if (header.profile) {
        profile = header.profile;
        if (!deviceProfileRuns68k5(profile->deviceType) && !any)
            return string(profile->name) + ": 68k board is not qualified";
    }
    if (!deviceName.empty()) {
        profile = deviceProfileNamed5(deviceName.c_str());
        if (!profile || !deviceProfileRuns68k5(profile->deviceType)) return "unknown 68k device " + deviceName;
        if (!any && !deviceProfileTakes68kRom5(*profile, header))
            return string(profile->name) + ": this is a " + header.profile->displayName + " ROM";
    }
    if (profile->capabilities.builtInWifi && !danaSerialToken5(rom, size))
        return string(profile->name) + ": this ROM has no serial number token";
    EmROMReader reader(const_cast<uint8_t*>(rom), size);
    if (!reader.Read()) return "unreadable ROM";
    EmDevice device(cloudpilotDevice(*profile));
    if (!device.Supported() || (!any && !device.SupportsROM(reader)))
        return string(profile->name) + ": this ROM doesn't run on a " + profile->displayName;
    if (details)
        *details << "device " << profile->name << endl
                 << "card version " << reader.GetCardVersion() << endl
                 << "company " << fourCc(reader.GetCompanyID()) << " hal " << fourCc(reader.GetHalID()) << endl
                 << "rom bytes " << size << endl;
    return "";
}

// Starts the core on a copy of the ROM; the core owns the copy. A Dana Wireless gets its serial
// number in the copy (checkRom made sure the token is there).
bool startCore(const DeviceProfile5& profile, const uint8_t* rom, size_t size) {
    auto* copy = new uint8[size];
    memcpy(copy, rom, size);
    if (profile.capabilities.builtInWifi && !danaWirelessSerial5(copy, size)) {
        delete[] copy;
        return false;
    }
    EmRegsSonyDSP::EnableAudio(deviceTypeIsClieSz5(profile.deviceType) ||
                              profile.deviceType == deviceTypeClieN710C || profile.deviceType == deviceTypeClieN770C);
    const size_t ramBytes = deviceTypeIsPilot5(profile.deviceType) ? profile.minRam : 0;
    return gSession->Initialize(new EmDevice(cloudpilotDevice(profile), ramBytes), copy, size);
}

// A session's metadata lines; contrast is optional. "clock 1" marks a counter in whole 68000
// clocks; sessions without it counted in units of two clocks and are converted on load.
// "modem-call" and "phone-call" are only there when the session was saved with the modem or
// the infrared phone in a call, so a load can tell the guest the line has gone.
// "wifi-mac" is the Dana Wi-Fi adapter's MAC, kept once made; "wifi-adapter" (hex) its settings
// and link, only when it was plugged in, with "wifi-bus" its bus state (address, configuration, IN
// halt, OUT halt, OUT toggle, then what was in flight in hex if anything was). "usb-printer" is the USB printer's bus state (address,
// configuration, halt, bulk toggle), only when it was plugged in. "module-mac", "module-adapter" and
// "module-bus" are the same for the Dana Wireless's built-in Wi-Fi module, the last two only while
// its radio is on.
struct SessionMetadata {
    int contrast{Lcd68k::kDefaultContrast};
    bool wholeClocks{false};
    string modemCall, phoneCall;
    optional<UsbPrism2Adapter::Mac> wifiMac;
    vector<uint8_t> wifiAdapter;
    optional<UsbPrism2Adapter::Bus> wifiBus;
    optional<UsbRawPrinter::Bus> printerBus;
    optional<UsbPrism2Adapter::Mac> moduleMac;
    vector<uint8_t> moduleAdapter;
    optional<UsbPrism2Adapter::Bus> moduleBus;
    bool anyRom{false};  // made with --any-firmware: the ROM's identity wasn't checked
};

string metadataText(const SessionMetadata& metadata) {
    string text = string(kSessionFormat) + "\n" + kCloudpilotPin + "\ncontrast " + to_string(metadata.contrast) +
                  "\nclock 1\n";
    if (!metadata.modemCall.empty()) text += "modem-call " + metadata.modemCall + "\n";
    if (!metadata.phoneCall.empty()) text += "phone-call " + metadata.phoneCall + "\n";
    if (metadata.wifiMac) text += "wifi-mac " + UsbWifiRuntime::macText(*metadata.wifiMac) + "\n";
    if (!metadata.wifiAdapter.empty()) text += "wifi-adapter " + UsbWifiRuntime::hexText(metadata.wifiAdapter) + "\n";
    if (metadata.wifiBus) text += "wifi-bus " + UsbWifiRuntime::busText(*metadata.wifiBus) + "\n";
    if (metadata.moduleMac) text += "module-mac " + UsbWifiRuntime::macText(*metadata.moduleMac) + "\n";
    if (!metadata.moduleAdapter.empty()) text += "module-adapter " + UsbWifiRuntime::hexText(metadata.moduleAdapter) + "\n";
    if (metadata.moduleBus) text += "module-bus " + UsbWifiRuntime::busText(*metadata.moduleBus) + "\n";
    if (metadata.anyRom) text += "any-firmware\n";
    if (metadata.printerBus) {
        const auto& b = *metadata.printerBus;
        text += "usb-printer " + to_string(b.address) + " " + to_string(b.configuration) + " " + to_string(int(b.halted)) +
                " " + to_string(int(b.bulkToggle)) + "\n";
    }
    return text;
}

string parseMetadata(const void* data, size_t size, SessionMetadata& metadata) {
    // The Wi-Fi adapter's in-flight bytes can take the metadata past 4 KiB.
    if (!data || !size || size > 16384) return "session has no frond-68k metadata";
    istringstream lines(string(static_cast<const char*>(data), size));
    string line;
    if (!getline(lines, line) || line != kSessionFormat) return "session is from another frond-68k format";
    if (!getline(lines, line) || line != kCloudpilotPin) return "session is from another 68k core version";
    while (getline(lines, line)) {
        if (line.rfind("contrast ", 0) == 0) {
            char* end = nullptr;
            const long value = strtol(line.c_str() + 9, &end, 10);
            if (*end || value < 0 || value > 100) return "invalid session contrast";
            metadata.contrast = int(value);
        } else if (line == "clock 1") {
            metadata.wholeClocks = true;
        } else if (line.rfind("modem-call ", 0) == 0 && line.size() > 11) {
            metadata.modemCall = line.substr(11);
        } else if (line.rfind("phone-call ", 0) == 0 && line.size() > 11) {
            metadata.phoneCall = line.substr(11);
        } else if (line.rfind("wifi-mac ", 0) == 0) {
            UsbPrism2Adapter::Mac mac;
            if (!UsbWifiRuntime::parseMac(line.substr(9), mac)) return "invalid session Wi-Fi MAC";
            metadata.wifiMac = mac;
        } else if (line.rfind("wifi-adapter ", 0) == 0) {
            vector<uint8_t> bytes;
            UsbPrism2Adapter check;
            if (!UsbWifiRuntime::parseHex(line.substr(13), bytes) || !check.load(bytes.data(), bytes.size()))
                return "invalid session Wi-Fi adapter state";
            metadata.wifiAdapter = std::move(bytes);
        } else if (line.rfind("wifi-bus ", 0) == 0) {
            UsbPrism2Adapter::Bus bus;
            if (!UsbWifiRuntime::parseBus(line.substr(9), bus)) return "invalid session Wi-Fi adapter state";
            metadata.wifiBus = std::move(bus);
        } else if (line.rfind("module-mac ", 0) == 0) {
            UsbPrism2Adapter::Mac mac;
            if (!UsbWifiRuntime::parseMac(line.substr(11), mac)) return "invalid session Wi-Fi module MAC";
            metadata.moduleMac = mac;
        } else if (line.rfind("module-adapter ", 0) == 0) {
            vector<uint8_t> bytes;
            UsbPrism2Adapter check;
            if (!UsbWifiRuntime::parseHex(line.substr(15), bytes) || !check.load(bytes.data(), bytes.size()))
                return "invalid session Wi-Fi module state";
            metadata.moduleAdapter = std::move(bytes);
        } else if (line.rfind("module-bus ", 0) == 0) {
            UsbPrism2Adapter::Bus bus;
            if (!UsbWifiRuntime::parseBus(line.substr(11), bus)) return "invalid session Wi-Fi module state";
            metadata.moduleBus = std::move(bus);
        } else if (line.rfind("usb-printer ", 0) == 0) {
            istringstream fields(line.substr(12));
            unsigned address, configuration, halted, toggle; string extra;
            UsbRawPrinter::Bus bus;
            if (!(fields >> address >> configuration >> halted >> toggle) || (fields >> extra) || halted > 1 || toggle > 1)
                return "invalid session USB printer state";
            bus = {address, configuration, bool(halted), bool(toggle)};
            UsbRawPrinter check{0};
            if (!check.setBus(bus)) return "invalid session USB printer state";
            metadata.printerBus = bus;
        } else if (line == "any-firmware") {
            metadata.anyRom = true;
        } else if (!line.empty()) {
            return "unknown session metadata";
        }
    }
    return "";
}

// Native linked sessions are deliberately refused by portable SessionFile5 readers.
RuntimeCards runtimeCards;
bool cfTestMode{};
constexpr char linkedMagic[] = "FRONDLINKSD1\n";
constexpr char portableMagic[] = "FRONDPORTSD1\n";
bool isPortable(const vector<uint8_t>& data) {
    return data.size()>=sizeof(portableMagic)-1 && !memcmp(data.data(),portableMagic,sizeof(portableMagic)-1);
}
bool isLinked(const vector<uint8_t>& data) {
    return data.size() >= sizeof(linkedMagic)-1 && !memcmp(data.data(),linkedMagic,sizeof(linkedMagic)-1);
}
uint32_t linkedHash(const uint8_t* p,size_t size) {
    uint32_t hash=2166136261u;
    while(size--) hash=(hash ^ *p++)*16777619u;
    return hash;
}

// The machine as of one instant, copied out of the live session so another thread can encode
// it while the guest goes on.
struct SessionSnapshot {
    string deviceName;
    int32_t displayMode{};
    uint32_t ramSize{};
    vector<uint8_t> rom, memory, savestate;
    string metadata, manifest;
    bool linked{};
};

// Emulation thread.
bool snapshotSession(const DeviceProfile5& profile, const SessionMetadata& metadata, SessionSnapshot& out) {
    if (cfTestMode) {
        cerr << "Session saves are unavailable during a CF modem test." << endl;
        return false;
    }
    if(!runtimeCards.CanSave()) {
        cerr << "session save refused: unmanaged or failed external media" << endl;
        return false;
    }
    // The receive FIFO changes the length of the optional chunk.
    if (frondCF::Modem::Active()) gSession->GetSavestate().Reset();
    if (!gSession->Save()) return false;
    auto& savestate = gSession->GetSavestate();
    const auto rom = gSession->GetRomImage();
    auto copy = [](const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        return n && b ? vector<uint8_t>(b, b + n) : vector<uint8_t>{};
    };
    out.deviceName = profile.name;
    out.displayMode = int32_t(profile.defaultDisplay);
    out.ramSize = profile.minRam;
    out.rom = copy(rom.second, rom.first);
    out.memory = copy(gSession->GetMemoryPtr(), gSession->GetMemorySize());
    out.savestate = copy(savestate.GetBuffer(), savestate.GetSize());
    out.metadata = metadataText(metadata);
    out.linked = runtimeCards.HasCards();
    if (out.linked) out.manifest = runtimeCards.Manifest();
    return true;
}

// Any thread; reads only `snapshot`.
bool encodeSession(const SessionSnapshot& snapshot, vector<uint8_t>& out) {
    SessionFile5 session;
    session.SetDeviceName(snapshot.deviceName)
        .SetDisplayMode(snapshot.displayMode)
        .SetRamSize(snapshot.ramSize)
        .SetNor(snapshot.rom.size(), snapshot.rom.data())
        .SetMemory(snapshot.memory.size(), snapshot.memory.data())
        .SetSavestate(snapshot.savestate.size(), snapshot.savestate.data())
        .SetMetadata(snapshot.metadata.size(), snapshot.metadata.data());
    if (!session.Serialize()) return false;
    const auto* bytes = static_cast<const uint8_t*>(session.GetSerializedSession());
    out.assign(bytes, bytes + session.GetSerializedSessionSize());
    if(snapshot.linked) {
        const string& manifest=snapshot.manifest;
        if(manifest.size()>8192) return false;
        vector<uint8_t> linked(linkedMagic,linkedMagic+sizeof(linkedMagic)-1);
        auto put=[&](uint32_t x) { for(unsigned i=0;i<4;++i) linked.push_back(x>>(8*i)); };
        put(manifest.size());
        put(linkedHash(out.data(),out.size()));
        put(linkedHash(reinterpret_cast<const uint8_t*>(manifest.data()),manifest.size()));
        linked.insert(linked.end(),manifest.begin(),manifest.end());
        linked.insert(linked.end(),out.begin(),out.end());
        out.swap(linked);
    }
    return true;
}

// The current machine as a session file.
bool serializeSession(const DeviceProfile5& profile, const SessionMetadata& metadata, vector<uint8_t>& out) {
    SessionSnapshot snapshot;
    return snapshotSession(profile, metadata, snapshot) && encodeSession(snapshot, out);
}

// The machine folder a session file's moved cards are looked for in: the folder it is in.
string cardFolderOf(const string& sessionPath) {
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(sessionPath, ec);
    return ec ? string() : absolute.parent_path().lexically_normal().string();
}

// A session file checked as far as possible without touching the running machine.
struct CheckedSession {
    SessionFile5 file;
    string manifest;
    const DeviceProfile5* profile{nullptr};
    SessionMetadata metadata;
};

string checkSession(const vector<uint8_t>& data, const string& deviceName, CheckedSession& session, const string& folder="") {
    size_t offset=0;
    if(isLinked(data) || isPortable(data)) {
        offset=sizeof(linkedMagic)-1;
        if(data.size()-offset<12) return "truncated linked session";
        auto get=[&]() { uint32_t x=0; for(unsigned i=0;i<4;++i) x|=uint32_t(data[offset++])<<(8*i); return x; };
        const auto count=get(), machineHash=get(), manifestHash=get();
        if(count>8192 || count>data.size()-offset) return "invalid linked manifest length";
        if(linkedHash(data.data()+offset,count)!=manifestHash ||
           linkedHash(data.data()+offset+count,data.size()-offset-count)!=machineHash) return "damaged linked session";
        session.manifest.assign(reinterpret_cast<const char*>(data.data()+offset),count);
        offset+=count;
        if(isPortable(data) && folder.empty()) return "portable folder required; container conversion is unsupported";
    }
    if (!session.file.Deserialize(data.size()-offset, data.data()+offset)) return "invalid session image";
    const auto* named = deviceProfileNamed5(session.file.GetDeviceName().c_str());
    if (!named || !deviceProfileRuns68k5(named->deviceType)) return "session is not for a 68k device";
    if (!deviceName.empty() && deviceName != named->name)
        return "device " + deviceName + " doesn't match the session's " + named->name;
    if (session.file.GetNandSize() || session.file.GetSdSize() || session.file.GetMediaCount())
        return "session has storage a " + string(named->displayName) + " doesn't have";
    if (session.file.GetDisplayMode() != int32_t(named->defaultDisplay)) return "unsupported display mode";
    if (session.file.GetRamSize() != named->minRam) return "unsupported RAM size";
    if (!session.file.GetMemorySize() || !session.file.GetSavestateSize()) return "session has no machine state";
    if (!session.manifest.empty() && !RuntimeCards::LinkedDevice(*named)) return "this device has no card slot";
    if (isPortable(data)) {
        string linked;
        const auto error=RuntimeCards::ResolvePortable(named->deviceType,session.manifest,folder,linked);
        if(!error.empty()) return error;
        session.manifest=std::move(linked);
    }
    if (const auto error = parseMetadata(session.file.GetMetadata(), session.file.GetMetadataSize(), session.metadata);
        !error.empty())
        return error;
    if (const auto error = checkRom(static_cast<const uint8_t*>(session.file.GetNor()), session.file.GetNorSize(),
                                    named->name, session.profile, nullptr, gAnyFirmware || session.metadata.anyRom);
        !error.empty())
        return "session ROM: " + error;
    return "";
}

// A portable folder owns its media files, including ejected cards. Generic readers refuse its magic.
bool readSessionInput(const string& path,vector<uint8_t>& data,string& folder) {
    struct stat st{};
    if(lstat(path.c_str(),&st)) return false;
    if(S_ISDIR(st.st_mode)) {
        folder=std::filesystem::absolute(path).lexically_normal().string();
        return readFile(folder+"/machine.frond",data) && isPortable(data);
    }
    return readFile(path,data);
}
PortablePublication savePortable(const string& path,const DeviceProfile5& profile,const SessionMetadata& metadata) {
    vector<uint8_t> data;
    if(!runtimeCards.HasCards() || !serializeSession(profile,metadata,data) || !isLinked(data)) return PortablePublication::refused;
    const size_t h=sizeof(linkedMagic)-1;
    const uint32_t count=frondSdFile::get32(data.data()+h);
    vector<uint8_t> machine(data.begin()+h+12+count,data.end());
    std::string pattern=path+".stage-XXXXXX";
    vector<char> name(pattern.begin(),pattern.end()); name.push_back(0);
    if(!mkdtemp(name.data())) return PortablePublication::refused;
    const std::filesystem::path staging(name.data());
    auto result=PortablePublication::refused;
    // Only this private directory is removed on failure, never the requested destination.
    try {
        string manifest;
        if(runtimeCards.CopyPortable(staging,manifest)) {
            vector<uint8_t> out(portableMagic,portableMagic+sizeof(portableMagic)-1);
            auto put=[&](uint32_t x){for(unsigned i=0;i<4;++i) out.push_back(x>>(8*i));};
            put(manifest.size()); put(linkedHash(machine.data(),machine.size()));
            put(linkedHash(reinterpret_cast<const uint8_t*>(manifest.data()),manifest.size()));
            out.insert(out.end(),manifest.begin(),manifest.end()); out.insert(out.end(),machine.begin(),machine.end());
            if(writeFile((staging/"machine.frond").string(),out.data(),out.size()))
                result=PublishPortable(staging,path,frondSession::syncDir);
        }
    } catch(...) { /* Keep the publication result if output has already moved. */ }
    std::error_code ec; std::filesystem::remove_all(staging,ec);
    return result;
}

// Decode the real protocol chunks into temporary devices before touching live attachments.
struct CardStateCheck {
    const RuntimeCards::Pair& pair;
    unsigned slots;
    bool sd;
    bool pcCard;
    bool secondPcCard;
    bool nativeSd;
    void Load(SavestateLoader<ChunkType>& loader) {
        EmSPISlaveSD first(EmHAL::Slot::sdcard),second(EmHAL::Slot::sdcard2);
        if (sd && !nativeSd) {
            first.Load(loader);
            if (slots > 1 && !secondPcCard) second.Load(loader);
        }
        // A saved card left out under card swap: its saved key stands for an empty slot.
        auto dropped=[&](unsigned id,const std::string& key) {
            for(const auto& d:pair.dropped) if(d.first==id && d.second==key) return true;
            return false;
        };
        if ((sd && !nativeSd && pair.card[0] && (!first.IsBlockInRange(pair.card[0]->backing->Size()/512) || !first.IsProtocol(pair.card[0]->protocol))) ||
            (pair.card[1] && !secondPcCard && (!second.IsBlockInRange(pair.card[1]->backing->Size()/512) || !second.IsProtocol(pair.card[1]->protocol))))
            loader.NotifyError();
        // One SPI card per slot: 0x1d0 for the first, 0x201 for the Dana's second.
        if (nativeSd) {
            EmSZMmc mmc;
            mmc.Load(loader);
            if (loader.HasChunk(ChunkType::spiSlaveSD) || loader.HasChunk(ChunkType::spiSlaveSD2) ||
                pair.card[1] || pair.stick ||
                (pair.card[0] && (pair.card[0]->protocol == CardImage::Protocol::pcCard ||
                   !mmc.SavedCardMatches(pair.inserted[0] ? pair.card[0]->backing->Size() / 512 : 0,
                                         pair.card[0]->protocol == CardImage::Protocol::mmc))) ||
                (!pair.card[0] && pair.dropped.empty() && !mmc.SavedCardMatches(0)))
                loader.NotifyError();
        } else if (loader.HasChunk(ChunkType::regsSZMmc)) {
            loader.NotifyError();
        }
        if(!nativeSd && (sd ? (!loader.HasChunk(static_cast<ChunkType>(0x1d0)) || loader.HasChunk(static_cast<ChunkType>(0x201))!=(slots>1 && !secondPcCard) ||
                 (slots<2 && pair.card[1]) || pair.stick)
              : (loader.HasChunk(static_cast<ChunkType>(0x1d0)) || loader.HasChunk(static_cast<ChunkType>(0x201)) ||
                 (!pcCard && pair.card[0]) || pair.card[1])))
            loader.NotifyError();
        if (pcCard && (pair.stick || (pair.card[0] && pair.card[0]->protocol != CardImage::Protocol::pcCard)))
            loader.NotifyError();
        if (secondPcCard && pair.card[1] && pair.card[1]->protocol != CardImage::Protocol::pcCard)
            loader.NotifyError();
        auto* chunk=loader.GetChunk(ChunkType::externalStorage);
        if(!chunk) { loader.NotifyError(); return; }
        const auto version=chunk->Get32();
        if(version!=1 && version!=2) { loader.NotifyError(); return; }
        std::string keys[3];
        for(unsigned n=0;n<(version==1?2u:3u);++n) {
            char bytes[ExternalStorage::MAX_KEY_LENGTH+1]{};
            chunk->GetBuffer(bytes,sizeof(bytes));
            auto* end=static_cast<char*>(memchr(bytes,0,sizeof(bytes)));
            if(!end) { loader.NotifyError(); return; }
            keys[n].assign(bytes,end-bytes);
        }
        if(!chunk->IsAtEnd() || ((sd || pcCard) && !keys[1].empty())) loader.NotifyError();
        for(unsigned n=0;n<2;++n)
            if(keys[n?2:0] != (pair.card[n] && pair.inserted[n]?pair.card[n]->key:"") && !(!pair.card[n] && dropped(n?2:0,keys[n?2:0])))
                loader.NotifyError();
        if(!sd && !pcCard && keys[1] != (pair.stick && pair.stickInserted?pair.stick->key:"") && !(!pair.stick && dropped(1,keys[1])))
            loader.NotifyError();
    }
};
string checkCardState(const CheckedSession& session,const RuntimeCards::Pair& pair) {
    if(session.manifest.empty()) return "";
    std::vector<uint8_t> bytes(static_cast<const uint8_t*>(session.file.GetSavestate()),
        static_cast<const uint8_t*>(session.file.GetSavestate())+session.file.GetSavestateSize());
    // Reject duplicate chunks and trailing data as well as truncated lengths.
    if(bytes.size()<4 || bytes.size()%4) return "invalid machine chunk table";
    auto word=[&](size_t at) { uint32_t x=0; for(unsigned i=0;i<4;++i) x|=uint32_t(bytes[at+i])<<(8*i); return x; };
    size_t count=word(0),offset=4;
    if(count>(bytes.size()-4)/8) return "invalid machine chunk table";
    offset+=count*8;
    std::vector<uint32_t> ids;
    for(size_t i=0;i<count;++i) {
        auto id=word(4+i*8),length=word(8+i*8);
        if(std::find(ids.begin(),ids.end(),id)!=ids.end() || length>(bytes.size()-offset)/4) return "invalid machine chunk table";
        ids.push_back(id); offset+=size_t(length)*4;
    }
    if(offset!=bytes.size()) return "trailing machine chunk data";
    const bool pcCard = session.profile &&
                        deviceProfileStorageSlot5(*session.profile) == DeviceStorageSlot5::pcCard;
    CardStateCheck target{pair,session.profile ? deviceProfileCardSlotCount5(*session.profile) : 0u,
                          session.profile && deviceProfileLinkedCards5(*session.profile) && !pcCard, pcCard,
                          session.profile && session.profile->deviceType == deviceTypeHandEra330,
                          session.profile && session.profile->deviceType == deviceTypeLegendP168};
    SavestateLoader<ChunkType> loader;
    return loader.Load(bytes.data(),bytes.size(),target)?"":"invalid card protocol or insertion state";
}

// Replaces the machine with a checked session. On failure the machine is in no useful state.
// `dropped`: saved cards left out under card swap; their slots come up empty, and the guest sees
// the card go as a removal.
string applySession(const CheckedSession& session, const vector<pair<unsigned,string>>& dropped = {}) {
    if (!startCore(*session.profile, static_cast<const uint8_t*>(session.file.GetNor()), session.file.GetNorSize()))
        return "core failed to start";
    if (gSession->GetMemorySize() != session.file.GetMemorySize()) return "session RAM image has the wrong size";
    // LoadMemoryV4 writes into a copy, as the session's buffer is const.
    vector<uint8_t> memory(static_cast<const uint8_t*>(session.file.GetMemory()),
                           static_cast<const uint8_t*>(session.file.GetMemory()) + session.file.GetMemorySize());
    if (!EmMemory::LoadMemoryV4(memory.data(), memory.size())) return "session RAM image is damaged";
    vector<uint8_t> savestate(static_cast<const uint8_t*>(session.file.GetSavestate()),
                              static_cast<const uint8_t*>(session.file.GetSavestate()) + session.file.GetSavestateSize());
    struct CfState {
        vector<uint8_t> bytes;
        void Load(SavestateLoader<ChunkType>& loader) {
            if (!loader.HasChunk(ChunkType::cfModem)) return;
            auto* chunk = loader.GetChunk(ChunkType::cfModem);
            if (!chunk) return;
            if (chunk->Get32() != 1) return loader.NotifyError();
            auto n = chunk->Get32();
            if (!n || n > 64) return loader.NotifyError();
            bytes.resize(n);
            chunk->GetBuffer(bytes.data(), n);
            if (!chunk->IsAtEnd()) loader.NotifyError();
        }
    } cf;
    SavestateLoader<ChunkType> reader;
    if (!reader.Load(savestate.data(), savestate.size(), cf)) return "invalid machine state";
    if (!cf.bytes.empty()) {
        const bool second = session.profile->deviceType == deviceTypeHandEra330;
        if (!deviceProfileRuns5(*session.profile, DeviceHardware5::compactFlashModem) ||
            runtimeCards.Snapshot().card[second]) return "CompactFlash modem conflicts with machine or storage";
        if (!frondCF::Modem::Restore(cf.bytes)) return "invalid CompactFlash modem state";
    } else frondCF::Modem::Stop();
    gSession->GetSavestate().Reset();
    EmHAL::loadedNewerState = false;
    if (!gSession->Load(savestate.size(), savestate.data()))
        return EmHAL::loadedNewerState ? "session machine state was saved by a newer Frond" : "session machine state is damaged";
    if (auto* modem = frondCF::Socket::active) {
        const auto slot = session.profile->deviceType == deviceTypeHandEra330 ? EmHAL::Slot::sdcard2 : EmHAL::Slot::sdcard;
        if (gExternalStorage.IsMounted(slot)) return "CompactFlash slot is occupied";
        modem->asserted = !modem->Interrupt();
        modem->Notify();
    }
    vector<EmHAL::Slot> emptied;
    for (const auto& d : dropped)
        if (const auto slot = gExternalStorage.ForgetSavedKey(d.second); slot != EmHAL::Slot::none) emptied.push_back(slot);
    gExternalStorage.Remount();
    if(gExternalStorage.RemountFailed()) return "session card remount failed";
    for (const auto slot : emptied) EmHAL::Unmount(slot);
    if (!session.metadata.wholeClocks) gSession->ScaleCycles(2);
    return "";
}

// Lines from stdin, read on their own thread and handled by the main loop.
class Console {
   public:
    void Start() {
        thread([this] {
            string line;
            while (getline(cin, line)) {
                lock_guard<mutex> lock(guard);
                lines.push_back(line);
            }
            // A piped stdin (a test or script driving the core) closing means nobody is left to
            // send quit; a terminal's EOF (Ctrl-D) keeps the window running.
            if (!isatty(STDIN_FILENO)) closed = true;
        }).detach();
    }
    // True once stdin has closed and every line it sent has been handled.
    bool Finished() {
        if (!closed) return false;
        lock_guard<mutex> lock(guard);
        return lines.empty();
    }
    bool Next(string& line) {
        lock_guard<mutex> lock(guard);
        if (lines.empty()) return false;
        line = std::move(lines.front());
        lines.pop_front();
        return true;
    }

   private:
    mutex guard;
    deque<string> lines;
    atomic<bool> closed{false};
};

// Hard keys by replay name: the IIIx's, and the T415's Jog Dial turns, push and Back.
optional<ButtonEvent::Button> buttonForKey(KeyId key) {
    switch (key) {
        case keyIdHard1: return ButtonEvent::Button::app1;
        case keyIdHard2: return ButtonEvent::Button::app2;
        case keyIdHard3: return ButtonEvent::Button::app3;
        case keyIdHard4: return ButtonEvent::Button::app4;
        case keyIdUp: return ButtonEvent::Button::rockerUp;
        case keyIdDown: return ButtonEvent::Button::rockerDown;
        case keyIdPower: return ButtonEvent::Button::power;
        case keyIdJogUp: return ButtonEvent::Button::wheelUp;
        case keyIdJogDown: return ButtonEvent::Button::wheelDown;
        case keyIdJogPress: return ButtonEvent::Button::wheelPush;
        case keyIdBack: return ButtonEvent::Button::back;
        case keyIdAntenna: return ButtonEvent::Button::antenna;
        default: return nullopt;
    }
}

static constexpr char treoCharacters[] = "qwertyuiopasdfghjkl\b\0zxcvbnm.\n\0" "0 ";

char tungstenWPlainText(SDL_Scancode scan) {
    if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z) return 'a' + scan - SDL_SCANCODE_A;
    if (scan == SDL_SCANCODE_SPACE) return ' ';
    if (scan == SDL_SCANCODE_PERIOD) return '.';
    return '\0';
}

KeyId tungstenWHostKey(SDL_Scancode scan) {
    static constexpr int letters[] = {16, 43, 17, 13, 40, 21, 37, 14, 42, 26, 38, 19, 34,
                                      22, 23, 39, 20, 25, 32, 41, 30, 33, 36, 5, 18, 28};
    if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z)
        return tungstenWKey(letters[scan - SDL_SCANCODE_A]);
    switch (scan) {
        case SDL_SCANCODE_TAB: return tungstenWKey(12);
        case SDL_SCANCODE_PERIOD: return tungstenWKey(15);
        case SDL_SCANCODE_HOME: return keyIdHome;
        case SDL_SCANCODE_SPACE: return tungstenWKey(29);
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: return tungstenWKey(31);
        case SDL_SCANCODE_BACKSPACE: return tungstenWKey(35);
        case SDL_SCANCODE_LEFT: return keyIdLeft;
        case SDL_SCANCODE_RIGHT: return keyIdRight;
        default: return keyInvalid;
    }
}

optional<KeyId> keyNamed(const string& name, bool treoKeyboard) {
    if (treoKeyboard && name.size() == 6 && name.compare(0, 5, "treo.") == 0 && name.back() >= 'a' && name.back() <= 'z') {
        const auto index = string_view(treoCharacters, sizeof(treoCharacters) - 1).find(name.back());
        if (index != string_view::npos) return treoKey(int(index));
    }
    static const pair<const char*, KeyId> names[] = {
        {"hard1", keyIdHard1}, {"hard2", keyIdHard2}, {"hard3", keyIdHard3}, {"hard4", keyIdHard4},
        {"up", keyIdUp},       {"down", keyIdDown},   {"power", keyIdPower},
        {"jog-up", keyIdJogUp}, {"jog-down", keyIdJogDown}, {"jog-press", keyIdJogPress},
        {"back", keyIdBack}, {"antenna", keyIdAntenna}, {"hold", keyIdHold}};
    for (const auto& [text, key] : names)
        if (name == text) return key;
    return nullopt;
}

optional<DanaScan5> danaForLegacyKey(KeyId key) {
    const char* name=key==keyIdPower?"power":key==keyIdUp?"up":key==keyIdDown?"down":
        key==keyIdHard1?"calendar":key==keyIdHard2?"address":key==keyIdHard3?"todo":key==keyIdHard4?"memo":nullptr;
    return name?DanaScan5::Named(name):nullopt;
}

// Timed pen, key and snapshot events, in the ARM runner's replay format, timed in guest
// milliseconds from when the replay was loaded.
class Replay {
   public:
    enum class Kind { penDown, penUp, keyDown, keyUp, snapshot, measureStart };
    struct Event {
        uint64_t at;
        Kind kind;
        int x{0}, y{0};
        KeyId key{keyInvalid};
        optional<DanaScan5> dana;
        string path;
    };

    bool Load(const string& path, int width, int height, string& error, bool danaDevice, bool treoKeyboard) {
        ifstream file(path);
        if (!file) {
            error = "cannot open input replay: " + path;
            return false;
        }
        vector<Event> loaded;
        std::array<bool,128> danaHeld{};
        string line;
        size_t number = 0;
        while (getline(file, line)) {
            ++number;
            istringstream tokens(line);
            string time, command, extra;
            if (!(tokens >> time) || time.front() == '#') continue;
            auto fail = [&] {
                error = path + ":" + to_string(number) + ": invalid replay event";
                return false;
            };
            if (!(tokens >> command) || time.find_first_not_of("0123456789") != string::npos || time.size() > 12)
                return fail();
            Event event{stoull(time), Kind::penUp};
            if (!loaded.empty() && event.at < loaded.back().at) return fail();
            if (command == "pen-down" || command == "pen-move") {
                event.kind = Kind::penDown;
                if (!(tokens >> event.x >> event.y) || event.x < 0 || event.x >= width || event.y < 0 ||
                    event.y >= height)
                    return fail();
            } else if (command == "pen-up") {
                event.kind = Kind::penUp;
            } else if (command == "key-down" || command == "key-up") {
                string name;
                if (!(tokens >> name)) return fail();
                const auto key = keyNamed(name, treoKeyboard);
                if (!key) {
                    if(!danaDevice || name.rfind("dana.",0)!=0 || !(event.dana=DanaScan5::Named(string_view(name).substr(5)))) return fail();
                } else { event.key = *key; if(danaDevice) event.dana=danaForLegacyKey(*key); }
                event.kind = command == "key-down" ? Kind::keyDown : Kind::keyUp;
                if(event.dana) {
                    danaHeld[event.dana->Code()]=command=="key-down";
                    if(std::count(danaHeld.begin(),danaHeld.end(),true)>8) return fail();
                }
            } else if (command == "measure-start") {
                // Starts the timing window of a headless run; at most one.
                if (any_of(loaded.begin(), loaded.end(), [](const Event& e) { return e.kind == Kind::measureStart; }))
                    return fail();
                event.kind = Kind::measureStart;
            } else if (command == "snapshot") {
                event.kind = Kind::snapshot;
                if (!(tokens >> quoted(event.path)) || event.path.empty()) return fail();
            } else {
                return fail();
            }
            if ((tokens >> extra) && extra.front() != '#') return fail();
            loaded.push_back(event);
        }
        events = std::move(loaded);
        next = 0;
        started = false;
        return true;
    }

    // Events due by guestMs; the first call sets the start.
    template <typename Handle>
    void Dispatch(uint64_t guestMs, Handle handle) {
        if (next >= events.size()) return;
        if (!started) {
            start = guestMs;
            started = true;
        }
        while (next < events.size() && events[next].at <= guestMs - start) {
            if(!handle(events[next])) return;
            ++next;
            cout << "replay event " << next << " at " << guestMs - start << " ms" << endl;
        }
    }

    bool Finished() const { return next >= events.size(); }
    uint64_t LastEventMs() const { return events.empty() ? 0 : events.back().at; }

   private:
    vector<Event> events;
    size_t next{0};
    uint64_t start{0};
    bool started{false};
};

// A database name or four-character code as text, with anything unprintable as '?'.
string printable(const char* text, size_t max) {
    string out;
    for (size_t i = 0; i < max && text[i]; ++i) out += text[i] >= 0x20 && text[i] < 0x7f ? text[i] : '?';
    return out;
}

// Runs at a safe point, after an install or a whole restore has committed.
void finishDatabaseInstall(const string& name) {
    if (name.empty()) return;
    try {
        EmPalmOS::FinishInstall(name);
    } catch (const exception& error) {
        cerr << "install: sync notify failed: " << error.what() << endl;
    }
}

string installName(const vector<uint8_t>& data) {
    const char* header = reinterpret_cast<const char*>(data.data());
    return data.size() >= 32 ? string(header, strnlen(header, 32)) : string();
}

DbInstaller::Result installDatabase(vector<uint8_t>& data) {
    const auto name = installName(data);
    const auto result = DbInstaller(data.size(), data.data()).Install();
    if (result == DbInstaller::Result::success) finishDatabaseInstall(name);
    return result;
}

// ExgDBRead and the older Palm file importer write the internal database heaps in emulated memory.
// Keep app notifications outside the checkpoint, since they can run app code and touch cards.
class RestoreDatabaseMemory {
   public:
    RestoreDatabaseMemory()
        : memory(EmMemory::GetTotalMemory(), EmMemory::GetTotalMemory() + EmMemory::GetTotalMemorySize()),
          dirty(EmMemory::GetTotalDirtyPages(), EmMemory::GetTotalDirtyPages() + EmMemory::GetTotalDirtyPagesSize()) {}
    RestoreDatabaseMemory(const RestoreDatabaseMemory&) = delete;
    RestoreDatabaseMemory& operator=(const RestoreDatabaseMemory&) = delete;

    ~RestoreDatabaseMemory() {
        if (committed) return;
        memcpy(EmMemory::GetTotalMemory(), memory.data(), memory.size());
        memcpy(EmMemory::GetTotalDirtyPages(), dirty.data(), dirty.size());
        gSystemState.MarkScreenDirty();
    }

    void Commit() { committed = true; }

   private:
    vector<uint8_t> memory, dirty;
    bool committed{false};
};

// A zip of the RAM databases, or all of them with includeRom. False if Palm OS couldn't list them.
bool backupDatabases(bool includeRom, vector<uint8_t>& out, size_t& count, size_t& failed) {
    DbBackup backup;
    if (!backup.Init(includeRom)) return false;
    count = failed = 0;
    while (backup.IsInProgress()) {
        ++count;
        if (!backup.Save()) ++failed;
    }
    const auto [size, data] = backup.GetArchive();
    if (size <= 0 || !data) return false;
    out.assign(data, data + size);
    return true;
}

// One database as a PDB or PRC file, found by name among RAM and ROM databases.
string exportDatabase(const string& name, vector<uint8_t>& out) {
    DatabaseInfoList databases;
    if (!GetDatabases(databases, GetDatabaseFlags::kDatabaseFlagsNone)) return "Palm OS couldn't list its databases";
    for (const auto& database : databases) {
        if (name != database.dbName) continue;
        zip_t* zip = zip_stream_open(nullptr, 0, 1, 'w');
        if (!zip) return "out of memory";
        DbExporter exporter(zip);
        bool ok = zip_entry_open(zip, "db") == 0 && exporter.Export(database);
        ok = zip_entry_close(zip) == 0 && ok;
        void* archive = nullptr;
        ssize_t size = 0;
        if (ok) zip_stream_copy(zip, &archive, &size);
        zip_stream_close(zip);
        if (!ok || !archive) {
            free(archive);
            return "export failed";
        }
        zip_t* reader = zip_stream_open(static_cast<const char*>(archive), size_t(size), 0, 'r');
        void* bytes = nullptr;
        size_t length = 0;
        ok = reader && zip_entry_open(reader, "db") == 0 && zip_entry_read(reader, &bytes, &length) >= 0;
        if (reader) {
            zip_entry_close(reader);
            zip_stream_close(reader);
        }
        free(archive);
        if (ok && bytes) out.assign(static_cast<uint8_t*>(bytes), static_cast<uint8_t*>(bytes) + length);
        free(bytes);
        return ok ? "" : "export failed";
    }
    return "no database named " + name;
}

// One database by name in a zip, as the desktop's export-db writes it.
string exportDatabaseZip(const string& name, vector<uint8_t>& out) {
    DatabaseInfoList databases;
    if (!GetDatabases(databases, GetDatabaseFlags::kDatabaseFlagsNone)) return "not-ready";
    for (const auto& database : databases) {
        if (name != database.dbName) continue;
        const string entry = name + ((database.dbAttrs & dmHdrAttrResDB) ? ".prc" : ".pdb");
        zip_t* zip = zip_stream_open(nullptr, 0, 1, 'w');
        if (!zip) return "out of memory";
        DbExporter exporter(zip);
        bool ok = zip_entry_open(zip, entry.c_str()) == 0 && exporter.Export(database);
        ok = zip_entry_close(zip) == 0 && ok;
        void* archive = nullptr;
        ssize_t size = 0;
        if (ok) zip_stream_copy(zip, &archive, &size);
        zip_stream_close(zip);
        if (ok && archive) out.assign(static_cast<uint8_t*>(archive), static_cast<uint8_t*>(archive) + size);
        free(archive);
        return ok && !out.empty() ? "" : "export failed";
    }
    return "missing";
}

// Headless runs read the guest clock instead of the host's, so they repeat: 2026-10-26 00:00:00
// UTC (as in benchmark-replay) plus the guest seconds run so far.
constexpr int64_t kHeadlessEpoch = 1792972800;
const double* headlessGuestSeconds = nullptr;
int64 HeadlessClock() { return kHeadlessEpoch + (headlessGuestSeconds ? int64_t(*headlessGuestSeconds) : 0); }

// Called only at the Palm UI safe point. No guest events run between the
// identity check and the following database operation.
struct PalmApplications : frondDevice::ApplicationPort {
    using Row = frondDevice::RunningDatabase;
    using Code = frondDevice::ErrorCode;
    using Install = frondDevice::ApplicationInstall;
    using Error = frondDevice::Error;

    UInt16 card{};
    LocalID current{};
    UInt32 creator{};

    static UInt32 Locked() {
        CALLER_SETUP("UInt32", "UInt8 choice");
        UInt8 choice = 12;  // prefDeviceLocked, a byte enum on the Palm stack
        CALLER_PUT_PARAM_VAL(UInt8, choice);
        sub.Call(sysTrapPrefGetPreference);
        RETURN_RESULT_VAL(UInt32);
    }

    bool Ready() {
        return !SysCurAppDatabase(&card, &current) && current &&
               !DmDatabaseInfo(card, current, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                               nullptr, nullptr, nullptr, nullptr, &creator) && creator != sysFileCSync;
    }

    frondDevice::ApplicationCapabilities Can() const override {
        return {true, true, true, true, false, false, {"prc", "pdb", "pqa"}, {}};
    }

    frondDevice::Result<vector<Row>> Read() override {
        frondDevice::Result<vector<Row>> result;
        const auto cards = MemNumCards();
        for (UInt16 c = 0; c < cards; ++c) {
            const auto count = DmNumDatabases(c);
            for (UInt16 i = 0; i < count; ++i) {
                const auto id = DmGetDatabase(c, i);
                Char name[32]{};
                UInt16 attributes{};
                UInt32 created{}, type{}, owner{};
                if (!id || DmDatabaseInfo(c, id, name, &attributes, nullptr, &created, nullptr, nullptr,
                                         nullptr, nullptr, nullptr, &type, &owner) || name[31])
                    return {{Code::busy}};
                result.value.push_back({name, type, owner, created, id, c, bool(attributes & 1), !(id & 1)});
            }
        }
        return result;
    }

    Error Launch(const Row& row) override {
        if (row.card || DmFindDatabase(0, row.name.c_str()) != row.localId) return {Code::notFound};
        return gSession->LaunchAppByName(row.name) ? Error{} : Error{Code::busy};
    }

    // The launcher can hold applications open until after the current safe point.
    Error Delete(const Row&) override { return {Code::unsupported}; }

    frondDevice::Result<Install> Write(const frondDevice::Package& package, const Row* old) override {
        if (old && (old->card || old->rom || DmFindDatabase(0, old->name.c_str()) != old->localId))
            return {{Code::changed}};
        if (old && old->card == card && old->localId == current) return {{Code::busy}};
        auto data = package.data;
        const auto name = installName(data);
        frondDevice::ReplacementGuard guard(old ? old->card : 0, old ? old->localId : 0);
        RestoreDatabaseMemory checkpoint;
        const auto result = DbInstaller(data.size(), data.data()).Install(&guard);
        if (guard.refused) return {{old ? Code::changed : Code::alreadyExists}};
        if (result != DbInstaller::Result::success && result != DbInstaller::Result::needsReboot)
            return {{Code::failed}};
        checkpoint.Commit();
        if (result == DbInstaller::Result::success) finishDatabaseInstall(name);
        Install installed;
        installed.needsReset = result == DbInstaller::Result::needsReboot;
        installed.state = Install::State::installed;
        installed.report.changed = true;
        return {{}, installed};
    }
};

class Runner {
   public:
    Runner(const Options& options, const DeviceProfile5& profile, const SessionMetadata& metadata, FILE* pa1Trace)
        : options(options), profile(&profile), metadata(metadata), pa1Trace(pa1Trace),
          lcd(profile.frontend.width, profile.frontend.height, deviceProfileColourLcd5(profile.deviceType),
              deviceTypeIsClieVenice5(profile.deviceType) ? Lcd68k::kT415Panel : Lcd68k::kElPanel) {
        if(deviceTypeIsDana5(profile.deviceType)) EmHAL::ReleaseDanaInput(false);
        // The default is on the charger, and the frontends always pass it; a device that can't show it stays on battery.
        if (gBattery.charging && !BatteryChargingSupported()) gBattery.charging = false;
        lcd.SetContrast(options.contrast.value_or(metadata.contrast));
        lcd.SetFollowScreenOn(profile.deviceType == deviceTypeTreo90 || deviceTypeIsTreoPhone5(profile.deviceType));
        this->metadata.contrast = lcd.Contrast();
        SetSpeed(options.speed);
        soundOn = options.sound && profile.capabilities.sound;
        smooth = options.smooth;
        fit = options.fit;
        fixedWindowScale() = options.fixedScale;
        if (deviceControls(profile.art).sideTabWidth > 0)
            view = deviceControlView(false, options.jog.value_or(JogPlacement::screen));
        view.bare = options.hideButtons && profile.art != DeviceArt::none;
        danaBare = options.hideButtons;
        if(deviceTypeIsDana5(profile.deviceType)) {
#ifndef __ANDROID__
            danaView.keyboard="hidden";danaView.physical=true;
#endif
            if(options.danaView) {string error;danaView.Parse(*options.danaView,error);}
            danaLayout=DanaViewLayout::Make(1120,572,DanaViewShown());
        }
        desktopMode = bool(options.desktopSocket);
        // The session owns the transports; they live as long as the process.
        const bool palmPilotModem = deviceTypeIsPilot5(profile.deviceType) || deviceTypeIsPilotUpgrade5(profile.deviceType);
        const unsigned modemSpeed = palmPilotModem ? 14400 : frondModem::HayesModem::Options{}.lineSpeed;
        serialTransport = new ModemTransport68k(serialLink, modemSyncLink, modemSpeed);
        irTransport = new IrPhoneTransport68k(irLink);
        irTransport->Host().SetFrameGap(true);
        gSession->SetTransportSerial(kUARTSerial, serialTransport);
        gSession->SetTransportSerial(kUARTIR, irTransport);
        // A session saved mid-call: the call is gone by the time modem or phone mode comes on.
        serialTransport->SessionLoaded(metadata.modemCall);
        irTransport->SessionLoaded(metadata.phoneCall);
        piezo.Restart(gSession->GetSystemCycles());
        BindBoardAudio();
        if (options.irRemoteTrace) {
            if (auto* board = ModenaBoard()) {
                board->TraceInfraredCarrier([](uint64 cycle, double frequency, double duty) {
                    char line[96];
                    snprintf(line, sizeof(line), "ir-remote: %llu %.2f Hz duty %.3f",
                             static_cast<unsigned long long>(cycle), frequency, duty);
                    cout << line << endl;
                });
            }
        }
        usbWifi.clock=[this] { return UsbTime(); };
        usbPrinter.clock=[this] { return UsbTime(); };
        moduleWifi.clock=[this] { return UsbTime(); };
        // A session opened at start brings its USB device with it.
        if(deviceTypeIsDana5(profile.deviceType) && Isp()) usbPort=SessionUsbDevice(metadata);
        UsbSessionLoaded(metadata);
        if(usbPort!="off") { string result; if(!UsbPortControl(usbPort,result,true)) usbPort="off"; }
        if(moduleOn) { string result; if(!ModuleControl(true,result,true)) moduleOn=false; }
        EmPalmOS::SetSafePointHandler([this] { RunGuestCall(); });
        pwmHandler = EmHAL::onPwmChange.AddHandler([this](double frequency, double duty) {
            piezo.Change(gCPU68K ? gCPU68K->CycleNow() : gSession->GetSystemCycles(), frequency, duty);
            if (this->options.toneLog) {
                char line[96];
                snprintf(line, sizeof(line), "tone: %.1f Hz duty %.2f at %.3f s", frequency, duty, guestSeconds);
                cout << line << endl;
            }
        });
    }

    ~Runner() {
        Feature::SetClipboardIntegration(false);
        if (options.irRemoteTrace) {
            if (auto* board = ModenaBoard()) board->TraceInfraredCarrier({});
        }
        if (auto* sound = EmRegsFMSound::Active()) {
            sound->onSample = nullptr;
            sound->SetTrace(nullptr);
        }
        usbPrinter.detach();
        usbWifi.detach();
        moduleWifi.detach();
        EmBankRegs::onBeforeDispose.RemoveHandler(usbDisposeHandler);
        StopUsb();
        EmPalmOS::SetSafePointHandler(nullptr);
        EmHAL::onPwmChange.RemoveHandler(pwmHandler);
        microphone.Disarm();
        if (audio) SDL_CloseAudioDevice(audio);
    }

    struct Reply {
        bool ok{false};
        string code{"failed"}, message;
    };

    bool HasCfModemSlot() const {
        return deviceProfileRuns5(*profile, DeviceHardware5::compactFlashModem);
    }

    Reply CfModem(const string& mode) {
        using frondCF::Modem;
        if (!HasCfModemSlot()) return {false, "unsupported", "This machine has no CompactFlash modem slot."};
        const bool active = Modem::Active();
        if (mode.empty()) return {true, "cf-modem", active ? "modem" : "off"};
        if (mode != "in" && mode != "out") return {false, "argument", "Use in or out."};
        if (cfTestMode) return {false, "test-mode", "The test modem is fixed in its slot."};
        const bool insert = mode == "in";
        if (active == insert) return {true, "cf-modem", active ? "modem" : "off"};
        const bool second = profile->deviceType == deviceTypeHandEra330;
        const bool busy = runtimeCards.Snapshot().card[second] ||
                          gExternalStorage.IsMounted(second ? EmHAL::Slot::sdcard2 : EmHAL::Slot::sdcard);
        if (!frondPeripheral::Peripherals(profile->deviceType).card("modem", {active ? "modem" : "off", "", "", "", busy}, insert))
            return {false, "occupied", "Remove the CompactFlash storage card first."};
        if (insert) {
            if (serialTransport->ModemMode()) return {false, "occupied", "Disconnect the serial modem first."};
            string error;
            if (!Modem::Start(error)) return {false, "failed", error};
            if (second) frondCF::Socket::active->Pins(false, false);
        } else {
            frondCF::Socket::active->Pins(false, false);
            ModemTransport68k::PumpHotSync(Modem::Sync(), modemSyncLink, cfPeerSeen);
            Modem::Stop();
        }
        gSession->GetSavestate().Reset();
        if (frondCF::Socket::detectChanged) frondCF::Socket::detectChanged();
        return {true, "cf-modem", insert ? "modem" : "off"};
    }

    EmRegsSpringboard* Springboard() const {
        if (!deviceTypeIsLego5(profile->deviceType) && !deviceTypeIsVzVisor5(profile->deviceType)) return nullptr;
        return static_cast<EmRegsSpringboard*>(EmBankRegs::GetSubBank(EmRegsSpringboard::Base, 2));
    }

    bool CameraFitted() const {
        const auto* slot = Springboard();
        return redwoodCamera || (slot && slot->Camera());
    }

    void ConfigureCamera() {
        redwoodCamera = nullptr;
        if (profile->deviceType == deviceTypeClieNR70V) {
            auto* board = Redwood();
            redwoodCamera = dynamic_cast<EmRegsMQLCDControlT2*>(
                EmBankRegs::GetSubBank(MQ_LCDControllerT2_RegsAddr, 2));
            if (board && redwoodCamera) {
                board->SetCameraPresent(true);
                hostCamera.attach = [this](const CameraSource*) { return gSession->IsPowerOn(); };
                redwoodCamera->SetCameraSource([this, board](unsigned width, unsigned height, uint8_t* rgb) {
                    if (!board->CameraPowered()) return false;
                    if (!hostCamera.Pull(width, height, rgb))
                        cameraTestPattern(width, height, uint64_t(guestSeconds * EmRegsMQLCDControlT2::CameraFrameRate), rgb);
                    return true;
                });
            }
        }
        auto* slot = Springboard();
        if (!slot) return;
        hostCamera.attach = [this](const CameraSource*) { return CameraFitted() && gSession->IsPowerOn(); };
        slot->SetCameraSource(
            [this](unsigned w, unsigned h, uint64_t frame, vector<uint8_t>& rgb) {
                if (!hostCamera.Pull(w, h, rgb.data())) cameraTestPattern(w, h, frame, rgb.data());
            },
            [](unsigned w, unsigned h, vector<uint8_t>& rgb) {
                vector<uint8_t> jpeg(2 * 1024 * 1024);
                auto* surface = SDL_CreateRGBSurfaceWithFormatFrom(rgb.data(), w, h, 24, w * 3, SDL_PIXELFORMAT_RGB24);
                auto* writer = SDL_RWFromMem(jpeg.data(), jpeg.size());
                const bool ok = surface && writer && IMG_SaveJPG_RW(surface, writer, 0, 60) == 0;
                const auto size = ok ? SDL_RWtell(writer) : 0;
                if (writer) SDL_RWclose(writer);
                if (surface) SDL_FreeSurface(surface);
                jpeg.resize(size > 0 ? size : 0);
                return jpeg;
            });
    }

    Reply CameraControl(const string& command, const string& path) {
        if (!CameraFitted()) return {false, "unsupported", Springboard() ? "Insert an Eyemodule2 first."
                                                                         : "This device has no camera."};
        if (command == "camera-state") return {true, "camera", hostCamera.State()};
        bool ok = true;
        if (path == "pattern") hostCamera.Pattern();
        else if (path.rfind("picture:/", 0) == 0) ok = hostCamera.Picture(path.substr(8));
        else if (path.rfind("webcam:/", 0) == 0) ok = hostCamera.Webcam(path.substr(7));
        else if (path == "frames") {
            ok = hostCamera.Frames(options.workFolder);
            if (ok) return {true, "camera", hostCamera.FramesPath()};
        } else return {false, "argument", "Use pattern, picture:PATH, webcam:DEVICE or frames."};
        return {ok, "camera", hostCamera.State()};
    }

    Reply MiniJamControl(SpringboardMiniJam& card, const string& command, const string& argument) {
        if (command == "springboard-mmc-state") {
            const auto a = card.Image(1).size(), b = card.Image(0).size();
            return {true, "mmc", "A " + to_string(a) + " B " + to_string(b) +
                                " decoded " + to_string(card.DecodedFrames()) +
                                (Springboard()->MiniJam() ? " module inserted" : " module ejected")};
        }
        if (argument.empty() || (argument[0] != 'A' && argument[0] != 'B') ||
            (argument.size() > 1 && argument[1] != ' '))
            return {false, "argument", "Choose MMC slot A or B."};
        // The MiniJam driver numbers internal slot B first.
        const unsigned slot = argument[0] == 'A' ? 1 : 0;
        const string path = argument.size() > 2 ? argument.substr(2) : "";
        if (command == "springboard-mmc-discard") {
            card.Eject(slot);
            return {true, "mmc", "MMC ejected."};
        }
        if (command == "springboard-mmc-mount") {
            if (!card.Image(slot).empty()) return {false, "busy", "Eject the current MMC first."};
            vector<uint8_t> image;
            if (readFile(path, image, SpringboardMiniJam::maxImageSize) && card.Mount(slot, std::move(image)))
                return {true, "mmc", "MMC image inserted."};
            return {false, "image", "Choose a raw MMC image up to 64 MiB."};
        }
        if (command == "springboard-mmc-export") {
            const auto& image = card.Image(slot);
            if (!image.empty() && writeFile(path, image.data(), image.size())) return {true, "mmc", "MMC image saved."};
            return {false, "write", "Could not write the MMC image."};
        }
        return {false, "command", "Unknown MiniJam control."};
    }

    Reply SpringboardControl(const string& command, const string& path) {
        auto* slot = Springboard();
        if (!slot) return {false, "unsupported", "This device has no Springboard slot."};
        if (command.rfind("springboard-mmc-", 0) == 0) {
            const bool readOnly = command == "springboard-mmc-state" || command == "springboard-mmc-export";
            auto* miniJam = readOnly ? slot->MiniJamForExport() : slot->MiniJam();
            if (!miniJam) return {false, "card", "Insert a MiniJam module first."};
            return MiniJamControl(*miniJam, command, path);
        }
        if (command == "springboard-network")
            return {true, "network", slot->ModemOnline() ? "ppp online" : "ppp offline"};
        if (command == "springboard-location" || command == "springboard-location-state" ||
            command == "springboard-host-fix") {
            auto* gps = slot->Gps();
            if (!gps) return {false, "card", "Insert a GPS module first."};
            if (command == "springboard-location-state" || (command == "springboard-location" && path.empty())) {
                const auto position = gps->ManualPosition();
                if (gps->UsesHost()) return {true, "host", (gps->HasHostFix() ? "fix " : "waiting ") + position};
                return {true, "manual", position};
            }
            if (path == "host" && command == "springboard-location") {
                gps->UseHost();
                return {true, "host", "Waiting for a host GPS fix."};
            }
            if (command == "springboard-host-fix" || path == "unavailable" || path.rfind("fix ", 0) == 0) {
                const auto fix = command == "springboard-host-fix" ? path : path == "unavailable" ? "" : path.substr(4);
                if (!gps->SetHostFix(fix)) return {false, "location", "Select host GPS and supply a valid fix."};
                return {true, "host", fix.empty() ? "waiting" : "fix"};
            }
            const auto position = path.rfind("manual ", 0) == 0 ? path.substr(7) : path;
            if (!gps->SetPosition(position)) return {false, "location", "Enter latitude,longitude as decimal degrees."};
            return {true, "manual", "Springboard GPS position set."};
        }
        if (command == "springboard-state")
            return {true, "card", slot->Inserted() ? "inserted" : slot->HasCard() ? "ejected" : "none"};
        if (command == "springboard-eject" && slot->Inserted()) {
            hostCamera.Pattern();
            slot->SetInserted(false);
            return {true, "ejected", "Springboard module ejected."};
        }
        if (command == "springboard-insert" && slot->HasCard() && !slot->Inserted()) {
            slot->SetInserted(true);
            return {true, "inserted", "Springboard module inserted."};
        }
        if (command == "springboard-attach" || command == "springboard-replace") {
            if (slot->Inserted()) return {false, "busy", "Eject the current Springboard module first."};
            const bool replace = command == "springboard-replace";
            if (slot->HasCard() != replace)
                return {false, "card", replace ? "There is no Springboard module to replace."
                                                : "Export the current module and its MMC images before replacing it."};
            vector<uint8_t> image;
            if (!readFile(path, image, EmRegsSpringboard::FlashSize) || !slot->AttachImage(image, replace))
                return {false, "image", "Choose a supported Springboard ROM or image."};
            return {true, "inserted", "Springboard module inserted."};
        }
        if (command == "springboard-export" && slot->HasCard()) {
            const auto image = slot->ExportFlash();
            if (!writeFile(path, image.data(), image.size()))
                return {false, "write", "Could not write the Springboard image."};
            return {true, "exported", "Springboard image saved."};
        }
        return {false, "card", "The Springboard module cannot be used in its current state."};
    }

    // Headless: runs for options.runFor guest seconds as fast as the host can.
    int RunHeadless() {
        ConfigureCamera();
        headlessGuestSeconds = &guestSeconds;
        for (unsigned n=0; n<2; ++n) if (!options.sdAttach[n].empty()) {
            const auto reply=runtimeCards.Command(n,"attach",options.sdAttach[n]);
            cout << "card: " << reply << endl;
            if (reply.rfind("error:",0)==0) return 1;
        }
        if (!options.msAttach.empty()) {
            const auto reply=runtimeCards.StickCommand("attach",options.msAttach);
            cout << "card: " << reply << endl;
            if (reply.rfind("error:",0)==0) return 1;
        }
        if (!options.springboardAttach.empty()) {
            auto result = SpringboardControl("springboard-attach", options.springboardAttach);
            cout << "springboard: " << result.message << endl;
            if (!result.ok) return 1;
        }
        if (!options.springboardLocation.empty()) {
            auto result = SpringboardControl("springboard-location", options.springboardLocation);
            if (!result.ok) {
                cerr << "springboard: " << result.message << endl;
                return 1;
            }
        }
        if (options.inputReplay && !LoadReplay(*options.inputReplay)) return 1;
        if (!OpenWav() || !OpenLinks()) return 1;
        while (guestSeconds < options.runFor) {
            if (!Step(100000)) return 1;
            DispatchReplay();
        }
        cout << "ran " << gSession->GetSystemCycles() << " cycles, " << guestSeconds
             << " guest seconds, now at " << gSession->GetClocksPerSecond() << " clocks per second" << endl;
        if (measureWindow) {
            const double guest = guestSeconds - measureWindow->first;
            const double wall = chrono::duration<double>(Clock::now() - measureWindow->second).count();
            char text[160];
            snprintf(text, sizeof(text), "window from %.6f s: guest %.6f s, wall %.6f s, ratio %.6f", measureWindow->first,
                     guest, wall, wall > 0 ? guest / wall : 0.0);
            cout << text << endl;
        }
        return Finish();
    }

    int RunWindow() {
        ConfigureCamera();
        for (unsigned n=0; n<2; ++n) if (!options.sdAttach[n].empty()) {
            const auto reply=runtimeCards.Command(n,"attach",options.sdAttach[n]);
            cout << "card: " << reply << endl;
            if (reply.rfind("error:",0)==0) return 1;
        }
        if (!options.msAttach.empty()) {
            const auto reply=runtimeCards.StickCommand("attach",options.msAttach);
            cout << "card: " << reply << endl;
            if (reply.rfind("error:",0)==0) return 1;
        }
        if (!options.springboardAttach.empty()) {
            auto result = SpringboardControl("springboard-attach", options.springboardAttach);
            cout << "springboard: " << result.message << endl;
            if (!result.ok) return 1;
        }
        if (!options.springboardLocation.empty()) {
            auto result = SpringboardControl("springboard-location", options.springboardLocation);
            if (!result.ok) {
                cerr << "springboard: " << result.message << endl;
                return 1;
            }
        }
        if (options.inputReplay && !LoadReplay(*options.inputReplay)) return 1;
        if (!OpenWav() || !OpenLinks()) return 1;
        if (options.gdbPort) StartGdb(options.gdbPort);
        OpenWindow();
        if (options.controllerMap) SetControllerMap(*options.controllerMap);
        if (soundOn) OpenAudio();
        if (options.desktopSocket) {
            desktop = make_unique<DesktopChannel>(*options.desktopSocket);
            EnableDesktopMatches(*desktop);
            if (auto* gateway = PalmNetGateway()) {
                const bool i705 = profile->deviceType == deviceTypePalmI705;
                gateway->Enable(true, i705);
                serialTransport->SetPalmNetGateway(gateway);
                EmPatchMgr::EnablePalmNetSecurity(true);
            }
            pointerWindow = watchX11Pointer(window);
        } else console.Start();
        uint64_t lastDraw = 0;
        double emulatedMs = 0;
        const auto origin = Clock::now();
        auto wallMs = [&] { return chrono::duration<double, milli>(Clock::now() - origin).count(); };
        speedMark = {wallMs(), double(gSession->GetSystemCycles())};
        while (!quit) {
            string line;
            if (!desktop && !guestCall && console.Finished()) break;
            // A command waiting for the guest's event loop holds back the ones after it.
            while (!quit && !desktop && !guestCall && console.Next(line)) Command(line);
            if (window) PollWindow();
            ServiceMicrophone();
            if (profile->capabilities.microphone) {
                const double beforeCapture = wallMs();
                if (microphone.PumpCapture()) emulatedMs += wallMs() - beforeCapture;
            }
            ServiceLid();
            if (desktop) PollDesktop();
            ExpireGuestCall();
            FinishDeferredDelete();
            if (quit) break;
            if (gdb) gdb->Cycle(gDebugger.IsStopped() ? 10 : 0);
            // Hidden on Android: the guest waits and nothing is drawn, while the control socket still
            // answers so the app can save. It carries on from now when shown again. A host call
            // waiting for the event loop (an install from the Peripherals screen) runs the guest
            // without drawing or sound until it is done, and so does an IR print job coming in or
            // an IR printer link up, which only the guest ends.
            if (hidden && !guestCall && !deferredDelete && !PrinterNeedsGuest()) {
                StopMotor();
                emulatedMs = wallMs();
                SDL_Delay(50);
                continue;
            }

            // Emulate up to the wall clock, in slices short enough to keep input and the console
            // responsive. More than half a second behind starts over from now.
            double now = wallMs();
            // Stopped in the debugger: the guest waits, and carries on from now when let go.
            if (gDebugger.IsStopped()) emulatedMs = now;
            if (now - emulatedMs > 500) emulatedMs = now - 10;
            const double budgetEnd = now + 12;
            while (emulatedMs < now && wallMs() < budgetEnd && !quit && !gDebugger.IsStopped()) {
                const double perMs = gSession->GetClocksPerSecond() / 1000.0;
                const uint32_t want = uint32_t(min(max((now - emulatedMs) * perMs, 1.0), perMs * 4));
                const double before = guestSeconds;
                if (!Step(want)) return 1;
                emulatedMs += (guestSeconds - before) * 1000;
                DispatchReplay();
            }
            UpdateSpeed(wallMs());
            UpdateAttention();

            now = wallMs();
            if (now - lastDraw >= 16) {
                Draw();
                lastDraw = uint64_t(now);
            }
            const double ahead = emulatedMs - wallMs();
            if (ahead > 1) SDL_Delay(uint32_t(min(ahead, 8.0)));
        }
        const int status = Finish();
        return saveFailed ? 1 : status;
    }

   private:
    using Clock = chrono::steady_clock;
    // The replay's measure-start: guest seconds and the wall clock then.
    optional<pair<double, Clock::time_point>> measureWindow;

    // Host commands that call into Palm OS (install, launch, database lists and exports) wait for
    // the guest's event loop, where no app or system call is half done, and run there inside the
    // emulation. One waits at a time; it fails with a reason after kGuestCallSeconds of guest time,
    // or at once when stopped in the debugger. With wake (the commands you start, not lists) a
    // sleeping Palm is woken first with a power button press, as a person would; one still asleep
    // kWakeSeconds later, or that falls asleep while the call waits, refuses it. Without wake a
    // sleeping Palm refuses it at once.
    static constexpr double kGuestCallSeconds = 30;
    static constexpr double kWakeSeconds = 5;
    struct GuestCall {
        function<void()> run;
        function<void(const string&)> refuse;
        double deadline;
        double wakeDeadline;  // guest seconds; 0 when the Palm was awake
    };
    optional<GuestCall> guestCall;
    PalmApplications palmApps;
    unique_ptr<frondDevice::RunningApplications> applications;
    optional<DesktopChannel::Request> heldRequest;

    static bool ApplicationCommand(const string& name) {
        return name == "applications-list" || name == "applications-launch" ||
               name == "applications-install" || name == "applications-remove";
    }

    bool ApplicationBusy(bool wake = false) const {
        return !gSystemState.IsUIInitialized() || (!wake && !gSession->IsPowerOn()) || gDebugger.IsStopped() ||
               syncUsbPending || frondSync::SyncManager::Get().Status().state == frondSync::SyncStatus::State::syncing;
    }

    void PollBusy() {
        if (heldRequest) return;
        DesktopChannel::Request request;
        const auto poll = desktop->Receive(request);
        if (poll == DesktopChannel::Poll::closed) return DesktopLost();
        if (poll != DesktopChannel::Poll::request) return;
        if (ApplicationCommand(request.command)) desktop->Reply(request.id, false, "busy", "Palm OS is busy.");
        else heldRequest = std::move(request);
    }

    static constexpr const char* kAsleep = "the Palm is asleep";

    void Guest(function<void()> run, function<void(const string&)> refuse, bool wake = true) {
        if (!gSystemState.IsUIInitialized()) return refuse("Palm OS hasn't finished starting");
        if (!wake && !gSession->IsPowerOn()) return refuse(kAsleep);
        double wakeDeadline = 0;
        if (!gSession->IsPowerOn() && !gDebugger.IsStopped()) {
            gSession->QueueButtonEvent(ButtonEvent(ButtonEvent::Button::power, ButtonEvent::Type::press));
            gSession->QueueButtonEvent(ButtonEvent(ButtonEvent::Button::power, ButtonEvent::Type::release));
            wakeDeadline = guestSeconds + kWakeSeconds;
        }
        guestCall = GuestCall{std::move(run), std::move(refuse), guestSeconds + kGuestCallSeconds, wakeDeadline};
        EmPalmOS::RequestSafePoint();
    }

    // The safe point, from EvtGetEvent in the emulated CPU. A call that runs past the cycle limit
    // is abandoned with the CPU's registers put back.
    void RunGuestCall() {
        if (!guestCall) return;
        GuestCall call = std::move(*guestCall);
        guestCall.reset();
        EmSession::HostCallScope scope;
        try {
            call.run();
        } catch (const exception& error) {
            call.refuse(error.what());
        }
    }

    // An application delete waiting for the launcher to quit (EmPalmOS::DeleteDatabaseByName).
    // Like a guest call it holds back later requests, and gives up after kGuestCallSeconds.
    struct DeferredDelete {
        string id;
        double deadline;
    };
    optional<DeferredDelete> deferredDelete;

    void FinishDeferredDelete() {
        if (!deferredDelete || !desktop) return;
        Reply reply;
        if (auto result = EmPalmOS::TakeDeleteResult()) {
            reply = DeleteReply(*result);
        } else if (!EmPalmOS::DeleteWaiting()) {
            reply = {false, "delete", "The Palm was reset before the database could be deleted."};
        } else if (gDebugger.IsStopped() || !gSession->IsPowerOn() || guestSeconds >= deferredDelete->deadline) {
            EmPalmOS::CancelPendingDelete();
            reply = {false, "not-ready", "Palm OS can't take the call now: the launcher didn't quit, nothing was deleted."};
        } else {
            return;
        }
        desktop->Reply(deferredDelete->id, reply.ok, reply.code, reply.message);
        deferredDelete.reset();
    }

    void ExpireGuestCall() {
        if (!guestCall) return;
        string why;
        if (gDebugger.IsStopped()) why = "the CPU is stopped in the debugger";
        else if (!gSession->IsPowerOn()) {
            if (guestSeconds < guestCall->wakeDeadline) return;
            why = kAsleep;
        } else if (guestSeconds >= guestCall->deadline)
            why = "Palm OS is busy, its event loop didn't run in " + to_string(int(kGuestCallSeconds)) + " s";
        else return;
        GuestCall call = std::move(*guestCall);
        guestCall.reset();
        call.refuse(why);
    }

    bool SetHardwareTest(std::string_view arg) {
        if (frondCF::Modem::Active() && (arg.substr(0, 9) == "card-irq=" || arg.substr(0, 6) == "modem-")) {
            if (!frondLab::Current().Set(arg)) return false;
            frondCF::Socket::active->Notify();
            return true;
        }
        if (!frondLab::Set(profile->deviceType, arg)) return false;
        if (arg.find("serial-online=") == 0) UpdateSerialCable();
        if (auto* modem = frondCF::Socket::active) modem->Notify();
        return true;
    }

    frondDevice::HostClipboard clipboard{
        [this] {
            return options.clipboard && window && !hidden && SDL_GetKeyboardFocus() == window &&
                   !(SDL_GetWindowFlags(window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));
        },
        []() -> optional<string> {
            unique_ptr<char, decltype(&SDL_free)> text(SDL_GetClipboardText(), SDL_free);
            if (!text || !*text) return {};
            size_t n = 0;
            while (n < 3 * cbdMaxTextLength && text.get()[n]) ++n;
            if (text.get()[n]) return {};
            return string(text.get(), n);
        },
        [](const string& text) { return SDL_SetClipboardText(text.c_str()) == 0; }
    };

    // Runs up to cycles and moves guest time on.
    bool Step(uint32_t cycles) {
        if (frondCF::Modem::Active()) frondCF::Modem::Service(uint64_t(guestSeconds * 1e9));
        runtimeCards.Service();
        ServiceLinks();
        ServiceUsb();
        if(usbBridge.Host()) cycles=std::min(cycles,std::max(1u,uint32_t(gSession->GetClocksPerSecond()/100000)));
        if (options.clipboard) Feature::SetClipboardIntegration(clipboard.active());
        const uint32_t done = gSession->RunEmulation(cycles);
        if (options.clipboard && frondDevice::ServicePalmClipboard(clipboard) && !done) return true;
        if (!done) {
            if (gDebugger.IsStopped() && gdb) return true;
            if (gDebugger.IsStopped()) {
                cerr << "the 68k debugger stopped the CPU" << endl;
                return false;
            }
            cerr << "the CPU stopped with no wakeup" << endl;
            return false;
        }
        guestSeconds += double(done) / gSession->GetClocksPerSecond();
        if (redwoodCamera) redwoodCamera->UpdateCamera(guestSeconds);
        if (auto* dsp = AcerDsp(); dsp && dsp->Recording()) {
            dsp->Capture(done, gSession->GetClocksPerSecond(),
                         [this] { return PullMicrophone(EmRegsAcerDSP::RecordRate); });
        }
        if (auto* legend = LegendP168(); legend && legend->RecordingRate())
            legend->Capture(done, gSession->GetClocksPerSecond(), [this](unsigned rate) { return PullMicrophone(rate); });
        Sound();
        if (danaResetAtOriginal && !gSession->HoldingHardResetKey()) SetSpeed(speed);
        ServiceLinks();
        return true;
    }

    // The GDB stub on 127.0.0.1:port; off until started.
    void StartGdb(uint16_t port) {
        if (gdb) gdb->Stop();
        gdb = make_unique<GdbStub>(gDebugger, port);
        gdb->Listen();
        if (gdb->GetConnectionState() == GdbStub::ConnectionState::socketClosed) {
            gdb.reset();
            cout << "gdb: could not listen on port " << port << endl;
        }
    }

    string GdbState() {
        if (!gdb) return "off";
        return string(gdb->IsDebuggerConnected() ? "connected" : "listening") +
               (gDebugger.IsStopped() ? ", stopped" : ", running");
    }

    bool OpenLinks() {
        {
            frondSync::SyncOptions sync;
            sync.network = options.syncNetwork;
            sync.root = options.syncFolder;
            sync.profile = options.syncProfile;
            sync.machineKey = options.syncMachine;
            sync.userName = options.syncUser;
            sync.network = sync.network || frondSync::ConfiguredHotSyncUsesNetwork(sync);
            frondSync::SyncManager::Get().Configure(sync);
            frondSync::SyncManager::Get().SetListener([](const string& line) { cout << "sync: " << line << endl; });
        }
        for (auto [link, mode, name] : {make_tuple(&serialLink, options.serial, "serial"),
                                        make_tuple(&irLink, options.irda, "infrared")}) {
            string error;
            if (link == &serialLink ? !SetSerial(mode, error) : !SetInfrared(mode, error)) {
                cerr << name << ": " << error << endl;
                // The desktop runs on with the link off and shows why.
                if (!desktopMode) return false;
                (link == &serialLink ? serialError : infraredError) = error;
                continue;
            }
            if (link == &serialLink && (serialTransport->ModemMode() || serialTransport->DirectMode() || serialTransport->KeyboardMode()))
                cout << name << ": " << serialTransport->Describe() << endl;
            else if (link == &irLink && (irTransport->PeerMode())) cout << name << ": " << irTransport->Describe() << endl;
            else if (link->GetKind() != HostLink68k::Kind::off) cout << name << ": " << link->Describe() << endl;
        }
        if (options.usb != "off") {
            string error;
            if (!UsbCradle()) {
                cout << "frond-68k: ignoring --usb" << endl;
            } else if (!StartUsbCradle(options.usb, error)) {
                cerr << "usb: " << error << endl;
                if (!desktopMode) return false;
                usbError = error;
            } else {
                cout << "usb: " << usbBridge.Describe() << endl;
            }
        }
        if (options.modemSync != "off") {
            string error;
            if (!SetModemSync(options.modemSync, error)) {
                cerr << "modem-sync: " << error << endl;
                if (!desktopMode) return false;
            } else {
                cout << "modem-sync: " << modemSyncLink.Describe() << endl;
            }
        }
        return true;
    }

    // The modem's HotSync link, which a call to the HotSync number reaches. Only on a device with
    // a modem.
    bool SetModemSync(const string& mode, string& error) {
        HostLink68k::Kind kind;
        uint16_t port;
        string path;
        if (!HostLink68k::Parse(mode, kind, port, &path)) {
            error = "use off, pty, tcp:PORT, unix:PATH or sync";
            return false;
        }
        modemSyncLink.SetSyncTransport(int(frondSync::Transport::modem));
        if (kind != HostLink68k::Kind::off && !profile->capabilities.modem && !HasCfModemSlot()) {
            error = string(profile->displayName) + " has no modem";
            return false;
        }
        return modemSyncLink.Open(kind, port, error, path);
    }

    // The serial port's mode: a host link, or modem for the snap-on modem on a device that has one.
    bool SetSerial(const string& mode, string& error) {
        if (mode == "modem" && frondCF::Modem::Active()) {
            error = "The CF modem owns the modem link.";
            return false;
        }
        if (mode != "off" && !profile->capabilities.serial) {
            error = "Transport is not qualified for this device.";
            return false;
        }
        if (mode == "keyboard") {
            if (!deviceProfileSerialKeyboard5(profile->deviceType)) {
                error = string(profile->displayName) + " takes no Palm Portable Keyboard";
                return false;
            }
            serialTransport->SetNetworkMode(false, false, error);
            serialLink.Close();
            serialTransport->SetKeyboardMode(true);
            UpdateSerialCable();
            return true;
        }
        serialTransport->SetKeyboardMode(false);
        ReleaseHostKeyboard();
        if (mode == "modem" || mode == "ppp") {
            if (mode == "modem" && !profile->capabilities.modem) {
                error = string(profile->displayName) + " has no modem";
                return false;
            }
            if (!serialTransport->SetNetworkMode(mode == "modem", mode == "ppp", error)) return false;
            serialLink.Close();
            UpdateSerialCable();
            SyncDTR();
            return true;
        }
        HostLink68k::Kind kind;
        uint16_t port;
        string path;
        if (!HostLink68k::Parse(mode, kind, port, &path)) {
            error = "use off, pty, tcp:PORT, unix:PATH, sync, modem, ppp or keyboard";
            return false;
        }
        serialTransport->SetNetworkMode(false, false, error);
        const bool opened = serialLink.Open(kind, port, error, path);
        UpdateSerialCable();
        return opened;
    }

    // The IR port's mode: a host link, phone for the core's mobile phone on a device that has one, or
    // printer for the core's IrDA printer. Palm OS before 3.3 has no IrCOMM, so it can't use the phone.
    bool SetInfrared(const string& mode, string& error) {
        if (mode != "off" && !profile->capabilities.infrared) {
            error = "Transport is not qualified for this device.";
            return false;
        }
        if (mode == "printer") {
            irTransport->SetPhoneMode(false, error);
            irTransport->SetPrinterMode(true);
            irLink.Close();
            return true;
        }
        if (mode == "sync") {
            if (!RomHasIrComm()) {
                error = "IR HotSync needs Palm OS 3.3 or later";
                return false;
            }
            irTransport->SetSyncMode(true);
            irLink.Close();
            return true;
        }
        if (mode == "phone") {
            if (!profile->capabilities.irPhone) {
                error = string(profile->displayName) + " has no infrared phone";
                return false;
            }
            if (!RomHasIrComm()) {
                error = "the infrared phone needs Palm OS 3.3 or later";
                return false;
            }
            if (!irTransport->SetPhoneMode(true, error)) return false;
            irLink.Close();
            return true;
        }
        HostLink68k::Kind kind;
        uint16_t port;
        string path;
        if (!HostLink68k::Parse(mode, kind, port, &path) || kind == HostLink68k::Kind::syncManager) {
            error = "use off, pty, tcp:PORT, unix:PATH, phone, printer or sync";
            return false;
        }
        irTransport->SetPhoneMode(false, error);
        irTransport->SetPrinterMode(false);
        irTransport->SetSyncMode(false);
        return irLink.Open(kind, port, error, path);
    }

    // Palm OS 3.3 or later in the running ROM.
    static bool RomHasIrComm() {
        const auto rom = gSession->GetRomImage();
        EmROMReader reader(rom.second, rom.first);
        if (!reader.Read()) return false;
        int major, minor, fix, stage, build;
        reader.Version(major, minor, fix, stage, build);
        return major > 3 || (major == 3 && minor >= 3);
    }

    string InfraredState() const {
        return irTransport->PeerMode() ? irTransport->Describe()
                                                                      : LinkState(irLink, irTransport->Host());
    }

    // The metadata to save now, with any call up on the modem or the infrared phone.
    SessionMetadata Saving() const {
        SessionMetadata saving = metadata;
        saving.modemCall = serialTransport->SavedCall();
        saving.phoneCall = irTransport->SavedCall();
        if (usbWifi.hasMac()) saving.wifiMac = usbWifi.mac();
        saving.wifiAdapter.clear();
        if (usbPort == "wifi") saving.wifiAdapter = pendingWifi ? *pendingWifi : usbWifi.adapter.save();
        saving.wifiBus.reset();
        if (usbPort == "wifi") saving.wifiBus = pendingWifi ? pendingWifiBus : optional(usbWifi.adapter.bus());
        saving.printerBus.reset();
        if (usbPort == "printer") saving.printerBus = pendingPrinter ? *pendingPrinter : usbPrinter.printer.bus();
        if (moduleWifi.hasMac()) saving.moduleMac = moduleWifi.mac();
        saving.moduleAdapter.clear();
        saving.moduleBus.reset();
        if (moduleOn && moduleWifi.attached()) {
            saving.moduleAdapter = pendingModule ? *pendingModule : moduleWifi.adapter.save();
            saving.moduleBus = pendingModule ? pendingModuleBus : optional(moduleWifi.adapter.bus());
        }
        return saving;
    }

    // A new modem, or one after a load, takes the guest's DTR as it is now.
    void SyncDTR() {
        serialTransport->SyncDTR(EmHAL::GetDTR(0));
    }

    string SerialState() const {
        if (serialTransport->DirectMode() || serialTransport->KeyboardMode()) return serialTransport->Describe();
        return serialTransport->ModemMode() ? ModemState() : LinkState(serialLink, serialTransport->Host());
    }

    // modem idle|dialling|online SPEED, then "; hotsync " and the HotSync link while it's on.
    string ModemState() const {
        const string modem = serialTransport->Describe();
        return modemSyncLink.GetKind() == HostLink68k::Kind::off ? modem : modem + "; hotsync " + modemSyncLink.Describe();
    }

    // Host bytes in and out, and the transports following the guest's line drivers.
    // The printer and the Wi-Fi adapter connect 50 ms after the external port is powered or they're
    // plugged in, like the module below, so a wake's port scans settle before they enumerate and a
    // swap leaves the port empty long enough for the ROM to see the old device go.
    UsbPrinterRuntime usbPrinter{50000000};
    UsbWifiRuntime usbWifi{0,50000000};
    // The external USB port's one device: off, printer or wifi. Kept across loads and resets.
    string usbPort="off";
    // A loaded session's adapter state, put back when the adapter is next plugged in.
    optional<vector<uint8_t>> pendingWifi;
    optional<UsbPrism2Adapter::Bus> pendingWifiBus;
    // A loaded session's printer bus state, the same way.
    optional<UsbRawPrinter::Bus> pendingPrinter;
    // The Dana Wireless's built-in Wi-Fi module on root port 1, and whether its radio is on (network-mode
    // wireless or disabled). Kept across loads and resets; the module's state from a loaded session
    // waits in pendingModule the same way.
    // The module connects 50 ms after it's powered or plugged in again, a power-up within USB's
    // 100 ms attach limit that puts its enumeration between the ROM's polls.
    UsbWifiRuntime moduleWifi{1,50000000};
    bool moduleOn=true;
    optional<vector<uint8_t>> pendingModule;
    optional<UsbPrism2Adapter::Bus> pendingModuleBus;
    UsbHostBridge usbBridge;
    unique_ptr<UsbDanaPort> usbDana;
    UsbHostHooks usbHooks;
    bool usbCable=false;
    string usbDebugMode="off";
    // The USB cradle's host endpoint, kept across loads and resets.
    string usbCradleMode="off", usbError;
    // The bank owner calls this before disposing even the first register bank.
    int usbDisposeHandler=EmBankRegs::onBeforeDispose.AddHandler([this] { StopUsb(usbCradleMode!="off"); });
    // keepLink leaves the cradle's host endpoint open so a load restarts it on the same PTY path.
    void StopUsb(bool keepLink=false) {
        if(keepLink) usbBridge.Suspend(); else usbBridge.Stop();
        usbHooks={};
        usbDana.reset();
        usbCable=false;
    }
    void UpdateSerialCable() {
        const bool attached = frondLab::Current().serialOnline &&
                              (serialLink.GetKind() != HostLink68k::Kind::off || serialTransport->DirectMode());
        const auto deviceType = profile->deviceType;
        if (deviceTypeIsClieVenice5(deviceType)) {
            auto* venice = dynamic_cast<EmRegsVzPegVenice*>(EmBankRegs::GetSubBank(0xfffff900, 2));
            if (venice) venice->SetSerialCable(attached);
        } else if (deviceTypeIsClieGroupA5(deviceType)) {
            auto* chip = EmBankRegs::GetSubBank(0xfffff900, 2);
            const bool modemAttached = serialTransport->ModemMode();
            if (auto* clie = dynamic_cast<EmSonyVzClie<EmRegsVZ>*>(chip))
                clie->SetSerialCable(attached, modemAttached);
            if (auto* clie = dynamic_cast<EmSonyVzClie<EmRegsVZNoScreen>*>(chip))
                clie->SetSerialCable(attached, modemAttached);
        } else if (deviceTypeIsLego5(deviceType)) {
            auto* visor = dynamic_cast<EmRegsEZVisor*>(EmBankRegs::GetSubBank(0xfffff900, 2));
            if (visor) visor->SetSerialCradle(attached);
        } else if (deviceTypeIsVzVisor5(deviceType)) {
            auto* visor = dynamic_cast<EmRegsVZVisor*>(EmBankRegs::GetSubBank(0xfffff900, 2));
            if (visor) visor->SetSerialCradle(attached);
        } else if (deviceType == deviceTypeTreo90 || deviceTypeIsTreoGsm5(deviceType)) {
            auto* treo = dynamic_cast<EmRegsVZTreo*>(EmBankRegs::GetSubBank(0xfffff900, 2));
            if (treo) treo->SetSerialCradle(attached);
        }
    }
    void RestoreUsb() {
        UpdateSerialCable();
        if(UsbCradle()) {
            // A load or a failed load disposed the chip: the bridge starts again on the new one.
            string error;
            if(!StartUsbCradle(usbCradleMode,error)) cerr << "usb: error " << error << endl;
            return;
        }
        if(!deviceTypeIsDana5(profile->deviceType)) return;
        if(usbPort!="off") { string result; UsbPortControl(usbPort,result,true); }
        if(moduleOn) { string result; ModuleControl(true,result,true); }
        string error;
        if(!StartUsbDebug(usbDebugMode,error)) cerr << "usb-debug: error " << error << endl;
    }
    bool PrinterControl(const string& action,const string& argument,string& result) {
        if(!deviceTypeIsDana5(profile->deviceType)) { result="Printer runtime requires Dana.";return false; }
        if(action=="attach") {
            // attach on is usb-port printer; off only unplugs the printer.
            if(argument=="off") { if(usbPort=="printer" && !UsbPortControl("off",result)) return false; }
            else if(argument=="on") { if(!UsbPortControl("printer",result)) return false; }
            else {result="Use attach on|off.";return false;}
            result=usbPrinter.status();return true;
        }
        return usbPrinter.command(action,argument,result);
    }
    // usb-port off|printer|wifi: the one device on the Dana's external USB port.
    // The device already there stays plugged in unless force (plug in again after a load or reset).
    bool UsbPortControl(const string& choice,string& result,bool force=false) {
        if(!deviceTypeIsDana5(profile->deviceType)) { result="This device has no USB host port.";return false; }
        if(choice!="off" && choice!="printer" && choice!="wifi") { result="Use off, printer or wifi.";return false; }
        if(choice=="wifi" && !profile->capabilities.usbWifi) { result="This device's Wi-Fi is built in; use network-mode.";return false; }
        if(!force && choice==usbPort) { result=UsbPortState(); return true; }
        auto* dc=Isp();
        if(choice!="off" && !dc) { result="Dana controller unavailable.";return false; }
        if(choice!="printer") usbPrinter.detach();
        if(choice!="wifi") usbWifi.detach();
        if(choice=="printer") {
            usbPrinter.attach(*dc);
            if(pendingPrinter) { usbPrinter.printer.setBus(*pendingPrinter); pendingPrinter.reset(); }
        }
        if(choice=="wifi") {
            usbWifi.attach(*dc);
            if(pendingWifi) { usbWifi.adapter.load(pendingWifi->data(),pendingWifi->size()); pendingWifi.reset(); }
            if(pendingWifiBus) { usbWifi.adapter.setBus(*pendingWifiBus); pendingWifiBus.reset(); }
        }
        usbPort=choice;
        result=UsbPortState();
        return true;
    }
    // "off", "printer" and the printer's status, or "wifi" and the adapter's.
    string UsbPortState() const {
        if(usbPort=="printer") return "printer "+usbPrinter.status();
        if(usbPort=="wifi") return "wifi "+usbWifi.status();
        return "off";
    }
    // The built-in Wi-Fi module's radio on or off. It's on the bus while the board powers it (PK0).
    // The module already there stays unless force (plug in again after a load or reset).
    bool ModuleControl(bool on,string& result,bool force=false) {
        if(!profile->capabilities.builtInWifi) { result="This device has no built-in Wi-Fi.";return false; }
        if(!force && on==moduleOn && on==moduleWifi.attached()) { result=ModuleState(); return true; }
        auto* dc=Isp();
        if(on && !dc) { result="Dana controller unavailable.";return false; }
        moduleWifi.detach();
        if(on) {
            moduleWifi.attach(*dc);
            if(pendingModule) { moduleWifi.adapter.load(pendingModule->data(),pendingModule->size()); pendingModule.reset(); }
            if(pendingModuleBus) { moduleWifi.adapter.setBus(*pendingModuleBus); pendingModuleBus.reset(); }
        }
        moduleOn=on;
        result=ModuleState();
        return true;
    }
    // "off", or the module's power, link, address and counts.
    string ModuleState() const { return moduleOn && moduleWifi.attached() ? moduleWifi.status() : "off"; }
    // The network mode as the T|X names it: wireless while a Wi-Fi adapter is the port's device or
    // the built-in module's radio is on.
    string NetworkState() const {
        if (const auto* board = TungstenW()) return board->PacketDataConnected() ? "wireless" : "disabled";
        if (const auto* phone = TreoPhone(); phone && phone->PacketDataConnected()) return "wireless";
        if(profile->capabilities.builtInWifi) return moduleOn ? "wireless" : "disabled";
        return usbPort=="wifi" ? "wireless" : "disabled";
    }
    EmRegsISPDana* Isp() const { return dynamic_cast<EmRegsISPDana*>(EmBankRegs::GetSubBank(0x1f000000,2)); }
    // The device a session was saved with on the external port.
    static string SessionUsbDevice(const SessionMetadata& m) { return !m.wifiAdapter.empty() ? "wifi" : m.printerBus ? "printer" : "off"; }
    // A session's MAC and device state. The device stays connected through the load only if the port
    // still has the same one; slirp starts again, so host connections drop.
    void UsbSessionLoaded(const SessionMetadata& loaded) {
        if(loaded.wifiMac) usbWifi.setMac(*loaded.wifiMac);
        if(loaded.moduleMac) moduleWifi.setMac(*loaded.moduleMac);
        pendingWifi.reset(); pendingWifiBus.reset(); pendingPrinter.reset();
        pendingModule.reset(); pendingModuleBus.reset();
        usbWifi.sessionLoaded();
        moduleWifi.sessionLoaded();
        if(!deviceTypeIsDana5(profile->deviceType)) return;
        // The module stays connected through the load when the session had its radio on too.
        if(profile->capabilities.builtInWifi) {
            if(moduleOn && !loaded.moduleAdapter.empty()) { pendingModule=loaded.moduleAdapter; pendingModuleBus=loaded.moduleBus; }
            else if(auto* dc=Isp()) dc->DropLoadedPort(1);
        }
        const string device=SessionUsbDevice(loaded);
        if(device!=usbPort) { if(auto* dc=Isp()) dc->DropLoadedPort(0); return; }
        if(device=="wifi") { pendingWifi=loaded.wifiAdapter; pendingWifiBus=loaded.wifiBus; }
        if(device=="printer") pendingPrinter=loaded.printerBus;
    }
    uint64_t UsbTime() const { return uint64_t(guestSeconds*1000000000.0); }
    void ServiceUsb() {
        usbBridge.Service();
        if(!gDebugger.IsStopped()) { usbWifi.poll(); moduleWifi.poll(); usbPrinter.poll(); }
        if(!gDebugger.IsStopped() && usbHooks.tick) usbHooks.tick(usbHooks.context,UsbTime());
        for(auto& m:usbBridge.TakeMessages()) cerr << m << endl;
    }
    void UsbReplaced() {
        if(usbHooks.replaced) usbHooks.replaced(usbHooks.context);
    }
    EmRegsVzPegModena* ModenaBoard() const {
        return dynamic_cast<EmRegsVzPegModena*>(EmBankRegs::GetSubBank(0xfffff900, 2));
    }
    // The PDIUSBD12 for this machine's USB cradle.
    EmRegsUsbD12* D12Cradle() const {
        if(!profile->capabilities.usb) return nullptr;
        emuptr address = 0x10400000;
        if (deviceTypeIsClieVenice5(profile->deviceType) || deviceTypeIsClieGroupA5(profile->deviceType))
            address = 0x10900000;
        if (profile->deviceType == deviceTypeM125 || profile->deviceType == deviceTypePalmI705) address = 0x1f000000;
        switch (profile->deviceType) {
            case deviceTypeAcerS11: address = 0x1f000000; break;
            case deviceTypeClieS300: address = 0x10300000; break;
            case deviceTypeClieS320:
            case deviceTypeClieS360: address = 0x11000000; break;
            case deviceTypeVisor:
            case deviceTypeVisorDeluxe: address = 0x10e00000; break;
            case deviceTypeVisorPrism: address = 0x10800000; break;
            case deviceTypeVisorPlatinum:
            case deviceTypeVisorEdge:
            case deviceTypeVisorNeo:
            case deviceTypeVisorPro:
            case deviceTypeTreo180:
            case deviceTypeTreo180g:
            case deviceTypeTreo270: address = 0x11000000; break;
            default: break;
        }
        return dynamic_cast<EmRegsUsbD12*>(EmBankRegs::GetSubBank(address, 4));
    }
    EmRegsMediaQ11xx* MediaQCradle() const {
        if (!profile->capabilities.usb ||
            (profile->deviceType != deviceTypeM130 && profile->deviceType != deviceTypeM520))
            return nullptr;
        return dynamic_cast<EmRegsMediaQ11xx*>(EmBankRegs::GetSubBank(MMIO_BASE, 4));
    }
    EmRegsTreoUsb* TreoCradle() const {
        if (profile->deviceType != deviceTypeTreo90) return nullptr;
        return dynamic_cast<EmRegsTreoUsb*>(EmBankRegs::GetSubBank(EmRegsTreoUsb::Base, 2));
    }
    UsbDevicePort UsbCradle() const {
        if (auto* treo = TreoCradle()) return treo->Port();
        if (auto* mediaq = MediaQCradle()) return mediaq->UsbPort();
        if (auto* d12 = D12Cradle()) return d12->Port();
        return {};
    }
    void SetUsbCradleCable(bool attached) {
        usbCable = attached;
        if (auto* treo = TreoCradle()) treo->SetCable(attached);
        else if (auto* mediaq = MediaQCradle()) mediaq->SetUsbCable(attached);
        else if (auto* d12 = D12Cradle()) d12->SetCable(attached);
    }
    // usb-mode: the cradle cable to a host PTY, TCP or Unix socket for pilot-link; off unplugs it.
    bool StartUsbCradle(const string& mode,string& error) {
        if(!UsbCradle()) { error="This device has no USB cradle.";return false; }
        UsbHostBridge::Config config;
        if(!HostSerial::Parse(mode,config)) { error="Use off, pty, tcp:PORT, unix:PATH or sync.";return false; }
        StopUsb(config.kind!=HostSerial::Kind::off && HostSerial::Format(config)==usbCradleMode);
        usbCradleMode="off";
        usbError.clear();
        if(!usbBridge.Start(UsbHostBridge::Backend{
            [this] { return UsbCradle(); },
            [this](bool attached) { SetUsbCradleCable(attached); },
            [this] { return usbCable; }, [] { return false; },
            [] { return gDebugger.IsStopped(); }, [this] { return UsbTime(); },
            [] {}, [this](const UsbHostHooks* hooks) { usbHooks=hooks?*hooks:UsbHostHooks{}; }
        },config,error)) {
            StopUsb();
            usbError=error;
            return false;
        }
        usbCradleMode=HostSerial::Format(usbBridge.GetConfig());
        return true;
    }
    // The cradle's HotSync button, pressed and let go.
    void PressHotSync() {
        gSession->QueueButtonEvent(ButtonEvent(ButtonEvent::Button::cradle, ButtonEvent::Type::press));
        gSession->QueueButtonEvent(ButtonEvent(ButtonEvent::Button::cradle, ButtonEvent::Type::release));
    }
    static string SyncState() {
        auto& manager = frondSync::SyncManager::Get();
        const auto profile = manager.Options().profile;
        return manager.Status().Describe() + (profile.empty() ? "" : "; profile " + profile);
    }
    string UsbDescription() const {
        const string state=usbBridge.Describe();
        return state=="off" && !usbError.empty() ? "off "+usbError : state;
    }
    bool StartUsbDebug(const string& mode,string& error) {
        if(!deviceTypeIsDana5(profile->deviceType)) { error="USB debug role requires Dana.";return false; }
        UsbHostBridge::Config config;
        if(!HostSerial::Parse(mode,config)) { error="Invalid USB debug transport.";return false; }
        if(config.kind!=HostSerial::Kind::off && config.kind!=HostSerial::Kind::tcp) {
            error="USB debug role supports localhost TCP only.";return false;
        }
        StopUsb();
        usbDebugMode="off";
        if(config.kind==HostSerial::Kind::off) return true;
        auto* dc=dynamic_cast<EmRegsISPDana*>(EmBankRegs::GetSubBank(0x1f000000,2));
        if(!dc) { error="Dana controller unavailable.";return false; }
        usbDana=make_unique<UsbDanaPort>(*dc);
        if(!usbBridge.Start(UsbHostBridge::Backend{
            [this] { return usbDana->Port(); },
            [this](bool attached) { usbCable=attached;usbDana->SetCable(attached); },
            [this] { return usbCable; }, [] { return false; },
            [] { return gDebugger.IsStopped(); }, [this] { return UsbTime(); },
            [] {}, [this](const UsbHostHooks* hooks) { usbHooks=hooks?*hooks:UsbHostHooks{}; }
        },config,error)) {
            StopUsb();
            return false;
        }
        usbDebugMode=HostSerial::Format(usbBridge.GetConfig());
        return true;
    }
    void ServiceLinks() {
        if (hostCamera.CurrentMode() != HostCamera::Mode::pattern && !gSession->IsPowerOn()) hostCamera.Disarm();
        if (auto* slot = Springboard()) slot->Service(UsbTime());
        if (frondCF::Modem::Active()) {
            modemSyncLink.Poll();
            ModemTransport68k::PumpHotSync(frondCF::Modem::Sync(), modemSyncLink, cfPeerSeen);
        }
        if (serialLink.GetKind() == HostLink68k::Kind::off && irLink.GetKind() == HostLink68k::Kind::off &&
            !serialTransport->ModemMode() && !serialTransport->DirectMode() && !serialTransport->KeyboardMode() &&
            !irTransport->PeerMode())
            return;
        const bool on = gSession->IsPowerOn();
        irLink.SetAsleep(!on);
        serialLink.Poll();
        irLink.Poll();
        if (!frondCF::Modem::Active()) modemSyncLink.Poll();
        serialTransport->Service(on && EmHAL::GetLineDriverState(kUARTSerial));
        irTransport->Service(on && EmHAL::GetLineDriverState(kUARTIR));
    }

    string LinkState(const HostLink68k& link, const HostTransport68k& transport) const {
        return link.Describe() + (link.GetKind() == HostLink68k::Kind::off ? ""
                                  : string(", port ") + (transport.IsOpen() ? "open" : "closed") +
                                        ", rx " + to_string(link.Received()) + " tx " + to_string(link.Sent()));
    }

    bool OpenWav() {
        if (!options.audioOutput) return true;
        if (wav.Open(*options.audioOutput)) return wavOpen = true;
        cerr << "cannot write audio output " << *options.audioOutput << endl;
        return false;
    }

    // SDL audio for the window; without a device the tones still go to --audio-output.
    void OpenAudio() {
        if (audio) return;
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            cerr << "no audio: " << SDL_GetError() << endl;
            return;
        }
        SDL_AudioSpec want{}, have{};
        want.freq = Piezo68k::kRate;
        want.format = AUDIO_S16SYS;
        want.channels = 1;
        want.samples = uint16_t(options.audioPeriod);
        audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        if (!audio) {
            cerr << "no audio device: " << SDL_GetError() << endl;
            return;
        }
        SDL_PauseAudioDevice(audio, 0);
    }

    void BindBoardAudio() {
        if (auto* handEra = HandEra()) {
            handEra->pullMicrophone = [this](unsigned rate) { return PullMicrophone(rate); };
            handEra->onPcmSample = [this](uint64 cycle, int16 sample) { piezo.ChangePcm(cycle, sample); };
            handEra->RestoreAudioOutput(gSession->GetSystemCycles());
        }
        auto* sound = EmRegsFMSound::Active();
        if (!sound) return;
        sound->onSample = [this](uint64 cycle, int16 sample, bool fm) { piezo.ChangePcm(cycle, sample, fm); };
        sound->SetTrace(pa1Trace);
        sound->RestoreOutput(gSession->GetSystemCycles());
    }

    EmRegsVZAtlantiC* TungstenW() const {
        return profile->deviceType == deviceTypePalmTungstenW
            ? dynamic_cast<EmRegsVZAtlantiC*>(EmBankRegs::GetSubBank(0xfffff000, 2)) : nullptr;
    }

    EmRegsSZLP168* LegendP168() const {
        return profile->deviceType == deviceTypeLegendP168
            ? dynamic_cast<EmRegsSZLP168*>(EmBankRegs::GetSubBank(0xfffff000, 2)) : nullptr;
    }

    EmRegsSzClie* SzClie() const {
        return deviceTypeIsClieSz5(profile->deviceType)
            ? dynamic_cast<EmRegsSzClie*>(EmBankRegs::GetSubBank(0xfffff000, 2)) : nullptr;
    }

    EmRegsSzRedwood* Redwood() const {
        if (!deviceTypeIsClieRedwood5(profile->deviceType)) return nullptr;
        return dynamic_cast<EmRegsSzRedwood*>(EmBankRegs::GetSubBank(0xfffff000, 2));
    }

    void SetRedwoodSwivel(EmRegsSzRedwood& board, bool rotated) {
        if (rotated == board.Swivelled()) return;
        ReleaseInput();
        board.SetSwivelled(rotated);
        RefreshControlLayout();
    }

    static uint16 RedwoodHostKey(SDL_Scancode scan) {
        if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z)
            return 'a' + scan - SDL_SCANCODE_A;
        switch (scan) {
            case SDL_SCANCODE_BACKSPACE: return '\b';
            case SDL_SCANCODE_TAB: return '\t';
            case SDL_SCANCODE_RETURN: return '\r';
            case SDL_SCANCODE_SPACE: return ' ';
            case SDL_SCANCODE_COMMA: return ',';
            case SDL_SCANCODE_PERIOD: return '.';
            case SDL_SCANCODE_SEMICOLON: return ';';
            case SDL_SCANCODE_LEFT: return 0x1c;
            case SDL_SCANCODE_RIGHT: return 0x1d;
            case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0xf001;
            case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0xf004;
            case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0xf040;
            default: return 0;
        }
    }

    bool ApplyRedwoodHostKey(const SDL_Keysym& symbol, bool down, bool repeat) {
        const auto scan = symbol.scancode;
        const auto value = RedwoodHostKey(scan);
        const int index = EmRegsSzRedwood::KeyboardIndex(value);
        if (index < 0) return false;

        // SDL delivers printable text after the host layout and input method have handled it.
        const bool guestShortcut = (symbol.mod & (KMOD_CTRL | KMOD_LALT)) && !(symbol.mod & KMOD_MODE);
        if (down && value >= ' ' && value < 0x7f && !guestShortcut) return true;
        if (!repeat && redwoodHostHeld[scan] != down) {
            redwoodHostHeld[scan] = down;
            Key(redwoodKey(index / 7, index % 7), down);
        }
        return true;
    }

    EmRegsVzPegN700C* ClieN7xx() const {
        return deviceTypeIsClieN7xx5(profile->deviceType)
            ? dynamic_cast<EmRegsVzPegN700C*>(EmBankRegs::GetSubBank(0xfffff000, 2)) : nullptr;
    }

    optional<bool> HoldState() const {
        if (const auto* clie = ClieN7xx()) return clie->Hold();
        if (const auto* clie = SzClie()) return clie->Hold();
        if (const auto* legend = LegendP168()) return legend->Hold();
        return nullopt;
    }

    bool SetHold(bool on) {
        if (auto* clie = ClieN7xx()) clie->SetHold(on);
        else if (auto* clie = SzClie()) clie->SetHold(on);
        else if (auto* legend = LegendP168()) legend->SetHold(on);
        else return false;
        return true;
    }

    EmRegsVZHandEra330* HandEra() const {
        return profile->deviceType == deviceTypeHandEra330
            ? dynamic_cast<EmRegsVZHandEra330*>(EmBankRegs::GetSubBank(0xfffff000, 2)) : nullptr;
    }

    EmRegsAcerDSP* AcerDsp() const {
        return profile->deviceType == deviceTypeAcerS11
            ? dynamic_cast<EmRegsAcerDSP*>(EmBankRegs::GetSubBank(EmRegsAcerDSP::Base, 2)) : nullptr;
    }

    // The piezo's samples since the last slice, to the WAV file and the audio device. The
    // device queue is kept between 40 and 250 ms; samples past that are dropped.
    void Sound() {
        const bool toDevice = soundOn && audio && !hidden;
        auto* slot = Springboard();
        auto* miniJam = slot ? slot->MiniJam() : nullptr;
        auto* acerDsp = AcerDsp();
        const bool acerMusic = acerDsp && acerDsp->Playing();
        auto* sonyDsp = EmRegsSonyDSP::Active();
        const bool sonyMusic = sonyDsp && sonyDsp->Playing();
        auto* legend = LegendP168();
        const bool legendMusic = legend && legend->Playing();
        const bool music = miniJam && miniJam->Playing();
        auto* phone = TreoPhone();
        const bool call = phone && phone->CallVoiceActive();
        if (!call) callVoice.Reset();
        // A call runs its voice exchange in guest time with sound off too, so the uplink keeps going.
        if (!wavOpen && !toDevice && !music && !acerMusic && !sonyMusic && !legendMusic && !call)
            return piezo.Render(gSession->GetSystemCycles(), gSession->GetClocksPerSecond(), nullptr);
        const bool playing = piezo.Playing() || music || acerMusic || sonyMusic || legendMusic || call;
        samples.clear();
        piezo.Render(gSession->GetSystemCycles(), gSession->GetClocksPerSecond(), &samples);
        if (music) miniJam->Mix(samples);
        if (acerMusic) acerDsp->Mix(samples, Piezo68k::kRate);
        if (sonyMusic) sonyDsp->Mix(samples);
        if (legendMusic) legend->Mix(samples, Piezo68k::kRate);
        if (call) {
            callVoice.Mix(samples.data(), samples.size(),
                          [this] { return PullMicrophone(frondRadio::CallVoice::voiceRate); },
                          [&](int16_t sample) { return phone->ExchangeCallVoice(sample); });
        }
        if (wavOpen) wav.Write(samples);
        if (!toDevice || samples.empty()) return;
        const uint32_t queued = SDL_GetQueuedAudioSize(audio) / 2;
        if (!playing && !piezo.Playing() && queued == 0) return;
        if (queued > Piezo68k::kRate / 4) return;
        if (queued < Piezo68k::kRate / 50) {
            const vector<int16_t> lead(Piezo68k::kRate / 25 - queued, 0);
            SDL_QueueAudio(audio, lead.data(), uint32_t(lead.size() * 2));
        }
        SDL_QueueAudio(audio, samples.data(), uint32_t(samples.size() * 2));
    }

    void SetSound(bool on) {
        soundOn = on && profile->capabilities.sound;
        if (soundOn && window) OpenAudio();
        if (!on && audio) SDL_ClearQueuedAudio(audio);
    }

    string SoundState() const {
        char text[128];
        snprintf(text, sizeof(text), "%s, %s, tones %llu, last %.1f Hz", soundOn ? "on" : "off",
                 audio ? "device open" : "no device", static_cast<unsigned long long>(piezo.Changes()),
                 piezo.LastFrequency());
        return text;
    }

    uint64_t GuestMs() const { return uint64_t(guestSeconds * 1000); }

    void SetSpeed(Speed value) {
        speed = value;
        // Dana's ROM samples Power during boot. At higher speeds it can miss the held key.
        danaResetAtOriginal = deviceTypeIsDana5(profile->deviceType) && gSession->HoldingHardResetKey();
        const double factor = speed.kind == Speed::Kind::uncapped ? kUncappedFactor : speed.Multiplier();
        gSession->SetClockFactor(danaResetAtOriginal ? 1.0 : factor);
    }

    void ResetGuest(EmSession::ResetType type) {
        StopMotor();
        if (type == EmSession::ResetType::hard)
            if (auto* gateway = PalmNetGateway()) gateway->SetMailCursor({});
        ReleaseInput();
        UsbReplaced();
        irTransport->DeviceReset();
        hostCamera.Disarm();
        applications.reset();
        gSession->Reset(type);
        if (deviceTypeIsDana5(profile->deviceType)) SetSpeed(speed);
        piezo.Restart(gSession->GetSystemCycles());
    }

    // Measured over about a second of wall time; one cycle is one 68000 clock.
    void UpdateSpeed(double wallMs) {
        if (wallMs - speedMark.first < 1000) return;
        const double cycles = double(gSession->GetSystemCycles()) - speedMark.second;
        measuredHz = cycles / ((wallMs - speedMark.first) / 1000);
        speedMark = {wallMs, double(gSession->GetSystemCycles())};
    }

    string SpeedState() const {
        char text[160];
        const double limit = gSession->GetClocksPerSecond();
        snprintf(text, sizeof(text), "%.2f MHz, limit %.2f MHz, %u%%, %s", measuredHz / 1e6, limit / 1e6,
                 limit > 0 ? unsigned(100 * measuredHz / limit + 0.5) : 0u,
                 speed.Name().c_str());
        return text;
    }

    bool ReplaceReplay(Replay replacement) {
        if(deviceTypeIsDana5(profile->deviceType)) {
            if(!danaInput.ReleaseSource(DanaSource5::replay,
                [](const auto& batch) { return EmHAL::DispatchDanaInput(batch); })) return false;
        } else ReleaseInput();
        replay=std::move(replacement); return true;
    }

    bool LoadReplay(const string& path) {
        string error;
        Replay replacement;
        if (!replacement.Load(path, lcd.Width(), InputHeight(), error, deviceTypeIsDana5(profile->deviceType),
                                  IsHandspringTreoKeyboard())) {
            cerr << error << endl;
            cout << error << endl;
            return false;
        }
        if(!ReplaceReplay(std::move(replacement))) {
            cout << "input replay refused: keyboard busy" << endl; return false;
        }
        return true;
    }

    void DispatchReplay() {
        replay.Dispatch(GuestMs(), [&](const Replay::Event& event) {
            switch (event.kind) {
                case Replay::Kind::penDown: gSession->QueuePenEvent(PenEvent::down(event.x, event.y)); break;
                case Replay::Kind::penUp: gSession->QueuePenEvent(PenEvent::up()); break;
                case Replay::Kind::keyDown:
                case Replay::Kind::keyUp:
                    if(event.dana) return DanaKey(DanaSource5::replay,*event.dana,event.kind==Replay::Kind::keyDown);
                    Key(event.key, event.kind == Replay::Kind::keyDown); break;
                case Replay::Kind::measureStart:
                    if (!measureWindow) measureWindow = {guestSeconds, Clock::now()};
                    break;
                case Replay::Kind::snapshot: {
                    bool blank = false;
                    if (!SaveFrame(event.path, blank)) cerr << "cannot capture replay snapshot: " << event.path << endl;
                    else if (blank) cout << "replay snapshot lcd-off, saved a black frame: " << event.path << endl;
                    break;
                }
            }
            return true;
        });
    }

    bool DanaKey(DanaSource5 source,DanaScan5 scan,bool down) {
        return deviceTypeIsDana5(profile->deviceType) && danaInput.Key(source,scan,down,
            [](const auto& batch) { return EmHAL::DispatchDanaInput(batch); });
    }
    bool DanaText(const string& text) {
        return deviceTypeIsDana5(profile->deviceType) && danaInput.Text(text,
            [](const auto& batch) { return EmHAL::DispatchDanaInput(batch); });
    }

    string DanaInputCommand(const string& command,const string& argument) {
        if(!deviceTypeIsDana5(profile->deviceType)) return "unsupported-device";
        if(command=="dana-text") {
            if(!DanaInput5::TextTransitions(argument)) return "unsupported-text";
            return DanaText(argument)?"accepted":"busy";
        }
        auto scan=DanaScan5::Named(argument);
        if(!scan) return "unsupported-key";
        return DanaKey(DanaSource5::console,*scan,command=="dana-down")?"accepted":"busy";
    }

    // A host key on the Palm Portable Keyboard, with Fn held around keys from its Fn layer. A code
    // held by two host keys (both Ctrl keys) goes up with the last. False for keys it hasn't got.
    bool HostKeyboardKey(SDL_Scancode scan, bool down) {
        const auto key = portableKeyboardKey(scan);
        if (!key || size_t(scan) >= hostKeyboardHeld.size()) return false;
        if (hostKeyboardHeld[scan] == down) return true;
        hostKeyboardHeld[scan] = down;
        auto hold = [this](uint8_t code, bool on) {
            if (on ? ++hostKeyboardCodes[code] == 1 : hostKeyboardCodes[code] > 0 && --hostKeyboardCodes[code] == 0)
                serialTransport->KeyboardKey(code, on);
        };
        if (down && key.fn) hold(frondKeyboard::PortableKeyboard::kFn, true);
        hold(uint8_t(key.code), down);
        if (!down && key.fn) hold(frondKeyboard::PortableKeyboard::kFn, false);
        return true;
    }
    // Lets go of every host key on the keyboard.
    void ReleaseHostKeyboard() {
        for (size_t scan = 0; scan < hostKeyboardHeld.size(); ++scan)
            if (hostKeyboardHeld[scan]) HostKeyboardKey(SDL_Scancode(scan), false);
        hostKeyboardCodes.fill(0);
    }

    bool TungstenWHostKey(const SDL_Keysym& symbol, bool down, bool repeat) {
        const auto scan = symbol.scancode;
        const auto key = tungstenWHostKey(scan);
        tungstenWMatrixText = '\0';
        if (key == keyInvalid) return false;
        const char plain = tungstenWPlainText(scan);
        if (down && plain) {
            // Shifted and remapped text comes from SDL. A plain matrix key also generates SDL
            // text, which the text handler consumes once.
            if (symbol.sym != plain || (symbol.mod & (KMOD_SHIFT | KMOD_CAPS | KMOD_CTRL | KMOD_ALT | KMOD_GUI)))
                return true;
            tungstenWMatrixText = plain;
        }
        if (!repeat && tungstenWHostHeld[scan] != down) {
            tungstenWHostHeld[scan] = down;
            Key(key, down);
        }
        return true;
    }

    // Every source of a key (mouse, keyboard, fingers) goes through here; the key is pressed by the
    // first holder and released by the last.
    void Key(KeyId key, bool down) {
        if (profile->deviceType == deviceTypePalmTungstenW) {
            switch (key) {
                case keyIdSelect: key = tungstenWKey(7); break;
                case keyIdHome: key = tungstenWKey(27); break;
                case keyIdLeft: key = tungstenWKey(45); break;
                case keyIdRight: key = tungstenWKey(46); break;
                default: break;
            }
        }
        if(deviceTypeIsDana5(profile->deviceType)) {
            if(auto scan=danaForLegacyKey(key)) {
                if(down)FlushDanaHost();
                DanaKey(DanaSource5::screen,*scan,down);
            }
            return;
        }
        if (key == keyIdRedwoodSwivel) {
            if (auto* board = Redwood(); board && down) SetRedwoodSwivel(*board, !board->Swivelled());
            return;
        }
        if (key == keyIdCameraRotate) {
            if (auto* board = Redwood(); board && redwoodCamera && down)
                board->SetCameraReversed(!board->CameraReversed());
            return;
        }
        // Tapping the drawn Treo lid opens or closes it; the guest only sees the lid switch.
        if (key == keyIdLid) {
            if (auto* phone = TreoPhone(); phone && down) phone->SetLidOpen(!phone->LidOpen());
            return;
        }
        if (down ? !keyHolds.Press(key) : !keyHolds.Release(key)) return;
        SetKey(key, down);
    }

    void SetKey(KeyId key, bool down) {
        if (key >= tungstenWKey(0) && key < tungstenWKey(tungstenWKeyCount)) {
            if (auto* board = TungstenW()) {
                board->SetKeyboardKey(key - tungstenWKey(0), down);
                if (down) pressed |= deviceKeyBit(key);
                else pressed &= ~deviceKeyBit(key);
            }
            return;
        }
        if (auto* board = Redwood()) {
            if (key == keyIdCapture) {
                if (redwoodCamera) board->SetCaptureButton(down);
                return;
            }
            if (key >= redwoodKey(0, 0) && key <= redwoodKey(5, 6)) {
                if (!board->Swivelled()) board->SetKeyboardKey(key - redwoodKey(0, 0), down);
                if (down && !board->Swivelled()) pressed |= deviceKeyBit(key);
                else pressed &= ~deviceKeyBit(key);
                return;
            }
        }
        if (IsHandspringTreoKeyboard() &&
            key >= treoKey(0) && key < treoKey(treoKeyCount)) {
            SetTreoKey(key, down);
            return;
        }
        if (key == keyIdHold) {
            if (down) SetHold(!HoldState().value_or(false));
            return;
        }
        if (key == keyIdAntenna && !deviceTypeIsPalmVII5(profile->deviceType)) return;
        const auto button = buttonForKey(key);
        if (!button) return;
        gSession->QueueButtonEvent(ButtonEvent(*button, down ? ButtonEvent::Type::press : ButtonEvent::Type::release));
        if (down) pressed |= deviceKeyBit(key);
        else pressed &= ~deviceKeyBit(key);
    }

    // The LCD as a PNG; black with the LCD off, as the ARM runner does.
    bool SaveFrame(const string& path, bool& blank) {
        blank = !lcd.Update();
        vector<uint8_t> black;
        const void* pixels = lcd.Pixels();
        if (blank) {
            black.assign(lcd.Width() * lcd.Height() * 4, 0);
            for (size_t i = 3; i < black.size(); i += 4) black[i] = 0xff;
            pixels = black.data();
        }
        SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormatFrom(const_cast<void*>(pixels), lcd.Width(),
                                                                  lcd.Height(), 32, lcd.Width() * 4,
                                                                  SDL_PIXELFORMAT_RGBA32);
        if (!surface) return false;
        const bool saved = IMG_SavePNG(surface, path.c_str()) == 0;
        SDL_FreeSurface(surface);
        return saved;
    }

    // The whole window as drawn: LCD, silkscreen and button bar.
    bool SaveWindow(const string& path) {
        if (!renderer) return false;
        Draw(false);
        // Reads are relative to the viewport, so read the whole output.
        SDL_RenderSetScale(renderer, 1, 1);
        SDL_RenderSetViewport(renderer, nullptr);
        int width = 0, height = 0;
        if (SDL_GetRendererOutputSize(renderer, &width, &height) != 0) return false;
        SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_RGBA32);
        if (!surface) return false;
        const bool saved = SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_RGBA32, surface->pixels,
                                                surface->pitch) == 0 &&
                           IMG_SavePNG(surface, path.c_str()) == 0;
        SDL_FreeSurface(surface);
        SDL_RenderPresent(renderer);
        return saved;
    }

    int Finish() {
        if (desktop) {
            serialTransport->SetPalmNetGateway(nullptr);
            EmPatchMgr::EnablePalmNetSecurity(false);
        }
        // A save still writing finishes before the core stops.
        if (pendingSave) FinishSave();
        if (wavOpen && !wav.Close()) {
            cerr << "failed to write audio output" << endl;
            return 1;
        }
        wavOpen = false;
        if (options.framebufferOutput) {
            bool blank = false;
            if (!SaveFrame(*options.framebufferOutput, blank)) {
                cerr << "failed to save framebuffer: " << SDL_GetError() << endl;
                return 1;
            }
            if (blank) cout << "framebuffer output with the LCD off, saved a black frame" << endl;
        }
        return 0;
    }

    // Console commands, one per line; arguments may be quoted.
    void Command(const string& line) {
        istringstream words(line);
        string command;
        if (!(words >> command)) return;
        string requested;
        auto position=words.tellg();
        words >> quoted(requested); words.clear(); words.seekg(position);
        if (auto refusal=peripheralRefusal68k(*profile,command,requested); !refusal.empty())
            return void(cout << "unsupported: " << refusal << endl);
        auto argument = [&](string& value) { return bool(words >> quoted(value)) && !value.empty(); };
        string path;
        if (command == "cf-modem") {
            string arg;
            getline(words >> ws, arg);
            const auto reply = CfModem(arg);
            return void(cout << "cf-modem: " << (reply.ok ? "" : "error: ") << reply.message << endl);
        }
        if (cfTestMode && (command.rfind("sd-",0)==0 || command.rfind("sd2-",0)==0 ||
            command == "load-session" || command == "import-portable"))
            return void(cout << "Card and session changes are unavailable during a CF modem test." << endl);
        if (command.rfind("sd-",0)==0 || command.rfind("sd2-",0)==0) {
            string args; getline(words,args);
            const bool second=command.rfind("sd2-",0)==0;
            const auto begin=args.find_first_not_of(" ");
            args=begin==string::npos ? "" : args.substr(begin);
            cout << "card: " << runtimeCards.Command(second,command.substr(second?4:3),args) << endl;
        } else if (command == "camera-mode" || command == "camera-state") {
            string mode;
            getline(words >> ws, mode);
            cout << "camera: " << CameraControl(command, mode).message << endl;
        } else if (command.rfind("springboard-", 0) == 0) {
            string argument;
            getline(words >> ws, argument);
            cout << "springboard: " << SpringboardControl(command, argument).message << endl;
        } else if (command.rfind("ms-",0)==0 && runtimeCards.StickSlot()) {
            string args; getline(words,args);
            const auto begin=args.find_first_not_of(" ");
            args=begin==string::npos ? "" : args.substr(begin);
            cout << "card: " << runtimeCards.StickCommand(command.substr(3),args) << endl;
        } else if(command=="dana-view"||command=="dana-view-state") {
            if(!deviceTypeIsDana5(profile->deviceType))return void(cout<<"unsupported: Dana view"<<endl);
            if(command=="dana-view") {
                string value,error,extra;
                if(!(words>>quoted(value))||(words>>extra)||!SetDanaView(value,error))
                    return void(cout<<"Dana view refused: "<<error<<endl);
            }
            cout<<DanaViewDescription()<<endl;
        } else if (command == "dana-down" || command == "dana-up" || command == "dana-text") {
            string value,extra;
            if(!(words >> quoted(value)) || (words >> extra)) return void(cout << "input refused: argument" << endl);
            const auto result=DanaInputCommand(command,value);
            cout << (result=="accepted"?"input accepted":"input refused: "+result) << endl;
        } else if (command == "quit") {
            ReleaseInput();
            quit = true;
        } else if (command == "export-portable" || command == "copy-session" || command == "duplicate-session") {
            if(!runtimeCards.Slots()) return void(cout << "unsupported: This command is for independent cards." << endl);
            if(!argument(path)) return void(cout << "usage: " << command << " <new-folder>" << endl);
            const auto result=savePortable(path,*profile,metadata);
            cout << (result==PortablePublication::durable?"wrote portable folder ":
                result==PortablePublication::publishedUncertain?"portable export error: output published, durability uncertain ":
                "portable export refused: new folder and managed media required ") << path << endl;
        } else if (command == "peek-session") {
            if(!argument(path)) return;
            vector<uint8_t> data; string folder; CheckedSession checked; RuntimeCards::Pair pair;
            string error=readSessionInput(path,data,folder)?checkSession(data,profile->name,checked,folder):"cannot read session";
            if(error.empty()) error=runtimeCards.Stage(checked.manifest,pair,cardFolderOf(path));
            if(error.empty()) error=checkCardState(checked,pair);
            if(!error.empty()) cout << "peek refused: " << error << endl;
            else cout << "session media: " << bool(pair.card[0])+bool(pair.card[1]) << " SD cards; slots SD0="
                      << (pair.card[0]?(pair.inserted[0]?"inserted":"ejected"):"empty") << " SD2="
                      << (pair.card[1]?(pair.inserted[1]?"inserted":"ejected"):"empty") << endl;
        } else if (command == "save-session") {
            hostCamera.Disarm();
            if (!argument(path)) return void(cout << "usage: save-session <file>" << endl);
            vector<uint8_t> data;
            if (!serializeSession(*profile, Saving(), data) || !writeFile(path, data.data(), data.size()))
                cout << "failed to save session" << endl;
            else
                cout << "wrote session to " << path << (runtimeCards.HasCards()?" (linked external SD backings; not portable)":"") << endl;
        } else if (command == "load-session" || command == "import-portable") {
            if (!argument(path)) return void(cout << "usage: load-session <file>" << endl);
            LoadSession(path);
        } else if (command == "reset" || command == "reset-hard" || command == "reset-noext") {
            ResetGuest(command == "reset"        ? EmSession::ResetType::soft
                       : command == "reset-hard" ? EmSession::ResetType::hard
                                                 : EmSession::ResetType::noext);
            cout << command << " done" << endl;
        } else if (command == "input-replay") {
            if (!argument(path)) return void(cout << "usage: input-replay <file>" << endl);
            if (LoadReplay(path)) cout << "input replay loaded" << endl;
        } else if (command == "snapshot") {
            if (!argument(path)) return void(cout << "usage: snapshot <file>" << endl);
            bool blank = false;
            if (!SaveFrame(path, blank)) cout << "snapshot failed" << endl;
            else cout << (blank ? "snapshot lcd-off: " : "snapshot saved: ") << path << endl;
        } else if (command == "window-snapshot") {
            if (!argument(path)) return void(cout << "usage: window-snapshot <file>" << endl);
            cout << (SaveWindow(path) ? "window snapshot saved: " : "window snapshot failed: ") << path << endl;
        } else if (command == "hidden") {
            // For tests: the state SDL's background event sets on Android.
            string value;
            if (words >> value) {
                if (value != "on" && value != "off") return void(cout << "usage: hidden [on|off]" << endl);
                hidden = value == "on";
                if (hidden) ReleaseInput();
            }
            cout << "hidden: " << (hidden ? "on" : "off") << endl;
        } else if (command == "cycles") {
            cout << "cycles: " << gSession->GetSystemCycles() << endl;
        } else if (command == "guest-seconds") {
            // Guest time run since this process started, for tests that wait in guest time.
            cout << "guest-seconds: " << std::fixed << std::setprecision(6) << guestSeconds << std::defaultfloat << endl;
        } else if (command == "audio-on" || command == "audio-off") {
            SetSound(command == "audio-on");
            cout << "sound: " << SoundState() << endl;
        } else if (command == "sound-state") {
            cout << "sound: " << SoundState() << endl;
        } else if (command == "irprinter") {
            string action,argument,result;words >> action;getline(words >> ws,argument);
            bool ok=irTransport->PrinterControl().Command(irTransport->Printer(),action,argument,result);
            cout << "irprinter: " << (ok?"":"error ") << result << endl;
        } else if (command == "printer") {
            string action,argument,result;words >> action;getline(words >> ws,argument);
            bool ok=PrinterControl(action,argument,result);
            cout << "printer: " << (ok?"":"error ") << result << endl;
        } else if (command == "usb-port") {
            string choice,result;
            if(!(words >> choice)) { cout << "usb-port: " << (deviceTypeIsDana5(profile->deviceType) ? UsbPortState() : "off") << endl; return; }
            bool ok=UsbPortControl(choice,result);
            cout << "usb-port: " << (ok?"":"error ") << result << endl;
        } else if (command == "wifi-module") {
            string choice,result;
            if(!(words >> choice)) { cout << "wifi-module: " << ModuleState() << endl; return; }
            if(choice!="on" && choice!="off") { cout << "wifi-module: error Use on or off." << endl; return; }
            bool ok=ModuleControl(choice=="on",result);
            cout << "wifi-module: " << (ok?"":"error ") << result << endl;
        } else if (command == "usb-mode") {
            string mode,error;
            if(!(words >> mode)) return void(cout << "usage: usb-mode off|pty|tcp:PORT|unix:PATH" << endl);
            if(!StartUsbCradle(mode,error)) cout << "usb: error " << error << endl;
            else cout << "usb: " << usbBridge.Describe() << endl;
        } else if (command == "usb-state") {
            cout << "usb: " << (UsbCradle() ? UsbDescription() : string("off")) << endl;
        } else if (command == "lcd-vcom") {
            auto* board = ModenaBoard();
            if (profile->deviceType == deviceTypeClieSJ22 && board)
                cout << "lcd-vcom: " << unsigned(board->LcdVcom()) << endl;
            else
                cout << "lcd-vcom: unavailable" << endl;
        } else if (command == "usb-debug-mode") {
            string mode,error;words >> mode;
            if(!StartUsbDebug(mode,error)) cout << "usb-debug: error " << error << endl;
            else cout << "usb-debug: " << usbBridge.Describe() << endl;
        } else if (command == "serial-mode" || command == "irda-mode") {
            const bool serial = command == "serial-mode";
            string mode, error;
            if (!(words >> mode))
                return void(cout << "usage: " << command << " off|pty|tcp:PORT|unix:PATH" << (serial ? "|sync|modem|ppp|keyboard" : "|phone|printer|sync") << endl);
            if (serial ? !SetSerial(mode, error) : !SetInfrared(mode, error))
                return void(cout << (serial ? "serial: " : "infrared: ") << "error " << error << endl);
            cout << (serial ? "serial: " + SerialState() : "infrared: " + InfraredState()) << endl;
        } else if (command == "treo-key-down" || command == "treo-key-up") {
            string key;
            words >> key;
            auto* treo = TreoKeyboard();
            if (key.size() != 1 || !treo || !treo->SetKeyboardKey(key[0], command == "treo-key-down"))
                cout << "treo-key: unavailable" << endl;
            else cout << "treo-key: " << key << endl;
        } else if (command == "mic-tone") {
            // A sine tone as the phone's microphone, for checks without a capture device: mic-tone HZ, or off.
            string value;
            words >> value;
            const double hz = value == "off" ? 0 : atof(value.c_str());
            if (value != "off" && hz <= 0) cout << "usage: mic-tone HZ|off" << endl;
            else if (!profile->capabilities.microphone) cout << "mic-tone: unavailable" << endl;
            else {
                micToneHz = hz;
                micTonePhase = 0;
                auto* phone = TreoPhone();
                cout << "mic-tone: " << (hz ? value + " Hz" : "off") << ", call "
                     << (phone && phone->CallVoiceActive() ? "active" : "idle") << endl;
            }
        } else if (command == "call-audio-state") {
            auto* phone = TreoPhone();
            cout << "call-audio: " << (phone && phone->CallVoiceActive() ? "active" : "idle") << endl;
        } else if (command == "treo-lid") {
            string state;
            words >> state;
            auto* treo = dynamic_cast<EmRegsVZTreo*>(EmBankRegs::GetSubBank(0xfffff900, 2));
            if (state != "open" && state != "closed") cout << "usage: treo-lid open|closed" << endl;
            else if (!treo || !treo->SetLidOpen(state == "open")) cout << "treo-lid: unavailable" << endl;
            else cout << "treo-lid: " << state << endl;
        } else if (command == "serial-state") {
            cout << "serial: " << SerialState() << endl;
        } else if (command == "modem-sync") {
            string mode, error;
            if (!(words >> mode)) return void(cout << "usage: modem-sync off|pty|tcp:PORT|unix:PATH|sync" << endl);
            if (!SetModemSync(mode, error)) return void(cout << "modem-sync: error " << error << endl);
            cout << "modem-sync: " << modemSyncLink.Describe() << endl;
        } else if (command == "irda-state") {
            cout << "infrared: " << InfraredState() << endl;
        } else if (command == "irda-stats") {
            cout << "infrared: " << (irTransport->PeerMode() ? irTransport->Stats() : "off") << endl;
        } else if (command == "keyboard-down" || command == "keyboard-up") {
            // The Palm Portable Keyboard key for a host key by SDL scancode name, quoted if it has a space.
            string name;
            words >> std::ws;
            if (words.peek() == '"') { words.get(); std::getline(words, name, '"'); }
            else words >> name;
            const auto scan = SDL_GetScancodeFromName(name.c_str());
            if (!serialTransport->KeyboardMode()) return void(cout << "keyboard: detached" << endl);
            if (!portableKeyboardKey(scan)) return void(cout << "keyboard: no key " << name << endl);
            HostKeyboardKey(scan, command == "keyboard-down");
            cout << "keyboard: " << serialTransport->Describe().substr(9) << endl;
        } else if (command == "keyboard-type") {
            // Types the rest of the line on the Palm Portable Keyboard, 10 keys a second; \n is Enter.
            string text;
            words >> std::ws;
            std::getline(words, text);
            for (size_t at = 0; (at = text.find("\\n", at)) != string::npos;) text.replace(at, 2, "\n");
            if (!serialTransport->KeyboardMode()) return void(cout << "keyboard: detached" << endl);
            if (!serialTransport->Typist().Type(text)) return void(cout << "keyboard: no key for a character" << endl);
            cout << "keyboard: typing" << endl;
        } else if (command == "keyboard-state") {
            cout << "keyboard: " << (serialTransport->KeyboardMode() ? serialTransport->Describe().substr(9) : string("detached"))
                 << (serialTransport->Typist().Busy() ? " typing" : "") << endl;
        } else if (command == "hotsync") {
            // The cradle's HotSync button, pressed and let go.
            gSession->QueueButtonEvent(ButtonEvent(ButtonEvent::Button::cradle, ButtonEvent::Type::press));
            gSession->QueueButtonEvent(ButtonEvent(ButtonEvent::Button::cradle, ButtonEvent::Type::release));
            cout << "hotsync: pressed" << endl;
        } else if (command == "gdb-start") {
            // gdb-start [port]: the GDB stub on 127.0.0.1, 2159 by default.
            string text;
            long port = 2159;
            if (words >> text) {
                char* end = nullptr;
                port = strtol(text.c_str(), &end, 10);
                if (*end || port < 1 || port > 65535) return void(cout << "usage: gdb-start [port]" << endl);
            }
            StartGdb(uint16_t(port));
            if (gdb) cout << "gdb: " << GdbState() << " on 127.0.0.1:" << port << endl;
        } else if (command == "gdb-stop") {
            if (gdb) gdb->Stop();
            gdb.reset();
            gDebugger.SetBreakMode(Debugger::BreakMode::all);
            cout << "gdb: off" << endl;
        } else if (command == "gdb-state") {
            cout << "gdb: " << GdbState() << endl;
        } else if (command == "gdb-app") {
            // gdb-app <ELF or COFF> [database]: relocates the app's symbols to where its code is.
            string name;
            if (!argument(path)) return void(cout << "usage: gdb-app <executable> [database]" << endl);
            if (!gdb) return void(cout << "gdb: start the stub first" << endl);
            const bool named = argument(name);
            vector<uint8_t> data;
            if (!readFile(path, data)) return void(cout << "gdb: cannot read " << path << endl);
            debug_support::SetApp(data.data(), data.size(), named ? name.c_str() : nullptr, *gdb, gDebugger);
            cout << "gdb-app: done" << endl;
        } else if (command == "backlight-state") {
            cout << "backlight: " << (gSession->IsPowerOn() && EmHAL::GetLCDBacklightOn() ? "on" : "off") << endl;
        } else if (command == "speed-state") {
            cout << "speed: " << SpeedState() << endl;
        } else if (command == "hardware-lab") {
            string condition;
            if (!argument(condition) || !SetHardwareTest(condition))
                return void(cout << "Invalid or unavailable hardware test." << endl);
            cout << "hardware-lab: " << condition << endl;
        } else if (command == "network-state") {
            cout << "network: " << NetworkState() << endl;
        } else if (command == "battery" || command == "battery-state") {
            string spec;
            getline(words, spec);
            string error;
            if (command == "battery" && !SetBattery(spec, error)) return void(cout << "battery refused: " << error << endl);
            cout << "battery: " << BatteryState() << endl;
        } else if (command == "bus-wait") {
            // Wait states per byte/word bus cycle, from the chip selects as the guest set them.
            const EmAddressBank& rom = EmMemGetBank(EmBankROM::GetMemoryStart());
            const EmAddressBank& ram = EmMemGetBank(0);
            cout << "bus wait: rom " << int(rom.waitByte) << "/" << int(rom.waitWord) << ", ram "
                 << int(ram.waitByte) << "/" << int(ram.waitWord);
            // SDRAM waits by page instead (EmBusTiming.h): CAS latency, continuous page mode,
            // the address bits within a row and the bank address bits (255 for none).
            if (ram.sdram) {
                const EmSdramTiming& sdram = EmSdram::Get();
                cout << ", sdram cl " << (sdram.szCas ? unsigned(sdram.szCas) : sdram.casLatency2 ? 2u : 1u) << " cpm " << int(sdram.continuousPage)
                     << " page " << int(sdram.pageShift) << " bank " << int(sdram.bankHigh) << "/"
                     << int(sdram.bankLow);
            }
            cout << endl;
        } else if (command == "bus-timing") {
            // LCD DMA and DRAM refresh as the guest programmed them, in system clocks.
            const EmBusSteal& steal = EmBusTiming::Get();
            cout << "bus timing: lcd line " << steal.lcdLineClocks << " dma "
                 << (steal.lcdPeriod ? uint64(steal.lcdDmaClocks) * steal.lcdLineClocks / steal.lcdPeriod : 0)
                 << ", refresh period " << steal.refreshPeriod << " hold " << steal.refreshClocks
                 << ", lcd transfer every " << steal.lcdPeriod << endl;
            // The LCD frame rate those give: the line times LYMAX + 1 lines.
            const uint16 lines = profile->board == DeviceBoard5::sz328 ? EmMemGet16(0xfffe0804) & 0x1ff :
                                                                        EmMemGet16(0xfffffa0a) + 1;
            if (lines && steal.lcdLineClocks) {
                char frame[64];
                snprintf(frame, sizeof(frame), "lcd frame: %.1f Hz",
                         double(EmHAL::GetSystemClockFrequency()) / (double(steal.lcdLineClocks) * lines));
                cout << frame << endl;
            }
            if (profile->board == DeviceBoard5::sz328) {
                char regs[160];
                snprintf(regs, sizeof(regs), "bus registers sz: pllcr %04x cscr %04x csa %04x cse %04x "
                         "csctrl1 %04x sdctle %08x lcd size %04x panel %04x/%04x",
                         EmMemGet16(0xfffff200), EmMemGet16(0xfffff20c), EmMemGet16(0xfffff110),
                         EmMemGet16(0xfffff190), EmMemGet16(0xfffff18a), EmMemGet32(0xfffffc00),
                         EmMemGet16(0xfffe0804), EmMemGet16(0xfffe0812), EmMemGet16(0xfffe0814));
                return void(cout << regs << endl);
            }
            // The DragonBall registers it comes from (same addresses on the EZ and VZ, except LRRA:
            // 8 bits at $FA29 on the EZ, 10 bits at $FA28 on the VZ).
            const bool vz = gSession->GetDevice().Supports68VZ328();
            char regs[160];
            snprintf(regs, sizeof(regs),
                     "bus registers: pllcr %04x csd %04x drammc %04x dramc %04x lpicf %02x lpxcd %02x lckcon %02x "
                     "lrra %0*x lxmax %u lymax %u",
                     EmMemGet16(0xfffff200), EmMemGet16(0xfffff116), EmMemGet16(0xfffffc00), EmMemGet16(0xfffffc02),
                     EmMemGet8(0xfffffa20), EmMemGet8(0xfffffa25), EmMemGet8(0xfffffa27), vz ? 4 : 2,
                     vz ? EmMemGet16(0xfffffa28) : EmMemGet8(0xfffffa29), EmMemGet16(0xfffffa08),
                     EmMemGet16(0xfffffa0a));
            cout << regs << endl;
            if (vz) {
                // VZ only: SDRAM control, LCD DMA control, chip select A and CSCTRL1.
                snprintf(regs, sizeof(regs), "bus registers vz: sdctrl %04x dmacr %02x csa %04x csctrl1 %04x",
                         EmMemGet16(0xfffffc04), EmMemGet8(0xfffffa39), EmMemGet16(0xfffff110),
                         EmMemGet16(0xfffff10a));
                cout << regs << endl;
            }
        } else if (command == "speed") {
            string value;
            words >> value;
            if (value.empty()) return void(cout << "speed: " << speed.Name() << endl);
            Speed parsed;
            if (IsSpeed8x(value)) return void(cout << "usage: speed " << kSpeedChoices68k << " (" << kSpeed8x68k << ")" << endl);
            if (!ParseSpeed68k(value, parsed)) return void(cout << "usage: speed " << kSpeedChoices68k << endl);
            SetSpeed(parsed);
            cout << "speed: " << speed.Name() << endl;
        } else if (command == "display") {
            Display(words);
        } else if (command == "launch") {
            string name;
            if (!argument(name)) return void(cout << "usage: launch <app name>" << endl);
            Guest([name] {
                cout << (gSession->LaunchAppByName(name) ? "launch: started " : "launch: could not start ") << name
                     << endl;
            }, [name](const string& why) { cout << "launch: could not start " << name << ": " << why << endl; });
        } else if (command == "db-list") {
            // One line per RAM database: type, creator, attributes in hex and the name.
            Guest([] {
                DatabaseInfoList databases;
                if (!GetDatabases(databases, GetDatabaseFlags::kOnlyRamDatabases))
                    return void(cout << "db-list: Palm OS is not ready for the database list" << endl);
                for (const auto& database : databases) {
                    char fields[48];
                    snprintf(fields, sizeof(fields), "db: %s %s %04x ", fourCc(database.type).c_str(),
                             fourCc(database.creator).c_str(), unsigned(database.dbAttrs));
                    cout << fields << printable(database.dbName, sizeof(database.dbName)) << endl;
                }
                cout << "db-list: " << databases.size() << " RAM databases" << endl;
            }, [](const string& why) { cout << "db-list: " << why << endl; }, false);
        } else if (command == "db-export" || command == "db-export-all") {
            // A zip of the RAM databases, with the ROM ones too for db-export-all.
            if (!argument(path)) return void(cout << "usage: " << command << " <zip file>" << endl);
            const bool all = command == "db-export-all";
            Guest([path, all] {
                vector<uint8_t> archive;
                size_t count = 0, failed = 0;
                if (!backupDatabases(all, archive, count, failed))
                    return void(cout << "export failed: Palm OS couldn't list its databases" << endl);
                if (!writeFile(path, archive.data(), archive.size())) return void(cout << "export failed: cannot write " << path << endl);
                cout << "export written to " << path << ": " << count << " databases";
                if (failed) cout << ", " << failed << " failed";
                cout << endl;
            }, [](const string& why) { cout << "export failed: " << why << endl; });
        } else if (command == "db-export-db") {
            // One database by name as a PDB or PRC file.
            string name;
            if (!argument(name) || !argument(path)) return void(cout << "usage: db-export-db <name> <file>" << endl);
            Guest([name, path] {
                vector<uint8_t> data;
                if (const auto error = exportDatabase(name, data); !error.empty()) return void(cout << "export failed: " << error << endl);
                if (!writeFile(path, data.data(), data.size())) return void(cout << "export failed: cannot write " << path << endl);
                cout << "export written to " << path << ": " << data.size() << " bytes" << endl;
            }, [](const string& why) { cout << "export failed: " << why << endl; });
        } else if (command == "install") {
            if (!argument(path)) return void(cout << "usage: install <file>" << endl);
            vector<uint8_t> data;
            if (!readFile(path, data)) return void(cout << "unable to read " << path << endl);
            Guest([data = std::move(data)]() mutable {
                const auto result = installDatabase(data);
                cout << (result == DbInstaller::Result::success       ? "installation successful"
                         : result == DbInstaller::Result::needsReboot ? "installation successful, needs reset"
                                                                      : "installation failed")
                     << endl;
            }, [](const string& why) { cout << "installation failed: " << why << endl; });
        } else {
            cout << "unknown command: " << command << endl;
        }
    }

    void UpdateAttention() {
        const frondNotifications::HostNotifications notices(profile->deviceType);
        if (!notices.colours && !notices.motor()) return;
        ShowAttention({uint8_t(notices.colours ? EmHAL::GetLEDState() & notices.colours : 0),
                       notices.motor() && EmHAL::GetVibrateOn()});
    }

    void StopMotor() {
        if (attention.stopMotor()) ReportAttention(attention.Shown());
    }

    void ShowAttention(const AttentionState& current) {
        bool changed = false;
        const uint8_t previousColour = attention.Shown().ledColour;
        const auto nowUsec = chrono::duration_cast<chrono::microseconds>(Clock::now().time_since_epoch()).count();
        const auto& shown = attention.Update(current, nowUsec, changed);
        if (previousColour != shown.ledColour) controlsDirty = true;
        if (changed) ReportAttention(shown);
    }

    void ReportAttention(const AttentionState& shown) {
#ifdef __ANDROID__
        frondGuestAttentionChanged(shown.ledColour, shown.vibrate, shown.led);
#else
        if (desktop) desktop->Event("attention", shown.Describe());
#endif
    }

    frondRadio::palmNet::Gateway* PalmNetGateway() const {
        if (!deviceTypeHasMobitex5(profile->deviceType)) return nullptr;
        auto* chip = EmBankRegs::GetSubBank(0xfffff900, 2);
        if (auto* board = dynamic_cast<EmRegs328PalmVII*>(chip)) return &board->PalmNetGateway();
        if (auto* board = dynamic_cast<EmPalmVIIEZAntenna<EmRegsEZPalmVII>*>(chip))
            return &board->GetMobitexLink().PalmNetGateway();
        if (auto* board = dynamic_cast<EmPalmVIIEZAntenna<EmRegsEZPalmVIIx>*>(chip))
            return &board->GetMobitexLink().PalmNetGateway();
        if (auto* board = dynamic_cast<EmRegsVZPalmI705*>(chip))
            return &board->GetMobitexLink().PalmNetGateway();
        return nullptr;
    }

    struct PalmNetPage {
        uint64_t id;
        string html;
        string url;
        vector<string> pendingImages;
        vector<pair<string, frondRadio::palmNet::RgbaImage>> images;
        Clock::time_point finishBy;
        bool waitingForImage = false;
    };

    void PollPalmNet() {
        auto* gateway = PalmNetGateway();
        if (!gateway) return;
        gateway->PollHost(Clock::now());
        if (palmNetPage && !gateway->ResponseLimit(palmNetPage->id)) palmNetPage.reset();
        if (palmNetPage) {
            if (Clock::now() >= palmNetPage->finishBy) {
                FinishPalmNetPage(*gateway);
            } else if (!palmNetPage->waitingForImage && !palmNetPage->pendingImages.empty()) {
                palmNetPage->waitingForImage = true;
                desktop->Event("palm-net-fetch", to_string(palmNetPage->id) + "\n0\nIMAGE\n\n" +
                               palmNetPage->pendingImages.back());
            }
        }
        const auto request = gateway->TakeRequest();
        if (!request) return;
        if (const auto* mail = get_if<vector<uint8_t>>(&request->content)) {
            const string bytes(mail->begin(), mail->end());
            desktop->Event("palm-net-mail", to_string(request->id) + "\n" + DesktopChannel::Encode(bytes));
            return;
        }
        const auto& web = get<frondRadio::palmNet::WebRequest>(request->content);
        string form;
        if (web.form && !web.form->empty())
            form.assign(reinterpret_cast<const char*>(web.form->data()), web.form->size());
        desktop->Event("palm-net-fetch", to_string(request->id) + "\n" +
                       to_string(web.responseLimit) + "\n" + (web.form ? "POST" : "GET") + "\n" +
                       DesktopChannel::Encode(form) + "\n" + web.url);
    }

    Reply FinishPalmNetPage(frondRadio::palmNet::Gateway& gateway) {
        auto page = std::move(*palmNetPage);
        palmNetPage.reset();
        const auto limit = gateway.ResponseLimit(page.id);
        if (!limit) return {false, "palm-net", "The Palm.Net request has expired."};
        const auto image = [&](string_view url) -> std::optional<frondRadio::palmNet::RgbaImage> {
            for (auto& entry : page.images)
                if (entry.first == url) return entry.second;
            return {};
        };
        const auto cml = frondRadio::palmNet::HtmlToCml(page.html, page.url, image, *limit - 32);
        if (!cml) return {gateway.Error(page.id, "The page couldn't be converted."), "palm-net", {}};
        return {gateway.Complete(page.id, *cml, "application/cml"), "palm-net", {}};
    }

    Reply ReadPalmNetImage(frondRadio::palmNet::Gateway& gateway, const string& file) {
        auto& page = *palmNetPage;
        auto requestedUrl = std::move(page.pendingImages.back());
        page.pendingImages.pop_back();
        page.waitingForImage = false;
        vector<uint8_t> pixels;
        if (frondPosix::IsAbsolutePath(file) && file.find('\0') == string::npos &&
            readFile(file, pixels, 4 + 152 * 120 * 4) && pixels.size() >= 4) {
            const unsigned width = (unsigned(pixels[0]) << 8) | pixels[1];
            const unsigned height = (unsigned(pixels[2]) << 8) | pixels[3];
            if (width && height && width <= 152 && height <= 120 && pixels.size() == 4 + width * height * 4) {
                pixels.erase(pixels.begin(), pixels.begin() + 4);
                page.images.emplace_back(std::move(requestedUrl),
                                         frondRadio::palmNet::RgbaImage{width, height, std::move(pixels)});
            }
        }
        if (page.pendingImages.empty()) return FinishPalmNetPage(gateway);
        return {true, "palm-net", {}};
    }

    Reply PalmNetResponse(const string& argument, bool mail) {
        auto* gateway = PalmNetGateway();
        const auto separator = argument.find('\n');
        uint64_t id = 0;
        if (!gateway || separator == string::npos)
            return {false, "argument", "Palm.Net response requires a request ID."};
        const auto parsed = from_chars(argument.data(), argument.data() + separator, id);
        if (parsed.ec != errc{} || parsed.ptr != argument.data() + separator)
            return {false, "argument", "The Palm.Net request ID is invalid."};
        const auto limit = gateway->ResponseLimit(id);
        if (!limit) {
            if (mail) gateway->MailFinished(id);
            return {false, "palm-net", "The Palm.Net request has expired."};
        }

        if (mail) {
            const auto file = argument.substr(separator + 1);
            vector<uint8_t> reply;
            if (file == "error")
                return {gateway->Error(id, "The mailbox couldn't be opened."), "palm-net", {}};
            if (!frondPosix::IsAbsolutePath(file) || file.find('\0') != string::npos ||
                !readFile(file, reply, *limit + frondRadio::palmNet::multiMailCursorSize))
                return {gateway->Error(id, "The mailbox reply couldn't be read."), "palm-net", {}};
            return {gateway->CompleteMail(id, std::move(reply)), "palm-net", {}};
        }

        const auto details = argument.substr(separator + 1);
        const auto typeEnd = details.find('\n');
        const auto urlEnd = typeEnd == string::npos ? string::npos : details.find('\n', typeEnd + 1);
        const bool image = palmNetPage && palmNetPage->id == id && palmNetPage->waitingForImage;
        if (urlEnd == string::npos) {
            if (details != "error") return {false, "argument", "The Palm.Net response is incomplete."};
            if (image) return ReadPalmNetImage(*gateway, {});
            return {gateway->Error(id, "The web server couldn't be reached."), "palm-net", {}};
        }

        const auto kind = details.substr(0, typeEnd);
        const auto file = details.substr(urlEnd + 1);
        if (image) return ReadPalmNetImage(*gateway, kind == "image" ? file : string{});
        vector<uint8_t> body;
        if (!frondPosix::IsAbsolutePath(file) || file.find('\0') != string::npos ||
            !readFile(file, body, 1024 * 1024))
            return {gateway->Error(id, "The page couldn't be read."), "palm-net", {}};
        if (kind == "html") {
            const auto url = details.substr(typeEnd + 1, urlEnd - typeEnd - 1);
            string html(body.begin(), body.end());
            auto images = frondRadio::palmNet::HtmlImageUrls(html, url);
            const auto originOf = [](string_view value) {
                const auto schemeEnd = value.find("://");
                if (schemeEnd == string_view::npos) return string_view{};
                return value.substr(0, value.find_first_of("/?#", schemeEnd + 3));
            };
            const auto origin = originOf(url);
            images.erase(std::remove_if(images.begin(), images.end(), [&](const string& imageUrl) {
                return origin.empty() || originOf(imageUrl) != origin;
            }), images.end());
            std::reverse(images.begin(), images.end());
            palmNetPage = PalmNetPage{id, std::move(html), url, std::move(images), {},
                                     Clock::now() + chrono::seconds(4)};
            if (palmNetPage->pendingImages.empty()) return FinishPalmNetPage(*gateway);
            return {true, "palm-net", {}};
        }
        if (kind == "text") {
            const string text(body.begin(), body.end());
            body = frondRadio::palmNet::EncodeTextDocument("Palm.Net", text);
        } else if (kind != "cml") {
            return {gateway->Error(id, "The server returned an unsupported page."), "palm-net", {}};
        }
        return {gateway->Complete(id, body, "application/cml"), "palm-net", {}};
    }

    // Push state changes and wait for the quit reply before leaving.
    void PollDesktop() {
        PollPalmNet();
        if (Springboard() || redwoodCamera) StateChanged("camera", lastCamera, CameraFitted() ? hostCamera.State() : "unavailable");
        if (profile->capabilities.microphone) StateChanged("microphone", lastMicrophone, microphone.State());
        StateChanged("serial", lastSerial, SerialDescription());
        if (UsbCradle()) StateChanged("usb", lastUsb, UsbDescription());
        StateChanged("infrared", lastInfrared, InfraredDescription());
        if (syncUsbPending) {
            if (usbBridge.Host() && usbBridge.Host()->GetPhase() == UsbBusHost::Phase::running) {
                syncUsbPending = false;
                if (!syncUsbButtonPressed) PressHotSync();
            } else if (usbCable && !syncUsbButtonPressed &&
                       (TreoCradle() || deviceTypeIsLego5(profile->deviceType) ||
                        deviceTypeIsVzVisor5(profile->deviceType))) {
                PressHotSync();
                syncUsbButtonPressed = true;
            } else if (std::chrono::steady_clock::now() > syncUsbReadyBy) {
                syncUsbPending = false;
                desktop->Event("sync", "failed usb: USB didn't come up.");
            }
        }
        StateChanged("sync", lastSync, frondSync::SyncManager::Get().Status().Describe());
        // A save writing in the background answers when it's done; requests after it wait.
        if (pendingSave) {
            if (!saveJob.Finished()) {
                PollBusy();
                if (!quit && !desktop->Flush()) DesktopLost();
                return;
            }
            FinishSave();
        }
        DesktopChannel::Request request;
        // One request at a time: the next waits while one waits for the guest's event loop.
        if (guestCall || deferredDelete) {
            PollBusy();
            if (!quit && !desktop->Flush()) DesktopLost();
            return;
        }
        const bool held = heldRequest.has_value();
        if (held) {
            request = std::move(*heldRequest);
            heldRequest.reset();
        }
        switch (held ? DesktopChannel::Poll::request : desktop->Receive(request)) {
            case DesktopChannel::Poll::closed: return DesktopLost();
            case DesktopChannel::Poll::handled:
            case DesktopChannel::Poll::idle: break;
            case DesktopChannel::Poll::request: {
                // Window events queued before the request go first, so a focus loss lifts the pen
                // before a save.
                if (window) PollWindow();
                if (request.command == "save") {
                    if (!frondPosix::IsAbsolutePath(request.argument))
                        desktop->Reply(request.id, false, "argument", "An absolute file path is required.");
                    else if (!StartSave(request.argument, request.id))
                        desktop->Reply(request.id, false, "save", "Could not save device state.");
                    break;
                }
                if (ApplicationCommand(request.command)) {
                    auto refuse = [this, id = request.id](const string&) {
                        desktop->Reply(id, false, "busy", "Palm OS is busy.");
                    };
                    const bool wake = request.command != "applications-list";
                    if (profile->deviceType != deviceTypeIIIx || gSystemState.OSMajorVersion() < 3)
                        desktop->Reply(request.id, false, "unsupported", "Application management is unavailable.");
                    else if (ApplicationBusy(wake)) refuse({});
                    else Guest([this, request, refuse] {
                        if (ApplicationBusy()) return refuse({});
                        if (palmApps.Locked())
                            return desktop->Reply(request.id, false, "locked", "The handheld is locked.");
                        if (!palmApps.Ready()) return refuse({});
                        if (!applications) applications = make_unique<frondDevice::RunningApplications>(palmApps);
                        const auto result = frondDevice::applicationCommand(*applications, request.command, request.argument);
                        desktop->Reply(request.id, result.ok, result.code, result.message);
                    }, refuse, wake);
                    break;
                }
                // Before the UI is up the command itself answers not-ready.
                if ((GuestCommand(request.command) || (request.command == "sync-start" && request.argument == "network")) &&
                    gSystemState.IsUIInitialized()) {
                    Guest([this, request] {
                        Reply result;
                        try {
                            result = DesktopCommand(request.command, request.argument);
                        } catch (const exception& error) {
                            result = {false, "failed", error.what()};
                        }
                        // An application delete waiting for the launcher to quit answers later.
                        if (result.code == "pending") {
                            deferredDelete = DeferredDelete{request.id, guestSeconds + kGuestCallSeconds};
                            return;
                        }
                        desktop->Reply(request.id, result.ok, result.code, result.message);
                    }, [this, id = request.id](const string& why) {
                        if (why == kAsleep) desktop->Reply(id, false, "asleep", "The Palm is asleep. Turn it on and try again.");
                        else desktop->Reply(id, false, "not-ready", "Palm OS can't take the call now: " + why + ".");
                    }, request.command != "db-list" || request.argument == "wake");
                    break;
                }
                Reply result;
                try {
                    result = DesktopCommand(request.command, request.argument);
                } catch (const exception& error) {
                    result = {false, "failed", error.what()};
                }
                desktop->Reply(request.id, result.ok, result.code, result.message);
                break;
            }
        }
        if (!desktop->Flush()) DesktopLost();
        else if (desktopQuit && desktop->OutputEmpty()) quit = true;
    }

    // The socket closed. When the desktop went away without asking to quit, the session is saved
    // where its close would have saved it, between emulation steps like a save request. A host
    // call still waiting for the event loop is dropped.
    void DesktopLost() {
        quit = true;
        if (pendingSave) FinishSave();
        if (!options.saveOnDisconnect || desktopQuit || !desktop->Lost() || desktop->QuitPending()) return;
        vector<uint8_t> data;
        saveFailed = !serializeSession(*profile, Saving(), data) ||
                     !writeFile(*options.saveOnDisconnect, data.data(), data.size());
        if (saveFailed)
            cerr << "desktop: the launcher went away and the session could not be saved" << endl;
        else
            cout << "desktop: the launcher went away, session saved to " << *options.saveOnDisconnect << endl;
    }

    // Pushes a link's state when it changes; clients that never use the link never see it.
    void StateChanged(const char* name, string& last, const string& state) {
        if (state == last || (state == "off" && last.empty())) return;
        last = state;
        desktop->Event(name, state);
    }

    // "off", "off <error>" after a failed change, or "pty|tcp|unix <endpoint> connected|waiting".
    string SerialDescription() const {
        if (serialTransport->DirectMode() || serialTransport->KeyboardMode()) return serialTransport->Describe();
        return serialTransport->ModemMode() ? ModemState() : LinkDescription(serialLink, serialError);
    }

    string InfraredDescription() const {
        return irTransport->PeerMode() ? irTransport->Describe()
                                                                      : LinkDescription(irLink, infraredError);
    }

    static string LinkDescription(const HostLink68k& link, const string& error) {
        const auto state = link.Describe();
        return state == "off" && !error.empty() ? "off " + error : state;
    }

    // A save request: the snapshot here, then the session encoded and written on saveJob while the
    // guest runs. False when the snapshot failed and nothing was started.
    bool StartSave(const string& path, const string& id) {
        StopMotor();
        hostCamera.Disarm();
        // Tests: the whole save on this thread to FROND_SAVE_REFERENCE first, at the same instant,
        // to compare with what the background write gives.
        if (const char* reference = getenv("FROND_SAVE_REFERENCE")) {
            const auto synchronous = chrono::steady_clock::now();
            vector<uint8_t> data;
            const bool ok = serializeSession(*profile, Saving(), data) && writeFile(reference, data.data(), data.size());
            cerr << "save timing: synchronous reference " << (ok ? "" : "failed ") << saveTimingMs(synchronous) << " ms" << endl;
        }
        const auto started = chrono::steady_clock::now();
        auto save = make_unique<PendingSave>();
        if (!snapshotSession(*profile, Saving(), save->snapshot)) return false;
        save->path = path;
        save->id = id;
        save->started = started;
        save->guestCycles = gSession->GetSystemCycles();
        save->snapshotLinked = save->snapshot.linked;
        if (!options.workFolder.empty()) {
            std::error_code error;
            const auto folder = std::filesystem::canonical(options.workFolder, error);
            const auto saveFolder = std::filesystem::canonical(cardFolderOf(path), error);
            if (!error && folder == saveFolder) {
                if (auto* slot = Springboard(); slot && slot->HasCard()) {
                    save->springboardPath = (folder / "springboard.img").string();
                    save->springboard = slot->ExportFlash();
                }
            }
        }
        pendingSave = std::move(save);
        // The job reads and writes only *pendingSave, which nothing else touches until it finishes.
        auto* job = pendingSave.get();
        saveJob.Start([job] {
            const auto encoding = chrono::steady_clock::now();
            vector<uint8_t> data;
            job->ok = encodeSession(job->snapshot, data);
            job->snapshot = {};
            const auto writing = chrono::steady_clock::now();
            job->ok = job->ok && writeFile(job->path, data.data(), data.size());
            if (job->ok && !job->springboard.empty())
                job->springboardOk = writeFile(job->springboardPath, job->springboard.data(), job->springboard.size());
            job->springboard.clear();
            job->encodeMs = chrono::duration<double, milli>(writing - encoding).count();
            job->writeMs = saveTimingMs(writing);
        });
        pendingSave->blockedMs = saveTimingMs(started);
        return true;
    }
    // Waits for saveJob and answers.
    void FinishSave() {
        const auto waited = chrono::steady_clock::now();
        saveJob.Wait();
        const auto save = std::move(pendingSave);
        if (saveTimingWanted())
            cerr << "save timing: compress " << save->encodeMs << " ms, write " << save->writeMs << " ms; emulation thread "
                 << save->blockedMs + saveTimingMs(waited) << " ms (snapshot " << save->blockedMs << " ms, waited "
                 << saveTimingMs(waited) << " ms), whole save " << saveTimingMs(save->started) << " ms, guest cycles "
                 << save->guestCycles << " at snapshot, " << gSession->GetSystemCycles() << " when written" << endl;
        if (!save->ok) desktop->Reply(save->id, false, "save", "Could not save device state.");
        else if (!save->springboardOk)
            desktop->Reply(save->id, true, "saved", "Session saved. The separate Springboard image could not be written.");
        else desktop->Reply(save->id, true, "saved", save->snapshotLinked ? "Linked session saved. Keep both external SD backings and their generation files." : "Session saved.");
    }

    static Reply InstallReply(DbInstaller::Result result) {
        switch (result) {
            case DbInstaller::Result::success: return {true, "installed", "Application installed."};
            case DbInstaller::Result::needsReboot:
                return {true, "needs-reset", "Installed. Reset the Palm to finish installation."};
            case DbInstaller::Result::failureDbIsCorrupt: return {false, "corrupt", "The Palm database is corrupt."};
            case DbInstaller::Result::failureNotEnoughMemory:
                return {false, "memory", "The Palm does not have enough memory."};
            case DbInstaller::Result::failureDbIsOpen:
                return {false, "open", "Close this application on the Palm before replacing it."};
            case DbInstaller::Result::failedCouldNotOverwrite:
                return {false, "overwrite", "The existing database could not be replaced."};
            default: return {false, "install", "Application installation failed."};
        }
    }

    static Reply RestoreDatabases(const string& manifestPath) {
        vector<uint8_t> manifest;
        if (!readFile(manifestPath, manifest) || manifest.back() != '\0')
            return {false, "read", "Could not read the database restore list."};
        vector<string> paths;
        for (auto start = manifest.cbegin(); start != manifest.cend();) {
            const auto end = find(start, manifest.cend(), '\0');
            string path(start, end);
            if (!frondPosix::IsAbsolutePath(path))
                return {false, "argument", "An absolute database path is required."};
            paths.push_back(std::move(path));
            start = end + 1;
        }

        RestoreDatabaseMemory checkpoint;
        vector<string> notify;
        bool needsReset = false;
        for (const auto& path : paths) {
            const auto fail = [&](const string& message) -> Reply {
                const auto leaf = path.substr(path.find_last_of("/\\") + 1);
                return {false, "rolled-back", leaf + ": " + message + " No databases were restored."};
            };
            try {
                vector<uint8_t> data;
                if (!readFile(path, data)) return fail("Could not read the database.");
                auto name = installName(data);
                const auto result = DbInstaller(data.size(), data.data()).Install();
                const auto reply = InstallReply(result);
                if (!reply.ok) return fail(reply.message);
                if (result == DbInstaller::Result::needsReboot) needsReset = true;
                else notify.push_back(std::move(name));
            } catch (const exception& error) {
                return fail(error.what());
            }
        }
        checkpoint.Commit();
        for (const auto& name : notify) finishDatabaseInstall(name);
        return {true, needsReset ? "needs-reset" : "restored", to_string(paths.size())};
    }

    // The desktop commands that call into Palm OS, so run at the guest's event loop.
    static bool GuestCommand(const string& command) {
        return command == "install" || command == "restore-databases" || command == "export" || command == "export-db" || command == "db-list" ||
               command == "launch-app" || command == "delete-db";
    }

    static Reply DeleteReply(EmPalmOS::DeleteResult result) {
        switch (result) {
            case EmPalmOS::DeleteResult::deleted: return {true, "deleted", "Database deleted."};
            case EmPalmOS::DeleteResult::pending: return {false, "pending", ""};
            case EmPalmOS::DeleteResult::notReady:
                return {false, "not-ready", "Wait for Palm OS to reach a supported application boundary."};
            case EmPalmOS::DeleteResult::missing: return {false, "missing", "There is no Palm database with that name."};
            case EmPalmOS::DeleteResult::rom: return {false, "rom", "That database is in ROM and can't be deleted."};
            case EmPalmOS::DeleteResult::running: return {false, "running", "That application is running. Switch to another one first."};
            case EmPalmOS::DeleteResult::open: return {false, "open", "That database is open. Close its application first."};
            default: return {false, "delete", "The database could not be deleted."};
        }
    }

    // The same commands, codes and replies as the ARM runner's DesktopControl. What a IIIx doesn't
    // have answers "unsupported", or reports it absent for the state queries the desktop asks every
    // device.
    Reply DesktopCommand(const string& command, const string& argument) {
        if (command == "palm-net-response" || command == "palm-net-mail-response")
            return PalmNetResponse(argument, command == "palm-net-mail-response");
        if (command == "export-portable" || command == "copy-session" || command == "duplicate-session") {
            if (!runtimeCards.Slots())
                return {false, "unsupported", "This command is for independent cards."};
            if (!frondPosix::IsAbsolutePath(argument) || argument.find_first_of("\r\n") != string::npos || argument.find('\0') != string::npos)
                return {false, "argument", "An absolute new folder path is required."};
            const auto result = savePortable(argument, *profile, metadata);
            if (result == PortablePublication::durable)
                return {true, "portable", runtimeCards.Slots() > 1 ? "Portable folder saved with both card slots." :
                                                                   "Portable folder saved with its card."};
            if (result == PortablePublication::publishedUncertain)
                return {false, "durability-uncertain", "Output published, but its directory flush failed. Keep it and verify it before use."};
            return {false, "portable", "Portable export refused. A new folder and managed cards are required."};
        }
        if(command=="keyboard-grab") {
            if(argument!="on"&&argument!="off")return {false,"argument","Use on or off."};
            SetKeyboardGrab(argument=="on");
            return {true,"keyboard-grab",string(keyboardGrabWanted?"on":"off")+(keyboardGrabbed?" grabbed":"")};
        }
        if(command=="dana-view"||command=="dana-view-state") {
            if(!deviceTypeIsDana5(profile->deviceType))return {false,"unsupported","This device has no Dana view."};
            string error;
            if(command=="dana-view-state"&&!argument.empty())return {false,"argument","This command takes no argument."};
            if(command=="dana-view"&&!SetDanaView(argument,error))return {false,"argument",error};
            return {true,"dana-view",DanaViewDescription()};
        }
        if (command == "camera-mode" || command == "camera-state") return CameraControl(command, argument);
        if (command.rfind("springboard-", 0) == 0) return SpringboardControl(command, argument);
        if (command.rfind("ms-",0)==0 && runtimeCards.StickSlot()) {
            auto reply=runtimeCards.StickCommand(command.substr(3),argument);
            return {reply.rfind("error:",0)!=0,"card",reply};
        }
        if (command == "cf-modem") return CfModem(argument);
        if ((command.rfind("sd-",0)==0 || command.rfind("sd2-",0)==0) && runtimeCards.Slots()) {
            if (cfTestMode) return {false, "test-mode", "Card changes are unavailable during a CF modem test."};
            const bool second=command.rfind("sd2-",0)==0;
            auto reply=runtimeCards.Command(second,command.substr(second?4:3),argument);
            return {reply.rfind("error:",0)!=0,"card",reply};
        }
        if (auto refusal=peripheralRefusal68k(*profile,command,argument); !refusal.empty())
            return {false,"unsupported",refusal};
        static const char* const fileCommands[] = {"save", "install", "restore-databases", "export", "export-db", "input-replay"};
        static const char* const argumentCommands[] = {
            "launch-app",  "delete-db", "db-list", "serial-mode", "irda-mode", "display",   "hold",           "keyboard-attach",
            "keyboard-key", "network-mode", "hardware-lab", "wifi-security", "wifi-lab", "sound-mode", "speed", "microphone-mode", "usb-mode",
            "bluetooth-mode", "gdb-start", "usb-port", "printer", "irprinter", "battery", "sync-profile", "sync-start",
            "modem-sync", "rumble", "treo-lid", "swivel", "redwood-key", "camera-rotate", "camera-shutter", "tungsten-w-key"};
        const bool card = command.rfind("sd-", 0) == 0 || command.rfind("ms-", 0) == 0;
        if(command=="dana-down" || command=="dana-up" || command=="dana-text") {
            const auto result=DanaInputCommand(command,argument);
            return {result=="accepted",result,"Dana input: "+result};
        }
        if (command == "app-active") {
            // The desktop app is in front: controllers drive the device while it is or the window has focus.
            if (argument != "on" && argument != "off") return {false, "invalid", "Use on or off."};
            appActive = argument == "on";
            if (window) controllers.SetFocused(appActive || SDL_GetKeyboardFocus() == window,
                                               [this](KeyId key, bool down) { Key(key, down); });
            return {true, "app-active", argument};
        }
        if (command == "rumble") {
            if (argument != "on" && argument != "off") return {false, "argument", "Use on or off."};
            rumbleOff.store(argument == "off");
            return {true, "rumble", argument};
        }
        if (command == "controller-map") {
            // KEY:BUTTON,... or none; entries the device can't use are dropped.
            if (!window || !controllers.Listed()) return {false, "unsupported", "This device takes no game controller."};
            SetControllerMap(argument);
            return {true, "controller-map", controllers.Map().encode()};
        }
        bool fileCommand = false, takesArgument = card;
        for (const char* name : fileCommands) fileCommand = fileCommand || command == name;
        for (const char* name : argumentCommands) takesArgument = takesArgument || command == name;
        if (fileCommand && !frondPosix::IsAbsolutePath(argument))
            return {false, "argument", "An absolute file path is required."};
        if (!fileCommand && !takesArgument && !argument.empty())
            return {false, "argument", "This command takes no argument."};
        const bool ready = gSystemState.IsUIInitialized();
        const Reply notReady{false, "not-ready", "Wait for Palm OS to reach a supported application boundary."};

        if (command == "device-state") return {true, "device", profile->name};
        if (command == "window-id") {
            const string id = nativeWindowId(window);
            if (id.empty()) return {false, "unsupported", "The window is not an X11 window."};
            return {true, "window", id};
        }
        if (command == "window-show") {
            // The window started with --window-hidden and the desktop couldn't embed it.
            if (!window) return {false, "unsupported", "There is no window."};
            SDL_ShowWindow(window);
            return {true, "window", "shown"};
        }
        if (command == "guest-ready") {
            if (!ready) return {false, "not-ready", "Palm OS has not reached a supported application boundary."};
            return {true, "guest-ready", "Palm OS can accept application commands."};
        }
        if (command == "replay-state")
            return {true, replay.Finished() ? "finished" : "running", to_string(replay.LastEventMs())};
        if (command == "input-replay") {
            string error;
            Replay replacement;
            if (!replacement.Load(argument, lcd.Width(), InputHeight(), error, deviceTypeIsDana5(profile->deviceType),
                                  IsHandspringTreoKeyboard())) return {false, "replay", error};
            if(!ReplaceReplay(std::move(replacement))) return {false,"busy","Dana keyboard busy."};
            return {true, "loaded", "Input replay loaded."};
        }
        if (command == "save") {
            StopMotor();
            vector<uint8_t> data;
            if (!serializeSession(*profile, Saving(), data) || !writeFile(argument, data.data(), data.size()))
                return {false, "save", "Could not save device state."};
            return {true, "saved", runtimeCards.HasCards()?"Linked session saved. Keep both external SD backings and their generation files.":"Session saved."};
        }
        if (command == "restore-databases") {
            if (!ready) return notReady;
            return RestoreDatabases(argument);
        }
        if (command == "install") {
            vector<uint8_t> data;
            if (!readFile(argument, data)) return {false, "read", "Could not read the application database."};
            if (!ready) return {false, "not-ready", "Wait for Palm OS to finish starting, then try again."};
            return InstallReply(installDatabase(data));
        }
        if (command == "export" || command == "export-db") {
            string destination = argument, database;
            if (command == "export-db") {
                const auto split = argument.find('\n');
                if (split == string::npos || split == 0 || split + 1 == argument.size() ||
                    argument.size() - split - 1 > 31 || argument.find('\n', split + 1) != string::npos)
                    return {false, "argument", "Choose an absolute ZIP path and one Palm database name."};
                destination = argument.substr(0, split);
                database = argument.substr(split + 1);
            }
            if (!ready) return notReady;
            vector<uint8_t> archive;
            if (database.empty()) {
                size_t count = 0, failed = 0;
                if (!backupDatabases(false, archive, count, failed)) return notReady;
            } else if (const auto error = exportDatabaseZip(database, archive); !error.empty()) {
                if (error == "not-ready") return notReady;
                if (error == "missing") return {false, "missing", "There is no Palm database with that name."};
                return {false, "export", "The database could not be exported."};
            }
            if (!writeFile(destination, archive.data(), archive.size()))
                return {false, "write", "Could not write the export file."};
            return {true, "exported", database.empty() ? "RAM databases exported." : "Database exported."};
        }
        if (command == "db-list") {
            // One line per RAM database: type, creator and attributes in hex, then the hex name.
            // wake (a lookup for a delete) wakes a sleeping Palm first, in Guest.
            if (!argument.empty() && argument != "wake") return {false, "argument", "db-list takes only wake."};
            DatabaseInfoList databases;
            if (!ready || !GetDatabases(databases, GetDatabaseFlags::kOnlyRamDatabases)) return notReady;
            string text;
            for (const auto& database : databases) {
                char fields[32];
                snprintf(fields, sizeof(fields), "%08x %08x %04x ", unsigned(database.type),
                         unsigned(database.creator), unsigned(database.dbAttrs & 0xffff));
                text += fields + DesktopChannel::Encode(string(database.dbName, strnlen(database.dbName, sizeof(database.dbName)))) + "\n";
            }
            cout << "db-list: " << databases.size() << " RAM databases" << endl;
            return {true, "databases", text};
        }
        if (command == "launch-app") {
            if (argument.empty() || argument.size() > 31)
                return {false, "argument", "Enter a Palm application database name (up to 31 bytes)."};
            if (!ready) return {false, "not-ready", "Wait for Palm OS to reach a supported application boundary."};
            if (!gSession->LaunchAppByName(argument))
                return {false, "launch",
                        "Could not launch that application. Check its database name and wait for Palm OS to finish "
                        "starting."};
            return {true, "launched", "Application launched."};
        }
        if (command == "delete-db") {
            if (argument.empty() || argument.size() > 31)
                return {false, "argument", "Enter a Palm database name (up to 31 bytes)."};
            if (!ready) return notReady;
            return DeleteReply(EmPalmOS::DeleteDatabaseByName(argument));
        }
        if (command == "reset" || command == "hard-reset") {
            ResetGuest(command == "reset" ? EmSession::ResetType::soft : EmSession::ResetType::hard);
            return {true, "done", "Done."};
        }
        if (command == "hotsync") {
            PressHotSync();
            return {true, "hotsync", "HotSync button pressed."};
        }
        if (command == "sync-state") return {true, "sync", SyncState()};
        if (command == "sync-profile") {
            // The profile for the next HotSync; empty goes back to the handheld's assigned one.
            auto& manager = frondSync::SyncManager::Get();
            auto sync = manager.Options();
            sync.profile = argument;
            manager.Configure(sync);
            return {true, "sync", SyncState()};
        }
        if (command == "sync-start") {
            // Puts the cradle on the sync manager (the USB cradle where there is one, else serial)
            // unless it already is, then presses the cradle's HotSync button.
            if (syncUsbPending) return {false, "busy", "A HotSync is already starting."};
            if (frondSync::SyncManager::Get().Status().state == frondSync::SyncStatus::State::syncing)
                return {false, "busy", "A HotSync is already running."};
            if (argument == "network") {
                if (!deviceProfileNetworkHotSync5(*profile))
                    return {false, "unsupported", "Network HotSync is unavailable on this device."};
                const auto result = DesktopCommand("launch-app", "HotSync");
                if (!result.ok) return result;
                frondSync::SyncManager::Get().SetNetworkEnabled(true);
                return {true, "network", "Tap Network HotSync on the device."};
            }
            if (!argument.empty() && argument != "local") return {false, "argument", "Use local or network."};
            if (argument == "local") frondSync::SyncManager::Get().SetNetworkEnabled(false);
            const bool usbSync = UsbCradle() && usbCradleMode == "sync";
            const bool serialSync = serialLink.GetKind() == HostLink68k::Kind::syncManager && !serialTransport->ModemMode();
            if (usbSync || (!serialSync && UsbCradle() && usbCradleMode == "off")) {
                string error;
                if (!StartUsbCradle("sync", error)) return {false, "usb", error};
                if (profile->deviceType == deviceTypeClieS300 || profile->deviceType == deviceTypeAcerS11)
                    return {true, "guest-start", "Select the USB profile and tap HotSync in the Palm HotSync app."};
                // The MediaQ cradle joins the bus when HotSync starts.
                syncUsbButtonPressed = bool(MediaQCradle());
                if (syncUsbButtonPressed) PressHotSync();
                syncUsbPending = true;
                syncUsbReadyBy = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                return {true, "sync", "Starting a HotSync over USB."};
            }
            if (UsbCradle() && usbCradleMode != "off")
                return {false, "busy", "The USB cradle is in use. Turn USB off to use serial HotSync."};
            if (!serialSync) {
                if (!profile->capabilities.serial || serialTransport->ModemMode() || serialTransport->DirectMode() ||
                    serialLink.GetKind() != HostLink68k::Kind::off)
                    return {false, "busy", "The cradle is in use. Set serial or USB to sync first."};
                serialError.clear();
                if (!SetSerial("sync", serialError)) return {false, "serial", serialError};
            }
            PressHotSync();
            return {true, "sync", "HotSync button pressed."};
        }
        if (command == "usb-state") return {true, "usb", UsbCradle() ? UsbDescription() : string("off")};
        if (command == "usb-mode") {
            if (!UsbCradle()) return {false, "unsupported", "USB is not supported on this device."};
            string error;
            // A new endpoint unplugs the cable first; queued bytes are dropped.
            if (!StartUsbCradle(argument, error)) return {false, "usb", error};
            return {true, "usb", UsbDescription()};
        }
        if (command == "serial-state") return {true, "serial", SerialDescription()};
        if (command == "irda-state") return {true, "infrared", InfraredDescription()};
        // Whether IR HotSync can run on this ROM, for the UI's Sync Manager choice.
        if (command == "irda-sync-support") return {true, "infrared", RomHasIrComm() ? "yes" : "no"};
        if (command == "serial-mode" || command == "irda-mode") {
            const bool serial = command == "serial-mode";
            HostLink68k::Kind kind;
            uint16_t port;
            string path;
            if (serial && (argument == "modem" || argument == "ppp" || argument == "keyboard")) {
                serialError.clear();
                if (argument == "keyboard" && !deviceProfileSerialKeyboard5(profile->deviceType))
                    return {false, "unsupported", string(profile->displayName) + " takes no Palm Portable Keyboard."};
                if (!SetSerial(argument, serialError)) return {false, "serial", serialError};
                return {true, "serial", SerialDescription()};
            }
            if (!serial && argument == "phone") {
                infraredError.clear();
                if (!profile->capabilities.irPhone)
                    return {false, "unsupported", string(profile->displayName) + " has no infrared phone."};
                if (!RomHasIrComm()) return {false, "unsupported", "The infrared phone needs Palm OS 3.3 or later."};
                if (!SetInfrared(argument, infraredError)) return {false, "infrared", infraredError};
                return {true, "infrared", InfraredDescription()};
            }
            if (!serial && (argument == "printer" || argument == "sync")) {
                infraredError.clear();
                if (argument == "sync" && !RomHasIrComm()) return {false, "unsupported", "IR HotSync needs Palm OS 3.3 or later."};
                if (!SetInfrared(argument, infraredError)) return {false, "infrared", infraredError};
                return {true, "infrared", InfraredDescription()};
            }
            if (!HostLink68k::Parse(argument, kind, port, &path) || (!serial && kind == HostLink68k::Kind::syncManager))
                return {false, "argument", serial ? "Use off, pty, tcp:PORT, unix:PATH, sync, modem, ppp or keyboard." : "Use off, pty, tcp:PORT, unix:PATH, phone, printer or sync."};
            HostLink68k& link = serial ? serialLink : irLink;
            string& error = serial ? serialError : infraredError;
            error.clear();
            if (serial) {
                if (!SetSerial(argument, error)) return {false, "serial", error};
            } else {
                irTransport->SetPhoneMode(false, error);
                irTransport->SetPrinterMode(false);
                irTransport->SetSyncMode(false);
                // A failed open leaves the link off, and its state shows why.
                if (!link.Open(kind, port, error, path)) return {false, "infrared", error};
            }
            return {true, serial ? "serial" : "infrared", link.Describe()};
        }
        if (command == "serial-stats") return {true, "serial", serialTransport->Stats()};
        if (command == "modem-sync") {
            if (!profile->capabilities.modem && !HasCfModemSlot()) return {false, "unsupported", string(profile->displayName) + " has no modem."};
            string error;
            if (argument.empty()) return {true, "modem-sync", modemSyncLink.Describe()};
            if (!SetModemSync(argument, error)) return {false, "argument", "Use off, pty, tcp:PORT, unix:PATH or sync. " + error};
            return {true, "modem-sync", modemSyncLink.Describe()};
        }
        if (command == "irda-stats") {
            if (irTransport->PeerMode()) return {true, "infrared", irTransport->Stats()};
            return {true, "infrared", "rx=" + to_string(irLink.Received()) + " tx=" + to_string(irLink.Sent()) +
                                          " port=" + (irTransport->Host().IsOpen() ? "open" : "closed")};
        }
        if (command == "speed-state") return {true, "speed", SpeedState()};
        if (command == "speed") {
            if (argument.empty()) return {true, "speed", speed.Name()};
            Speed parsed;
            if (IsSpeed8x(argument)) return {false, "argument", "8x is Uncapped's speed on the 68k. Use uncapped."};
            if (!ParseSpeed68k(argument, parsed)) return {false, "argument", "Use original, 1.5x, 2x, 3x, 4x or uncapped."};
            SetSpeed(parsed);
            return {true, "speed", speed.Name()};
        }
        if (command == "display") {
            string error;
            if (!DesktopDisplay(argument, error)) return {false, "argument", error};
            return {true, "display", "contrast " + to_string(lcd.Contrast()) + ", smooth " + (smooth ? "on" : "off")};
        }
        if (command == "backlight-state")
            return {true, "backlight", gSession->IsPowerOn() && EmHAL::GetLCDBacklightOn() ? "on" : "off"};
        if (command == "treo-lid") {
            auto* treo = dynamic_cast<EmRegsVZTreo*>(EmBankRegs::GetSubBank(0xfffff900, 2));
            if (!treo || !deviceTypeIsTreoPhone5(int(profile->deviceType)))
                return {false, "unsupported", string(profile->displayName) + " has no lid."};
            if (!argument.empty()) {
                if (argument != "open" && argument != "closed") return {false, "argument", "Use open or closed."};
                treo->SetLidOpen(argument == "open");
            }
            return {true, "treo-lid", treo->LidOpen() ? "open" : "closed"};
        }
        if (command == "sound-state") return {true, "sound", soundOn && audio ? "on" : "off"};
        if (command == "sound-mode") {
            if (argument != "on" && argument != "off") return {false, "argument", "Use on or off."};
            SetSound(argument == "on");
            return {true, "sound", soundOn && audio ? "on" : "off"};
        }
        if (command == "audio-on" || command == "audio-off") {
            SetSound(command == "audio-on");
            return {true, "done", "Done."};
        }
        if (command == "gdb-start") {
            long port = 2159;
            if (!argument.empty()) {
                char* end = nullptr;
                port = strtol(argument.c_str(), &end, 10);
                if (*end || port < 1 || port > 65535) return {false, "argument", "Use a TCP port from 1 to 65535."};
            }
            StartGdb(uint16_t(port));
            if (!gdb) return {false, "gdb", "Could not listen on port " + to_string(port) + "."};
            return {true, "gdb", GdbState()};
        }
        if (command == "gdb-stop") {
            if (gdb) gdb->Stop();
            gdb.reset();
            gDebugger.SetBreakMode(Debugger::BreakMode::all);
            return {true, "gdb", "off"};
        }
        if (command == "gdb-state") return {true, "gdb", GdbState()};
        if (command == "quit") {
            ReleaseInput();
            desktopQuit = true;
            return {true, "done", "Done."};
        }

        // State queries the desktop asks every device, answered as absent.
        if (command == "wifi-security" || command == "wifi-security-state" || command == "wifi-lab") {
            if (!deviceTypeIsDana5(profile->deviceType))
                return {false, "unsupported", "Wi-Fi unavailable on this machine."};
            auto& lab = frondNet::WifiLab::Current();
            if (command == "wifi-lab") {
                if (!lab.Set(argument)) return {false, "argument", "Invalid Wi-Fi test condition."};
                return {true, "wifi-lab", argument};
            }
            if (command == "wifi-security") {
                if (argument != "open" && argument != "wep") return {false, "argument", "Use open or wep."};
                lab.Mode(argument);
            }
            return {true, "wifi-security", lab.mode};
        }
        if (command == "hardware-lab") {
            if (!SetHardwareTest(argument)) return {false, "argument", "Invalid or unavailable hardware test."};
            return {true, "hardware-lab", argument};
        }
        if (command == "network-state") return {true, "network", NetworkState()};
        if (command == "hold-state") {
            const auto state = HoldState();
            return {true, "hold", state ? (*state ? "on" : "off") : "unavailable"};
        }
        if (command == "battery-state") return {true, "battery", BatteryState()};
        if (command == "battery") {
            string error;
            if (!SetBattery(argument, error)) {
                BatteryPower parsed;
                const bool unsupported = !BatterySupported() || (BatteryPower::Parse(argument, parsed) && parsed.charging);
                return {false, unsupported ? "unsupported" : "argument", error};
            }
            return {true, "battery", BatteryState()};
        }
        if (command == "keyboard-state") return {true, "keyboard", serialTransport->KeyboardMode() ? "attached" : "detached"};
        if (command == "irprinter") {
            if (!profile->capabilities.infrared) return {false,"unsupported","This device has no infrared port."};
            auto split=argument.find(' ');
            string result;
            bool ok=irTransport->PrinterControl().Command(irTransport->Printer(),argument.substr(0,split),
                                                          split==string::npos?"":argument.substr(split+1),result);
            return {ok,"irprinter",result};
        }
        if (command == "printer") {
            auto split=argument.find(' ');
            string result;
            bool ok=PrinterControl(argument.substr(0,split),split==string::npos?"":argument.substr(split+1),result);
            return {ok,"printer",result};
        }
        if (command == "usb-port" || command == "usb-port-state") {
            if (!deviceTypeIsDana5(profile->deviceType)) {
                if (command == "usb-port-state" || argument == "off") return {true, "usb-port", "off"};
                return {false, "unsupported", "This device has no USB host port."};
            }
            string result;
            if (command == "usb-port-state") return {true, "usb-port", UsbPortState()};
            const bool ok = UsbPortControl(argument, result);
            return {ok, ok ? "usb-port" : "argument", result};
        }
        if (command == "usb-state") return {true, "usb", "off"};
        if (command == "microphone-state" || command == "microphone-epoch" ||
            (command == "microphone-mode" && profile->capabilities.microphone))
            return MicrophoneControl(command, argument);
        if (command == "sd-state" || command == "ms-state") return {true, "card", "none"};
        if (command == "wifi-module-state") return {true, "wifi-module", ModuleState()};
        if (command == "network-mode") {
            // On the Dana Wireless, wireless and disabled turn the built-in module's radio on and off.
            if (profile->capabilities.builtInWifi && (argument == "wireless" || argument == "disabled")) {
                string result;
                if (!ModuleControl(argument == "wireless", result)) return {false, "network", result};
                return {true, "network", NetworkState()};
            }
            if (profile->capabilities.builtInWifi) return {false, "argument", "Use disabled or wireless."};
            // On the Dana, wireless plugs in the USB Wi-Fi adapter and disabled unplugs it.
            if (profile->capabilities.usbWifi && (argument == "wireless" || argument == "disabled")) {
                string result;
                if (argument == "wireless" ? !UsbPortControl("wifi", result)
                                           : usbPort == "wifi" && !UsbPortControl("off", result))
                    return {false, "network", result};
                return {true, "network", NetworkState()};
            }
            if (argument == "disabled") return {true, "network", "disabled"};
            if (profile->capabilities.usbWifi) return {false, "argument", "Use disabled or wireless."};
            return {false, "unsupported", "This device has no emulated network."};
        }
        if (command == "keyboard-attach") {
            if (argument != "on" && argument != "off") return {false, "argument", "Use on or off."};
            if (argument == "off") return {true, "keyboard", "detached"};
            return {false, "unsupported", "This device has no keyboard."};
        }
        if (command == "hold") {
            if (argument != "on" && argument != "off") return {false, "argument", "Use on or off."};
            if (SetHold(argument == "on")) return {true, "hold", argument};
            return {false, "unsupported", "This device has no supported Hold switch."};
        }
        if (command == "swivel" || command == "swivel-state") {
            auto* board = Redwood();
            if (!board) return {false, "unsupported", "This device has no swivel."};
            if (command == "swivel") {
                if (argument != "keyboard" && argument != "tablet" && argument != "toggle")
                    return {false, "argument", "Use keyboard, tablet or toggle."};
                SetRedwoodSwivel(*board, argument == "toggle" ? !board->Swivelled() : argument == "tablet");
            }
            return {true, "swivel", board->Swivelled() ? "tablet" : "keyboard"};
        }
        if (command == "camera-rotate" || command == "camera-shutter") {
            auto* board = Redwood();
            if (!board || !redwoodCamera) return {false, "unsupported", "This device has no built-in camera."};
            if (argument != "on" && argument != "off")
                return {false, "argument", "Use on or off."};
            if (command == "camera-rotate") board->SetCameraReversed(argument == "on");
            else board->SetCaptureButton(argument == "on");
            return {true, "camera", argument};
        }
        if (command == "redwood-key") {
            auto* board = Redwood();
            unsigned code = 0;
            char direction = 0;
            if (!board) return {false, "unsupported", "This device has no CLIÉ keyboard."};
            if (sscanf(argument.c_str(), "%x %c", &code, &direction) != 2 ||
                code > 0xffff || (direction != 'd' && direction != 'u'))
                return {false, "argument", "Use a key code in hex, then d or u."};
            const int index = EmRegsSzRedwood::KeyboardIndex(uint16(code));
            if (index < 0) return {false, "argument", "Unknown CLIÉ key code."};
            Key(redwoodKey(index / 7, index % 7), direction == 'd');
            return {true, "keyboard", "accepted"};
        }
        if (command == "tungsten-w-key") {
            if (!TungstenW()) return {false, "unsupported", "This device has no Tungsten W keyboard."};
            unsigned index = 0;
            char direction = 0;
            if (sscanf(argument.c_str(), "%u %c", &index, &direction) != 2 ||
                index >= tungstenWKeyCount || (direction != 'd' && direction != 'u'))
                return {false, "argument", "Use a key position from 0 to 47, then d or u."};
            Key(tungstenWKey(index), direction == 'd');
            return {true, "keyboard", "accepted"};
        }
        // keyboard-key CODE d|u: a Palm Portable Keyboard matrix code in hex.
        if (command == "keyboard-key") {
            if (!serialTransport->KeyboardMode()) return {false, "unsupported", "No keyboard is attached."};
            unsigned code = 0;
            char direction = 0;
            if (sscanf(argument.c_str(), "%x %c", &code, &direction) != 2 || (direction != 'd' && direction != 'u') ||
                !frondKeyboard::PortableKeyboard::Valid(uint8_t(code)) || code > 0xff)
                return {false, "argument", "Use a matrix code in hex, then d or u."};
            if (!serialTransport->KeyboardKey(uint8_t(code), direction == 'd')) return {false, "busy", "The keyboard's buffer is full."};
            return {true, "keyboard", "attached"};
        }
        if (command == "usb-mode") return {false, "unsupported", "USB is not supported on this device."};
        if (command == "bluetooth-state" || command == "bluetooth-mode")
            return {false, "unsupported", "This device has no Bluetooth radio."};
        if (command == "microphone-mode") return {false, "unsupported", "This device has no emulated microphone."};
        if (command == "guest-orientation" || command == "rotate")
            return {false, "unsupported", "This device has no screen rotation."};
        if (command == "replay-snapshots") return {false, "unsupported", "This runner keeps no replay snapshot results."};
        if (command.rfind("sd-", 0) == 0) return {false, "unsupported", "This device has no SD slot."};
        if (command.rfind("ms-", 0) == 0) return {false, "unsupported", "This device has no Memory Stick slot."};
        return {false, "command", "Unknown desktop command."};
    }

    bool BatterySupported() const { return true; }
    // Whether Charging reaches the guest. Where the ROM reads its own dock status from a board input Frond
    // doesn't model, it stays off and battery-state ends with "no-charging".
    bool BatteryChargingSupported() const { return gSession && gSession->GetDevice().BatteryChargingSupported(); }
    string BatteryState() const {
        if (!BatterySupported()) return "unavailable";
        return gBattery.Describe() + (BatteryChargingSupported() ? "" : " no-charging");
    }
    // Applies live: the patches and board inputs read gBattery each time the guest asks.
    bool SetBattery(const string& spec, string& error) {
        if (!BatterySupported()) return error = "This device's battery can't be set yet.", false;
        BatteryPower parsed;
        if (!BatteryPower::Parse(spec, parsed)) return error = "Use max, level N or host N (0-100), then charging or battery.", false;
        if (parsed.charging && !BatteryChargingSupported()) {
            // With no charging or battery word the spec takes the default charger, which falls back to battery here.
            if (spec.find("charging") != string::npos) return error = "This device's charging can't be set yet.", false;
            parsed.charging = false;
        }
        gBattery = parsed;
        if (auto* slot = Springboard()) slot->SetLowBattery(!parsed.ExternalPower() && !parsed.Percent());
        return true;
    }

    // contrast=0..100, smooth=on|off, buttons=on|off, fit= and jog=hidden|screen|keyboard.
    bool DesktopDisplay(const string& text, string& error) {
        istringstream words(text);
        string word;
        optional<int> contrast;
        optional<bool> smoothing;
        optional<WindowFit> fitting;
        float fittingScale = 1.f;
        optional<JogPlacement> jogging;
        optional<bool> buttons;
        while (words >> word) {
            const auto equals = word.find('=');
            const string name = word.substr(0, equals), value = equals == string::npos ? "" : word.substr(equals + 1);
            char* end = nullptr;
            const long number = strtol(value.c_str(), &end, 10);
            if (name == "contrast" && !value.empty() && !*end && number >= 0 && number <= 100) {
                contrast = int(number);
            } else if (name == "smooth" && (value == "on" || value == "off")) {
                smoothing = value == "on";
            } else if (name == "buttons" && (value == "on" || value == "off")) {
                buttons = value == "on";
            } else if (WindowFit parsed; name == "fit" && parseWindowFit(value, parsed, &fittingScale)) {
                fitting = parsed;
            } else if (equals != string::npos && name == "jog" && deviceControls(profile->art).sideTabWidth > 0) {
                JogPlacement placement;
                if (!parseJogPlacement(value, placement)) {
                    error = "Invalid display setting: " + word;
                    return false;
                }
                jogging = placement;
            } else if (equals != string::npos && (name == "keyboard" || name == "jog")) {
                error = "This device has no " + name + " controls.";
                return false;
            } else {
                error = "Invalid display setting: " + word;
                return false;
            }
        }
        if (!contrast && !smoothing && !fitting && !jogging && !buttons) {
            error = "Use contrast=, smooth=, fit=, jog= or buttons=.";
            return false;
        }
        if (contrast) {
            lcd.SetContrast(*contrast);
            metadata.contrast = lcd.Contrast();
        }
        if (smoothing) {
            smooth = *smoothing;
            if (lcdTexture) SDL_SetTextureScaleMode(lcdTexture, smooth ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
        }
        if (buttons && deviceTypeIsDana5(profile->deviceType) && danaBare == *buttons) {
            danaBare = !*buttons;
            CancelDanaPointers();
            if (renderer) Layout();
            else danaLayout = DanaViewLayout::Make(1120, 572, DanaViewShown());
            NotifyDanaView();
        }
        const bool bare = buttons ? !*buttons : view.bare;
        if (jogging || (bare != view.bare && profile->art != DeviceArt::none)) {
            if (jogging) view = deviceControlView(false, *jogging);
            view.bare = bare;
            // A fixed-scale window takes the new device size; a fitted one keeps its size.
            RefreshControlLayout();
        }
        // Only a window opened fitted can change how it fits; a fixed-scale window stays as it is.
        if (fitting && fit != WindowFit::none &&
            (*fitting != fit || (*fitting == WindowFit::fixed && fittingScale != fixedWindowScale()))) {
            fit = *fitting;
            if (fit == WindowFit::fixed) fixedWindowScale() = fittingScale;
            Layout();
        }
        return true;
    }

    // display contrast=0..100; smooth=on|off for the window's LCD scaling.
    void Display(istringstream& words) {
        string word;
        bool any = false;
        while (words >> word) {
            const auto equals = word.find('=');
            const string name = word.substr(0, equals), value = equals == string::npos ? "" : word.substr(equals + 1);
            char* end = nullptr;
            const long number = strtol(value.c_str(), &end, 10);
            if (name == "contrast" && !value.empty() && !*end && number >= 0 && number <= 100) {
                lcd.SetContrast(int(number));
                metadata.contrast = lcd.Contrast();
            } else if (name == "smooth" && (value == "on" || value == "off")) {
                smooth = value == "on";
                if (lcdTexture) SDL_SetTextureScaleMode(lcdTexture, smooth ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
            } else {
                return void(cout << "display: invalid setting " << word << endl);
            }
            any = true;
        }
        if (!any) return void(cout << "display: use contrast= or smooth=" << endl);
        cout << "display: contrast " << lcd.Contrast() << ", smooth " << (smooth ? "on" : "off") << endl;
    }

    // Checks the file first; a session that fails after that puts the old machine back.
    void LoadSession(const string& path) {
        applications.reset();
        vector<uint8_t> data;
        string folder;
        if (!readSessionInput(path, data,folder)) return void(cout << "session refused: cannot read " << path << "; machine unchanged" << endl);
        CheckedSession session;
        if (const auto error = checkSession(data, profile->name, session,folder); !error.empty())
            return void(cout << "session refused: " << error << "; machine unchanged" << endl);
        vector<uint8_t> backup;
        if (!serializeSession(*profile, metadata, backup))
            return void(cout << "session refused: the running machine can't be saved first; machine unchanged" << endl);
        RuntimeCards::Pair next;
        if(const auto error=runtimeCards.Stage(session.manifest,next,cardFolderOf(path)); !error.empty())
            return void(cout << "session refused: " << error << "; machine unchanged" << endl);
        if(const auto error=checkCardState(session,next); !error.empty())
            return void(cout << "session refused: " << error << "; machine unchanged" << endl);
        const auto old=runtimeCards.Snapshot();
        runtimeCards.Install(next);
        const auto wifiBefore=usbPort=="wifi" ? usbWifi.adapter.save() : vector<uint8_t>{};
        const auto wifiBusBefore=usbPort=="wifi" ? optional(usbWifi.adapter.bus()) : nullopt;
        const auto printerBefore=usbPort=="printer" ? optional<UsbRawPrinter::Bus>(usbPrinter.printer.bus()) : nullopt;
        const bool moduleBefore=moduleOn && moduleWifi.attached();
        const auto moduleStateBefore=moduleBefore ? moduleWifi.adapter.save() : vector<uint8_t>{};
        const auto moduleBusBefore=moduleBefore ? optional(moduleWifi.adapter.bus()) : nullopt;
        auto error=applySession(session);
        if(error.empty() && !runtimeCards.Matches(next)) error="manifest and protocol insertion disagree";
        if (!error.empty()) {
            runtimeCards.Install(old);
            CheckedSession previous;
            if (!checkSession(backup, profile->name, previous).empty() || !applySession(previous).empty()) {
                cerr << "the running machine couldn't be restored" << endl;
                quit = true;
                return;
            }
            if(!wifiBefore.empty()) { pendingWifi=wifiBefore; pendingWifiBus=wifiBusBefore; }
            pendingPrinter=printerBefore;
            if(moduleBefore) { pendingModule=moduleStateBefore; pendingModuleBus=moduleBusBefore; }
            RestoreUsb();
            piezo.Restart(gSession->GetSystemCycles());
            BindBoardAudio();
            ConfigureCamera();
            serialTransport->SessionLoaded("");
            irTransport->SessionLoaded("");
            SyncDTR();
            return void(cout << "session refused: " << error << "; machine restored"
                                  << (usbDebugMode!="off"?"; USB peer must reconnect and reset":"") << endl);
        }
        UsbSessionLoaded(session.metadata);
        RestoreUsb();
        ReleaseInput(false);
        metadata = session.metadata;
        lcd.SetContrast(metadata.contrast);
        SetSpeed(speed);
        piezo.Restart(gSession->GetSystemCycles());
        BindBoardAudio();
        ConfigureCamera();
        serialTransport->SessionLoaded(metadata.modemCall);
        irTransport->SessionLoaded(metadata.phoneCall);
        SyncDTR();
        // A session on an older ROM can't keep the phone.
        if (irTransport->PhoneMode() && !RomHasIrComm()) {
            irTransport->SetPhoneMode(false, infraredError);
            infraredError = "the infrared phone needs Palm OS 3.3 or later";
        }
        if (irTransport->SyncMode() && !RomHasIrComm()) {
            irTransport->SetSyncMode(false);
            infraredError = "IR HotSync needs Palm OS 3.3 or later";
        }
        if (Redwood()) RefreshControlLayout();
        cout << "loaded session " << path << endl;
    }

    // Opens the window at the fixed scale, or resizable and fitted with fit set.
    void OpenWindow() {
        const float s = options.windowScale;
        const int width = int(DeviceWidth() * s);
        const int height = deviceTypeIsDana5(profile->deviceType) ? int(160*s+252) :
            int(DeviceHeight() * s);
        window = SDL_CreateWindow(profile->displayName, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height,
                                  (fit == WindowFit::none && !deviceTypeIsDana5(profile->deviceType) ? 0 : SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI) |
                                  (options.windowHidden ? SDL_WINDOW_HIDDEN : 0));
        if (!window) {
            cerr << "no window: " << SDL_GetError() << endl;
            return;
        }
        CreateRenderer();
        if (deviceTypeIsDana5(profile->deviceType)) danaX11Keys.Start(window);
#ifndef __ANDROID__
        // On Android this would bring up the soft keyboard; keys still come in as key events.
        SDL_StartTextInput();
#endif
    }

    void CreateRenderer() {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
        if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
        if (!renderer) {
            cerr << "no renderer: " << SDL_GetError() << endl;
            return;
        }
        lcdTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, lcd.Width(),
                                       lcd.Height());
        if (lcdTexture) SDL_SetTextureScaleMode(lcdTexture, smooth ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
        Layout();
    }

    // A lost renderer (Android after its context goes) is made again with its textures.
    void ResetRenderer() {
        for (auto* texture : {lcdTexture, silkscreenTexture, lidTexture, controlsTexture, deviceTexture})
            if (texture) SDL_DestroyTexture(texture);
        lcdTexture = silkscreenTexture = lidTexture = controlsTexture = deviceTexture = nullptr;
        if (renderer) SDL_DestroyRenderer(renderer);
        renderer = nullptr;
        CreateRenderer();
    }

    // The button bar's profile: none while its art is left out (--hide-buttons, display buttons=off).
    const DeviceControlProfile& ShownControls() const {
        if (view.bare) return deviceControls(DeviceArt::none, false);
        if (const auto* board = Redwood(); board && board->Swivelled())
            return deviceControls(profile->deviceType == deviceTypeClieNR70V ? DeviceArt::nr70vTablet : DeviceArt::nr70Tablet);
        return deviceControls(profile->art);
    }

    int InputHeight() const { return lcd.Height() + profile->frontend.silkscreenHeight; }

    // The window's width and the LCD's left edge, which a jog panel left of the LCD moves.
    int ScreenLeft() const { return deviceScreenLeft(ShownControls(), view); }
    int DeviceWidth() const { return deviceControlsWidth(ShownControls(), lcd.Width(), view); }
    int StripHeight() const { return deviceControlsHeight(ShownControls(), lcd.Width(), view); }
    int DeviceHeight() const { return InputHeight() + StripHeight(); }
    // Rows from the input area's bottom to the strip's top: negative beside the buttons, where the
    // strip starts under the shrunken silkscreen.
    int StripTop() const {
        return DeviceControlTransform(ShownControls(), lcd.Width(), view).top;
    }
    bool BesideButtons() const { return deviceSideTabBesideButtons(ShownControls(), view); }
    SDL_Rect SilkscreenRect() const {
        const auto& silkscreen = deviceSilkscreen(profile->art);
        if (BesideButtons()) return deviceSilkscreenRect(ShownControls(), silkscreen, lcd.Width(), InputHeight(), view);
        return {ScreenLeft(), lcd.Height(), lcd.Width(), InputHeight() - lcd.Height()};
    }

    // What a window point (device pixels) is: a key, or the pen at a point in the LCD's and silkscreen's pixels.
    // inside false clamps a dragged pen onto the pen area.
    struct Hit { KeyId key{keyInvalid}; bool pen{false}; int x{0}, y{0}; };
    Hit HitAt(int x, int y, bool dragging = false) const {
        Hit hit;
        const auto& controls = ShownControls();
        auto shown = view;
        shown.lidClosed = LidClosed();
        if (!dragging && (y >= InputHeight() || controls.sideTabWidth > 0)) {
            hit.key = deviceControlAt(controls, lcd.Width(), InputHeight(), x, y, shown);
            if (hit.key != keyInvalid) return hit;
        }
        // The 180g's closed lid covers its Graffiti area.
        if (!dragging && shown.lidClosed && profile->art == DeviceArt::treo180g && y >= lcd.Height() &&
            y < InputHeight() && x >= ScreenLeft() && x < ScreenLeft() + lcd.Width()) {
            hit.key = keyIdLid;
            return hit;
        }
        if (y >= InputHeight() && !dragging) return hit;
        const int left = ScreenLeft();
        if (BesideButtons() && y >= lcd.Height()) {
            const auto rect = SilkscreenRect();
            if (!dragging && (x < rect.x || x >= rect.x + rect.w)) return hit;
            const auto point = deviceSilkscreenPoint(rect, deviceSilkscreen(profile->art),
                clamp(x, rect.x, rect.x + rect.w - 1), clamp(y, rect.y, rect.y + rect.h - 1));
            hit.pen = true;
            hit.x = clamp(point.x, 0, lcd.Width() - 1);
            hit.y = lcd.Height() + clamp(point.y, 0, InputHeight() - lcd.Height() - 1);
            return hit;
        }
        if (!dragging && (x < left || x >= left + lcd.Width())) return hit;
        hit.pen = true;
        hit.x = clamp(x - left, 0, lcd.Width() - 1);
        // A drag can't reach the Graffiti area under the 180g's closed lid.
        const bool covered = shown.lidClosed && profile->art == DeviceArt::treo180g;
        hit.y = clamp(y, 0, (covered ? lcd.Height() : InputHeight()) - 1);
        return hit;
    }

    void RefreshControlLayout() {
        if (window && fit == WindowFit::none)
            SDL_SetWindowSize(window, int(DeviceWidth() * options.windowScale), int(DeviceHeight() * options.windowScale));
        Layout();
    }

    // Where the device goes in the window and the scale the art is drawn at. Fixed: the window
    // scale from the top left. Fitted: WindowLayout's place, drawn in device pixels at the render
    // scale on deviceTexture, which is copied there, with the art made at the output's own pixel size.
    void Layout() {
        if (!renderer) return;
        int windowWidth = 0, windowHeight = 0, outputWidth = 0, outputHeight = 0;
        SDL_GetWindowSize(window, &windowWidth, &windowHeight);
        SDL_GetRendererOutputSize(renderer, &outputWidth, &outputHeight);
        pixelsX = windowWidth > 0 ? float(outputWidth) / windowWidth : 1;
        pixelsY = windowHeight > 0 ? float(outputHeight) / windowHeight : 1;
        if(deviceTypeIsDana5(profile->deviceType)) {
            CancelDanaPointers();
            danaLayout=DanaViewLayout::Make(outputWidth,outputHeight,DanaViewShown());
            if(controlsTexture)SDL_DestroyTexture(controlsTexture);
            controlsTexture=nullptr;controlsDirty=true;
            NotifyDanaView();
            return;
        }
        const float s = options.windowScale;
        if (fit == WindowFit::none) {
            layout = WindowLayout{s, s, 0, 0, int(DeviceWidth() * s), int(DeviceHeight() * s)};
            artScale = s;
        } else {
            layout = fitWindowLayout(fit, DeviceWidth(), DeviceHeight(), windowWidth, windowHeight);
            artScale = max(layout.scaleX * pixelsX, layout.scaleY * pixelsY);
        }
        if (silkscreenTexture) SDL_DestroyTexture(silkscreenTexture);
        silkscreenTexture = nullptr;
        const auto& silkscreen = deviceSilkscreen(profile->art);
        if (silkscreen.count) silkscreenTexture = createDeviceSilkscreen(renderer, silkscreen, artScale);
        if (silkscreenTexture && fit != WindowFit::none) SDL_SetTextureScaleMode(silkscreenTexture, SDL_ScaleModeLinear);
        if (lidTexture) SDL_DestroyTexture(lidTexture);
        lidTexture = profile->art == DeviceArt::treo180g ? createTreoLid(renderer, profile->art, artScale) : nullptr;
        if (lidTexture && fit != WindowFit::none) SDL_SetTextureScaleMode(lidTexture, SDL_ScaleModeLinear);
        if (controlsTexture) SDL_DestroyTexture(controlsTexture);
        controlsTexture = nullptr;
        if (deviceTexture) SDL_DestroyTexture(deviceTexture);
        deviceTexture = nullptr;
        devicePlace = SDL_Rect{int(lround(layout.x * pixelsX)), int(lround(layout.y * pixelsY)),
                               int(lround(layout.width * pixelsX)), int(lround(layout.height * pixelsY))};
        if (fit != WindowFit::none && devicePlace.w > 0 && devicePlace.h > 0) {
            deviceTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET,
                                              devicePlace.w, devicePlace.h);
            if (deviceTexture) SDL_SetTextureBlendMode(deviceTexture, SDL_BLENDMODE_NONE);
        }
        if (fit != WindowFit::none && StripHeight() > 0) {
            controlsTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET,
                                                int(DeviceWidth() * artScale), int((StripHeight() - StripTop()) * artScale));
            if (controlsTexture) {
                SDL_SetTextureScaleMode(controlsTexture, SDL_ScaleModeLinear);
                SDL_SetTextureBlendMode(controlsTexture, SDL_BLENDMODE_BLEND);
            }
        }
        controlsDirty = true;
    }

    void Draw(bool present = true) {
        if (!renderer || hidden) return;
        const bool fitted = fit != WindowFit::none;
        const float s = fitted ? 1 : options.windowScale;
        DeviceStick artState;
        artState.lamp = attention.Shown().ledColour;
        artState.lampShown = profile->capabilities.ledColours != 0;
        if (auto* treo = TreoKeyboard()) artState.keyboardLit = gSession->IsPowerOn() && treo->KeyboardLight();
        if (artState.keyboardLit != shownKeyboardLit) {
            shownKeyboardLit = artState.keyboardLit;
            controlsDirty = true;
        }
        if (LidClosed() != view.lidClosed) {
            view.lidClosed = !view.lidClosed;
            controlsDirty = true;
        }
        const auto& controls = ShownControls();
        lcd.Update();
        SDL_RenderSetViewport(renderer, nullptr);
        SDL_RenderSetScale(renderer, 1, 1);
        const uint32_t colour = fitted ? options.windowBackground : 0;
        SDL_SetRenderDrawColor(renderer, colour >> 16, (colour >> 8) & 0xff, colour & 0xff, 0xff);
        SDL_RenderClear(renderer);
        if(deviceTypeIsDana5(profile->deviceType)) {
            DrawDana();
            if(present)SDL_RenderPresent(renderer);
            return;
        }
        int shake = 0;
#ifndef __ANDROID__
        if (present && attention.Shown().vibrate && !rumbleOff.load() && windowFocused &&
            !(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED))
            shake = (SDL_GetTicks() / 16) % 2 ? 2 : -2;
#endif
        // Fitted: the device is drawn on deviceTexture at the scale that maps device pixels into it.
        // A viewport isn't used there, as SDL3 (under sdl2-compat) scales its origin by the render
        // scale and SDL2 doesn't. Without the texture it falls back to a viewport, right on SDL2 only.
        const SDL_Rect place{devicePlace.x + shake, devicePlace.y, devicePlace.w, devicePlace.h};
        if (fitted && DrawOnDevice()) {
            SDL_RenderClear(renderer);
        } else if (fitted) {
            SDL_RenderSetViewport(renderer, &place);
            SDL_RenderSetScale(renderer, layout.scaleX * pixelsX, layout.scaleY * pixelsY);
        } else if (!fitted && shake) {
            int width = 0, height = 0;
            SDL_GetRendererOutputSize(renderer, &width, &height);
            const SDL_Rect viewport{shake, 0, width, height};
            SDL_RenderSetViewport(renderer, &viewport);
        }
        if (lcdTexture) {
            SDL_UpdateTexture(lcdTexture, nullptr, lcd.Pixels(), lcd.Width() * 4);
            const SDL_Rect dest{int(ScreenLeft() * s), 0, int(lcd.Width() * s), int(lcd.Height() * s)};
            SDL_RenderCopy(renderer, lcdTexture, nullptr, &dest);
            if (view.lidClosed) drawTreoLidWindow(renderer, profile->art, dest);
        }
        if (silkscreenTexture) {
            const auto rect = SilkscreenRect();
            const SDL_Rect dest{int(rect.x * s), int(rect.y * s), int(rect.w * s), int(rect.h * s)};
            SDL_RenderCopy(renderer, view.lidClosed && lidTexture ? lidTexture : silkscreenTexture, nullptr, &dest);
        }
        auto shownKeys = pressed;
        if (HoldState().value_or(false)) shownKeys |= deviceKeyBit(keyIdHold);
        if (StripHeight() <= 0) {
        } else if (!fitted) {
            drawDeviceControls(renderer, controls, lcd.Width(), InputHeight(), s, shownKeys, view, artState);
        } else if (controlsTexture) {
            // Drawn once into a texture at the output's pixel size, again when a key changes.
            if (controlsDirty || shownKeys != shownPressed) {
                float sx, sy;
                SDL_RenderGetScale(renderer, &sx, &sy);
                SDL_Rect viewport;
                SDL_RenderGetViewport(renderer, &viewport);
                if (SDL_SetRenderTarget(renderer, controlsTexture) == 0) {
                    SDL_RenderSetScale(renderer, 1, 1);
                    // Transparent where the strip leaves room for the jog panel beside the buttons.
                    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
                    SDL_RenderClear(renderer);
                    drawDeviceControls(renderer, controls, lcd.Width(), -StripTop(), artScale, shownKeys, view, artState);
                    if (!DrawOnDevice()) {
                        SDL_SetRenderTarget(renderer, nullptr);
                        SDL_RenderSetScale(renderer, 1, 1);
                        SDL_RenderSetViewport(renderer, &viewport);
                        SDL_RenderSetScale(renderer, sx, sy);
                    }
                    controlsDirty = false;
                    shownPressed = shownKeys;
                }
            }
            const SDL_Rect dest{0, InputHeight() + StripTop(), DeviceWidth(), StripHeight() - StripTop()};
            SDL_RenderCopy(renderer, controlsTexture, nullptr, &dest);
        } else {
            drawDeviceControls(renderer, controls, lcd.Width(), InputHeight(), 1, shownKeys, view, artState);
        }
        // A jog panel beside the screen or the buttons is drawn straight on the window, after the strip
        // so the strip's texture can't cover the part beside the buttons.
        if (controls.sideTabWidth > 0) drawDeviceSidebar(renderer, controls, lcd.Width(), InputHeight(), s, shownKeys, view);
        if (fitted && deviceTexture) {
            SDL_SetRenderTarget(renderer, nullptr);
            SDL_RenderSetViewport(renderer, nullptr);
            SDL_RenderSetScale(renderer, 1, 1);
            SDL_RenderCopy(renderer, deviceTexture, nullptr, &place);
        }
        if (present) SDL_RenderPresent(renderer);
    }

    // Fitted: draws on deviceTexture at the device scale.
    // A texture target starts at scale 1 in SDL2 and keeps its own in SDL3, so the scale is set each time.
    bool DrawOnDevice() {
        if (!deviceTexture || SDL_SetRenderTarget(renderer, deviceTexture) != 0) return false;
        SDL_RenderSetScale(renderer, layout.scaleX * pixelsX, layout.scaleY * pixelsY);
        return true;
    }

    // The held back ctrl and shift presses only go down, so this doesn't retry releases.
    void FlushDanaHost() {
        for(const auto& change:danaHostKeys.Flush())
            if(const auto scan=DanaScan5::Named(change.name))DanaKey(change.source,*scan,true);
    }
    // Full screen on the desktop asks the window to grab the keyboard, so the desktop's own shortcuts
    // reach the Dana. The grab is only held while the window has the focus, and is tried again
    // when it comes back, not in a loop.
    void SetKeyboardGrab(bool wanted) {
        keyboardGrabWanted=wanted;
        ApplyKeyboardGrab();
    }
    void ApplyKeyboardGrab() {
        if(!window)return;
        const bool want=keyboardGrabWanted&&windowFocused;
        if(want==keyboardGrabbed)return;
        SDL_SetWindowKeyboardGrab(window,want?SDL_TRUE:SDL_FALSE);
        keyboardGrabbed=want&&SDL_GetWindowKeyboardGrab(window)==SDL_TRUE;
        if(want&&!keyboardGrabbed)cerr<<"Keyboard grab refused: "<<SDL_GetError()<<endl;
    }
    void ApplyDanaHostKey(SDL_Scancode scancode,bool down) {
        string name=SDL_GetScancodeName(scancode);
        for(char& c:name) c=char(std::tolower(static_cast<unsigned char>(c)));
        switch(scancode) {
            case SDL_SCANCODE_LSHIFT: name="lshift"; break;
            case SDL_SCANCODE_RSHIFT: name="rshift"; break;
            case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: name="ctrl"; break;
            case SDL_SCANCODE_LGUI: case SDL_SCANCODE_RGUI: name="command"; break;
            case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: name="function"; break;
            case SDL_SCANCODE_RETURN: name="enter"; break;
            case SDL_SCANCODE_CAPSLOCK: name="caps"; break;
            case SDL_SCANCODE_APPLICATION: name="apps"; break;
            default: break;
        }
        ApplyDanaHost(danaHostKeys.Event(scancode,down,name));
    }
    void ApplyDanaHost(const vector<DanaHostChange>& changes) {
        for(const auto& change:changes) {
            const auto scan=DanaScan5::Named(change.name);
            if(!scan) continue;
            const auto key=make_pair(int(change.source),scan->Code());
            if(!change.down)danaReleases.insert_or_assign(key,*scan);
            RetryDanaReleases();
            if(change.down && (danaReleases.count(key)||!DanaKey(change.source,*scan,true)))cerr<<"Dana keyboard busy"<<endl;
        }
    }
    bool ApplyDanaScreen(const vector<DanaTransition5>& batch) {
        // A held host Ctrl goes to the guest before a key from the screen, so Ctrl and a click give ctrl+key.
        for(const auto& change:batch)if(change.down){FlushDanaHost();break;}
        const bool accepted=danaInput.Keys(DanaSource5::screen,batch,
            [](const auto& changes) {return EmHAL::DispatchDanaInput(changes);});
        if(accepted)controlsDirty=true;
        return accepted;
    }
    void RetryDanaReleases() {
        for(auto it=danaReleases.begin();it!=danaReleases.end();) {
            if(DanaKey(DanaSource5(it->first.first),it->second,false))it=danaReleases.erase(it);else ++it;
        }
        danaScreen.Flush([this](const auto& batch){return ApplyDanaScreen(batch);});
    }
    void CancelDanaPointers() {
        if(danaPen)gSession->QueuePenEvent(PenEvent::up());
        danaPen=false;danaPointers.clear();
        danaScreen.Cancel([this](const auto& batch){return ApplyDanaScreen(batch);});
        SDL_CaptureMouse(SDL_FALSE);
    }
    DanaViewState DanaViewShown() const {
        auto shown=danaView;
        if(danaBare)shown.keyboard="hidden";
        return shown;
    }
    string DanaViewDescription() const {return danaView.Describe(danaLayout.resolved);}
    void NotifyDanaView() {
        if(desktop)StateChanged("dana-view",lastDanaView,DanaViewDescription());
    }
    bool SetDanaView(const string& argument,string& error) {
        auto next=danaView;
        if(!next.Parse(argument,error))return false;
        CancelDanaPointers();danaView=next;
        if(renderer)Layout();
        else danaLayout=DanaViewLayout::Make(1120,572,DanaViewShown());
        NotifyDanaView();return true;
    }
    void DrawDana() {
        if(lcdTexture) {
            SDL_UpdateTexture(lcdTexture,nullptr,lcd.Pixels(),lcd.Width()*4);
            SDL_RenderSetClipRect(renderer,&danaLayout.viewport);
            SDL_RenderCopyF(renderer,lcdTexture,nullptr,&danaLayout.screen);
            SDL_RenderSetClipRect(renderer,nullptr);
        }
        if (profile->capabilities.ledColours) {
            const auto& screen = danaLayout.screen;
            const auto& viewport = danaLayout.viewport;
            const int right = viewport.x + viewport.w;
            const bool margin = screen.y - viewport.y >= 18 || right - (screen.x + screen.w) >= 18;
            if (margin) drawDeviceLamp(renderer, right - 18, viewport.y + 2, attention.Shown().ledColour);
        }
        const auto& dest=danaLayout.keyboard;
        if(dest.w<=0||dest.h<=0||danaLayout.resolved=="hidden")return;
        DanaKeysHeld held;
        for(const auto& key:danaKeys5)if(danaInput.Held(*DanaScan5::Named(key.name)))held.Set(key.name,true);
        if(controlsDirty||held.Count()!=danaShown.Count()||DanaHeldChanged(held)) {
            if(!controlsTexture)controlsTexture=SDL_CreateTexture(renderer,SDL_PIXELFORMAT_ABGR8888,SDL_TEXTUREACCESS_TARGET,dest.w,dest.h);
            if(controlsTexture&&SDL_SetRenderTarget(renderer,controlsTexture)==0) {
                SDL_RenderSetScale(renderer,1,1);
                SDL_SetRenderDrawColor(renderer,0,0,0,255);SDL_RenderClear(renderer);
                const SDL_Rect local{0,0,dest.w,dest.h};
                if(danaLayout.resolved=="full")drawDanaKeyboard(renderer,local,held);
                else {
                    auto keys=danaCompactKeys(danaView.page,danaLayout.portrait);
                    vector<DanaKeyArt> caps;vector<bool> down;
                    for(const auto& key:keys) {
                        caps.push_back(key.art);
                        down.push_back(!key.chord.empty()&&danaInput.Held(key.chord.back()));
                    }
                    drawDanaKeyCaps(renderer,local,danaLayout.portrait?390:510,danaLayout.portrait?252:180,caps.data(),caps.size(),down);
                }
                SDL_SetRenderTarget(renderer,nullptr);
                SDL_RenderSetScale(renderer,1,1);
                controlsDirty=false;danaShown=held;
            }
        }
        if(controlsTexture)SDL_RenderCopy(renderer,controlsTexture,nullptr,&dest);
    }
    bool DanaHeldChanged(const DanaKeysHeld& held) const {
        for(size_t i=0;i<danaKeyboardArt().count;++i)if(held.Held(i)!=danaShown.Held(i))return true;
        return false;
    }
    int DanaHit(double x,double y) const {
        const auto& r=danaLayout.keyboard;
        if(danaLayout.resolved=="hidden"||r.w<=0||r.h<=0||x<r.x||y<r.y||x>=r.x+r.w||y>=r.y+r.h)return -1;
        if(danaLayout.resolved=="full")return danaKeyAt((x-r.x)*600/r.w,(y-r.y)*292/r.h);
        const auto keys=danaCompactKeys(danaView.page,danaLayout.portrait);
        x=(x-r.x)*(danaLayout.portrait?390:510)/r.w;y=(y-r.y)*(danaLayout.portrait?252:180)/r.h;
        for(size_t i=0;i<keys.size();++i) {
            const auto& b=keys[i].art.bounds;
            if(x>=b.x&&y>=b.y&&x<b.x+b.w&&y<b.y+b.h)return int(i);
        }
        return -1;
    }
    bool DanaPointerEvent(const SDL_Event& event) {
        const frondInput::Pointer pointer(event);
        const bool finger = pointer.finger;
        const bool mouse = pointer.mouse;
        if(event.type==SDL_MOUSEWHEEL) {
            if(danaView.pointer=="pan"||(SDL_GetMouseState(nullptr,nullptr)&SDL_BUTTON_MMASK)) {
                static const double zooms[]={1,1.5,2,3};
                double zoom=event.wheel.y>0?3:1;
                if(event.wheel.y>0)for(auto z:zooms) {if(z>danaView.zoom){zoom=z;break;}}
                if(event.wheel.y<0)for(auto z:zooms)if(z<danaView.zoom)zoom=z;
                if(event.wheel.y) {danaView.zoom=zoom;Layout();}
            }
            return true;
        }
        if(!finger&&!mouse)return false;
        if(pointer.duplicate)return true;
        if(finger&&SDL_GetTouchDeviceType(event.tfinger.touchId)!=SDL_TOUCH_DEVICE_DIRECT)return true;
        const bool down=pointer.down;
        const bool up=pointer.up;
        const auto touch=finger?int64_t(event.tfinger.touchId):std::numeric_limits<int64_t>::min();
        const auto id=finger?int64_t(event.tfinger.fingerId):int64_t(event.type==SDL_MOUSEMOTION?0:event.button.button);
        int ww=0,wh=0;SDL_GetWindowSize(window,&ww,&wh);
        const double x=finger?event.tfinger.x*ww*pixelsX:((event.type==SDL_MOUSEMOTION?event.motion.x:event.button.x)+.5)*pixelsX;
        const double y=finger?event.tfinger.y*wh*pixelsY:((event.type==SDL_MOUSEMOTION?event.motion.y:event.button.y)+.5)*pixelsY;
        auto apply=[this](const auto& batch){return ApplyDanaScreen(batch);};
        if(down) {
            if(!finger&&id!=SDL_BUTTON_LEFT&&id!=SDL_BUTTON_MIDDLE)return true;
            const int hit=DanaHit(x,y);
            if(hit>=0&&(finger||id!=SDL_BUTTON_MIDDLE)) {
                if(danaLayout.resolved=="full") {
                    const auto scan=*DanaScan5::Named(danaKeyboardArt().keys[hit].name);
                    if(!danaScreen.Down(touch,id,{scan},apply))return true;
                } else {
                    const auto key=danaCompactKeys(danaView.page,danaLayout.portrait)[hit];
                    if(!key.action.empty()) {
                        if(auto scan=DanaScan5::Named(key.action))danaScreen.Modifier(*scan,apply);
                        else {
                            CancelDanaPointers();danaView.page=key.action;controlsDirty=true;NotifyDanaView();
                        }
                        return true;
                    }
                    if(!danaScreen.Down(touch,id,key.chord,apply))return true;
                }
                danaPointers[{touch,id}]={hit,false,false,x,y};
            } else {
                int gx=0,gy=0;
                if(!danaLayout.GuestPoint(x,y,gx,gy))return true;
                const bool pan=danaView.pointer=="pan"||(!finger&&id==SDL_BUTTON_MIDDLE);
                if(!pan&&danaPen)return true;
                if(pan)CancelDanaPointers();
                danaPointers[{touch,id}]={-1,!pan,pan,x,y};
                if(!pan){danaPen=true;gSession->QueuePenEvent(PenEvent::down(gx,gy));}
            }
            if(mouse)SDL_CaptureMouse(SDL_TRUE);
        } else {
            // A mouse motion has no button field; move each captured mouse owner.
            for(auto it=danaPointers.begin();it!=danaPointers.end();) {
                if(it->first.first!=touch||(finger||up ? it->first.second!=id:false)) {++it;continue;}
                auto& pointer=it->second;
                bool release=up;
                if(pointer.pan&&!up) {
                    danaView.panX=std::clamp(danaLayout.panX+(pointer.x-x)/danaLayout.scale,0.,560.);
                    danaView.panY=std::clamp(danaLayout.panY+(pointer.y-y)/danaLayout.scale,0.,160.);
                    int w=0,h=0;SDL_GetRendererOutputSize(renderer,&w,&h);
                    danaLayout=DanaViewLayout::Make(w,h,DanaViewShown());NotifyDanaView();
                } else if(pointer.pen&&!up) {
                    int gx=0,gy=0;
                    if(danaLayout.GuestPoint(x,y,gx,gy))gSession->QueuePenEvent(PenEvent::down(gx,gy));else release=true;
                } else if(pointer.key>=0&&!up&&DanaHit(x,y)!=pointer.key)release=true;
                pointer.x=x;pointer.y=y;
                if(release) {
                    if(pointer.pen){gSession->QueuePenEvent(PenEvent::up());danaPen=false;}
                    danaScreen.Up(it->first.first,it->first.second,apply);
                    it=danaPointers.erase(it);
                } else ++it;
            }
            if(mouse&&danaPointers.empty())SDL_CaptureMouse(SDL_FALSE);
        }
        return true;
    }

    // A window point in device pixels; false outside the device when fitted.
    bool DevicePoint(int windowX, int windowY, int& x, int& y) const {
        if (fit == WindowFit::none) {
            x = int(windowX / options.windowScale);
            y = int(windowY / options.windowScale);
            return true;
        }
        const float fx = (windowX - layout.x) / layout.scaleX, fy = (windowY - layout.y) / layout.scaleY;
        x = int(floor(fx));
        y = int(floor(fy));
        return fx >= 0 && fy >= 0 && x < DeviceWidth() && y < DeviceHeight();
    }

    // The IR printer has a job coming in or a link up (frondIr::IrPrinter::NeedsGuest).
    bool PrinterNeedsGuest() {
        return irTransport && irTransport->PrinterNeedsGuest();
    }

    bool IsHandspringTreoKeyboard() const {
        switch (profile->art) {
            case DeviceArt::treo90: case DeviceArt::treo180: case DeviceArt::treo270:
            case DeviceArt::treo300: return true;
            default: return false;
        }
    }

    // The phone boards scan the standard letters through their GPIO matrix. The Treo 90 and
    // the remaining screen-key legends use Palm text input.
    void SetTreoKey(KeyId key, bool down) {
        const int index = key - treoKey(0);
        if (down) pressed |= deviceKeyBit(key);
        else pressed &= ~deviceKeyBit(key);
        if (index == 20 || index == 30) {
            if (down && index == 30 && std::exchange(treoOption, false)) {
                gSession->QueueKeyboardEvent(KeyboardEvent(findChr, commandKeyMask));
                treoShift = false;
            } else if (down) {
                auto& modifier = index == 20 ? treoOption : treoShift;
                modifier = !modifier;
            }
            return;
        }
        constexpr char optionCharacters[] = "\0@$/*123#\"%()-+456'\0\0:!?'789";
        const char letter = index < int(sizeof(treoCharacters) - 1) ? treoCharacters[index] : 0;
        if (!down) {
            if (treoMatrixKeys & deviceKeyBit(key)) {
                if (auto* board = TreoKeyboard()) board->SetKeyboardKey(letter, false);
                treoMatrixKeys &= ~deviceKeyBit(key);
            }
            return;
        }
        const bool option = std::exchange(treoOption, false);
        const bool shift = std::exchange(treoShift, false);
        uint16 value = letter;
        if (key == treoKey(35)) {
            gSession->QueueKeyboardEvent(KeyboardEvent(option || shift ? launchChr : menuChr, commandKeyMask));
            return;
        }
        if (option && index == 0) {
            gSession->QueueKeyboardEvent(KeyboardEvent(hardContrastChr, commandKeyMask));
            return;
        }
        if (option && index < int(sizeof(optionCharacters) - 1) && optionCharacters[index])
            value = optionCharacters[index];
        else if (shift && letter >= 'a' && letter <= 'z')
            value = letter - 'a' + 'A';
        else if (!option && !shift && letter) {
            if (auto* board = TreoKeyboard(); board && board->SetKeyboardKey(letter, true)) {
                treoMatrixKeys |= deviceKeyBit(key);
                return;
            }
        }
        if (value) gSession->QueueKeyboardEvent(value);
    }

    // The Treo 180, 180g, 270 and 300 boards: the radio and the lid.
    EmRegsVZTreo* TreoPhone() const {
        if (!deviceTypeIsTreoPhone5(profile->deviceType)) return nullptr;
        return dynamic_cast<EmRegsVZTreo*>(EmBankRegs::GetSubBank(0xfffff900, 2));
    }
    bool LidClosed() const {
        const auto* phone = TreoPhone();
        return phone && !phone->LidOpen();
    }

    // Tells the front end when the Treo lid moves, from the drawn lid, the console or the menu.
    void ServiceLid() {
        const auto* phone = TreoPhone();
        if (!phone) return;
        const string state = phone->LidOpen() ? "open" : "closed";
        if (state == lastLid) return;
        lastLid = state;
#ifdef __ANDROID__
        frondTreoLidChanged(state == "open");
#else
        if (desktop) desktop->Event("treo-lid", state);
#endif
    }

    int16_t PullMicrophone(unsigned rate) {
        if (micToneHz <= 0) {
            const auto mic = microphone.Source();
            return mic.pull(mic.context, AudioInputRoute::internalMic, rate, 1);
        }
        micTonePhase += micToneHz / rate;
        micTonePhase -= std::floor(micTonePhase);
        return int16_t(std::lround(8192 * std::sin(2 * 3.141592653589793 * micTonePhase)));
    }

    void ServiceMicrophone() {
        if (!profile->capabilities.microphone) return;
        AudioInputDemand demand;
        const auto* phone = TreoPhone();
        const auto* acerDsp = AcerDsp();
        auto* handEra = HandEra();
        const unsigned handEraRate = handEra ? handEra->MicrophoneRate() : 0;
        const auto* legend = LegendP168();
        const unsigned legendRate = legend ? legend->RecordingRate() : 0;
        demand.active = (phone && phone->CallVoiceActive()) || (acerDsp && acerDsp->Recording()) ||
                        handEraRate || legendRate;
        demand.route = AudioInputRoute::internalMic;
        demand.rateNumerator = handEraRate ? handEraRate : legendRate ? legendRate :
            acerDsp ? EmRegsAcerDSP::RecordRate : frondRadio::CallVoice::voiceRate;
        demand.rateDenominator = 1;
        microphone.Service(demand);
    }

    Reply MicrophoneControl(const string& command, const string& argument) {
        if (command == "microphone-epoch") return {true, "microphone", to_string(microphone.Epoch())};
        if (command == "microphone-state") return {true, "microphone", microphone.State()};
        if (!profile->capabilities.microphone) return {false, "unsupported", "This device has no emulated microphone."};
        // Capture needs SDL audio even with sound off, when OpenAudio() never ran.
        if (argument != "off" && !SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
            return {false, "microphone", string("No audio: ") + SDL_GetError()};
        if (argument.rfind("on-return:", 0) == 0) {
            const auto number = argument.substr(10);
            if (number.empty() || number.size() > 19 || number.find_first_not_of("0123456789") != string::npos)
                return {false, "argument", "Invalid capture request."};
            if (!microphone.ArmOnForeground(stoull(number))) return {false, "expired", "Capture request expired."};
            return {true, "microphone", "pending"};
        }
        if (argument != "on" && argument != "off") return {false, "argument", "Use on or off."};
        if (argument == "off") microphone.Disarm();
        else if (!microphone.Arm()) return {false, "microphone", microphone.State()};
        return {true, "microphone", microphone.State()};
    }

    EmRegsVZTreo* TreoKeyboard() const {
        if (profile->deviceType != deviceTypeTreo180 && profile->deviceType != deviceTypeTreo270 &&
            profile->deviceType != deviceTypeTreo300) return nullptr;
        return dynamic_cast<EmRegsVZTreo*>(EmBankRegs::GetSubBank(0xfffff900, 2));
    }

    static char TreoKeyboardCharacter(SDL_Scancode scan) {
        if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z) return char('a' + scan - SDL_SCANCODE_A);
        switch (scan) {
            case SDL_SCANCODE_BACKSPACE: return '\b';
            case SDL_SCANCODE_RETURN: return '\n';
            case SDL_SCANCODE_PERIOD: return '.';
            case SDL_SCANCODE_SPACE: return ' ';
            default: return 0;
        }
    }

    // Lifts the pen and any held key, when the window loses focus or the app is hidden.
    // keepReplay leaves a replay that hasn't started yet, like one from --input-replay.
    void ReleaseInput(bool cancel=true, bool keepReplay=false) {
        if (!keepReplay) replay=Replay();
        if(deviceTypeIsDana5(profile->deviceType)) {
            CancelDanaPointers();danaScreen.Clear();danaReleases.clear();
            danaInput.Clear();danaHostKeys.Clear();danaRepeats.Clear();danaX11Keys.Clear();EmHAL::ReleaseDanaInput(cancel);
        }
        if (penDown) gSession->QueuePenEvent(PenEvent::up());
        penDown = false;
        mouseKey = keyInvalid;
        ReleaseHostKeyboard();
        tungstenWHostHeld.fill(false);
        tungstenWMatrixText = '\0';
        if (auto* treo = TreoKeyboard()) treo->ReleaseKeyboard();
        if (auto* board = Redwood()) {
            redwoodHostHeld.fill(false);
            redwoodText.clear();
            board->ReleaseKeyboard();
            board->SetCaptureButton(false);
            for (int i = 0; i < 42; ++i) pressed &= ~deviceKeyBit(redwoodKey(i / 7, i % 7));
        }
        if (TungstenW()) {
            for (int i = 0; i < tungstenWKeyCount; ++i)
                if (pressed & deviceKeyBit(tungstenWKey(i))) SetKey(tungstenWKey(i), false);
        }
        touch.ReleaseAll();
        if (IsHandspringTreoKeyboard()) {
            for (int i = 0; i < treoKeyCount; ++i) pressed &= ~deviceKeyBit(treoKey(i));
            treoMatrixKeys = {};
            treoOption = treoShift = false;
        }
        keyHolds.Clear();
        controllers.Forget();
        for (KeyId key : {keyIdHard1, keyIdHard2, keyIdHard3, keyIdHard4, keyIdUp, keyIdDown, keyIdPower,
                          keyIdJogUp, keyIdJogDown, keyIdJogPress, keyIdBack})
            if (pressed & deviceKeyBit(key)) SetKey(key, false);
    }

    // Game controllers press keys through the map like the other sources, counted with their holds.
    void ApplyControllers() { controllers.Update([this](KeyId key, bool down) { Key(key, down); }); }
    void SetControllerMap(const string& text) {
        controllers.SetMap(text, [this](KeyId key, bool down) { Key(key, down); });
        OpenControllers();
    }
    // "controller on" to the launcher once a game controller is plugged in, "off" once none is.
    void ControllerPresence() {
        if (!desktop || !SDL_WasInit(SDL_INIT_GAMECONTROLLER)) return;
        bool any = false;
        for (int i = 0; i < SDL_NumJoysticks() && !any; ++i) any = SDL_IsGameController(i);
        StateChanged("controller", lastController, any ? "on" : "off");
    }
    // Opens the controllers already connected once the map has keys; SDL then reports their events.
    void OpenControllers() {
        if (!controllers.Wanted() || !SDL_WasInit(SDL_INIT_GAMECONTROLLER)) return;
        for (int i = 0; i < SDL_NumJoysticks(); ++i)
            if (SDL_IsGameController(i) && !SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i)))
                SDL_GameControllerOpen(i);
    }

    void PollWindow() {
        const auto& controls = deviceControls(profile->art);
        if(deviceTypeIsDana5(profile->deviceType))RetryDanaReleases();
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            microphone.AppEventOnDeviceThread(event.type);
            if (event.type == SDL_APP_WILLENTERBACKGROUND) microphone.PumpCapture();
#ifndef __ANDROID__
            if (event.type == SDL_WINDOWEVENT) {
                if (event.window.event == SDL_WINDOWEVENT_MINIMIZED || event.window.event == SDL_WINDOWEVENT_HIDDEN)
                    microphone.AppEventOnDeviceThread(SDL_APP_WILLENTERBACKGROUND);
                if (event.window.event == SDL_WINDOWEVENT_RESTORED || event.window.event == SDL_WINDOWEVENT_SHOWN)
                    microphone.AppEventOnDeviceThread(SDL_APP_DIDENTERFOREGROUND);
            }
#endif
            if (event.type == SDL_AUDIODEVICEREMOVED && event.adevice.iscapture) microphone.Removed(event.adevice.which);
            if(deviceTypeIsDana5(profile->deviceType) && DanaPointerEvent(event))continue;
            switch (event.type) {
                case SDL_QUIT:
                    ReleaseInput();
                    // The desktop decides: it saves, then sends quit.
                    if (desktop) desktop->Event("close");
                    else quit = true;
                    break;
                case SDL_WINDOWEVENT:
                    if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) Layout();
                    // Hidden events from opening the window must keep balanced input from the loaded session
                    // and a replay from --input-replay.
                    if(deviceTypeIsDana5(profile->deviceType) && (event.window.event==SDL_WINDOWEVENT_HIDDEN||
                        event.window.event==SDL_WINDOWEVENT_MINIMIZED))ReleaseInput(windowPolled,!windowPolled);
                    // Focus moving to the desktop app's own window keeps the controllers on.
                    if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST || event.window.event == SDL_WINDOWEVENT_HIDDEN ||
                        event.window.event == SDL_WINDOWEVENT_MINIMIZED)
                        controllers.SetFocused(appActive && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST,
                                               [this](KeyId key, bool down) { Key(key, down); });
                    if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED || event.window.event == SDL_WINDOWEVENT_SHOWN ||
                        event.window.event == SDL_WINDOWEVENT_RESTORED)
                        controllers.SetFocused(true, [this](KeyId key, bool down) { Key(key, down); });
                    if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {windowFocused=true;ApplyKeyboardGrab();}
                    if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                        // Initial focus events must keep balanced input from the loaded session and the replay.
                        if(windowFocused) ReleaseInput(windowPolled,!windowPolled);
                        windowFocused=false;
                        ApplyKeyboardGrab();
                    }
                    break;
                case SDL_RENDER_TARGETS_RESET:
                    controlsDirty = true;
                    break;
                case SDL_CONTROLLERDEVICEADDED:
                    if (controllers.Wanted() &&
                        !SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(event.cdevice.which)))
                        SDL_GameControllerOpen(event.cdevice.which);
                    ControllerPresence();
                    break;
                case SDL_CONTROLLERDEVICEREMOVED:
                    if (auto* controller = SDL_GameControllerFromInstanceID(event.cdevice.which))
                        SDL_GameControllerClose(controller);
                    controllers.Remove(event.cdevice.which, [this](KeyId key, bool down) { Key(key, down); });
                    ControllerPresence();
                    break;
                // SDL reports an unopened controller's removal only as a joystick.
                case SDL_JOYDEVICEREMOVED:
                    ControllerPresence();
                    break;
                case SDL_CONTROLLERAXISMOTION: {
                    PadReading& pad = controllers.Pad(event.caxis.which);
                    const int16_t value = event.caxis.value;
                    switch (event.caxis.axis) {
                        case SDL_CONTROLLER_AXIS_LEFTX: pad.leftX = value; break;
                        case SDL_CONTROLLER_AXIS_LEFTY: pad.leftY = value; break;
                        case SDL_CONTROLLER_AXIS_RIGHTX: pad.rightX = value; break;
                        case SDL_CONTROLLER_AXIS_RIGHTY: pad.rightY = value; break;
                        case SDL_CONTROLLER_AXIS_TRIGGERLEFT: pad.leftTrigger = value; break;
                        case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: pad.rightTrigger = value; break;
                        default: break;
                    }
                    ApplyControllers();
                    break;
                }
                case SDL_CONTROLLERBUTTONDOWN:
                case SDL_CONTROLLERBUTTONUP: {
                    // PadKey numbers the buttons as SDL does (checked in the ARM core's SdlEventHandler).
                    const int button = event.cbutton.button;
                    if (button < 0 || button >= padButtonCount) break;
                    PadReading& pad = controllers.Pad(event.cbutton.which);
                    if (event.type == SDL_CONTROLLERBUTTONDOWN) pad.buttons |= uint32_t(1) << button;
                    else pad.buttons &= ~(uint32_t(1) << button);
                    ApplyControllers();
                    break;
                }
                case SDL_RENDER_DEVICE_RESET:
                    ResetRenderer();
                    break;
                case SDL_APP_DIDENTERBACKGROUND:
                    hostCamera.Disarm();
                    hidden = true;
                    ReleaseInput();
                    break;
                case SDL_APP_DIDENTERFOREGROUND:
                    hidden = false;
                    Layout();
                    break;
                case SDL_FINGERDOWN:
                case SDL_FINGERMOTION:
                case SDL_FINGERUP: {
                    const auto& f = event.tfinger;
                    if (event.type == SDL_FINGERUP) {
                        touch.Up(f.touchId, f.fingerId);
                        break;
                    }
                    int windowWidth = 0, windowHeight = 0;
                    SDL_GetWindowSize(window, &windowWidth, &windowHeight);
                    float fx = 0, fy = 0;
                    RawFingers::Take(f, fx, fy);
                    int x = 0, y = 0;
                    const bool inside = DevicePoint(int(floor(fx * windowWidth)), int(floor(fy * windowHeight)), x, y);
                    if (event.type == SDL_FINGERDOWN) touch.Down(f.touchId, f.fingerId, x, y, inside, penDown);
                    else touch.Move(f.touchId, f.fingerId, x, y);
                    break;
                }
                case SDL_MOUSEBUTTONDOWN:
                case SDL_MOUSEBUTTONUP:
                case SDL_MOUSEMOTION: {
#ifdef _WIN32
                    if (event.type == SDL_MOUSEBUTTONDOWN && options.windowHidden) focusEmbeddedWindow(window);
#endif
                    // SDL's touch-to-mouse copies of the fingers above.
                    if (frondInput::Pointer(event).duplicate) break;
                    const bool down = event.type == SDL_MOUSEBUTTONDOWN;
                    if (event.type != SDL_MOUSEMOTION && event.button.button != SDL_BUTTON_LEFT) break;
                    const int mx = event.type == SDL_MOUSEMOTION ? event.motion.x : event.button.x;
                    const int my = event.type == SDL_MOUSEMOTION ? event.motion.y : event.button.y;
                    int x = 0, y = 0;
                    const bool inside = DevicePoint(mx, my, x, y);
                    if (event.type == SDL_MOUSEBUTTONUP) {
                        if (penDown) gSession->QueuePenEvent(PenEvent::up());
                        if (mouseKey != keyInvalid) Key(mouseKey, false);
                        penDown = false;
                        mouseKey = keyInvalid;
                    } else if (down) {
                        if (!inside) break;
                        const auto hit = HitAt(x, y);
                        if (hit.pen) {
                            if (touch.PenActive()) break;
                            penDown = true;
                            gSession->QueuePenEvent(PenEvent::down(hit.x, hit.y));
                        } else if (hit.key != keyInvalid) {
                            mouseKey = hit.key;
                            Key(mouseKey, true);
                        }
                    } else if (penDown) {
                        const auto hit = HitAt(x, y, true);
                        gSession->QueuePenEvent(PenEvent::down(hit.x, hit.y));
                    }
                    break;
                }
                case SDL_SYSWMEVENT:
                    if (const auto time = x11PointerTime(pointerWindow, event.syswm.msg))
                        desktop->Event("pointer-press", std::to_string(*time));
                    if (const auto scan = danaX11Keys.NativeEvent(event.syswm.msg)) ApplyDanaHostKey(*scan,false);
                    break;
                case SDL_TEXTINPUT: {
                    const auto c = static_cast<unsigned char>(event.text.text[0]);
                    if (deviceTypeIsDana5(profile->deviceType) || serialTransport->KeyboardMode()) break;
                    if (Redwood()) {
                        frondSync::Bytes text;
                        if (frondSync::EncodePalmPimText(event.text.text, text))
                            redwoodText.insert(redwoodText.end(), text.begin(), text.end());
                        break;
                    }
                    const char matrixText = std::exchange(tungstenWMatrixText, '\0');
                    if (matrixText && c == matrixText && event.text.text[1] == '\0') break;
                    if (TreoKeyboard() && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                           c == ' ' || c == '.')) break;
                    if (c && c < 0x80) gSession->QueueKeyboardEvent(char(c));
                    break;
                }
                case SDL_KEYDOWN:
                case SDL_KEYUP: {
                    const bool keyDown = event.type == SDL_KEYDOWN;
                    if (desktop) {
                        if (const auto name = shortcutName(event.key.keysym.sym, event.key.keysym.mod,
                                                          deviceTypeIsDana5(profile->deviceType) || serialTransport->KeyboardMode())) {
                            if (keyDown && !event.key.repeat) desktop->Event("shortcut", *name);
                            break;
                        }
                    }
                    if(deviceTypeIsDana5(profile->deviceType)) {
                        const auto native = danaX11Keys.Translated(event.key.keysym.scancode,keyDown);
                        if (native) {
                            if (*native) ApplyDanaHostKey(event.key.keysym.scancode,keyDown);
                            break;
                        }
                        const bool retap=keyDown && danaRepeats.Retap(event.key.keysym.scancode,event.key.repeat!=0,SDL_GetTicks());
                        if(event.key.repeat && !retap) break;
                        if(retap) ApplyDanaHostKey(event.key.keysym.scancode,false);
                        ApplyDanaHostKey(event.key.keysym.scancode,keyDown);
                        break;
                    }
                    // The Palm Portable Keyboard takes every key it has; the rest keep their uses.
                    if (serialTransport->KeyboardMode() || hostKeyboardHeld[event.key.keysym.scancode]) {
                        if (event.key.repeat && portableKeyboardKey(event.key.keysym.scancode)) break;
                        if (HostKeyboardKey(event.key.keysym.scancode, keyDown)) break;
                    }
                    if (Redwood()) {
                        const auto scan = event.key.keysym.scancode;
                        KeyId key = keyInvalid;
                        if (scan == SDL_SCANCODE_F6) key = keyIdRedwoodSwivel;
                        else if (redwoodCamera && scan == SDL_SCANCODE_F7) key = keyIdCameraRotate;
                        else if (redwoodCamera && scan == SDL_SCANCODE_F8) key = keyIdCapture;
                        else if (ApplyRedwoodHostKey(event.key.keysym, keyDown, event.key.repeat)) break;
                        if (key != keyInvalid) {
                            if (!event.key.repeat) Key(key, keyDown);
                            break;
                        }
                    }
                    if (TungstenW() && TungstenWHostKey(event.key.keysym, keyDown, event.key.repeat)) break;
                    if (TreoKeyboard()) {
                        const char letter = TreoKeyboardCharacter(event.key.keysym.scancode);
                        if (letter) {
                            const auto index = std::string_view(treoCharacters, sizeof(treoCharacters) - 1).find(letter);
                            if (!event.key.repeat && index != std::string_view::npos)
                                Key(treoKey(int(index)), keyDown);
                            break;
                        }
                    }
                    KeyId key = keyInvalid;
                    switch (event.key.keysym.sym) {
                        case SDLK_F1: key = keyIdHard1; break;
                        case SDLK_F2: key = keyIdHard2; break;
                        case SDLK_F3: key = keyIdHard3; break;
                        case SDLK_F4: key = keyIdHard4; break;
                        case SDLK_F5:
                            if (deviceTypeIsPalmVII5(profile->deviceType)) key = keyIdAntenna;
                            break;
                        case SDLK_UP: key = keyIdUp; break;
                        case SDLK_DOWN: key = keyIdDown; break;
                        case SDLK_ESCAPE: key = keyIdPower; break;
                        default: break;
                    }
                    // The Jog Dial: Page Up and Page Down turn it, End presses it and Home is Back.
                    if (controls.sideTabWidth > 0 || profile->deviceType == deviceTypeHandEra330) {
                        switch (event.key.keysym.sym) {
                            case SDLK_PAGEUP: key = keyIdJogUp; break;
                            case SDLK_PAGEDOWN: key = keyIdJogDown; break;
                            case SDLK_END: key = keyIdJogPress; break;
                            case SDLK_HOME: key = keyIdBack; break;
                            default: break;
                        }
                    }
                    if (key != keyInvalid) {
                        if (!event.key.repeat) Key(key, keyDown);
                        break;
                    }
                    if (!keyDown) break;
                    switch (event.key.keysym.sym) {
                        case SDLK_RETURN: gSession->QueueKeyboardEvent('\n'); break;
                        case SDLK_BACKSPACE: gSession->QueueKeyboardEvent(chrBackspace); break;
                        case SDLK_TAB: gSession->QueueKeyboardEvent(chrHorizontalTabulation); break;
                        case SDLK_LEFT: gSession->QueueKeyboardEvent(chrLeftArrow); break;
                        case SDLK_RIGHT: gSession->QueueKeyboardEvent(chrRightArrow); break;
                        default: break;
                    }
                    break;
                }
            }
        }
        if (!gSession->IsPowerOn()) redwoodText.clear();
        while (!redwoodText.empty() && EmPalmOS::TryQueueKeyboardEvent(redwoodText.front()))
            redwoodText.pop_front();
        windowPolled=true;
    }

    const Options& options;
    std::atomic<bool> rumbleOff{options.disableRumble};  // the rumble setting, live from the desktop
    const DeviceProfile5* profile;
    SessionMetadata metadata;
    FILE* pa1Trace;
    Lcd68k lcd;
    Replay replay;
    Console console;
    Speed speed{};
    bool danaResetAtOriginal{false};
    double guestSeconds{0};
    double measuredHz{0};
    pair<double, double> speedMark{0, 0};
    bool quit{false};
    bool smooth{false};
    SDL_Window* window{nullptr};
    bool windowFocused{false}, windowPolled{false}, keyboardGrabWanted{false}, keyboardGrabbed{false};
    // Host keys down on the Palm Portable Keyboard, and how many host keys hold each matrix code.
    std::array<bool, SDL_NUM_SCANCODES> hostKeyboardHeld{};
    std::array<bool, SDL_NUM_SCANCODES> tungstenWHostHeld{};
    std::array<bool, SDL_NUM_SCANCODES> redwoodHostHeld{};
    std::deque<uint8_t> redwoodText;
    char tungstenWMatrixText{0};
    std::array<int, 0x60> hostKeyboardCodes{};
    // The desktop app is in front (app-active); controllers count then even without window focus.
    bool appActive{false};
    SDL_Renderer* renderer{nullptr};
    SDL_Texture* lcdTexture{nullptr};
    SDL_Texture* silkscreenTexture{nullptr};
    SDL_Texture* lidTexture{nullptr};
    SDL_Texture* controlsTexture{nullptr};
    // A fitted window's device, drawn at its output size and copied to devicePlace (output pixels).
    SDL_Texture* deviceTexture{nullptr};
    SDL_Rect devicePlace{};
    WindowFit fit{WindowFit::none};
    // The jog panel's placement, which sets the window's width and where the LCD sits.
    DeviceControlView view{};
    WindowLayout layout;
    float pixelsX{1}, pixelsY{1}, artScale{1};
    frondNotifications::Output attention;
    bool controlsDirty{true};
    DeviceKeyMask treoMatrixKeys{};
    bool treoOption{false}, treoShift{false};
    DeviceKeyMask shownPressed{0};
    bool shownKeyboardLit{false};  // the Treo keyboard backlight as last drawn
    // Android has the app in the background.
    bool hidden{false};
    DeviceKeyMask pressed{0};
    bool penDown{false};
    KeyId mouseKey{keyInvalid};
    KeyHolds68k keyHolds;
    Controllers68k controllers{*profile};
    DanaInput5 danaInput;
    DanaViewState danaView;
    // Screen only (--hide-buttons, display buttons=off): the Dana's on-screen keyboard is left out too.
    bool danaBare{false};
    DanaViewLayout danaLayout;
    DanaScreenKeys danaScreen;
    DanaKeysHeld danaShown;
    string lastDanaView;
    string lastController;
    bool danaPen{false};
    struct DanaPointer {int key;bool pen,pan;double x,y;};
    map<pair<int64_t,int64_t>,DanaPointer> danaPointers;
    map<pair<int,uint8_t>,DanaScan5> danaReleases;
    DanaHostKeys danaHostKeys;
    DanaRepeats danaRepeats;
    DanaX11Keys danaX11Keys;
    unsigned long pointerWindow{0};
    // Fingers: held buttons and the pen, besides the mouse.
    struct TouchHost : TouchSink68k {
        explicit TouchHost(Runner& runner) : runner(runner) {}
        bool DirectTouch(int64_t touch) override { return SDL_GetTouchDeviceType(touch) == SDL_TOUCH_DEVICE_DIRECT; }
        KeyId KeyAt(int x, int y) override { return runner.HitAt(x, y).key; }
        bool KeyBeforePen(int x, int y) override { return runner.HitAt(x, y).key != keyInvalid; }
        void PenDown(int x, int y) override {
            const auto hit = runner.HitAt(x, y, true);
            gSession->QueuePenEvent(PenEvent::down(hit.x, hit.y));
        }
        void PenUp() override { gSession->QueuePenEvent(PenEvent::up()); }
        void KeyDown(KeyId key) override { runner.Key(key, true); }
        void KeyUp(KeyId key) override { runner.Key(key, false); }
        Runner& runner;
    } touchHost{*this};
    Touch68k touch{touchHost, 1 << 20, InputHeight()};
    Piezo68k piezo;
    WavWriter68k wav;
    bool wavOpen{false};
    vector<int16_t> samples;
    SDL_AudioDeviceID audio{0};
    bool soundOn{true};
    EmEvent<double, double>::HandleT pwmHandler{0};
    unique_ptr<GdbStub> gdb;
    unique_ptr<DesktopChannel> desktop;
    optional<PalmNetPage> palmNetPage;
    bool desktopQuit{false};
    // The save when the desktop went away failed; the core exits 1.
    bool saveFailed{false};
    // A desktop save writing on saveJob; at most one.
    struct PendingSave {
        SessionSnapshot snapshot;
        string path, id;
        chrono::steady_clock::time_point started;
        double blockedMs{}, encodeMs{}, writeMs{};
        uint64_t guestCycles{};
        bool snapshotLinked{}, ok{}, springboardOk{true};
        string springboardPath;
        vector<uint8_t> springboard;
    };
    unique_ptr<PendingSave> pendingSave;
    BackgroundJob saveJob;
    bool desktopMode{false};
    HostCamera hostCamera;
    EmRegsMQLCDControlT2* redwoodCamera{nullptr};
    string lastCamera;
    SdlMicrophone microphone;
    frondRadio::CallVoice callVoice{Piezo68k::kRate};
    double micToneHz{0}, micTonePhase{0};
    string lastMicrophone;
    string lastLid;
    string lastSerial, lastInfrared, lastUsb, lastSync, serialError, infraredError;
    bool syncUsbPending{false};  // sync-start waits for USB enumeration
    bool syncUsbButtonPressed{false};
    std::chrono::steady_clock::time_point syncUsbReadyBy;
    bool cfPeerSeen{false};
    HostLink68k serialLink, irLink, modemSyncLink;
    ModemTransport68k* serialTransport{nullptr};
    IrPhoneTransport68k* irTransport{nullptr};
};

bool parseOptions(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const string arg = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        auto number = [&](double low, double high, double& out) {
            const char* v = value();
            char* end = nullptr;
            out = v ? strtod(v, &end) : 0;
            return v && !*end && out >= low && out <= high;
        };
        double n = 0;
        if (arg == "--rom") {
            const char* v = value();
            if (!v || !options.image.empty()) return false;
            options.image = v;
        } else if (arg == "--device") {
            const char* v = value();
            if (!v) return false;
            options.device = v;
        } else if(arg=="--dana-view") {
            const char* v=value();DanaViewState state;string error;
            if(!v||!state.Parse(v,error))return false;
            options.danaView=v;
        } else if (arg == "--any-firmware") {
            gAnyFirmware = true;
        } else if (arg == "--check-rom") {
            options.checkOnly = true;
        } else if (arg == "--run-for") {
            if (!number(0.001, 3600, options.runFor)) return false;
        } else if (arg == "--framebuffer-output") {
            const char* v = value();
            if (!v) return false;
            options.framebufferOutput = v;
        } else if (arg == "--input-replay") {
            const char* v = value();
            if (!v) return false;
            options.inputReplay = v;
        } else if (arg == "--battery") {
            const char* v = value();
            if (!v || !BatteryPower::Parse(v, gBattery)) return false;
        } else if (arg == "--speed") {
            const char* v = value();
            if (v && IsSpeed8x(v)) cerr << "--speed " << kSpeed8x68k << endl;
            if (!v || !ParseSpeed68k(v, options.speed)) return false;
        } else if (arg == "--contrast") {
            if (!number(0, 100, n) || n != int(n)) return false;
            options.contrast = int(n);
        } else if (arg == "--window-scale") {
            if (!number(1, 8, n)) return false;
            options.windowScale = float(n);
        } else if (arg == "--no-sound" || arg == "-q") {
            options.sound = false;
        } else if (arg == "--clipboard") {
            options.clipboard = true;
        } else if (arg == "--no-rumble") {
            options.disableRumble = true;
        } else if (arg == "--no-web-pages") {
            options.webPages.on = false;
        } else if (arg == "--web-block-local") {
            options.webPages.blockLocal = true;
        } else if (arg == "--web-cookies") {
            const char* v = value();
            if (!v) return false;
            options.webPages.cookieFile = v;
        } else if (arg == "--controller-map") {
            const char* v = value();
            if (!v) return false;
            options.controllerMap = v;
        } else if (arg == "--audio-output") {
            const char* v = value();
            if (!v) return false;
            options.audioOutput = v;
        } else if (arg == "--serial" || arg == "--irda") {
            const char* v = value();
            HostLink68k::Kind kind;
            uint16_t port;
            string path;
            if (!v || (!(arg == "--serial" && (string(v) == "modem" || string(v) == "ppp" || string(v) == "keyboard")) &&
                       !(arg == "--irda" && (string(v) == "phone" || string(v) == "printer" || string(v) == "sync")) &&
                       !HostLink68k::Parse(v, kind, port, &path)))
                return false;
            (arg == "--serial" ? options.serial : options.irda) = v;
        } else if (arg == "--sync-network") {
            options.syncNetwork = true;
        } else if (arg == "--sync-folder" || arg == "--sync-profile" || arg == "--sync-machine" || arg == "--sync-user") {
            const char* v = value();
            if (!v) return false;
            (arg == "--sync-folder" ? options.syncFolder : arg == "--sync-profile" ? options.syncProfile
                                    : arg == "--sync-machine" ? options.syncMachine : options.syncUser) = v;
        } else if (arg == "--modem-sync") {
            const char* v = value();
            HostLink68k::Kind kind;
            uint16_t port;
            string path;
            if (!v || !HostLink68k::Parse(v, kind, port, &path)) return false;
            options.modemSync = v;
        } else if (arg == "--test-cf-modem") {
            options.testCfModem = true;
        } else if (arg == "--gdb") {
            if (!number(1, 65535, n) || n != int(n)) return false;
            options.gdbPort = uint16_t(n);
        } else if (arg == "--pa1-trace") {
            const char* v = value();
            if (!v || !*v) return false;
            options.pa1TracePath = v;
        } else if (arg == "--trace-ir-remote") {
            options.irRemoteTrace = true;
        } else if (arg == "--tone-log") {
            options.toneLog = true;
        } else if (arg == "--smooth-lcd") {
            options.smooth = true;
        } else if (arg == "--window-fit") {
            const char* v = value();
            if (!v || !parseWindowFit(v, options.fit, &options.fixedScale)) return false;
        } else if (arg == "--window-hidden") {
            options.windowHidden = true;
        } else if (arg == "--window-background") {
            const char* v = value();
            if (!v || !parseWindowColour(v, options.windowBackground)) return false;
        } else if (arg == "--audio-period") {
            if (!number(64, 8192, n) || n != int(n)) return false;
            options.audioPeriod = int(n);
        } else if (arg == "--desktop-socket") {
            const char* v = value();
            if (!v) return false;
            options.desktopSocket = v;
        } else if (arg == "--save-on-disconnect") {
            const char* v = value();
            if (!v || !frondPosix::IsAbsolutePath(v)) return false;
            options.saveOnDisconnect = v;
        } else if (arg == "--wifi-security") {
            const char* mode = value();
            if (!mode || (string(mode) != "wep" && string(mode) != "open")) return false;
            frondNet::WifiLab::Current().mode = mode;
        } else if (arg == "--usb") {
            // A device without a USB cradle takes it and ignores it, as the desktop passes it to all.
            const char* v = value();
            if (!v) return false;
            options.usb = v;
        } else if (arg == "--jog-controls") {
            const char* v = value();
            JogPlacement placement;
            if (!v || !parseJogPlacement(v, placement)) return false;
            options.jog = placement;
        } else if (arg == "--work-folder") {
            const char* v = value(); if (!v) return false;
            options.workFolder = v;
        } else if (arg == "--nand" || arg == "--engine" ||
                   arg == "--bluetooth") {
            // The desktop's options for ARM devices and their cards; a IIIx has none of these.
            if (!value()) return false;
            cout << "frond-68k: ignoring " << arg << endl;
        } else if (arg == "--sd-attach" || arg == "--sd2-attach") {
            const char* v=value(); if (!v) return false;
            options.sdAttach[arg=="--sd2-attach"] = v;
        } else if (arg == "--springboard-location") {
            const char* v = value();
            if (!v) return false;
            options.springboardLocation = v;
        } else if (arg == "--springboard-attach") {
            const char* v = value();
            if (!v) return false;
            options.springboardAttach = v;
        } else if (arg == "--ms-attach") {
            const char* v=value(); if (!v) return false;
            options.msAttach = v;
        } else if (arg == "--card-swap") {
            // A saved card that isn't in its place loads with its slot empty; the frontend attaches
            // the slot's card after start.
            options.cardSwap = true;
        } else if (arg == "--card-identity" || arg == "--card-protected") {
            options.refused = arg;
            return false;
        } else if (arg == "--hide-jog-controls") {
            options.jog = JogPlacement::hidden;
        } else if (arg == "--hide-buttons") {
            options.hideButtons = true;
        } else if (arg == "--fast-audio" || arg == "--hide-keyboard") {
            cout << "frond-68k: ignoring " << arg << endl;
        } else if (!arg.empty() && arg[0] != '-' && options.image.empty()) {
            options.image = arg;
        } else {
            return false;
        }
    }
    return !options.image.empty();
}

}  // namespace

int main(int argc, char** argv) {
#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN);
#endif
    MemoryStickBackend::factory = [] { return make_unique<FrondMsBackend>(); };
#ifndef __ANDROID__
    // Web pages for the Treo's Blazer (SPIN) come through libcurl; Android's entry point installs
    // its own fetcher before calling this.
    frondWeb::CurlFetcher::Install();
#endif
    if (argc == 2 && string(argv[1]) == "--version") return cout << "frond-68k 0.25.0" << endl, 0;
    Options options;
    frondNet::WifiLab::Current().Reset();
    frondLab::Current() = {};
    if (!parseOptions(argc, argv, options)) {
        if (options.refused.empty()) return usage(), 2;
        cerr << "frond-68k: " << options.refused << " is not supported: 68k devices have no SD card or Memory Stick slot" << endl;
        return 2;
    }
    frondWeb::SetWebPages(options.webPages);
    if (options.desktopSocket && (options.runFor > 0 || options.checkOnly)) {
        cerr << "--desktop-socket cannot be combined with --run-for or --check-rom" << endl;
        return 2;
    }
    if (options.pa1TracePath && options.checkOnly) {
        cerr << "--pa1-trace needs a running T415" << endl;
        return 2;
    }
    if (options.runFor > 0) Platform::SetClock(HeadlessClock);
    struct CfLifetime {
        ~CfLifetime() { frondCF::Modem::Stop(); }
    } cfLifetime;
    cfTestMode = options.testCfModem;
    if (options.testCfModem && (options.saveOnDisconnect || options.checkOnly || options.cardSwap ||
        !options.sdAttach[0].empty() || !options.sdAttach[1].empty())) {
        cerr << "--test-cf-modem needs a disposable run without card attachments or save-on-disconnect" << endl;
        return 2;
    }
    if (options.saveOnDisconnect && !options.desktopSocket) {
        cerr << "--save-on-disconnect needs --desktop-socket" << endl;
        return 2;
    }
    if (options.saveOnDisconnect) {
        string error;
        if (!LockSessionForCore(*options.saveOnDisconnect, error)) {
            cerr << "frond-68k: " << error << endl;
            return 1;
        }
    }
    // Networking only goes the way the hardware did it, over the serial port.
    Feature::SetNetworkRedirection(false);

    vector<uint8_t> image;
    string folder;
    if (!readSessionInput(options.image, image,folder)) {
        cerr << "cannot read ROM " << options.image << endl;
        return 1;
    }

    const DeviceProfile5* profile = nullptr;
    SessionMetadata metadata;
    const bool isSession = isPortable(image) || isLinked(image) || SessionFile5::IsSessionFile(image.size(), image.data());
    if (isSession && options.testCfModem) {
        cerr << "--test-cf-modem requires a ROM, not a saved machine." << endl;
        return 2;
    }
    if (isSession) {
        if (options.checkOnly) {
            cerr << "--check-rom takes a ROM" << endl;
            return 2;
        }
        CheckedSession session;
        string error = checkSession(image, options.device, session,folder);
        RuntimeCards::Pair next;
        if(error.empty() && !startCore(*session.profile,static_cast<const uint8_t*>(session.file.GetNor()),session.file.GetNorSize())) error="core failed to start";
        if(error.empty()) runtimeCards.SetDevice(session.profile->deviceType);
        if(error.empty()) error=runtimeCards.Stage(session.manifest,next,cardFolderOf(options.image),options.cardSwap);
        if(error.empty()) error=checkCardState(session,next);
        if(error.empty()) { runtimeCards.Install(next); error=applySession(session,next.dropped); }
        for(const auto& d:next.dropped) cout << "card swap: slot " << d.first << " left empty, its saved card isn't there" << endl;
        if(error.empty() && !runtimeCards.Matches(next)) error="manifest and protocol insertion disagree";
        if (!error.empty()) {
            cerr << "session refused: " << error << endl;
            return 1;
        }
        profile = session.profile;
        metadata = session.metadata;
    } else {
        ostringstream details;
        if (const auto error = checkRom(image.data(), image.size(), options.device, profile, &details, gAnyFirmware); !error.empty()) {
            cerr << error << endl;
            return 1;
        }
        // The session records the flag only when the ROM fails the identity checks without it.
        const DeviceProfile5* strictProfile = nullptr;
        metadata.anyRom = gAnyFirmware && !options.device.empty() &&
                          !checkRom(image.data(), image.size(), options.device, strictProfile, nullptr, false).empty();
        cout << details.str() << "network redirect " << (Feature::GetNetworkRedirection() ? "on" : "off") << endl;
        if (options.checkOnly) return 0;
        runtimeCards.SetDevice(profile->deviceType);
        if (!startCore(*profile, image.data(), image.size())) {
            cerr << "core failed to start" << endl;
            return 1;
        }
    }
    if ((frondNet::WifiLab::Current().mode != "open" && !deviceTypeIsDana5(profile->deviceType)) ||
        (!profile->capabilities.sound && (options.audioOutput || options.toneLog)) ||
        (!profile->capabilities.serial && options.serial!="off") ||
        (!profile->capabilities.infrared && options.irda!="off")) {
        cerr << "requested peripheral is not qualified for " << profile->name << endl;
        return 1;
    }
    if(options.danaView&&!deviceTypeIsDana5(profile->deviceType)) {
        cerr<<"--dana-view requires a Dana"<<endl;return 1;
    }
    if (options.irRemoteTrace && (profile->deviceType < deviceTypeClieT600C ||
                                  profile->deviceType > deviceTypeClieT625C || options.checkOnly)) {
        cerr << "--trace-ir-remote needs a running T600C, T615C or T625C" << endl;
        return 2;
    }
    unique_ptr<FILE, decltype(&fclose)> pa1Trace(nullptr, fclose);
    if (options.pa1TracePath) {
        if (!EmRegsFMSound::Active()) {
            cerr << "--pa1-trace requires an emulated Yamaha sound chip" << endl;
            return 1;
        }
        pa1Trace.reset(fopen(options.pa1TracePath->c_str(), "wx"));
        if (!pa1Trace) {
            cerr << "cannot create Pa1Lib trace: " << strerror(errno) << endl;
            return 1;
        }
        fputs("cycle,access,page,index,value\n", pa1Trace.get());
    }
    image.clear();
    image.shrink_to_fit();
    cerr << "frond-68k: " << profile->name << " (" << profile->displayName << ") from "
         << (isSession ? "session " : "ROM ") << options.image << endl;

    if (options.testCfModem) {
        const auto type = profile->deviceType;
        if ((type != deviceTypeTrgPro && type != deviceTypeHandEra330) || runtimeCards.HasCards() ||
            gExternalStorage.IsMounted(type == deviceTypeTrgPro ? EmHAL::Slot::sdcard : EmHAL::Slot::sdcard2)) {
            cerr << "--test-cf-modem needs a TRGpro or HandEra 330 with empty slots" << endl;
            return 2;
        }
        string why;
        if (!frondCF::Modem::Start(why)) {
            cerr << "The CF test modem could not start." << endl;
            return 1;
        }
        if (type == deviceTypeHandEra330) frondCF::Socket::active->Pins(false, false);
        cerr << "CF modem test. Session saving is disabled." << endl;
    }

    // The window is often not the focused one (embedded in the desktop app, or beside it), and SDL
    // drops controller events then; the runner decides when they count.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifdef _WIN32
    // A child of the desktop's window has to work in the same pixels as it.
    if (options.windowHidden) SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
    if (SDL_Init(options.runFor > 0 ? 0 : SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        cerr << "SDL failed to start: " << SDL_GetError() << endl;
        return 1;
    }
    // Game controllers are for the desktop, which runs without them if SDL can't start them; on
    // Android the app maps them to keys itself. The desktop also needs them for the controller event
    // (Touch controls), so they start there even on a device with no controller keys.
#ifndef __ANDROID__
    if (options.runFor <= 0 && !options.checkOnly && (!controllerPalmKeys(*profile).empty() || options.desktopSocket) &&
        SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) < 0)
        cerr << "no game controllers: " << SDL_GetError() << endl;
#endif
    IgnoreGoneXWindows();
    // Before any window exists, so nothing queued is flushed; it sees window points either way.
    RawFingers::Install();
    int status;
    {
        Runner runner(options, *profile, metadata, pa1Trace.get());
        try {
            status = options.runFor > 0 ? runner.RunHeadless() : runner.RunWindow();
        } catch (const exception& error) {
            cerr << error.what() << endl;
            status = 1;
        }
        headlessGuestSeconds = nullptr;
    }
    if (pa1Trace) {
        const bool writeFailed = ferror(pa1Trace.get());
        if (fclose(pa1Trace.release()) != 0 || writeFailed) {
            cerr << "cannot write Pa1Lib trace" << endl;
            status = 1;
        }
    }
    runtimeCards.Install(RuntimeCards::Pair{});
    cout.flush();
#ifdef __ANDROID__
    // SDL_main returns to the activity, which ends the process.
    return status;
#else
    // The console thread may still be blocked on stdin, so leave without unwinding it.
    _exit(status);
#endif
}
