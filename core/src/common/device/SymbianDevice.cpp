#include "SymbianDevice.h"

#include <chrono>
#include <string_view>
#include "../device_type5.h"
#include "../sync/SyncStore.h"

namespace frondDevice {
namespace mr = frondNet::mRouterFiles;
using Code = ErrorCode;

namespace {
// Check each request even when the socket can send without pumping the guest.
class CheckedStream final : public mr::Stream {
   public:
    CheckedStream(std::unique_ptr<mr::Stream> stream, std::function<void()> check, bool* committing)
        : stream(std::move(stream)), check(std::move(check)), committing(committing) {}
    void Send(const uint8_t* data, size_t count) override {
        check();
        // SCRFS publishes an upload with Rename or Replace after closing the file.
        if (committing && count >= 8) {
            const auto operation = mr::Read16(data + 4);
            if (operation == mr::renameFile || operation == 0x31) *committing = true;
        }
        stream->Send(data, count);
    }
    void Receive(uint8_t* data, size_t count) override {
        check();
        stream->Receive(data, count);
        check();
    }
   private:
    std::unique_ptr<mr::Stream> stream;
    std::function<void()> check;
    bool* committing;
};

bool ValidName(const std::string& name) {
    return !name.empty() && name != "." && name != ".." &&
           name.find_first_of("/\\:*?\"<>|") == std::string::npos &&
           std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; });
}

std::string Native(const Path& path, bool write) {
    if (!path.media.empty()) throw Error{Code::changed};
    if (path.volume.size() != 2 || path.volume[1] != ':' || path.volume[0] < 'A' || path.volume[0] > 'Z' ||
        (write && path.volume != "C:") || path.path.size() > 1024)
        throw Error{Code::refused};
    std::string native = path.volume + path.path;
    for (size_t i = 3; i < native.size();) {
        const auto end = native.find('/', i);
        const auto name = native.substr(i, end - i);
        if (!ValidName(name) || mr::IsUploadStageName(name)) throw Error{Code::refused};
        if (end == std::string::npos) break;
        i = end + 1;
    }
    std::replace(native.begin(), native.end(), '/', '\\');
    const auto wide = frondStorage::fat::utf16(native);
    if (wide.size() > 255 || frondStorage::fat::utf8(wide) != native) throw Error{Code::refused};
    return native;
}

Error Validate(const Package& package) {
    if (frondStorage::fat::utf8(frondStorage::fat::utf16(package.name)) != package.name ||
        !ValidName(package.name) || package.name.size() > 200 || !frondSync::IsSisFileName(package.name) ||
        !frondSync::SisProblem(package.data).empty()) return {Code::badData};
    return {};
}
}  // namespace

SymbianDevice::SymbianDevice(int type, Access access, SymbianLink services)
    : Session(access), link(std::move(services)), p900(type == deviceTypeSonyEricssonP900) {
    if (!link.current || !link.current()) { SetUnusable(); return; }
    if (p900) {
        info.family = Family::sonyEricsson;
        info.model = "P900";
        capabilities.files = bool(link.files);
        capabilities.stagePackages = !ReadOnly() && link.files && link.create && link.stage;
        capabilities.installPackages = !ReadOnly() && link.installer && link.ask;
        if (capabilities.stagePackages || capabilities.installPackages) capabilities.packageTypes = {"sis"};
    } else if (type == deviceTypeNokia9300) {
        info.family = Family::nokiaSymbian;
        info.model = "9300";
        capabilities.files = bool(link.drives);
    } else {
        SetUnusable();
        return;
    }
    info.nativeType = type;
}

void SymbianDevice::DoWake() { if (link.wake) link.wake(); }

Error SymbianDevice::Check() {
    if (!Usable() || !link.current()) {
        SetUnusable();
        return {Code::disconnected};
    }
    return Cancelled() ? Error{Code::cancelled} : Error{};
}

void SymbianDevice::Checkpoint() {
    if (auto error = Check(); !error.ok()) throw error;
}

std::unique_ptr<mr::Stream> SymbianDevice::Open(const SymbianLink::Open& open, bool* committing) {
    Checkpoint();
    auto stream = open([this] { return !Check().ok(); });
    Checkpoint();
    if (!stream) throw Error{Code::busy};
    return std::make_unique<CheckedStream>(std::move(stream), [this] { Checkpoint(); }, committing);
}

