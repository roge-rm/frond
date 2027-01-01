#include "ActiveSyncFiles.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <fcntl.h>

#include "../storage/NoReplace.h"
#include "PwiNote.h"
#include "Sha256.h"
#include "SyncStore.h"

namespace frondSync {

namespace {

namespace fs = std::filesystem;
// Used when the handheld doesn't name its documents folder, and by every profile that synced
// before Frond asked for it.
constexpr char plainDocuments[] = "\\My Documents";
constexpr char guestFolderName[] = "\\Frond Sync";
constexpr char folderKey[] = "activesync-files-folder";
constexpr char plainBaselineKey[] = "activesync-files-v1";
// An empty hidden file with this prefix, the profile's id and random digits marks the folder on the
// handheld. Each sync that changes something renews it, so a folder without the saved mark is another
// one or an older copy: after a hard reset, on another card or from an older session.
constexpr char markPrefix[] = ".frond-folder-";
constexpr char markKey[] = "activesync-files-id";
constexpr char beforeKey[] = "activesync-files-before";
constexpr char partPrefix[] = ".frond-part-";
// Everything in one folder but Frond's own marks, parts and recovery folder.
constexpr size_t maxEntries = 1024;
constexpr char ownPrefix[] = ".frond-";
constexpr uint64_t maxFileSize = 16 * 1024 * 1024;
constexpr uint64_t maxTransferSize = 128 * 1024 * 1024;

// text is valid UTF-8: plain names, or a path from FolderText.
std::vector<uint16_t> Wide(const std::string& text) {
    std::vector<uint16_t> result;
    for (size_t i = 0; i < text.size();) {
        const auto lead = uint8_t(text[i++]);
        uint32_t c = lead < 0x80 ? lead : lead < 0xe0 ? lead & 0x1f : lead < 0xf0 ? lead & 0x0f : lead & 0x07;
        for (int more = lead < 0xc0 ? 0 : lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3; more > 0 && i < text.size(); --more)
            c = c << 6 | (uint8_t(text[i++]) & 0x3f);
        if (c >= 0x10000) {
            result.push_back(uint16_t(0xd800 + ((c - 0x10000) >> 10)));
            c = 0xdc00 + ((c - 0x10000) & 0x3ff);
        }
        result.push_back(uint16_t(c));
    }
    result.push_back(0);
    return result;
}

// A folder path from the handheld as UTF-8 without its last backslash, empty if it isn't usable.
std::string FolderText(const uint16_t* path) {
    std::string result;
    if (*path != '\\') return result;
    for (; *path; ++path) {
        uint32_t c = *path;
        if (c < ' ' || (c >= 0xdc00 && c < 0xe000)) return {};
        if (c >= 0xd800 && c < 0xdc00) {
            if (path[1] < 0xdc00 || path[1] >= 0xe000) return {};
            c = 0x10000 + ((c - 0xd800) << 10) + (*++path - 0xdc00u);
        }
        if (c < 0x80) {
            result += char(c);
            continue;
        }
        if (c < 0x800) {
            result += char(0xc0 | c >> 6);
        } else {
            if (c < 0x10000) {
                result += char(0xe0 | c >> 12);
            } else {
                result += char(0xf0 | c >> 18);
                result += char(0x80 | (c >> 12 & 0x3f));
            }
            result += char(0x80 | (c >> 6 & 0x3f));
        }
        result += char(0x80 | (c & 0x3f));
    }
    while (!result.empty() && result.back() == '\\') result.pop_back();
    return result;
}

// The folder this profile uses on the handheld. It is chosen on the first exchange and kept: the
// baseline describes that folder, and in another one every file would look deleted.
std::string ChooseGuestFolder(FrondRapi* client, SyncProfile& profile, const std::string& device) {
    if (const auto saved = profile.DeviceValue(device, folderKey); !saved.empty()) return saved;
    std::string documents;
    if (!profile.HasDeviceValue(device, plainBaselineKey)) {
        constexpr uint32_t csidlPersonal = 5;
        std::array<uint16_t, 260> path;
        if (FrondRapiSpecialFolder(client, csidlPersonal, path.data(), path.size())) documents = FolderText(path.data());
    }
    return (documents.empty() ? plainDocuments : documents) + guestFolderName;
}

struct File {
    std::string name;
    uint64_t size;
};
using Files = std::map<std::string, File>;

std::string FileKey(std::string name) {
    if (name.empty() || name.size() > 128 || name.front() == '.' || name.back() == '.' || name.back() == ' ' ||
        name.find_first_of("<>:\"/\\|?*") != std::string::npos)
        return {};
    for (char& c : name) {
        if (c < ' ' || c > '~') return {};
        if ('A' <= c && c <= 'Z') c += 'a' - 'A';
    }
    const auto stem = name.substr(0, name.find('.'));
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
        (stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) &&
         '0' <= stem[3] && stem[3] <= '9'))
        return {};
    return name;
}

struct Listing {
    Files files;
    std::set<std::string> blocked;
    unsigned skipped{};
    size_t entries{};  // counted against maxEntries
    std::set<std::string> marks, parts;  // handheld only
};

