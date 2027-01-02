#include "Dcf660w.h"
#include "net/PrismPrivacy.h"
#include "machine_state_archive.h"
#include "PalmPrismFrame.h"
#include "wifi_access_point.h"

#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <string_view>
#include <type_traits>

namespace {
constexpr uint32_t optionAddress = 0x3e0;
constexpr uint8_t resetBit = 0x80, optionIndex = 1;
constexpr uint16_t eventReceive = 0x0001, eventTransmit = 0x0002, eventAllocate = 0x0008;
constexpr uint16_t eventCommand = 0x0010, eventInfo = 0x0080;
constexpr uint16_t infoFid = 0x0200, receiveFid = 0x0201;
constexpr uint16_t firmwareDisabled = 1, firmwareListening = 2, firmwareAssociated = 4;
constexpr uint8_t stationPort = 1, openAuthentication = 1;
constexpr size_t maxInfoQueue = 8, maxReceiveQueue = 32;
constexpr unsigned maxReceiveBytes = 1568, maxInfoBytes = 1992;
constexpr uint16_t minBufferSize = 4, maxBufferSize = 2400;
constexpr uint16_t queuedEvents = eventReceive | eventTransmit | eventAllocate | eventInfo;
constexpr uint16_t bapError = 0x4000;
constexpr uint16_t firstFid = 0x0100, bufferCount = 16;
constexpr uint16_t firstConfigRid = 0xfc00, pastConfigRid = 0xfd00;
constexpr uint16_t maxRecordSize = 1024;
constexpr uint32_t sychipAssociationNs = 20000000;

// Stock wlan-ng.conf binds this MANFID to prism2_cs. The card advertises a
// 64-port I/O window and level IRQ in its single 3.3 V configuration.
constexpr uint8_t cis[] = {
    0x01, 3, 0xdb, 0x01, 0xff,
    0x15, 20, 4, 1, 'D', '-', 'L', 'i', 'n', 'k', 0,
                    'D', 'C', 'F', '-', '6', '6', '0', 'W', 0, 0, 0xff,
    0x20, 4, 0x01, 0xd6, 0x05, 0x00,
    0x21, 2, 6, 0,
    0x1a, 5, 1, optionIndex, uint8_t(optionAddress), uint8_t(optionAddress >> 8), 1,
    0x1b, 8, 0xc1, 0x41, 0x19, 1, 0xb5, 0x1e, 0x46, 0x20,
    0x14, 0,
    0xff,
};

// Lucent WaveLAN/IEEE uses the same COR and I/O window as the Prism card.
constexpr uint8_t waveLanCis[] = {
    0x01, 3, 0xdb, 0x01, 0xff,
    0x15, 51, 5, 0, 'L','u','c','e','n','t',' ','T','e','c','h','n','o','l','o','g','i','e','s',0,
                     'W','a','v','e','L','A','N','/','I','E','E','E',0,
                     'V','e','r','s','i','o','n',' ','0','1','.','0','1',0,0,0xff,
    0x20, 4, 0x56, 0x01, 0x02, 0x00,
    0x21, 2, 6, 0,
    0x1a, 5, 1, optionIndex, uint8_t(optionAddress), uint8_t(optionAddress >> 8), 1,
    0x1b, 9, 0xc1, 0x41, 0x19, 1, 0x55, 0x46, 0x70, 0xff, 0xff,
    0x14, 0, 0xff,
};

uint16_t Word(const std::vector<uint8_t>& bytes, size_t offset) {
    return uint16_t(bytes[offset] | (uint16_t(bytes[offset + 1]) << 8));
}

void AppendWord(std::vector<uint8_t>& bytes, uint16_t word) {
    bytes.push_back(uint8_t(word));
    bytes.push_back(uint8_t(word >> 8));
}

std::vector<uint8_t> Words(std::initializer_list<uint16_t> words) {
    std::vector<uint8_t> bytes;
    bytes.reserve(2 * words.size());
    for (const auto word : words) AppendWord(bytes, word);
    return bytes;
}

std::string_view Ssid(const std::vector<uint8_t>& record, size_t offset) {
    if (record.size() < offset + 2) return {};
    const auto length = Word(record, offset);
    if (length > 32 || offset + 2 + length > record.size()) return {};
    return {reinterpret_cast<const char*>(record.data() + offset + 2), length};
}

std::vector<uint8_t> FrondSsid() {
    std::vector<uint8_t> record(34);
    const std::string_view name = WifiAccessPoint::ssid;
    record[0] = uint8_t(name.size());
    std::copy(name.begin(), name.end(), record.begin() + 2);
    return record;
}
}  // namespace

