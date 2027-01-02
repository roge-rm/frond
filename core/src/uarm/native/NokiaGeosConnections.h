#pragma once

#include "Connections.h"

namespace frond::nokiaGeos {

inline frondConnection::Result route(int device, DeviceHardware5 port, std::string_view choice,
                                     bool occupied, bool nativeTty = false) {
    using namespace frondConnection;
    const auto scheme = choice.substr(0, choice.find(':'));
    if (port != DeviceHardware5::serial && port != DeviceHardware5::infrared) return Result::Unsupported;
    if (nativeTty && port == DeviceHardware5::serial && scheme == "host") {
        const auto access = frondPeripheral::Peripherals(device).port(port, occupied);
        if (access) return Result::Ready;
        return access.status == frondPeripheral::Availability::Occupied ? Result::Busy : Result::Unsupported;
    }
    const auto link = Connections(device).route(port, scheme, occupied);
    if (link.result != Result::Ready) return link.result;
    if (link.endpoint == Endpoint::Service && scheme != "printer") return Result::Unsupported;
    return Result::Ready;
}

}
