#include "SpringboardGps.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <locale>
#include <sstream>

namespace {
// 4800 baud, eight data bits, one start and one stop bit.
constexpr uint64_t bytesPerSecond = 480;
constexpr uint64_t nsPerSecond = 1000000000;

void AddSentence(std::string& output, const std::string& body) {
    uint8_t checksum = 0;
    for (const char byte : body) checksum ^= byte;
    char suffix[6];
    std::snprintf(suffix, sizeof suffix, "*%02X\r\n", unsigned(checksum));
    output += "$" + body + suffix;
}

std::string Coordinate(int32_t value, int width, char positive, char negative) {
    const auto total = (int64_t(std::abs(value)) * 600000 + 5000000) / 10000000;
    char text[24];
    std::snprintf(text, sizeof text, "%0*lld%02lld.%04lld,%c", width,
                  static_cast<long long>(total / 600000),
                  static_cast<long long>(total / 10000 % 60),
                  static_cast<long long>(total % 10000),
                  value < 0 ? negative : positive);
    return text;
}
}

std::optional<SpringboardGps::Coordinates> SpringboardGps::ParsePosition(const std::string& position) {
    std::istringstream input(position);
    input.imbue(std::locale::classic());
    double lat, lon;
    char comma;
    if (!(input >> std::noskipws >> lat >> comma >> lon) || comma != ',' || !input.eof() ||
        !std::isfinite(lat) || !std::isfinite(lon) || std::abs(lat) > 90 || std::abs(lon) > 180)
        return {};
    return Coordinates{int32_t(std::lround(lat * 10000000)), int32_t(std::lround(lon * 10000000))};
}

bool SpringboardGps::SetPosition(const std::string& position) {
    const auto parsed = ParsePosition(position);
    if (!parsed) return false;
    manualPosition = *parsed;
    useHost = false;
    hostPosition.reset();
    return true;
}

void SpringboardGps::UseHost() {
    useHost = true;
    hostPosition.reset();
}

bool SpringboardGps::SetHostFix(const std::string& position) {
    if (!useHost) return false;
    if (position.empty()) {
        hostPosition.reset();
        return true;
    }
    const auto parsed = ParsePosition(position);
    if (!parsed) return false;
    hostPosition = parsed;
    return true;
}

std::string SpringboardGps::ManualPosition() const {
    const auto decimal = [](int32_t coordinate) {
        const auto magnitude = std::abs(coordinate);
        char text[18];
        std::snprintf(text, sizeof text, "%s%d.%07d", coordinate < 0 ? "-" : "",
                      magnitude / 10000000, magnitude % 10000000);
        return std::string(text);
    };
    return decimal(manualPosition.latitude) + "," + decimal(manualPosition.longitude);
}

std::string SpringboardGps::Sentences(uint64_t second) const {
    char stamp[10];
    const auto daySeconds = unsigned((second + 43200) % 86400);
    std::snprintf(stamp, sizeof stamp, "%02u%02u%02u.00", daySeconds / 3600,
                  daySeconds / 60 % 60, daySeconds % 60);
    std::string output;
    if (useHost && !hostPosition) {
        AddSentence(output, "GPGGA," + std::string(stamp) + ",,,,,0,00,99.9,,,,,,");
        AddSentence(output, "GPRMC," + std::string(stamp) + ",V,,,,,,,010124,,");
        AddSentence(output, "GPGLL,,,,," + std::string(stamp) + ",V");
        AddSentence(output, "GPGSA,A,1,,,,,,,,,,,,,99.9,99.9,99.9");
        AddSentence(output, "GPGSV,1,1,00");
        return output;
    }
    const auto position = useHost ? *hostPosition : manualPosition;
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

void SpringboardGps::Reset() {
    data.clear();
    command.clear();
    replyPending = false;
    nextByte = ready = 0;
    lastSecond = UINT64_MAX;
    paceStart = 0;
    restorePending = drainingRestore = false;
    divisor = 0;
    ier = lcr = mcr = scratch = fcr = efr = 0;
    txInterrupt = true;
}

void SpringboardGps::Service(uint64_t now) {
    if (!(ier & 1)) return;
    const auto second = now / nsPerSecond;
    if (restorePending) {
        // Bytes saved mid-stream keep arriving at 4800 baud from the first service after a load.
        restorePending = false;
        drainingRestore = true;
        paceStart = now;
        lastSecond = second;
    }
    if (second != lastSecond && nextByte == ready && (!drainingRestore || ready == data.size())) {
        data = replyPending ? "$$\r\n" : "";
        replyPending = false;
        data += Sentences(second);
        ready = nextByte = 0;
        lastSecond = second;
        paceStart = second * nsPerSecond;
        drainingRestore = false;
    }
    if (second == lastSecond || drainingRestore)
        ready = std::max(ready, std::min(data.size(), size_t((now - paceStart) * bytesPerSecond / nsPerSecond)));
}

uint8_t SpringboardGps::Interrupt() const {
    if ((ier & 1) && DataReady()) return 4;
    if ((ier & 2) && txInterrupt) return 2;
    return 1;
}

uint8_t SpringboardGps::Read(unsigned reg) {
    switch (reg) {
        case 0: return lcr & 0x80 ? divisor : DataReady() ? uint8_t(data[nextByte++]) : 0;
        case 1: return lcr & 0x80 ? divisor >> 8 : ier;
        case 2: {
            if (lcr == 0xbf) return efr;
            const auto reason = Interrupt();
            if (reason == 2) txInterrupt = false;
            return reason | (fcr & 1 ? 0xc0 : 0);
        }
        case 3: return lcr;
        case 4: return mcr;
        case 5: return 0x60 | (DataReady() ? 1 : 0);
        case 6: return 0xb0;
        case 7: return scratch;
    }
    return 0xff;
}

void SpringboardGps::ReceiveCommand(uint8_t byte) {
    // The stock SDK sends a binary message with a "$$" prefix, length and XOR.
    if (command.size() < 2 && byte != '$') {
        command.clear();
        return;
    }
    command += char(byte);
    if (command.size() < 4) return;
    const unsigned length = (uint8_t(command[2]) << 8) | uint8_t(command[3]);
    if (length < 6 || length > 32) {
        command.clear();
        return;
    }
    if (command.size() < length) return;
    uint8_t checksum = 0;
    for (char value : command) checksum ^= value;
    // The stock SDK accepts a reply line starting with "$$".
    if (checksum == 0) replyPending = true;
    command.clear();
}

void SpringboardGps::Write(unsigned reg, uint8_t value) {
    switch (reg) {
        case 0:
            if (lcr & 0x80) divisor = (divisor & 0xff00) | value;
            else {
                ReceiveCommand(value);
                txInterrupt = true;
            }
            break;
        case 1:
            if (lcr & 0x80) divisor = (divisor & 0xff) | (uint16_t(value) << 8);
            else {
                if ((value & ~ier) & 2) txInterrupt = true;
                ier = value & 0x1f;
            }
            break;
        case 2:
            if (lcr == 0xbf) efr = value;
            else {
                fcr = value;
                if (value & 2) nextByte = ready;
            }
            break;
        case 3: lcr = value; break;
        case 4: mcr = value; break;
        case 7: scratch = value; break;
    }
}
