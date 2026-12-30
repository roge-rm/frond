#include "sirf_gps.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace {
    // A made-up sky: satellite number, elevation, azimuth and signal in dB-Hz. The first used ones are in the fix.
    struct Satellite { uint8_t id, elevation; uint16_t azimuth; uint8_t signal; };
    constexpr Satellite sky[] = {
        {13, 68, 75, 44}, {6, 52, 210, 42}, {28, 47, 310, 43}, {23, 41, 130, 40}, {20, 33, 45, 39}, {10, 27, 260, 37},
        {25, 22, 170, 35}, {27, 16, 340, 33}, {22, 11, 95, 0}, {7, 9, 225, 0}, {21, 6, 290, 0}, {24, 4, 20, 0},
    };
    constexpr unsigned used = 8;
    constexpr unsigned satellites = sizeof sky / sizeof *sky;

    // The registry of a real unit has GSW3.2.2.
    constexpr char version[] = "GSW3.2.2";
    constexpr size_t versionBytes = 80;

    // GPS time from UTC: the epoch, 6 January 1980, and the leap seconds the unit's log shows.
    constexpr int64_t gpsEpoch = 315964800, leapSeconds = 14, weekSeconds = 7 * 86400;

    // The WGS 84 ellipsoid.
    constexpr double radian = 3.14159265358979323846 / 180, equator = 6378137, e2 = 6.69437999014e-3;

    // The bits of a reset command.
    constexpr uint8_t dropOrbits = 2, dropAll = 4, factoryReset = 8;

    std::string text(const char* format, ...) __attribute__((format(printf, 1, 2)));
    std::string text(const char* format, ...) {
        char line[160];
        va_list list;
        va_start(list, format);
        std::vsnprintf(line, sizeof line, format, list);
        va_end(list);
        return line;
    }

    void add16(std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(uint8_t(v >> 8));
        out.push_back(uint8_t(v));
    }
    void add32(std::vector<uint8_t>& out, uint32_t v) {
        add16(out, v >> 16);
        add16(out, v);
    }

    bool knownBaud(uint32_t baud) {
        return baud == 4800 || baud == 9600 || baud == 19200 || baud == 38400 || baud == 57600 || baud == 115200;
    }
}

std::string SirfGps::manualPosition() const {
    if (from != Source::manual || !position) return {};
    const auto degrees = [](int32_t value) {
        const auto v = std::llabs(int64_t(value));
        return text("%s%lld.%07lld", value < 0 ? "-" : "", static_cast<long long>(v / 10000000), static_cast<long long>(v % 10000000));
    };
    return degrees(position->latitude) + "," + degrees(position->longitude);
}

bool SirfGps::setPosition(const std::string& text, uint64_t now) {
    const auto to = frondGps::ParsePosition(text);
    if (!to) return false;
    const bool wasHost = from == Source::host;
    from = Source::manual;
    moveTo(to, now);
    if (wasHost) track(now);
    return true;
}

void SirfGps::useHost(uint64_t now) {
    if (from == Source::host) return;
    from = Source::host;
    moveTo({}, now);
}

bool SirfGps::setHostFix(const std::string& text, uint64_t now) {
    if (from != Source::host) return false;
    if (text.empty()) {
        moveTo({}, now);
        return true;
    }
    const auto to = frondGps::ParsePosition(text);
    if (!to) return false;
    moveTo(to, now);
    return true;
}

void SirfGps::disable(uint64_t now) {
    from = Source::off;
    moveTo({}, now);
}

// A receiver that already sees the sky follows the new position, one that starts to see it searches first.
void SirfGps::moveTo(std::optional<frondGps::Coordinates> to, uint64_t now) {
    if (position && !to) lose(now);
    const bool found = to && !position;
    position = to;
    if (!to || found) track(now);
    else measure(now);
    if (found && running) seek(now);
}

void SirfGps::track(uint64_t now) {
    movedFrom = position.value_or(frondGps::Coordinates{});
    movedAt = now;
    holdNs = 0;
    moveSpeed = moveCourse = 0;
}

