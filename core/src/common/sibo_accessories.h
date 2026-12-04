#pragma once

#include "device_type5.h"

#include <string_view>

namespace sibo {

inline constexpr char threeLinkRomFile[] = "3link.rom";
inline constexpr char threeFaxRomFile[] = "3fax.rom";
inline constexpr unsigned threeFaxRomBytes = 1 << 20;
inline constexpr unsigned threeLinkRomBytes = 128 * 1024;
inline constexpr char acornSpellPack[] = "acorn-spell.frondssd";
inline constexpr unsigned acornSpellBytes = 512 * 1024;
inline constexpr char acornSpellSha256[] =
    "d7209759e69162940bbcd51b1d0092629fdfd19617374df230b0832ec80924e1";

inline constexpr unsigned faxPageBytes = (2 << 20) + 512;

inline bool faxPageFile(std::string_view name) {
    return name.size() == 14 && name.substr(0, 4) == "fax-" && name.substr(10) == ".tif" &&
           name.substr(4, 6).find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") ==
               std::string_view::npos;
}

inline bool supportsThreeFax(int device) {
    return device == deviceTypePsion3a;
}

inline bool supportsThreeLinkRom(int device) {
    return device == deviceTypePsion3 || device == deviceTypeAcornPocketBook ||
           device == deviceTypePsion3a || device == deviceTypeAcornPocketBook2;
}

}
