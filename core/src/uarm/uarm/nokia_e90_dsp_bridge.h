#ifndef FROND_NOKIA_E90_DSP_BRIDGE_H
#define FROND_NOKIA_E90_DSP_BRIDGE_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>

#include "omap1710_dsp.h"

struct Omap2420SnapshotCodec;

// Stands in for the E90's DSP base image (default.dof55l), no C55x code runs. It answers the ARM side of
// DSP Bridge through the shared memory and the mailbox.
class NokiaE90DspBridge {
public:
    explicit NokiaE90DspBridge(Omap1710Dsp& dsp, uint32_t clock) : dsp(dsp), clock(clock) {}

    // Releasing RST1_DSP starts the image, asserting it stops everything.
    void setReset(bool asserted) {
        if (asserted == held) return;
        held = asserted;
        running = false;
        due = restAt = UINT64_MAX;
        asleep = timerOff = false;
        mail.clear();
        answers.clear();
        replies.clear();
        playing.clear();
        playNode = 0;
        nextEnv = 0x1000;
        if (held || !halfword(started, sync) || sync != 0xffff) return;
        running = true;
        store(hostFree, 1u << commandChannel);
        store(toDsp, 1);  // Both message buffers are empty.
        store(toHost, 1);
        store(started, 0);
    }

    bool access(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if (offset >= 0x120 || (offset & 3)) return false;
        if (offset == 0x40 && write) {
            if (!running) return true;
            if (due == UINT64_MAX) due = now + clock / 50000;
            asleep = value == standby;
            if (!asleep && timerOff) {
                mail.push_back(timerClock | clockOn);
                timerOff = false;
            }
            return true;
        }
        if (!write) value = 0;
        switch (offset) {
            case 0x00: if (!write) value = 0x10; break;
            case 0x10:
                if (write && (value & 2)) { irqEnable = 0; mail.clear(); }
                if (write) config = value & ~2u;
                else value = config;
                break;
            case 0x14: if (!write) value = 1; break;
            case 0x44:
                if (!write && !mail.empty()) { value = mail.front(); mail.pop_front(); }
                break;
            case 0xc4: if (!write) value = mail.size(); break;
            case 0x100: if (!write) value = status(); break;
            case 0x104:
                if (write) irqEnable = value;
                else value = irqEnable;
                break;
        }
        return true;
    }

    bool irq() const { return irqEnable & status(); }
    // False in standby, which CM_IDLEST_DSP shows.
    bool awake() const { return running && !asleep; }
    uint64_t deadline() const {
        return std::min({due, restAt, playing.empty() ? UINT64_MAX : playing.front().end});
    }

    void tick(uint64_t now) {
        if (now < deadline()) return;
        if (now >= due) {
            due = UINT64_MAX;
            restAt = now + clock / 50;
        }
        bool notify = finishPlaying(now);
        notify |= takeCommand(now);
        notify |= takeMessages();
        notify |= sendReplies();
        notify |= sendAnswer();
        if (notify && std::find(mail.begin(), mail.end(), sharedMemory) == mail.end()) mail.push_back(sharedMemory);
        if (now >= restAt) rest();
    }

private:
    friend struct Omap2420SnapshotCodec;
    // DSP byte addresses. _SHM_BEG is where this firmware's image puts it.
    static constexpr uint32_t shm = 0x100010, hostFree = shm, started = shm + 2, toHostFull = shm + 4,
                              toDspFull = shm + 0xa, toHostData = shm + 0x298, toDspData = shm + 0x1003c,
                              toHost = shm + 0x1fde0, toDsp = shm + 0x1fee8;
    static constexpr unsigned commandChannel = 0, answerChannel = 1, maxMessages = 16;
    static constexpr uint32_t bufferMessage = 0x20000000, playedMessage = 8, exitMessage = 0x80000000,
                              exitedMessage = 0x40000000;
    static constexpr unsigned playRate = 2 * 48000;  // Stereo samples a second.
    static constexpr unsigned playHeader = 2, lastBuffer = 0x1000;

    // Mailbox words. The ARM side wakes the DSP with any other word than standby, and turns the DSP's timer clock off
    // and on when asked to.
    static constexpr uint32_t sharedMemory = 0x800, standby = 0x2000, timerClock = 0x2010, clockOn = 0x80;

    uint32_t status() const { return 2 | (mail.empty() ? 0 : 4); }

    bool halfword(uint32_t address, uint16_t& value) const {
        const auto* p = dsp.memory(address, 2);
        if (!p) return false;
        value = p[0] | (p[1] << 8);
        return true;
    }
    uint16_t load(uint32_t address) const { uint16_t v = 0; halfword(address, v); return v; }
    void store(uint32_t address, uint16_t value) {
        if (auto* p = dsp.memory(address, 2)) { p[0] = value & 0xff; p[1] = value >> 8; }
    }
    uint32_t load32(uint32_t address) const { return uint32_t(load(address)) << 16 | load(address + 2); }
    void store32(uint32_t address, uint32_t value) { store(address, value >> 16); store(address + 2, value); }