void SirfGps::measure(uint64_t now) {
    const uint64_t took = now - movedAt;
    if (took < shortestMoveNs || (position->latitude == movedFrom.latitude && position->longitude == movedFrom.longitude)) return;
    // Flat over the distance of a move, with the ellipsoid's radii at the latitude between its ends.
    int64_t east = int64_t(position->longitude) - movedFrom.longitude;
    if (east > 1800000000) east -= 3600000000;
    if (east < -1800000000) east += 3600000000;
    const double middle = (double(position->latitude) + movedFrom.latitude) / 2e7 * radian;
    const double w = 1 - e2 * std::sin(middle) * std::sin(middle);
    const double x = east / 1e7 * radian * equator / std::sqrt(w) * std::cos(middle);
    const double y = (int64_t(position->latitude) - movedFrom.latitude) / 1e7 * radian * equator * (1 - e2) / (w * std::sqrt(w));
    const double fast = std::hypot(x, y) * 100 * second / took;
    if (fast > topSpeed) {
        track(now);
        return;
    }
    const bool parked = took > parkedNs;
    movedFrom = *position;
    movedAt = now;
    // One missed move doesn't stop it.
    holdNs = parked ? 0 : std::min(took * 5 / 2, parkedNs);
    moveSpeed = parked ? 0 : uint32_t(std::lround(fast));
    if (!parked) moveCourse = uint32_t(std::lround(std::atan2(x, y) / radian * 100) + 36000) % 36000;
}

void SirfGps::seek(uint64_t now) {
    const auto kind = startKind(now);
    fixAt = std::max(now, readyAt) + (kind == Start::hot ? hotStartNs : kind == Start::warm ? warmStartNs : coldStartNs);
}

// The satellites are gone, or the power: what a fix has brought so far stays good for a while.
void SirfGps::lose(uint64_t now) {
    if (fixed(now)) {
        almanac = true;
        orbitsUntil = now + orbitsFreshNs;
    }
    fixAt = UINT64_MAX;
}

void SirfGps::restart(uint64_t now) {
    output.clear();
    input.clear();
    next = 0;
    reports = 0;
    time = 0;
    readyAt = now + bootNs;
    reportAt = readyAt + firstReportNs;
    fixAt = UINT64_MAX;
    track(now);
    if (position) seek(now);
}

void SirfGps::clear(uint8_t bits) {
    if (bits & (dropOrbits | dropAll | factoryReset)) orbitsUntil = 0;
    if (bits & (dropAll | factoryReset)) almanac = false;
    if (bits & factoryReset) {
        binary = false;
        baud = factoryBaud;
        rates = factoryRates;
    }
}

void SirfGps::pins(bool powered, bool resetHigh, uint64_t now) {
    const bool on = powered && resetHigh;
    if (on == running) return;
    if (!on) lose(now);
    running = on;
    if (on) restart(now);
}

void SirfGps::forward(uint64_t seconds) {
    const uint64_t ns = std::min<uint64_t>(seconds, UINT64_MAX / second) * second;
    orbitsUntil -= std::min(orbitsUntil, ns);
    time = 0;
}

void SirfGps::put(const std::vector<uint8_t>& bytes, uint64_t now) {
    if (next == output.size()) {
        output.clear();
        next = 0;
        hostOutput = false;
        byteAt = now + 10 * second / baud;
    }
    hostOutput |= from == Source::host;
    if (output.size() + bytes.size() <= maxOutput) output.insert(output.end(), bytes.begin(), bytes.end());
}

void SirfGps::frame(const std::vector<uint8_t>& payload, uint64_t now) {
    std::vector<uint8_t> out{0xa0, 0xa2};
    add16(out, uint32_t(payload.size()));
    uint32_t sum = 0;
    for (const uint8_t byte : payload) sum += byte;
    out.insert(out.end(), payload.begin(), payload.end());
    add16(out, sum & 0x7fff);
    out.push_back(0xb0);
    out.push_back(0xb3);
    put(out, now);
}

