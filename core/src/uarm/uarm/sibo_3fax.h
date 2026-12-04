#pragma once

#include "sibo_asic9.h"
#include "hplx_pc_uart.h"

#include <filesystem>
#include <string>

#include <utility>

namespace sibo {

class ThreeFax final : public SerialSlave {
public:
    static constexpr unsigned romBytes = 1 << 20;

    ThreeFax();
    void connect(Asic9& board, unsigned channel);
    bool inserted() const { return !rom.empty(); }
    void load(std::vector<uint8_t> image, std::filesystem::path folder) {
        rom = std::move(image);
        output = std::move(folder);
    }

    void transmit(Frame frame, uint8_t value) override;
    uint8_t receive() override;
    uint64_t serialEvent() const override { return std::min({receiveAt, transmitAt, okAt}); }
    void advanceSerial(uint64_t now) override;

private:
    static constexpr uint64_t noEvent = std::numeric_limits<uint64_t>::max();
    static constexpr size_t maxPageBytes = 2 << 20;
    Asic9* asic = nullptr;
    HpLx::PcUart uart;
    uint64_t receiveAt = noEvent, transmitAt = noEvent, okAt = noEvent;
    std::vector<uint8_t> rom, page;
    std::filesystem::path output;
    std::deque<uint8_t> reply;
    std::string command;
    bool connected = false, receivingPage = false, escaped = false, invalidPage = false;

    void resetUart();
    void updateReceive();
    uint64_t characterClocks() const;
    void writeByte(uint8_t value);
    void hostByte(uint8_t value);
    void respond(std::string_view text);
    void executeCommand();
    uint8_t readMemory(uint32_t at);
    void writeMemory(uint32_t at, uint8_t value);
    uint32_t address = 0;
    unsigned addressBytes = 0;
    uint8_t control = 0;
};

}
