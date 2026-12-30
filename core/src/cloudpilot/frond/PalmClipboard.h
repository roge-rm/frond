#pragma once

#include "device/HostClipboard.h"
#include "Feature.h"
#include "SuspendContextClipboardCopy.h"
#include "SuspendContextClipboardPaste.h"
#include "SuspendManager.h"

namespace frondDevice {

// Service only the 68k clipboard traps, immediately after RunEmulation on the guest thread.
inline bool ServicePalmClipboard(const HostClipboard& host) {
    if (!SuspendManager::IsSuspended()) return false;
    auto& request = SuspendManager::GetContext();
    constexpr size_t maxBytes = 3 * cbdMaxTextLength;
    switch (request.GetKind()) {
        case SuspendContext::clipboardCopy: {
            auto& copy = request.AsContextClipboardCopy();
            host.copy(copy.GetClipboardContent(), maxBytes);
            copy.Resume();
            return true;
        }
        case SuspendContext::clipboardPaste: {
            const auto text = host.paste(maxBytes);
            if (text) request.AsContextClipboardPaste().Resume(*text);
            else request.Cancel();
            return true;
        }
        default:
            return false;
    }
}

}  // namespace frondDevice
