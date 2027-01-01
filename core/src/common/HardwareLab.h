#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>

namespace frondLab {
// One machine per core process. Reset on launch, then access on the guest thread only.
// These are test conditions on the host, outside the saved hardware.
struct Lab {
    uint64_t nowNs{};
    bool serialCts{true}, serialOnline{true}, serialOverrun{}, irOnline{true};
    unsigned serialLoss{}, irLoss{}, serialDelayMs{}, irDelayMs{};
    struct {
        bool online{true}, suspend{}, stall{}, reset{};
    } usb;
    unsigned keyboardPulses{}, keyboardRepeat{}, keyboardCorrupt{};
    bool callMute{}, bluetoothDisconnect{}, remoteOnline{}, remoteReceiver{};
    unsigned callDrop{}, bluetoothDropAcl{};
    bool modemBusy{}, modemDrop{}, cardPower{true}, cardIrq{true}, cardOnline{true};
    uint64_t cardGeneration{};
    bool localTalkOnline{true};
    unsigned localTalkDrop{}, localTalkNoCts{};

    bool Set(std::string_view arg) {
        const auto split = arg.find('=');
        if (split == std::string_view::npos) return false;
        const auto name = arg.substr(0, split), text = arg.substr(split + 1);
        unsigned n{};
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), n);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return false;
        if (name == "serial-cts" && n <= 1) serialCts = n;
        else if (name == "serial-online" && n <= 1) serialOnline = n;
        else if (name == "serial-overrun" && n <= 1) serialOverrun = n;
        else if (name == "serial-loss" && n <= 100) serialLoss = n;
        else if (name == "serial-delay" && n <= 60000) serialDelayMs = n;
        else if (name == "ir-online" && n <= 1) irOnline = n;
        else if (name == "ir-loss" && n <= 100) irLoss = n;
        else if (name == "ir-delay" && n <= 60000) irDelayMs = n;
        else if (name == "usb-online" && n <= 1) usb.online = n;
        else if (name == "usb-suspend" && n <= 1) usb.suspend = n;
        else if (name == "usb-stall" && n <= 1) usb.stall = n;
        else if (name == "usb-reset" && n <= 1) usb.reset = n;
        else if (name == "keyboard-pulses" && n <= 3) keyboardPulses = n;
        else if (name == "keyboard-repeat" && n <= 5) keyboardRepeat = n;
        else if (name == "keyboard-corrupt" && n <= 8) keyboardCorrupt = n;
        else if (name == "call-mute" && n <= 1) callMute = n;
        else if (name == "call-drop" && n <= 255) callDrop = n;
        else if (name == "bluetooth-disconnect" && n <= 1) bluetoothDisconnect = n;
        else if (name == "bluetooth-drop-acl" && n <= 255) bluetoothDropAcl = n;
        else if (name == "remote-online" && n <= 1) remoteOnline = n;
        else if (name == "remote-receiver" && n <= 1) remoteReceiver = n;
        else if (name == "modem-busy" && n <= 1) modemBusy = n;
        else if (name == "modem-drop" && n <= 1) modemDrop = n;
        else if (name == "card-irq" && n <= 1) cardIrq = n;
        else if ((name == "card-power" || name == "card-online") && n <= 1) {
            auto& line = name == "card-power" ? cardPower : cardOnline;
            if (line != bool(n)) ++cardGeneration;
            line = n;
        }
        else if (name == "localtalk-online" && n <= 1) localTalkOnline = n;
        else if (name == "localtalk-drop" && n <= 255) localTalkDrop = n;
        else if (name == "localtalk-no-cts" && n <= 255) localTalkNoCts = n;
        else return false;
        return true;
    }
};

inline Lab& Current() {
    static Lab lab;
    return lab;
}
}  // namespace frondLab