bool GuestEntry(void* opaque, const uint16_t* name, size_t length, uint32_t attributes, uint64_t size) {
    auto& listing = *static_cast<Listing*>(opaque);
    // Ignore temporary files from incomplete copies.
    if (length && name[0] == '.') {
        const std::string hidden(name, name + length);
        listing.entries += hidden.rfind(ownPrefix, 0) != 0;
        constexpr size_t start = sizeof(partPrefix) - 1;
        const bool digits = hidden.size() > start && hidden.find_first_not_of("0123456789", start) == std::string::npos;
        if (hidden.rfind(markPrefix, 0) == 0) listing.marks.insert(hidden);
        else if (hidden.rfind(partPrefix, 0) == 0 && digits && !(attributes & 0x10))
            listing.parts.insert(hidden);
        return true;
    }
    ++listing.entries;
    if (std::any_of(name, name + length, [](uint16_t c) { return c < ' ' || c > '~'; })) {
        ++listing.skipped;
        return true;
    }
    std::string display(name, name + length);
    const auto key = FileKey(display);
    if (key.empty() || size > maxFileSize || (attributes & (0x10 | 0x400))) {
        if (!key.empty()) listing.blocked.insert(key);
        ++listing.skipped;
        return true;
    }
    return listing.files.emplace(key, File{std::move(display), size}).second;
}

Listing ReadHostDirectory(const fs::path& folder) {
    Listing listing;
    for (const auto& entry : fs::directory_iterator(folder)) {
        const auto name = entry.path().filename().u8string();
        if (name.rfind(ownPrefix, 0) != 0 && ++listing.entries > maxEntries)
            throw std::runtime_error("Too many files in the profile Files folder.");
        if (!name.empty() && name.front() == '.') continue;
        const auto key = FileKey(name);
        if (!fs::is_regular_file(entry.symlink_status())) {
            if (!key.empty()) listing.blocked.insert(key);
            continue;
        }
        const auto size = entry.file_size();
        if (key.empty() || size > maxFileSize) {
            if (!key.empty()) listing.blocked.insert(key);
            ++listing.skipped;
            continue;
        }
        if (!listing.files.emplace(key, File{name, size}).second)
            throw std::runtime_error("Two files in the profile Files folder have the same Windows Mobile name.");
    }
    return listing;
}

Bytes ReadHostFile(const fs::path& folder, const File& file) {
    const auto path = folder / fs::u8path(file.name);
    if (!fs::is_regular_file(fs::symlink_status(path))) throw std::runtime_error("A profile file changed during sync.");
    std::ifstream in(path, std::ios::binary);
    Bytes data(file.size);
    if (!in || !in.read(reinterpret_cast<char*>(data.data()), data.size()) || in.peek() != EOF)
        throw std::runtime_error("A profile file changed during sync.");
    return data;
}

// The handheld and the folder in use on it.
struct Guest {
    FrondRapi* client;
    std::string folder;
    std::vector<uint16_t> Path(const std::string& name) const { return Wide(folder + "\\" + name); }
};

Bytes ReadGuestFile(const Guest& guest, const File& file) {
    const uint32_t handle = FrondRapiOpenFile(guest.client, guest.Path(file.name).data());
    if (handle == UINT32_MAX) throw std::runtime_error("Couldn't read " + file.name + " from Windows Mobile.");
    Bytes data;
    std::array<uint8_t, 8192> buffer;
    bool ok;
    do {
        uint32_t size;
        const auto remaining = file.size - data.size();
        const auto request = uint32_t(std::min<uint64_t>(buffer.size(), remaining ? remaining : 1));
        ok = FrondRapiRead(guest.client, handle, buffer.data(), request, &size) && size <= remaining;
        if (!ok || !size) break;
        data.insert(data.end(), buffer.begin(), buffer.begin() + size);
    } while (ok);
    if (!FrondRapiCloseFile(guest.client, handle) || !ok || data.size() != file.size)
        throw std::runtime_error("Couldn't read all of " + file.name + " from Windows Mobile.");
    return data;
}

std::string TemporaryName() {
    return partPrefix + std::to_string(std::random_device{}());
}

void WriteGuestFile(const Guest& guest, const std::string& name, const Bytes& data) {
    const auto temporary = guest.Path(TemporaryName());
    const auto destination = guest.Path(name);
    const auto handle = FrondRapiCreate(guest.client, temporary.data());
    if (handle == UINT32_MAX) throw std::runtime_error("Couldn't create a Windows Mobile temporary file.");
    bool ok = true;
    for (size_t i = 0; i < data.size() && ok;) {
        const auto amount = std::min<size_t>(8192, data.size() - i);
        ok = FrondRapiWrite(guest.client, handle, data.data() + i, amount);
        i += amount;
    }
    if (!FrondRapiCloseFile(guest.client, handle) || !ok || !FrondRapiMove(guest.client, temporary.data(), destination.data())) {
        FrondRapiRemove(guest.client, temporary.data());
        throw std::runtime_error("Couldn't copy " + name + " to Windows Mobile.");
    }
}

