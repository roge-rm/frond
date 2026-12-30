#pragma once

#include "Connections.h"

namespace frond::symbian {

inline bool routed(int device, DeviceHardware5 port, std::string_view argument) {
    using namespace frondConnection;
    // The Bluetooth transport already holds the resolved Unix socket path.
    const auto scheme = port == DeviceHardware5::bluetooth && argument != "off"
        ? std::string_view("socket") : argument.substr(0, argument.find(':'));
    return Connections(device).route(port, scheme).result == Result::Ready;
}

}
