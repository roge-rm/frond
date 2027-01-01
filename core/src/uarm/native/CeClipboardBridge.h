#pragma once

#include "CPU.h"
#include "CeClipboardCall.h"
#include "device/CeClipboard.h"

namespace frondDevice {
struct CeClipboardBridge {
    ArmCpu* cpu;
    const HostClipboard& host;

    static uint32_t Transfer(void* context, uint32_t op, uint32_t address, uint32_t bytes) {
        auto& self = *static_cast<CeClipboardBridge*>(context);
        if ((op != 1 && op != 2) || !address || (address & 1) || bytes < 2 || (bytes & 1) ||
            bytes > 2 * CeClipboard::maxUnits || uint64_t(address) + bytes > 0x100000000ull) return 0;
        // Reject the entire request before host access if a page isn't writable user RAM.
        if (!cpuInspectWritableRamRange(self.cpu, address, bytes, false)) return 0;
        if (op == 1) {
            std::vector<uint8_t> data(bytes);
            if (!cpuNativeBuffer(self.cpu, address, data.data(), bytes, false, false)) return 0;
            return CeClipboard::copy(self.host, data.data(), bytes) ? bytes : 0;
        }
        auto data = CeClipboard::paste(self.host);
        if (!data || data->size() > bytes) return 0;
        return cpuNativeBuffer(self.cpu, address, data->data(), data->size(), true, false) ? data->size() : 0;
    }
};
}