    // A create command names each stream's device, one character a word, after its buffer size and count. "/host"
    // and a channel number is sound from the ARM side.
    void openPlayback(unsigned words) {
        constexpr std::array<uint16_t, 5> host{'/', 'h', 'o', 's', 't'};
        for (unsigned i = 10; i + host.size() < words; ++i) {
            const uint32_t name = toDspData + 2 * i;
            unsigned matched = 0;
            while (matched < host.size() && load(name + 2 * matched) == host[matched]) ++matched;
            const unsigned channel = load(name + 2 * host.size()) - '0';
            if (matched != host.size() || channel <= answerChannel || channel > 9) continue;
            playing.clear();
            playChannel = channel;
            playBuffers = load32(name - 16);
            playNode = nextEnv;
            store(hostFree, load(hostFree) | 1u << channel);
            return;
        }
    }

    void stopPlayback() {
        playing.clear();
        store(hostFree, load(hostFree) & ~(1u << playChannel));
        playNode = 0;
    }

    // Each buffer played makes room for the next. After the last one the node says the sound has ended.
    bool finishPlaying(uint64_t now) {
        if (playing.empty() || now < playing.front().end) return false;
        for (; !playing.empty() && now >= playing.front().end; playing.pop_front())
            if (playing.front().last) replies.push_back({playedMessage, 0, 0, playNode});
        store(hostFree, load(hostFree) | 1u << playChannel);
        return true;
    }

    bool takeCommand(uint64_t now) {
        if (!load(toDspFull)) return false;
        const unsigned channel = load(toDspFull + 2), words = load(toDspFull + 4);
        // The resource manager answers each command with an error code and the new node's environment, which the
        // driver only reads after a create.
        if (channel == commandChannel) {
            answers.push_back({0, nextEnv += 0x100});
            // Later commands for a node pass its environment where a create has the address of its code.
            if (load32(toDspData + 4) > nextEnv) openPlayback(words);
        } else if (playNode && channel == playChannel) {
            const unsigned samples = words > playHeader ? words - playHeader : 0;
            playing.push_back({(playing.empty() ? now : playing.back().end) + uint64_t(clock) * samples / playRate,
                               bool(load(toDspData + 2) & lastBuffer)});
            if (playing.size() >= playBuffers) store(hostFree, load(hostFree) & ~(1u << playChannel));
        }
        store(toDspFull, 0);
        return true;
    }

    // Each message is a command, two arguments and the node's environment.
    bool takeMessages() {
        if (load(toDsp)) return false;
        for (unsigned i = 0, n = load(toDsp + 4); i < n && i < maxMessages; ++i) {
            const uint32_t at = toDsp + 8 + 16 * i;
            const std::array<uint32_t, 4> message{load32(at), load32(at + 4), load32(at + 8), load32(at + 12)};
            if (message[0] == exitMessage) {
                if (playNode && message[3] == playNode) stopPlayback();
                replies.push_back({exitedMessage, 0, 0, message[3]});
            }
            // An audio node does what the buffer asks and hands it back with its first word cleared.
            if (message[0] != bufferMessage) continue;
            store(message[1] * 2, 0);
            replies.push_back(message);
        }
        store(toDsp + 4, 0);
        store(toDsp, 1);
        return true;
    }

    // With nothing left to do the image gives up its timer clock and sleeps, which lets the ARM side stop the DSP.
    void rest() {
        restAt = UINT64_MAX;
        if (asleep || playNode || !answers.empty() || !replies.empty()) return;
        mail.push_back(timerClock);
        asleep = timerOff = true;
    }

    bool sendReplies() {
        if (replies.empty() || !load(toHost)) return false;
        unsigned count = 0;
        for (; !replies.empty() && count < maxMessages; ++count) {
            for (unsigned i = 0; i < 4; ++i) store32(toHost + 8 + 16 * count + 4 * i, replies.front()[i]);
            replies.pop_front();
        }
        store(toHost + 4, count);
        store(toHost, 0);
        return true;
    }

    bool sendAnswer() {
        if (answers.empty() || load(toHostFull) || !(load(started) & (1u << answerChannel))) return false;
        store32(toHostData, answers.front()[0]);
        store32(toHostData + 4, answers.front()[1]);
        answers.pop_front();
        store(toHostFull + 2, answerChannel);
        store(toHostFull + 4, 4);
        store(toHostFull, 1);
        return true;
    }

    Omap1710Dsp& dsp;
    const uint32_t clock;
    bool held = true, running = false;
    uint16_t sync = 0;
    uint32_t nextEnv = 0x1000;
    uint32_t config = 0, irqEnable = 0;
    uint64_t due = UINT64_MAX, restAt = UINT64_MAX;
    bool asleep = false, timerOff = false;
    std::deque<uint32_t> mail;
    std::deque<std::array<uint32_t, 2>> answers;
    std::deque<std::array<uint32_t, 4>> replies;
    struct Buffer {
        uint64_t end;  // When it has been played.
        bool last;
    };
    unsigned playChannel = answerChannel, playBuffers = 0;
    uint32_t playNode = 0;
    std::deque<Buffer> playing;
};

#endif
