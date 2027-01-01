#include "hhe_bcm_cf.h"

#include <algorithm>

#include "CPCrc.h"
#include "machine_state_archive.h"

namespace {
constexpr unsigned sbAddress0 = 0x397;
constexpr unsigned sbAddress1 = sbAddress0 + 1;
constexpr unsigned sbAddress2 = sbAddress0 + 2;
constexpr unsigned memorySegment = sbAddress0 + 3;
constexpr unsigned configRegister = 0x1e0;
constexpr unsigned attributeBytes = 0x800;
constexpr unsigned windowBytes = 0x800;
constexpr uint16_t coreIds[] = {0x800, 0x812, 0x80d, 0x804};
constexpr uint8_t coreRevisions[] = {6, 5, 3, 3};
constexpr unsigned d11 = 1;
constexpr unsigned macControl = 0x120, irqStatus = 0x128, irqMask = 0x12c;
constexpr unsigned objectAddress = 0x160, objectData = 0x164;
constexpr unsigned phyVersion = 0x3e0, radioAddress = 0x3f6, radioDataHigh = 0x3f8;
constexpr unsigned phyAddress = 0x3fc, phyData = 0x3fe;
constexpr uint32_t macEnabled = 1, psmRun = 2, psmJump = 4;
constexpr uint32_t macSuspended = 1;
constexpr uint32_t incrementWrite = 0x01000000;
constexpr uint32_t incrementRead = 0x02000000;
constexpr uint32_t radioId = 0x1205117f;
constexpr unsigned txStatus0 = 0x170, txStatus1 = 0x174;
constexpr unsigned pioBase = 0x300, pioEnd = 0x340, channelReg = 0x3f0;
constexpr unsigned txControl = 0, txData = 2, txBufSize = 4, rxControl = 8, rxData = 10;
constexpr unsigned txHeaderBytes = 0x52, txCookieOffset = 0x30, rxHeaderBytes = 0x14;
constexpr uint32_t irqDma = 0x8000, irqTxStatus = 0x20000000, rxDone = 0x10000;
constexpr uint16_t txLow = 1, txHigh = 2, txComplete = 4, txInit = 8;
constexpr uint16_t rxAvailable = 1, rxDataReady = 2;
constexpr size_t packetLimit = 2400, queueLimit = 32;
constexpr std::array<uint16_t, 14> channelCodes{12, 17, 22, 27, 32, 37, 42, 47, 52, 57, 62, 67, 72, 84};

// PC Card tuples required by CFLib and the Broadcom board-variable parser.
constexpr uint8_t cis[] = {
    0x01, 0x03, 0xdb, 0x01, 0xff,
    0x15, 0x14, 0x05, 0x00, 'B', 'r', 'o', 'a', 'd', 'c', 'o', 'm', 0,
    '8', '0', '2', '.', '1', '1', 'b', 0, 0xff,
    0x20, 0x04, 0xd0, 0x02, 0x42, 0x04,
    0x21, 0x02, 0x06, 0x00,
    0x22, 0x08, 0x04, 0x06, 0x02, 0x46, 0x52, 0, 0, 0x02,
    0x80, 0x07, 1, 0xe4, 0x14, 0x07, 0x43, 0, 0,
    0x80, 0x02, 2, 0x01,   // Board revision.
    0x80, 0x02, 6, 0x01,   // One 2.4 GHz antenna.
    0x1a, 0x05, 0x01, 0x01, 0xc0, 0x03, 0x03,
    0x1b, 0x09, 0xc1, 0x41, 0x19, 1, 0xb5, 0xe7, 0x40, 0x47, 0x20,
    0x14, 0x00,
    0xff,
};

bool validWidth(uint32_t offset, unsigned width, unsigned limit) {
    return (width == 1 || width == 2 || width == 4) && offset < limit &&
           width <= limit - offset && !(offset & (width - 1));
}
}

HheBcmCf::HheBcmCf() {
    bindAccessPoint();
    reset();
}

