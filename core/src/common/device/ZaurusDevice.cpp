#include "ZaurusDevice.h"
#ifndef _WIN32
#include "ZaurusPcLinkFiles.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>

namespace frondDevice {
namespace {
using Code = ErrorCode;
namespace pc = zaurusPcLink;

Entry Convert(const pc::Entry& item) {
    Entry entry;
    entry.name = item.name;
    entry.folder = item.directory;
    if (!entry.folder) entry.size = item.size;
    return entry;
}

class Zaurus final : public Session, public pc::Stream {
   public:
    Zaurus(ByteLink& link, Access access, int timeout) : Session(access), link(link), timeout(timeout) {
        info.family = Family::zaurus;
        capabilities.files = true;
    }

    Error Start() {
        return RunFile({}, [&] {
            client = std::make_unique<pc::Client>(*this, pc::RemovableVolumes::Discover(), ReadOnly());
        });
    }

   private:
    ByteLink& link;
    const int timeout;
    std::unique_ptr<pc::Client> client;
    std::mutex mutex;
    std::condition_variable wake;

    void DoWake() override {
        link.Wake();
        std::lock_guard<std::mutex> lock(mutex);
        wake.notify_one();
    }
    Error DoIdle(int ms) override {
        std::unique_lock<std::mutex> lock(mutex);
        wake.wait_for(lock, std::chrono::milliseconds(ms), [&] { return Cancelled(); });
        return Cancelled() ? Error{Code::cancelled} : Error{};
    }
    [[noreturn]] void Stop(Code code) {
        SetUnusable();
        throw code;
    }
    void CheckCancelled() override {
        if (Cancelled()) Stop(Code::cancelled);
    }

    template<class IO>
    void Transfer(size_t size, IO io) {
        // Never send cleanup packets into an interrupted SMB frame.
        if (!Usable()) Stop(Code::disconnected);
        const uint64_t limit = uint64_t(timeout) * 1000000;
        auto last = link.NowNs();
        for (size_t pos = 0; pos < size;) {
            CheckCancelled();
            const auto elapsed = link.NowNs() - last;
            if (elapsed >= limit) Stop(Code::timedOut);
            const auto n = io(pos, size - pos, int((limit - elapsed + 999999) / 1000000));
            CheckCancelled();
            if (n < 0) Stop(Code::disconnected);
            if (!n) continue;
            if (size_t(n) > size - pos) Stop(Code::badData);
            pos += size_t(n);
            last = link.NowNs();
        }
    }
    void Send(const uint8_t* data, size_t size) override {
        Transfer(size, [&](size_t pos, size_t left, int ms) { return link.Write(data + pos, left, ms); });
    }
    void Receive(uint8_t* data, size_t size) override {
        Transfer(size, [&](size_t pos, size_t left, int ms) { return link.Read(data + pos, left, ms); });
    }

    template<class Call>
    Error RunFile(const std::string& path, Call call) {
        try {
            call();
            return {};
        } catch (const pc::Failure& failure) {
            if (failure.code == Code::badData || failure.code == Code::cancelled ||
                failure.code == Code::incomplete || failure.code == Code::uncertain) SetUnusable();
            if (!failure.temporary.empty())
                return {Code::incomplete, failure.temporary.substr(failure.temporary.find('/')), 0, false, failure.what()};
            if (!client || !client->Publishing())
                return {failure.code, path, 0, failure.code != Code::uncertain && failure.code != Code::incomplete,
                        failure.what()};
        } catch (Code code) {
            SetUnusable();
            if (!client || !client->Publishing()) return {code, path};
        } catch (const std::exception&) {
            SetUnusable();
            if (!client || !client->Publishing()) return {Code::badData, path};
        }
        SetUnusable();
        return {Code::uncertain, path, 0, false, "The Zaurus didn't confirm the change."};
    }

