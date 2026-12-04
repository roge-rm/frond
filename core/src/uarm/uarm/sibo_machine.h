#pragma once

#include <memory>

#include "sibo_asic9.h"

namespace sibo {

class Machine {
public:
    explicit Machine(std::vector<uint8_t> firmware, size_t ramSize = 2u << 20,
                     uint32_t cpuHz = Asic9::oscillatorHz, Asic9::Pins* pins = nullptr,
                     bool fast = false, bool mx = false, bool asic1 = false);
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    void reset(bool cold);
    v30::Result step(uint64_t idleLimit = Asic9::oscillatorHz, bool skipHalt = true);
    Asic9& hardware() { return board->asic; }
    const Asic9& hardware() const { return board->asic; }
    const v30::Cpu& processor() const { return board->cpu; }
    bool sleeping() const { return standby; }
    uint64_t wakes() const { return wakeCount; }
    uint64_t clocks() const { return elapsed; }
    const std::vector<uint8_t>& romImage() const { return rom; }
    uint8_t* memory() { return ram.data(); }

private:
    struct Board {
        Board(std::vector<uint8_t>& ram, const std::vector<uint8_t>& rom, bool cold,
              uint32_t cpuHz, Asic9::Pins* pins, bool fast, bool mx, bool asic1);
        Asic9 asic;
        v30::Cpu cpu;
    };

    const std::vector<uint8_t> rom;
    std::vector<uint8_t> ram;
    const uint32_t cpuHz;
    Asic9::Pins* const pins;
    const bool fast, mx, asic1;
    std::unique_ptr<Board> board;
    uint64_t elapsed = 0, wakeCount = 0;
    bool standby = false;
};

}
