#ifndef FROND_SIRF_GPS_H
#define FROND_SIRF_GPS_H

// A SiRFstarIII GPS receiver on a UART: NMEA at 9600 as it comes from the factory, SiRF binary once the host asks for
// it, and a fix from a position the frontend sets. Everything runs on guest time. The board gives it its power and reset
// pins, the UART's bit rate and the UTC time; it gives back bytes at its own bit rate. Runs on the machine's thread.

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "../../common/GpsPosition.h"

class SirfGps {
   public:
    // ASSUMPTION "SiRF fix times": rounded data sheet figures for a clear sky, until a log of a real unit outdoors
    // replaces them. Hot is with satellite orbits still fresh, warm with only the almanac, time and position kept, cold
    // with nothing kept.
    static constexpr uint64_t second = 1000000000;
    static constexpr uint64_t hotStartNs = 2 * second, warmStartNs = 35 * second, coldStartNs = 42 * second;
    // How long satellite orbits stay good after the last fix.
    static constexpr uint64_t orbitsFreshNs = 2 * 3600 * second;
    // From reset to the search for satellites, and from there to the first report. The real unit's log starts 2.4 s
    // after the port is opened.
    static constexpr uint64_t bootNs = 900000000, firstReportNs = 450000000;

    // Speed and course come from one move to the next. Moves closer together than this count as one.
    static constexpr uint64_t shortestMoveNs = second / 5;
    // A position that held longer than this was parked, so the next move only starts a new track.
    static constexpr uint64_t parkedNs = 5 * second;
    // The chip's top speed, in cm/s. Anything faster is a jump to another place, without speed.
    static constexpr uint32_t topSpeed = 51500;

    enum class Source : uint8_t { off, manual, host };
    enum class Start : uint8_t { hot, warm, cold };
    enum Sentence : unsigned { gga, gll, gsa, gsv, rmc, vtg, sentences };

    // The position to receive, "latitude,longitude" in degrees. Host fixes count only after useHost, and "" is none.
    // False, with nothing changed, for one that isn't a position.
    bool setPosition(const std::string& text, uint64_t now);
    void useHost(uint64_t now);
    bool setHostFix(const std::string& text, uint64_t now);
    void disable(uint64_t now);
    Source source() const { return from; }
    std::string manualPosition() const;

    // Main power, and the reset line's level. The backup supply stays on, so settings and orbits outlast both.
    void pins(bool powered, bool resetHigh, uint64_t now);
    // A byte from the host, sent at baud. At another rate than the chip's it's noise.
    void receive(uint8_t byte, uint32_t baud, uint64_t now);
    // When tick has work next, UINT64_MAX for never.
    uint64_t wake() const { return running ? std::min(reportAt, next < output.size() ? byteAt : UINT64_MAX) : UINT64_MAX; }
    // Reports that are due and the bytes that leave by now. utc gives the time in seconds from 1970.
    void tick(uint64_t now, const std::function<int64_t()>& utc, const std::function<void(uint8_t, uint32_t)>& send);
    // Real time that went by with the machine closed.
    void forward(uint64_t seconds);

    bool on() const { return running; }
    bool binaryMode() const { return binary; }
    uint32_t bitRate() const { return baud; }
    bool fixed(uint64_t now) const { return running && position && now >= fixAt; }
    Start startKind(uint64_t now) const { return now < orbitsUntil ? Start::hot : almanac ? Start::warm : Start::cold; }

    // Over the ground now: cm/s, and hundredths of a degree clockwise from north. The course stays as it was at a stop.
    uint32_t speed(uint64_t now) const { return now - movedAt <= holdNs ? moveSpeed : 0; }
    uint32_t course() const { return moveCourse; }