// A transport failure after sending a change cannot be retried blindly.
template<class T, class Work>
Result<T> SymbianDevice::Transfer(Work work) {
    Result<T> out{};
    bool sent = false;
    try {
        Checkpoint();
        work(out.value, sent);
        if (!sent) Checkpoint();
    } catch (const Error& e) {
        out.error = e;
    } catch (const mr::GuestError& e) {
        out.error = {e.code == mr::alreadyExists ? Code::alreadyExists : e.code == -1 ? Code::notFound : Code::failed,
                     {}, e.code};
    } catch (const std::exception&) {
        out.error = Check();
        if (out.error.ok()) out.error = {Code::failed};
    }
    if (out.error.code == Code::disconnected) SetUnusable();
    if (sent && !out.ok()) out.error = {Code::uncertain, {}, out.error.native, false};
    return out;
}

Error SymbianDevice::DoIdle(int ms) {
    return Transfer<int>([&](int&, bool&) {
        if (link.idle) link.idle(ms, [this] { return !Check().ok(); });
    }).error;
}

Result<std::vector<Volume>> SymbianDevice::DoVolumes() {
    if (!Can().files) return {{Code::unsupported}};
    return Transfer<std::vector<Volume>>([&](auto& volumes, bool&) {
        std::vector<std::string> drives;
        if (p900) {
            auto stream = Open(link.files);
            for (const auto& drive : mr::Client(*stream).Drives()) drives.push_back(drive.name);
        } else {
            auto result = link.drives([this] { return !Check().ok(); });
            if (!result.ok()) throw result.error;
            drives = std::move(result.value);
        }
        for (const auto& id : drives) {
            if (id.size() != 2 || id[0] < 'A' || id[0] > 'Z' || id[1] != ':') throw Error{Code::badData};
            Volume v{};
            v.id = id;
            v.caseSensitive = false;
            v.can.list = p900 && link.list;
            v.can.read = p900 && link.read;
            v.can.write = p900 && !ReadOnly() && id == "C:" && link.create;
            volumes.push_back(std::move(v));
        }
    });
}

Result<std::vector<Entry>> SymbianDevice::DoList(const Path& path) {
    if (!p900 || !Can().files || !link.list) return {{Code::unsupported}};
    return Transfer<std::vector<Entry>>([&](auto& entries, bool&) {
        auto folder = Native(path, false);
        auto stream = Open(link.files);
        for (auto& item : mr::Client(*stream).List(folder)) {
            Entry entry{};
            entry.name = item.name;
            entry.folder = item.folder;
            if (!entry.folder) entry.size = item.size;
            entries.push_back(std::move(entry));
        }
    });
}

Result<uint64_t> SymbianDevice::DoRead(const Path& path, const Sink& sink) {
    if (!p900 || !Can().files || !link.read) return {{Code::unsupported}};
    if (!sink || path.path == "/") return {{Code::refused}};
    return Transfer<uint64_t>([&](auto& size, bool&) {
        auto file = Native(path, false);
        auto stream = Open(link.files);
        mr::Client(*stream).Download(file, [&](const mr::Bytes& bytes) {
            Checkpoint();
            if (!sink(bytes.data(), bytes.size())) throw Error{Code::cancelled};
            size += bytes.size();
            Checkpoint();
        });
    });
}

Result<uint64_t> SymbianDevice::DoWrite(const Path& path, WriteMode mode, const Source& source) {
    if (!p900 || !Can().files || !link.create || (mode == WriteMode::replace && !link.replace))
        return {{Code::unsupported}};
    if (ReadOnly() || !source || path.path == "/") return {{Code::refused}};
    return Transfer<uint64_t>([&](auto& size, bool& sent) {
        const auto file = Native(path, true);
        auto stream = Open(link.files, &sent);
        mr::Client phone(*stream);
        const std::string folder = "C:\\System\\Temp";
        try { phone.Mkdir(folder); }
        catch (const mr::GuestError& e) { if (e.code != mr::alreadyExists) throw; }
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto temp = folder + "\\Frond-" + std::to_string(uint64_t(now)) + ".part";
        Checkpoint();
        bool owned = false;
        const auto cleanup = [&] {
            // A fresh SCRFS connection releases any open handle on the temporary file.
            stream.reset();
            if (owned && Check().ok()) {
                try {
                    auto fresh = Open(link.files);
                    mr::Client(*fresh).RemoveUpload(temp);
                    return;
                } catch (...) {}
            }
            throw Error{Code::incomplete, temp, 0, false};
        };
        try {
            phone.Upload(file, temp, [&](uint8_t* data, size_t capacity) {
                owned = true;
                Checkpoint();
                const auto n = source(data, capacity);
                if (n < 0 || size_t(n) > capacity) throw Error{Code::failed};
                Checkpoint();
                size += n;
                return size_t(n);
            }, mode == WriteMode::replace);
        } catch (const mr::GuestError& e) {
            sent = false;
            if (e.operation != mr::createFile) cleanup();
            throw;
        } catch (...) {
            if (!sent) cleanup();
            throw;
        }
    });
}

