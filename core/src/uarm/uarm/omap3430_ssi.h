#ifndef UARM_OMAP3430_SSI_H
#define UARM_OMAP3430_SSI_H

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <initializer_list>
#include <utility>
#include <vector>

struct Omap2420SnapshotCodec;
struct Omap3430SnapshotCodec;

namespace omap3430 {

class Ssi {
public:
    static constexpr uint32_t base = 0x48058000;
    static constexpr unsigned size = 0x3c00;
    static constexpr unsigned cawakeGpio = 151, apeResetGpio = 72;

    explicit Ssi(uint64_t clocksPerMillisecond, bool trace = false)
        : wakeInterval(clocksPerMillisecond), trace(trace) {}

    struct E90Peer {
        uint32_t linkUpWord;
        void (*receive)(void*, const std::vector<uint8_t>&, uint64_t);
        void* context;
    };

    Ssi(uint64_t clocksPerMillisecond, E90Peer peer)
        : wakeInterval(clocksPerMillisecond), trace(false), e90(peer) {}

    bool queueE90(std::vector<uint8_t> packet) {
        if (!e90.linkUpWord || link != Link::active || packet.empty() ||
            packet.size() > maxPacketWords * 4 || pending.size() >= maxQueuedPackets)
            return false;
        packet.resize((packet.size() + 3) & ~size_t(3));
        pending.push_back(std::move(packet));
        startResponse();
        return true;
    }

    bool cawake() const { return remoteWake; }
    bool apeResetReleased() const { return powered; }

    void modemPins(bool enable, bool resetReleased, bool resetRequest, uint64_t now) {
        if (!resetReleased || (resetRequest && !resetRequested)) {
            powered = false;
            resetLink();
        } else if (!powered && enable) {
            powered = true;
            startBoot(now);
        }
        resetRequested = resetRequest;
    }
    bool portIrq() const { return (portStatus() & portEnable[0]) != 0; }
    bool port1Irq1() const { return (portStatus() & portEnable[1]) != 0; }
    bool dmaIrq() const { return (gddStatus & gddEnable) != 0; }
    uint64_t deadline() const { return nextWake; }

    void advance(uint64_t now) {
        if (now < nextWake) return;
        nextWake = UINT64_MAX;
        switch (link) {
            case Link::waiting:
                remoteWake = true;
                if (!e90.linkUpWord) {
                    controlRx.push_back(bootInfoReq | 1);
                    link = Link::bootRequest;
                }
                break;
            case Link::wakeTest:
                remoteWake = true;
                link = Link::wakeTestRaised;
                break;
            case Link::active:
                if (!pending.empty()) remoteWake = true;
                break;
            default: break;
        }
    }