Dcf660w::Dcf660w(Variant variant) : variant(variant), driver(WifiAccessPoint::bssid) { Reset(); }

void Dcf660w::Reset() {
    option = 0;
    InitializeFirmware();
}

void Dcf660w::InitializeFirmware() {
    driver.Reset();
    status = events = interruptMask = recordId = 0;
    associationDelay = 0;
    nextFid = firstFid;
    params = softwareSupport = {};
    baps = {};
    enabled = associated = false;
    buffers.clear();
    allocations.clear();
    transmissions.clear();
    receiveFrames.clear();
    infoFrames.clear();
    recordWindow.clear();
    // Synthetic firmware identities and compatibility records for the Sharp 1.01 driver.
    records = {
        {0xfc00, Words({1})},                                // Infrastructure port
        {0xfc01, {0x02, 0, 0, 0, 0, 3}},                     // Locally administered MAC
        {0xfc02, std::vector<uint8_t>(34)},                   // Desired SSID
        {0xfc03, Words({6})},                                // Channel
        {0xfc04, std::vector<uint8_t>(34)},                   // Own SSID
        {0xfc07, Words({2304})},
        {0xfc2a, Words({openAuthentication})},              // Authentication type
        {0xfc2d, Words({1})},                               // Roaming mode
        {0xfc81, Words({0})},                               // Create IBSS
        {0xfc84, Words({15})},                              // Transmit rates
        {0xfcba, Words({0})},                               // Passive scan dwell time
        {0xfd02, Words({0x15, 0, 1, 1})},                    // Primary identity
        {0xfd03, Words({0, 3, 1, 1, 4})},                    // Primary supplier range
        {0xfd04, Words({1, 2, 1, 1, 4})},                    // Primary CFI actor range
        {0xfd0a, {'F', 'R', 'O', 'N', 'D', 'D', 'C', 'F', '6', '6', '0', 'W'}},
        {0xfd0b, Words({0x8013, 0, 1, 0})},                  // NIC identity
        {0xfd0c, Words({0, 1, 1, 1, 1})},                    // MFI supplier range
        {0xfd0d, Words({0, 2, 1, 1, 4})},                    // CFI supplier range
        {0xfd20, Words({0x1f, 4, 1, 8})},                    // Station identity
        {0xfd21, Words({0, 4, 1, 1, 9})},                    // Station supplier range
        {0xfd22, Words({1, 1, 1, 1, 1})},                    // Station MFI actor range
        {0xfd23, Words({1, 2, 1, 1, 4})},                    // Station CFI actor range
        {0xfd4f, Words({0})},                                // Privacy capability
    };
    if (Sychip()) {
        records[0xfc01] = {0x02, 0x46, 0x52, 0, 0, 1};
        records[0xfd0a] = {'F', 'R', 'O', 'N', 'D', 'S', 'Y', 'C', 'H', 'I', 'P', 0};
        records[0xfd0b] = Words({0x801b, 0, 1, 0});
        records[0xfd11] = Words({1, 0x10, 0, 0});
        records[0xfd24] = std::vector<uint8_t>(32);
        records[0xfd4f] = Words({1});
    }
    if (variant == Variant::palm) {
        records[0xfd01] = Words({0x7f, 0, 0x1000});              // Download buffer page, offset and size
        records[0xfd10] = Words({0x07ff});                       // Channels 1 to 11
        records[0xfd12] = Words({0});                            // Commercial temperature range
        records[0xfd46] = Words({0, 0, 0});                      // Carrier, energy and signal thresholds
        records[0xfd48] = Words({7});                            // Short retry limit
        records[0xfd49] = Words({4});                            // Long retry limit
        records[0xfd4a] = records[0xfd4b] = Words({512});        // Transmit and receive lifetimes
        records[0xfd4c] = Words({0});                            // No contention-free polling
        records[0xfd4d] = Words({1, 1});                         // Open and shared key authentication
        records[0xfdc0] = Words({1});                            // Direct sequence radio
        records[0xfdc2] = Words({0});                            // Awake
        records[0xfdc6] = {4, 0, 0x82, 0x84, 0x8b, 0x96, 0, 0, 0, 0};  // 1, 2, 5.5 and 11 Mbit/s
    }
    if (variant == Variant::hermes) {
        records[0xfc01] = {0x02, 0x46, 0x52, 0x4f, 0x4e, 0x08};
        records[0xfc20] = Words({0});
        records[0xfd02] = Words({0x15, 0, 4, 3});
        records[0xfd0a] = {'F', 'R', 'O', 'N', 'D', 'H', 'E', 'R', 'M', 'E', 'S', ' '};
        records[0xfd0b] = Words({1, 0, 0, 0});
        records[0xfd11] = {'F', 'R', 'O', 'N', 'D', '0', '0', '0', '0', '0', '0', '1'};
        records[0xfd20] = Words({0x1f, 0, 6, 16});
        records[0xfd50] = {4, 0, 2, 4, 11, 22};
        records[0xfd51] = Words({0});
    }
}

