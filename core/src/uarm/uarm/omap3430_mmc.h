#ifndef FROND_OMAP3430_MMC_H
#define FROND_OMAP3430_MMC_H

#include <array>
#include <cstdint>
#include <cstring>

#include "CardBacking.h"
#include "vSD.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {

class HsMmc {
public:
    void connect(CardBacking* media) { card = media; }

    void connectSd(VSD* media) {
        if (sdMode && sd == media) return;
        if (blocks) dataError();
        sd = media;
        sdMode = true;
    }

    bool access(unsigned offset, bool write, uint32_t& value) {
        if (offset >= sizeof(registers) || offset & 3) return false;
        switch (offset) {
            case 0x10:
                if (write && (value & 2)) reset();
                value &= ~2u;
                break;
            case 0x14: if (!write) value = 1; return true;
            case 0x10c: if (write) command(value); break;
            case 0x120: return transfer(write, value);
            case 0x124:
                if (!write) value = blocks ? (1u << 1) | (1u << (out ? 10 : 11)) : 0;
                return true;
            case 0x12c:
                if (write) {
                    if (value & (1u << 24)) reset();
                    if (value & (1u << 26)) blocks = 0;
                    value = (value & ~0x07000002u) | ((value & 1) << 1);
                }
                break;
            case 0x130:
                if (write) interrupt &= ~value;
                else value = interrupt;
                return true;
        }
        if (write) registers[offset / 4] = value;
        else value = registers[offset / 4];
        return true;
    }

    bool irq() const { return (interrupt & registers[0x134 / 4] & registers[0x138 / 4]) != 0; }
    bool dmaReady(bool write) const { return blocks && useDma && out == write; }