void HheBcmCf::bindAccessPoint() {
    ap.toStation = [this](const uint8_t* frame, size_t size, unsigned rxChannel, uint64_t) {
        return queueRx(frame, size, rxChannel);
    };
    ap.ethernetOut = [this](const uint8_t* frame, size_t size) {
        if (transmit) transmit(Frame(frame, frame + size));
    };
}

void HheBcmCf::setNetworkAvailable(bool on) {
    if (networkAvailable == on) return;
    networkAvailable = on;
    if (receiving()) ap.tuned(channel, now);
    if (!on) {
        ap.reset();
        rxFifo.clear();
        rxReady = false;
        rxPosition = 0;
        cores[d11][0x20 / 4] &= ~rxDone;
        cores[d11][irqStatus / 4] &= ~irqDma;
    }
}

void HheBcmCf::setPowered(bool on) {
    if (on == powered) return;
    reset();
    powered = on;
}

void HheBcmCf::reset() {
    configuration = {};
    configuration[sbAddress2 - configStart] = 0x18;
    cores = {};
    for (unsigned core = 0; core < coreCount; ++core) {
        cores[core][0xffc / 4] = 0x42430000 | (coreIds[core] << 4) | coreRevisions[core];
        cores[core][0xf98 / 4] = 0x10000;
        cores[core][0xfb0 / 4] = 0x18000000 | (core << 12) | 0xb00;
    }
    cores[0][0] = 0x04014317;
    cores[d11][phyVersion / 4] = 0x2102;
    objectRam = {};
    phy = {};
    radio = {};
    psmStarted = false;
    maskHalfWritten = false;
    now = 0;
    channel = 0;
    ap.reset();
    txFifos = {};
    rxFifo.clear();
    txStatus.clear();
    rxPosition = 0;
    rxReady = false;
}

unsigned HheBcmCf::selectedCore() const {
    return (configuration[sbAddress0 - configStart] & 0xf) |
           (unsigned(configuration[sbAddress1 - configStart]) << 4) |
           (unsigned(configuration[sbAddress2 - configStart] ^ 0x18) << 12);
}

uint8_t HheBcmCf::readAttribute(uint32_t offset) const {
    if (offset & 1) return 0xff;
    const unsigned index = offset / 2;
    if (index < sizeof(cis)) return cis[index];
    if (index >= configStart && index < configStart + configuration.size())
        return configuration[index - configStart];
    return 0xff;
}

void HheBcmCf::writeAttribute(uint32_t offset, uint8_t value) {
    if (offset & 1) return;
    const unsigned index = offset / 2;
    if (index == configRegister && (value & 0x80)) reset();
    if (index >= configStart && index < configStart + configuration.size())
        configuration[index - configStart] = value;
}

bool HheBcmCf::attribute(uint32_t offset, unsigned width, bool write, uint32_t& value) {
    if (!validWidth(offset, width, attributeBytes)) return false;
    if (!powered) {
        if (!write) value = UINT32_MAX;
        return true;
    }
    if (!write) value = 0;
    for (unsigned byte = 0; byte < width; ++byte) {
        if (write) writeAttribute(offset + byte, uint8_t(value >> (8 * byte)));
        else value |= uint32_t(readAttribute(offset + byte)) << (8 * byte);
    }
    return true;
}

bool HheBcmCf::access(uint32_t offset, unsigned width, bool write, uint32_t& value) {
    if (!validWidth(offset, width, windowBytes)) return false;
    const unsigned core = selectedCore();
    if (!powered || core >= coreCount) {
        if (!write) value = UINT32_MAX;
        return true;
    }
    offset |= (configuration[memorySegment - configStart] & 1) * windowBytes;
    // The legacy 16-bit CFP start registers alias the D11 32-bit TSF register.
    if (core == d11 && offset >= 0x604 && offset < 0x608) offset -= 0x604 - 0x18c;
    if (write) writeCore(core, offset, width, value);
    else value = readCore(core, offset, width);
    return true;
}

bool HheBcmCf::irq() const {
    return powered && !maskHalfWritten && (cores[d11][irqStatus / 4] & cores[d11][irqMask / 4]);
}