bool Dcf660w::IoConfigured() const {
    // Palm's driver also sets bit 2, the interrupt enable of a multifunction card.
    const uint8_t index = variant == Variant::palm ? option & ~4 : option;
    return (index & (resetBit | 0x3f)) == optionIndex;
}

uint8_t Dcf660w::ReadAttribute(uint32_t address) const {
    if (address == optionAddress) return option;
    if (InReset()) return 0xff;
    const uint32_t index = address / 2;
    if (address & 1) return 0xff;
    if (variant == Variant::hermes) return index < sizeof(waveLanCis) ? waveLanCis[index] : 0xff;
    return index < sizeof(cis) ? cis[index] : 0xff;
}

void Dcf660w::WriteAttribute(uint32_t address, uint8_t value) {
    if (address != optionAddress) return;
    if ((value & resetBit) && !(option & resetBit)) InitializeFirmware();
    option = value;
}

bool Dcf660w::Associated() const {
    return IoConfigured() && associated && (!driver.Handles(0xfcf0) || driver.Ready());
}

bool Dcf660w::IrqAsserted() const { return IoConfigured() && (events & interruptMask); }

uint16_t Dcf660w::ReadIo(uint32_t address) {
    SetNetworkAvailable(networkAvailable);
    if (!IoConfigured()) return 0xffff;
    switch (address & 0x3f) {
        case 0x00: return status & 0x003f;
        case 0x02: case 0x04: case 0x06: return params[((address & 7) - 2) / 2];
        case 0x08: return status;
        case 0x0a: case 0x0c: case 0x0e: return 0;
        case 0x18: case 0x1a: return baps[(address >> 1) & 1].select;
        case 0x1c: case 0x1e: return baps[(address >> 1) & 1].offset;
        case 0x10: return infoFrames.empty() ? 0 : infoFid;
        case 0x20: return receiveFrames.empty() ? 0 : receiveFid;
        case 0x22: return allocations.empty() ? 0 : allocations.front();
        case 0x24: return transmissions.empty() ? 0 : transmissions.front();
        case 0x28: return softwareSupport[0];
        case 0x2a: return softwareSupport[1];
        case 0x2c: return softwareSupport[2];
        case 0x30: return events;
        case 0x32: return interruptMask;
        case 0x36: return ReadBap(baps[0]);
        case 0x38: return ReadBap(baps[1]);
        default: return 0xffff;
    }
}

void Dcf660w::WriteIo(uint32_t address, uint16_t value) {
    if (!IoConfigured()) return;
    switch (address & 0x3f) {
        case 0x00: CompleteCommand(value); break;
        case 0x02: case 0x04: case 0x06: params[((address & 7) - 2) / 2] = value; break;
        case 0x18: case 0x1a: baps[(address >> 1) & 1].select = value; break;
        case 0x1c: case 0x1e: {
            auto& bap = baps[(address >> 1) & 1];
            bap.offset = value & 0x0ffe;
            // Palm's driver checks the end of a frame at an odd offset; the card drops bit 0.
            if (value & ~(variant == Variant::palm ? 0x0fff : 0x0ffe)) bap.offset |= bapError;
            if (!Window(bap.select) && (bap.select < firstConfigRid || bap.select >= pastConfigRid))
                bap.offset |= bapError;
            break;
        }
        case 0x28: softwareSupport[0] = value; break;
        case 0x2a: softwareSupport[1] = value; break;
        case 0x2c: softwareSupport[2] = value; break;
        case 0x32: interruptMask = value; break;
        case 0x34: Acknowledge(value); break;
        case 0x36: WriteBap(baps[0], value); break;
        case 0x38: WriteBap(baps[1], value); break;
    }
}

