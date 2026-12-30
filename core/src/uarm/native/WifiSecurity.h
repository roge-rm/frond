#pragma once

#include <string_view>
#include "SoC.h"

inline bool supportsWifiSecurity(DeviceType5 device) {
    return device == deviceTypeTX || device == deviceTypeIpaq210 || device == deviceTypeRx5915;
}

enum class WifiTestResult { applied, unavailable, argument };

inline WifiTestResult wifiFault(SoC& soc, std::string_view action) {
    if (action == "rekey")
        return supportsWifiSecurity(soc.GetDeviceType()) && soc.networkSimulation.RekeyWifi()
                   ? WifiTestResult::applied : WifiTestResult::unavailable;
    if (soc.GetDeviceType() != deviceTypeTX || !soc.wirelessDevice) return WifiTestResult::unavailable;
    if (action == "command") soc.wirelessDevice->DropNextCommandReply();
    else if (action == "tx-done") soc.wirelessDevice->DropNextTxDone();
    else if (action == "data") soc.wirelessDevice->DropNextDataFrame();
    else return WifiTestResult::argument;
    return WifiTestResult::applied;
}