    // motion is false for a state from before it kept speed and course.
    template <class A> void state(A& a, bool motion = true) {
        if constexpr (!A::loading) {
            // Host fixes and pending reports belong to this run. Keep the live UART intact.
            if (from == Source::host || hostOutput) {
                auto saved = *this;
                if (from == Source::host) {
                    saved.position.reset();
                    saved.track(0);
                }
                saved.output.clear();
                saved.next = 0;
                saved.archive(a, motion);
                return;
            }
        }
        archive(a, motion);
    }
   private:
    template <class A> void archive(A& a, bool motion) {
        uint8_t kind = uint8_t(from), given = position.has_value();
        auto at = position.value_or(frondGps::Coordinates{});
        a.Do8(kind).Do8(given).Do32(reinterpret_cast<uint32_t&>(at.latitude)).Do32(reinterpret_cast<uint32_t&>(at.longitude));
        from = Source(kind);
        position = given ? std::optional(at) : std::nullopt;
        a.DoBool(running).DoBool(binary).Do32(baud).DoBuffer(rates.data(), rates.size()).DoBool(almanac);
        a.Do64(orbitsUntil).Do64(fixAt).Do64(readyAt).Do64(reportAt).Do64(byteAt).Do32(reports);
        uint64_t seconds = uint64_t(time);
        a.Do64(seconds);
        time = int64_t(seconds);
        if (next) output.erase(output.begin(), output.begin() + next);
        next = 0;
        a.DoVector(output, maxOutput).DoVector(input, maxInput);
        if (motion) {
            a.Do32(reinterpret_cast<uint32_t&>(movedFrom.latitude)).Do32(reinterpret_cast<uint32_t&>(movedFrom.longitude));
            a.Do64(movedAt).Do64(holdNs).Do32(moveSpeed).Do32(moveCourse);
        } else track(0);
    }
   public:
    bool stateValid() const;
    // After a load: a host's fix isn't kept, so the receiver waits for a new one.
    void loaded(uint64_t now);

   private:
    static constexpr size_t maxOutput = 4096, maxInput = 1100;
    static constexpr uint32_t factoryBaud = 9600;
    // Seconds between each sentence, as the unit's log has them.
    static constexpr std::array<uint8_t, sentences> factoryRates{1, 1, 1, 5, 1, 1};

    void restart(uint64_t now);
    void clear(uint8_t bits);
    void seek(uint64_t now);
    void lose(uint64_t now);
    void moveTo(std::optional<frondGps::Coordinates> to, uint64_t now);
    void put(const std::vector<uint8_t>& bytes, uint64_t now);
    void put(const std::string& text, uint64_t now) { put(std::vector<uint8_t>(text.begin(), text.end()), now); }
    void frame(const std::vector<uint8_t>& payload, uint64_t now);
    // A new track from the position as it is.
    void track(uint64_t now);
    void measure(uint64_t now);
    std::string sentence(Sentence which, bool fix, uint64_t now) const;
    void report(uint64_t now);
    void nmeaCommand(const std::string& line, uint64_t now);
    void binaryCommand(const uint8_t* payload, size_t bytes, uint64_t now);
    bool takeFrame(uint64_t now);

    Source from = Source::off;
    std::optional<frondGps::Coordinates> position;
    // Where and when the last measured move ended, how long its speed holds, and that speed and course.
    frondGps::Coordinates movedFrom{};
    uint64_t movedAt = 0, holdNs = 0;
    uint32_t moveSpeed = 0, moveCourse = 0;
    bool running = false, binary = false;
    uint32_t baud = factoryBaud;
    std::array<uint8_t, sentences> rates = factoryRates;
    // Kept on the backup supply: the almanac and position, and how long the satellite orbits are good.
    bool almanac = false;
    uint64_t orbitsUntil = 0;
    uint64_t fixAt = UINT64_MAX, readyAt = 0, reportAt = UINT64_MAX, byteAt = 0;
    uint32_t reports = 0;
    // The time in the next report, 0 when it has to be asked for.
    int64_t time = 0;
    std::vector<uint8_t> output, input;
    size_t next = 0;
    bool hostOutput = false;
};

#endif