void Dcf660w::CompleteCommand(uint16_t command) {
    prismPrivacy::lab().Trace("prism-command", command & 0x3f);
    SetNetworkAvailable(networkAvailable);
    bool ok = true;
    const uint16_t code = command & 0x003f;
    switch (code) {
        case 0x00: InitializeFirmware(); break;
        case 0x01: case 0x02:
            ok = (command & 0x0700) == 0;  // Only MAC port zero.
            if (ok) {
                enabled = code == 1;
                EvaluateLink();
            }
            break;
        case 0x0a: ok = Allocate(params[0]); break;
        case 0x0b: ok = Transmit(params[0], command & 0x0100); break;
        case 0x11:
            if (params[0] == 0xf100) QueueInfo(0xf100, std::vector<uint8_t>(84));
            else if (params[0] == 0xf200) QueueInfo(0xf200, Words({uint16_t(associated ? 1 : 2)}));
            else if (Sychip() && (params[0] == 0xf101 || params[0] == 0xf104)) {
                const auto request = records.find(params[0] == 0xf101 ? 0xfce1 : 0xfce5);
                Scan(request == records.end() ? Words({0xffff, 0, 0}) : request->second, params[0]);
            } else ok = false;
            break;
        case 0x22: case 0x30: ok = Sychip(); break;
        case 0x21: ok = AccessRecord(params[0], command & 0x0100); break;
        default: ok = false; break;
    }
    status = code | (ok ? 0 : 0x7f00);
    events |= eventCommand;
    prismPrivacy::lab().Trace("prism-event", events);
}

bool Dcf660w::Allocate(uint16_t size) {
    if (size < minBufferSize || size > maxBufferSize || buffers.size() >= bufferCount) return false;
    uint16_t id = nextFid;
    if (variant == Variant::hermes) {
        id = firstFid;
        while (buffers.count(id)) ++id;
    }
    if (id >= firstFid + bufferCount) return false;
    nextFid = std::max<uint16_t>(nextFid, id + 1);
    allocations.push_back(id);
    buffers.emplace(id, std::vector<uint8_t>((size + 1) & ~1u));
    events |= eventAllocate;
    return true;
}

bool Dcf660w::AccessRecord(uint16_t id, bool write) {
    const bool extension = driver.Handles(id);
    if (write) {
        if (id < firstConfigRid || id >= pastConfigRid || id != recordId || recordWindow.size() < 4 ||
            Word(recordWindow, 2) != id || 2u * (1u + Word(recordWindow, 0)) != recordWindow.size())
            return false;
        if (extension) {
            if (id != 0xfcf4 && !StationAvailable()) return false;
            const auto& mac = records.at(0xfc01);
            const auto size = recordWindow.size() - 4;
            const auto* data = recordWindow.data() + 4;
            if (id == 0xfcf0 && (size < mac.size() || !std::equal(mac.begin(), mac.end(), data))) return false;
            const bool ok = driver.Write(id, data, size);
            recordWindow.clear();
            recordId = 0;
            EvaluateLink();
            return ok;
        }
        std::vector<uint8_t> value(recordWindow.begin() + 4, recordWindow.end());
        const auto current = records.find(id);
        if (Sychip() && (id == 0xfc02 || id == 0xfc04)) {
            // The Sony driver writes the length and used octets of its SSID.
            if (value.size() < 2 || value.size() > 34 || Word(value, 0) > value.size() - 2) return false;
            value.resize(34);
        }
        if (current != records.end() && value.size() != current->second.size()) return false;
        if (id == 0xfce5 && value.size() != 38) return false;
        if (driver.Handles(0xfcf0) && id == 0xfc01 && current != records.end() && value != current->second) driver.Reset();
        records[id] = std::move(value);
        if (id == 0xfce5 && variant != Variant::sychip) Scan(records[id]);
        if (driver.Handles(0xfcf0) || prismPrivacy::wep() ||
            (Sychip() && (id == 0xfc00 || id == 0xfc02 || id == 0xfc28 || id == 0xfc2a)))
            EvaluateLink();
        return true;
    }
    const auto bytes = extension ? driver.Read(id) : Record(id);
    // ELANE selects a writable record by reading it before its first write.
    if (bytes.empty() && (extension || variant != Variant::hermes || id < firstConfigRid || id >= pastConfigRid)) return false;
    recordWindow = Words({uint16_t(1 + bytes.size() / 2), id});
    recordWindow.insert(recordWindow.end(), bytes.begin(), bytes.end());
    recordId = id;
    return true;
}