    template <class RamAccess>
    bool access(unsigned offset, unsigned width, bool write, uint32_t& value, uint64_t now,
                const RamAccess& ramAccess) {
        if (offset >= 0x1800 && offset < 0x1a00)
            return dmaAccess(offset - 0x1800, width, write, value, now, ramAccess);
        if (width != 4 || (offset & 3)) return false;
        if (offset >= 0x2000) {
            const unsigned port = (offset - 0x2000) / 0x1000;
            const bool receiver = (offset & 0x800) != 0;
            const bool ok = portAccess(port, receiver, offset & 0x7ff, write, value, now);
            if (port == 0 && (offset & 0x7ff) == 0x80 &&
                ((!write && receiver) || (e90.linkUpWord && write && !receiver)))
                runDma(now, ramAccess);
            return ok;
        }
        switch (offset) {
            case 0x0000: return readOnly(0x10, write, value);
            case 0x0010:
                if (write && (value & 2)) {
                    const bool wasPowered = powered;
                    const auto peer = e90;
                    *this = Ssi(wakeInterval, trace);
                    e90 = peer;
                    powered = wasPowered;
                }
                return latch(sysConfig, write, value, 0x3019);
            case 0x0014: return readOnly(1, write, value);
            case 0x0800:
                if (write) gddStatus &= ~value;
                return readOnly(gddStatus, write, value);
            case 0x0804: return latch(gddEnable, write, value, 0xff);
            case 0x0810: return readOnly(e90.linkUpWord ? portStatus() : 0, write, value);
            case 0x0808: return readOnly(portStatus(), write, value);
            case 0x0818: return readOnly(0, write, value);
            case 0x080c:
                latch(portEnable[0], write, value);
                if (write) startBoot(now);
                return true;
            case 0x0814: return latch(portEnable[1], write, value);
            case 0x081c: return latch(portEnable[2], write, value);
            case 0x0824: return latch(portEnable[3], write, value);
            case 0x0c00: case 0x0c04: case 0x0c08:
                return wakeAccess(0, offset & 0xf, write, value, now);
            case 0x0c10: case 0x0c14: case 0x0c18:
                return wakeAccess(1, offset & 0xf, write, value, now);
            case 0x1000: return readOnly(0x10, write, value);
            case 0x1100: return latch(gddConfig, write, value);
            case 0x1200:
                if (write && (value & 1)) resetDma();
                return readOnly(0, write, value);
            default: return readOnly(0, write, value);
        }
    }

private:
    friend struct ::Omap2420SnapshotCodec;
    friend struct ::Omap3430SnapshotCodec;
    static constexpr unsigned dataChannel = 3, maxPacketWords = 1000;
    // Bound queued controls and packets with the same budget. READY and SW_BREAK
    // can each use one extra slot while a packet is in flight.
    static constexpr unsigned maxQueuedPackets = 32;
    static constexpr uint32_t bootInfoReq = 1u << 28, bootInfoResp = 2u << 28;
    static constexpr uint32_t wakeTestOk = 3u << 28, startTransfer = 4u << 28, ready = 5u << 28;
    static constexpr uint8_t communicationManager = 0x10, mtc = 0x15, security = 0x08, sim = 0x09;
    static constexpr uint8_t network = 0x0a, netRegStatusReq = 0xe0, netRegStatusResp = 0xe1;
    static constexpr uint8_t netRegInfo = 0, netNoSim = 6;
    static constexpr uint8_t netCellInfoReq = 0x40, netCellInfoResp = 0x41, netNoSelectedNetwork = 0x11;
    static constexpr uint8_t simImsiReq = 0x1d, simImsiResp = 0x1e;
    static constexpr uint8_t simLanguageReq = 0x1f, simLanguageResp = 0x20;
    static constexpr uint8_t nameService = 0xdb, nameAddReq = 0x05, nameAddResp = 0x06;
    static constexpr uint8_t epocInfo = 0x62, rfInactive = 0x0a, commonMessage = 0xf0;
    static constexpr uint8_t selfTest = 0x35, selfTestRunReq = 0, selfTestResultsReq = 2;
    static constexpr uint8_t selfTestNotSupported = 4;
    static constexpr uint8_t simDisconnected = 6, simRemoved = 5, secNoSim = 0x16, secCardUnknown = 0x16;
    static constexpr uint32_t e90Ready = 0x83000000;
    enum class Link { waiting, bootRequest, wakeTest, wakeTestRaised, wakeTestSent, active };

    struct DmaChannel {
        uint16_t params = 0, control = 0, irqEnable = 0, status = 0, count = 0, link = 0;
        uint16_t sourceCount = 0, destCount = 0;
        uint32_t source = 0, dest = 0;
    };

    uint64_t wakeInterval, nextWake = UINT64_MAX;
    bool trace, powered = false, resetRequested = false, remoteWake = false, receiveReady = false;
    Link link = Link::waiting;
    unsigned requestWords = 0;
    E90Peer e90{};
    bool e90Announced = false, e90HeaderRead = false, e90TxReady = false;
    uint16_t epocInfoObject = 0;
    uint8_t rxSequence = 0, txSequence = 0;
    std::vector<uint8_t> request;
    std::deque<std::vector<uint8_t>> pending;
    std::deque<uint32_t> controlRx, dataRx;
    std::bitset<1024> simNotified;
    uint32_t sysConfig = 0, gddStatus = 0, gddEnable = 0, gddConfig = 0;
    std::array<uint32_t, 4> portEnable{};
    std::array<uint32_t, 2> wake{};
    std::array<std::array<std::array<uint32_t, 14>, 2>, 2> portRegs{};
    std::array<DmaChannel, 8> dma{};

    template <class T>
    static bool latch(T& reg, bool write, uint32_t& value, uint32_t mask = UINT32_MAX) {
        if (write) reg = value & mask;
        else value = reg;
        return true;
    }

    static bool readOnly(uint32_t reg, bool write, uint32_t& value) {
        if (!write) value = reg;
        return true;
    }

