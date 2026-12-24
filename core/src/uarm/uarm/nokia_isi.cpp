#include "nokia_isi.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "../../common/radio/VirtualSim.h"

namespace {
// Resources.
constexpr uint8_t interfaceCheck = 0x00, securityCode = 0x08, simCard = 0x09, network = 0x0a, audioControl = 0x0b,
                  phoneKeys = 0x0c, phoneState = 0x15, phoneEnergy = 0x17, phoneClock = 0x19, phoneInformation = 0x1b,
                  soundAccessory = 0x1c, tones = 0x1f, permanentMemory = 0x23, lights = 0x3a, simLock = 0x53;
constexpr uint8_t checkObject = 0x1f, checkRequest = 1, checkReply = 2, checksumGood = 0xa7;
constexpr uint8_t stateNormal = 1, stateOff = 0x0a, stateStarted = 3, stateReached = 4;
// The objects that ask to hear of a change of phone state, always the same two.
constexpr uint8_t networkListener = 0x52, phoneStateListeners[] = {0x4a, networkListener};
// Where the phone is registered, in the first block of a network answer.
constexpr uint8_t networkOk = 0, homeNetwork = 0, notAllowed = 6, chosenByPhone = 2;
constexpr uint8_t registrationBlock = 0, signalBlock = 4, cellBlock = 9, operatorBlock = 0x0a;
// Statuses of a SIM request.
constexpr uint8_t simOk = 1, simDisconnected = 6, simNotSupported = 0xfb;
constexpr uint8_t signalPercent = 80;
constexpr uint16_t locationArea = 1;
constexpr uint32_t cell = 1;
constexpr uint8_t codeAccepted = 0x05, noSimCard = 0x16, codeQuery = 4, codeUnused = 0, deviceCode = 6;
// A lithium battery well inside its range, in millivolts.
constexpr uint16_t batteryVoltage = 3900;
constexpr std::string_view serialNumber = "000000000000000";
constexpr size_t recordLimit = 256;

constexpr std::array<uint8_t, 12> monthDays{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
unsigned daysIn(unsigned year, unsigned month) { return monthDays[month] + (month == 1 && !(year % 4)); }

// Year (high byte first), month, day, hour, minute and second. Right for 2000 to 2099.
std::array<uint8_t, 7> date(uint32_t seconds) {
    uint32_t days = seconds / 86400;
    unsigned year = 0, month = 0;
    for (; days >= (year % 4 ? 365u : 366u); ++year) days -= year % 4 ? 365 : 366;
    for (; days >= daysIn(year, month); ++month) days -= daysIn(year, month);
    year += 2000;
    return {uint8_t(year >> 8), uint8_t(year), uint8_t(month + 1), uint8_t(days + 1),
            uint8_t(seconds / 3600 % 24), uint8_t(seconds / 60 % 60), uint8_t(seconds % 60)};
}

// A digit as the SIM keeps it. Past the end it's filler.
uint8_t digit(std::string_view digits, size_t index) { return index < digits.size() ? digits[index] - '0' : 0x0f; }

// The SIM's own form of its subscriber number: a length, then the digits low half first after a marker.
std::vector<uint8_t> subscriberNumber(std::string_view digits) {
    std::vector<uint8_t> bytes{uint8_t(digits.size() / 2 + 1), uint8_t(digit(digits, 0) << 4 | 9)};
    for (size_t i = 1; i < digits.size(); i += 2) bytes.push_back(digit(digits, i + 1) << 4 | digit(digits, i));
    return bytes;
}

// Country and network code, three bytes. A two digit network code leaves a filler in the second.
std::array<uint8_t, 3> operatorNumber(std::string_view code) {
    return {uint8_t(digit(code, 1) << 4 | digit(code, 0)), uint8_t(digit(code, 5) << 4 | digit(code, 2)),
            uint8_t(digit(code, 4) << 4 | digit(code, 3))};
}

// Back to seconds since 2000, or nothing for a date the clock can't hold.
std::optional<uint32_t> seconds(const std::array<uint8_t, 7>& date) {
    const unsigned year = (date[0] << 8 | date[1]) - 2000u, month = date[2] - 1u, day = date[3] - 1u;
    if (year >= 100 || month >= 12 || day >= daysIn(year, month) || date[4] > 23 || date[5] > 59 || date[6] > 59)
        return std::nullopt;
    uint32_t days = year * 365 + (year + 3) / 4 + day;
    for (unsigned m = 0; m < month; ++m) days += daysIn(year, m);
    return ((days * 24 + date[4]) * 60 + date[5]) * 60 + date[6];
}
}  // namespace

struct NokiaIsi::Request {
    const uint8_t* message;
    size_t size;
    uint64_t now;
    uint8_t id() const { return message[messageId]; }
    // A byte after the header, 0 past the end.
    uint8_t data(size_t index) const { return header + index < size ? message[header + index] : 0; }
    size_t dataSize() const { return size - header; }
};

void NokiaIsi::setSender(Send callback, void* context) {
    send = callback;
    sendContext = context;
}

void NokiaIsi::reply(const Request& request, uint8_t id, std::vector<uint8_t> data) {
    const auto* message = request.message;
    const size_t counted = header - toObject + data.size();
    data.insert(data.begin(), {message[media], message[fromDevice], message[toDevice], message[resource],
                               uint8_t(counted), uint8_t(counted >> 8), message[fromObject], message[toObject],
                               message[transaction], id});
    if (send) send(sendContext, std::move(data), request.now);
}

void NokiaIsi::receive(const uint8_t* message, size_t size, uint64_t now) {
    if (size < header) return;
    const Request request{message, size, now};
    switch (message[resource]) {
        // The check made at every start. The reply is taken by its last byte.
        case interfaceCheck:
            if (message[toObject] == checkObject && request.id() == checkRequest)
                reply(request, checkReply, {0, checksumGood});
            break;
        case securityCode: security(request); break;
        case simCard: card(request); break;
        case network: registration(request); break;
        case audioControl: audio(request); break;
        case soundAccessory:
            // The plugged in accessory: none.
            if (request.id() == 0x2d) reply(request, 0x2e, {0xff, 0});
            break;
        case tones: sound(request); break;
        case simLock:
            // Whether the phone only takes some operators' SIMs: no.
            if (request.id() == 0) reply(request, 1, {0, 0});
            break;
        case phoneState: state(request); break;
        case phoneEnergy: energy(request); break;
        case phoneClock: clock(request); break;
        case phoneInformation: information(request); break;
        case permanentMemory: memory(request); break;
        case lights:
            // Fades and patterns of the keyboard and cover lights. Both are taken as done.
            if (request.id() == 3 || request.id() == 5) reply(request, request.id() + 1, {0, 0});
            break;
    }
}

// It goes to the driver that asked for the phone's keys, which has a fixed object.
void NokiaIsi::powerKey(bool down, uint64_t now) {
    constexpr uint8_t keyDriver = 0x69, powerKeyNumber = 0xe0;
    if (!send) return;
    send(sendContext, {0, 0, 0, phoneKeys, 12, 0, keyDriver, 0, 0, 0, 0, 0, 1, 8, powerKeyNumber, 1, uint8_t(down), 0}, now);
}

void NokiaIsi::state(const Request& request) {
    switch (request.id()) {
        case 0x01:
            // Switches the phone off (0x0a) or back on (1). The drivers waiting for it hear when it starts and when it's done.
            powered = request.data(0) != stateOff;
            reply(request, 0x64, {0, 0});
            if (!send) break;
            for (const uint8_t object : phoneStateListeners)
                for (const uint8_t step : {stateStarted, stateReached})
                    send(sendContext, {0, 0, 0, phoneState, 6, 0, object, 0, 0, 0xc0, request.data(0), step}, request.now);
            if (powered) {
                // Back on, the phone starts its SIM and registers again. The idle screen waits for it.
                send(sendContext, {0, 0, 0, simCard, 6, 0, networkListener, 0, 0, 0xed, 0, 0}, request.now);
                auto where = registered();
                where.insert(where.begin(), {0, 0, 0, network, uint8_t(where.size() + 4), 0, networkListener, 0, 0, 0x1e});
                send(sendContext, std::move(where), request.now);
            }
            break;
        case 0x02: {
            const uint8_t now = powered ? stateNormal : stateOff;
            reply(request, 0x65, {now, now});
            break;
        }
        case 0x0b: reply(request, 0x6e, {0, 0}); break;
        case 0x12: reply(request, 0x75, {0, 0}); break;
        // Whether the cover lights are on: no.
        case 0x14: reply(request, 0x77, {0, 1, 2, 0, 0, 0}); break;
    }
}

void NokiaIsi::clock(const Request& request) {
    if (request.id() == 0x0a) {
        std::vector<uint8_t> data(20);
        data[0] = 1;
        if (clockSet) {
            const auto now = date(*clockSet + request.now / clockHz);
            std::copy(now.begin(), now.end(), data.begin() + 6);
            data[16] = 1;
        }
        reply(request, 0x0b, std::move(data));
    } else if (request.id() == 1) {
        std::array<uint8_t, 7> wanted;
        for (size_t i = 0; i < wanted.size(); ++i) wanted[i] = request.data(6 + i);
        const auto time = seconds(wanted);
        if (time) setClock(*time, request.now);
        reply(request, 2, {uint8_t(time ? 1 : 2), 0});
    }
}

// Requests name a record by group and number. Lengths are high byte first.
void NokiaIsi::memory(const Request& request) {
    const uint16_t record = request.data(0) << 8 | request.data(1);
    if (request.id() == 2) {
        const size_t size = std::min<size_t>(request.data(8) << 8 | request.data(9), recordLimit);
        auto& bytes = records[record];
        bytes.clear();
        for (size_t i = 0; i < size; ++i) bytes.push_back(request.data(10 + i));
        reply(request, 3, {0, 0});
    } else if (request.id() == 4) {
        const size_t size = std::min<size_t>(request.data(12) << 8 | request.data(13), recordLimit);
        std::vector<uint8_t> data(14 + size);
        for (size_t i = 1; i < 14; ++i) data[i] = request.data(i);
        // A record never written reads as zero.
        if (const auto found = records.find(record); found != records.end())
            std::copy_n(found->second.begin(), std::min(size, found->second.size()), data.begin() + 14);
        reply(request, 5, std::move(data));
    }
}

void NokiaIsi::security(const Request& request) {
    const uint8_t status = sim ? codeAccepted : noSimCard;
    if (request.id() == 0x11) reply(request, 0x12, {status, status, 0, 0, 0, 0});
    // Whether a code is in use. Neither the phone nor the VirtualSim has one.
    else if (request.id() == 1 && request.data(1) == codeQuery) {
        if (sim || request.data(0) == deviceCode) reply(request, 2, {codeUnused, 0});
        else reply(request, 3, {noSimCard, 0});
    }
}

// Requests name a service first. The answer repeats it, with a status after it.
void NokiaIsi::card(const Request& request) {
    const auto answer = [&](uint8_t status, std::vector<uint8_t> data = {}) {
        data.insert(data.begin(), {request.data(0), status});
        reply(request, request.id() + 1, std::move(data));
    };
    if (!sim) return answer(simDisconnected);
    switch (request.id()) {
        case 0x09: case 0xe0: case 0xc0: case 0x29: answer(simOk); break;
        // The service table: numbers, messages and the SIM's own number, two bits each.
        case 0x13: answer(simOk, {0xcc, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0}); break;
        case 0x1d: answer(simOk, subscriberNumber(frondRadio::VirtualSim::imsi)); break;
        // The phone side takes 16 bytes out of this answer whatever the status is.
        case 0xbe: answer(simNotSupported, std::vector<uint8_t>(16)); break;
        // The phone side reads a count after the status even when it's a failure.
        default: answer(simNotSupported, {0}); break;
    }
}

// Blocks start with their number and length.
void NokiaIsi::registration(const Request& request) {
    if (request.id() == 0x0b) {
        if (sim) reply(request, 0x0c, {networkOk, 1, signalBlock, 4, signalPercent, 0});
        else reply(request, 0x0c, {networkOk, 0});
    } else if (request.id() == 0) {
        auto data = registered();
        data.insert(data.begin(), networkOk);
        reply(request, 1, std::move(data));
    }
}

// How many blocks follow, then where the phone is registered.
std::vector<uint8_t> NokiaIsi::registered() const {
    std::vector<uint8_t> data{1, registrationBlock, 8, sim ? homeNetwork : notAllowed, sim ? chosenByPhone : uint8_t(0), 0, 0, 0, 0};
    if (!sim) return data;
    const auto code = operatorNumber(frondRadio::VirtualSim::operatorCode);
    data[0] = 3;
    data.insert(data.end(), {cellBlock, 20, locationArea >> 8, uint8_t(locationArea), cell >> 24,
                             uint8_t(cell >> 16), uint8_t(cell >> 8), uint8_t(cell), code[0], code[1], code[2],
                             0, 0, 0, 0, 0, 0, 0, 0, 0});
    const auto name = frondRadio::VirtualSim::operatorName;
    const size_t length = (6 + 2 * name.size() + 3) / 4 * 4, start = data.size();
    data.resize(start + length);
    data[start] = operatorBlock;
    data[start + 1] = length;
    data[start + 2] = 1;
    data[start + 5] = name.size();
    for (size_t i = 0; i < name.size(); ++i) data[start + 7 + 2 * i] = name[i];
    return data;
}

void NokiaIsi::audio(const Request& request) {
    // Which accessory a part of the sound goes through: none.
    if (request.id() == 0) reply(request, 1, {1, 0});
    else if (request.id() == 0x11) reply(request, 0x12, {request.data(0), 1, 2, 6, request.data(1), 0, 0, 0});
    // Settings of the call sound. The computer waits for an answer and takes any.
    else if (request.id() == 4 || request.id() == 0x14 || request.id() == 0x19 || request.id() == 0x1c || request.id() == 0x1e)
        reply(request, request.id() + 1, {0, 0});
}

// Beeps, digits and ring tones the phone plays by itself.
void NokiaIsi::sound(const Request& request) {
    constexpr uint8_t play = 1, started = 2, refused = 3, stop = 4, stopped = 5, heldDigit = 0x0c, noKey = 0xff, notATone = 1;
    constexpr size_t programSize = 18, program = 20;
    if (request.id() == stop) {
        player.stop();
        toneOwner.reset();
        reply(request, stopped, {0, 0});
    } else if (request.id() == play) {
        const size_t present = request.dataSize() > program ? request.dataSize() - program : 0;
        const size_t size = std::min<size_t>(request.data(programSize) << 8 | request.data(programSize + 1), present);
        const uint8_t* bytes = request.message + header + program;
        const unsigned level = std::clamp<unsigned>(request.data(6), 1, 10);
        bool forever = false;
        std::vector<NokiaTone::Step> steps;
        if (size && bytes[0] == heldDigit) {
            if (request.data(9) != noKey) steps = NokiaTone::digit(request.data(9), level);
            forever = true;
        } else {
            steps = NokiaTone::parse(bytes, size, level, forever);
        }
        const bool release = size && bytes[0] == heldDigit && request.data(9) == noKey;
        if (steps.empty() && !release) return reply(request, refused, {notATone, 0});
        toneOwner.reset();
        if (release) player.stop();
        else player.play(std::move(steps), forever);
        if (!release) toneOwner = request.message[fromObject];
        reply(request, started, {0, 0});
    }
}

void NokiaIsi::toneEnded(uint64_t now) {
    constexpr uint8_t ended = 6, finished = 0x0d;
    if (!toneOwner) return;
    if (send) send(sendContext, {0, 0, 0, tones, 6, 0, *toneOwner, 0, 0, ended, finished, 0}, now);
    toneOwner.reset();
}

// The mask names the values wanted, each answered in a block of its own.
void NokiaIsi::energy(const Request& request) {
    if (request.id() != 6) return;
    if (request.data(1) & 0x20)
        reply(request, 7, {1, 1, 0x0f, 4, uint8_t(batteryVoltage >> 8), uint8_t(batteryVoltage)});
}

void NokiaIsi::information(const Request& request) {
    constexpr uint8_t serialNumberBlock = 0x41, settingsBlock = 'G';
    const auto refuse = [&] { reply(request, request.id() + 1, {1, 0}); };
    if (request.id() == 0) {
        if (request.data(0) != serialNumberBlock) return refuse();
        std::vector<uint8_t> data{0, 1, serialNumberBlock, uint8_t(4 + serialNumber.size() + 1), 0,
                                  uint8_t(serialNumber.size() + 1)};
        data.insert(data.end(), serialNumber.begin(), serialNumber.end());
        data.push_back(0);
        reply(request, 1, std::move(data));
    } else if ((request.id() == 2 || request.id() == 4) && request.data(2) == settingsBlock) {
        // Pairs of a setting and its value.
        std::vector<uint8_t> data;
        for (size_t i = 0; i < request.data(5); ++i) {
            const uint8_t setting = request.data(6 + 2 * i);
            if (request.id() == 4) settings[setting] = request.data(7 + 2 * i);
            // Product settings start off.
            else data.insert(data.end(), {setting, settings.count(setting) ? settings[setting] : uint8_t(0)});
        }
        if (request.id() == 4) return reply(request, 5, {0, 0});
        data.insert(data.begin(), {0, 1, settingsBlock, uint8_t(4 + data.size()), 0, request.data(5)});
        reply(request, 3, std::move(data));
    } else if (request.id() == 0x0b || request.id() == 0x15 || request.id() == 0x1f) refuse();
}
