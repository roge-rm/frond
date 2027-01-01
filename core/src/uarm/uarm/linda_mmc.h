#ifndef FROND_LINDA_MMC_H
#define FROND_LINDA_MMC_H

#include <array>
#include <cstdint>
#include <functional>

struct VSD;

class LindaMmc {
   public:
    using Interrupt = std::function<void(unsigned, bool)>;
    explicit LindaMmc(uint32_t cpuHz, Interrupt signal);
    ~LindaMmc();
    LindaMmc(const LindaMmc&) = delete;
    LindaMmc& operator=(const LindaMmc&) = delete;

    bool mount(bool locked);
    void unmount();
    void power(bool on);
    void setDoorOpen(bool open);
    bool doorOpen() const { return open; }
    bool present() const;
    bool access(unsigned offset, unsigned size, bool write, uint32_t& value);
    void advance(uint64_t now);
    uint64_t nextEvent() const;
    bool dmaReady(bool write) const;
    bool transferDma(bool write, uint8_t& byte);

   private:
    friend class LindaMachine;
    void resetCard();
    void startCommand(uint32_t value);
    void finishCommand();
    void finishData(uint32_t error);
    bool dataAccess(unsigned size, bool write, uint32_t& value);
    void updateInterrupts();
    uint32_t readResponse();
    uint64_t afterBits(uint32_t bits) const;

    const uint32_t cpuHz;
    Interrupt interrupt;
    VSD* card = nullptr;
    bool writeProtected = false;
    uint64_t epoch = 0, clocks = 0, commandAt = UINT64_MAX, wordAt = UINT64_MAX;
    uint64_t powerOffAt = UINT64_MAX;
    uint32_t control = 0, status = 0, number = 0, argument = 0;
    uint32_t sentNumber = 0, sentArgument = 0;
    bool startupOnly = false;
    uint32_t blockLength = 512, readTimeout = 0, writeTimeout = 0, divider = 0;
    uint32_t activeLength = 0, cursor = 0;
    bool open = false, powered = false, writing = false, multi = false;
    std::array<uint8_t, 512> block{};
    std::array<uint8_t, 16> response{};
    unsigned responseSize = 0, responseCursor = 0;
};

#endif
