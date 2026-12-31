#pragma once

#include "HardwareLab.h"
#include "device_profile5.h"

namespace frondLab {
inline bool Set(int type, std::string_view arg) {
    const auto* profile = deviceProfile5(type);
    if (!profile) return false;
    using Part = DeviceHardware5;
    const auto has = [&](Part part) { return deviceProfileRuns5(*profile, part); };
    const auto name = arg.substr(0, arg.find('='));
    const bool m68k = deviceProfileRuns68k5(type);
    bool allowed = false;
    if (name.find("usb-") == 0) allowed = has(Part::usb);
    else if (name.find("serial-") == 0) allowed = has(Part::serial) &&
        (!m68k || (name != "serial-overrun" && name != "serial-cts"));
    else if (name.find("ir-") == 0) allowed = has(Part::infrared);
    else if (name == "keyboard-pulses") allowed = deviceProfileSerialKeyboard5(type);
    else if (name == "keyboard-corrupt") allowed = has(Part::infraredKeyboard);
    else if (name == "keyboard-repeat") allowed = deviceProfileSerialKeyboard5(type) || has(Part::infraredKeyboard);
    else if (name.find("localtalk-") == 0) allowed = has(Part::localTalk);
    else if (name.find("call-") == 0) allowed = has(Part::callAudio);
    else if (name.find("bluetooth-") == 0) allowed = has(Part::bluetooth);
    else if (name.find("modem-") == 0) allowed = profile->capabilities.modem;
    else if (name == "card-irq") allowed = type == deviceTypeGeofoxOne;
    else if (name == "card-power" || name == "card-online")
        allowed = type == deviceTypeGeofoxOne || type == deviceTypeTrgPro || type == deviceTypeHandEra330;
    else if (name == "remote-online") allowed = deviceTypeIsClieSz5(type);
    else if (name == "remote-receiver") allowed = type >= deviceTypeClieT600C && type <= deviceTypeClieT625C;
    return allowed && Current().Set(arg);
}
}  // namespace frondLab
