#include "nokia_isi.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include "../../common/radio/VirtualSim.h"
#include "net/SlirpIp.h"

namespace {
// Resources.
constexpr uint8_t interfaceCheck = 0x00, securityCode = 0x08, simCard = 0x09, network = 0x0a, audioControl = 0x0b,
                  phoneKeys = 0x0c, phoneState = 0x15, phoneEnergy = 0x17, phoneClock = 0x19, phoneInformation = 0x1b,
                  soundAccessory = 0x1c, tones = 0x1f, permanentMemory = 0x23, lights = 0x3a, simLock = 0x53;
constexpr uint8_t callService = 0x01, smsService = 0x02, packetService = 0x31, pipeService = 0xd9, nameResource = 0xdb;
constexpr uint8_t pipeCreate = 0, pipeRemove = 2, pipeReset = 4, pipeEnable = 6, pipeDisable = 0x0a, pipeData = 0x20,
                  endpointConnect = 0x40, endpointDisconnect = 0x42, endpointReset = 0x44, endpointEnable = 0x46,
                  endpointDisable = 0x4c, pipeCreated = 0x61, pipeResetDone = 0x63, pipeEnabled = 0x64, pipeDisabled = 0x66;
constexpr uint32_t uartDataport = 0x000a01d9;
constexpr uint8_t circuitPipeId = 2, uartEndpoint = 1, endpointStatus = 0x60;
constexpr uint64_t circuitBytesPerSecond = 960;
constexpr uint8_t pipeId = 1, contextId = 1, packetOk = 1, packetFailed = 2, interfacePlain = 2, pdpIpv4 = 0x21;
constexpr uint8_t packetContextDeleted = 0x05, packetDeactivated = 0x0d, regularDeactivation = 0x24,
                  packetNetworkFailure = 0x26;
constexpr uint8_t smsSubmit = 2, smsRoute = 6, smsNotify = 8, smsReport = 9;
constexpr uint8_t smsGsmSubmit = 2, smsValidity = 8, smsGsmReport = 0x0c, smsGsmTpdu = 0x11,
                  smsData = 0x80, smsAddress = 0x82, smsDestinationAddress = 1, smsCentreAddress = 2;
constexpr uint8_t smsSuccess = 0, smsInvalid = 2, smsNoSim = 9, smsNoNetwork = 0x0b;
constexpr uint8_t smsRouteRelease = 0, smsRouteSet = 1, smsRouteSuspend = 2, smsRouteResume = 3, smsRouteUpdate = 4;
constexpr size_t maxSmsPdu = 176;
constexpr uint8_t callCreate = 0x01, callComingIndication = 0x03, callAnswer = 0x07, callRelease = 0x09, callQuery = 0x0d,
                  callStatusIndication = 0x0f, callSetProperty = 0x21, callClearBlacklist = 0xa4;
constexpr uint8_t callProperty = 0x13, closedUserGroup = 0xa1;
constexpr uint8_t callIdle = 0, callCreated = 1, callComing = 2, callProceeding = 3, callAlerting = 4, callIncomingAlert = 5,
                  callAnswered = 7, callActive = 8, callLocalRelease = 9, callRemoteRelease = 0x0a;
constexpr uint8_t originAddress = 1, destinationAddress = 3, callMode = 7, callCause = 8, callStatusBlock = 0x0a,
                  callStatusInfo = 0x0b;
constexpr uint8_t callSpeech = 1, localCall = 1, activeCall = 0x81, originatedHere = 1, originatedThere = 0;
constexpr uint8_t modemCause = 2, networkCause = 3, unassignedNumber = 1;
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
constexpr uint8_t chargerRequest = 8, chargerReply = 9, batteryRequest = 0x0a, batteryReply = 0x0b;
constexpr uint8_t chargerBlock = 0x13, warningBlock = 0x15, barsBlock = 0x16;
constexpr uint8_t energyChanged = 0x21, chargerChanged = 4, batteryChanged = 8;
// Approximate single-cell lithium voltage in centivolts.
constexpr uint16_t batteryCurve[] = {330, 357, 369, 374, 378, 382, 387, 393, 400, 410, 420};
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

NokiaIsi::NokiaIsi(uint64_t clockHz)
    : clockHz(clockHz), circuitCall([this]() -> std::unique_ptr<frondNet::IpNetwork> {
          auto network = std::make_unique<frondNet::SlirpIp>();
          if (!network->Valid()) return {};
          network->SetMmsService(mms, mmsNumber);
          return network;
      }) {}

void NokiaIsi::setSender(Send callback, void* context) {
    send = callback;
    sendContext = context;
}

void NokiaIsi::reply(const Request& request, uint8_t id, std::vector<uint8_t> data) {
    const auto* message = request.message;
    if (std::getenv("FROND_E90_ISI"))
        std::fprintf(stderr, "isi tx res=%02x replyid=%02x to_req_id=%02x\n", message[resource], id, request.id());
    const size_t counted = header - toObject + data.size();
    data.insert(data.begin(), {message[media], message[fromDevice], message[toDevice], message[resource],
                               uint8_t(counted), uint8_t(counted >> 8), message[fromObject], message[toObject],
                               message[transaction], id});
    if (send) send(sendContext, std::move(data), request.now);
}

void NokiaIsi::receive(const uint8_t* message, size_t size, uint64_t now) {
    if (size < header) return;
    const Request request{message, size, now};
    // FROND_E90_ISI: log every incoming ISI message. An rx with no matching "isi tx" is unanswered,
    // i.e. a resource/sub-command this model does not handle - e.g. a DSecEngine secure request.
    if (std::getenv("FROND_E90_ISI"))
        std::fprintf(stderr, "isi rx res=%02x id=%02x to=%02x from=%02x size=%zu data=%02x%02x%02x%02x now=%llu\n",
                     message[resource], request.id(), message[toObject], message[fromObject], size,
                     request.data(0), request.data(1), request.data(2), request.data(3),
                     static_cast<unsigned long long>(now));
    // The guest's notice that it had no use for a message. Answering one makes it send another.
    constexpr uint8_t commonMessage = 0xf0;
    if (request.id() == commonMessage) return;
    switch (message[resource]) {
        // The check made at every start. The reply is taken by its last byte.
        case interfaceCheck:
            if (message[toObject] == checkObject && request.id() == checkRequest)
                reply(request, checkReply, {0, checksumGood});
            break;
        case callService: call(request); break;
        case smsService: sms(request); break;
        case packetService: if (packetDataEnabled) packet(request); break;
        case pipeService: if (packetDataEnabled) pipe(request); break;
        case nameResource: if (packetDataEnabled) nameService(request); break;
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
            if (!powered) {
                line.HangUp();
                resetData();
                if (circuitCall.IsOpen()) {
                    circuitCall.Close();
                    disconnectCircuit = true;
                    nextRadioPoll = request.now;
                }
            }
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

uint64_t NokiaIsi::radioTime(uint64_t now) const {
    constexpr uint64_t nanoseconds = 1'000'000'000;
    return now / clockHz * nanoseconds + now % clockHz * nanoseconds / clockHz;
}

uint64_t NokiaIsi::radioDeadline() const {
    const bool packetPending = packetDataEnabled && disconnectPacket;
    const bool circuitPending = packetDataEnabled && (circuitCall.IsOpen() || disconnectCircuit);
    return disconnectedCall || circuitPending || (sim && powered && (line.Connected() || internet || packetPending))
               ? nextRadioPoll : UINT64_MAX;
}

void NokiaIsi::pollRadio(uint64_t now, bool canSendData) {
    if (disconnectedCall) {
        disconnectedCall = false;
        callStatus(callIdle, now);
    }
    nextRadioPoll = now + clockHz / 100;
    if (packetDataEnabled && disconnectPacket && canSendData) {
        disconnectPacket = false;
        sendPacket(packetService, packetObject, packetDeactivated, {contextId, packetNetworkFailure, 0, 0}, now);
    }
    if (internet) pollData(now, canSendData);
    if (packetDataEnabled) pollCircuit(now, canSendData);
    const auto event = line.Poll(radioTime(now));
    if (now >= nextSmsOffer) receiveSms(now);
    if (!event) return;
    switch (*event) {
        case frondRadio::PhoneLine::Event::Ringing:
            callStatus(callComing, now, line.PeerNumber());
            callStatus(callIncomingAlert, now);
            break;
        case frondRadio::PhoneLine::Event::Answered:
            callStatus(callAnswered, now);
            callStatus(callActive, now);
            break;
        case frondRadio::PhoneLine::Event::Ended:
            callStatus(callRemoteRelease, now);
            callStatus(callIdle, now);
            break;
    }
}

void NokiaIsi::callStatus(uint8_t status, uint64_t now, std::string_view caller) {
    // The coming indication creates the guest's incoming call.
    const bool coming = status == callComing;
    std::vector<uint8_t> frame{0, 0, 0, callService, 0, 0, callObject, 0, 0,
                               coming ? callComingIndication : callStatusIndication,
                               status == callActive ? activeCall : localCall, uint8_t(coming ? 1 : 2)};
    if (!coming) frame.insert(frame.end(), {callStatusBlock, 4, status, 0});
    frame.insert(frame.end(), {callMode, 4, callSpeech, line.Incoming() ? originatedThere : originatedHere});
    if (!caller.empty() && caller.front() == '+') caller.remove_prefix(1);
    if (coming && !caller.empty() && caller.size() <= 32) {
        const size_t size = (6 + 2 * caller.size() + 3) & ~size_t(3);
        const size_t end = frame.size() + size;
        frame[header + 1]++;
        frame.insert(frame.end(), {originAddress, uint8_t(size), 0x11, 0, 0, uint8_t(caller.size())});
        for (const char digit : caller) frame.insert(frame.end(), {0, uint8_t(digit)});
        frame.resize(end);
    }
    frame[length] = uint8_t(frame.size() - toObject);
    if (send) send(sendContext, std::move(frame), now);
}

void NokiaIsi::call(const Request& request) {
    callObject = request.message[fromObject];
    switch (request.id()) {
        case callSetProperty:
            // The closed user group is off on the local line.
            if (request.data(0) == closedUserGroup)
                reply(request, callSetProperty + 1, {closedUserGroup, 1, callProperty, 4, closedUserGroup, 0});
            break;
        case callClearBlacklist: reply(request, callClearBlacklist + 1, {0, 0}); break;
        case callCreate: {
            // The address is UCS-2, big-endian. Only digits and a leading + can reach the virtual line.
            std::string number;
            uint8_t mode = 0;
            const uint8_t count = request.data(1);
            size_t at = 2;
            for (unsigned i = 0; i < count && at + 2 <= request.dataSize(); ++i) {
                const uint8_t block = request.data(at), size = request.data(at + 1);
                if (size < 2 || at + size > request.dataSize()) break;
                if (block == callMode && size == 4) mode = request.data(at + 2);
                if (block == destinationAddress && size >= 6) {
                    const uint8_t digits = request.data(at + 5);
                    if (digits > 32 || 6 + 2 * digits > size) break;
                    for (unsigned d = 0; d < digits; ++d) {
                        const uint8_t high = request.data(at + 6 + 2 * d), digit = request.data(at + 7 + 2 * d);
                        if (high || ((digit < '0' || digit > '9') && (d || digit != '+'))) break;
                        number += char(digit);
                    }
                    if (number.size() != digits) number.clear();
                }
                at += size;
            }
            if (mode == callSpeech && !number.empty() && sim && powered && line.Dial(number, radioTime(request.now))) {
                reply(request, callCreate + 1, {localCall, 0});
                callStatus(callCreated, request.now);
                callStatus(callProceeding, request.now);
                callStatus(callAlerting, request.now);
                // Finish delivering the call setup before handling a peer that answers immediately.
                nextRadioPoll = request.now + clockHz / 10;
            } else {
                reply(request, callCreate + 1, {0, 1, callCause, 4, networkCause, unassignedNumber});
            }
            break;
        }
        case callAnswer:
            if (line.Answer()) {
                reply(request, callAnswer + 1, {activeCall, 0});
                callStatus(callAnswered, request.now);
                callStatus(callActive, request.now);
            } else {
                reply(request, callAnswer + 1, {0, 1, callCause, 4, modemCause, 1});
            }
            break;
        case callRelease:
            reply(request, callRelease + 1, {request.data(0), 0});
            if (line.State() != frondRadio::PhoneLine::Call::Idle) {
                callStatus(callLocalRelease, request.now);
                line.HangUp();
                callStatus(callIdle, request.now);
            }
            break;
        case callQuery: {
            using Call = frondRadio::PhoneLine::Call;
            const auto state = line.State();
            if (state == Call::Idle) {
                reply(request, callQuery + 1, {request.data(0), 0});
                break;
            }
            const uint8_t status = state == Call::Active ? callActive : state == Call::Incoming ? callComing : callAlerting;
            const uint8_t id = state == Call::Active ? activeCall : localCall;
            reply(request, callQuery + 1, {request.data(0), 1, callStatusInfo, 8, id, callSpeech,
                                           line.Incoming() ? originatedThere : originatedHere, status, 0, 0});
            break;
        }
    }
}

void NokiaIsi::sms(const Request& request) {
    switch (request.id()) {
        case smsRoute: {
            const auto command = request.data(0);
            if (command == smsRouteRelease || command == smsRouteSuspend) {
                smsObject.reset();
            } else if (command == smsRouteSet || command == smsRouteResume || command == smsRouteUpdate) {
                smsObject = request.message[fromObject];
                nextSmsOffer = request.now;
            }
            reply(request, smsRoute + 1, {uint8_t(command <= smsRouteUpdate ? smsSuccess : smsInvalid), 0});
            break;
        }
        case smsReport:
            // A success acknowledges the offered message. On failure offer it again later.
            if (request.dataSize() >= 2 && !request.data(0) && !request.data(1)) {
                line.AcceptSms();
                nextSmsOffer = request.now;
            }
            reply(request, smsReport + 1, {0, 0});
            break;
        case smsSubmit: {
            std::vector<uint8_t> pdu{0};
            std::vector<uint8_t> destination, validity, user;
            std::vector<uint8_t> tpdu;
            constexpr size_t start = 6;
            const uint8_t kind = request.data(start);
            const bool native = kind == smsGsmSubmit;
            const size_t head = native ? 8 : 4;
            if (request.data(5) && (native || kind == smsGsmTpdu) && request.dataSize() >= start + head) {
                const size_t end = start + std::min(request.dataSize() - start, size_t(request.data(start + 1)));
                size_t at = start + head;
                for (unsigned n = request.data(at - 1); n && at + 4 <= end; --n) {
                    const auto id = request.data(at);
                    const size_t size = request.data(at + 1);
                    if (size < 4 || at + size > end) break;
                    const auto* value = request.message + header + at + 4;
                    if (id == smsData && request.data(at + 2) <= size - 4) {
                        const size_t octets = request.data(at + 2);
                        if (native) {
                            user.assign(1, request.data(at + 3));
                            user.insert(user.end(), value, value + octets);
                        } else if (!request.data(at + 3)) {
                            tpdu.assign(value, value + octets);
                        }
                    }
                    if (id == smsAddress) {
                        const auto type = request.data(at + 2);
                        const size_t addressSize = request.data(at + 3);
                        if (addressSize >= 2 && addressSize <= size - 4) {
                            if (type == smsCentreAddress && size_t(value[0]) + 1 == addressSize)
                                pdu.assign(value, value + addressSize);
                            if (type == smsDestinationAddress && 2u + (value[0] + 1u) / 2 == addressSize)
                                destination.assign(value, value + addressSize);
                        }
                    }
                    if (native && id == smsValidity && request.data(at + 2) <= size - 3) {
                        const auto* bytes = value - 1;
                        validity.assign(bytes, bytes + request.data(at + 2));
                    }
                    at += size;
                }
                // The older SMS-SUBMIT block puts the address, validity and user data in separate blocks.
                if (native && !destination.empty() && !user.empty()) {
                    const auto flags = request.data(start + 2);
                    const unsigned format = flags >> 3 & 3;
                    const size_t needed = format == 0 ? 0 : format == 2 ? 1 : 7;
                    if (needed == validity.size()) {
                        tpdu = {flags, request.data(start + 3)};
                        tpdu.insert(tpdu.end(), destination.begin(), destination.end());
                        tpdu.insert(tpdu.end(), {request.data(start + 4), request.data(start + 5)});
                        tpdu.insert(tpdu.end(), validity.begin(), validity.end());
                        tpdu.insert(tpdu.end(), user.begin(), user.end());
                    }
                }
            }
            uint8_t cause = smsInvalid;
            if (!tpdu.empty() && pdu.size() + tpdu.size() <= maxSmsPdu) {
                pdu.insert(pdu.end(), tpdu.begin(), tpdu.end());
                if (!sim) cause = smsNoSim;
                else if (!powered || !line.Connected()) cause = smsNoNetwork;
                else {
                    const auto result = line.SendSms(pdu);
                    cause = result == frondRadio::MessagingRouter::Result::Accepted ? smsSuccess : smsNoNetwork;
                }
            }
            reply(request, smsSubmit + 1, {0, 1, smsGsmReport, 8, 0, cause, smsReference++, 0, 0, 0});
            break;
        }
    }
}

void NokiaIsi::receiveSms(uint64_t now) {
    if (!smsObject || !send) return;
    const auto pdu = line.PendingSms(radioTime(now));
    if (!pdu || pdu->empty() || pdu->size() > maxSmsPdu) return;
    const size_t addressSize = 1u + pdu->front();
    if (addressSize >= pdu->size()) return;
    const size_t dataSize = pdu->size() - addressSize;
    const auto block = [](uint8_t id, uint8_t first, uint8_t second, const uint8_t* bytes, size_t size) {
        const auto length = (4 + size + 3) & ~size_t(3);
        std::vector<uint8_t> data{id, uint8_t(length), first, second};
        data.insert(data.end(), bytes, bytes + size);
        data.resize(length);
        return data;
    };
    const auto address = block(smsAddress, smsCentreAddress, uint8_t(addressSize), pdu->data(), addressSize);
    const auto data = block(smsData, uint8_t(dataSize), 0, pdu->data() + addressSize, dataSize);
    const uint8_t tpduBlockSize = uint8_t(4 + address.size() + data.size());
    std::vector<uint8_t> frame{0, 0, 0, smsService, uint8_t(6 + tpduBlockSize), 0, *smsObject, 0,
                               0, smsNotify, 0, 1, smsGsmTpdu, tpduBlockSize, 0, 2};
    frame.insert(frame.end(), address.begin(), address.end());
    frame.insert(frame.end(), data.begin(), data.end());
    nextSmsOffer = now + 5 * clockHz;
    send(sendContext, std::move(frame), now);
}

void NokiaIsi::setMms(std::shared_ptr<frondRadio::MmsService> service, std::string number) {
    mms = std::move(service);
    mmsNumber = std::move(number);
}

void NokiaIsi::resetData() {
    internet.reset();
    dataPipe.reset();
    contextCreated = contextBound = contextConfigured = false;
    disconnectPacket = false;
    packetObject = 0;
    packetApn.clear();
    nextPacket = 0;
}

void NokiaIsi::resetCircuit() {
    circuitCall.Close();
    circuitStage = CircuitStage::closed;
    circuitObject = 0;
    circuitCommand.clear();
    nextCircuitFrame = circuitDropAt = 0;
    disconnectCircuit = false;
}

void NokiaIsi::circuitText(std::string_view text, uint64_t now) {
    std::vector<uint8_t> bytes{circuitPipeId};
    bytes.insert(bytes.end(), text.begin(), text.end());
    sendPacket(pipeService, circuitObject, pipeData, std::move(bytes), now);
}

void NokiaIsi::circuitSignals(bool carrier, uint64_t now) {
    sendPacket(pipeService, circuitObject, endpointStatus, {circuitPipeId, uartEndpoint, 4, 0, 0, uint8_t(carrier ? 1 : 2)}, now);
}

void NokiaIsi::circuitReady(uint64_t now) {
    // Dataport waits for the common PEP ready indication before writing.
    sendPacket(pipeService, circuitObject, endpointStatus, {circuitPipeId, 0, 0, 0, 0, 2}, now);
}

void NokiaIsi::circuitCommandByte(uint8_t byte, uint64_t now) {
    if (byte != '\r') {
        if (byte >= 0x20 && byte < 0x7f && circuitCommand.size() < circuitCommandLimit)
            circuitCommand.push_back(char(byte));
        return;
    }
    if (circuitCommand.empty()) return;
    const std::string command = std::exchange(circuitCommand, {});
    if (command.rfind("ATD", 0) == 0) {
        const auto number = std::string_view(command).substr(3);
        size_t firstDigit = !number.empty() && number.front() == '+';
        const bool dialled = firstDigit < number.size() && number.size() <= 32 &&
                             number.find_first_not_of("0123456789", firstDigit) == std::string_view::npos;
        if (!dialled || !sim || !powered || internet || disconnectCircuit ||
            line.State() != frondRadio::PhoneLine::Call::Idle) {
            circuitText("\r\nNO CARRIER\r\n", now);
            return;
        }
        circuitCall.Open(radioTime(now));
        if (!circuitCall.IsOpen()) {
            circuitText("\r\nNO CARRIER\r\n", now);
            return;
        }
        nextCircuitFrame = nextRadioPoll = now;
        circuitText("\r\nCONNECT 9600\r\n", now);
        circuitSignals(true, now);
    } else if (command == "AT" || command == "ATH" || command == "ATH0" || command == "ATZ" ||
               command == "AT&F" || command == "AT&FE0S12=250 +CRC=1;" ||
               command == "AT+CHSR=1" || command == "AT+FCLASS=0" || command.rfind("AT+CBST=", 0) == 0) {
        circuitText("\r\nOK\r\n", now);
    } else {
        circuitText("\r\nERROR\r\n", now);
    }
}

void NokiaIsi::pollCircuit(uint64_t now, bool canSendData) {
    const uint64_t time = radioTime(now);
    circuitCall.Service(time);
    if (!canSendData) return;
    if (disconnectCircuit && !circuitDropAt) {
        // Leave Dataport ready while the restored PPP peer processes the Terminate-Request.
        auto frame = frondModem::PppServer::TerminationFrame();
        frame.insert(frame.begin(), circuitPipeId);
        sendPacket(pipeService, circuitObject, pipeData, std::move(frame), now);
        circuitReady(now);
        circuitDropAt = now + clockHz / 2;
    }
    const bool lost = disconnectCircuit && now >= circuitDropAt;
    if (lost || (circuitCall.IsOpen() && !circuitCall.Carrier(time))) {
        disconnectCircuit = false;
        circuitDropAt = 0;
        circuitCall.Close();
        circuitSignals(false, now);
        circuitText("\r\nNO CARRIER\r\n", now);
        if (lost) circuitReady(now);
    }
    if (!circuitCall.IsOpen() || now < nextCircuitFrame) return;
    std::array<uint8_t, 189> bytes{};
    const size_t size = circuitCall.Receive(bytes.data(), bytes.size(), time);
    if (!size) return;
    nextCircuitFrame = now + size * clockHz / circuitBytesPerSecond;
    std::vector<uint8_t> frame{circuitPipeId};
    frame.insert(frame.end(), bytes.begin(), bytes.begin() + size);
    sendPacket(pipeService, circuitObject, pipeData, std::move(frame), now);
}

void NokiaIsi::circuitPipe(const Request& request) {
    if (!hasCircuitPipe() || request.message[fromObject] != circuitObject) return;
    const auto notify = [&](uint8_t id, std::vector<uint8_t> body) {
        sendPacket(pipeService, circuitObject, id, std::move(body), request.now);
    };
    if (request.id() == endpointConnect + 1 && circuitStage == CircuitStage::connecting && request.dataSize() >= 2) {
        if (request.data(1)) {
            resetCircuit();
            return;
        }
        circuitStage = CircuitStage::enabling;
        notify(pipeCreated, {circuitPipeId, 1, 3, 4, 0, 0});
        notify(endpointEnable, {circuitPipeId, 0});
    } else if (request.id() == endpointEnable + 1 && circuitStage == CircuitStage::enabling && request.dataSize() >= 2) {
        if (request.data(1)) {
            resetCircuit();
            return;
        }
        circuitStage = CircuitStage::ready;
        notify(pipeEnabled, {circuitPipeId, 0});
        notify(endpointStatus, {circuitPipeId, uartEndpoint, 4, 0, 0, 3});
        notify(endpointStatus, {circuitPipeId, uartEndpoint, 4, 0, 0, 7});
        circuitReady(request.now);
    } else if (request.id() == pipeData && circuitStage == CircuitStage::ready && request.dataSize() > 1) {
        if (circuitCall.IsOpen())
            circuitCall.Send(request.message + header + 1, request.dataSize() - 1, radioTime(request.now));
        else if (request.data(1) != 0x7e)
            for (size_t i = 1; i < request.dataSize(); ++i) circuitCommandByte(request.data(i), request.now);
        circuitReady(request.now);
    }
}

void NokiaIsi::sendPacket(uint8_t service, uint8_t object, uint8_t id, std::vector<uint8_t> body, uint64_t now) {
    if (!send) return;
    const size_t bytes = header - toObject + body.size();
    body.insert(body.begin(), {0, 0, 0, service, uint8_t(bytes), uint8_t(bytes >> 8), object, 0, 0, id});
    send(sendContext, std::move(body), now);
}

void NokiaIsi::pollData(uint64_t now, bool canSendData) {
    if (!internet || !dataPipe || !dataPipe->enabled) return;
    internet->Poll(radioTime(now));
    std::vector<uint8_t> ip;
    if (canSendData && now >= nextPacket && internet->Receive(ip)) {
        // Pace downlink packets at the GPRS rate, including when the host sends a burst.
        constexpr uint64_t bytesPerSecond = 6700;
        nextPacket = now + (header + 1 + ip.size()) * clockHz / bytesPerSecond;
        ip.insert(ip.begin(), pipeId);
        sendPacket(pipeService, dataPipe->object, pipeData, std::move(ip), now);
    }
}

void NokiaIsi::pipe(const Request& request) {
    const auto id = request.id();
    const uint8_t object = request.message[fromObject];
    const auto tell = [&](uint8_t to, uint8_t event, std::vector<uint8_t> data) {
        sendPacket(pipeService, to, event, std::move(data), request.now);
    };
    if (id == pipeCreate) {
        // The manager gives the guest endpoint, then the modem's endpoint and type.
        if (!sim || !powered || request.dataSize() < 10 || dataPipe) {
            reply(request, pipeCreate + 1, {0xff, uint8_t(dataPipe ? 5 : 1), 0, 0});
            return;
        }
        dataPipe = DataPipe{request.data(3), object, request.data(8)};
        tell(dataPipe->object, endpointConnect, {pipeId, 0, dataPipe->peerType, 0, 0, 0});
        reply(request, pipeCreate + 1, {pipeId, 0, 0, 0});
        const std::vector<uint8_t> noFlowControl{pipeId, 1, 3, 4, 0, 0};
        tell(dataPipe->object, pipeCreated, noFlowControl);
        tell(object, pipeCreated, noFlowControl);
        return;
    }
    if (request.data(0) == circuitPipeId) {
        circuitPipe(request);
        return;
    }
    if (!dataPipe || request.data(0) != pipeId) return;
    switch (id) {
        case pipeReset:
            if (object != dataPipe->manager) break;
            if (request.dataSize() < 2 || request.data(1) > 1) {
                reply(request, pipeReset + 1, {pipeId, 1, 0, 0});
                break;
            }
            internet.reset();
            disconnectPacket = false;
            dataPipe->enabled = request.data(1);
            tell(dataPipe->object, endpointReset, {pipeId, request.data(1)});
            reply(request, pipeReset + 1, {pipeId, 0, 0, 0});
            tell(dataPipe->object, pipeResetDone, {pipeId, 0});
            tell(object, pipeResetDone, {pipeId, 0});
            break;
        case pipeEnable:
            if (object != dataPipe->manager) break;
            tell(dataPipe->object, endpointEnable, {pipeId, 0});
            reply(request, pipeEnable + 1, {pipeId, 0, 0, 0});
            dataPipe->enabled = true;
            tell(dataPipe->object, pipeEnabled, {pipeId, 0});
            tell(object, pipeEnabled, {pipeId, 0});
            break;
        case pipeDisable:
            if (object != dataPipe->manager) break;
            tell(dataPipe->object, endpointDisable, {pipeId, 0});
            reply(request, pipeDisable + 1, {pipeId, 0, 0, 0});
            dataPipe->enabled = false;
            tell(dataPipe->object, pipeDisabled, {pipeId, 0});
            break;
        case pipeRemove:
            if (object != dataPipe->manager) break;
            tell(dataPipe->object, endpointDisconnect, {pipeId, 0});
            reply(request, pipeRemove + 1, {pipeId, 0});
            if (contextCreated) sendPacket(packetService, packetObject, packetContextDeleted, {contextId, 0}, request.now);
            resetData();
            break;
        case pipeData:
            // The 9300 requests plain IPv4 for GPRS. A circuit-switched data pipe uses PPP.
            if (object == dataPipe->object && dataPipe->enabled && internet && request.dataSize() >= 21 &&
                (request.data(1) >> 4) == 4)
                internet->Input(request.message + header + 1, request.dataSize() - 1, radioTime(request.now));
            break;
    }
}

void NokiaIsi::nameService(const Request& request) {
    const auto word = [&](size_t offset) {
        return uint32_t(request.data(offset)) << 24 | uint32_t(request.data(offset + 1)) << 16 |
               uint32_t(request.data(offset + 2)) << 8 | request.data(offset + 3);
    };
    if (request.dataSize() < 6) return;
    const uint32_t name = word(2);
    switch (request.id()) {
        case 1: {
            if (request.dataSize() < 10) break;
            const uint32_t mask = word(6);
            std::vector<uint8_t> body{0, 0, 0, 0};
            const auto append = [&](uint32_t candidate, std::array<uint8_t, 4> target) {
                if ((candidate & mask) != (name & mask)) return;
                ++body[1];
                ++body[3];
                body.insert(body.end(), {uint8_t(candidate >> 24), uint8_t(candidate >> 16),
                                         uint8_t(candidate >> 8), uint8_t(candidate)});
                body.insert(body.end(), target.begin(), target.end());
            };
            append(packetService, {0, 0, 0, 0});
            append(pipeService, {0, 0, 0, 0});
            for (const auto& [entry, target] : names) append(entry, target);
            reply(request, 2, std::move(body));
            break;
        }
        case 5: {
            if (request.dataSize() < 10) break;
            const bool added = names.count(name) || names.size() < 64;
            if (added) names[name] = {request.data(6), request.data(7), request.data(8), 0};
            reply(request, 6, {uint8_t(!added), 0});
            if (added && name == uartDataport && request.data(7) && !hasCircuitPipe()) {
                // The phone opens the other end once the computer registers its UART.
                circuitObject = request.data(7);
                circuitStage = CircuitStage::connecting;
                sendPacket(pipeService, circuitObject, endpointConnect, {circuitPipeId, 0, uartEndpoint, 0, 0, 0}, request.now);
            }
            break;
        }
        case 7:
            reply(request, 8, {uint8_t(!names.erase(name)), 0});
            break;
    }
}

void NokiaIsi::packet(const Request& request) {
    const uint8_t id = request.id(), context = request.data(0);
    const uint8_t object = request.message[fromObject];
    const bool available = sim && powered;
    const auto indicate = [&](uint8_t event, std::vector<uint8_t> data) {
        sendPacket(packetService, object, event, std::move(data), request.now);
    };
    const auto result = [](bool ok) { return ok ? packetOk : packetFailed; };
    switch (id) {
        case 0x00: // Bind the context to its pipe.
            contextBound = contextCreated && dataPipe && context == contextId && request.data(1) == pipeId &&
                           request.data(2) == interfacePlain;
            reply(request, 0x01, {context, result(contextBound), 0});
            break;
        case 0x02: // Allocate the context used by the phone's Internet connection.
            contextCreated = available && dataPipe.has_value();
            reply(request, 0x03, {contextCreated ? contextId : uint8_t(0xff), result(contextCreated)});
            if (contextCreated) {
                packetObject = object;
                indicate(0x04, {contextId, 0});
            }
            break;
        case 0x06:
            // The undefined ID refers to the profile the phone requests just after boot.
            if (context == 0xfe) {
                reply(request, 0x07, {context, result(available), 0});
                break;
            }
            contextConfigured = contextBound && context == contextId && request.data(1) == pdpIpv4;
            if (contextConfigured) {
                // QoS-only updates leave the previously configured access point in place.
                size_t at = 6;
                for (unsigned blocks = request.data(5); blocks && at + 2 <= request.dataSize(); --blocks) {
                    const size_t size = request.data(at + 1);
                    if (size < 2 || size > request.dataSize() - at) break;
                    if (request.data(at) == 5 && size >= 3 && request.data(at + 2) <= size - 3) {
                        const auto* block = request.message + header + at;
                        packetApn.assign(block, block + size);
                    }
                    at += size;
                }
            }
            reply(request, 0x07, {context, result(contextConfigured), 0});
            break;
        case 0x08: {
            if (available && contextConfigured && dataPipe && dataPipe->enabled && context == contextId && !internet && !circuitCall.IsOpen()) {
                // The guest advertises a 1,360-byte TCP MSS on its GPRS interface.
                constexpr size_t packetMtu = 1400;
                auto next = std::make_unique<frondNet::SlirpIp>(nullptr, packetMtu);
                if (next->Valid()) {
                    next->SetMmsService(mms, mmsNumber);
                    internet = std::move(next);
                    packetObject = object;
                    disconnectPacket = false;
                    nextPacket = nextRadioPoll = request.now;
                }
            }
            const bool active = internet && context == contextId;
            reply(request, 0x09, {context, result(active), uint8_t(active ? 0 : packetNetworkFailure), 0, 0, 0});
            if (active) {
                // The phone completes Activate on the activating indication and reads its addresses on active.
                std::vector<uint8_t> activating{contextId, 0, pdpIpv4, 0, 0, uint8_t(!packetApn.empty())};
                activating.insert(activating.end(), packetApn.begin(), packetApn.end());
                indicate(0x25, std::move(activating));
                const auto ip = internet->Addresses();
                std::vector<uint8_t> message{contextId, 2};
                const auto address = [&](uint8_t block, uint32_t value) {
                    message.insert(message.end(), {block, 8, 0, 4, uint8_t(value >> 24), uint8_t(value >> 16),
                                                   uint8_t(value >> 8), uint8_t(value)});
                };
                address(4, ip.guest);
                address(0x0d, ip.dns);
                indicate(0x0a, std::move(message));
            }
            break;
        }
        case 0x0b:
            reply(request, 0x0c, {context, result(context == contextId), 0});
            if (context == contextId) {
                internet.reset();
                disconnectPacket = false;
                indicate(packetDeactivated, {contextId, regularDeactivation, 0, 0});
            }
            break;
        case 0x11:
            if (context <= 1) attachMode = context;
            reply(request, 0x12, {packetOk, 0});
            break;
        case 0x19:
            reply(request, 0x1a, {uint8_t(available), 0, 0, 0, 0, 0, 0, 0, 0, 0, uint8_t(available), 0});
            break;
        case 0x30:
            reply(request, 0x31, {attachMode, 0xff, 0xff, 0});
            break;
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
    else if (request.id() == 4 || request.id() == 0x14 || request.id() == 0x19 ||
             request.id() == 0x1c || request.id() == 0x1e || request.id() == 0x55)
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

void NokiaIsi::setBattery(const BatteryPower& value, uint64_t now, bool refresh) {
    const auto previous = battery;
    battery = value;
    if (!now || !send) return;
    // Nokia.dsy subscribes on the same object it uses for its status requests.
    const auto changed = [&](uint8_t kind) {
        send(sendContext, {0, 0, 0, phoneEnergy, 6, 0, networkListener, 0, 0, energyChanged, 0, kind}, now);
    };
    const bool powerChanged = previous.ExternalPower() != battery.ExternalPower();
    if (refresh || powerChanged || previous.ChargeInProgress() != battery.ChargeInProgress())
        changed(chargerChanged);
    if (refresh || powerChanged || previous.Percent() != battery.Percent()) changed(batteryChanged);
}

void NokiaIsi::energy(const Request& request) {
    const auto percent = battery.Percent();
    switch (request.id()) {
        case 6:
            // The mask names the values wanted, each answered in a block of its own.
            if (request.data(1) & 0x20) {
                const auto mv = 10 * BatteryPower::CurveCentivolts(batteryCurve, percent);
                reply(request, 7, {1, 1, 0x0f, 4, uint8_t(mv >> 8), uint8_t(mv)});
            }
            break;
        case chargerRequest: {
            const uint8_t state = !battery.ExternalPower() ? 1 : battery.ChargeInProgress() ? 2 : 3;
            reply(request, chargerReply, {1, 1, chargerBlock, 4, state, 0});
            break;
        }
        case batteryRequest: {
            const uint8_t warning = battery.ExternalPower() || percent > 10 ? 1 : percent ? 3 : 4;
            const uint8_t bars = (percent * 7 + 99) / 100;
            reply(request, batteryReply, {1, 2, warningBlock, 4, warning, 0, barsBlock, 4, 0, bars});
            break;
        }
    }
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
    } else if (request.id() == 0x23 && wlanAddress && request.dataSize() == 2 &&
               !request.data(0) && !request.data(1)) {
        // The phone sends the WLAN station address least significant octet first.
        std::vector<uint8_t> data{0};
        data.insert(data.end(), wlanAddress->rbegin(), wlanAddress->rend());
        data.push_back(0);
        reply(request, 0x24, std::move(data));
    } else if (request.id() == 0x17 && request.data(0) == 1 && bluetoothAddress[5] == 2) {
        std::vector<uint8_t> data{0, 1, 1, 12, 0, 0};
        data.insert(data.end(), bluetoothAddress.begin(), bluetoothAddress.end());
        data.insert(data.end(), 2, 0);
        reply(request, 0x18, std::move(data));
    } else if (request.id() == 0x0b || request.id() == 0x15 || request.id() == 0x1f) refuse();
}