uint32_t* HheBcmCf::objectWord() {
    const uint32_t address = cores[d11][objectAddress / 4];
    const unsigned bank = (address >> 16) & 0xf;
    const unsigned index = address & 0xffff;
    if (bank >= objectRam.size() || index >= objectRam[bank].size()) return nullptr;
    return &objectRam[bank][index];
}

uint32_t HheBcmCf::readCore(unsigned core, unsigned offset, unsigned width) {
    auto& regs = cores[core];
    const unsigned address = offset & ~3u;
    const unsigned shift = (offset & 3) * 8;
    const uint32_t mask = UINT32_MAX >> ((4 - width) * 8);
    uint32_t value = regs[address / 4];
    if (core == d11) {
        if (width == 2 && offset >= pioBase && offset < pioEnd)
            return readPio((offset - pioBase) / 0x10, offset & 0xf);
        if (address == txStatus0 && (width == 4 || (width == 2 && !(offset & 1)))) {
            // A status goes with its high half, so a driver that reads halves reads the low one first.
            if (txStatus.empty()) return 0;
            const uint32_t status = (uint32_t(txStatus.front()) << 16) | 0x13;
            if (offset + width == txStatus0 + 4) txStatus.pop_front();
            return (status >> shift) & mask;
        }
        if (offset == txStatus1 && width == 4) return 0;
        if (offset == 0x180 && width == 4) return uint32_t(now / 1000);
        if (offset == 0x184 && width == 4) return uint32_t((now / 1000) >> 32);
        if (address == objectData) {
            const auto* word = objectWord();
            value = word ? *word : 0;
            if (regs[objectAddress / 4] & incrementRead) ++regs[objectAddress / 4];
        } else if (offset == phyData) {
            return phy[regs[phyAddress / 4] & (phy.size() - 1)];
        } else if (address == radioDataHigh) {
            const auto index = (regs[radioAddress / 4] >> 16) & 0x7f;
            value = index ? uint32_t(radio[index]) << 16 : (radioId << 16) | (radioId >> 16);
        }
    }
    return (value >> shift) & mask;
}

void HheBcmCf::writeCore(unsigned core, unsigned offset, unsigned width, uint32_t value) {
    auto& regs = cores[core];
    const unsigned address = offset & ~3u;
    const unsigned shift = (offset & 3) * 8;
    const uint32_t mask = (UINT32_MAX >> ((4 - width) * 8)) << shift;
    auto& reg = regs[address / 4];
    const auto merge = [value, mask, shift](uint32_t previous) {
        return (previous & ~mask) | ((value << shift) & mask);
    };
    if (core == d11) {
        if (width == 2 && offset >= pioBase && offset < pioEnd) {
            writePio((offset - pioBase) / 0x10, offset & 0xf, uint16_t(value));
            return;
        }
        if (offset == channelReg && width == 2) tune(uint16_t(value));
        if (address == irqStatus || (address >= 0x20 && address < 0x50 && !(address & 4))) {
            reg &= ~((value << shift) & mask);
            return;
        }
        // ASSUMPTION "BCM CF interrupt mask": a mask written in halves counts from its second one, the high half. The
        // drivers write it with interrupts on, and an interrupt between the halves would leave the low one off.
        if (address == irqMask) maskHalfWritten = width == 2 && offset == irqMask;
        if (address == objectData) {
            if (auto* word = objectWord()) *word = merge(*word);
            if (regs[objectAddress / 4] & incrementWrite) ++regs[objectAddress / 4];
            return;
        }
        if (offset == phyData) {
            auto& entry = phy[regs[phyAddress / 4] & (phy.size() - 1)];
            entry = (value & 0xffff);
            return;
        }
        if (offset == radioDataHigh + 2) {
            const auto index = (regs[radioAddress / 4] >> 16) & 0x7f;
            radio[index] = value;
            return;
        }
        if (address == macControl) {
            const uint32_t next = merge(reg);
            if ((next & psmRun) && !(next & psmJump) && !psmStarted) {
                psmStarted = true;
                regs[irqStatus / 4] |= macSuspended;
            } else if (!(next & psmRun)) psmStarted = false;
            if ((reg & macEnabled) && !(next & macEnabled)) regs[irqStatus / 4] |= macSuspended;
            const bool wasListening = receiving();
            reg = next;
            if (!wasListening && receiving()) ap.tuned(channel, now);
            return;
        }
    }
    reg = merge(reg);
}

