#pragma once

#include <algorithm>
#include <tuple>
#include "PsionDevice.h"
#include "../device_type5.h"
#include "../plp/PlpServices.h"
#include "../storage/FatNames.h"

namespace frondDevice {

// One cable, owned by the caller. Attach Cable() before Open and detach before destruction.
// Wait advances the UART and guest clock. Only Wake runs on another thread.
class Nokia9210Session final : public Session {
   public:
    Nokia9210Session(int type, Access access, PsionLine& line)
        : Session(access), line(line), host([&line] { return line.NowNs(); }, Options()) {
        if (!deviceTypeIsLinda5(type)) {
            SetUnusable();
            return;
        }
        info.family = Family::nokiaSymbian;
        info.maker = "Nokia";
        info.model = type == deviceTypeNokia9210 ? "9210" : "9210i";
        info.nativeType = type;
        host.ncp.permit = [this](const std::string& server, const frondPlp::Bytes& request) {
            return server == "SYS$RFSVU" && (!ReadOnly() || PsionOnlyReads("SYS$RFSV", request));
        };
    }

    frondPlp::Host& Cable() { return host; }

    Error Open() {
        if (std::this_thread::get_id() != openingThread || opening) return Failure(ErrorCode::busy);
        if (Cancelled()) return Failure(ErrorCode::cancelled);
        if (!Usable() || capabilities.files) return Failure(ErrorCode::refused);
        opening = true;
        host.Start();
        auto error = Wait([&] { return host.ncp.Ready(); });
        if (error.ok())
            error = Ask([&](auto done) {
                host.rfsv.Open([done](bool ok) { done(ok ? 0 : frondPlp::errDisconnected); });
            });
        if (error.ok()) {
            uint32_t drives{};
            error = Ask([&](auto done) { host.rfsv.DriveList(done); }, drives);
            if (error.ok() && !(drives & 4)) error = Failure(ErrorCode::unsupported);
        }
        if (!error.ok()) SetUnusable();
        opening = false;
        capabilities.files = error.ok();
        return error;
    }

   private:
    const std::thread::id openingThread = std::this_thread::get_id();
    bool opening = false;
    PsionLine& line;
    frondPlp::Host host;
    static frondPlp::Link::Options Options() {
        frondPlp::Link::Options options;
        options.peer = frondPlp::Peer::nokia9210;
        return options;
    }

    static Error Failure(ErrorCode code, int32_t native = 0) {
        return {code, {}, native, true, code == ErrorCode::cancelled ? "Cancelled." :
            code == ErrorCode::alreadyExists ? "That name is already taken." :
            code == ErrorCode::busy ? "The Nokia file service is busy." :
            code == ErrorCode::notFound ? "The file or folder wasn't found." :
            code == ErrorCode::timedOut ? "The Nokia cable timed out." :
            code == ErrorCode::refused ? "The Nokia refused this request." :
            "The Nokia file service could not complete the request."};
    }

    void DoWake() override { line.Wake(); }

    Error DoIdle(int ms) override {
        if (opening) return Failure(ErrorCode::busy);
        if (!capabilities.files || !host.rfsv.IsOpen()) return Failure(ErrorCode::disconnected);
        const auto end = line.NowNs() + uint64_t(std::max(ms, 0)) * 1000000;
        return Wait([&] { return line.NowNs() >= end; }, end);
    }

    template<class Ready>
    Error Wait(Ready ready, uint64_t end = 0, bool drain = false) {
        if (!end) end = line.NowNs() + 20'000'000'000ULL;
        while (!ready()) {
            host.Service();
            if (ready()) break;
            ErrorCode reason = ErrorCode::none;
            if (!drain && Cancelled()) reason = ErrorCode::cancelled;
            else if (line.NowNs() >= end) reason = ErrorCode::timedOut;
            else if (host.link.GetState() == frondPlp::Link::State::down || !line.Wait(1))
                reason = ErrorCode::disconnected;
            if (reason != ErrorCode::none) {
                // NCP drains outstanding callbacks while their results are still in scope.
                SetUnusable();
                host.link.Stop();
                return Failure(reason);
            }
        }
        return {};
    }