// Field for field as the unit's log has them. With a fix, as SiRF's NMEA manual does, at height 0.
std::string SirfGps::sentence(Sentence which, bool fix, uint64_t now) const {
    const int64_t day = ((time % 86400) + 86400) % 86400;
    const std::string stamp = text("%02d%02d%02d.000", int(day / 3600), int(day / 60 % 60), int(day % 60));
    std::string place = ",,,", out;
    if (fix) place = frondGps::Coordinate(position->latitude, 2, 'N', 'S') + "," + frondGps::Coordinate(position->longitude, 3, 'E', 'W');
    // In hundredths of a knot and tenths of a km/h.
    const uint32_t cms = speed(now), knots = (cms * 90000 + 23150) / 46300, kmh = (cms * 36 + 50) / 100;
    const std::string going = text("%u.%02u", knots / 100, knots % 100), heading = text("%u.%02u", course() / 100, course() % 100);
    switch (which) {
        case gga:
            frondGps::AddSentence(out, "GPGGA," + stamp + "," + place + (fix ? text(",1,%02u,1.1,0.0", used) : ",0,00,,") + ",M,0.0,M,,0000");
            break;
        case gll:
            frondGps::AddSentence(out, "GPGLL," + place + "," + stamp + (fix ? ",A,A" : ",V,N"));
            break;
        case gsa: {
            std::string line = fix ? "GPGSA,A,3" : "GPGSA,A,1";
            for (unsigned n = 0; n < 12; ++n) line += fix && n < used ? text(",%02u", sky[n].id) : ",";
            frondGps::AddSentence(out, line + (fix ? ",2.1,1.1,1.8" : ",,,"));
            break;
        }
        case gsv:
            for (unsigned part = 0; part < satellites / 4; ++part) {
                std::string line = text("GPGSV,%u,%u,%02u", satellites / 4, part + 1, satellites);
                for (unsigned n = part * 4; n < part * 4 + 4; ++n) {
                    const auto& s = sky[n];
                    line += text(",%02u,%02u,%03u,", s.id, fix ? s.elevation : 0, fix ? s.azimuth : 0);
                    if (fix && s.signal) line += text("%02u", s.signal);
                }
                frondGps::AddSentence(out, line);
            }
            break;
        case rmc: {
            const time_t at = time;
            std::tm date{};
            gmtime_r(&at, &date);
            frondGps::AddSentence(out, "GPRMC," + stamp + (fix ? ",A," : ",V,") + place + (fix ? "," + going + "," + heading + "," : ",,,") +
                                           text("%02d%02d%02d", date.tm_mday, date.tm_mon + 1, date.tm_year % 100) + (fix ? ",,,A" : ",,,N"));
            break;
        }
        case vtg:
            frondGps::AddSentence(out, fix ? "GPVTG," + heading + ",T,,M," + going + text(",N,%u.%u,K,A", kmh / 10, kmh % 10) : "GPVTG,,T,,M,,N,,K,N");
            break;
        case sentences: break;
    }
    return out;
}