std::vector<uint8_t>* Dcf660w::Window(uint16_t id) {
    if (id == recordId && !recordWindow.empty()) return &recordWindow;
    if (id == receiveFid && !receiveFrames.empty()) return &receiveFrames.front();
    if (id == infoFid && !infoFrames.empty()) return &infoFrames.front();
    const auto it = buffers.find(id);
    return it == buffers.end() ? nullptr : &it->second;
}

uint16_t Dcf660w::ReadBap(Bap& bap) {
    const auto* bytes = Window(bap.select);
    if (!bytes || size_t(bap.offset) + 2 > bytes->size()) {
        bap.offset |= bapError;
        return 0xffff;
    }
    const auto value = Word(*bytes, bap.offset);
    bap.offset += 2;
    return value;
}

void Dcf660w::WriteBap(Bap& bap, uint16_t value) {
    if (bap.offset & bapError) return;
    auto* bytes = Window(bap.select);
    if (bap.select >= firstConfigRid && bap.select < pastConfigRid) {
        if (bap.offset == 0) {
            recordId = bap.select;
            recordWindow.clear();
            bytes = &recordWindow;
        }
        if (bytes && size_t(bap.offset) + 2 <= maxRecordSize && bap.offset == bytes->size())
            bytes->resize(bap.offset + 2);
    } else if (bap.select == recordId || bap.select == infoFid || bap.select == receiveFid) {
        bap.offset |= bapError;
        return;
    }
    if (!bytes || size_t(bap.offset) + 2 > bytes->size()) {
        bap.offset |= bapError;
        return;
    }
    (*bytes)[bap.offset] = uint8_t(value);
    (*bytes)[bap.offset + 1] = uint8_t(value >> 8);
    bap.offset += 2;
}

void Dcf660w::Acknowledge(uint16_t mask) {
    const uint16_t pending = mask & events;
    events &= ~mask;
    if ((pending & eventReceive) && !receiveFrames.empty()) receiveFrames.pop_front();
    if ((pending & eventTransmit) && !transmissions.empty()) {
        const auto id = transmissions.front();
        transmissions.pop_front();
        if (variant == Variant::hermes) buffers.erase(id);
    }
    if ((pending & eventAllocate) && !allocations.empty()) allocations.pop_front();
    if ((pending & eventInfo) && !infoFrames.empty()) infoFrames.pop_front();
    if (!receiveFrames.empty()) events |= eventReceive;
    if (!transmissions.empty()) events |= eventTransmit;
    if (!allocations.empty()) events |= eventAllocate;
    if (!infoFrames.empty()) events |= eventInfo;
}

void Dcf660w::SetNetworkAvailable(bool available) {
    if (networkAvailable == available && generation == prismPrivacy::lab().generation) return;
    driver.Reset();
    generation = prismPrivacy::lab().generation;
    networkAvailable = available;
    EvaluateLink();
}

bool Dcf660w::StationAvailable() const {
    const auto& desired = records.at(0xfc02);
    const auto name = Ssid(desired, 0);
    const bool nameMatches = Word(desired, 0) == 0 || name == WifiAccessPoint::ssid;
    return enabled && networkAvailable && nameMatches && prismPrivacy::available() &&
           Word(records.at(0xfc00), 0) == stationPort;
}

void Dcf660w::EvaluateLink() {
    const auto privacy = records.find(0xfc28);
    const bool encrypted = Sychip() && privacy != records.end() &&
                           privacy->second.size() == 2 && (Word(privacy->second, 0) & 1);
    const auto auth = Word(records.at(0xfc2a), 0);
    const bool station = StationAvailable();
    if (!station) driver.Reset();
    bool accepted;
    if (driver.Handles(0xfcf0))
        accepted = driver.Ready();
    else if (prismPrivacy::wep())
        accepted = (auth & 3) && prismPrivacy::matches(records, variant == Variant::hermes);
    else
        accepted = prismPrivacy::lab().mode == "open" && !encrypted && auth == openAuthentication &&
                   (variant != Variant::hermes || !Word(records.at(0xfc20), 0));
    const bool linked = station && accepted;
    if (linked && !associated && Sychip()) {
        if (!associationDelay) associationDelay = sychipAssociationNs;
        return;
    }
    associationDelay = 0;
    if (associated == linked) return;
    prismPrivacy::lab().Trace("prism-link", linked);
    associated = linked;
    if (!linked) {
        receiveFrames.clear();
        events &= ~eventReceive;
    }
    QueueInfo(0xf200, Words({uint16_t(linked ? 1 : 2)}));
}