// Links `from` to `to` without replacing `to`. Every write to the profile folder holds the
// ProfileSyncLock, so where links and renameat2 are both refused (Android before 11) a checked
// rename is safe.
void LinkNoReplace(const fs::path& from, const fs::path& to, std::error_code& error) {
    error.clear();
#ifdef _WIN32
    fs::create_hard_link(from, to, error);
#else
    bool moved = false;
    if (const int failed = frondStorage::publishNoReplace(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), true, moved))
        error = std::error_code(failed, std::generic_category());
#endif
}

void WriteHostFile(const fs::path& folder, const std::string& name, const Bytes& data) {
    const auto temporary = folder / TemporaryName();
    if (!fs::create_directory(temporary)) throw std::runtime_error("Couldn't create a temporary sync folder.");
    try {
        const auto file = temporary / "file";
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        if (!out.write(reinterpret_cast<const char*>(data.data()), data.size()))
            throw std::runtime_error("Couldn't write " + name + " to the profile.");
        out.close();
        if (!out) throw std::runtime_error("Couldn't finish writing " + name + " to the profile.");
        std::error_code linked;
        LinkNoReplace(file, folder / fs::u8path(name), linked);
        if (linked) throw std::runtime_error("Couldn't write " + name + " to the profile.");
        std::error_code gone;
        fs::remove(file, gone);
        fs::remove(temporary);
    } catch (...) {
        std::error_code unused;
        fs::remove_all(temporary, unused);
        throw;
    }
}

std::string FileHash(const Bytes& data) {
    return Sha256Hex(data.data(), data.size());
}

using Baseline = std::map<std::string, std::string>;

Baseline ReadBaseline(const std::string& value) {
    Baseline result;
    std::istringstream input(value);
    for (std::string line; std::getline(input, line);) {
        if (line.size() <= 65 || line[64] != '\t') continue;
        const auto key = line.substr(65);
        if (FileKey(key) == key) result.emplace(key, line.substr(0, 64));
    }
    return result;
}

std::string EncodeBaseline(const Baseline& baseline) {
    std::string result;
    for (const auto& [key, hash] : baseline) result += hash + "\t" + key + "\n";
    return result;
}

// What the profile knows of the folder on the handheld. The mark is renewed before the first change of
// a sync and again after the last. In between, `before` holds what each file sent to the handheld was
// there: a sync that stopped, or a copy of the handheld taken during it, can have either version.
class FolderState {
   public:
    FolderState(const Guest& guest, const Listing& listing, SyncProfile& profile, const std::string& device,
                const char* baselineKey)
        : guest(guest), profile(profile), device(device), baselineKey(baselineKey),
          baseline(ReadBaseline(profile.DeviceValue(device, baselineKey))),
          before(ReadBaseline(profile.DeviceValue(device, beforeKey))) {
        char id[10];
        std::snprintf(id, sizeof(id), "%08x-", unsigned(profile.PcId()));
        prefix = markPrefix + std::string(id);
        for (const auto& mark : listing.marks)
            if (mark.rfind(prefix, 0) == 0) marks.insert(mark);
        const auto saved = profile.DeviceValue(device, markKey);
        if (!saved.empty() && marks.count(saved)) {
            KeepOnly(saved);
            return;
        }
        // In another folder missing files aren't deletions. With no baseline they are sent again and two
        // different copies are both kept. Without a saved mark, after an older Frond, the folder can be
        // the same one, so only the missing files are dropped. Saved before the new mark, so a stop in
        // between starts here again.
        const auto size = baseline.size() + before.size();
        for (auto entry = baseline.begin(); entry != baseline.end();)
            entry = saved.empty() && (listing.files.count(entry->first) || listing.blocked.count(entry->first))
                        ? std::next(entry) : baseline.erase(entry);
        before.clear();
        if (baseline.size() != size) Save();
        Begin();
    }

    // Everything there may be something to settle for.
    std::set<std::string> Keys() const {
        std::set<std::string> keys;
        for (const auto& [key, hash] : baseline) keys.insert(key);
        for (const auto& [key, hash] : before) keys.insert(key);
        return keys;
    }

    std::string Hash(const std::string& key) const {
        const auto found = baseline.find(key);
        return found == baseline.end() ? std::string{} : found->second;
    }

    // The base to compare with. After a sync that stopped, a file sent to the handheld may be missing
    // because it was parked or never arrived. The version from before is replaced if the file wasn't
    // known to have arrived. If it was, someone may have put the old one back, and both are kept. It is
    // never a reason to delete a file.
    std::string Base(const std::string& key, const std::string& remoteHash, bool hasLocal) const {
        const auto found = before.find(key);
        if (!hasLocal || found == before.end() || (!remoteHash.empty() && found->second != remoteHash)) return Hash(key);
        return remoteHash.empty() || !baseline.count(key) ? remoteHash : noFile;
    }
    bool Unfinished(const std::string& key) const { return before.count(key) != 0; }