    bool transfer(bool write, uint32_t& value) {
        if (!blocks || out != write) { if (!write) value = 0; return false; }
        if (write) std::memcpy(data.data() + cursor, &value, 4);
        else std::memcpy(&value, data.data() + cursor, 4);
        cursor += 4;
        if (cursor < blockSize) return true;
        cursor = 0;
        if (write && !(sdMode ? vsdDataXferBlockToCard(sd, data.data(), blockSize) == SdDataOk
                             : card->Write(uint64_t(sector) * 512, blockSize, data.data()))) {
            dataError();
            return false;
        }
        ++sector;
        if (!--blocks) {
            if (sdMode && (registers[0x10c / 4] & 4)) vsdStopTransfer(sd);
            interrupt |= 2;
            return true;
        }
        if (!write && !load()) return false;
        // PIO: the buffer is ready again, BWR for a write or BRR for a read, once per block.
        if (!useDma) interrupt |= 1u << (write ? 4 : 5);
        return true;
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    enum class State : uint8_t { idle, ready, ident, standby, transfer, sleep = 10 };

    void reset() {
        registers.fill(0);
        interrupt = blocks = cursor = 0;
    }

    void dataError() {
        interrupt |= (1u << 20) | (1u << 15);
        blocks = 0;
    }

    void timeout() { interrupt |= (1u << 16) | (1u << 15); }

    void replyBits(unsigned bit, unsigned width, uint32_t value) {
        for (unsigned i = 0; i < width; ++i) {
            if (value & (1u << i)) registers[0x110 / 4 + (bit + i) / 32] |= 1u << ((bit + i) & 31);
        }
    }

    void cid() {
        replyBits(120, 8, 0x11);  // Toshiba.
        replyBits(104, 16, 0x0100);
        const char product[] = "MMC32G";
        for (unsigned i = 0; i < 6; ++i) replyBits(96 - i * 8, 8, product[i]);
        replyBits(16, 32, 1);
        replyBits(8, 8, 0x7c);
    }

    void csd() {
        replyBits(126, 2, 1);
        replyBits(122, 4, 4);
        replyBits(112, 8, 0x26);
        replyBits(96, 8, 0x32);
        replyBits(84, 12, 0x5b5);
        replyBits(80, 4, 9);
        replyBits(62, 12, 0xfff);
        replyBits(47, 3, 7);
        replyBits(22, 4, 9);
    }

    void extCsd() {
        data.fill(0);
        data[183] = busWidth;
        data[185] = highSpeed;
        data[192] = 3;
        data[194] = 2;
        data[196] = 3;
        const auto capacity = card->Size() / 512;
        for (unsigned i = 0; i < 4; ++i) data[212 + i] = capacity >> (8 * i);
    }

    bool load() {
        if (sdMode ? vsdDataXferBlockFromCard(sd, data.data(), blockSize) == SdDataOk
                   : card->Read(uint64_t(sector) * 512, blockSize, data.data())) return true;
        dataError();
        return false;
    }

    bool dataStart(uint32_t command, bool ext) {
        blockSize = registers[0x104 / 4] & 0xfff;
        if (!(command & (1u << 21)) || !blockSize || blockSize > data.size() || (blockSize & 3)) {
            dataError();
            return false;
        }
        blocks = command & 2 ? registers[0x104 / 4] >> 16 : 1;
        if (!blocks) { dataError(); return false; }
        out = !(command & (1u << 4));
        useDma = command & 1;
        cursor = 0;
        if (ext) extCsd();
        else if (!out && !load()) return false;
        if (!useDma) interrupt |= 1u << (out ? 4 : 5);
        return true;
    }

    void command(uint32_t value) {
        const unsigned op = (value >> 24) & 63;
        const uint32_t arg = registers[0x108 / 4];
        auto& reply = registers[0x110 / 4];
        for (unsigned i = 0; i < 4; ++i) registers[0x110 / 4 + i] = 0;
        if (sdMode) {
            sdCommand(value, op, arg);
            return;
        }
        if (op == 0) {
            state = State::idle;
            highSpeed = busWidth = 0;
            blocks = 0;
            interrupt |= 1;
            return;
        }
        if (!card) { timeout(); return; }
        reply = (unsigned(state) << 9) | (1u << 8);
        switch (op) {
            case 1: state = State::ready; reply = 0xc0ff8080; break;
            case 2: state = State::ident; reply = 0; cid(); break;
            case 3: rca = arg >> 16; state = State::standby; break;
            case 5: {
                const bool sleep = arg & (1u << 15);
                if (arg >> 16 != rca || state != (sleep ? State::standby : State::sleep)) {
                    timeout();
                    return;
                }
                state = sleep ? State::sleep : State::standby;
                break;
            }
            case 6: {
                const unsigned index = (arg >> 16) & 255;
                if (index == 183) busWidth = (arg >> 8) & 255;
                if (index == 185) highSpeed = (arg >> 8) & 255;
                break;
            }
            case 7: state = arg >> 16 == rca ? State::transfer : State::standby; break;
            case 8:
                if (state != State::transfer) { timeout(); return; }
                if (!dataStart(value, true)) return;
                break;
            case 9: reply = 0; csd(); break;
            case 10: reply = 0; cid(); break;
            case 12: blocks = 0; break;
            case 13: break;
            case 16:
                if (arg != 512) reply |= 1u << 29;
                break;
            case 17: case 18: case 24: case 25:
                if (state != State::transfer) { timeout(); return; }
                sector = arg;
                if (!dataStart(value, false)) return;
                break;
            case 23: break;
            default: timeout(); return;
        }
        interrupt |= 1;
        if ((value >> 16 & 3) == 3 && !blocks) interrupt |= 2;
    }

    void sdCommand(uint32_t value, unsigned opcode, uint32_t arg) {
        if (opcode == 0 || opcode == 12) blocks = 0;
        const unsigned response = (value >> 16) & 3;
        uint8_t reply[17]{};
        const auto type = sd ? vsdCommand(sd, opcode, arg, reply) : SdReplyNone;
        if (type == SdReplyNone && response) {
            timeout();
            return;
        }
        if (type == SdReply136bits) {
            for (unsigned i = 0; i < 16; ++i)
                replyBits((15 - i) * 8, 8, reply[1 + i]);
        } else if (type != SdReplyNone) {
            for (unsigned i = 0; i < 4; ++i)
                replyBits((3 - i) * 8, 8, reply[1 + i]);
        }
        interrupt |= 1;
        if (value & (1u << 21)) {
            if (!sd || vsdWriteRejected(opcode, reply)) dataError();
            else dataStart(value, false);
        } else if (response == 3) {
            interrupt |= 2;
        }
    }

    VSD* sd = nullptr;
    bool sdMode = false;
    CardBacking* card = nullptr;
    State state = State::idle;
    uint8_t busWidth = 0, highSpeed = 0;
    unsigned rca = 0;
    uint32_t sector = 0, interrupt = 0;
    unsigned blockSize = 0, blocks = 0, cursor = 0;
    bool out = false, useDma = false;
    std::array<uint32_t, 0x200 / 4> registers{};
    std::array<uint8_t, 512> data{};
};

}  // namespace omap3430

#endif
