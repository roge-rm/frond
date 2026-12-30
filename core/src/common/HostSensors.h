#pragma once

#include "device_profile5.h"

#include <cmath>
#include <locale>
#include <sstream>
#include <string>

namespace frondSensors {

struct HostSensors {
    bool temperature{}, light{}, acceleration{}, proximity{};

    explicit HostSensors(int type) {
        const auto* profile = deviceProfile5(type);
        if (!profile) return;
        temperature = profile->board == DeviceBoard5::omap2420NokiaN8x0;
        acceleration = proximity = profile->board == DeviceBoard5::omap3430NokiaN900;
        light = acceleration || type == deviceTypeNokiaN810;
    }

    bool supports(const std::string& command) const {
        if (command == "maemo-temperature") return temperature;
        if (command == "maemo-light") return light;
        if (command == "maemo-acceleration") return acceleration;
        return command == "maemo-proximity" && proximity;
    }
};

// The control socket uses integer thousandths of a degree.
inline std::string temperatureArgument(std::string text) {
    if (text.find_first_not_of(" +-0123456789.,") != std::string::npos) return {};
    for (auto& c : text) if (c == ',') c = '.';
    std::istringstream fields(text);
    fields.imbue(std::locale::classic());
    double degrees;
    char extra;
    if (!(fields >> degrees) || fields >> extra || degrees < -55 || degrees > 125) return {};
    return std::to_string(std::lround(degrees * 1000));
}

struct Reading {
    int x{}, y{}, z{};

    const char* parse(const std::string& command, const std::string& argument) {
        std::istringstream fields(argument);
        char extra;
        if (command == "maemo-temperature") {
            if (!(fields >> x) || fields >> extra || x < -55000 || x > 125000)
                return "Enter a temperature from −55 to 125 °C.";
        } else if (command == "maemo-light") {
            if (!(fields >> x >> y) || fields >> extra || x < 0 || x > 65535 || y < 0 || y > 65535)
                return "Give the two light readings (0–65535).";
        } else if (command == "maemo-acceleration") {
            if (!(fields >> x >> y >> z) || fields >> extra ||
                x < -8000 || x > 8000 || y < -8000 || y > 8000 || z < -8000 || z > 8000)
                return "Give X, Y and Z in milli-g (−8000 to 8000).";
        } else if (command == "maemo-proximity") {
            if (argument != "near" && argument != "far") return "Use near or far.";
            x = argument == "near";
        } else return "Unknown sensor.";
        return nullptr;
    }
};

struct Reply {
    bool ok;
    std::string code, message;
};

template <typename Apply>
Reply set(int type, const std::string& command, const std::string& argument, Apply apply) {
    if (!HostSensors(type).supports(command))
        return {false, "unsupported", "This sensor is unavailable on this model."};
    Reading value;
    if (const auto* error = value.parse(command, argument)) return {false, "argument", error};
    apply(value);
    return {true, command.substr(6), argument};
}

}  // namespace frondSensors