    // Makes sure of a new mark. A full handheld can refuse it. Nothing may be sent then, and the baseline
    // may only lose files: an older copy with the same mark would read as deletions.
    bool Begin() {
        if (!tried) begun = Renew();
        tried = true;
        return begun;
    }

    // Call before changing the file on either side. Sending needs Begin first.
    void Change(const std::string& key, const std::string& base, bool toGuest) {
        Begin();
        if (toGuest) before[key] = base.empty() ? noFile : base;
        else if (begun) before.erase(key);
        // After an interruption, a missing original may be parked, rather than deleted by a user.
        if (baseline.erase(key)) Save();
    }

    // Both sides have this now. Empty means neither has the file.
    void Agree(const std::string& key, const std::string& hash) {
        if (Hash(key) != hash) {
            if (Begin() && !hash.empty()) baseline[key] = hash;
            else baseline.erase(key);
        }
        settled.insert(key);
    }

    void Save() {
        // before goes first: without it a missing file could read as a deletion.
        if (!before.empty() || profile.HasDeviceValue(device, beforeKey)) Set(beforeKey, EncodeBaseline(before));
        Set(baselineKey, EncodeBaseline(baseline));
    }

    void Finish() {
        Save();
        if (!begun && std::none_of(before.begin(), before.end(), [&](const auto& entry) { return settled.count(entry.first); }))
            return;
        if ((tried && !begun) || !Renew()) return;
        // Only after the new mark is saved: a copy with the last mark can still have the old files.
        for (const auto& key : settled) before.erase(key);
        Set(beforeKey, EncodeBaseline(before));
    }

   private:
    void Set(const char* key, const std::string& value) {
        std::string error;
        if (!profile.SetDeviceValue(device, key, value, &error)) throw std::runtime_error(error);
    }

    // The old mark counts until the new one is saved here, and goes after that. A mark whose answer was
    // lost is never saved, and is removed next time.
    bool Renew() {
        char digits[17];
        std::random_device random;
        std::snprintf(digits, sizeof(digits), "%08x%08x", unsigned(random()), unsigned(random()));
        const auto mark = prefix + digits;
        const auto handle = FrondRapiCreateHidden(guest.client, guest.Path(mark).data());
        const bool made = handle != UINT32_MAX && FrondRapiCloseFile(guest.client, handle);
        if (!FrondRapiConnected(guest.client)) throw std::runtime_error("Couldn't mark the Windows Mobile Frond Sync folder.");
        if (!made) return false;
        Set(markKey, mark);
        KeepOnly(mark);
        return true;
    }

    void KeepOnly(const std::string& mark) {
        for (const auto& old : marks)
            if (old != mark) FrondRapiRemove(guest.client, guest.Path(old).data());
        marks = {mark};
    }

    inline static const std::string noFile = std::string(64, '-');
    const Guest& guest;
    SyncProfile& profile;
    const std::string& device;
    const char* baselineKey;
    std::string prefix;
    Baseline baseline, before;
    std::set<std::string> marks, settled;
    bool tried{false}, begun{false};
};

std::string RecoveryName(const std::string& name) {
    return std::to_string(std::random_device{}()) + "-" + name;
}

fs::path HostRecoveryFolder(const fs::path& folder) {
    const auto recovery = folder / ".frond-recovery";
    fs::create_directory(recovery);
    if (!fs::is_directory(fs::symlink_status(recovery)))
        throw std::runtime_error("Couldn't open the profile file recovery folder.");
    return recovery;
}

void ChangeHostFile(const fs::path& folder, const File& old, const Bytes& expected, const Bytes* replacement) {
    const auto recovery = HostRecoveryFolder(folder);
    const auto parkedName = RecoveryName(old.name);
    const auto parked = recovery / fs::u8path(parkedName);
    const auto original = folder / fs::u8path(old.name);
    // The exclusive directory keeps a concurrent rename from replacing a recovery copy.
    if (!fs::create_directory(parked)) throw std::runtime_error("Couldn't reserve a file recovery folder.");
    const auto parkedFile = parked / fs::u8path(old.name);
    try {
        fs::rename(original, parkedFile);
    } catch (...) {
        std::error_code unused;
        fs::remove(parked, unused);
        throw;
    }
    try {
        if (ReadHostFile(parked, old) != expected)
            throw std::runtime_error("The profile file changed during sync.");
        if (replacement) WriteHostFile(folder, old.name, *replacement);
    } catch (...) {
        // Put the original back only if its name is still free.
        std::error_code error;
        LinkNoReplace(parkedFile, original, error);
        if (!error) {
            fs::remove(parkedFile, error);
            fs::remove(parked, error);
        }
        throw;
    }
}