bool Dcf660w::Advance(uint64_t elapsedNs) {
    SetNetworkAvailable(networkAvailable);
    if (!associationDelay) return false;
    if (elapsedNs < associationDelay) {
        associationDelay -= uint32_t(elapsedNs);
        return false;
    }
    associationDelay = 0;
    associated = true;
    QueueInfo(0xf200, Words({1}));
    return true;
}

void Dcf660w::QueueInfo(uint16_t type, const std::vector<uint8_t>& body) {
    if (infoFrames.size() >= maxInfoQueue) return;
    auto frame = Words({uint16_t(1 + body.size() / 2), type});
    frame.insert(frame.end(), body.begin(), body.end());
    infoFrames.push_back(std::move(frame));
    events |= eventInfo;
}

void Dcf660w::Scan(const std::vector<uint8_t>& request, uint16_t resultType) {
    const bool hit = request.size() >= 2 && enabled && networkAvailable && prismPrivacy::available() &&
                     (Word(request, 0) & (1u << (prismPrivacy::channel() - 1))) &&
                     (request.size() < 6 || Word(request, 4) == 0 || Ssid(request, 4) == WifiAccessPoint::ssid);
    std::vector<uint8_t> body;
    if (resultType == 0xf101) body = Words({0, 1});  // Reserved word and scan reason.
    if (resultType == 0xf103) body = Words({uint16_t(hit), 0});
    if (hit) {
        AppendWord(body, prismPrivacy::channel());
        AppendWord(body, 27);
        AppendWord(body, prismPrivacy::signal(80));
        body.insert(body.end(), std::begin(WifiAccessPoint::bssid), std::end(WifiAccessPoint::bssid));
        body.back() ^= prismPrivacy::lab().ap;
        AppendWord(body, 100);
        AppendWord(body, prismPrivacy::capabilities());
        const auto name = FrondSsid();
        body.insert(body.end(), name.begin(), name.end());
        const uint8_t rates[10] = {0x82, 0x84, 0x0b, 0x16};
        body.insert(body.end(), std::begin(rates), std::end(rates));
        AppendWord(body, 2);  // Probe response at 1 Mbps, measured in 500 kbit/s units.
        if (resultType != 0xf101) AppendWord(body, 0);  // No ATIM window.
        if (resultType == 0xf104) body.resize(68);     // SyChip's scan result stride.
    }
    QueueInfo(resultType, body);
}

std::vector<uint8_t> Dcf660w::Record(uint16_t id) const {
    switch (id) {
        case 0xfd4f: return prismPrivacy::wep() ? Words({1}) : records.at(id);
        case 0xfd40: return Words({!enabled ? firmwareDisabled : associated ? firmwareAssociated : firmwareListening});
        case 0xfd41: return associated ? FrondSsid() : std::vector<uint8_t>(34);
        case 0xfd42:
            if (associated) {
                std::vector<uint8_t> address(std::begin(WifiAccessPoint::bssid), std::end(WifiAccessPoint::bssid));
                address.back() ^= prismPrivacy::lab().ap;
                return address;
            }
            return std::vector<uint8_t>(6);
        case 0xfd43: return associated ? Words({53, prismPrivacy::signal(80), 27}) : std::vector<uint8_t>(6);
        case 0xfd44: return Words({uint16_t(associated ? 8 : 0)});
        case 0xfdc1: return Words({uint16_t(associated ? prismPrivacy::channel() : 0)});
        default: {
            const auto it = records.find(id);
            return it == records.end() ? std::vector<uint8_t>{} : it->second;
        }
    }
}

