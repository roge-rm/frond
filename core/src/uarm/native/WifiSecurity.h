#pragma once

#include <string_view>
#include "SoC.h"
#include "net/WifiModels.h"
#include "net/WifiLab.h"

inline bool supportsWifiSecurity(DeviceType5 device) {
    return frondNet::WifiModels::AccessPoint(device);
}

inline bool setWifiSecurity(SoC& soc, const std::string& mode) {
    const auto device = soc.GetDeviceType();
    if (!supportsWifiSecurity(device) || !frondNet::WifiLab::ValidMode(mode)) return false;
    frondNet::WifiLab::Current().Mode(mode);
    return !frondNet::WifiModels::Libertas(device) || soc.networkSimulation.SetWifiSecurity(mode);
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
