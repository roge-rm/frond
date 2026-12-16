#ifndef FROND_GPS_POSITION_H
#define FROND_GPS_POSITION_H

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <locale>
#include <optional>
#include <sstream>
#include <string>

namespace frondGps {

struct Coordinates {
    // Ten-millionths of a degree.
    int32_t latitude, longitude;
};

inline void AddSentence(std::string& output, const std::string& body) {
    uint8_t checksum = 0;
    for (const char byte : body) checksum ^= byte;
    char suffix[6];
    std::snprintf(suffix, sizeof suffix, "*%02X\r\n", unsigned(checksum));
    output += "$" + body + suffix;
}

inline std::string Coordinate(int32_t value, int width, char positive, char negative) {
    const auto total = (int64_t(std::abs(value)) * 600000 + 5000000) / 10000000;
    char text[24];
    std::snprintf(text, sizeof text, "%0*lld%02lld.%04lld,%c", width,
                  static_cast<long long>(total / 600000),
                  static_cast<long long>(total / 10000 % 60),
                  static_cast<long long>(total % 10000),
                  value < 0 ? negative : positive);
    return text;
}

inline std::optional<Coordinates> ParsePosition(const std::string& position) {
    std::istringstream input(position);
    input.imbue(std::locale::classic());
    double lat, lon;
    char comma;
    if (!(input >> std::noskipws >> lat >> comma >> lon) || comma != ',' || !input.eof() ||
        !std::isfinite(lat) || !std::isfinite(lon) || std::abs(lat) > 90 || std::abs(lon) > 180)
        return {};
    return Coordinates{int32_t(std::lround(lat * 10000000)), int32_t(std::lround(lon * 10000000))};
}

inline std::string Sentences(const std::optional<Coordinates>& fix, uint64_t second) {
    char stamp[10];
    const auto daySeconds = unsigned((second + 43200) % 86400);
    std::snprintf(stamp, sizeof stamp, "%02u%02u%02u.00", daySeconds / 3600,
                  daySeconds / 60 % 60, daySeconds % 60);
    std::string output;
    if (!fix) {
        AddSentence(output, "GPGGA," + std::string(stamp) + ",,,,,0,00,99.9,,,,,,");
        AddSentence(output, "GPRMC," + std::string(stamp) + ",V,,,,,,,010124,,");
        AddSentence(output, "GPGLL,,,,," + std::string(stamp) + ",V");
        AddSentence(output, "GPGSA,A,1,,,,,,,,,,,,,99.9,99.9,99.9");
        AddSentence(output, "GPGSV,1,1,00");
        return output;
    }
    const auto position = *fix;
    const auto coordinates = Coordinate(position.latitude, 2, 'N', 'S') + "," +
                             Coordinate(position.longitude, 3, 'E', 'W');
    AddSentence(output, "GPGGA," + std::string(stamp) + "," + coordinates +
                        ",1,04,1.0,0.0,M,0.0,M,,");
    AddSentence(output, "GPRMC," + std::string(stamp) + ",A," + coordinates +
                        ",0.0,0.0,010124,,");
    AddSentence(output, "GPGLL," + coordinates + "," + stamp + ",A");
    AddSentence(output, "GPGSA,A,3,01,03,06,09,,,,,,,,,1.8,1.0,1.5");
    AddSentence(output, "GPGSV,1,1,04,01,40,083,42,03,55,150,44,06,32,240,40,09,60,320,45");
    return output;
}

}  // namespace frondGps

#endif
