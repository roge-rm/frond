#pragma once

#include <string_view>
#include <vector>

#include "device_profile5.h"

namespace frondPeripheral {

enum class Availability { Absent, Pending, Ready, UnknownState, Occupied };
struct Change {
    Availability status;
    const char* command = "";
    explicit operator bool() const { return status == Availability::Ready; }
};

struct CardSlot {
    std::string_view modem, ethernet, waveLan, gsm;
    bool storageBusy;
    std::string_view camera = {};
    bool storageKnown = false;
};

// The caller keeps the last state reported by the core. Empty means it hasn't replied yet.
// Only update the displayed attachment once the core accepts the request.
class Peripherals {
public:
    explicit Peripherals(int type) : type(type) {
        if (const auto* profile = deviceProfile5(type)) {
            present = deviceProfilePresentHardware5(*profile);
            supported = deviceProfileSupportedHardware5(*profile);
            // Spitz uses the USB connector for either a cable or a drive.
            if (deviceTypeIsSpitz5(type)) supported |= uint64_t(DeviceHardware5::usbHost);
        }
    }

    Availability hardware(DeviceHardware5 part) const {
        if (supported & uint64_t(part)) return Availability::Ready;
        if (present & uint64_t(part)) return Availability::Pending;
        return Availability::Absent;
    }

    // Serial shares its connector with 3Fax. The infrared keyboard occupies the beam port.
    Change port(DeviceHardware5 part, bool occupied) const {
        const auto status = hardware(part);
        if (status != Availability::Ready) return {status};
        if (occupied) return {Availability::Occupied};
        switch (part) {
            case DeviceHardware5::serial: return {status, "serial-mode"};
            case DeviceHardware5::infrared: return {status, "irda-mode"};
            case DeviceHardware5::usb: return {status, "usb-mode"};
            case DeviceHardware5::bluetooth: return {status, "bluetooth-mode"};
            default: return {Availability::Absent};
        }
    }

    std::vector<const char*> usbChoices(std::string_view current, bool cable) const {
        std::vector<const char*> choices;
        for (const char* name : {"off", "drive", "keyboard", "mouse", "printer"})
            if (usbHost(name, current, cable)) choices.push_back(name);
        return choices;
    }

    // Devices with a shared card slot can always eject the active card. Wait for all
    // competing slots to report their state before inserting a different card.
    Change card(std::string_view name, const CardSlot& state, bool insert) const {
        if (type == deviceTypeCasioBe300) {
            const std::string_view storage = !state.storageKnown ? "" : state.storageBusy ? "in" : "out";
            struct Choice { std::string_view name, value; const char* command; };
            const Choice choices[] = {
                {"storage", storage, "cf-card"}, {"modem", state.modem, "cf-modem"},
                {"ethernet", state.ethernet, "cf-network"}, {"camera", state.camera, "cf-camera"}
            };
            const char* selected = nullptr;
            bool unknown = false, occupied = false;
            for (const auto& choice : choices) {
                const auto value = choice.value;
                const bool active = value == "in" || value == "inserted" || value == choice.name ||
                                    (choice.name == "ethernet" && value == "ne2000");
                if (choice.name == name) {
                    if (value == "unsupported") return {Availability::Pending};
                    if (!insert && !active) return {Availability::UnknownState};
                    selected = choice.command;
                }
                if (active) occupied = true;
                else if (value != "off" && value != "out" && value != "unsupported") unknown = true;
            }
            if (!selected) return {Availability::Absent};
            if (insert && occupied) return {Availability::Occupied};
            if (insert && unknown) return {Availability::UnknownState};
            return {Availability::Ready, selected};
        }
        const bool pad = type == deviceTypePsionNetPad;
        const bool book = type == deviceTypePsionNetBook;
        const bool series = type == deviceTypePsionSeries7;
        const char* command;
        std::string_view current;
        if (name == "modem" && hardware(DeviceHardware5::compactFlashModem) == Availability::Ready) {
            command = "cf-modem";
            current = state.modem;
        } else if (name == "modem" && (series || book)) {
            command = "series7-modem";
            current = state.modem;
        } else if (name == "ethernet" && book) {
            command = "netbook-ethernet";
            current = state.ethernet;
        } else if (name == "wavelan" && (book || pad)) {
            command = "wavelan-card";
            current = state.waveLan;
        } else if (name == "gsm" && pad) {
            command = "netpad-gsm-card";
            current = state.gsm;
        } else return {series && name == "wavelan" ? Availability::Pending : Availability::Absent};
        if (current == "unsupported") return {Availability::Pending};
        if (current.empty()) return {Availability::UnknownState};
        if (insert) {
            if (pad && (state.waveLan != "off" || (state.gsm != "off" && state.gsm != "unsupported")))
                return {Availability::Occupied};
            if (!pad && (state.storageBusy || state.modem != "off" ||
                         (book && (state.ethernet != "off" || state.waveLan != "off"))))
                return {Availability::Occupied};
        } else if (current != name && current != "connected" && current != "inserted") {
            return {Availability::UnknownState};
        }
        return {Availability::Ready, command};
    }

    // "drive" takes the image path as its command argument. The other choices use their names.
    Change usbHost(std::string_view choice, std::string_view current, bool cable) const {
        const bool spitz = deviceTypeIsSpitz5(type);
        const bool zaurus = spitz || type == deviceTypeTosa;
        const bool maemo = deviceTypeIsN8x05(type);
        const bool jornada = type == deviceTypeHpJornada820;
        const auto port = hardware(DeviceHardware5::usbHost);
        if (port != Availability::Ready) return {port};
        if (!zaurus && !maemo && !jornada && type != deviceTypeIpaq210)
            return {Availability::Pending};
        const char* command = zaurus ? "zaurus-usb-host" : maemo ? "maemo-usb-host" : "ipaq-usb-host";
        if (choice.empty()) return {Availability::Ready, command};
        if (choice != "off") {
            if (choice != "drive" && choice != "keyboard" && choice != "mouse" && choice != "printer")
                return {Availability::Absent};
            if ((zaurus && choice != "drive") || (jornada && choice != "mouse"))
                return {Availability::Absent};
            if (maemo && choice == "printer") return {Availability::Pending};
            if (spitz && cable) return {Availability::Occupied};
        }
        if (current.empty()) return {Availability::UnknownState};
        if (choice != "off" && current != "off" && current != choice) return {Availability::Occupied};
        return {Availability::Ready, command};
    }

    Change keyboard(bool infrared, bool attach, bool portInUse) const {
        const auto status = hardware(infrared ? DeviceHardware5::infraredKeyboard : DeviceHardware5::serialKeyboard);
        if (status != Availability::Ready) return {status};
        if (attach && portInUse) return {Availability::Occupied};
        return {Availability::Ready, infrared ? "keyboard-attach" : "serial-mode"};
    }

private:
    int type;
    uint64_t present = 0, supported = 0;
};

}
