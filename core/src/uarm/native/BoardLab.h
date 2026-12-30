#pragma once
#include "HardwareControls.h"
#include "RemoteLab.h"
#include "JornadaSoc.h"
#include "jornada720_board.h"

namespace frondLab {
inline bool SetBoard(SoC& soc, bool pxaSerial, std::string_view arg) {
    if (arg.find("serial-overrun=") == 0 && !pxaSerial) return false;
    const auto type = soc.GetDeviceType();
    if (type == deviceTypeHpJornada720 || type == deviceTypeHpJornada728) {
        if (arg == "smartcard=0" || arg == "smartcard=1") {
            auto& board = static_cast<JornadaSoc&>(soc).Machine().board();
            return static_cast<Jornada720Board&>(board).setSmartCardInserted(arg.back() == '1');
        }
    }
    return frondRemote::Set(soc, arg) || Set(type, arg);
}
}  // namespace frondLab