bool Dcf660w::Transmit(uint16_t id, bool reclaim) {
    const auto it = buffers.find(id);
    if (!Associated() || it == buffers.end() || transmissions.size() >= bufferCount ||
        (reclaim && allocations.size() >= bufferCount)) return false;
    const auto& configuredMac = records.at(0xfc01);
    std::array<uint8_t, 6> mac{};
    std::copy_n(configuredMac.begin(), mac.size(), mac.begin());
    std::vector<uint8_t> frame;
    if (variant == Variant::hermes) {
        const auto& bytes = it->second;
        const unsigned header = palmPrismFrame::descriptorSize;
        if (bytes.size() < header + 8 || reclaim ||
            std::find(allocations.begin(), allocations.end(), id) != allocations.end() ||
            std::find(transmissions.begin(), transmissions.end(), id) != transmissions.end()) return false;
        const unsigned payload = (unsigned(bytes[58]) << 8) | bytes[59];
        if (payload < 8 || payload > 1508 || header + payload > bytes.size() ||
            !std::equal(palmPrismFrame::snap.begin(), palmPrismFrame::snap.end(), bytes.begin() + header)) return false;
        frame.assign(bytes.begin() + 46, bytes.begin() + 58);
        frame.insert(frame.end(), bytes.begin() + header + palmPrismFrame::snap.size(),
                     bytes.begin() + header + payload);
    } else {
        frame = palmPrismFrame::Transmit(it->second, mac, Sychip());
        if (frame.empty()) return false;
    }
    // Palm's driver leaves bit 1 of the frame's control word clear, so the card sends no transmit report.
    if (variant != Variant::palm || (Word(it->second, 0x0c) & 2)) {
        transmissions.push_back(id);
        events |= eventTransmit;
    }
    if (reclaim) {
        allocations.push_back(id);
        events |= eventAllocate;
    }
    if (transmitFrame && !prismPrivacy::lab().Drop()) transmitFrame(frame);
    return true;
}

bool Dcf660w::ReceiveFrame(const std::vector<uint8_t>& frame) {
    SetNetworkAvailable(networkAvailable);
    if (!Associated() || frame.size() < 14 || receiveFrames.size() >= maxReceiveQueue || prismPrivacy::lab().Drop()) return false;
    if (!(frame[0] & 1) && !std::equal(frame.begin(), frame.begin() + 6, records.at(0xfc01).begin()))
        return false;
    std::array<uint8_t, 6> bssid{};
    std::copy_n(WifiAccessPoint::bssid, bssid.size(), bssid.begin());
    bssid.back() ^= prismPrivacy::lab().ap;
    auto descriptor = palmPrismFrame::Receive(frame, bssid);
    if (descriptor.empty()) return false;
    receiveFrames.push_back(std::move(descriptor));
    events |= eventReceive;
    return true;
}

namespace {
constexpr uint16_t snapshotVersion = 1;

template <class Archive>
void TransferRecords(Archive& state, std::map<uint16_t, std::vector<uint8_t>>& entries,
                     unsigned limit, unsigned maxBytes) {
    auto count = uint16_t(entries.size());
    state.Do16(count).Require(count <= limit, "Prism record count");
    if constexpr (Archive::loading) {
        entries.clear();
        for (unsigned index = 0; state.ok() && index < count; ++index) {
            uint16_t id = 0;
            std::vector<uint8_t> bytes;
            state.Do16(id).DoVector(bytes, maxBytes);
            if (state.ok()) state.Require(entries.emplace(id, std::move(bytes)).second, "Duplicate Prism record");
        }
    } else {
        for (auto& [key, bytes] : entries) {
            uint16_t id = key;
            state.Do16(id).DoVector(bytes, maxBytes);
        }
    }
}

template <class Archive, class Item>
void TransferQueue(Archive& state, std::deque<Item>& queue, unsigned limit, unsigned maxBytes = 0) {
    auto count = uint16_t(queue.size());
    state.Do16(count).Require(count <= limit, "Prism queue length");
    if (!state.ok()) return;
    if constexpr (Archive::loading) queue.resize(count);
    for (auto& item : queue) {
        if constexpr (std::is_same_v<Item, uint16_t>) state.Do16(item);
        else state.DoVector(item, maxBytes);
    }
}
}  // namespace

template <class Archive>
void Dcf660w::Transfer(Archive& state) {
    uint16_t version = Sychip() ? 2 : snapshotVersion;
    if (Sychip())
        state.Do16(version).Require(version == 1 || version == 2, "SyChip Prism state version");
    else
        state.Fixed16(version);
    // The guest can save halfway through writing a driver key.
    const bool omit = !Archive::loading && driver.Handles(recordId);
    uint16_t emptyId = 0;
    std::vector<uint8_t> emptyWindow;
    state.Do8(option).DoBool(enabled).DoBool(associated).DoBool(networkAvailable)
        .Do16(status).Do16(events).Do16(interruptMask).Do16(nextFid).Do16(omit ? emptyId : recordId)
        .DoBuffer16(params.data(), params.size()).DoBuffer16(softwareSupport.data(), softwareSupport.size());
    for (auto& bap : baps) state.Do16(bap.select).Do16(bap.offset);
    state.DoVector(omit ? emptyWindow : recordWindow, maxRecordSize);
    TransferRecords(state, buffers, bufferCount, maxBufferSize);
    TransferRecords(state, records, 272, maxRecordSize);
    TransferQueue(state, allocations, bufferCount);
    TransferQueue(state, transmissions, bufferCount);
    TransferQueue(state, receiveFrames, maxReceiveQueue, maxReceiveBytes);
    TransferQueue(state, infoFrames, maxInfoQueue, maxInfoBytes);
    if (version >= 2) state.Do32(associationDelay);
}