void SirfGps::report(uint64_t now) {
    const bool fix = fixed(now);
    if (fix) {
        almanac = true;
        orbitsUntil = now + orbitsFreshNs;
    }
    ++reports;
    const int64_t gps = std::max<int64_t>(0, time - gpsEpoch + leapSeconds);
    const unsigned week = unsigned(gps / weekSeconds), inWeek = unsigned(gps % weekSeconds);
    if (!binary) {
        for (unsigned n = 0; n < sentences; ++n)
            if (rates[n] && reports % rates[n] == 0) put(sentence(Sentence(n), fix, now), now);
        if (reports % 6 == 1) {
            // The satellites whose orbits it still wants, a bit each.
            uint32_t wanted = UINT32_MAX;
            for (unsigned n = 0; fix && n < used; ++n) wanted &= ~(1u << (sky[n].id - 1));
            std::string out;
            frondGps::AddSentence(out, text("PSRF151,3,%u,%u,0x%08X", week, inWeek / 10, wanted));
            put(out, now);
        }
        return;
    }
    // Measured navigation data, on the WGS 84 ellipsoid, then the tracker's channels.
    std::vector<uint8_t> out{2};
    int32_t at[3]{}, moving[3]{};
    if (fix) {
        const double lat = position->latitude / 1e7 * radian, lon = position->longitude / 1e7 * radian;
        const double n = equator / std::sqrt(1 - e2 * std::sin(lat) * std::sin(lat));
        at[0] = int32_t(std::lround(n * std::cos(lat) * std::cos(lon)));
        at[1] = int32_t(std::lround(n * std::cos(lat) * std::sin(lon)));
        at[2] = int32_t(std::lround(n * (1 - e2) * std::sin(lat)));
        // In eighths of a metre a second.
        const double v = speed(now) * 0.08, heading = course() / 100.0 * radian, east = v * std::sin(heading), north = v * std::cos(heading);
        moving[0] = int32_t(std::lround(-std::sin(lon) * east - std::sin(lat) * std::cos(lon) * north));
        moving[1] = int32_t(std::lround(std::cos(lon) * east - std::sin(lat) * std::sin(lon) * north));
        moving[2] = int32_t(std::lround(std::cos(lat) * north));
    }
    for (const int32_t metres : at) add32(out, uint32_t(metres));
    for (const int32_t eighths : moving) add16(out, uint32_t(eighths));
    out.push_back(fix ? 4 : 0);
    out.push_back(fix ? 6 : 0);
    out.push_back(0);
    add16(out, week % 1024);
    add32(out, inWeek * 100);
    out.push_back(fix ? used : 0);
    for (unsigned n = 0; n < 12; ++n) out.push_back(fix && n < used ? sky[n].id : 0);
    frame(out, now);
    out = {4};
    add16(out, week % 1024);
    add32(out, inWeek * 100);
    out.push_back(satellites);
    for (const auto& s : sky) {
        out.push_back(s.id);
        out.push_back(fix ? uint8_t(s.azimuth * 2 / 3) : 0);
        out.push_back(fix ? uint8_t(s.elevation * 2) : 0);
        add16(out, fix && s.signal ? 0xbf : 0);
        out.insert(out.end(), 10, fix ? s.signal : 0);
    }
    frame(out, now);
}

void SirfGps::tick(uint64_t now, const std::function<int64_t()>& utc, const std::function<void(uint8_t, uint32_t)>& send) {
    if (!running) return;
    while (next < output.size() && byteAt <= now) {
        byteAt += 10 * second / baud;
        send(output[next++], baud);
    }
    if (reportAt > now) return;
    if (!time) time = utc();
    report(reportAt);
    ++time;
    reportAt += second;
    // After a long gap it goes on from now.
    if (reportAt <= now) {
        reportAt = now + second;
        time = 0;
    }
}

void SirfGps::receive(uint8_t byte, uint32_t rate, uint64_t now) {
    // Bytes that come while it starts wait in its UART: InitApp.exe's first command comes 60 ms after the reset. A UART
    // takes a rate within a few percent.
    if (!running || rate < baud - baud / 25 || rate > baud + baud / 25) {
        input.clear();
        return;
    }
    if (binary) {
        input.push_back(byte);
        while (takeFrame(now)) {}
        return;
    }
    if (byte == '$') input.clear();
    if (input.empty() && byte != '$') return;
    if (byte == '\r' || byte == '\n' || input.size() >= 120) {
        const std::string line(input.begin(), input.end());
        input.clear();
        nmeaCommand(line, now);
        return;
    }
    input.push_back(byte);
}