    template<class Start, class... Values>
    Error Ask(Start start, Values&... values) {
        if (!host.ncp.Ready() || (capabilities.files && !host.rfsv.IsOpen())) {
            SetUnusable();
            return Failure(ErrorCode::disconnected);
        }
        // NCP retains the Open callback for the lifetime of the channel.
        using Reply = std::tuple<int32_t, Values...>;
        auto result = std::make_shared<std::optional<Reply>>();
        start([result](int32_t status, Values... data) {
            if (!*result) result->emplace(status, std::move(data)...);
        });
        // Drain the pending reply even after Cancel so we can close a handle and undo a partial create.
        auto error = Wait([&] { return result->has_value(); }, 0, !opening);
        if (!error.ok()) return error;
        int32_t status;
        std::tie(status, values...) = std::move(**result);
        if (!status) return {};
        using namespace frondPlp;
        if (status == errDisconnected) SetUnusable();
        return Failure(status == errDisconnected ? ErrorCode::disconnected :
            status == errNotFound || status == errPathNotFound ? ErrorCode::notFound :
            status == errAlreadyExists ? ErrorCode::alreadyExists :
            status == errInUse || status == -16 ? ErrorCode::busy :
            status == errAccessDenied ? ErrorCode::refused :
            status == errCorrupt ? ErrorCode::badData : ErrorCode::failed, status);
    }

    bool PathOnC(const Path& p, std::string& name) const {
        if (!capabilities.files || p.volume != "C" || !p.media.empty() ||
            p.path.find_first_of("\\:*?\"<>|") != std::string::npos ||
            std::any_of(p.path.begin(), p.path.end(), [](unsigned char c) { return c < 32; })) return false;
        name = "C:" + p.path;
        std::replace(name.begin(), name.end(), '/', '\\');
        const auto wide = frondStorage::fat::utf16(name);
        return wide.size() <= 255 && frondStorage::fat::utf8(wide) == name;
    }

    Result<std::vector<Volume>> DoVolumes() override {
        if (!capabilities.files || !host.rfsv.IsOpen()) return {Failure(ErrorCode::disconnected)};
        Volume c;
        c.id = "C";
        c.can.list = c.can.read = true;
        c.can.write = c.can.remove = !ReadOnly();
        c.maxPath = c.maxName = 253;
        c.forbidden = "\\:*?\"<>|";
        c.caseSensitive = false;
        return {{}, {c}};
    }

    Error Close(uint32_t handle, Error error) {
        if (!Usable()) return error;
        auto close = Ask([&](auto done) { host.rfsv.CloseHandle(handle, done); });
        return error.ok() ? close : error;
    }

    Result<std::vector<Entry>> DoList(const Path& p) override {
        std::string path;
        if (!PathOnC(p, path)) return {Failure(ErrorCode::refused)};
        if (path.back() != '\\') path += '\\';
        uint32_t handle{};
        auto error = Ask([&](auto done) { host.rfsv.OpenDir(path, done); }, handle);
        if (!error.ok()) return {error};
        std::vector<Entry> entries;
        bool skipped = false;
        for (size_t pages = 0;; ++pages) {
            if (pages == 65536) { error = Failure(ErrorCode::badData); break; }
            if (Cancelled()) { error = Failure(ErrorCode::cancelled); break; }
            std::vector<frondPlp::DirEntry> page;
            bool whole = false;
            error = Ask([&](auto done) { host.rfsv.ReadDir(handle, done); }, page, whole);
            if (error.native == frondPlp::errEof) { error = {}; break; }
            if (!error.ok()) break;
            if (!whole) skipped = true;
            if (page.size() > 65536 - entries.size()) {
                error = Failure(ErrorCode::badData);
                break;
            }
            for (const auto& item : page) {
                Entry e;
                e.name = item.name;
                e.folder = item.attributes & frondPlp::Rfsv32::directory;
                if (!e.folder) e.size = item.size;
                entries.push_back(std::move(e));
            }
        }
        error = Close(handle, error);
        if (error.ok() && skipped)
            error = {ErrorCode::incomplete, p.path, 0, true, "Some file names could not be read."};
        if (!error.ok() && !entries.empty()) error.code = ErrorCode::incomplete;
        return {error, std::move(entries)};
    }