void ChangeGuestFile(const Guest& guest, const File& old, const Bytes& expected, const Bytes* replacement) {
    const auto recovery = guest.Path(".frond-recovery");
    if (!FrondRapiMakeDirectory(guest.client, recovery.data()))
        throw std::runtime_error("Couldn't create the Windows Mobile file recovery folder.");
    const std::string parkedName = ".frond-recovery\\" + RecoveryName(old.name);
    const auto parked = guest.Path(parkedName);
    const auto original = guest.Path(old.name);
    if (!FrondRapiMove(guest.client, original.data(), parked.data()))
        throw std::runtime_error("Couldn't move " + old.name + " to the Windows Mobile file recovery folder.");
    try {
        if (ReadGuestFile(guest, {parkedName, old.size}) != expected)
            throw std::runtime_error("The Windows Mobile file changed during sync.");
        if (replacement) WriteGuestFile(guest, old.name, *replacement);
    } catch (...) {
        // An intervening guest save can occupy the name. The parked file stays recoverable.
        if (FrondRapiConnected(guest.client)) FrondRapiMove(guest.client, parked.data(), original.data());
        throw;
    }
}

constexpr char notesCategory[] = "WM5 Notes";

bool IsNoteFile(const std::string& key) {
    return key.size() > 4 && key.compare(key.size() - 4, 4, ".pwi") == 0;
}

std::string NoteField(const PimRecord& memo, const char* key) {
    const auto field = memo.extras.find(key);
    return field == memo.extras.end() ? std::string{} : std::string(field->second.begin(), field->second.end());
}

std::optional<std::string> MemoText(const PimRecord& memo) {
    const auto text = memo.fields.find("text");
    if (memo.deleted || text == memo.fields.end()) return std::nullopt;
    return text->second;
}

void SaveNoteLink(SyncProfile& profile, PimRecord& memo, const std::string& key, const std::string& text) {
    memo.extras[noteFileField] = Bytes(key.begin(), key.end());
    memo.extras[noteTextField] = Bytes(text.begin(), text.end());
    std::string error;
    if (!profile.SavePimRecord(memo, error)) throw std::runtime_error(error);
}

using NotePass = ActiveSyncNotes::Pass;

// Refuses an exchange that would put more than maxEntries in either folder, before anything changes. Returns how many
// more files fit in both. A file that's on one side only and was agreed on before is taken for a deletion.
size_t CheckRoom(const Listing& host, const Listing& guest, SyncProfile& profile, const std::string& device,
                 const char* baselineKey) {
    if (guest.entries > maxEntries) throw std::runtime_error("Too many files in the Windows Mobile Frond Sync folder.");
    const auto baseline = ReadBaseline(profile.DeviceValue(device, baselineKey));
    const auto before = ReadBaseline(profile.DeviceValue(device, beforeKey));
    const auto mark = profile.DeviceValue(device, markKey);
    const bool known = !mark.empty() && guest.marks.count(mark);
    size_t onHost = host.entries, onGuest = guest.entries;
    for (const auto& [key, file] : guest.files) {
        if (host.files.count(key) || host.blocked.count(key)) continue;
        if (baseline.count(key) && (known || mark.empty())) --onGuest;
        else ++onHost;
    }
    for (const auto& [key, file] : host.files) {
        if (guest.files.count(key) || guest.blocked.count(key)) continue;
        if (baseline.count(key) && known && !before.count(key)) --onHost;
        else ++onGuest;
    }
    if (std::max(onHost, onGuest) > maxEntries)
        throw std::runtime_error("The profile Files folder and the Windows Mobile Frond Sync folder have too many files together.");
    // Deletions haven't happened yet, so they give no room.
    return maxEntries - std::max({onHost, onGuest, host.entries, guest.entries});
}