    void resetDma() {
        dma = {};
        gddStatus = gddEnable = gddConfig = 0;
    }

    void resetLink() {
        link = Link::waiting;
        remoteWake = receiveReady = false;
        nextWake = UINT64_MAX;
        rxSequence = txSequence = 0;
        requestWords = epocInfoObject = 0;
        e90Announced = e90HeaderRead = e90TxReady = false;
        request.clear();
        pending.clear();
        simNotified.reset();
        controlRx.clear();
        dataRx.clear();
    }

    void startBoot(uint64_t now) {
        if (powered && link == Link::waiting && nextWake == UINT64_MAX &&
            (e90.linkUpWord || (portEnable[0] & (1u << 8))))
            nextWake = now + wakeInterval;
    }

    unsigned rxStatus() const {
        return (controlRx.empty() ? 0 : 1u) | (dataRx.empty() ? 0 : 1u << dataChannel);
    }

    uint32_t portStatus() const {
        const auto& regs = portRegs[0][0];
        const unsigned txChannels = regs[0x24 / 4] & 0xf;
        const uint32_t txReady = (regs[1] & 3) ? (1u << txChannels) - 1 : 0;
        return (txReady & 0xff) | (rxStatus() << 8);
    }

    bool wakeAccess(unsigned port, unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if (!write || !offset) return readOnly(wake[port], write, value);
        const uint32_t old = wake[port];
        if (offset == 4) wake[port] &= ~(value & 0xff);
        else wake[port] |= value & 0xff;
        if (port != 0 || old == wake[0] || e90.linkUpWord) return true;

        if (!wake[0] && link == Link::wakeTest) {
            nextWake = now + wakeInterval;
        } else if (wake[0] && link == Link::wakeTestRaised) {
            controlRx.push_back(wakeTestOk);
            link = Link::wakeTestSent;
        } else if (wake[0] && !old && link == Link::active &&
                   std::find(controlRx.cbegin(), controlRx.cend(), ready) == controlRx.cend()) {
            controlRx.push_back(ready);
        }
        return true;
    }

    bool portAccess(unsigned port, bool rx, unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if (e90.linkUpWord && !port && !rx && offset == 0x20) {
            if (write && (value & 1)) e90Control(0);  // SST_BREAK starts the E90 handshake.
            if (!write) value = 0;
            return true;
        }
        if (offset >= 0x80 && offset < 0xa0) {
            const unsigned channel = (offset - 0x80) / 4;
            if (port != 0) return readOnly(0, write, value);
            if (rx && !write) value = receiveWord(channel, now);
            if (!rx && write) sendWord(channel, value, now);
            if (!rx && !write) value = 0;
            return true;
        }
        if (offset == 0x0 || offset == 0x0c) return readOnly(0, write, value);
        if (offset == 0x10) {
            if (!write) value = rx && port == 0 ? rxStatus() : 0;
            if (write && rx && port == 0) {
                if (!(value & 1)) controlRx.clear();
                if (!(value & (1u << dataChannel))) dataRx.clear();
            }
            return true;
        }
        if (offset == 0x1c || (rx && offset >= 0x20 && offset <= 0x30 && offset != 0x28))
            return readOnly(0, write, value);
        if (offset < sizeof(portRegs[port][rx])) return latch(portRegs[port][rx][offset / 4], write, value);
        return readOnly(0, write, value);
    }

    void finishReceive(uint64_t now) {
        if (e90.linkUpWord || !pending.empty()) return;
        if (remoteWake && receiveReady) {
            controlRx.push_back(0);  // SW_BREAK
            receiveReady = false;
        }
        remoteWake = false;
        nextWake = now + wakeInterval;
    }

    uint32_t receiveWord(unsigned channel, uint64_t now) {
        if (channel != 0 && channel != dataChannel) return 0;
        auto& fifo = channel == 0 ? controlRx : dataRx;
        if (fifo.empty()) return 0;
        const uint32_t word = fifo.front();
        fifo.pop_front();
        if (trace && channel == 0) std::fprintf(stderr, "n900 mcsaab CMT -> APE %08x\n", word);
        if (channel == 0) {
            if (e90.linkUpWord) {
                if (word == e90Ready && requestWords) e90TxReady = true;
                if (e90Announced && !pending.empty() && word == e90Header(pending.front().size() / 4))
                    e90HeaderRead = true;
            }
            if (word == wakeTestOk && link == Link::wakeTestSent) {
                link = Link::active;
                remoteWake = false;
            }
            startResponse();
        } else if (dataRx.empty()) {
            if (pending.empty()) finishReceive(now);
            else startResponse();
        }
        return word;
    }

