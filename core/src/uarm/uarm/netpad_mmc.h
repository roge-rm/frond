#ifndef FROND_NETPAD_MMC_H
#define FROND_NETPAD_MMC_H

#include <array>
#include <cstdint>
#include <string>

#include "sdcard.h"

class NetPadMmc {
   public:
    static constexpr unsigned storeSlot = 0;

    bool mount(SdCardStore& card, bool locked);
    void eject();
    bool present() const;
    void resetInterface();
    void power(bool on);
    bool access(unsigned offset, unsigned width, bool write, uint32_t& value, uint64_t ns);
    void advance(uint64_t ns);
    uint64_t nextEvent() const { return transferAt; }

    template <class A> void state(A& a, SdCardStore& card, bool allowSwap, bool& swapped) {
        const bool live = present(), liveLock = locked;
        bool mounted = live;
        std::string id = mounted ? card.getId() : "";
        uint32_t sectors = mounted ? sectorCount : 0;
        a.DoBool(mounted).Do32(sectors).DoString(id, 64).DoBool(locked);
        a.DoBool(powered).DoBool(idle).Do16(control).Do16(divider).Do16(shiftOut)
            .Do64(transferAt).Do64(busyUntil).Do8(txHead).Do8(txCount).Do8(rxHead).Do8(rxCount)
            .DoBuffer16(tx.data(), tx.size()).DoBuffer16(rx.data(), rx.size())
            .DoBuffer(txBytes.data(), txBytes.size()).Do8(commandSize)
            .DoBuffer(cmd.data(), cmd.size()).DoBuffer(block.data(), block.size()).DoEnum(writePhase, 3)
            .Do32(sector).Do32(eraseFirst).Do32(eraseLast).Do16(writeBytes).Do16(replyHead).Do16(replySize)
            .DoBuffer(reply.data(), reply.size());
        a.Require((mounted ? suitableSize(sectors) : sectors == 0 && id.empty()) &&
                      txHead < fifoDepth && txCount <= fifoDepth && rxHead < fifoDepth && rxCount <= fifoDepth &&
                      (transferAt == UINT64_MAX) == (txCount == 0) &&
                      commandSize < cmd.size() && replyHead < reply.size() &&
                      replySize <= reply.size() - replyHead && (replySize || replyHead == 0) &&
                      (writePhase == WritePhase::data ? writeBytes < block.size() : writeBytes == 0) &&
                      (writePhase == WritePhase::none || (mounted && sector < sectors)) &&
                      (eraseFirst == UINT32_MAX || (mounted && eraseFirst < sectors)) &&
                      (eraseLast == UINT32_MAX || (mounted && eraseLast < sectors)),
                  "MMC transfer");
        if constexpr (A::loading) {
            if (a.ok()) {
                for (unsigned n = 0; n < txCount; ++n) {
                    const auto width = txBytes[(txHead + n) % fifoDepth];
                    a.Require(width == 1 || width == 2, "MMC word width");
                }
            }
            const bool matches = mounted == live && (!mounted ||
                (sectors == sectorCount && id == card.getId()));
            a.Require(matches || allowSwap, "MMC image identity");
            swapped = !matches;
            if (swapped) {
                locked = liveLock;
                idle = true;
                busyUntil = 0;
                clearFifos();
                clearTransaction();
                eraseFirst = eraseLast = UINT32_MAX;
            }
        }
    }

   private:
    enum class WritePhase { none, token, data };
    static constexpr unsigned blockBytes = 512, fifoDepth = 16;
    static bool suitableSize(uint32_t sectors);
    void clearTransaction();
    void clearFifos();
    void startTransfer(uint64_t ns);
    uint8_t exchange(uint8_t byte, uint64_t ns);
    void handleCommand();
    void readRegister(bool csd);
    void push(uint8_t value);
    void queueData(const uint8_t* data, unsigned bytes);

    SdCardStore* store = nullptr;
    uint64_t epoch = 0;
    uint32_t sectorCount = 0, sector = 0, eraseFirst = UINT32_MAX, eraseLast = UINT32_MAX;
    bool locked = false, powered = false, idle = true;
    uint16_t control = 0, divider = 0, shiftOut = UINT16_MAX;
    uint64_t transferAt = UINT64_MAX, busyUntil = 0;
    uint8_t txHead = 0, txCount = 0, rxHead = 0, rxCount = 0;
    std::array<uint16_t, fifoDepth> tx{}, rx{};
    std::array<uint8_t, fifoDepth> txBytes{};
    uint8_t commandSize = 0;
    std::array<uint8_t, 6> cmd{};
    std::array<uint8_t, blockBytes + 2> block{};
    WritePhase writePhase = WritePhase::none;
    uint16_t writeBytes = 0, replyHead = 0, replySize = 0;
    std::array<uint8_t, blockBytes + 6> reply{};
};

#endif