// room is how many new files still fit.
NotePass ExportNotes(SyncProfile& profile, const fs::path& folder, bool syncNotes, const ActiveSyncNotes* apart, size_t room) {
    NotePass result;
    std::string error;
    if (!profile.BeginPimChange(error)) throw std::runtime_error(error);
    try {
        std::vector<PimRecord> memos;
        if (!profile.ReadPimRecords(PimKind::memos, true, memos, error)) throw std::runtime_error(error);
        const auto folderFiles = ReadHostDirectory(folder);
        for (auto& memo : memos) {
            const auto linked = NoteField(memo, noteFileField);
            if (!syncNotes || memo.secret || memo.archived || (apart && apart->memos.count(memo.id))) {
                if (!linked.empty()) result.blocked.insert(linked);
                continue;
            }
            const auto text = MemoText(memo);
            if (linked.empty()) {
                if (!text || memo.category != notesCategory || (apart && !apart->newFiles)) continue;
                const auto data = WritePwiNote(*text);
                if (!data) {
                    ++result.unwrittenMemos;
                    continue;
                }
                const auto name = "Frond Memo " + std::to_string(memo.id) + ".pwi";
                const auto key = FileKey(name);
                if (folderFiles.blocked.count(key)) continue;
                if (const auto file = folderFiles.files.find(key); file != folderFiles.files.end()) {
                    if (ReadPwiNote(ReadHostFile(folder, file->second)) != text) continue;
                } else {
                    if (!room) {
                        ++result.memosWithoutRoom;
                        continue;
                    }
                    WriteHostFile(folder, name, *data);
                    --room;
                }
                SaveNoteLink(profile, memo, key, *text);
                continue;
            }

            const auto originalText = NoteField(memo, noteTextField);
            if (text && *text == originalText) continue;
            if (!IsNoteFile(linked) || FileKey(linked) != linked || folderFiles.blocked.count(linked)) continue;
            const auto file = folderFiles.files.find(linked);
            if (file == folderFiles.files.end()) {
                // A stop after parking the old copy must not turn a memo edit into a file deletion.
                if (text) {
                    const auto data = WritePwiNote(*text);
                    if (data && room) {
                        WriteHostFile(folder, linked, *data);
                        --room;
                    } else if (data) {
                        ++result.memosWithoutRoom;
                        result.blocked.insert(linked);
                    } else {
                        ++result.unwrittenMemos;
                        result.blocked.insert(linked);
                    }
                }
                continue;
            }
            const auto old = ReadHostFile(folder, file->second);
            const auto fileText = ReadPwiNote(old);
            if (!fileText) result.fileOnly.insert(linked);
            if (fileText != originalText) {
                if (!text || text != fileText) result.conflicts.insert(linked);
                continue;
            }
            if (!text) {
                ChangeHostFile(folder, file->second, old, nullptr);
                continue;
            }
            auto replacement = old;
            if (ReplacePwiNoteText(replacement, *text))
                ChangeHostFile(folder, file->second, old, &replacement);
            else
                ++result.unwrittenMemos;
        }
        if (!profile.CommitPimChange(error)) throw std::runtime_error(error);
    } catch (...) {
        profile.RollBackPimChange();
        throw;
    }
    return result;
}

void ImportNotes(SyncProfile& profile, const fs::path& folder, const std::set<std::string>& unsettled,
                 bool complete, NotePass& notes, const ActiveSyncNotes* apart) {
    const auto files = ReadHostDirectory(folder);
    const auto available = [&](const std::string& key) {
        return !unsettled.count(key) && !files.blocked.count(key);
    };
    std::string error;
    if (!profile.BeginPimChange(error)) throw std::runtime_error(error);
    try {
        std::vector<PimRecord> memos;
        if (!profile.ReadPimRecords(PimKind::memos, true, memos, error)) throw std::runtime_error(error);
        std::set<std::string> linkedFiles;
        for (auto& memo : memos) {
            const auto key = NoteField(memo, noteFileField);
            if (!IsNoteFile(key)) continue;
            if (apart && apart->memos.count(memo.id)) {
                linkedFiles.insert(key);
                continue;
            }
            if (apart && apart->files && apart->files->count(key) && !memo.secret && !memo.archived) {
                // Another note has its name on the handheld now. An edit here stays as a memo without a file.
                memo.deleted |= MemoText(memo) == NoteField(memo, noteTextField);
                DetachPwiMemo(memo);
                if (!profile.SavePimRecord(memo, error)) throw std::runtime_error(error);
                continue;
            }
            if (!available(key) || memo.secret || memo.archived) {
                linkedFiles.insert(key);
                continue;
            }
            const auto text = MemoText(memo);
            const auto base = NoteField(memo, noteTextField);
            const auto file = files.files.find(key);
            if (file == files.files.end() && complete && (memo.deleted || text == base)) {
                memo.deleted = true;
                DetachPwiMemo(memo);
                if (!profile.SavePimRecord(memo, error)) throw std::runtime_error(error);
                continue;
            }
            linkedFiles.insert(key);
            if (file == files.files.end()) {
                if (complete && text != base) notes.conflicts.insert(key);
                continue;
            }
            const auto updated = ReadPwiNote(ReadHostFile(folder, file->second));
            if (!updated) notes.fileOnly.insert(key);
            if (updated == base) continue;
            if (text != base && text != updated) {
                notes.conflicts.insert(key);
                continue;
            }
            if (memo.deleted || !updated) continue;
            memo.fields["text"] = *updated;
            SaveNoteLink(profile, memo, key, *updated);
        }
        for (const auto& [key, file] : files.files) {
            if (!IsNoteFile(key) || !available(key) || linkedFiles.count(key)) continue;
            if (apart && !apart->files) {
                notes.fileOnly.insert(key);
                continue;
            }
            if (apart && apart->files->count(key)) continue;
            if (const auto text = ReadPwiNote(ReadHostFile(folder, file))) {
                PimRecord memo;
                memo.category = notesCategory;
                memo.fields["text"] = *text;
                SaveNoteLink(profile, memo, key, *text);
            } else {
                notes.fileOnly.insert(key);
            }
        }
        if (!profile.CommitPimChange(error)) throw std::runtime_error(error);
    } catch (...) {
        profile.RollBackPimChange();
        throw;
    }
}

