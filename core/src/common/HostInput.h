#pragma once

#include "device_profile5.h"

namespace frondInput {

// The host chooses the input route. The board still interprets presses and coordinates.
struct HostInput {
    bool keyboard{}, serialKeyboard{}, infraredKeyboard{}, gamepad{}, analogue{}, remote{}, androidRemote{}, menuKey{};
    const char* layout{};
    const char* buttons{""};

    explicit HostInput(int type) {
        const auto* p = deviceProfile5(type);
        if (p) *this = HostInput(*p);
    }
    explicit HostInput(const DeviceProfile5& p) {
        const int type = p.deviceType;
        keyboard = deviceKeyboardChoice5(type);
        serialKeyboard = deviceProfileSerialKeyboard5(type);
        infraredKeyboard = deviceProfileRuns5(p, DeviceHardware5::infraredKeyboard);
        gamepad = p.frontend.clieGamepad;
        analogue = p.art == DeviceArt::zodiac;
        remote = deviceTypeIsZaurusClamshell5(type);
        // Android also queries the Poodle jack.
        androidRemote = deviceTypeIsZaurus5(type);
        menuKey = type == deviceTypePalmTungstenC || type == deviceTypePalmTreo600 || deviceTypeIsPxaTreo5(type);
        if (analogue)
            layout = "up|down|left|right|stick-press|app1|app2|app3|app4|home|function|trigger-left|trigger-right";
        else if (deviceTypeIsPsion5mxFamily5(type) || type == deviceTypePsionSeries5)
            layout = "up|down|left|right|psion-enter|power|psion-record|psion-play|psion-stop";
        else if (type == deviceTypeOregonOsaris || type == deviceTypeGeofoxOne)
            layout = "up|down|left|right|psion-enter|power";
        buttons = layout ? layout : (p.frontend.buttons ? p.frontend.buttons : "");
    }

    static constexpr bool bootKeyboard(int scan) {
        return (scan >= 4 && scan <= 0x65) || (scan >= 0xe0 && scan <= 0xe7);
    }
};

}  // namespace frondInput
