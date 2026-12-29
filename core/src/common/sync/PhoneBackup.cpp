#include "PhoneBackup.h"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

#include "ConSvr.h"
#include "PosixCompat.h"
#include "SyncManager.h"
#include "net/MRouterFileSession.h"
#include "zip/miniz.h"

#include <fcntl.h>
#include <unistd.h>

namespace fs = std::filesystem;
using frondNet::mRouterFiles::GuestError;

namespace frondSync {
namespace {

using Entry = PhoneFiles::Entry;
constexpr const char* manifestName = "backup.txt";
constexpr const char* damaged = "This phone backup is damaged.";
constexpr uint32_t readOnly = 1, keptAttributes = 0x27, archive = 0x20;
constexpr int32_t errAccess = -21, errInUse = -14, errDiskFull = -26, errExists = -11, errMissing = -1;
// What this zip format holds.
constexpr size_t mostFiles = 60000;
constexpr uint64_t mostBytes = 3ull << 30;

// Phone paths compare without case.
std::string Key(std::string path) {
    for (auto& c : path)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    return path;
}

std::string ZipName(const std::string& path) {
    auto name = path.substr(0, 1) + path.substr(2);
    std::replace(name.begin(), name.end(), '\\', '/');
    return name;
}

// "C:\a\b", with nothing that leads elsewhere on the phone.
bool SafePath(const std::string& path) {
    if (path.size() < 4 || path[0] < 'A' || path[0] > 'Z' || path.compare(1, 2, ":\\") != 0) return false;
    for (size_t at = 3; at <= path.size();) {
        const auto end = std::min(path.find('\\', at), path.size());
        const auto name = path.substr(at, end - at);
        if (name.empty() || name == "." || name == ".." || name.find_first_of("/:*?\"<>|") != std::string::npos) return false;
        for (const char c : name)
            if (uint8_t(c) < 0x20) return false;
        at = end + 1;
    }
    return true;
}

std::string Megabytes(uint64_t bytes) {
    const auto tenths = (bytes * 10 + (1u << 19)) >> 20;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " MB";
}

std::string Count(size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

std::string Named(const std::vector<std::string>& paths) {
    std::string text;
    for (size_t i = 0; i < paths.size() && i < 3; ++i) text += (i ? ", " : "") + paths[i];
    if (paths.size() > 3) text += " and " + std::to_string(paths.size() - 3) + " more";
    return text;
}

// Files the phone wouldn't give or change, by why.
struct Refused {
    std::vector<std::string> busy, denied;
    // False for any other error.
    bool Add(const std::string& path, int32_t error) {
        if (error != errInUse && error != errAccess) return false;
        (error == errInUse ? busy : denied).push_back(path);
        return true;
    }
    bool Has(const std::string& path) const {
        return std::count(busy.begin(), busy.end(), path) || std::count(denied.begin(), denied.end(), path);
    }
    std::string Text(const std::string& what) const {
        std::string text;
        if (!busy.empty()) text += what + Named(busy) + ", as the phone is using " + (busy.size() == 1 ? "it." : "them.");
        if (!denied.empty()) text += what + Named(denied) + ", as the phone doesn't allow it.";
        return text;
    }
};

class ZipWriter {
   public:
    explicit ZipWriter(const fs::path& path) : out(path, std::ios::binary | std::ios::trunc) {
        zip.m_pIO_opaque = this;
        zip.m_pWrite = [](void* self, mz_uint64 at, const void* data, size_t size) -> size_t {
            auto& out = static_cast<ZipWriter*>(self)->out;
            out.seekp(std::streamoff(at));
            out.write(static_cast<const char*>(data), std::streamsize(size));
            return out ? size : 0;
        };
        if (!out || !mz_zip_writer_init(&zip, 0)) Fail();
    }
    ~ZipWriter() { mz_zip_writer_end(&zip); }
    void Add(const std::string& name, const void* data, size_t size) {
        if (!mz_zip_writer_add_mem(&zip, name.c_str(), size ? data : "", size, size ? 6 : 0)) Fail();
    }
    void Finish() {
        if (!mz_zip_writer_finalize_archive(&zip)) Fail();
        out.close();
        if (!out) Fail();
    }

   private:
    [[noreturn]] static void Fail() { throw std::runtime_error("Could not write the backup. Check the free space on this computer."); }
    std::ofstream out;
    mz_zip_archive zip{};
};

class ZipReader {
   public:
    explicit ZipReader(const fs::path& path) : in(path, std::ios::binary | std::ios::ate) {
        if (!in) throw std::runtime_error("Could not read the phone backup.");
        const auto size = in.tellg();
        zip.m_pIO_opaque = this;
        zip.m_pRead = [](void* self, mz_uint64 at, void* data, size_t size) -> size_t {
            auto& in = static_cast<ZipReader*>(self)->in;
            in.clear();
            in.seekg(std::streamoff(at));
            in.read(static_cast<char*>(data), std::streamsize(size));
            return size_t(in.gcount());
        };
        if (!mz_zip_reader_init(&zip, mz_uint64(size), 0)) throw std::runtime_error(damaged);
    }
    ~ZipReader() { mz_zip_reader_end(&zip); }
    // The library checks the CRC.
    Bytes Read(const std::string& name, uint64_t largest) {
        const auto index = mz_zip_reader_locate_file(&zip, name.c_str(), nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
        mz_zip_archive_file_stat stat;
        if (index < 0 || !mz_zip_reader_file_stat(&zip, mz_uint(index), &stat) || stat.m_uncomp_size > largest)
            throw std::runtime_error(damaged);
        Bytes data(size_t(stat.m_uncomp_size));
        if (!data.empty() && !mz_zip_reader_extract_to_mem(&zip, mz_uint(index), data.data(), data.size(), 0))
            throw std::runtime_error(damaged);
        return data;
    }

   private:
    std::ifstream in;
    mz_zip_archive zip{};
};

struct Manifest {
    std::string model, drives;
    std::vector<Entry> entries;
    std::vector<std::string> skipped;
    bool listsSkipped{true};
};

std::string Write(const Manifest& manifest) {
    std::ostringstream out;
    out << "frond-phone-backup 2 " << manifest.model << '\n';
    for (const char drive : manifest.drives) out << "v\t" << drive << '\n';
    for (const auto& entry : manifest.entries)
        out << (entry.folder ? 'd' : 'f') << '\t' << std::hex << entry.attributes << std::dec << '\t' << entry.modified << '\t'
            << entry.size << '\t' << entry.path << '\n';
    for (const auto& path : manifest.skipped) out << "s\t" << path << '\n';
    return out.str();
}

Manifest Parse(const Bytes& data) {
    std::istringstream in(std::string(data.begin(), data.end()));
    std::string line;
    const std::string head = "frond-phone-backup ";
    if (!std::getline(in, line) || line.compare(0, head.size(), head) != 0) throw std::runtime_error(damaged);
    const auto version = line.substr(head.size(), 2);
    if (version != "1 " && version != "2 ") throw std::runtime_error("This phone backup was made by a newer version of Frond.");
    Manifest out;
    out.listsSkipped = version == "2 ";
    out.model = line.substr(head.size() + 2);
    std::set<std::string> seen;
    while (std::getline(in, line)) {
        std::vector<std::string> parts;
        for (size_t at = 0;;) {
            const auto tab = line.find('\t', at);
            parts.push_back(line.substr(at, tab == std::string::npos ? tab : tab - at));
            if (tab == std::string::npos) break;
            at = tab + 1;
        }
        if (parts[0] == "v" && parts.size() == 2 && (parts[1] == "C" || parts[1] == "D")) {
            out.drives += parts[1];
            continue;
        }
        const auto belongs = [&](const std::string& path) {
            return SafePath(path) && out.drives.find(path[0]) != std::string::npos && seen.insert(Key(path)).second;
        };
        if (parts[0] == "s" && parts.size() == 2 && out.listsSkipped && belongs(parts[1])) {
            out.skipped.push_back(parts[1]);
            continue;
        }
        Entry entry;
        entry.folder = parts[0] == "d";
        if (parts.size() != 5 || (parts[0] != "f" && !entry.folder)) throw std::runtime_error(damaged);
        const auto number = [](const std::string& text, int base) {
            size_t used = 0;
            unsigned long long value = 0;
            try {
                value = std::stoull(text, &used, base);
            } catch (const std::exception&) {
            }
            if (text.empty() || used != text.size()) throw std::runtime_error(damaged);
            return uint64_t(value);
        };
        entry.attributes = uint32_t(number(parts[1], 16));
        entry.modified = number(parts[2], 10);
        const auto size = number(parts[3], 10);
        entry.size = uint32_t(size);
        entry.path = parts[4];
        if (size > mostBytes || !belongs(entry.path)) throw std::runtime_error(damaged);
        out.entries.push_back(entry);
    }
    if (out.drives.empty()) throw std::runtime_error(damaged);
    return out;
}

Manifest Check(ZipReader& zip, const std::string& model) {
    auto manifest = Parse(zip.Read(manifestName, 64u << 20));
    if (manifest.model != model)
        throw std::runtime_error("This backup is from a " + manifest.model + " and can't go on a " + model + ".");
    for (const auto& entry : manifest.entries)
        if (!entry.folder && zip.Read(ZipName(entry.path), entry.size).size() != entry.size) throw std::runtime_error(damaged);
    return manifest;
}

void Flush(const fs::path& path) {
    const int file = open(path.u8string().c_str(), O_RDWR | O_CLOEXEC);
    const bool ok = file >= 0 && fsync(file) == 0;
    if (file >= 0) close(file);
    if (!ok) throw std::runtime_error("Could not write the backup.");
}

}  // namespace

std::string SavePhoneBackup(PhoneFiles& phone, const std::string& drives, const std::string& model,
                            const std::string& path, const PhoneProgress& progress) {
    Manifest manifest{model, drives, {}, {}, true};
    std::vector<Entry> files;
    uint64_t total = 0;
    for (const char drive : drives) {
        progress(std::string("Listing ") + drive + ":");
        for (auto& entry : phone.List(drive)) {
            if (!SafePath(entry.path) || entry.path[0] != drive) throw std::runtime_error("The phone gave a file name Frond can't keep.");
            if (entry.folder) {
                manifest.entries.push_back(entry);
                continue;
            }
            total += entry.size;
            files.push_back(std::move(entry));
        }
    }
    if (total > mostBytes || files.size() > mostFiles) throw std::runtime_error("The phone and its card hold too much for a backup.");

    const auto target = fs::u8path(path);
    auto partial = target;
    partial += ".part";
    struct Partial {
        const fs::path& path;
        ~Partial() {
            std::error_code ignored;
            fs::remove(path, ignored);
        }
    } remove{partial};
    Refused refused;
    uint64_t done = 0;
    size_t kept = 0;
    {
        ZipWriter zip(partial);
        phone.Read(files, [&](const Entry& file, int32_t error, const Bytes& data) {
            if (error) {
                // Anything else would leave a hole in the backup.
                if (!refused.Add(file.path, error)) throw std::runtime_error(file.path + ": " + GuestError("Read file", error).what());
                manifest.skipped.push_back(file.path);
            } else {
                auto entry = file;
                entry.size = uint32_t(data.size());
                zip.Add(ZipName(entry.path), data.data(), data.size());
                manifest.entries.push_back(entry);
                ++kept;
            }
            done += file.size;
            progress("Backing up " + Megabytes(done) + " of " + Megabytes(total));
        });
        if (kept + manifest.skipped.size() != files.size()) throw std::runtime_error("The phone left files out of the backup.");
        const auto text = Write(manifest);
        zip.Add(manifestName, text.data(), text.size());
        zip.Finish();
    }
    {
        ZipReader zip(partial);
        Check(zip, model);
    }
    Flush(partial);
    fs::rename(partial, target);
    return "Backed up " + Count(kept, "file", "files") + ", " + Megabytes(done) + "." + refused.Text(" Left out ");
}

void CheckPhoneBackup(const std::string& path, const std::string& model) {
    ZipReader zip(fs::u8path(path));
    Check(zip, model);
}

std::string LoadPhoneBackup(PhoneFiles& phone, const std::string& drives, const std::string& model,
                            const std::string& path, const PhoneProgress& progress) {
    ZipReader zip(fs::u8path(path));
    const auto manifest = Check(zip, model);
    Refused refused;
    std::vector<std::string> untouched;
    std::string left;
    size_t written = 0, removed = 0, unknown = 0;
    // False when the phone won't have the file changed.
    const auto change = [&](const std::string& path, const std::function<void()>& action) {
        try {
            action();
            return true;
        } catch (const GuestError& error) {
            if (!refused.Add(path, error.code)) throw std::runtime_error(path + ": " + error.what());
            return false;
        }
    };
    for (const char drive : manifest.drives) {
        if (drives.find(drive) == std::string::npos) {
            left += drive;
            continue;
        }
        progress(std::string("Listing ") + drive + ":");
        std::map<std::string, Entry> wanted, there;
        for (const auto& entry : manifest.entries)
            if (entry.path[0] == drive) wanted.emplace(Key(entry.path), entry);
        std::set<std::string> leave;
        for (const auto& path : manifest.skipped) leave.insert(Key(path));
        // Whether the backup had a file where the phone now has a folder around this.
        const auto inOldFile = [&](const std::string& path) {
            for (auto at = path.rfind('\\'); at != std::string::npos && at > 2; at = path.rfind('\\', at - 1)) {
                const auto found = wanted.find(Key(path.substr(0, at)));
                if (found != wanted.end() && !found->second.folder) return true;
            }
            return false;
        };
        const auto listed = phone.List(drive);
        // From the end, so a folder is empty by its turn.
        for (auto entry = listed.rbegin(); entry != listed.rend(); ++entry) {
            const auto found = wanted.find(Key(entry->path));
            const bool clash = found != wanted.end() && found->second.folder != entry->folder;
            if ((found != wanted.end() && !clash) || (drive != 'C' && !clash)) {
                there.emplace(Key(entry->path), *entry);
                continue;
            }
            if (leave.count(Key(entry->path))) {
                untouched.push_back(entry->path);
                continue;
            }
            // An older backup doesn't say what it left out, so this may be the only copy.
            if (!manifest.listsSkipped && !clash && !inOldFile(entry->path)) {
                unknown += !entry->folder;
                continue;
            }
            progress("Removing " + entry->path);
            const auto taken = change(entry->path, [&] {
                if (entry->attributes & readOnly) phone.SetAttributes(entry->path, 0, readOnly);
                phone.Remove(entry->path, entry->folder);
            });
            removed += taken;
        }
        uint64_t total = 0, done = 0;
        std::vector<const Entry*> files;
        for (const auto& entry : manifest.entries) {
            if (entry.path[0] != drive) continue;
            const auto found = there.find(Key(entry.path));
            const bool present = found != there.end();
            if (entry.folder) {
                if (!present && change(entry.path, [&] { phone.MakeFolder(entry.path); }) && (entry.attributes & keptAttributes & ~archive))
                    change(entry.path, [&] { phone.SetAttributes(entry.path, entry.attributes & keptAttributes, 0); });
                continue;
            }
            // Reading a file for a backup clears its archive mark, so that can't tell a change.
            if (present && found->second.size == entry.size && found->second.modified == entry.modified &&
                ((found->second.attributes ^ entry.attributes) & keptAttributes & ~archive) == 0)
                continue;
            files.push_back(&entry);
            total += entry.size;
        }
        for (const auto* entry : files) {
            progress("Restoring " + Megabytes(done) + " of " + Megabytes(total));
            const auto found = there.find(Key(entry->path));
            const bool put = change(entry->path, [&] {
                if (found != there.end() && (found->second.attributes & readOnly)) phone.SetAttributes(entry->path, 0, readOnly);
                const auto data = zip.Read(ZipName(entry->path), entry->size);
                try {
                    phone.Write(entry->path, data);
                } catch (const GuestError& error) {
                    // The old copy may be in the way of the new one.
                    if (error.code != errDiskFull || found == there.end()) throw;
                    phone.Remove(entry->path, false);
                    phone.Write(entry->path, data);
                }
                phone.SetModified(entry->path, entry->modified);
                phone.SetAttributes(entry->path, entry->attributes & keptAttributes, ~entry->attributes & keptAttributes);
            });
            written += put;
            done += entry->size;
        }
        progress(std::string("Checking ") + drive + ":");
        there.clear();
        for (const auto& entry : phone.List(drive)) there.emplace(Key(entry.path), entry);
        for (const auto& [name, entry] : wanted) {
            const auto found = there.find(name);
            if (refused.Has(entry.path)) continue;
            if (found == there.end() || found->second.folder != entry.folder || (!entry.folder && found->second.size != entry.size))
                throw std::runtime_error("The phone didn't keep " + entry.path + ".");
        }
    }
    auto message = "Restored the backup: " + Count(written, "file", "files") + " put back, " + std::to_string(removed) + " removed.";
    if (!left.empty()) message += " The card's files were left out, as no card is in.";
    message += refused.Text(" Couldn't change ");
    if (!untouched.empty()) message += " Not in the backup and left as " + std::string(untouched.size() == 1 ? "it is: " : "they are: ") + Named(untouched) + ".";
    if (unknown) message += " This older backup doesn't have " + Count(unknown, "file", "files") + " on the phone, left as " + (unknown == 1 ? "it is." : "they are.");
    return message;
}

// Backups list and read through the phone's backup service, and changes go through its file service.
class PhoneBackup::Remote : public PhoneFiles {
   public:
    Remote(frondNet::SlirpIp& network, const std::function<void()>& step)
        : backupLink(network, network.MRouterBackup(), "backup", step, std::chrono::seconds(120)), backup(backupLink),
          network(network), step(step) {}
    std::vector<Entry> List(char drive) override { return backup.List(drive); }
    void Read(const std::vector<Entry>& files, const std::function<void(const Entry&, int32_t, const Bytes&)>& write) override {
        backup.Read(files, write);
    }
    void Write(const std::string& path, const Bytes& data) override {
        const auto folder = path.substr(0, 2) + "\\System\\Temp";
        if (tempFolders.insert(path[0]).second) {
            try {
                Files().Mkdir(folder);
            } catch (const GuestError& error) {
                if (error.code != errExists) throw;
            }
        }
        const auto temporary = folder + "\\Frond-0.part";
        size_t at = 0;
        try {
            Files().Upload(path, temporary, [&](uint8_t* out, size_t count) {
                count = std::min(count, data.size() - at);
                std::copy_n(data.begin() + std::ptrdiff_t(at), count, out);
                at += count;
                return count;
            }, true);
        } catch (const GuestError&) {
            Files().RemoveUpload(temporary);
            throw;
        }
    }
    void MakeFolder(const std::string& path) override {
        try {
            Files().Mkdir(path);
        } catch (const GuestError& error) {
            if (error.code != errExists) throw;
        }
    }
    void Remove(const std::string& path, bool folder) override {
        try {
            Files().Delete(path, folder);
        } catch (const GuestError& error) {
            if (error.code != errMissing) throw;
        }
    }
    void SetAttributes(const std::string& path, uint32_t set, uint32_t clear) override { Files().SetAttributes(path, set, clear); }
    void SetModified(const std::string& path, uint64_t time) override { Files().SetModified(path, time); }

   private:
    frondNet::mRouterFiles::Client& Files() {
        if (!files) {
            fileLink = std::make_unique<frondNet::mRouterFiles::Session>(network, network.MRouterFiles(), "file", step,
                                                                         std::chrono::seconds(60));
            files = std::make_unique<frondNet::mRouterFiles::Client>(*fileLink);
        }
        return *files;
    }
    frondNet::mRouterFiles::Session backupLink;
    frondNet::mRouterFiles::BackupClient backup;
    frondNet::SlirpIp& network;
    const std::function<void()> step;
    std::unique_ptr<frondNet::mRouterFiles::Session> fileLink;
    std::unique_ptr<frondNet::mRouterFiles::Client> files;
    std::set<char> tempFolders;
};

void PhoneBackup::Open(bool assign) {
    auto& manager = SyncManager::Get();
    const auto sync = manager.Options();
    std::string error;
    const auto check = [&](bool ok) {
        if (!ok) throw std::runtime_error(error);
    };
    if (sync.machineKey.empty()) throw std::runtime_error("Choose a machine in Sync settings first.");
    check(library.Open(manager.Root(), error));
    key = MachineDeviceKey(sync.machineKey);
    const auto assigned = library.FindAssignment(key);
    const std::string wanted = !sync.profile.empty() ? sync.profile : assigned ? std::string() : "Default";
    auto chosen = wanted.empty() ? library.FindProfile(assigned->profileId) : library.FindProfile(wanted);
    if (!chosen && !wanted.empty()) {
        if (!assign) return;
        ProfileInfo made;
        check(library.CreateProfile(wanted, made, error));
        chosen = made;
    }
    if (!chosen) throw std::runtime_error("The device's sync profile is gone. Choose one in Sync.");
    if (assign) {
        check(lock.Acquire(library.Root(), chosen->id, error));
        chosen = library.FindProfile(chosen->id);
        if (!chosen) throw std::runtime_error("The sync profile changed.");
        check(library.Assign(key, chosen->id, error, "symbian"));
    }
    folder = (fs::u8path(library.ProfilePath(*chosen)) / "Phone backups").u8string();
}

std::vector<std::string> PhoneBackup::List() {
    if (folder.empty()) Open(false);
    std::vector<std::string> names;
    std::error_code error;
    if (!folder.empty())
        for (const auto& item : fs::directory_iterator(fs::u8path(folder), error)) {
            const auto name = item.path().filename().u8string();
            if (item.path().extension() == ".zip" && name.compare(0, options.model.size() + 1, options.model + " ") == 0)
                names.push_back(name.substr(0, name.size() - 4));
        }
    std::sort(names.rbegin(), names.rend());
    return names;
}

void PhoneBackup::Step(const std::string& text) {
    stage = text;
    pump(stage);
}

void PhoneBackup::WaitForLink(const std::string& text) {
    // Two minutes of guest time. A phone starts and registers in about ten seconds.
    for (int i = 0; !network.MRouterRegistered(); ++i) {
        if (i == 120 * 200) throw std::runtime_error("The phone didn't connect in PC connect mode.");
        Step(text);
    }
}

void PhoneBackup::SetMode(ConSvr::Mode mode, const std::function<void()>& step) {
    frondNet::mRouterFiles::Session link(network, network.MRouterSync(), "sync", step, std::chrono::seconds(60));
    ConSvr service(link);
    if (mode == ConSvr::Mode::normal) {
        service.Leave();
        return;
    }
    const auto running = service.RunningMode();
    if (running == ConSvr::Mode::backup || running == ConSvr::Mode::restore)
        throw std::runtime_error("The phone is still in its backup mode. Restart it, tap Done on it and try again.");
    switched = true;
    service.Enter(mode);
}

void PhoneBackup::Enter(ConSvr::Mode mode, const std::string& text) {
    SetMode(mode, [&] { Step(text); });
    WaitForRestart([&] { Step(text); });
    WaitForLink(text);
    entered = true;
}

void PhoneBackup::WaitForRestart(const std::function<void()>& step) {
    // The link drops as the phone restarts.
    for (int i = 0; network.MRouterRegistered(); ++i) {
        if (i == 60 * 200) throw std::runtime_error("The phone didn't restart.");
        step();
    }
}

// Leaves backup mode. Nothing on the phone has changed. The phone starts in the mode once, so it has to get there
// before a restart brings it back. Left through the service, the P910i crashes at its Power menu.
void PhoneBackup::BackOut() {
    if (!switched) return;
    for (int i = 0; !entered && i < 60 * 200 && network.MRouterRegistered(); ++i) run();
    for (int i = 0; !entered && i < 60 * 200 && !network.MRouterRegistered(); ++i) run();
    reset();
}

// C, and D when the phone can read its Memory Stick. The backup service hangs up when asked for a card it can't read.
std::string PhoneBackup::Drives() {
    if (!options.card) return "C";
    using namespace frondNet::mRouterFiles;
    Session link(network, network.MRouterFiles(), "file", [&] { Step("Connecting"); }, std::chrono::seconds(60));
    try {
        Client(link).List("D:");
        return "CD";
    } catch (const GuestError&) {
        return "C";
    }
}

std::string PhoneBackup::Backup() {
    Open(true);
    WaitForLink("Connecting");
    std::error_code error;
    fs::create_directories(fs::u8path(folder), error);
    if (error) throw std::runtime_error("Could not make the profile's Phone backups folder.");
    char name[32];
    const auto now = std::time(nullptr);
    std::strftime(name, sizeof(name), "%Y-%m-%d %H.%M.%S", std::localtime(&now));
    const auto path = (fs::u8path(folder) / fs::u8path(options.model + " " + name + ".zip")).u8string();
    const auto drives = Drives();
    std::string message;
    try {
        Enter(ConSvr::Mode::backup, "Restarting the phone for backup");
        Remote phone(network, [&] { pump(stage); });
        message = SavePhoneBackup(phone, drives, options.model, path, [&](const std::string& text) { Step(text); });
    } catch (...) {
        BackOut();
        throw;
    }
    BackOut();
    if (options.card && drives.size() == 1) message += " The phone couldn't read the Memory Stick.";
    return message;
}

std::string PhoneBackup::Restore(const std::string& name, const std::function<void()>& changing) {
    Open(true);
    const auto names = List();
    if (std::find(names.begin(), names.end(), name) == names.end()) throw std::runtime_error("Choose one of the profile's phone backups.");
    const auto path = (fs::u8path(folder) / fs::u8path(name + ".zip")).u8string();
    CheckPhoneBackup(path, options.model);
    WaitForLink("Connecting");
    const auto drives = Drives();
    changing();
    Enter(ConSvr::Mode::restore, "Restarting the phone for restore");
    std::string message;
    {
        Remote phone(network, [&] { pump(stage); });
        message = LoadPhoneBackup(phone, drives, options.model, path, [&](const std::string& text) { Step(text); });
    }
    const auto step = [&] { Step("Restarting the phone"); };
    SetMode(ConSvr::Mode::normal, step);
    WaitForRestart(step);
    return message;
}

}  // namespace frondSync