    static uint32_t e90Header(unsigned words) {
        return 0x73000000u | (words << 8) | (0x73 ^ (words >> 8) ^ (words & 0xff));
    }

    void e90Control(uint32_t value) {
        if (!powered || !remoteWake || controlRx.size() >= maxQueuedPackets) return;
        if (!value) {
            resetLink();
            remoteWake = true;
            link = Link::active;
            controlRx.push_back(e90.linkUpWord);
            return;
        }
        if (link != Link::active) return;
        const unsigned words = (value >> 8) & 0xffff;
        switch (value >> 24) {
            case 0x73:
                if (!requestWords && words && words <= maxPacketWords && value == e90Header(words)) {
                    requestWords = words;
                    request.clear();
                    e90TxReady = false;
                    controlRx.push_back(e90Ready);
                }
                break;
            case 0x83:
                if (value == e90Ready && e90HeaderRead) {
                    receiveReady = true;
                    startResponse();
                }
                break;
            case 0xca:
                controlRx.push_back(0xc3000000);
                break;
            case 0xc3:
                if (e90Announced && !pending.empty()) {
                    const auto header = e90Header(pending.front().size() / 4);
                    if (std::find(controlRx.begin(), controlRx.end(), header) == controlRx.end()) {
                        e90HeaderRead = false;
                        controlRx.push_back(header);
                    }
                }
                break;
        }
    }

    void sendWord(unsigned channel, uint32_t value, uint64_t now) {
        if (channel == 0) {
            if (e90.linkUpWord) {
                e90Control(value);
                return;
            }
            if (trace) std::fprintf(stderr, "n900 mcsaab APE -> CMT %08x\n", value);
            switch (value >> 28) {
                case 1:
                    if (powered && link == Link::waiting) {
                        controlRx.push_back(bootInfoResp | 1);
                        remoteWake = true;
                        link = Link::wakeTestRaised;
                    }
                    break;
                case 2:
                    if (link == Link::bootRequest) {
                        remoteWake = false;
                        link = Link::wakeTest;
                        if (!wake[0]) nextWake = now + wakeInterval;
                    }
                    break;
                case 4:
                    if (link != Link::active || requestWords || uint8_t(value) != txSequence) break;
                    requestWords = (value >> 8) & 0xffff;
                    request.clear();
                    ++txSequence;
                    break;
                case 5:
                    if (link == Link::active && remoteWake) {
                        receiveReady = true;
                        startResponse();
                    }
                    break;
                default: break;
            }
        } else if (channel == dataChannel && requestWords && (!e90.linkUpWord || e90TxReady)) {
            if (request.size() < maxPacketWords * 4)
                for (unsigned byte = 0; byte < 4; ++byte) request.push_back(value >> (byte * 8));
            if (!--requestWords) {
                if (!e90.linkUpWord) dispatch(now);
                else if (e90.receive) e90.receive(e90.context, request, now);
                request.clear();
            }
        }
    }

    template <class RamAccess>
    bool dmaAccess(unsigned offset, unsigned width, bool write, uint32_t& value, uint64_t now,
                   const RamAccess& ramAccess) {
        auto& ch = dma[offset / 0x40];
        const unsigned reg = offset & 0x3f;
        if (reg == 8 || reg == 0xc) {
            if (width != 4) return false;
            return latch(reg == 8 ? ch.source : ch.dest, write, value);
        }
        if (width != 2 || (reg & 1)) return false;
        switch (reg) {
            case 0: return latch(ch.params, write, value);
            case 2:
                if (write && (value & 0x80) && !(ch.control & 0x80))
                    ch.status = ch.sourceCount = ch.destCount = 0;
                latch(ch.control, write, value);
                if (write) runDma(now, ramAccess);
                return true;
            case 4: return latch(ch.irqEnable, write, value);
            case 6: return readOnly(ch.status, write, value);
            case 0x10: return latch(ch.count, write, value);
            case 0x18: return readOnly(ch.sourceCount, write, value);
            case 0x1a: return readOnly(ch.destCount, write, value);
            case 0x28: return latch(ch.link, write, value);
            default: return readOnly(0, write, value);
        }
    }