    static std::string Remote(const Path& p) {
        if (!p.media.empty()) throw pc::Failure(Code::changed, "PC Link can't identify the card.");
        if (!pc::RemovableVolumes::Discover().Contains(p.volume))
            throw pc::Failure(Code::notFound, "Unknown Zaurus volume.");
        return p.path == "/" ? p.volume : p.volume + p.path;
    }

    Result<std::vector<Volume>> DoVolumes() override {
        Result<std::vector<Volume>> out;
        out.error = RunFile({}, [&] {
            for (const auto& item : client->List("", pc::Client::Listing::complete)) {
                if (!item.directory) continue;
                Volume v;
                v.id = v.label = item.name;
                v.removable = v.id != "Internal_Disk" && v.id != "Main_Memory";
                v.caseSensitive = false;
                v.can.list = v.can.read = true;
                v.can.write = v.can.makeFolder = v.can.remove = v.can.rename = !ReadOnly();
                out.value.push_back(std::move(v));
            }
        });
        return out;
    }
    Result<std::vector<Entry>> DoList(const Path& path) override {
        Result<std::vector<Entry>> out;
        out.error = RunFile(path.path, [&] {
            for (const auto& item : client->List(Remote(path), pc::Client::Listing::complete)) out.value.push_back(Convert(item));
        });
        return out;
    }
    Result<Entry> DoStat(const Path& p) override {
        Result<Entry> out;
        out.error = RunFile(p.path, [&] {
            const auto remote = Remote(p);
            const auto split = remote.rfind('/');
            const auto name = remote.substr(split + 1);
            const auto parent = split == std::string::npos ? std::string{} : remote.substr(0, split);
            for (const auto& item : client->List(parent, pc::Client::Listing::complete)) {
                const auto fold = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; };
                if (std::equal(item.name.begin(), item.name.end(), name.begin(), name.end(),
                               [&](unsigned char a, unsigned char b) { return fold(a) == fold(b); })) {
                    out.value = Convert(item);
                    return;
                }
            }
            throw pc::Failure(Code::notFound, "The Zaurus entry wasn't found.");
        });
        return out;
    }
    Result<uint64_t> DoRead(const Path& file, const Sink& sink) override {
        Result<uint64_t> out;
        out.error = RunFile(file.path, [&] {
            client->Receive(Remote(file), [&](const uint8_t* bytes, size_t count) {
                if (!sink(bytes, count)) return false;
                out.value += count;
                return true;
            });
        });
        return out;
    }
    Result<uint64_t> DoWrite(const Path& file, WriteMode mode, const Source& source) override {
        if (mode != WriteMode::create) return {{Code::unsupported, file.path}};
        Result<uint64_t> out;
        out.error = RunFile(file.path, [&] {
            client->Send(Remote(file), [&](uint8_t* bytes, size_t max) {
                const auto n = source(bytes, max);
                if (n > 0 && size_t(n) <= max) out.value += uint64_t(n);
                return n;
            });
        });
        return out;
    }
    Error DoMakeFolder(const Path& folder) override {
        return RunFile(folder.path, [&] { client->MakeFolder(Remote(folder)); });
    }
    Error DoRename(const Path& from, const Path& to) override {
        return RunFile(from.path, [&] { client->Rename(Remote(from), Remote(to)); });
    }
    Error DoRemove(const Path& path) override {
        const auto item = DoStat(path);
        if (!item.ok()) return item.error;
        return RunFile(path.path, [&] { client->Remove(Remote(path), item.value.folder); });
    }
};
}  // namespace

Result<std::unique_ptr<Session>> OpenZaurus(ByteLink& link, Access access, int timeoutMs) {
    if (timeoutMs <= 0) return {{ErrorCode::refused}};
    auto device = std::make_unique<Zaurus>(link, access, timeoutMs);
    auto error = device->Start();
    if (!error.ok()) return {error};
    return {{}, std::move(device)};
}
}  // namespace frondDevice
#else
namespace frondDevice {
Result<std::unique_ptr<Session>> OpenZaurus(ByteLink&, Access, int) { return {{ErrorCode::unsupported}}; }
}
#endif
