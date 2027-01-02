#pragma once

#include "CardBacking.h"
#include "vSD.h"

#include <array>
#include <cstdlib>
#include <string>

namespace frond::nokiaGeos {

class Mmc {
public:
    bool present() const { return bool(card); }
    std::shared_ptr<CardBacking> media() const { return backing; }
    uint32_t readBlocks() const { return reads; }
    uint32_t writtenBlocks() const { return writes; }

    const std::string& identity() const { return mediaIdentity; }

    // The caller keeps the matching backing generation with the board archive.
    bool mount(std::shared_ptr<CardBacking> next, std::string identity = {}) {
        if (next && (identity.empty() || identity.size() > 64)) return false;
        Card newCard(next ? vsdInit(*next, true) : nullptr, std::free);
        if (next && !newCard) return false;
        if (newCard) {
            vsdSetLegacyMmc(newCard.get(), true);
            vsdSetInitializationPolls(newCard.get(), 1);
        }
        card = std::move(newCard);
        backing = std::move(next);
        mediaIdentity = backing ? std::move(identity) : std::string{};
        regs = {};
        buffer = {};
        length = cursor = 0;
        index = 0;
        irq = false;
        reads = writes = 0;
        return true;
    }

    uint8_t read(uint16_t port) {
        if (port == 0x24) return index;
        if (index == 0x13) return cursor < length ? buffer[cursor++] : 0xff;
        if (index == 0x10) return regs[index] | 0x80;
        return index < regs.size() ? regs[index] : 0xff;
    }

    bool write(uint16_t port, uint8_t v, std::vector<uint8_t>& ram, uint8_t pageExtension) {
        switch (port) {
            case 0x24: index = v; return true;
            case 0x25: indexedWrite(v, ram, pageExtension); return true;
            case 0x04: dmaRegister(dmaAddress, v); return true;
            case 0x05: dmaRegister(dmaCount, v); return true;
            case 0x0a:
                if ((v & 3) == 2) dmaMasked = v & 4;
                return true;
            case 0x0b:
                if ((v & 3) == 2) dmaMode = v;
                return true;
            case 0x0c: dmaHigh = false; return true;
            case 0x0d: dmaMasked = true; dmaHigh = false; return true;
            case 0x81: dmaPage = v; return true;
            default: return false;
        }
    }

    bool takeIrq() {
        const bool result = irq;
        irq = false;
        return result;
    }

    template<class Archive> void archive(Archive& a) {
        std::vector<uint8_t> protocol;
        auto identity = mediaIdentity;
        a.DoString(identity, 64).Require(identity == mediaIdentity, "9110 MMC image identity");
        if constexpr (!Archive::loading) {
            if (card) vsdMachineSave(card.get(), protocol);
        }
        a.DoBuffer(regs.data(), regs.size()).Do8(index)
            .DoBuffer(buffer.data(), buffer.size()).Do16(cursor).Do16(length)
            .Do16(dmaAddress).Do16(dmaCount).Do8(dmaPage).Do8(dmaMode)
            .DoBool(dmaHigh).DoBool(dmaMasked).DoBool(irq).Do32(reads).Do32(writes)
            .DoVector(protocol, 2048)
            .Require(cursor <= length && length <= buffer.size(), "9110 MMC FIFO");
        if constexpr (Archive::loading) {
            if (a.ok()) a.Require(card ? vsdMachineLoad(card.get(), protocol.data(), protocol.size())
                                      : protocol.empty(), "9110 MMC media");
        }
    }

private:
    using Card = std::unique_ptr<VSD, decltype(&std::free)>;
    std::shared_ptr<CardBacking> backing;
    std::string mediaIdentity;
    Card card{nullptr, std::free};
    std::array<uint8_t, 0x20> regs{};
    std::array<uint8_t, 512> buffer{};
    uint16_t cursor = 0, length = 0;
    uint16_t dmaAddress = 0, dmaCount = 0;
    uint8_t index = 0, dmaPage = 0, dmaMode = 0;
    bool dmaHigh = false, dmaMasked = true, irq = false;
    uint32_t reads = 0, writes = 0;

