#pragma once
#include "MachineControl.h"
#include <optional>
#include <QRect>
#include <QRegularExpression>
#include <QSize>
#include <QSet>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <vector>
#include "FirmwareInput.h"
#include "ControllerMap.h"

// Rules for the running bar and the Machine menu, kept free of widgets so tests can run them
// alone. The same rows as the Android bar's menu.
namespace runningRules {

// Tosa goes straight from the CF slot to USB. The Spitz boards query the SD family first.
inline bool queryZaurusUsbHost(frondFirmware::Device device, QStringView reply) {
    if (frondFirmware::isTosa(device)) return reply == u"cf-state" || reply == u"cf-protection";
    return deviceTypeIsSpitz5(int(device)) && reply == u"zaurus-sd-family";
}

inline QString newtonGuestReason(frondFirmware::Device device, bool diagnostics, QStringView action) {
    if (diagnostics)
        return QObject::tr("Newton Dock is unavailable in eMate factory diagnostics.");
    if (action == u"launch")
        return QObject::tr("Open the package in Extras on the Newton.");
    if (action == u"remove") {
        const auto& profile = frondFirmware::profile(device);
        if (profile.deviceType == deviceTypeNewtonMp130 || profile.board == DeviceBoard5::voyager)
            return QObject::tr("Remove the package in Extras on the Newton.");
        return QObject::tr("Remove the package in Preferences → Memory on the Newton.");
    }
    return frondFirmware::capabilities(device).serial ? QString() :
        QObject::tr("Serial Dock is unavailable on this Newton.");
}

inline QString newtonCardReason(frondFirmware::Device device, bool diagnostics, unsigned slot,
                                newtonCard::Media media) {
    if (diagnostics)
        return QObject::tr("PC Cards are unavailable in eMate factory diagnostics.");
    return newtonCard::supported(static_cast<DeviceType5>(device), slot, media) ? QString() :
        QObject::tr("This PC Card has not been verified for this slot.");
}

// What a device has. Hardware it doesn't have isn't listed; a part it has that Frond doesn't run yet is
// greyed with its reason.
struct Traits {
    bool engineChoice{false};
    bool runs68k{false}, listsPresentOnly{false}, holdPresent{false}, holdSupported{false}, keyboard{false}, microphone{false},
        network{false}, sound{false}, powerKey{false}, cardSlot{false}, guestServices{true};
    // The device has the part (the row shows); keyboard, microphone and network above say Frond runs it.
    bool hasKeyboard{false}, hasMicrophone{false}, hasNetwork{false};
    // Palm OS (FirmwareInput.h palmOs); off, the Applications list is greyed.
    bool palmOs{true};
    // Hard reset works: Palm OS with guest services, or a Windows CE clean boot.
    bool hardReset{true};
    bool saveCopy{true};
    // Install copies onto the SD card (Windows CE).
    bool cardInstall{false};
    // Takes the CLIÉ game controller on its connector.
    bool gamepad{false};
    bool syncManager{false};
    // Has buttons a game controller map can press (ControllerMap.h).
    bool controls{false};
    // Has a voice or record key (keyIdVoice).
    bool voiceKey{false};
    // The device has a separate keyboard panel.
    bool keyboardChoice{false};
    // The screen can rotate: every device but the 68k ones and the Psion.
    bool rotate{false};
    // The keyboard is built in, so there's no infrared keyboard row. A Zaurus's network is its CF card, set in the card panel.
    bool builtInKeyboard{false}, cardNetwork{false};
    // The Zaurus's PC Link (not on Windows, where the host side isn't built).
    bool pcLink{false};
    bool standaloneFiles{false};
    bool phone{false};
    // Hold is the Treos' ringer switch.
    bool silentSwitch{false};
    // The phone's radio has a switch here. A P-series phone has its own, and starts with the radio off.
    bool phonePower{false};
    // A Zaurus can start Sharp's update mode.
    bool updateMode{false};
};

// powerSupported is false for firmware whose core ignores the Power button (the de-NVFS E2).
inline Traits traitsFor(frondFirmware::Device device, bool powerSupported = true) {
    const auto& profile = frondFirmware::profile(device);
    const auto caps = frondFirmware::capabilities(device);
    Traits t;
    t.runs68k = frondFirmware::runs68k(device);
    t.engineChoice = frondFirmware::engineChoice(device);
    t.holdPresent = profile.frontend.holdPresent;
    t.holdSupported = profile.frontend.holdSupported;
    t.listsPresentOnly = t.runs68k || frondFirmware::isPsion(device);
    t.keyboard = frondFirmware::runs(device, DeviceHardware5::infraredKeyboard);
    t.hasKeyboard = frondFirmware::has(device, DeviceHardware5::infraredKeyboard);
    t.phonePower = deviceTypeIsPxaTreo5(profile.deviceType) || profile.deviceType == deviceTypePalmTreo600;
    t.phone = t.phonePower || frondFirmware::isRita(device);
    t.silentSwitch = deviceHoldIsSilent5(profile.deviceType);
    t.builtInKeyboard = !t.hasKeyboard;
    t.cardNetwork = deviceTypeIsZaurus5(int(device));
    t.microphone = frondFirmware::runs(device, DeviceHardware5::microphone);
    t.hasMicrophone = frondFirmware::has(device, DeviceHardware5::microphone);
    t.network = !frondFirmware::folds(device) && frondFirmware::runs(device, DeviceHardware5::network);
    t.hasNetwork = profile.deviceType != deviceTypePalmTungstenW && !deviceTypeIsNokiaS80v25(profile.deviceType) && !frondFirmware::isLinda(device) &&
        frondFirmware::has(device, DeviceHardware5::network);
    t.sound = caps.sound;
    t.palmOs = frondFirmware::palmOs(device);
    t.guestServices = t.palmOs && frondFirmware::guestServices(device);
    t.cardInstall = frondFirmware::installsToCard(device);
    t.hardReset = device == frondFirmware::Device::automatic ||
                  frondControl::MachineControl(int(device)).supports(frondControl::Action::HardReset);
    t.saveCopy = !frondFirmware::hasInternalDisk(device);
    t.cardSlot = profile.frontend.sdSlot || profile.frontend.memoryStick || deviceTypeIsNokiaS80v25(profile.deviceType) ||
                 frondFirmware::isLinda(device) ||
                 frondFirmware::isMaemo(device);
    t.powerKey = powerSupported;
    const frondInput::HostInput input(profile);
    t.gamepad = input.gamepad;
    t.controls = !controllerPalmKeys(profile).empty();
    t.voiceKey = frondFirmware::hasVoiceKey(device);
    t.rotate = !t.runs68k && !frondFirmware::isLinda(device) && !frondFirmware::isPsion(device) && !deviceTypeIsNewton5(int(device));
#ifndef Q_OS_WIN
    t.standaloneFiles = profile.deviceType == deviceTypeCasioBe300 || frondFirmware::isLinda(device);
    t.pcLink = frondFirmware::zaurusPcLink(device) && (!frondFirmware::isTosa(device) || caps.usb);
#endif
    t.pcLink = t.pcLink || frondFirmware::isNokiaGeos(device);
    t.updateMode = deviceTypeIsZaurus5(int(device));
    t.keyboardChoice = input.keyboard;
    return t;
}

// Storage's Internal group: Files… on these devices, and Back up… and Restore… on a Palm. Android's RunningSheets.kt
// has the same rules; palm-panels.tsv in the tests keeps them the same.
inline bool internalFiles(frondFirmware::Device device) {
    return !frondFirmware::isHp360lx(device) && !frondFirmware::isIpaq210(device) && !frondFirmware::isRx5915(device) &&
           !frondFirmware::isZaurus(device) &&
           !frondFirmware::isNokiaN8x0(device) && !frondFirmware::isLinda(device) &&
           (!frondFirmware::isPsion(device) || frondFirmware::psionLink(device));
}
inline bool palmBackups(frondFirmware::Device device) {
    return frondFirmware::palmOs(device) && frondFirmware::guestServices(device) && internalFiles(device);
}

inline bool symbianMessaging(frondFirmware::Device device) {
    return frondFirmware::isRita(device) || deviceTypeIsNokiaS80v25(int(device));
}

// A Sony Ericsson phone installs, backs up and restores over its PC link.
inline bool phoneLink(frondFirmware::Device device) { return frondFirmware::isRita(device); }

enum class Id { Hold, Keyboard, Gamepad, Microphone, Network, Phone, SyncManager, Applications, Storage, Display, Connections, PcLink, Screenshot, TouchControls, HideBar, FullScreen,
                Save, SaveCopy, Log, Reset, UpdateMode, HardReset, SaveStop };

struct Row {
    Id id;
    QString label;
    std::optional<bool> on;  // set for a row with a tick
    QString value;           // the state at the row's end, when it is not a tick
    bool enabled{true}, destructive{false};
    int group{0};
    QString reason;          // why a greyed row can't be used, when it isn't a passing state
};

// Reasons on greyed rows, worded as on Android (RunningMenu.kt).
inline QString beamingOnReason() { return QObject::tr("Infrared beaming is on"); }
inline QString keyboardOnReason() { return QObject::tr("Infrared keyboard is attached"); }
inline QString notOnDeviceReason() { return QString::fromLatin1(deviceUnsupportedReason5); }
inline QString noUpdateModeReason() { return QObject::tr("This NAND has no update mode"); }

// What the window and the core have said so far; an unset hold is not known yet.
struct State {
    bool ready{false};  // the core takes commands now
    bool running{true};
    std::optional<bool> hold;
    std::optional<bool> phonePowered;
    bool keyboardAttached{false}, beamOff{true};
    // The game controller: unset until the core says; busy while serial, infrared or USB has the connector.
    std::optional<bool> gamepad;
    bool gamepadBusy{false};
    QString microphone{"off"};  // on, off, or "off <reason>"
    frondFirmware::Device wifiDevice{frondFirmware::Device::automatic};
    QString wifiSecurity;
    QStringList wifiSecurityModes;
    bool separateWifiSecurity{false};
    QString network;            // the current mode, empty before it is known
    // What holds the USB port, when it isn't free for PC Link: "USB flash drive inserted" or "USB cable connected".
    QString pcLinkUse;
    // The NAND has Sharp's update mode (the core's zaurus-update-state); unknown counts as no.
    bool updateAvailable{false}, updateKnown{false};
    bool barShown{true};
    bool embedded{false}, fullScreen{false};  // full screen is only offered with the Palm embedded
    // The device's on-screen buttons, keyboards and jog panels are hidden (Touch controls).
    bool touchHidden{false};
    // Screen only already leaves the touch controls out, so the Touch controls row is greyed.
    bool screenOnly{false};
};

inline QString microphoneValue(const QString& state) {
    if (state == "on" || state == "pending") return "On";
    if (state.startsWith("off ")) return state.mid(4);
    return "Off";
}

inline std::vector<Row> rows(const Traits& t, const State& s) {
    const bool ready = s.ready;
    std::vector<Row> out;
    const auto hardware = frondFirmware::hardwareReason();
    if (t.holdPresent) out.push_back({Id::Hold, t.silentSwitch ? QObject::tr("Silent") : QObject::tr("Hold"), s.hold.value_or(false), {},
                                      ready && t.holdSupported && s.hold.has_value(), false, 0, t.holdSupported ? QString() : hardware});
    // The keyboard and beaming share the Palm's infrared port.
    if (t.hasKeyboard) out.push_back({Id::Keyboard, QObject::tr("Infrared keyboard"), s.keyboardAttached, {},
                                      ready && t.keyboard && s.beamOff, false, 0,
                                      !t.keyboard ? hardware : !s.beamOff ? beamingOnReason() : QString()});
    // The game controller and serial, infrared or USB share the connector's line.
    if (t.gamepad) out.push_back({Id::Gamepad, s.gamepadBusy ? QObject::tr("Game controller (connector in use)") : QObject::tr("Game controller"),
                                  s.gamepad.value_or(false), {}, ready && s.gamepad.has_value() && !s.gamepadBusy, false, 0});
    if (t.hasMicrophone) out.push_back({Id::Microphone, QObject::tr("Microphone"), microphoneValue(s.microphone) == "On",
                                        microphoneValue(s.microphone) == "On" || microphoneValue(s.microphone) == "Off" ? QString() : microphoneValue(s.microphone),
                                        ready && t.microphone, false, 0, t.microphone ? QString() : hardware});
    if (t.hasNetwork) out.push_back({Id::Network, QObject::tr("Network"), std::nullopt, s.network,
                                     ready && t.network && !s.network.isEmpty(), false, 0, t.network ? QString() : hardware});
    if (t.syncManager) out.push_back({Id::SyncManager, QObject::tr("Sync Manager…"), std::nullopt, {}, true, false, 0});
    if (!t.palmOs || t.guestServices) out.push_back({Id::Applications, QObject::tr("Applications…"), std::nullopt, {}, true, false, 1});
    out.push_back({Id::Storage, QObject::tr("Storage…"), std::nullopt, {}, ready, false, 1});
    out.push_back({Id::Display, QObject::tr("Settings…"), std::nullopt, {}, true, false, 1});
    if (t.phone) out.push_back({Id::Phone, QObject::tr("Phone…"), std::nullopt,
        !s.phonePowered ? QString() : *s.phonePowered ? QObject::tr("On") : QObject::tr("Off"), ready, false, 1});
    out.push_back({Id::Connections, QObject::tr("Connections…"), std::nullopt, {}, true, false, 1});
    if (t.standaloneFiles) out.push_back({Id::PcLink, QObject::tr("Files…"), std::nullopt, s.pcLinkUse, ready && s.pcLinkUse.isEmpty(), false, 1});
    if (t.pcLink) out.push_back({Id::PcLink, QObject::tr("PC Link…"), std::nullopt, s.pcLinkUse, ready && s.pcLinkUse.isEmpty(), false, 1});
    out.push_back({Id::Screenshot, QObject::tr("Screenshot"), std::nullopt, {}, ready, false, 1});
    out.push_back({Id::TouchControls, QObject::tr("Touch controls"), std::nullopt,
                   s.touchHidden || s.screenOnly ? QObject::tr("Hidden") : QObject::tr("Shown"), !s.screenOnly, false, 2,
                   s.screenOnly ? QObject::tr("Off while Screen only is on") : QString()});
    out.push_back({Id::HideBar, s.barShown ? QObject::tr("Hide bar") : QObject::tr("Show bar"), std::nullopt, {}, true, false, 2});
    out.push_back({Id::FullScreen, s.fullScreen ? QObject::tr("Leave full screen") : QObject::tr("Full screen"), std::nullopt, {},
                   s.embedded, false, 2});
    out.push_back({Id::Save, QObject::tr("Save"), std::nullopt, {}, ready, false, 2});
    out.push_back({Id::SaveCopy, QObject::tr("Save a copy…"), std::nullopt, {}, ready && t.saveCopy, false, 2,
                   t.saveCopy ? QString() : notOnDeviceReason()});
    out.push_back({Id::Log, QObject::tr("Emulator log…"), std::nullopt, {}, true, false, 2});
    out.push_back({Id::Reset, QObject::tr("Reset…"), std::nullopt, {}, ready, false, 3});
    if (t.updateMode) out.push_back({Id::UpdateMode, QObject::tr("Start in update mode…"), std::nullopt, {}, ready && s.updateAvailable, false, 3,
                                     s.updateKnown && !s.updateAvailable ? noUpdateModeReason() : QString()});
    out.push_back({Id::HardReset, QObject::tr("Hard reset…"), std::nullopt, {}, ready && t.hardReset, true, 3,
                   t.hardReset ? QString() : hardware});
    out.push_back({Id::SaveStop, QObject::tr("Save and stop"), std::nullopt, {}, s.running && ready, false, 4});
    return out;
}

// The card button's icon: none without a slot, out with no card, in or ejected.
// The keys shared by the Qt window and the Palm window. The core sends a name such as "ctrl+s" or
// "f12" as a shortcut event when the key is pressed over the Palm.
enum class Shortcut { Save, SaveCopy, SaveStop, Install, Applications, Card, Display, Connections, Sound, HideBar,
                      Log, Reset, Screenshot, FullScreen, Quit };

struct ShortcutKey {
    const char* name;  // as the core sends it
    const char* keys;  // as Qt writes it
    Shortcut what;
};

inline const std::vector<ShortcutKey>& shortcutKeys() {
    static const std::vector<ShortcutKey> all = {
        {"ctrl+s", "Ctrl+S", Shortcut::Save},           {"ctrl+shift+s", "Ctrl+Shift+S", Shortcut::SaveCopy},
        {"ctrl+w", "Ctrl+W", Shortcut::SaveStop},       {"ctrl+i", "Ctrl+I", Shortcut::Install},
        {"ctrl+1", "Ctrl+1", Shortcut::Applications},   {"ctrl+2", "Ctrl+2", Shortcut::Card},
        {"ctrl+3", "Ctrl+3", Shortcut::Display},        {"ctrl+4", "Ctrl+4", Shortcut::Connections},
        {"ctrl+m", "Ctrl+M", Shortcut::Sound},          {"ctrl+b", "Ctrl+B", Shortcut::HideBar},
        {"ctrl+l", "Ctrl+L", Shortcut::Log},            {"ctrl+r", "Ctrl+R", Shortcut::Reset},
        {"f11", "F11", Shortcut::FullScreen},           {"f12", "F12", Shortcut::Screenshot},
        {"ctrl+q", "Ctrl+Q", Shortcut::Quit}};
    return all;
}

inline std::optional<Shortcut> shortcutFor(const QString& name) {
    for (const auto& key : shortcutKeys()) if (name == QLatin1String(key.name)) return key.what;
    return std::nullopt;
}

// The menu row a shortcut belongs to, if it has one.
inline std::optional<Id> rowFor(Shortcut what) {
    switch (what) {
        case Shortcut::Save: return Id::Save;
        case Shortcut::SaveCopy: return Id::SaveCopy;
        case Shortcut::SaveStop: return Id::SaveStop;
        case Shortcut::Applications: return Id::Applications;
        case Shortcut::Card: return Id::Storage;
        case Shortcut::Display: return Id::Display;
        case Shortcut::Connections: return Id::Connections;
        case Shortcut::HideBar: return Id::HideBar;
        case Shortcut::Log: return Id::Log;
        case Shortcut::Reset: return Id::Reset;
        case Shortcut::Screenshot: return Id::Screenshot;
        case Shortcut::FullScreen: return Id::FullScreen;
        default: return std::nullopt;
    }
}

// Embedding the Palm's window needs Qt on X11 (xcb) or Windows. `forced` tries it anyway, for tests.
inline bool embedPossible(const QString& platform, bool forced) {
    return forced || platform == QLatin1String("xcb") || platform == QLatin1String("windows");
}

// The native window id out of the core's `window-id` reply, or 0: "win32 HWND" on Qt's windows
// platform, "x11 ID" on the others.
inline quint64 parseWindowId(const QString& reply, const QString& platform = QStringLiteral("xcb")) {
    const auto parts = reply.trimmed().split(' ');
    const auto kind = platform == QLatin1String("windows") ? QLatin1String("win32") : QLatin1String("x11");
    if (parts.size() != 2 || parts[0] != kind) return 0;
    bool ok = false;
    const auto id = parts[1].toULongLong(&ok);
    return ok ? id : 0;
}

// The side panel's width and the strip left of a hidden bar.
constexpr int panelWidth = 300, handleHeight = 8;
// Full screen: the bar goes this long after the pointer leaves it, and comes back when the
// pointer is this close to the top edge of the screen.
constexpr int fullScreenHideMs = 3000, edgeRevealPixels = 2;
// The bar stays in full screen while the pointer is on it, a menu from it is open or a panel is.
inline bool barStaysInFullScreen(bool pointerOnBar, bool menuOpen, bool panelOpen) { return pointerOnBar || menuOpen || panelOpen; }
// The hidden bar comes back with the pointer at the top edge of the full-screen area.
inline bool revealBar(QPoint pointer, QRect area) {
    return pointer.x() >= area.left() && pointer.x() <= area.right() && pointer.y() >= area.top() &&
           pointer.y() < area.top() + edgeRevealPixels;
}
// Where the panel goes in full screen: over the right edge, under the bar when that shows.
inline QRect overlayPanel(QSize area, int barHeight, int width = panelWidth) {
    return QRect(area.width() - width, barHeight, width, std::max(0, area.height() - barHeight));
}
// The keyboard with the Palm embedded. The X server sends keys to the focus window, or to the
// window under the pointer when that is inside the focus window, so the focus never stays on a
// window that holds the Palm (Frond's top-level): it goes to the Palm or to Frond's key window,
// which doesn't hold it.
// Where the X focus is: in another application or a dialog, on the Palm, on one of Frond's
// windows that doesn't hold the Palm, or on one that does.
enum class FocusAt { Elsewhere, Palm, Frond, HoldsPalm };
// What a mouse press was on: the Palm, a Frond widget that takes the keys (anything but the bar
// and the menu bar), or neither.
enum class Press { None, OnPalm, OnFrond };
// Whether the Palm should have the keys after a press: a press on it gives them, a press on a
// Frond widget takes them, anything else leaves the choice as it was.
inline bool palmWantsKeys(bool wanted, Press press) {
    if (press == Press::OnPalm) return true;
    if (press == Press::OnFrond) return false;
    return wanted;
}
// X timestamps wrap every 2^32 ms. Give the panel precedence for presses in the same ms.
inline bool acceptFocusPress(std::optional<quint32>& previous, quint32 time, Press press) {
    if (press == Press::None) return false;
    if (previous) {
        const quint32 elapsed = time - *previous;
        if (elapsed >= 0x80000000u || (elapsed == 0 && press == Press::OnPalm)) return false;
    }
    previous = time;
    return true;
}
// Where to move the X focus. Nothing changes while another application or a dialog has it, or a
// menu is open (it grabs the keyboard).
enum class KeyTarget { Keep, Palm, Frond };
inline KeyTarget keyTarget(FocusAt at, bool palmWanted, bool menuOpen) {
    if (at == FocusAt::Elsewhere || menuOpen) return KeyTarget::Keep;
    if (palmWanted) return at == FocusAt::Palm ? KeyTarget::Keep : KeyTarget::Palm;
    return at == FocusAt::Frond ? KeyTarget::Keep : KeyTarget::Frond;
}

// Window width for a Palm of `palm` pixels: a panel opens at its right, so the Palm keeps its size.
inline int windowWidth(int palm, bool panelOpen, int width = panelWidth) { return palm + (panelOpen ? width : 0); }

// The Palm's size after the Size setting goes from `from` to `to` (quarter steps).
inline QSize scaledPalm(QSize size, int from, int to) {
    if (from <= 0) return size;
    return {int(qint64(size.width()) * to / from), int(qint64(size.height()) * to / from)};
}

enum class CardIcon { None, Out, In, Ejected };
inline CardIcon cardIcon(bool slot, bool known, bool present, bool inserted) {
    if (!slot) return CardIcon::None;
    if (!known || !present) return CardIcon::Out;
    return inserted ? CardIcon::In : CardIcon::Ejected;
}

// What the toolbar shows beyond the menu's rows.
struct Buttons {
    bool rotate{false}, rotateEnabled{false};
    bool card{false}, power{false}, keyboard{false}, applications{true}, record{false}, recordEnabled{false};
    bool soundEnabled{false}, powerEnabled{false}, cardEnabled{false};
};
inline Buttons buttons(const Traits& t, const State& s) {
    Buttons b;
    // Storage includes any available card slots and internal files.
    b.card = true;
    b.rotate = t.rotate;
    b.rotateEnabled = s.ready && t.rotate;
    b.applications = !t.palmOs || t.guestServices;
    b.power = t.powerKey;
    b.record = t.voiceKey;
    b.recordEnabled = s.ready && t.voiceKey;
    b.keyboard = s.keyboardAttached;
    b.soundEnabled = s.ready && t.sound;
    b.powerEnabled = s.ready && t.powerKey;
    b.cardEnabled = s.ready;
    return b;
}

// The panel's Hard reset button: off whenever the other running controls are, and on a device
// where it doesn't work yet.
inline bool hardResetEnabled(bool controlsEnabled, const Traits& t) { return controlsEnabled && t.hardReset; }

// The core's reason when a machine stopped by itself, as the failure's main text. The core's last
// line like "Tapwave Zodiac 2: the machine stopped: REASON" gives "The Tapwave Zodiac 2 stopped:
// REASON."; empty when the log has no such line.
inline QString machineStopText(const QString& log) {
    static const QString marker = QStringLiteral(": the machine stopped: ");
    const auto lines = log.split('\n');
    for (auto i = lines.size() - 1; i >= 0; --i) {
        const auto at = lines[i].indexOf(marker);
        const auto reason = at > 0 ? lines[i].mid(at + marker.size()).trimmed() : QString();
        if (!reason.isEmpty()) return QObject::tr("The %1 stopped: %2.").arg(lines[i].left(at).trimmed(), reason);
    }
    return {};
}

// The figure in speed-state's reply ("312.00 MHz, limit ..." or "250.00 MIPS ...") as "312 MHz" or
// "250 MIPS", or "- MIPS" while the Zodiac hasn't measured one yet; empty when the reply has none.
inline QString speedFigure(const QString& reply) {
    static const QRegularExpression figure(R"(^\s*([0-9]+(?:\.[0-9]+)?|-)\s*(MHz|MIPS))");
    const auto match = figure.match(reply);
    if (!match.hasMatch()) return {};
    if (match.captured(1) == "-") return QObject::tr("- %1").arg(match.captured(2));
    const auto value = qRound(match.captured(1).toDouble());
    return match.captured(2) == "MHz" ? QObject::tr("%1 MHz").arg(value) : QObject::tr("%1 MIPS").arg(value);
}

// The line under the machine's name: the engine where the device has a choice of engine, else the
// device's name when the machine is called something else. A speed figure follows when the readout is
// on and the Palm isn't embedded in the window.
inline QString subtitle(const Traits& t, bool fastEngine, const QString& deviceName, const QString& speed = {},
                        const QString& machine = {}) {
    if (t.runs68k) return machine == deviceName ? QString() : deviceName;
    if (!t.engineChoice) return !speed.isEmpty() ? speed : machine == deviceName ? QString() : deviceName;
    const auto engine = fastEngine ? QObject::tr("Fast") : QObject::tr("Exact");
    return speed.isEmpty() ? engine : engine + QStringLiteral(" \u00b7 ") + speed;
}

// "Frond NAME STAMP.png" with the characters a file name can't have replaced.
inline QString screenshotName(const QString& machine, const QString& stamp) {
    QString name = machine;
    for (auto c : QStringLiteral("\\/:*?\"<>|")) name.replace(c, '_');
    name.replace(QRegularExpression(QStringLiteral("[.]{2,}")), "_");
    name = name.trimmed();
    if (name.isEmpty()) name = QStringLiteral("Palm");
    return QString::fromStdString(frondControl::MachineControl::screenshotName(name.toStdString(), stamp.toStdString()));
}

// One input replay line that saves the screen, the path quoted the way the core reads it.
inline QString snapshotReplay(const QString& path) {
    return QString::fromStdString(frondControl::MachineControl::snapshotReplay(path.toStdString()));
}
inline QString powerReplay(frondFirmware::Device device = frondFirmware::Device::tx) {
    const auto control = frondControl::MachineControl(int(device));
    return QString::fromStdString(control.request(frondControl::Action::Power).argument);
}

// A RAM database as `db-list` gives it.
struct Database {
    QString name, type, creator;
    bool resource{false};
    bool application() const { return resource && type == QLatin1String("appl"); }
};

// db-list's reply: per line, type, creator and attributes in hex, then the name's bytes in hex.
// Lines that don't parse are left out. Sorted by name, ignoring case.
// The file a database exports as: its name with .prc for a resource database, else .pdb, with
// the characters a file name can't have replaced.
inline QString databaseFile(const Database& d) {
    QString name = d.name;
    for (auto c : QStringLiteral("\\/:*?\"<>|")) name.replace(c, '_');
    if (name.trimmed().isEmpty() || name == "." || name == "..") name = QStringLiteral("Database");
    return name + (d.resource ? QStringLiteral(".prc") : QStringLiteral(".pdb"));
}

inline std::vector<Database> parseDatabases(const QString& text) {
    std::vector<Database> out;
    auto bytes = [](const QString& hex, bool* ok) {
        QByteArray raw;
        if (hex.size() % 2) { *ok = false; return raw; }
        for (int i = 0; i < hex.size(); i += 2) {
            bool good = false;
            const int v = hex.mid(i, 2).toInt(&good, 16);
            if (!good) { *ok = false; return raw; }
            raw.append(char(v));
        }
        return raw;
    };
    for (const auto& line : text.split('\n')) {
        const auto parts = line.split(' ');
        if (parts.size() != 4 || parts[0].size() != 8 || parts[1].size() != 8 || parts[3].isEmpty()) continue;
        bool ok = true;
        const auto type = bytes(parts[0], &ok), creator = bytes(parts[1], &ok), name = bytes(parts[3], &ok);
        bool attributes = false;
        const int flags = parts[2].toInt(&attributes, 16);
        if (!ok || !attributes) continue;
        out.push_back({QString::fromLatin1(name), QString::fromLatin1(type), QString::fromLatin1(creator), (flags & 1) != 0});
    }
    std::stable_sort(out.begin(), out.end(), [](const Database& a, const Database& b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return out;
}

inline std::vector<Database> applications(const std::vector<Database>& all) {
    std::vector<Database> out;
    for (const auto& d : all) if (d.application()) out.push_back(d);
    return out;
}

// Palm's Universal Wireless Keyboard driver (the Keyboard application, creator DFKB), which the
// infrared keyboard needs in the Palm's RAM.
inline bool keyboardDriverInstalled(const std::vector<Database>& all) {
    for (const auto& d : all) if (d.application() && d.creator == QLatin1String("DFKB")) return true;
    return false;
}

// The databases that go with an application: the others with its creator.
inline std::vector<Database> dataOf(const std::vector<Database>& all, const Database& app) {
    std::vector<Database> out;
    for (const auto& d : all) if (d.creator == app.creator && d.name != app.name) out.push_back(d);
    return out;
}

// A Palm backup folder: every RAM database as its .prc or .pdb, and this list beside them, a line
// of the file, type, creator and name (tab separated) after a first line that names it. Only the
// databases that were exported are listed, each with the file it was written as.
inline QString backupListName() { return QStringLiteral("frond-palm-backup.txt"); }
inline QString backupList(const std::vector<std::pair<Database, QString>>& written) {
    QString out = QStringLiteral("Frond Palm backup\n");
    for (const auto& [d, file] : written) out += file + '\t' + d.type + '\t' + d.creator + '\t' + d.name + '\n';
    return out;
}
// A file name not used yet in `taken` (compared ignoring case), with " (2)" and so on before the extension.
inline QString uniqueFile(const QString& name, QSet<QString>* taken) {
    QString out = name;
    const int dot = name.lastIndexOf('.');
    for (int n = 2; taken->contains(out.toLower()); ++n)
        out = dot > 0 ? name.left(dot) + QStringLiteral(" (%1)").arg(n) + name.mid(dot) : name + QStringLiteral(" (%1)").arg(n);
    taken->insert(out.toLower());
    return out;
}
// The database name in a PRC or PDB header: the first 32 bytes, up to the first zero.
inline QString headerName(const QByteArray& head) {
    const auto name = head.left(32);
    const int end = name.indexOf('\0');
    return QString::fromLatin1(end < 0 ? name : name.left(end));
}
// The files of a backup folder that Restore takes: .prc, .pdb and .pqa, by name.
inline QStringList backupFiles(const QStringList& names) {
    QStringList out;
    for (const auto& n : names) {
        const auto lower = n.toLower();
        if (lower.endsWith(QLatin1String(".prc")) || lower.endsWith(QLatin1String(".pdb")) || lower.endsWith(QLatin1String(".pqa")))
            out << n;
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}
// Which of the backup's files hold a database that is on the machine already, by the name in the
// file's header (`nameOf` reads it).
struct RestorePlan {
    QStringList fresh, present;
};
template <class NameOf>
inline RestorePlan restorePlan(const QStringList& files, NameOf nameOf, const std::vector<Database>& onMachine) {
    QSet<QString> have;
    for (const auto& d : onMachine) have.insert(d.name);
    RestorePlan plan;
    for (const auto& f : files) (have.contains(nameOf(f)) ? plan.present : plan.fresh) << f;
    return plan;
}

}  // namespace runningRules
