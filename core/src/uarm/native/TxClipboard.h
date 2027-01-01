#pragma once

#include <algorithm>
#include <array>
#include <exception>

#include "CPU.h"
#include "Defer.h"
#include "ReadOnlyGuest.h"
#include "device/HostClipboard.h"
#include "patch_dispatch.h"
#include "savestate/SavestateLoader.h"
#include "sync/PimRecord.h"
#include "syscall_dispatch.h"

namespace frondDevice {
class TxClipboard {
    // Save the CPU at FldPaste entry. The Palm owns its clipboard handle and heap.
    struct Registers {
        ArmCpu* cpu;
        Savestate<ChunkType> state;
        SavestateLoader<ChunkType> loader;
        void Save(Savestate<ChunkType>& s) { cpuPrepareInjectedCall(cpu, s); }
        void Save(SavestateProbe<ChunkType>& s) { cpuPrepareInjectedCall(cpu, s); }
        void Load(SavestateLoader<ChunkType>& l) { cpuFinishInjectedCall(cpu, l); }
        explicit Registers(ArmCpu* cpu) : cpu(cpu) { state.Save(*this); }
        ~Registers() { loader.Load(state.GetBuffer(), state.GetSize(), *this); }
    };
    SoC& soc;
    HostClipboard host;
    static constexpr uint32_t maxText = 1000;
    static constexpr uint32_t clipboardAdd = 0xc098, fieldPaste = 0xc188, addEntry = 0x2026632c;

    static bool Hook(void* ptr, uint32_t trap, uint32_t* regs) {
        auto& self = *static_cast<TxClipboard*>(ptr);
        auto* dispatch = self.soc.GetSyscallDispatch();
        if (syscallDispatchInProgress(dispatch) || syscallDispatchRecoveryActive(dispatch)) return true;
        auto* cpu = self.soc.GetCpu();
        if (!cpuAcquireNativeSession(cpu)) return true;
        Defer release([&] { cpuClearNativeRuntime(cpu); });
        if (trap == fieldPaste) {
            try {
                self.Paste(cpu, regs);
            } catch (const std::exception&) {
                // A refused checkpoint leaves the Palm's own Paste in control.
            }
        } else if (!regs[0] && regs[2] <= maxText && self.host.active()) {
            frondSync::Bytes bytes(regs[2]);
            if (bytes.empty() || cpuInspectRead(cpu, regs[1], bytes.data(), bytes.size()))
                self.host.copy(frondSync::PalmPimText(bytes), 3 * maxText);
        }
        return true;
    }

    static constexpr uint32_t task = 0x1ff02218;
    static bool UiTask(ArmCpu* cpu) {
        uint32_t owner{}, current{}, lock{};
        return cpuInspectRead(cpu, 0x1ff042b8, &owner, 4) && owner == task &&
               cpuInspectRead(cpu, 0x1ff042bc, &current, 4) && current == task &&
               cpuInspectRead(cpu, 0x1ff042c8, &lock, 4) && !lock;
    }

    void Paste(ArmCpu* cpu, uint32_t* regs) {
        // Only the stock T|X UI table. No host reads for background ClipboardGetItem calls.
        constexpr uint32_t base = 0x7e000000;
        uint32_t table{}, add{};
        if (!UiTask(cpu) || !cpuInspectRead(cpu, regs[9] - 12, &table, 4) || table != 0x1ff0a274 ||
            !cpuInspectRead(cpu, table + 0x98, &add, 4) || add != addEntry) return;
        const auto text = host.paste(3 * maxText);
        frondSync::Bytes bytes;
        if (!text || !frondSync::EncodePalmPimText(*text, bytes) || bytes.size() > maxText) return;
        // ClipboardAddItem copies its input. Keep the temporary buffer and stack outside RAM.
        std::array<uint8_t, 16384> scratch{};
        std::copy(bytes.begin(), bytes.end(), scratch.begin());
        std::array<uint8_t, 0x34> context{};
        uint32_t userSp{};
        if (!cpuInspectRead(cpu, task + 0x24, &userSp, 4) ||
            !cpuInspectRead(cpu, task + 0x40, context.data(), context.size())) return;

        // Restore the whole machine on a fault, timeout or change of UI task.
        ReadOnlyGuest transaction(soc);
        if (!Add(cpu, regs, base, scratch, bytes.size()) || !UiTask(cpu)) return;
        if (!cpuNativeBuffer(cpu, task + 0x24, &userSp, 4, true) ||
            !cpuNativeBuffer(cpu, task + 0x40, context.data(), context.size(), true)) return;
        if (host.active()) transaction.Commit();
    }

    static bool Add(ArmCpu* cpu, uint32_t* regs, uint32_t base, std::array<uint8_t, 16384>& scratch,
                    uint32_t length) {
        Registers saved(cpu);
        if (!cpuSetNativeScratch(cpu, base, scratch.data(), scratch.size())) return false;
        Defer unmap([&] { cpuSetNativeScratch(cpu, 0, nullptr, 0); });
        regs[0] = 0;
        regs[1] = length ? base : 0;
        regs[2] = length;
        regs[13] = base + scratch.size() - 64;
        cpuSetNativeStackBounds(cpu, base + 1024, base + scratch.size() - 4, 0, 0);
        if (!cpuStartNativeCall(cpu, addEntry)) return false;
        Defer finish([&] { cpuEndNativeCall(cpu); });
        for (unsigned i = 0; i < 1000000; ++i) {
            cpuCyclePure(cpu);
            auto reason = cpuGetSlowPathReason(cpu);
            if (reason & SLOW_PATH_REASON_NATIVE_FAULT) break;
            if (reason & SLOW_PATH_REASON_INJECTED_CALL_DONE) return true;
        }
        return false;
    }

   public:
    TxClipboard(SoC& soc, PatchDispatch* dispatch, HostClipboard host) : soc(soc), host(std::move(host)) {
        patchDispatchAddPatch(dispatch, clipboardAdd, Hook, nullptr, this);
        patchDispatchAddPatch(dispatch, fieldPaste, Hook, nullptr, this);
    }
};
}
