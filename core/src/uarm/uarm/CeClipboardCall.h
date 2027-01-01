#pragma once

#include <cstdint>

struct ArmCpu;

// Only the guest thread registers a handler. It lasts for one run and stays out of saves.
namespace frondDevice {
struct CeClipboardCall {
    using Transfer = uint32_t (*)(void*, uint32_t, uint32_t, uint32_t);
    ArmCpu* cpu;
    void* context;
    Transfer transfer;
    inline static thread_local CeClipboardCall* current = nullptr;
};
}