    template <class RamAccess>
    void runDma(uint64_t now, const RamAccess& ramAccess) {
        for (unsigned i = 0; i < dma.size(); ++i) {
            auto& ch = dma[i];
            if (!(ch.control & 0x80)) continue;
            const unsigned sync = ch.control & 0x1f;
            const bool rx = sync >= 0x10 && sync <= 0x17;
            const unsigned channel = rx ? sync - 0x10 : (sync - 1) & 7;
            const uint32_t peripheral = base + (rx ? 0x2880 : 0x2080) + channel * 4;
            const unsigned amode = (ch.control >> 12) & 0xf;
            bool ok = (ch.params & 3) == 2 && ch.count && ch.count <= maxPacketWords;
            if (rx) {
                // The Fremantle driver uses bit 12 for RX too.
                ok &= ch.source == peripheral && (amode == 1 || amode == 4);
                const auto& fifo = channel == 0 ? controlRx : dataRx;
                if (ok && (channel == 0 || channel == dataChannel) && fifo.size() < ch.count) continue;
                ok &= channel == 0 || channel == dataChannel;
            } else {
                ok &= sync >= 1 && sync <= 8 && ch.dest == peripheral && amode == 1;
                if (ok && e90.linkUpWord && channel == dataChannel) {
                    if (!requestWords || !e90TxReady) continue;
                    ok &= ch.count <= requestWords;
                }
            }
            for (unsigned n = 0; ok && n < ch.count; ++n) {
                uint32_t word = 0;
                if (rx) {
                    word = (channel == 0 ? controlRx : dataRx).front();
                    ok = ramAccess(ch.dest + n * 4, true, word);
                    if (ok) {
                        receiveWord(channel, now);
                        ++ch.destCount;
                    }
                } else {
                    ok = ramAccess(ch.source + n * 4, false, word);
                    if (ok) {
                        sendWord(channel, word, now);
                        ++ch.sourceCount;
                    }
                }
            }
            ch.control &= ~0x80;
            ch.status = ok ? 1u << 5 : 1u;
            if (ch.status & ch.irqEnable) gddStatus |= 1u << i;
        }
    }

    void startResponse() {
        if (pending.empty() || !dataRx.empty()) return;
        const auto& packet = pending.front();
        if (e90.linkUpWord) {
            if (!e90Announced && controlRx.size() < maxQueuedPackets) {
                e90Announced = true;
                controlRx.push_back(e90Header(packet.size() / 4));
            }
            if (!receiveReady) return;
            e90Announced = e90HeaderRead = receiveReady = false;
        } else {
            if (!receiveReady || controlRx.size() >= maxQueuedPackets) return;
            controlRx.push_back(startTransfer | (uint32_t(packet.size() / 4) << 8) | rxSequence++);
        }
        for (size_t i = 0; i < packet.size(); i += 4)
            dataRx.push_back(uint32_t(packet[i]) | (uint32_t(packet[i + 1]) << 8) |
                             (uint32_t(packet[i + 2]) << 16) | (uint32_t(packet[i + 3]) << 24));
        pending.pop_front();
    }

    void response(uint64_t now, uint8_t recipient, uint8_t sender, uint8_t resource,
                  uint8_t recipientObject, uint8_t senderObject, std::initializer_list<uint8_t> bytes) {
        if (pending.size() >= maxQueuedPackets) return;
        const unsigned length = bytes.size() + 2;
        std::vector<uint8_t> packet{0x15, recipient, sender, resource,
                                    uint8_t(length), uint8_t(length >> 8), recipientObject, senderObject};
        packet.insert(packet.end(), bytes);
        if (trace) {
            std::fprintf(stderr, "n900 isi CMT -> APE");
            for (uint8_t byte : packet) std::fprintf(stderr, " %02x", byte);
            std::fputc('\n', stderr);
        }
        packet.resize((packet.size() + 3) & ~size_t(3));
        pending.push_back(std::move(packet));
        if (!remoteWake && nextWake == UINT64_MAX) nextWake = now + wakeInterval;
        startResponse();
    }

