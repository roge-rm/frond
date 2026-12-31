#pragma once

#include <functional>
#include <optional>
#include <string>

namespace frondDevice {

// Synchronous UTF-8 text only. The host checks consent and focus on the calling thread.
// An unavailable clipboard is distinct from empty text. No clipboard state is saved.
struct HostClipboard {
    std::function<bool()> allowed;
    std::function<std::optional<std::string>()> read;
    std::function<bool(const std::string&)> write;

    bool active() const { return allowed && allowed(); }

    std::optional<std::string> paste(size_t maxBytes) const {
        if (!read || !active()) return {};
        auto text = read();
        if (!text || !active() || text->size() > maxBytes || text->find('\0') != std::string::npos) return {};
        size_t out = 0;
        for (size_t i = 0; i < text->size(); ++i) {
            char c = (*text)[i];
            if (c == '\r') {
                if (i + 1 < text->size() && (*text)[i + 1] == '\n') ++i;
                c = '\n';
            }
            (*text)[out++] = c;
        }
        text->resize(out);
        return text;
    }

    bool copy(const std::string& text, size_t maxBytes) const {
        return write && text.size() <= maxBytes && text.find('\0') == std::string::npos && active() && write(text);
    }
};

}  // namespace frondDevice