    Result<Entry> DoStat(const Path& p) override {
        std::string name;
        if (p.path == "/" || !PathOnC(p, name)) return {Failure(ErrorCode::refused)};
        const auto slash = p.path.rfind('/');
        Path parent = p;
        parent.path.resize(std::max<size_t>(slash, 1));
        const auto listing = DoList(parent);
        if (!listing.ok()) return {listing.error};
        const auto leaf = p.path.substr(slash + 1);
        for (const auto& entry : listing.value)
            if (entry.name == leaf) return {{}, entry};
        return {Failure(ErrorCode::notFound)};
    }

    Result<uint64_t> DoRead(const Path& p, const Sink& sink) override {
        std::string path;
        if (!PathOnC(p, path) || !sink || p.path == "/") return {Failure(ErrorCode::refused)};
        uint32_t handle{};
        auto error = Ask([&](auto done) { host.rfsv.OpenRead(path, done); }, handle);
        if (!error.ok()) return {error};
        uint64_t total = 0;
        while (true) {
            if (Cancelled()) { error = Failure(ErrorCode::cancelled); break; }
            frondPlp::Bytes part;
            error = Ask([&](auto done) { host.rfsv.ReadPart(handle, done); }, part);
            if (error.native == frondPlp::errEof) { error = {}; break; }
            if (!error.ok() || part.empty()) break;
            if (part.size() > frondPlp::Rfsv32::readChunk) { error = Failure(ErrorCode::badData); break; }
            if (Cancelled() || !sink(part.data(), part.size())) { error = Failure(ErrorCode::cancelled); break; }
            total += part.size();
        }
        return {Close(handle, error), total};
    }

    Result<uint64_t> DoWrite(const Path& p, WriteMode mode, const Source& source) override {
        if (mode != WriteMode::create) return {Failure(ErrorCode::unsupported)};
        std::string path;
        if (!PathOnC(p, path) || !source || p.path == "/") return {Failure(ErrorCode::refused)};
        uint32_t handle{};
        auto error = Ask([&](auto done) { host.rfsv.Create(path, done); }, handle);
        if (!error.ok()) {
            if (!Usable() || error.code == ErrorCode::badData) return {Uncertain(p.path)};
            return {error};
        }
        uint64_t total = 0;
        for (;;) {
            frondPlp::Bytes part(frondPlp::Rfsv32::readChunk);
            const auto n = Cancelled() ? -1L : source(part.data(), part.size());
            if (n < 0 || Cancelled()) { error = Failure(ErrorCode::cancelled); break; }
            if (!n) break;
            if (size_t(n) > part.size()) { error = Failure(ErrorCode::badData); break; }
            part.resize(n);
            error = Ask([&](auto done) { host.rfsv.WritePart(handle, part, done); });
            if (!error.ok()) break;
            total += part.size();
        }
        error = Close(handle, error);
        if (error.ok() && Cancelled()) error = Failure(ErrorCode::cancelled);
        if (!error.ok()) {
            const bool removed = Usable() && DoRemove(p).ok();
            if (!removed)
                return {{ErrorCode::incomplete, p.path, error.native, false, "A partial file may remain on the Nokia."}, total};
        }
        return {error, total};
    }

    static Error Uncertain(const std::string& path) {
        return {ErrorCode::uncertain, path, 0, false, "Check the file on the Nokia before trying again."};
    }

    Error DoRemove(const Path& p) override {
        std::string path;
        if (!PathOnC(p, path) || p.path == "/") return Failure(ErrorCode::refused);
        auto error = Ask([&](auto done) { host.rfsv.Delete(path, done); });
        return Usable() ? error : Uncertain(p.path);
    }
};

}  // namespace frondDevice
