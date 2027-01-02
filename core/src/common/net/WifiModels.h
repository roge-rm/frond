#pragma once
#include "device_profile5.h"

namespace frondNet::WifiModels {
// Modes offered by the simulated access point. The guest driver chooses what it can join.
inline bool Libertas(int type) {
    return type == deviceTypeTX || type == deviceTypePalmLifeDrive ||
           type == deviceTypeIpaq210 || type == deviceTypeRx5915;
}
inline bool Wpa(int type) {
    return Libertas(type) || type == deviceTypeRx1950 || type == deviceTypeH4350 ||
           type == deviceTypeAximX51v || type == deviceTypeNokia770 || type == deviceTypeNokiaN800 ||
           type == deviceTypeNokiaN810 || type == deviceTypeNokiaN900 || type == deviceTypeNokia9500 ||
           type == deviceTypeNokia9300i || type == deviceTypeNokiaE90 || type == deviceTypeClieTH55 || type == deviceTypeClieVZ90 ||
           type == deviceTypeClieTJ37;
}
inline bool Wep(int type) {
    return Wpa(type) || deviceProfileHasPalmSdioWifi5(type) || deviceTypeIsClieNx73Board5(type) ||
           deviceTypeIsZaurusNand5(type) || deviceTypeIsDana5(type) || type == deviceTypeClieUX50 ||
           type == deviceTypePalmTungstenC || type == deviceTypePsionNetBook || type == deviceTypePsionNetPad;
}
// Prism and Hermes can use the Frond driver records with a protected AP.
inline bool AccessPoint(int type) { return Wep(type); }
}  // namespace frondNet::WifiModels