std::vector<uint8_t> Dcf660w::Save() {
    std::vector<uint8_t> bytes;
    StateWriter writer(bytes);
    Transfer(writer);
    return bytes;
}

bool Dcf660w::Load(const uint8_t* bytes, size_t size) {
    if (!bytes || size > maxSnapshotBytes) return false;
    Dcf660w candidate(variant);
    const auto defaults = candidate.records;
    StateReader reader(bytes, size);
    candidate.Transfer(reader);
    if (!reader.complete()) return false;

    const uint16_t expectedEvents = (candidate.allocations.empty() ? 0 : eventAllocate) |
                                    (candidate.transmissions.empty() ? 0 : eventTransmit) |
                                    (candidate.receiveFrames.empty() ? 0 : eventReceive) |
                                    (candidate.infoFrames.empty() ? 0 : eventInfo);
    if ((candidate.events & queuedEvents) != expectedEvents ||
        (candidate.events & ~(queuedEvents | eventCommand)) || (candidate.status & ~0x7f3f) ||
        (candidate.associated && (!candidate.enabled || !candidate.networkAvailable)) ||
        (!candidate.associated && !candidate.receiveFrames.empty()) ||
        candidate.associationDelay > sychipAssociationNs ||
        (candidate.associationDelay && (candidate.associated || !candidate.enabled || !candidate.networkAvailable)) ||
        candidate.nextFid < firstFid || candidate.nextFid > firstFid + bufferCount ||
        (variant != Variant::hermes && candidate.buffers.size() != unsigned(candidate.nextFid - firstFid)) ||
        (candidate.recordId == 0) != candidate.recordWindow.empty() ||
        (candidate.recordId && (candidate.recordId < firstConfigRid || candidate.recordId > 0xfdff)) ||
        (candidate.recordWindow.size() & 1)) return false;

    for (const auto& bap : candidate.baps)
        if (bap.offset & ~(bapError | 0x0ffe)) return false;
    for (const auto& [id, value] : candidate.buffers)
        if (id < firstFid || id >= candidate.nextFid || value.size() < minBufferSize || (value.size() & 1)) return false;
    for (const auto id : candidate.allocations)
        if (!candidate.buffers.count(id)) return false;
    for (const auto id : candidate.transmissions)
        if (!candidate.buffers.count(id)) return false;
    for (const auto& [id, value] : defaults) {
        const auto it = candidate.records.find(id);
        if (it == candidate.records.end() || it->second.size() != value.size() ||
            (id >= pastConfigRid && it->second != value)) return false;
    }
    for (const auto& [id, value] : candidate.records)
        if (id < firstConfigRid || (id >= pastConfigRid && !defaults.count(id)) || (value.size() & 1)) return false;
    for (const auto& frame : candidate.receiveFrames)
        if (frame.size() < palmPrismFrame::descriptorSize + 8 || (frame.size() & 1)) return false;
    for (const auto& frame : candidate.infoFrames)
        if (frame.size() < 4 || 2u * (1u + Word(frame, 0)) != frame.size()) return false;

    // Startup can select a different access point before the first radio poll.
    candidate.generation = prismPrivacy::lab().generation;
    const bool hadLink = candidate.associated;
    if (hadLink || candidate.associationDelay) candidate.EvaluateLink();
    if (hadLink && !candidate.associated) {
        auto& info = candidate.infoFrames;
        info.erase(std::remove_if(info.begin(), info.end(), [](const auto& packet) {
            return packet.size() >= 6 && Word(packet, 2) == 0xf200 && Word(packet, 4) == 1;
        }), info.end());
        if (info.empty()) candidate.events &= ~eventInfo;
    }
    candidate.transmitFrame = std::move(transmitFrame);
    *this = std::move(candidate);
    return true;
}
