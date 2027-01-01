#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

class LindaDataFlash {
public:
    static constexpr size_t pageSize = 528;
    static constexpr size_t pageCount = 8192;
    static constexpr size_t imageSize = pageSize * pageCount;

    using ReadyInterrupt = std::function<void(bool)>;

    explicit LindaDataFlash(uint32_t clockHz, ReadyInterrupt signal = {});
    bool loadRaw(const std::vector<uint8_t>& image);
    const std::vector<uint8_t>& rawImage() const { return flash; }

    void select(bool asserted, uint64_t now);
    uint8_t transfer(uint8_t input, uint64_t now);
    void spiWrite(uint8_t value, uint64_t now);
    uint8_t spiRead(uint64_t now);
    void advance(uint64_t now);
    bool ready() const { return pending == Operation::none; }
    uint64_t nextEvent() const { return completion; }

private:
    friend class LindaMachine;
    enum class Operation { none, copyToBuffer, compare, programErase, eraseBlock };

    void schedule(Operation operation, uint32_t microseconds, uint64_t now);
    size_t nextColumn();
    uint8_t status() const;

    uint32_t clockHz;
    ReadyInterrupt interrupt;
    std::vector<uint8_t> flash;
    std::array<std::array<uint8_t, pageSize>, 2> buffers;
    Operation pending = Operation::none;
    uint64_t completion = UINT64_MAX;
    size_t pendingPage = 0;
    unsigned pendingBuffer = 0;
    bool mismatch = false;

    uint32_t address = 0;
    unsigned addressBytes = 0;
    unsigned dummyBytes = 0;
    uint8_t opcode = 0;
    size_t column = 0;
    unsigned buffer = 0;
    bool selected = false;
    bool hasOpcode = false;
    std::array<uint8_t, 2> received{};
    size_t receivedCount = 0;
};