// $PSRFnnn with a right checksum: 100 the port, 101 and 104 a restart, 103 one sentence's rate. Others are ignored.
void SirfGps::nmeaCommand(const std::string& line, uint64_t now) {
    const size_t star = line.rfind('*');
    if (line.rfind("$PSRF", 0) || star == std::string::npos) return;
    uint8_t sum = 0;
    for (size_t n = 1; n < star; ++n) sum ^= uint8_t(line[n]);
    if (std::strtoul(line.c_str() + star + 1, nullptr, 16) != sum) return;
    std::vector<unsigned long> fields;
    for (size_t at = 5; at < star; ++at) {
        fields.push_back(std::strtoul(line.c_str() + at, nullptr, 10));
        at = std::min(line.find(',', at), star);
    }
    if (fields.empty()) return;
    switch (fields[0]) {
        case 100:
            if (fields.size() < 3 || fields[1] > 1 || !knownBaud(uint32_t(fields[2]))) return;
            binary = fields[1] == 0;
            baud = uint32_t(fields[2]);
            output.clear();
            next = 0;
            break;
        case 101: case 104:
            if (fields.size() < 9) return;
            clear(uint8_t(fields[8]));
            restart(now);
            break;
        case 103:
            if (fields.size() < 4 || fields[1] >= sentences) return;
            if (fields[2] == 0) rates[fields[1]] = uint8_t(std::min(fields[3], 255ul));
            else if (time) put(sentence(Sentence(fields[1]), fixed(now), now), now);
            break;
        default: break;
    }
}

// Takes one whole frame off the front of the input: a0 a2, length, payload, 15-bit sum, b0 b3.
bool SirfGps::takeFrame(uint64_t now) {
    size_t start = 0;
    while (start < input.size() && (input[start] != 0xa0 || (start + 1 < input.size() && input[start + 1] != 0xa2))) ++start;
    input.erase(input.begin(), input.begin() + start);
    if (input.size() < 4) return false;
    const size_t bytes = (input[2] & 0x7f) << 8 | input[3];
    if (bytes > 1024) {
        input.erase(input.begin(), input.begin() + 2);
        return true;
    }
    if (input.size() < bytes + 8) return false;
    const std::vector<uint8_t> payload(input.begin() + 4, input.begin() + 4 + bytes);
    uint32_t sum = 0;
    for (const uint8_t byte : payload) sum += byte;
    const uint8_t* tail = input.data() + 4 + bytes;
    const bool good = bytes && (sum & 0x7fff) == unsigned((tail[0] & 0x7f) << 8 | tail[1]) && tail[2] == 0xb0 && tail[3] == 0xb3;
    input.erase(input.begin(), good ? input.begin() + bytes + 8 : input.begin() + 2);
    if (good) binaryCommand(payload.data(), payload.size(), now);
    return binary;
}

void SirfGps::binaryCommand(const uint8_t* payload, size_t bytes, uint64_t now) {
    switch (payload[0]) {
        case 0x80:  // initialise data source
            if (bytes != 25) break;
            clear(payload[24]);
            restart(now);
            return;
        case 0x81: {  // switch to NMEA: a mode, then rate and checksum for each sentence, the port's rate last
            if (bytes != 24 || !knownBaud(payload[22] << 8 | payload[23])) break;
            for (unsigned n = 0; n < sentences; ++n) rates[n] = payload[2 + n * 2];
            baud = payload[22] << 8 | payload[23];
            binary = false;
            output.clear();
            input.clear();
            next = 0;
            return;
        }
        case 0x84: {  // poll the version
            std::vector<uint8_t> out(1 + versionBytes);
            out[0] = 6;
            std::copy(std::begin(version), std::end(version), out.begin() + 1);
            frame(out, now);
            return;
        }
        default: break;
    }
    frame({0x0c, payload[0]}, now);
}

bool SirfGps::stateValid() const {
    const auto within = [](int32_t value, int32_t limit) { return value >= -limit && value <= limit; };
    return from <= Source::host && knownBaud(baud) && output.size() <= maxOutput && input.size() <= maxInput &&
           (!position || (from != Source::off && within(position->latitude, 900000000) && within(position->longitude, 1800000000))) &&
           (from != Source::manual || position) && within(movedFrom.latitude, 900000000) && within(movedFrom.longitude, 1800000000) &&
           holdNs <= parkedNs && moveSpeed <= topSpeed && moveCourse < 36000;
}

void SirfGps::loaded(uint64_t now) {
    hostOutput = false;
    if (from == Source::host) {
        // Older saves can contain a partial sentence from the previous host.
        output.clear();
        next = 0;
        moveTo({}, now);
    }
}