    void dmaRegister(uint16_t& reg, uint8_t data) {
        reg = dmaHigh ? (reg & 0xff) | (uint16_t(data) << 8) : (reg & 0xff00) | data;
        dmaHigh = !dmaHigh;
    }

    void raise(uint8_t status) {
        regs[2] |= status;
        if (regs[1] & status) irq = true;
    }

    void indexedWrite(uint8_t v, std::vector<uint8_t>& ram, uint8_t pageExtension) {
        if (index >= regs.size()) return;
        if (index == 2) {
            regs[2] &= v;
            return;
        }
        regs[index] = v;
        if (index == 0 && (v & 0x80)) {
            cursor = length = 0;
            regs[0] &= 0x7f;
        }
        if (index == 0x13 && length < buffer.size()) buffer[length++] = v;
        if (index == 9 && (v & 0x80)) command(ram, pageExtension);
    }

    bool transfer(bool write, std::vector<uint8_t>& ram, uint8_t pageExtension) {
        const unsigned block = regs[7] | ((regs[8] & 15) << 8);
        const unsigned count = (unsigned(dmaCount) + 1) * 2;
        const auto base = (unsigned(pageExtension & 0x30) << 20) | (unsigned(dmaPage & 0xfe) << 16) | (unsigned(dmaAddress) << 1);
        const unsigned prefix = write ? length : 0;
        if (dmaMasked || (dmaMode & 0x0c) != (write ? 8 : 4) ||
            block != buffer.size() || prefix + count != block ||
            unsigned(dmaAddress) + count / 2 > 0x10000 ||
            base > ram.size() || count > ram.size() - base) return false;
        if (write) {
            std::copy_n(ram.data() + base, count, buffer.data() + prefix);
            if (vsdDataXferBlockToCard(card.get(), buffer.data(), block) != SdDataOk) return false;
            ++writes;
        } else {
            if (vsdDataXferBlockFromCard(card.get(), buffer.data(), block) != SdDataOk) return false;
            std::copy_n(buffer.data(), count, ram.data() + base);
            ++reads;
        }
        dmaAddress += dmaCount + 1;
        dmaCount = 0xffff;
        cursor = length = 0;
        return true;
    }

    void command(std::vector<uint8_t>& ram, uint8_t pageExtension) {
        const uint8_t cmd = regs[0x0a] & 0x3f;
        uint32_t arg = 0;
        for (unsigned i = 0; i != 4; ++i) arg |= uint32_t(regs[0x0b + i]) << (8 * i);
        std::array<uint8_t, 17> reply{};
        regs[9] &= 0x7f;
        regs[0x0f] = 0;
        if (!present()) {
            raise(4);
            return;
        }
        const auto type = vsdCommand(card.get(), cmd, arg, reply.data());
        if (type == SdReply48bits || type == SdReply48bitsAndBusy) {
            for (unsigned i = 0; i != 4; ++i) regs[0x0e - i] = reply[i + 1];
        }
        if (type == SdReply136bits) {
            if (cmd == 9) {
                // The 9110 driver accepts CSD structure 1, MMC specification 1 or 2.
                reply[1] = (reply[1] & 0xc3) | 0x08;
                reply[16] = vsdCRC7(reply.data(), 16);
            }
            cursor = 0;
            length = reply.size();
            std::copy(reply.begin(), reply.end(), buffer.begin());
        }
        if (cmd == 17 || cmd == 24) {
            if (type == SdReplyNone || vsdWriteRejected(cmd, reply.data()) ||
                !transfer(cmd == 24, ram, pageExtension)) {
                raise(4);
                return;
            }
            raise(3);
        } else {
            raise(type != SdReplyNone || cmd == 0 ? 1 : 4);
        }
    }
};

}
