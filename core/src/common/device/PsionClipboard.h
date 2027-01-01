#pragma once

#include <memory>

#include "HostClipboard.h"
#include "../plp/PlpServices.h"

namespace frondDevice {

// One explicit transfer on the PLP owner thread. Keep the claimed link open until done.
// allowed must check the claim, focus and consent. The caller grants writes separately.
template <class Link = frondPlp::Host>
class PsionClipboard {
    using Bytes = frondPlp::Bytes;
    static constexpr auto path = frondPlp::Rclip::clipboardFile;
    static constexpr size_t maxBytes = 64 * 1024;

   public:
    enum class Result { ok, unavailable, unsupported, failed, uncertain };
    using Done = std::function<void(Result)>;

    static void Copy(Link& link, HostClipboard host, Done done) {
        if (!link.rfsv.IsOpen() || !host.active()) return done(Result::unavailable);
        link.rfsv.OpenRead(path, [&link, host, done](int32_t status, uint32_t handle) {
            if (status) return done(Result::failed);
            Read(link, host, done, handle, std::make_shared<Bytes>());
        });
    }

    static void Paste(Link& link, HostClipboard host, bool writable, Done done) {
        if (!writable || !link.rfsv.IsOpen() || !link.rclip.IsOpen()) return done(Result::unavailable);
        // Keep the write to one RFSV packet. Replace may have truncated the file even on a lost reply.
        const auto text = host.paste(maxBytes);
        if (!text) return done(Result::unavailable);
        const auto file = frondPlp::ClipboardFile(*text);
        if (file.size() > frondPlp::Rfsv32::readChunk || frondPlp::ClipboardText(file) != *text)
            return done(Result::unsupported);
        if (!host.active() || !link.rclip.IsOpen()) return done(Result::unavailable);
        link.rfsv.Replace(path, [&link, host, done, file](int32_t status, uint32_t handle) {
            if (status) return done(Result::uncertain);
            auto close = [&link, host, done, handle](int32_t writeError) {
                link.rfsv.CloseHandle(handle, [&link, host, done, writeError](int32_t error) {
                    if (writeError || error || !host.active() ||
                        !link.rclip.Notify([done](bool ok) { done(ok ? Result::ok : Result::uncertain); }))
                        done(Result::uncertain);
                });
            };
            if (!host.active() || !link.rclip.IsOpen()) return close(frondPlp::errCancelled);
            link.rfsv.WritePart(handle, file, close);
        });
    }

   private:
    static void Read(Link& link, HostClipboard host, Done done, uint32_t handle, std::shared_ptr<Bytes> file) {
        auto close = [&link, host, done, handle, file](Result result) {
            link.rfsv.CloseHandle(handle, [host, done, file, result](int32_t error) {
                if (error) return done(Result::failed);
                if (result != Result::ok) return done(result);
                if (!host.active()) return done(Result::unavailable);
                if (!Valid(*file)) return done(Result::unsupported);
                const auto text = frondPlp::ClipboardText(*file);
                if (text.empty() || text.size() > maxBytes) return done(Result::unsupported);
                done(host.copy(text, maxBytes) ? Result::ok : Result::failed);
            });
        };
        if (!host.active()) return close(Result::unavailable);
        link.rfsv.ReadPart(handle, [&link, host, done, handle, file, close](int32_t status, Bytes part) {
            if (status == frondPlp::errEof && part.empty()) return close(Result::ok);
            if (status) return close(Result::failed);
            if (part.empty()) return close(Result::ok);
            if (part.size() > maxBytes - file->size()) return close(Result::unsupported);
            file->insert(file->end(), part.begin(), part.end());
            Read(link, host, done, handle, file);
        });
    }

    // The plain text reader tolerates partial sections. Never replace host text with a partial read.
    static bool Valid(const Bytes& file) {
        if (file.size() < 21) return false;
        auto word = [&](size_t i) {
            return uint32_t(file[i]) | uint32_t(file[i + 1]) << 8 | uint32_t(file[i + 2]) << 16 |
                   uint32_t(file[i + 3]) << 24;
        };
        const size_t table = word(16);
        if (table < 20 || table >= file.size() || file[table] % 2 ||
            file[table] * 4u > file.size() - table - 1) return false;
        unsigned sections = 0;
        for (size_t i = 0; i < file[table]; i += 2) {
            if (word(table + 1 + i * 4) != 0x10000033) continue;
            const size_t pos = word(table + 5 + i * 4);
            if (++sections > 1 || pos < 20 || pos > file.size() - 4) return false;
            const size_t length = word(pos);
            if (length > file.size() - pos - 4) return false;
            const size_t end = pos + 4 + length;
            if (pos < table + 1 + file[table] * 4u && end > table) return false;
            for (size_t j = pos + 4; j < end; ++j)
                if (file[j] < 32 && !(file[j] >= 6 && file[j] <= 11) &&
                    file[j] != 15 && file[j] != 16 && (file[j] || j + 1 < end)) return false;
        }
        return sections == 1;
    }
};
}  // namespace frondDevice
