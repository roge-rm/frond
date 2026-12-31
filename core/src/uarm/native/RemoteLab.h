#pragma once

#include "SonyRemote.h"
#include "soc_ClieHhe.h"

namespace frondRemote {
inline bool Set(SoC& soc, std::string_view arg) {
    if (soc.GetDeviceType() != deviceTypeClieVZ90) return false;
    auto* hhe = dynamic_cast<SocHhe*>(&soc);
    return hhe && Apply(*hhe, arg);
}
}