bool HheBcmCf::receiving() const {
    return powered && networkAvailable && (cores[d11][macControl / 4] & macEnabled);
}

bool HheBcmCf::advance(uint64_t elapsedNs) {
    if (!powered) return false;
    const bool previousIrq = irq();
    now += elapsedNs;
    if (networkAvailable) ap.advance(now, receiving() && channel == WifiAccessPoint::channelNumber());
    return irq() != previousIrq;
}

uint64_t HheBcmCf::idleAdvanceLimitNs() const {
    if (!powered || !networkAvailable) return UINT64_MAX;
    const auto at = ap.nextEvent(receiving() && channel == WifiAccessPoint::channelNumber());
    return at == UINT64_MAX ? at : (at > now ? at - now : 1);
}

bool HheBcmCf::receive(const Frame& ethernet) {
    if (!linkUp() || ethernet.size() < 14 || ethernet.size() > 1518) return false;
    ap.ethernetIn(ethernet.data(), ethernet.size(), now);
    ap.advance(now, false);
    return true;
}

void HheBcmCf::tune(uint16_t code) {
    const auto* entry = std::find(channelCodes.begin(), channelCodes.end(), code);
    const uint8_t next = entry == channelCodes.end() ? 0 : (entry - channelCodes.begin() + 1);
    if (channel == next) return;
    channel = next;
    if (receiving()) ap.tuned(channel, now);
}

void HheBcmCf::markRx() {
    cores[d11][0x20 / 4] |= rxDone;
    cores[d11][irqStatus / 4] |= irqDma;
}

bool HheBcmCf::queueRx(const uint8_t* frame, size_t size, unsigned rxChannel) {
    if (!receiving() || channel != rxChannel || size > packetLimit - rxHeaderBytes - 10 ||
        rxFifo.size() >= queueLimit) return false;
    Frame packet(rxHeaderBytes + 6);
    const auto put16 = [&packet](unsigned at, uint16_t value) {
        packet[at] = value;
        packet[at + 1] = value >> 8;
    };
    put16(0, uint16_t(size + 10)); // PLCP, frame and FCS.
    packet[6] = std::max(0, 88 + frondNet::WifiLab::Current().signal);              // RSSI on the virtual link.
    put16(14, uint16_t(now / 1000));
    put16(16, uint16_t((channel << 3) | 1));
    packet[rxHeaderBytes] = 0x0a; // 1 Mbps CCK PLCP.
    put16(rxHeaderBytes + 2, uint16_t((size + 4) * 8));
    packet.insert(packet.end(), frame, frame + size);
    const auto fcs = crc::CRC32(frame, size);
    for (unsigned byte = 0; byte < 4; ++byte) packet.push_back(uint8_t(fcs >> (8 * byte)));
    rxFifo.push_back(std::move(packet));
    markRx();
    return true;
}

uint16_t HheBcmCf::readPio(unsigned fifo, unsigned reg) {
    if (reg == txBufSize) return 4096;
    if (reg == txControl)
        return uint16_t(cores[d11][(pioBase + fifo * 0x10) / 4]);
    if (fifo != 0 || rxFifo.empty()) return 0;
    if (reg == rxControl) return rxReady ? rxDataReady : rxAvailable;
    if (reg != rxData || !rxReady) return 0;
    const auto& packet = rxFifo.front();
    uint16_t value = packet[rxPosition++];
    if (rxPosition < packet.size()) value |= uint16_t(packet[rxPosition++]) << 8;
    if (rxPosition == packet.size()) {
        rxFifo.pop_front();
        rxReady = false;
        rxPosition = 0;
        if (!rxFifo.empty()) markRx();
    }
    return value;
}

