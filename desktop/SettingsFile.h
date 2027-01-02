#ifndef FROND_SETTINGS_FILE_H
#define FROND_SETTINGS_FILE_H

// The settings export file both apps read and write: JSON, "frondSettings" is the format version.
//   { "frondSettings": 1,
//     "app": { "resume", "autosaveMinutes", "allowUnsupportedRoms", "debugger", "debuggerPort", "debuggerNetwork", "touchControls",
//              "desktop": {...}, "android": {...} },
//     "machines": [ { "name", "device" (the device id), "settings": {shared keys},
//                     "desktop": {...}, "android": {...} } ] }
// The controller map is in each app's own part ("controllerMap" there), as Android's text names keys by number.
// Each app reads its own "desktop" or "android" part and ignores the other's, and ignores keys it doesn't know.
// Never holds firmware, card images, session data, folders, SoundFont or MIDI choices, or connections to other Fronds.

#include "ControllerMap.h"
#include "SessionStore.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>

namespace frondSettingsFile {

constexpr int formatVersion = 1;

// A peripheral choice that means the same on another computer: not a port number, socket or connection.
inline bool portable(const QString& value) { return !value.contains(':') && value != QLatin1String("pty"); }

inline QJsonObject appObject(bool resume, bool allowUnsupportedRoms, bool debugger, int debuggerPort, bool debuggerNetwork,
                             const QString& touchControls = QStringLiteral("controller"), int autosaveMinutes = 0) {
    return {{"autosaveMinutes", autosaveMinutes}, {"resume", resume}, {"allowUnsupportedRoms", allowUnsupportedRoms}, {"debugger", debugger},
            {"debuggerPort", debuggerPort}, {"debuggerNetwork", debuggerNetwork}, {"touchControls", touchControls}};
}

// The keys both apps share, from one machine's settings.
inline QJsonObject sharedMachine(const frondSessions::Preferences& p, bool includePhonePeer = true) {
    using namespace frondSessions;
    QJsonObject o{{"smoothing", p.smooth}, {"sound", p.audio}, {"fastAudio", p.fastAudio}, {"microphone", p.microphone},
                  {"showKeyboard", p.showKeyboard}, {"screenOnly", p.screenOnly},
                  {"touchControls", p.touchControls.isEmpty() ? QStringLiteral("app") : p.touchControls},
                  {"jogControls", jogControlsName(p.jogControls)}, {"jogControlsLandscape", jogLandscapeName(p.jogLandscape)},
                  {"engine", p.fastEngine ? "fast" : "exact"}, {"speed", speedName(p)},
                  {"barShown", p.barShown}, {"showMips", p.showMips}, {"rumble", p.rumble}, {"directStick", p.directStick},
                  {"hostGpu3d", p.hostGpu3d}, {"webPages", p.webPages}, {"webBlockLocal", p.webBlockLocal},
                  {"headphonesIn", p.headphonesIn}, {"batteryMode", p.batteryMode}, {"batteryLevel", p.batteryLevel},
                  {"batteryCharging", p.batteryCharging}, {"usbPort", p.usbPort}, {"wifiModule", p.wifiModule},
                  {"psionModel", p.mako ? "mako" : "revo-plus"}, {"series5RamMib", p.series5RamMib},
                  {"siboRamKib", p.siboRamKib}, {"workaboutSerial", p.workaboutSerial}, {"workaboutNicd", p.workaboutNicd}, {"sienaLanguage", p.sienaLanguage}, {"romLanguage", p.romLanguage},
                  {"osarisRamMib", p.osarisRamMib}, {"geofoxRamMib", p.geofoxRamMib}, {"geofoxKeyboard", p.geofoxKeyboard}};
    if (p.contrastSet) o.insert("contrast", p.contrast);
    if (p.wifiSecurity != "open") o.insert("wifiSecurity", p.wifiSecurity);
    if (p.network != "disabled") o.insert("network", p.network);
    if (includePhonePeer) o.insert("nokiaTestPhone", p.nokiaTestPhone);
    if (p.gamepadSet) o.insert("gamepad", p.gamepad);
    const bool mde = !p.mdeScreen.isEmpty() || p.mdeRamMib || p.mdeStorageMib || p.mdeNetwork != "off" || p.mdeBar != "phone" ||
                     p.mdeCellular != "off" || p.mdeSync != "off" || p.mdeCom1 != "off" || p.mdeCom2 != "off" ||
                     p.mdeCom3 != "off" || p.mdeInfrared != "off" || p.mdeAudioRoute;
    if (mde) {
        // Ports can name a path, port number or connection; those go out as off.
        auto port = [](const QString& value) { return portable(value) ? value : QStringLiteral("off"); };
        QJsonObject d{{"ram", p.mdeRamMib}, {"storage", p.mdeStorageMib}, {"network", p.mdeNetwork}, {"sync", p.mdeSync},
                      {"com1", port(p.mdeCom1)}, {"com2", port(p.mdeCom2)}, {"com3", port(p.mdeCom3)}, {"infrared", port(p.mdeInfrared)},
                      {"cellular", port(p.mdeCellular)}, {"audioRoute", p.mdeAudioRoute}, {"screen", p.mdeScreen},
                      {"edition", p.mdeEdition}, {"bar", p.mdeBar}};
        o.insert("deviceEmulator", d);
    }
    return o;
}

// What only this app reads: the window size, the bar and the peripheral choices, as each app names its own.
inline QJsonObject desktopExtras(const frondSessions::Preferences& p) {
    QJsonObject o{{"barMode", p.barMode}};
    frondSessions::sizeToJson(o, p.scale);
    if (p.peripheralsSet)
        for (auto [key, value] : {std::pair<const char*, const QString*>{"infrared", &p.infrared}, {"serial", &p.serial},
                                  {"usb", &p.usb}, {"bluetooth", &p.bluetooth}})
            o.insert(key, portable(*value) ? *value : QStringLiteral("off"));
    return o;
}

// One machine's entry. The map is the saved text, or empty for the device's defaults.
inline QJsonObject machineEntry(const QString& name, const QString& deviceId, const frondSessions::Preferences& p) {
    const bool geos = frondFirmware::isNokiaGeos(frondFirmware::deviceFromId(deviceId));
    QJsonObject entry{{"name", name}, {"device", deviceId}, {"settings", sharedMachine(p, geos)}, {"desktop", desktopExtras(p)}};
    // The map's text is each app's own (Android's names keys by number), so it sits in the app's part.
    if (p.controllerMapSet && !p.controllerMap.isEmpty()) {
        auto extras = entry.value("desktop").toObject();
        extras.insert("controllerMap", p.controllerMap);
        entry.insert("desktop", extras);
    }
    return entry;
}

inline QByteArray fileBytes(const QJsonObject& app, const QJsonArray& machines) {
    QJsonObject root{{"frondSettings", formatVersion}};
    if (!app.isEmpty()) root.insert("app", app);
    if (!machines.isEmpty()) root.insert("machines", machines);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

struct Parsed {
    QString error;  // empty when the file can be used
    QJsonObject app;
    QJsonArray machines;
};

inline Parsed parse(const QByteArray& bytes) {
    Parsed parsed;
    QJsonParseError failure;
    const auto document = QJsonDocument::fromJson(bytes, &failure);
    if (failure.error != QJsonParseError::NoError || !document.isObject() || !document.object().contains("frondSettings"))
        return {QStringLiteral("That isn't a Frond settings file.")};
    const auto root = document.object();
    if (root.value("frondSettings").toInt() > formatVersion)
        return {QStringLiteral("That settings file is from a newer Frond.")};
    if (root.value("frondSettings").toInt() < 1) return {QStringLiteral("That isn't a Frond settings file.")};
    parsed.app = root.value("app").toObject();
    for (const auto& value : root.value("machines").toArray())
        if (value.isObject() && value.toObject().value("device").isString()) parsed.machines.append(value);
    if (parsed.app.isEmpty() && parsed.machines.isEmpty()) parsed.error = QStringLiteral("That file has no settings in it.");
    return parsed;
}

// Why one machine's entry can't go onto a machine of this device; empty when it can.
inline QString refuse(const QJsonObject& entry, frondFirmware::Device device) {
    const auto id = entry.value("device").toString();
    if (id == frondFirmware::deviceId(device)) return {};
    const auto other = frondFirmware::deviceFromId(id);
    const auto theirs = other == frondFirmware::Device::automatic ? id : frondFirmware::deviceName(other);
    return QStringLiteral("Those settings are for a %1. This machine is a %2.").arg(theirs, frondFirmware::deviceName(device));
}

// The entry's settings put on top of p. Keys that are missing or not valid leave p's value; the device drops what it lacks.
inline frondSessions::Preferences applyMachine(frondSessions::Preferences p, const QJsonObject& entry, frondFirmware::Device device) {
    using namespace frondSessions;
    const auto s = entry.value("settings").toObject();
    const auto extra = entry.value("desktop").toObject();
    auto boolean = [&](const char* key, bool& to) { if (s.value(key).isBool()) to = s.value(key).toBool(); };
    auto oneOf = [&](const char* key, std::initializer_list<const char*> names, QString& to) {
        const auto value = s.value(key).toString();
        for (auto* name : names) if (value == QLatin1String(name)) { to = value; return; }
    };
    auto choice = [&](const char* key, std::initializer_list<int> values, int& to) {
        if (!s.value(key).isDouble()) return;
        for (int value : values) if (s.value(key).toInt() == value) { to = value; return; }
    };
    boolean("smoothing", p.smooth); boolean("sound", p.audio); boolean("fastAudio", p.fastAudio);
    boolean("microphone", p.microphone); boolean("showKeyboard", p.showKeyboard); boolean("screenOnly", p.screenOnly);
    boolean("barShown", p.barShown); boolean("showMips", p.showMips); boolean("rumble", p.rumble);
    boolean("directStick", p.directStick); boolean("hostGpu3d", p.hostGpu3d); boolean("headphonesIn", p.headphonesIn);
    boolean("webPages", p.webPages); boolean("webBlockLocal", p.webBlockLocal);
    oneOf("wifiSecurity", {"open", "wep", "wpa", "wpa2", "mixed"}, p.wifiSecurity);
    oneOf("network", {"disabled", "wireless", "internet", "connected", "timeout", "disconnected"}, p.network);
    boolean("nokiaTestPhone", p.nokiaTestPhone);
    boolean("batteryCharging", p.batteryCharging); boolean("wifiModule", p.wifiModule); boolean("workaboutNicd", p.workaboutNicd);
    oneOf("sienaLanguage", {"", "us", "swedish", "spanish"}, p.sienaLanguage);
    oneOf("romLanguage", {"", "english"}, p.romLanguage);
    if (s.value("gamepad").isBool()) { p.gamepad = s.value("gamepad").toBool(); p.gamepadSet = true; }
    if (const auto name = s.value("jogControls").toString(); name == "hidden" || name == "screen" || name == "keyboard")
        p.jogControls = name == "hidden" ? JogControls::hidden : name == "screen" ? JogControls::screen : JogControls::keyboard;
    if (const auto name = s.value("jogControlsLandscape").toString(); name == "hidden" || name == "beside" || name == "under" || name == "over")
        p.jogLandscape = name == "hidden" ? JogLandscape::hidden : name == "beside" ? JogLandscape::beside
                       : name == "under" ? JogLandscape::under : JogLandscape::over;
    if (const auto name = s.value("engine").toString(); name == "fast" || name == "exact") p.fastEngine = name == "fast";
    if (const auto name = s.value("speed").toString(); speedChoices(false).contains(name)) setSpeed(&p, name);
    if (s.value("contrast").isDouble()) { p.contrast = std::clamp(s.value("contrast").toInt(), 0, 100); p.contrastSet = true; }
    oneOf("batteryMode", {"max", "level", "host"}, p.batteryMode);
    if (s.value("batteryLevel").isDouble()) p.batteryLevel = std::clamp(s.value("batteryLevel").toInt(), 0, 100);
    oneOf("usbPort", {"off", "printer", "wifi"}, p.usbPort);
    if (const auto name = s.value("psionModel").toString(); name == "mako" || name == "revo-plus") p.mako = name == "mako";
    // The RAM sizes, the Workabout connector, the Geofox keyboard and the Device Emulator's RAM, Storage, screen and keys are set
    // when a machine is added and can't be changed after, so an import leaves them.
    for (auto [key, to] : {std::pair<const char*, QString*>{"infrared", &p.infrared}, {"serial", &p.serial}, {"usb", &p.usb},
                           {"bluetooth", &p.bluetooth}})
        if (extra.value(key).isString() && portable(extra.value(key).toString())) { *to = extra.value(key).toString(); p.peripheralsSet = true; }
    if (const auto touch = s.value("touchControls").toString(); touch == "app" || touchControlsValid(touch))
        p.touchControls = touch == "app" ? QString() : touch;
    if (const auto mode = extra.value("barMode").toString(); mode == "autohide" || mode == "space") p.barMode = mode;
    if (extra.value("scale").isDouble() && extra.value("scale").toInt() >= 0 && extra.value("scale").toInt() <= 16) p.scale = frondSessions::sizeFromMode(extra.value("sizeMode").toString(), extra.value("scale").toInt());
    if (const auto d = s.value("deviceEmulator").toObject(); !d.isEmpty()) {
        auto text = [&](const char* key, std::initializer_list<const char*> names, QString& to) {
            const auto value = d.value(key).toString();
            for (auto* name : names) if (value == QLatin1String(name)) { to = value; return; }
        };
        if (d.value("audioRoute").isDouble()) p.mdeAudioRoute = std::clamp(d.value("audioRoute").toInt(), 0, 7);
        text("network", {"off", "ne2000", "cs8900"}, p.mdeNetwork);
        text("sync", {"off", "dma", "serial"}, p.mdeSync);
        text("bar", {"phone", "numbered", "numbered-below"}, p.mdeBar);
        for (auto [key, to] : {std::pair<const char*, QString*>{"com1", &p.mdeCom1}, {"com2", &p.mdeCom2}, {"com3", &p.mdeCom3},
                               {"infrared", &p.mdeInfrared}, {"cellular", &p.mdeCellular}})
            if (d.value(key).isString() && portable(d.value(key).toString())) *to = d.value(key).toString();
    }
    // The control map, kept only as far as the device has those buttons.
    // A desktop part without a map means the device's defaults; a file with no desktop part leaves the controls alone.
    if (entry.contains("desktop")) { p.controllerMapSet = false; p.controllerMap.clear(); }
    if (extra.value("controllerMap").isString() && device != frondFirmware::Device::automatic) {
        const auto& profile = frondFirmware::profile(device);
        p.controllerMap = QString::fromStdString(decodeControllerMap(extra.value("controllerMap").toString().toStdString(), profile).encode());
        p.controllerMapSet = true;
    }
    dropAbsentPeripherals(device, &p);
    return p;
}

inline QString labelFor(const QString& key) {
    static const QMap<QString, QString> labels{
        {"smoothing", "Smooth screen"}, {"sound", "Sound"}, {"fastAudio", "Low-latency audio"}, {"microphone", "Microphone"},
        {"showKeyboard", "Show keyboard"}, {"screenOnly", "Screen only"}, {"touchControls", "Touch controls"}, {"barMode", "Top bar"}, {"jogControls", "Jog controls"},
        {"jogControlsLandscape", "Jog controls in landscape"}, {"engine", "Engine"}, {"speed", "Speed"},
        {"contrast", "Contrast"}, {"barShown", "Bar"}, {"showMips", "CPU speed readout"}, {"rumble", "Rumble"},
        {"directStick", "Direct stick"}, {"hostGpu3d", "Host GPU 3D"}, {"webPages", "Web pages"}, {"webBlockLocal", "Block local sites"}, {"headphonesIn", "Headphones"}, {"network", "Network"}, {"nokiaTestPhone", "Phone peer"}, {"wifiSecurity", "Wi-Fi security"}, {"batteryMode", "Battery"},
        {"batteryLevel", "Battery level"}, {"batteryCharging", "Charging"}, {"infrared", "Infrared"}, {"serial", "Serial port"},
        {"bluetooth", "Bluetooth"}, {"usbPort", "USB port"}, {"wifiModule", "Wi-Fi module"}, {"psionModel", "Model"},
        {"gamepad", "Game controller"}, {"deviceEmulator", "Device Emulator"}, {"com1", "COM1"}, {"com2", "COM2"}, {"com3", "COM3"},
        {"usbPort", "USB port"}, {"audioRoute", "Audio route"}, {"wifiModule", "Wi-Fi module"}, {"batteryCharging", "Charging"}, {"controllerMap", "Controls"}, {"scale", "Size"}, {"usb", "USB"},
        {"autosaveMinutes", "Autosave (minutes)"}, {"resume", "Resume last machine on startup"}, {"allowUnsupportedRoms", "Allow unsupported ROMs"},
        {"debugger", "Debugger"}, {"debuggerPort", "Debugger port"}, {"debuggerNetwork", "Debugger on the network"}};
    if (labels.contains(key)) return labels.value(key);
    // Any other key as words: "audioRoute" is "Audio route".
    QString words;
    for (const auto ch : key) {
        if (ch.isUpper() && !words.isEmpty()) words += ' ';
        words += words.isEmpty() ? ch.toUpper() : ch.toLower();
    }
    return words;
}
inline QString valueText(const QJsonValue& value) {
    if (value.isBool()) return value.toBool() ? QStringLiteral("on") : QStringLiteral("off");
    if (value.isDouble()) return QString::number(value.toInt());
    if (value.isObject()) return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    if (value.isUndefined()) return QStringLiteral("not set");
    return value.toString();
}

// "Label: old to new" for each key that differs between two objects; nested objects (Device Emulator) by their own keys.
inline QStringList changes(const QJsonObject& before, const QJsonObject& after, const QString& prefix = {}) {
    QStringList lines;
    QStringList keys = after.keys();
    for (const auto& key : before.keys()) if (!keys.contains(key)) keys << key;
    keys.sort();
    for (const auto& key : keys) {
        const auto was = before.value(key), now = after.value(key);
        if (was == now) continue;
        if (was.isObject() || now.isObject()) {
            lines << changes(was.toObject(), now.toObject(), prefix + labelFor(key) + ' ');
            continue;
        }
        // An object missing on one side is all defaults.
        const bool plain = was.isUndefined() || now.isUndefined();
        const auto present = was.isUndefined() ? now : was;
        if (plain && !prefix.isEmpty() && (present.toString() == "off" || present.toString() == "phone" || present.toString().isEmpty() ||
                                           (present.isDouble() && present.toInt() == 0))) continue;
        lines << QStringLiteral("%1%2: %3 to %4").arg(prefix, labelFor(key), valueText(was), valueText(now));
    }
    return lines;
}

// What importing the entry onto a machine changes, as lines for the confirmation.
inline QStringList machineChanges(const frondSessions::Preferences& before, const frondSessions::Preferences& after) {
    auto a = sharedMachine(before), b = sharedMachine(after);
    auto lines = changes(a, b);
    lines << changes(desktopExtras(before), desktopExtras(after));
    if (before.controllerMapSet != after.controllerMapSet || before.controllerMap != after.controllerMap)
        lines << QStringLiteral("Controls: changed");
    return lines;
}

// The app settings the file gives, taken over `before`'s kinds of value.
inline QJsonObject appApply(const QJsonObject& before, const QJsonObject& file) {
    QJsonObject after = before;
    for (const auto& key : before.keys()) {
        const auto value = file.value(key);
        if (value.type() == before.value(key).type() && !value.isUndefined()) after.insert(key, value);
    }
    if (!frondSessions::touchControlsValid(after.value("touchControls").toString())) after.insert("touchControls", before.value("touchControls"));
    const int minutes = after.value("autosaveMinutes").toInt(-1);
    if (minutes != 0 && minutes != 1 && minutes != 5 && minutes != 10 && minutes != 30)
        after.insert("autosaveMinutes", before.value("autosaveMinutes"));
    if (after.value("debuggerPort").toInt() < 1 || after.value("debuggerPort").toInt() > 65535) after.insert("debuggerPort", before.value("debuggerPort"));
    return after;
}
inline QStringList appChanges(const QJsonObject& before, const QJsonObject& file) { return changes(before, appApply(before, file)); }

}  // namespace frondSettingsFile

#endif
