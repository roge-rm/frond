#include "libertas_gspi.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "LibertasFirmware.h"

using libertas::le16;
using libertas::le32;

LibertasGspi::LibertasGspi(Bus bus, Version version, std::function<uint64_t()> clock)
    : bus(bus), version(version), clock(std::move(clock)), trace(std::getenv("FROND_WIFI_TRACE") != nullptr) {}

void LibertasGspi::pins(bool powered, bool running, bool selected) {
    if ((powered && running) != chip.live) {
        if (security) security->Disconnect();
        chip = {};
        chip.live = powered && running;
        if (chip.live) {
            chip.delays = bus;
            reg(cardId) = 4;  // 88W8385
            raise(commandReady);
        }
        if (trace) std::fprintf(stderr, "WIFI chip %s\n", chip.live ? "on" : "off");
    }
    if (selected == chip.selected) return;
    chip.selected = selected;
    chip.transfer = Transfer::address;
    chip.clocked = 0;
}

// Each transfer is an address, high byte first and bit 15 set for a write, then the data in halfwords. A register's
// address moves on with each halfword, a port's doesn't.
uint8_t LibertasGspi::exchange(uint8_t out) {
    if (!chip.live || !chip.selected) return 0xff;
    const uint32_t at = chip.clocked++;
    if (chip.transfer == Transfer::read) return readByte(at);
    if (!(at & 1)) {
        chip.half = out;
        return 0xff;
    }
    const uint16_t value = uint16_t(chip.half << 8 | out);
    if (chip.transfer == Transfer::write) {
        writeHalf(value);
        return 0xff;
    }
    chip.address = value & 0x7fff;
    chip.transfer = value & 0x8000 ? Transfer::write : Transfer::read;
    if (value == (0x8000 | commandPort)) chip.command.clear();
    if (value == (0x8000 | dataPort)) chip.data.clear();
    chip.clocked = 0;
    return 0xff;
}

uint8_t LibertasGspi::readByte(uint32_t at) {
    const bool port = chip.address == commandPort || chip.address == dataPort;
    const uint32_t delay = 2 * (port ? chip.delays.portDelay : chip.delays.registerDelay);
    if (at < delay) return 0xff;
    at -= delay;
    if (!port) {
        const uint32_t half = chip.address / 2 + at / 2;
        if (half >= chip.registers.size()) return 0xff;
        return uint8_t(at & 1 ? chip.registers[half] : chip.registers[half] >> 8);
    }
    // The ports carry halfwords too, so the low byte of each is the later one on the bus.
    at ^= 1;
    static const std::vector<uint8_t> none;
    const auto& from = chip.address == commandPort ? chip.reply : chip.received.empty() ? none : chip.received.front();
    return at < from.size() ? from[at] : 0;
}

void LibertasGspi::writeHalf(uint16_t value) {
    if (chip.address == commandPort || chip.address == dataPort) {
        auto& to = chip.address == commandPort ? chip.command : chip.data;
        if (to.size() + 2 > maxTransfer) return;
        to.push_back(uint8_t(value));
        to.push_back(uint8_t(value >> 8));
        return;
    }
    const unsigned at = chip.address;
    chip.address += 2;
    if (at / 2 >= chip.registers.size() || at == cardId) return;
    if (at == hostStatus) {
        reg(hostStatus) &= value;
        return;
    }
    reg(at) = value;
    if (at == cardCause) hostDone(value);
    // The boot ROM takes a block as soon as its length is there.
    if (at == scratch1 && chip.phase == Phase::rom && value) raise(commandReady);
}

// The host says what it has finished with.
void LibertasGspi::hostDone(uint16_t cause) {
    if (chip.phase != Phase::firmware) {
        if (cause & 4) download();
        return;
    }
    if (cause & 4) takeCommand();
    if (cause & 1) send();
    if (cause & 2) {
        if (!chip.received.empty()) chip.received.pop_front();
        offerFrame();
    }
    if (cause & 0x10) raise(commandReady);
}