Result<StagedPackage> SymbianDevice::DoStage(const Package& package, const JobControl& control) {
    if (!Can().stagePackages) return {{Code::unsupported}};
    if (auto e = Validate(package); !e.ok()) return {e};
    if (!package.volume.empty() && package.volume != "C:") return {{Code::unsupported}};
    if (auto e = Check(); !e.ok()) return {e};
    if (control.beforeFirstWrite && !control.beforeFirstWrite(nullptr)) return {{Code::cancelled}};
    // Copy only, with no overwrite. The phone's installer has not run.
    const Path path{"C:", "/" + package.name};
    size_t offset = 0;
    auto result = DoWrite(path, WriteMode::create, [&](uint8_t* data, size_t capacity) {
        const auto n = std::min(capacity, package.data.size() - offset);
        std::copy_n(package.data.data() + offset, n, data);
        offset += n;
        return long(n);
    });
    if (!result.ok()) return {result.error};
    return {{}, {path.volume, path.path}};
}

Result<JobReport> SymbianDevice::DoInstall(const Package& package, const JobControl& control) {
    if (!Can().installPackages || !package.volume.empty()) return {{Code::unsupported}};
    if (auto e = Validate(package); !e.ok()) return {e};
    return Transfer<JobReport>([&](auto& report, bool& sent) {
        auto stream = Open(link.installer);
        mr::InstallClient phone(*stream);
        Checkpoint();
        if (control.beforeFirstWrite && !control.beforeFirstWrite(nullptr)) throw Error{Code::cancelled};
        Checkpoint();
        sent = true;
        const auto ask = [&](const mr::InstallQuestion& question) {
            Checkpoint();
            auto answer = link.ask(question);
            Checkpoint();
            return answer;
        };
        const auto progress = [&](size_t done, size_t total) {
            Checkpoint();
            if (control.progress) control.progress({Progress::Stage::writing, {}, done, total});
            Checkpoint();
        };
        try {
            phone.Install(package.name, package.data, ask, progress);
        } catch (const std::runtime_error& error) {
            // InstallClient reports the terminal refusal as a runtime error.
            if (std::string_view(error.what()) == "The install was stopped.") {
                sent = false;
                throw Error{Code::refused};
            }
            throw;
        }
        report.changed = true;
    });
}

ApplicationCapabilities SymbianDevice::AppView::Can() const {
    ApplicationCapabilities caps;
    if (!device.Check().ok()) return caps;
    caps.stage = device.Can().stagePackages;
    caps.install = device.Can().installPackages;
    if (caps.stage) caps.stageTypes = {"sis"};
    if (caps.install) caps.installTypes = {"sis"};
    return caps;
}

Result<ApplicationInstall> SymbianDevice::AppView::Install(const Package& package,
        const std::optional<ApplicationId>& replacement, const JobControl& control) {
    if (replacement) return {{Code::unsupported}};
    auto result = device.Install(package, control);
    ApplicationInstall value;
    if (result.ok()) value.state = ApplicationInstall::State::installed;
    value.report = std::move(result.value);
    return {result.error, std::move(value)};
}

Result<StagedPackage> SymbianDevice::AppView::Stage(const Package& package, const JobControl& control) {
    return device.Stage(package, control);
}

Result<std::vector<Application>> SymbianDevice::AppView::List(const JobControl&) {
    return {{Code::unsupported}};
}
Error SymbianDevice::AppView::Launch(const ApplicationId&) { return {Code::unsupported}; }
Result<JobReport> SymbianDevice::AppView::Remove(const ApplicationId&, Removal, const JobControl&) {
    return {{Code::unsupported}};
}

}  // namespace frondDevice