void HheBcmCf::writePio(unsigned fifo, unsigned reg, uint16_t value) {
    auto& control = cores[d11][(pioBase + fifo * 0x10) / 4];
    auto& packet = txFifos[fifo];
    if (reg == txControl) {
        control = value;
        if (value & txInit) packet.clear();
        if (value & txComplete) {
            transmitPacket(packet);
            packet.clear();
        }
    } else if (reg == txData && packet.size() <= packetLimit - 2) {
        if (control & txLow) packet.push_back(uint8_t(value));
        if (control & txHigh) packet.push_back(uint8_t(value >> 8));
    } else if (reg == rxControl && fifo == 0 && !rxFifo.empty()) {
        if (value & rxDataReady) {
            rxFifo.pop_front();
            rxReady = false;
            rxPosition = 0;
            if (!rxFifo.empty()) markRx();
        } else if (value & rxAvailable) rxReady = true;
    }
}

void HheBcmCf::transmitPacket(const Frame& packet) {
    if (packet.size() < txHeaderBytes + 10) return;
    if (txStatus.size() < queueLimit) {
        txStatus.push_back(uint16_t(packet[txCookieOffset] | (packet[txCookieOffset + 1] << 8)));
        frondNet::WifiLab::Current().Trace("Broadcom IRQ", irqTxStatus);
        cores[d11][irqStatus / 4] |= irqTxStatus;
    }
    if (receiving()) ap.stationFrame(packet.data() + txHeaderBytes, packet.size() - txHeaderBytes, channel, now);
}

template <class State>
void HheBcmCf::state(State& archive) {
    uint16_t version = 5;
    archive.Do16(version).Require(version >= 3 && version <= 5, "BCM CF state version")
        .DoBool(powered).DoBuffer(configuration.data(), configuration.size());
    for (auto& core : cores) archive.DoBuffer32(core.data(), core.size());
    for (auto& bank : objectRam) archive.DoBuffer32(bank.data(), bank.size());
    archive.DoBuffer16(phy.data(), phy.size()).DoBuffer16(radio.data(), radio.size()).DoBool(psmStarted)
        .Do64(now).Do8(channel).Do16(rxPosition).DoBool(rxReady);
    ap.state(archive);
    for (auto& packet : txFifos) archive.DoVector(packet, packetLimit);
    uint8_t queuedRx = rxFifo.size(), queuedTx = txStatus.size();
    archive.Do8(queuedRx).Do8(queuedTx)
        .Require(queuedRx <= queueLimit && queuedTx <= queueLimit, "BCM CF queue length");
    if (!archive.ok()) return;
    rxFifo.resize(queuedRx);
    txStatus.resize(queuedTx);
    for (auto& packet : rxFifo) {
        archive.DoVector(packet, packetLimit).Require(!packet.empty(), "BCM CF received packet");
    }
    for (auto& cookie : txStatus) archive.Do16(cookie);
    archive.Require((rxReady ? !rxFifo.empty() && rxPosition < rxFifo.front().size() : !rxPosition) &&
                    channel <= channelCodes.size(), "BCM CF packet position");
    if (version >= 4) archive.DoBool(networkAvailable);
    else if (archive.ok()) networkAvailable = networkAvailable || ap.associated() ||
        !rxFifo.empty() || ap.nextEvent(false) != UINT64_MAX;
    if (version >= 5) archive.DoBool(maskHalfWritten);
}

std::vector<uint8_t> HheBcmCf::save() {
    std::vector<uint8_t> bytes;
    StateWriter archive(bytes);
    state(archive);
    return bytes;
}

bool HheBcmCf::load(const uint8_t* bytes, size_t size) {
    if (!bytes || size > maxSnapshotBytes) return false;
    HheBcmCf candidate;
    candidate.networkAvailable = networkAvailable;
    StateReader archive(bytes, size);
    candidate.state(archive);
    if (!archive.complete()) return false;
    candidate.transmit = std::move(transmit);
    *this = std::move(candidate);
    bindAccessPoint();
    return true;
}
