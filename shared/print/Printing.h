#pragma once

#include <array>
#include <cstdint>
#include "PrintWprt.h"

namespace frondPrint {

enum class Source { Usb, Infrared, ViaPc, Serial };
inline constexpr std::array commands{"printer", "irprinter", "wprt-printer", "serialprinter"};
inline constexpr const char* command(Source source) { return commands[size_t(source)]; }

// Serial and Printer via PC can have jobs waiting after the cable changes.
struct Printers {
    bool usb, infrared, viaPc, serial;
    bool available(Source source) const {
        switch (source) {
            case Source::Usb: return usb;
            case Source::Infrared: return infrared;
            case Source::ViaPc: return viaPc;
            case Source::Serial: return serial;
        }
        return false;
    }
    bool poll(Source source, bool usbSelected, bool infraredSelected) const {
        if (!available(source)) return false;
        if (source == Source::Usb) return usbSelected;
        if (source == Source::Infrared) return infraredSelected;
        return true;
    }
};

inline constexpr int64_t pauseMs = 3000;
inline bool ready(bool attached, int64_t bytes, int64_t idleMs) {
    return attached && bytes > 0 && idleMs >= pauseMs;
}

inline frond::PrintText preview(Source source, const uint8_t* bytes, size_t size) {
    return source == Source::ViaPc ? frond::renderWprtText(bytes, size) : frond::renderPrintText(bytes, size);
}

enum class Outcome { Received, Raw, Pdf, Printed, Discarded };
struct Event {
    int64_t version = 0, bytes = 0;
    Outcome outcome = Outcome::Received;
};

// One ledger per printer per run. The spool owner serialises calls with file changes.
// Appends extend the held job. An older print completion must leave new bytes alone.
struct Ledger {
    static constexpr size_t capacity = 32;
    int64_t version = 0, bytes = 0;
    std::array<Event, capacity> history{};
    size_t count = 0;

    void received(int64_t total) {
        ++version;
        bytes = total;
        record(Outcome::Received);
    }
    bool canFinish(int64_t snapshot) const { return bytes > 0 && snapshot == version; }
    bool finish(int64_t snapshot, Outcome outcome) {
        if (!canFinish(snapshot) || outcome == Outcome::Received) return false;
        record(outcome);
        bytes = 0;
        return true;
    }
private:
    void record(Outcome outcome) {
        if (count == capacity) {
            for (size_t i = 1; i < count; ++i) history[i - 1] = history[i];
            --count;
        }
        history[count++] = {version, bytes, outcome};
    }
};

}
