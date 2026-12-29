#pragma once

#include <string_view>

namespace frondRadio {

class VirtualSim {
public:
    static constexpr std::string_view iccid = "8901000000000000001";
    static constexpr std::string_view imsi = "001010000000001";
    static constexpr std::string_view number = "+12025550100";
    static constexpr std::string_view pin = "1234";
    static constexpr std::string_view pin2 = "5678";
    static constexpr std::string_view puk = "12345678";  // For both PINs.
    static constexpr std::string_view operatorCode = "00101";
    static constexpr std::string_view operatorName = "Frond";
};

}