std::string NoteSummary(const NotePass& notes) {
    return (notes.conflicts.empty() ? "" : " Notes: " + std::to_string(notes.conflicts.size()) + " differed.") +
           (notes.fileOnly.empty() ? "" : " Notes kept as files: " + std::to_string(notes.fileOnly.size()) + ".") +
           (notes.unwrittenMemos == 0 ? "" : " Memos with unsupported text: " + std::to_string(notes.unwrittenMemos) + ".") +
           (notes.memosWithoutRoom == 0 ? "" : " Memos left out, the folder is full: " + std::to_string(notes.memosWithoutRoom) + ".");
}

}  // namespace

std::vector<std::string> ListActiveSyncFiles(const std::string& profileFolder) {
    const auto folder = ActiveSyncFilesFolder(profileFolder);
    std::vector<std::string> result;
    if (folder.empty()) return result;
    const auto listing = ReadHostDirectory(fs::u8path(folder));
    for (const auto& [key, file] : listing.files) result.push_back(file.name);
    return result;
}

void AddActiveSyncFile(const std::string& profileFolder, const std::string& name, const std::string& source) {
    const auto folder = ActiveSyncFilesFolder(profileFolder);
    if (folder.empty()) throw std::runtime_error("Enable ActiveSync file exchange first.");
    const auto key = FileKey(name);
    if (key.empty()) throw std::runtime_error("Choose a file with a Windows Mobile-compatible name.");
    const auto target = fs::u8path(folder);
    const auto listing = ReadHostDirectory(target);
    if (listing.files.count(key)) throw std::runtime_error("The profile already has a file with this name.");
    if (listing.entries >= maxEntries) throw std::runtime_error("The profile Files folder is full.");
    const auto input = fs::u8path(source);
    if (!fs::is_regular_file(fs::symlink_status(input))) throw std::runtime_error("Couldn't open the selected file.");
    const auto size = fs::file_size(input);
    if (size > maxFileSize) throw std::runtime_error("Choose a file up to 16 MB.");
    WriteHostFile(target, name, ReadHostFile(input.parent_path(), {input.filename().u8string(), size}));
}

void ExportActiveSyncFile(const std::string& profileFolder, const std::string& name, const std::string& destination) {
    const auto folder = ActiveSyncFilesFolder(profileFolder);
    const auto key = FileKey(name);
    if (folder.empty() || key.empty()) throw std::runtime_error("Couldn't find the profile file.");
    const auto target = fs::u8path(folder);
    const auto listing = ReadHostDirectory(target);
    const auto file = listing.files.find(key);
    if (file == listing.files.end()) throw std::runtime_error("Couldn't find the profile file.");
    const auto data = ReadHostFile(target, file->second);
    std::ofstream output(fs::u8path(destination), std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(data.data()), data.size());
    output.close();
    if (!output) throw std::runtime_error("Couldn't save the profile file.");
}

std::string ActiveSyncGuestFolder(SyncProfile& profile, const std::string& deviceKey) {
    if (const auto saved = profile.LatestDeviceValue(deviceKey + ":", folderKey)) return *saved;
    if (profile.LatestDeviceValue(deviceKey + ":", plainBaselineKey)) return std::string(plainDocuments) + guestFolderName;
    return {};
}