// The boot ROM takes the helper in blocks, a length of 0 ends it. The helper then asks for the firmware in pieces, a
// 16-byte header and the bytes it announces. None of it is run.
void LibertasGspi::download() {
    raise(commandReady);
    if (chip.phase == Phase::rom) {
        if (reg(scratch1)) return;
        chip.phase = Phase::helper;
        reg(scratch1) = 16;
        if (trace) std::fprintf(stderr, "WIFI helper loaded\n");
        return;
    }
    if (chip.header && chip.command.size() >= 16) {
        const uint32_t op = le32(chip.command, 0), length = le32(chip.command, 8);
        if (op == 4 && !length) {
            chip.phase = Phase::firmware;
            reg(scratch1) = 0;
            reg(scratch4) = reg(scratch4 + 2) = 0x8888;
            if (trace) std::fprintf(stderr, "WIFI firmware running\n");
        } else if (op == 1 && length && length <= maxTransfer - 2) {
            reg(scratch1) = uint16_t(length);
            chip.header = false;
        } else if (trace) {
            std::fprintf(stderr, "WIFI bad firmware header %u, %u bytes\n", op, length);
        }
    } else {
        reg(scratch1) = 16;
        chip.header = true;
    }
    chip.command.clear();
}

namespace {
// ASSUMPTION "Wi-Fi signal": strong and steady, -40 dBm: the signal over the noise in dB and the noise in -dBm.
constexpr uint8_t signalOverNoise = 50, noise = 90;

// Firmware 5 takes and gives scans in fixed fields where later ones have TLVs, with the signal strengths, the records'
// size and their count in front of the records.
std::vector<uint8_t> scan(const std::vector<uint8_t>& command, bool network, bool& associated, libertas::Security* security) {
    constexpr size_t type = 10, bssid = 11, ssid = 17, channels = 52, end = 66, header = 11;
    constexpr size_t strengths = 14, recordsSize = 30, recordCount = 32, records = 33;
    if (command.size() < end) return libertas::Reply(command, false, associated);
    std::vector<uint8_t> later(command.begin(), command.begin() + 8);
    later.push_back(command[type]);
    later.insert(later.end(), command.begin() + bssid, command.begin() + ssid);
    const auto name = command.begin() + ssid;
    const auto nameEnd = std::find(name, name + 32, 0);
    later.insert(later.end(), {0, 0, uint8_t(nameEnd - name), 0});
    later.insert(later.end(), name, nameEnd);
    std::vector<uint8_t> list;
    for (size_t i = channels; i < end && command[i]; ++i) list.insert(list.end(), {0, command[i], 0, 0, 0, 0, 0});
    later.insert(later.end(), {1, 1, uint8_t(list.size()), 0});
    later.insert(later.end(), list.begin(), list.end());

    const auto reply = libertas::Reply(later, network, associated, false, false, security);
    std::vector<uint8_t> out(reply.begin(), reply.begin() + 8);
    out.resize(records);
    out[strengths] = uint8_t(signalOverNoise - noise);
    if ((out[recordCount] = reply[10])) {
        // One record, without the strength that follows its address there.
        out.insert(out.end(), reply.begin() + header, reply.end());
        out.erase(out.begin() + records + 8);
        libertas::put16(out, records, le16(reply, header) - 1);
        libertas::put16(out, recordsSize, uint16_t(out.size() - records));
    }
    libertas::put16(out, 2, uint16_t(out.size()));
    return out;
}

// A received frame behind firmware 5's 16-byte descriptor.
// ASSUMPTION "Firmware 5 receive frames": Ethernet II as they are. The driver hands them on untouched and only takes
// the LLC/SNAP header off EAPOL ones.
std::vector<uint8_t> receiveFrame(const uint8_t* frame, size_t size) {
    std::vector<uint8_t> packet(16, 0);
    packet[0] = 1;  // Good.
    packet[2] = signalOverNoise;
    packet[6] = noise;
    libertas::put16(packet, 4, uint16_t(size));
    libertas::put16(packet, 8, uint16_t(packet.size()));
    packet.insert(packet.end(), frame, frame + size);
    return packet;
}
}  // namespace

void LibertasGspi::takeCommand() {
    const unsigned size = le16(chip.command, 2);
    if (size >= 8 && size <= chip.command.size()) {
        chip.command.resize(size);
        chip.running = chip.command;
        chip.answerAt = clock() + commandNs;
    } else if (trace) {
        std::fprintf(stderr, "WIFI bad command of %zu bytes\n", chip.command.size());
    }
    chip.command.clear();
}

