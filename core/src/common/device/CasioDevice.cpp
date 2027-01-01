#include "CasioDevice.h"
#include "CasioPim.h"

#include <algorithm>
#include <numeric>

namespace frondDevice {
namespace {
using Bytes = std::vector<uint8_t>;
using Code = ErrorCode;

void word(Bytes& b, uint16_t value) {
    b.push_back(value >> 8);
    b.push_back(value);
}
void number(Bytes& b, uint32_t value) {
    word(b, value >> 16);
    word(b, value);
}
uint16_t get16(const Bytes& b, size_t i) { return uint16_t(b[i]) << 8 | b[i + 1]; }
uint32_t get32(const Bytes& b, size_t i) { return uint32_t(get16(b, i)) << 16 | get16(b, i + 2); }

constexpr char forbidden[] = "\\/:*?\"<>|";
Error failure(const Bytes& b) {
    int32_t error = int32_t(get32(b, 14));
    return {error == 2 || error == 3 ? Code::notFound : error == 5 ? Code::refused :
            error == 112 ? Code::noSpace : error == 80 || error == 183 ? Code::alreadyExists : Code::failed, {}, error};
}

// WIL uses byte lengths including the terminating UTF-16 zero.
bool path(Bytes& out, const Path& p, bool list) {
    if (p.volume != "root" || !p.media.empty() || p.path.size() > 1036 ||
        p.path.find_first_of("\\:*?\"<>|") != std::string::npos) return false;
    out.resize(2);
    for (size_t i = 0; i < p.path.size();) {
        uint32_t c = uint8_t(p.path[i++]);
        if (c < 32 || c >= 245 || (c >= 128 && c < 194)) return false;
        if (c >= 194) {
            unsigned n = c < 224 ? 1 : c < 240 ? 2 : 3;
            c &= 63 >> n;
            for (unsigned j = 0; j < n; ++j) {
                if (i == p.path.size() || (p.path[i] & 192) != 128) return false;
                c = c * 64 + (p.path[i++] & 63);
            }
            if ((n == 2 && c < 2048) || (n == 3 && c < 65536) ||
                (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff) return false;
        }
        if (c > 65535) {
            c -= 65536;
            word(out, 0xd800 + (c >> 10));
            word(out, 0xdc00 + (c & 1023));
        } else word(out, c == '/' ? 92 : c);
    }
    if (list) {
        if (p.path != "/") word(out, 92);
        word(out, '*');
    }
    if (out.size() > 520) return false;
    out[0] = out.size() >> 8;
    out[1] = out.size();
    word(out, 0);
    return true;
}

bool decode(const Bytes& b, Entry& item) {
    if (b.size() < 64 || b.size() > 580 || b.size() % 2 ||
        get16(b, 58) != b.size() - 60 || get16(b, b.size() - 2)) return false;
    auto attr = get32(b, 18);
    item.folder = attr & 16;
    item.attributes = (attr & 7) | ((attr & 32) ? Attribute::archive : 0u);
    if (!item.folder) item.size = (uint64_t(get32(b, 46)) << 32) | get32(b, 50);
    for (size_t i = 60; i < b.size() - 2; i += 2) {
        uint32_t c = get16(b, i);
        if (c < 32) return false;
        if (c >= 0xd800 && c <= 0xdfff) {
            if (c >= 0xdc00) return false;
            i += 2;
            auto low = get16(b, i);
            if (low < 0xdc00 || low >= 0xe000) return false;
            c = 65536 + ((c - 0xd800) << 10) + low - 0xdc00;
        }
        if (c < 128) item.name += char(c);
        else {
            if (c > 65535) {
                item.name += char(240 | (c >> 18));
                item.name += char(128 | ((c >> 12) & 63));
            } else if (c >= 2048) item.name += char(224 | (c >> 12));
            if (c >= 2048) item.name += char(128 | ((c >> 6) & 63));
            else item.name += char(192 | (c >> 6));
            item.name += char(128 | (c & 63));
        }
    }
    return item.name != "." && item.name != ".." && item.name.find_first_of(forbidden) == std::string::npos;
}

struct Wil {
    std::shared_ptr<ByteLink> link;
    std::function<bool()> cancelled;

    Error transfer(uint8_t* p, size_t n, bool send) {
        auto start = link->NowNs();
        while (n) {
            if (cancelled()) return {Code::cancelled};
            long got = send ? link->Write(p, n, 100) : link->Read(p, n, 100);
            if (got < 0) return {Code::disconnected};
            if (size_t(got) > n) return {Code::badData};
            p += got;
            n -= got;
            if (got) start = link->NowNs();
            else if (link->NowNs() - start >= 8000000000ULL) return {Code::timedOut};
        }
        return {};
    }

    Error handshake() {
        for (int i = 0; i < 2; ++i) {
            uint8_t byte;
            auto err = transfer(&byte, 1, false);
            if (!err.ok()) return err;
            if (byte != 0x55) return {Code::badData};
            if (!(err = transfer(&byte, 1, true)).ok()) return err;
        }
        return {};
    }

    Error call(uint16_t cmd, const Bytes& body, Bytes& b) {
        if (body.size() > 4096) return {Code::badData};
        Bytes frame{0x10, 0};
        word(frame, 10 + body.size());
        word(frame, cmd);
        word(frame, std::accumulate(body.begin(), body.end(), 0u));
        word(frame, std::accumulate(frame.begin(), frame.end(), 0u));
        frame.insert(frame.end(), body.begin(), body.end());
        Error err = transfer(frame.data(), frame.size(), true);
        if (!err.ok()) return err;
        b.resize(10);
        for (unsigned i = 0; ; ++i) {
            if (i == 16) return {Code::badData};
            if (!(err = transfer(b.data(), 1, false)).ok()) return err;
            if (b[0] != 0x55) break;
        }
        if (!(err = transfer(b.data() + 1, 9, false)).ok()) return err;
        auto n = get16(b, 2);
        // Casio echoes the request sums. They do not cover the reply data.
        if (b[0] != 0x11 || !std::equal(frame.begin() + 4, frame.begin() + 10, b.begin() + 4) ||
            n < 18 || (cmd != 0x106 && n > 4096)) return {Code::badData};
        b.resize(n);
        return transfer(b.data() + 10, n - 10, false);
    }
};

class Casio : public Session {
    Wil wil;
   public:
    explicit Casio(std::shared_ptr<ByteLink> link, Access access)
        : Session(access), wil{std::move(link), [this]{return Cancelled();}} {}
    ~Casio() override { wil.link->Close(); }
    Error start() {
        Bytes b;
        Error err = wil.handshake();
        if (err.ok()) err = wil.call(0x301, {}, b);
        if (!err.ok()) return err;
        if (get32(b,10) != 0x10000) return {Code::unsupported};
        info.family = Family::casio;
        info.maker = "Casio";
        capabilities.files = true;
        for (auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks})
            capabilities.pim.push_back({kind, !ReadOnly(), !ReadOnly(), true});
        return {};
    }
    void DoWake() override { wil.link->Wake(); }
    Error DoIdle(int) override { return {}; }
    Error call(uint16_t cmd, const Bytes& args, Bytes& b) {
        auto err = wil.call(cmd, args, b);
        if (!err.ok()) {
            SetUnusable();
            wil.link->Close();
        }
        return err;
    }

    Result<JobReport> organise(const SyncRequest& request, const JobControl& control, bool preview) {
        auto start = wil.link->NowNs();
        auto poll = [&] {
            if (Cancelled()) throw Error{Code::cancelled};
            if (control.deadlineMs && (wil.link->NowNs() - start) / 1000000 >= control.deadlineMs)
                throw Error{Code::timedOut};
        };
        casio::Store store{[&](uint16_t cmd, const Bytes& args, Bytes& b) {
            if ((cmd == 0x107 || cmd == 0x108) && (preview || ReadOnly())) return Error{Code::refused};
            return Usable() ? call(cmd, args, b) : Error{Code::disconnected};
        }};
        casio::Organiser job(std::move(store), request, control, JudgeFor(request, control), poll);
        return job.run(preview, SyncKinds(request));
    }

    Result<JobReport> DoPreviewSync(const SyncRequest& request, const JobControl& control) override {
        return organise(request, control, true);
    }
    Result<JobReport> DoSync(const SyncRequest& request, const JobControl& control) override {
        return organise(request, control, false);
    }

    Error close(uint16_t cmd, const Bytes& handle, Error status) {
        if (!Usable()) return status;
        Bytes reply;
        auto e = call(cmd, handle, reply);
        if (e.ok() && !get32(reply, 10)) e = failure(reply);
        return status.ok() ? e : status;
    }

    Result<std::vector<Volume>> DoVolumes() override {
        Bytes b;
        auto e = call(0x317, {}, b);
        if (!e.ok()) return {e};
        if (!get32(b, 10)) return {failure(b)};
        if (b.size() != 26 || get32(b, 22) > get32(b, 18)) return {{Code::badData}};
        Volume v;
        v.id = "root";
        v.label = "Casio";
        v.size = get32(b, 18);
        v.free = get32(b, 22);
        v.can.list = v.can.read = true;
        v.can.write = v.can.rename = v.can.remove = !ReadOnly();
        v.maxPath = v.maxName = 259;
        v.caseSensitive = false;
        v.forbidden = forbidden;
        return {{}, {v}};
    }

    Result<std::vector<Entry>> find(const Path& p, bool exact) {
        Bytes args, b;
        if (!path(args, p, !exact)) return {{Code::refused, p.path}};
        auto e = call(0x311, args, b);
        if (!e.ok()) return {e};
        uint32_t h = get32(b, 10);
        if (h == UINT32_MAX || !h) {
            // CE reports NO_MORE_FILES for a missing object in RAM and FILE_NOT_FOUND on CF.
            auto code = get32(b, 14);
            if (code == 18 && exact) return {{Code::notFound, p.path, 18}};
            if (!exact && (code == 2 || code == 18)) return {};
            return {failure(b)};
        }
        std::vector<Entry> entries;
        Bytes handle;
        number(handle, h);
        for (;;) {
            Entry item;
            if (!decode(b, item) || entries.size() >= 65536) {
                e = {Code::badData};
                break;
            }
            entries.push_back(std::move(item));
            if (exact) break;
            e = call(0x312, handle, b);
            if (!e.ok()) break;
            if (!get32(b, 10)) {
                if (get32(b, 14) != 18) e = failure(b);
                break;
            }
        }
        e = close(0x310, handle, e);
        if (!e.ok()) return {e};
        return {{}, std::move(entries)};
    }
    Result<std::vector<Entry>> DoList(const Path& p) override { return find(p, false); }
    Result<Entry> DoStat(const Path& p) override {
        auto r = find(p, true);
        if (!r.ok()) return {r.error};
        return {{}, std::move(r.value.front())};
    }
    Result<uint64_t> DoRead(const Path& p, const Sink& sink) override {
        Bytes args, b;
        if (!sink || !path(args, p, false)) return {{Code::refused, p.path}};
        for (uint32_t value : {0x80000000u, 1u, 3u, 128u}) number(args, value);
        auto e = call(0x30c, args, b);
        if (!e.ok()) return {e};
        uint32_t h = get32(b, 10);
        if (h == UINT32_MAX || !h) return {failure(b)};
        Bytes handle;
        number(handle, h);
        args = handle;
        number(args, 1024);
        uint64_t total = 0;
        for (;;) {
            e = call(0x319, args, b);
            if (!e.ok()) break;
            if (!get32(b, 10)) {
                e = failure(b);
                break;
            }
            if (b.size() < 22 || get32(b, 18) > 1024 || get32(b, 18) != b.size() - 22) {
                e = {Code::badData};
                break;
            }
            size_t count = b.size() - 22;
            if (!count) break;
            if (!sink(b.data() + 22, count)) {
                e = {Code::cancelled};
                break;
            }
            total += count;
        }
        return {close(0x309, handle, e), total};
    }
    Error change(uint16_t cmd, const Bytes& args) {
        Bytes b;
        auto e = call(cmd, args, b);
        if (!e.ok()) return {Code::uncertain, {}, 0, false};
        return get32(b, 10) ? Error{} : failure(b);
    }
    Error DoRename(const Path& from, const Path& to) override {
        Bytes a, b;
        if (!path(a, from, false) || !path(b, to, false)) return {Code::refused};
        a.insert(a.end(), b.begin(), b.end());
        return change(0x318, a);
    }
    Error DoRemove(const Path& p) override {
        Bytes a;
        if (!path(a, p, false)) return {Code::refused, p.path};
        return change(0x30e, a);
    }
    Result<uint64_t> DoWrite(const Path& file, WriteMode mode, const Source& source) override {
        Bytes args, b;
        if (!source || file.path == "/" || !path(args, file, false)) return {{Code::refused, file.path}};
        auto prior = DoStat(file);
        if (prior.ok()) {
            if (mode == WriteMode::create) return {{Code::alreadyExists, file.path}};
            if (prior.value.folder) return {{Code::refused, file.path}};
        } else if (prior.error.code != Code::notFound) return {prior.error};

        // CREATE_NEW and non-replacing moves protect an existing name even if the folder changes.
        Path temp = file, backup = file;
        temp.path += ".frond-" + std::to_string(wil.link->NowNs());
        backup.path = temp.path + ".old";
        args.clear();
        Bytes check;
        if (!path(args, temp, false) || (prior.ok() && !path(check, backup, false))) return {{Code::refused, file.path}};
        for (uint32_t value : {0x40000000u, 0u, 1u, 128u}) number(args, value);
        auto e = call(0x30c, args, b);
        if (!e.ok()) return {{Code::uncertain, temp.path, 0, false}};
        uint32_t h = get32(b, 10);
        if (!h || h == UINT32_MAX) return {failure(b)};
        Bytes handle;
        number(handle, h);
        uint64_t total = 0;
        while (true) {
            args = handle;
            args.resize(1032);
            auto count = source(args.data() + 8, 1024);
            if (count < 0 || count > 1024 || Cancelled()) {
                e = {count > 1024 ? Code::badData : Code::cancelled};
                break;
            }
            if (!count) break;
            args[6] = count >> 8;
            args[7] = count;
            args.resize(8 + count);
            e = call(0x31f, args, b);
            if (!e.ok()) break;
            if (!get32(b, 10)) {
                e = failure(b);
                break;
            }
            if (b.size() != 22 || get32(b, 18) != uint32_t(count)) {
                e = {Code::incomplete};
                break;
            }
            total += count;
        }
        e = close(0x309, handle, e);
        bool moved = false;
        if (e.ok() && prior.ok()) {
            e = DoRename(file, backup);
            moved = e.ok();
        }
        if (e.ok()) e = DoRename(temp, file);
        if (!e.ok()) {
            if (!Usable() || (moved && !DoRename(backup, file).ok()))
                return {{Code::uncertain, moved ? backup.path : temp.path, 0, false}, total};
            if (!DoRemove(temp).ok()) return {{Code::incomplete, temp.path, 0, false}, total};
            return {e, total};
        }
        if (moved && !DoRemove(backup).ok()) return {{Code::incomplete, backup.path, 0, false}, total};
        return {{}, total};
    }
};
}

Result<std::unique_ptr<Session>> OpenCasio(std::shared_ptr<ByteLink> link, Access access) {
    if (!link) return {{Code::disconnected}};
    auto session = std::make_unique<Casio>(std::move(link), access);
    auto err = session->start();
    if (!err.ok()) return {err};
    return {{}, std::move(session)};
}
}