std::string ExchangeActiveSyncFiles(FrondRapi* client, SyncProfile& profile, const std::string& device,
                                    const std::string& profileFolder, bool syncNotes, ActiveSyncNotes* apart) {
    const auto enabled = ActiveSyncFilesFolder(profileFolder);
    if (enabled.empty()) return {};
    const auto folder = fs::u8path(enabled);
    const Guest target{client, ChooseGuestFolder(client, profile, device)};
    if (!FrondRapiMakeDirectory(client, Wide(target.folder).data()))
        throw std::runtime_error("Couldn't create the Windows Mobile Frond Sync folder.");
    Listing guest;
    if (!FrondRapiList(client, target.Path("*").data(), GuestEntry, &guest))
        throw std::runtime_error("Couldn't list the Windows Mobile Frond Sync folder.");

    // Another folder's baseline has its own key: a Frond from before the folder was asked for only
    // knows plainBaselineKey and would take its files as deleted.
    const auto baselineKey = target.folder == std::string(plainDocuments) + guestFolderName ? plainBaselineKey
                                                                                             : "activesync-files-v2";
    const size_t room = CheckRoom(ReadHostDirectory(folder), guest, profile, device, baselineKey);
    auto notes = ExportNotes(profile, folder, syncNotes, apart, room);
    const auto host = ReadHostDirectory(folder);
    constexpr char cursorKey[] = "activesync-files-cursor";
    if (std::string error; !profile.SetDeviceValue(device, folderKey, target.folder, &error)) throw std::runtime_error(error);
    // Copies that a stopped sync left half written.
    for (const auto& part : guest.parts) FrondRapiRemove(client, target.Path(part).data());
    FolderState state(target, guest, profile, device, baselineKey);
    auto keys = state.Keys();
    for (const auto& [key, file] : host.files) keys.insert(key);
    for (const auto& [key, file] : guest.files) keys.insert(key);

    uint64_t remaining = maxTransferSize;
    const auto first = keys.lower_bound(profile.DeviceValue(device, cursorKey));
    std::vector<std::string> order(first, keys.end());
    order.insert(order.end(), keys.begin(), first);
    std::string deferred;
    unsigned sent = 0, received = 0, conflicts = 0, removed = 0, waiting = 0, full = 0;
    size_t onHost = host.entries, onGuest = guest.entries;
    std::set<std::string> unsettled = guest.blocked;
    for (const auto& key : order) {
        if (!deferred.empty() || host.blocked.count(key) || guest.blocked.count(key) || notes.blocked.count(key) ||
            notes.conflicts.count(key)) {
            unsettled.insert(key);
            continue;
        }
        const auto local = host.files.find(key);
        const auto remote = guest.files.find(key);
        const bool hasLocal = local != host.files.end(), hasRemote = remote != guest.files.end();
        if (!hasLocal && !hasRemote) {
            state.Agree(key, {});
            continue;
        }
        if (state.Hash(key).empty() && !state.Unfinished(key) && hasLocal && hasRemote &&
            local->second.size != remote->second.size) {
            ++conflicts;
            unsettled.insert(key);
            continue;
        }
        if (hasRemote && remote->second.size > remaining) {
            deferred = key;
            unsettled.insert(key);
            continue;
        }
        if (hasRemote) remaining -= remote->second.size;
        const auto localData = hasLocal ? ReadHostFile(folder, local->second) : Bytes{};
        const auto remoteData = hasRemote ? ReadGuestFile(target, remote->second) : Bytes{};
        const auto localHash = hasLocal ? FileHash(localData) : std::string{};
        const auto remoteHash = hasRemote ? FileHash(remoteData) : std::string{};
        if (localHash == remoteHash) {
            state.Agree(key, localHash);
            continue;
        }

        const auto base = state.Base(key, remoteHash, hasLocal);
        const bool send = remoteHash == base;
        const bool receive = localHash == base;
        // A note that syncs by itself only comes here. Writing its file would make another note of it.
        const bool only = send && apart && apart->files && apart->files->count(key);
        if (only || (!send && !receive)) {
            ++conflicts;
            unsettled.insert(key);
            continue;
        }
        // New files can come before the deletions, and a deletion doesn't happen when the other side was edited.
        if ((send && !hasRemote && onGuest >= maxEntries) || (!send && !hasLocal && onHost >= maxEntries)) {
            ++full;
            unsettled.insert(key);
            continue;
        }
        if (send && !state.Begin()) {
            ++waiting;
            unsettled.insert(key);
            continue;
        }
        const auto cost = send ? localData.size() + remoteData.size() : 0;
        if (cost > remaining) {
            deferred = key;
            unsettled.insert(key);
            continue;
        }
        remaining -= cost;
        state.Change(key, base, send && hasLocal);
        if (send) {
            if (hasRemote) ChangeGuestFile(target, remote->second, remoteData, hasLocal ? &localData : nullptr);
            else WriteGuestFile(target, local->second.name, localData);
            if (hasLocal) ++sent, onGuest += !hasRemote;
            else ++removed, --onGuest;
        } else {
            if (hasLocal) ChangeHostFile(folder, local->second, localData, hasRemote ? &remoteData : nullptr);
            else WriteHostFile(folder, remote->second.name, remoteData);
            if (hasRemote) ++received, onHost += !hasLocal;
            else ++removed, --onHost;
        }
        state.Agree(key, send ? localHash : remoteHash);
        // A sync that stops later keeps what was agreed so far.
        state.Save();
    }
    state.Finish();
    std::string error;
    if (!profile.SetDeviceValue(device, cursorKey, deferred, &error)) throw std::runtime_error(error);
    if (syncNotes && apart) {
        apart->waiting = true, apart->complete = deferred.empty();
        apart->unsettled = std::move(unsettled), apart->pass = std::move(notes);
        notes = {};
    } else if (syncNotes) ImportNotes(profile, folder, unsettled, deferred.empty(), notes, nullptr);
    return "Files: " + std::to_string(sent) + " sent, " + std::to_string(received) + " received, " +
           std::to_string(conflicts) + " differed, " + std::to_string(host.skipped + guest.skipped) + " skipped, " +
           std::to_string(removed) + " removed." +
           (removed || sent || received ? " Replaced and removed files are kept in .frond-recovery." : "") +
           (waiting == 0 ? "" : " The handheld refused a new file. Changes not sent: " + std::to_string(waiting) + ".") +
           (full == 0 ? "" : " The folder is full. Files not copied: " + std::to_string(full) + ".") +
           (deferred.empty() ? "" : " File exchange will continue on the next sync.") +
           NoteSummary(notes);
}

std::string ImportActiveSyncNotes(SyncProfile& profile, const std::string& profileFolder, ActiveSyncNotes& notes) {
    const auto folder = ActiveSyncFilesFolder(profileFolder);
    if (!notes.waiting || folder.empty()) return {};
    notes.waiting = false;
    ImportNotes(profile, fs::u8path(folder), notes.unsettled, notes.complete, notes.pass, &notes);
    return NoteSummary(notes.pass);
}

}  // namespace frondSync