    void dispatch(uint64_t now) {
        if (request.size() < 12 || request[0] != 0x15) return;
        const unsigned length = request[4] | (unsigned(request[5]) << 8);
        if (length < 4 || length + 6 > request.size()) return;
        if (trace) {
            std::fprintf(stderr, "n900 isi APE -> CMT");
            for (unsigned i = 0; i < length + 6; ++i) std::fprintf(stderr, " %02x", request[i]);
            std::fputc('\n', stderr);
        }
        const uint8_t resource = request[3], transaction = request[8], id = request[9];
        const uint8_t arg = length > 4 ? request[10] : 0;
        const auto reply = [&](std::initializer_list<uint8_t> bytes) {
            response(now, request[2], request[1], resource, request[7], request[6], bytes);
        };
        const auto indicate = [&](uint8_t service, std::initializer_list<uint8_t> bytes) {
            response(now, request[2], request[1], service, request[7], 0, bytes);
        };

        if (resource == nameService && id == nameAddReq && length == 14 &&
            request[12] == 0 && request[13] == 0 && request[14] == 0 && request[15] == epocInfo &&
            (request[16] & 0xfc) == (request[2] & 0xfc)) {
            const uint16_t object = (uint16_t(request[16]) << 8) | request[17];
            const bool available = epocInfoObject == 0 || epocInfoObject == object;
            if (available) epocInfoObject = object;
            reply({transaction, nameAddResp, uint8_t(available ? 0 : 1), 0});
        } else if (resource == communicationManager && (id == 0x10 || id == 0x12)) {
            bool mtcSubscribed = false, simSubscribed = false;
            for (unsigned i = 0; i < arg; ++i) {
                const unsigned index = id == 0x10 ? 11 + i : 15 + i * 4;
                if (index >= length + 6) break;
                mtcSubscribed |= request[index] == mtc;
                simSubscribed |= request[index] == sim;
            }
            if (mtcSubscribed) indicate(mtc, {0, 0xc0, rfInactive, 4});
            const unsigned subscriber = (unsigned(request[2] & 3) << 8) | request[7];
            if (simSubscribed && !simNotified.test(subscriber)) {
                simNotified.set(subscriber);
                indicate(sim, {0, 0xef, 0x05, simDisconnected, simRemoved, 1, 0, 0});
                indicate(sim, {0, 0xed, 0x05, 0x0b, 0, 0, 0, 0});
            }
        } else if (id == commonMessage && arg == 0x12 &&
                   (resource == mtc || resource == sim || resource == security)) {
            reply({transaction, commonMessage, 0x13, 1, 0, 0});
        } else if (resource == mtc && id == 0x02) {
            reply({transaction, 0x65, rfInactive, rfInactive});
        } else if (resource == mtc && id == 0x01) {
            reply({transaction, 0x64, uint8_t(arg == rfInactive ? 0x06 : 0x14), 0});
        } else if (resource == mtc && (id == 0x0b || id == 0x12)) {
            reply({transaction, uint8_t(id == 0x0b ? 0x6e : 0x75), 0, 0});
        } else if (resource == selfTest && (id == selfTestRunReq || id == selfTestResultsReq)) {
            reply({transaction, uint8_t(id + 1), selfTestNotSupported, 0});
        } else if (resource == sim && id == 0xc0) {
            reply({transaction, 0xc1, arg, simDisconnected});
        } else if (resource == sim && id == simImsiReq && length == 6) {
            reply({transaction, simImsiResp, arg, simDisconnected});
        } else if (resource == sim && id == simLanguageReq && length == 6) {
            reply({transaction, simLanguageResp, arg, simDisconnected});
        } else if (resource == network && id == netRegStatusReq && length == 4) {
            reply({transaction, netRegStatusResp, 0, 1, netRegInfo, 8, netNoSim, 0, 0, 0, 0, 0});
        } else if (resource == network && id == netCellInfoReq && length == 4) {
            reply({transaction, netCellInfoResp, netNoSelectedNetwork, 0});
        } else if (resource == sim && id == 0xba && arg == 0x66) {
            reply({transaction, 0xbb, arg, simDisconnected});
        } else if (resource == security && id == 0x11) {
            reply({transaction, 0x12, secNoSim, secCardUnknown, 0, 0, 0, 0});
        } else if (resource != communicationManager && (id != commonMessage || arg == 0x12)) {
            reply({transaction, commonMessage, 0x14, id, 0, 0, 0, 0});
        }
    }
};

}  // namespace omap3430

#endif