void LibertasGspi::tick(uint64_t now) {
    if (chip.answerAt > now) return;
    chip.answerAt = UINT64_MAX;
    const auto command = std::move(chip.running);
    chip.running.clear();
    const auto size = unsigned(command.size());
    const unsigned id = le16(command, 0);
    if (trace && id != 0x5e) {
        std::fprintf(stderr, "WIFI command %04x, %u bytes:", id, size);
        for (unsigned i = 8; i < std::min(size, 72u); ++i) std::fprintf(stderr, " %02x", command[i]);
        std::fprintf(stderr, "\n");
    }
    const bool was = chip.associated;
    chip.reply = id == 6 ? scan(command, network, chip.associated, security)
                         : libertas::Reply(command, network, chip.associated, false, false, security);
    // The association reply ends in the length of the access point's IEs, none.
    if (le16(chip.reply, 0) == 0x8012) {
        chip.reply.resize(16);
        libertas::put16(chip.reply, 2, 16);
    }
    if (id == 3 && chip.reply.size() >= 30) std::copy(version.begin(), version.end(), chip.reply.begin() + 26);
    // RSSI: this moment's and the average.
    if (id == 0x1f && size >= 16) {
        for (unsigned at : {8, 12}) {
            libertas::put16(chip.reply, at, signalOverNoise);
            libertas::put16(chip.reply, at + 2, noise);
        }
    }
    // GSPI_BUS_CONFIG: the dummy clocks before a port's data and a register's, good from the next transfer. The host
    // clocks one halfword more than it asks for.
    if (id == 0x5a && size >= 16 && le16(command, 8) == 1)
        chip.delays = {uint16_t(le16(command, 14) / 16 + 1), uint16_t(le16(command, 12) / 16 + 1)};
    if (was && !chip.associated) chip.received.clear();
    reg(scratch2) = uint16_t(chip.reply.size());
    raise(replyReady);
}

// A frame for the network: a descriptor with the frame's offset and length in front.
void LibertasGspi::send() {
    const uint32_t offset = le32(chip.data, 8);
    const unsigned length = le16(chip.data, 12);
    if (trace) std::fprintf(stderr, "WIFI sent %u bytes\n", length);
    if (chip.associated && network && ethernetOut && offset >= 16 && length >= 14 && length <= 1518 &&
        offset <= chip.data.size() && length <= chip.data.size() - offset &&
        (!security || security->Send(chip.data.data() + offset, length)))
        ethernetOut(chip.data.data() + offset, length);
    chip.data.clear();
    raise(txReady);
}

void LibertasGspi::ethernetIn(const uint8_t* frame, size_t size) {
    if (!chip.live || !chip.associated || !network || size < 14 || size > 1518 || chip.received.size() >= maxQueue) return;
    if (security && !security->Receive(frame)) return;
    if (trace) std::fprintf(stderr, "WIFI received %zu bytes\n", size);
    chip.received.push_back(receiveFrame(frame, size));
    if (chip.received.size() == 1) offerFrame();
}

void LibertasGspi::pollSecurity(uint64_t now) {
    if (!security || !chip.associated) return;
    if (security->Lost(now)) {
        dropLink();
        return;
    }
    if (!security->Protected() || chip.received.size() >= maxQueue) return;
    const auto packet = security->Next();
    if (packet.empty()) return;
    chip.received.push_back(receiveFrame(packet.data(), packet.size()));
    if (chip.received.size() == 1) offerFrame();
}

// One frame at a time waits at the data port.
void LibertasGspi::offerFrame() {
    if (chip.received.empty()) return;
    reg(scratch1) = uint16_t(chip.received.front().size());
    raise(rxReady);
}

void LibertasGspi::dropLink() {
    chip.data.clear();
    chip.received.clear();
    reg(scratch1) = 0;
    reg(hostStatus) &= ~rxReady;
    const bool on = network;
    setNetwork(false);
    setNetwork(on);
}

void LibertasGspi::setNetwork(bool on) {
    network = on;
    if (on || !chip.associated) return;
    chip.associated = false;
    if (security) security->Disconnect();
    chip.received.clear();
    reg(scratch3) = 3;  // The link is lost.
    reg(scratch3 + 2) = 0;
    raise(eventReady);
}

bool LibertasGspi::stateValid() const {
    if (chip.phase > Phase::firmware || chip.transfer > Transfer::write) return false;
    if ((chip.answerAt != UINT64_MAX) != (chip.running.size() >= 8)) return false;
    if (chip.associated && !(chip.live && chip.phase == Phase::firmware)) return false;
    return std::all_of(chip.received.begin(), chip.received.end(), [](const auto& f) { return f.size() >= 16 + 14; });
}
