#ifndef FROND_WIN_MACHINE_STOP_H
#define FROND_WIN_MACHINE_STOP_H

#include <cstdint>
#include <string>

enum class WinStop : uint8_t {
    running,
    budget,      // the clock budget ran out
    refused,     // an access the machine doesn't model
    idleNoWake,  // halted with no interrupt that can come
    undefined,   // the CPU took the undefined instruction exception
};

struct WinStopInfo {
    WinStop stop = WinStop::running;
    uint32_t pc = 0, address = 0, value = 0;
    uint8_t size = 0;
    bool write = false;
    std::string text;
};

#endif
