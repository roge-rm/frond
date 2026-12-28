#include "PsionSync.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>

#include "EpocAgenda.h"
#include "EpocPim.h"
#include "EpocStore.h"
#include "Sha256.h"
#include "SyncManager.h"
#include "SyncStore.h"

namespace frondPlp {
namespace {
namespace fs = std::filesystem;
using frondSync::SyncManager;
using frondSync::SyncStatus;

const std::string contactsPath = "C:\\System\\Data\\Contacts.cdb";
const std::string stagedPath = "C:\\System\\Data\\Contacts.frond";
const std::string defaultAgendaPath = "C:\\Documents\\Agenda";
const std::string agendaSettings = "C:\\System\\Apps\\Agenda\\Agenda.ini";
const std::string agendaProgram = "Z:\\System\\Apps\\Agenda\\Agenda.app";
// The apps let go of their files a moment after they close: in-use answers are tried again, each try a
// round trip on the link.
constexpr int inUseTries = 80;
constexpr int agendaPollTries = 40;
constexpr uint64_t agendaStartNs = 1000000000, agendaPollNs = 100000000;

std::string FoldPath(std::string path) {
    for (char& c : path) {
        const auto byte = static_cast<unsigned char>(c);
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 0xc0 && byte <= 0xde && byte != 0xd7))
            c = char(byte + 0x20);
    }
    return path;
}

bool IsAgendaProcess(const std::string& id) { return FoldPath(id).rfind("agenda.$", 0) == 0; }

std::optional<std::string> ReadAgendaPath(const Bytes& settings) {
    frondSync::EpocStore store;
    std::string error;
    if (!store.Load(settings, error) || store.Uid(1) != 0x100000e4 || store.Uid(2) != 0x10000084)
        return std::nullopt;
    const auto& index = store.Stream(store.Root());
    size_t at = 0;
    uint32_t count = 0, document = 0;
    if (!frondSync::GetCardinality(index, at, count) || index.size() - at != uint64_t(count) * 8)
        return std::nullopt;
    // The settings dictionary points to the last Agenda document.
    for (; at < index.size(); at += 8) {
        if (GetU32(index, at) != 0x100000fb) continue;
        if (document) return std::nullopt;
        document = GetU32(index, at + 4);
        if (!document) return std::nullopt;
    }
    const auto& name = store.Stream(document);
    at = 0;
    uint32_t descriptor = 0;
    if (!frondSync::GetCardinality(name, at, descriptor) || !(descriptor & 1) ||
        (descriptor >> 1) != name.size() - at)
        return std::nullopt;
    std::string path(name.begin() + at, name.end());
    // Leave room for the staging suffix within EPOC's 256-byte path limit.
    if (path.size() < 4 || path.size() > 250 || (path[0] != 'C' && path[0] != 'c') ||
        path[1] != ':' || path[2] != '\\')
        return std::nullopt;
    for (size_t start = 3; start <= path.size();) {
        const auto end = path.find('\\', start);
        const auto part = path.substr(start, end - start);
        if (part.empty() || part.back() == '.' || part.back() == ' ' ||
            part.find_first_of("/:*?\"<>|") != std::string::npos)
            return std::nullopt;
        for (unsigned char c : part)
            if (c < 0x20 || c == 0x7f) return std::nullopt;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    path[0] = 'C';
    return FoldPath(path) == FoldPath(defaultAgendaPath) ? defaultAgendaPath : path;
}
}  // namespace

struct PsionPimSync::Session : std::enable_shared_from_this<Session> {
    Remote* remote{nullptr};
    std::function<void(JobResult)> finished;
    frondSync::SyncLibrary library;
    frondSync::ProfileSyncLock lock;
    frondSync::SyncProfile profile;
    frondSync::ProfileInfo info;
    frondSync::Assignment assignment;
    std::unique_ptr<frondSync::EpocContactSync> sync;
    std::unique_ptr<frondSync::EpocAgendaSync> agenda;
    frondSync::PimSyncCounts counts, agendaCounts;
    std::string key, message, agendaNote;
    std::string agendaPath = defaultAgendaPath;
    std::string agendaFingerprintKey;
    std::set<std::string> agendaPreviousProcesses;
    Bytes original, updated, agendaOriginal, agendaUpdated;
    bool hasAgenda{false}, hasContacts{true};
    AgendaAlarms agendaAlarms = AgendaAlarms::refresh;
    bool openForAlarms = false;
    // The profile transaction Contacts and Agenda share, open until Keep or Drop.
    bool changeOpen{false};
    std::shared_ptr<const frondSync::SyncOptions> chosenOptions;
    std::function<bool(const Plan&)> review;
    bool previewOnly{false};
    // A file a stopped sync left under its staging name.
    struct Left {
        bool found{false};
        bool adopt{false};  // the real one is gone, so this is the whole file, to be given its name back
        Bytes data;
    } contactsLeft, agendaLeft;
    fs::path keep;  // the profile's copies of this Psion's files
    std::string keptNote;
    bool contactsAgain{false}, agendaAgain{false};

    ~Session() {
        if (changeOpen) profile.RollBackPimChange();
    }

    void Stage(const std::string& stage) {
        SyncManager::Get().Update([&](SyncStatus& s) { s.stage = stage; });
    }
    void Fail(const std::string& why) {
        auto done = std::move(finished);
        if (done) done({-1, why});
    }

    // Tries again after an in-use answer.
    void Retry(int tries, std::function<void(std::function<void(int32_t)>)> step, std::function<void(int32_t)> then) {
        auto self = shared_from_this();
        step([self, tries, step, then](int32_t s) {
            if (s != errInUse || tries <= 1) return then(s);
            self->remote->DriveInfo('C', [self, tries, step, then](int32_t, Rfsv32::DriveInfo) {
                self->Retry(tries - 1, step, then);
            });
        });
    }

    void Start() {
        Stage("reading");
        if (!hasContacts) return ReadAgendaSettings();
        auto self = shared_from_this();
        auto data = std::make_shared<Bytes>();
        Retry(inUseTries, [self, data](std::function<void(int32_t)> next) {
            self->remote->Read(contactsPath, [data, next](int32_t s, Bytes d) {
                *data = std::move(d);
                next(s);
            });
        }, [self, data](int32_t s) {
            const bool missing = s == errNotFound || s == errPathNotFound;
            if (s != errNone && !missing) return self->Fail("Contacts.cdb: " + ErrorText(s));
            if (!missing) self->original = std::move(*data);
            self->ReadLeft(stagedPath, self->contactsLeft, "Contacts.frond", [self, missing] {
                std::string error;
                if (missing && self->contactsLeft.found && frondSync::EpocContacts().Load(self->contactsLeft.data, error)) {
                    self->original = self->contactsLeft.data;
                    self->contactsLeft.adopt = true;
                } else if (missing) {
                    self->message = "There are no contacts on the Psion yet. Open Contacts there once, then sync.";
                    auto done = std::move(self->finished);
                    return done({errNone, self->message});
                }
                self->ReadAgendaSettings();
            });
        });
    }

    void ReadLeft(const std::string& staged, Left& left, const std::string& name, std::function<void()> then) {
        auto self = shared_from_this();
        remote->Read(staged, [self, &left, name, then](int32_t s, Bytes d) {
            if (s != errNone && s != errNotFound && s != errPathNotFound) return self->Fail(name + ": " + ErrorText(s));
            left.found = s == errNone;
            if (left.found) left.data = std::move(d);
            then();
        });
    }

    void ReadAgendaSettings() {
        auto self = shared_from_this();
        auto data = std::make_shared<Bytes>();
        Retry(inUseTries, [self, data](std::function<void(int32_t)> next) {
            self->remote->Read(agendaSettings, [data, next](int32_t s, Bytes d) {
                *data = std::move(d);
                next(s);
            });
        }, [self, data](int32_t s) {
            if (s == errNotFound || s == errPathNotFound) return self->ReadAgenda();
            if (s != errNone) return self->Fail("Agenda.ini: " + ErrorText(s));
            const auto path = ReadAgendaPath(*data);
            if (!path) {
                self->agendaNote = "Agenda left as it is: its settings don't name a supported file on C:.";
                return self->Merge();
            }
            self->agendaPath = *path;
            self->ReadAgenda();
        });
    }

    void ReadAgenda() {
        auto self = shared_from_this();
        auto data = std::make_shared<Bytes>();
        Retry(inUseTries, [self, data](std::function<void(int32_t)> next) {
            self->remote->Read(self->agendaPath, [data, next](int32_t s, Bytes d) {
                *data = std::move(d);
                next(s);
            });
        }, [self, data](int32_t s) {
            const bool missing = s == errNotFound || s == errPathNotFound;
            if (s != errNone && !missing) return self->Fail("Agenda: " + ErrorText(s));
            if (!missing) self->agendaOriginal = std::move(*data);
            self->hasAgenda = !missing;
            self->ReadLeft(self->agendaPath + ".frond", self->agendaLeft, "Agenda", [self, missing] {
                std::string error;
                if (missing && self->agendaLeft.found && frondSync::EpocStore().Load(self->agendaLeft.data, error)) {
                    self->agendaOriginal = self->agendaLeft.data;
                    self->hasAgenda = self->agendaLeft.adopt = true;
                } else if (missing) {
                    self->agendaNote = "There's no Agenda file on the Psion yet.";
                }
                self->Merge();
            });
        });
    }

    // Writes a file under another name, then swaps it in for the old one.
    void Swap(const std::string& path, const std::string& staged, const Bytes& data, const std::string& name,
              std::function<void()> then) {
        auto self = shared_from_this();
        remote->Write(staged, data, [self, path, staged, name, then](int32_t s) {
            if (s != errNone) return self->Fail(name + ": " + ErrorText(s));
            self->Retry(inUseTries, [self, path](std::function<void(int32_t)> next) { self->remote->Delete(path, next); },
                        [self, path, staged, name, then](int32_t d) {
                if (d != errNone && d != errNotFound) {
                    // With its answer lost the old file may be gone, and the staged one the only copy.
                    if (d != errDisconnected) self->remote->Delete(staged, [](int32_t) {});
                    return self->Fail(name + ": " + ErrorText(d));
                }
                self->remote->Rename(staged, path, [self, name, then](int32_t r) {
                    if (r != errNone) return self->Fail(name + ": " + ErrorText(r));
                    then();
                });
            });
        });
    }

    void Identify(const std::string& identity) {
        auto& manager = SyncManager::Get();
        const auto options = chosenOptions ? *chosenOptions : manager.Options();
        std::string error;
        if (!library.Open(options.root.empty() ? manager.Root() : options.root, error)) throw std::runtime_error(error);
        key = options.machineKey.empty() ? "psion:" + identity : frondSync::MachineDeviceKey(options.machineKey);
        std::optional<frondSync::ProfileInfo> chosen;
        const auto assigned = library.FindAssignment(key);
        const std::string wanted = !options.profile.empty() ? options.profile : assigned ? std::string() : "Default";
        if (wanted.empty()) chosen = library.FindProfile(assigned->profileId);
        else if (!(chosen = library.FindProfile(wanted))) {
            frondSync::ProfileInfo made;
            if (!library.CreateProfile(wanted, made, error)) throw std::runtime_error(error);
            chosen = made;
        }
        if (!chosen) throw std::runtime_error("The device's sync profile is gone. Choose one in Sync.");
        if (!lock.Acquire(library.Root(), chosen->id, error)) throw std::runtime_error(error);
        const auto current = library.FindProfile(chosen->id);
        if (!current || current->folder != chosen->folder) throw std::runtime_error("The sync profile changed.");
        info = *current;
        if (!profile.Open(library.ProfilePath(info), error)) throw std::runtime_error(error);
        if (previewOnly) {
            // Another profile's links don't count: an empty generation merges as Assign's new one would.
            assignment = {};
            if (assigned && assigned->profileId == info.id && assigned->kind == "psion") assignment = *assigned;
            manager.Update([&](SyncStatus& s) { s.profile = info.name; });
            return;
        }
        if (!library.Assign(key, info.id, error, "psion")) throw std::runtime_error(error);
        const auto selected = library.FindAssignment(key);
        if (!selected || selected->profileId != info.id) throw std::runtime_error("The device's profile assignment changed.");
        assignment = *selected;
        manager.Update([&](SyncStatus& s) { s.profile = info.name; });
    }

    void MergeAgenda(const std::string& scope, std::string& error) {
        using frondSync::PimAction;
        using frondSync::PimKind;
        if (profile.GetPimAction(key, PimKind::calendar) == PimAction::skip &&
            profile.GetPimAction(key, PimKind::tasks) == PimAction::skip)
            return;
        Stage("agenda");
        const std::string pathKey = "agenda-path:" + scope;
        agendaFingerprintKey = "agenda-fingerprint:" + scope;
        const std::string path = FoldPath(agendaPath);
        std::string previousPath = profile.DeviceValue(key, pathKey);
        if (previousPath.empty() && !profile.DeviceValue(key, "agenda-last-uid:" + scope).empty())
            previousPath = FoldPath(defaultAgendaPath);
        const auto originalHash = frondSync::Sha256Hex(agendaOriginal.data(), agendaOriginal.size());
        if (!previousPath.empty() && previousPath != path &&
            profile.DeviceValue(key, agendaFingerprintKey) != originalHash) {
            agendaNote = "Agenda left as it is: this file differs from the last synced Agenda.";
            return;
        }
        agenda = std::make_unique<frondSync::EpocAgendaSync>(profile, key, scope);
        if (!agenda->Run(agendaOriginal, agendaUpdated, agendaCounts, error)) throw std::runtime_error(error);
        if (!agenda->Skipped().empty()) {
            agendaNote = "Agenda left as it is: " + agenda->Skipped();
            return;
        }
        const auto savedHash = agendaUpdated.empty() ? originalHash :
            frondSync::Sha256Hex(agendaUpdated.data(), agendaUpdated.size());
        if (!profile.SetDeviceValue(key, pathKey, path, &error) ||
            !profile.SetDeviceValue(key, agendaFingerprintKey, savedHash, &error))
            throw std::runtime_error(error);
    }

    std::string PlanToken() {
        using frondSync::PimKind;
        auto hash = [](const Bytes& b) { return frondSync::Sha256Hex(b.data(), b.size()); };
        std::string all = hash(original) + (hasAgenda ? hash(agendaOriginal) : "");
        for (const PimKind kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks}) {
            all += "\n" + std::to_string(int(profile.GetPimAction(key, kind)));
            for (const auto& r : profile.PimRecords(kind, true))
                all += ";" + std::to_string(r.id) + "." + std::to_string(r.revision) + (r.deleted ? "d" : "");
        }
        return frondSync::Sha256Hex(reinterpret_cast<const uint8_t*>(all.data()), all.size());
    }

    void Merge() {
        std::string token;
        try {
            std::string error;
            if (hasContacts) {
                Stage("contacts");
                frondSync::EpocContacts book;
                if (!book.Load(original, error)) throw std::runtime_error("Contacts.cdb: " + error);
                Identify(book.Identity());
            } else {
                Identify({});
            }
            keep = fs::u8path(library.ProfilePath(info)) / "psion" /
                   frondSync::Sha256Hex(reinterpret_cast<const uint8_t*>(key.data()), key.size()).substr(0, 16);
            contactsAgain = contactsLeft.adopt && profile.GetPimAction(key, frondSync::PimKind::contacts) !=
                                                      frondSync::PimAction::skip &&
                            FromCopy("Contacts.cdb", contactsLeft.data, original);
            agendaAgain = agendaLeft.adopt && FromCopy("Agenda", agendaLeft.data, agendaOriginal);
            if (review) token = PlanToken();
            if (!profile.BeginPimChange(error)) throw std::runtime_error(error);
            changeOpen = true;
            const std::string scope = key + "/" + assignment.generation;
            if (hasContacts) {
                sync = std::make_unique<frondSync::EpocContactSync>(profile, key, scope, true);
                if (!sync->Run(original, updated, counts, error)) throw std::runtime_error(error);
                if (contactsAgain && updated.empty()) updated = original;
            }
            if (hasAgenda) MergeAgenda(scope, error);
            if (agendaAgain && agenda && agendaNote.empty() && agendaUpdated.empty()) agendaUpdated = agendaOriginal;
        } catch (const std::exception& e) {
            return Fail(e.what());
        }
        const bool writes = !updated.empty() || !agendaUpdated.empty() || contactsLeft.adopt || agendaLeft.adopt;
        if (review && !review({hasContacts, bool(agenda), counts, agendaCounts, writes, token, agendaNote})) {
            auto done = std::move(finished);
            return done({errCancelled, "Nothing was written."});
        }
        if (!KeepCopies(writes) && writes) return Fail("Couldn't keep a copy of the Psion's files in " + keep.u8string() + ".");
        if (writes) Stage("writing");
        auto self = shared_from_this();
        auto writeAgenda = [self] {
            const std::string staged = self->agendaPath + ".frond";
            self->Adopt(self->agendaLeft, staged, self->agendaPath, "Agenda", [self, staged] {
                // The sync that was stopped never got to the alarms.
                self->openForAlarms = self->agendaLeft.adopt;
                if (self->agendaUpdated.empty()) return self->Finish();
                self->Swap(self->agendaPath, staged, self->agendaUpdated, "Agenda", [self] {
                    if (self->agenda->AlarmsChanged()) {
                        self->openForAlarms = self->agendaAlarms != AgendaAlarms::refresh;
                        if (!self->openForAlarms) return self->RefreshAgendaAlarms();
                    }
                    self->Finish();
                });
            });
        };
        Adopt(contactsLeft, stagedPath, contactsPath, "Contacts.cdb", [self, writeAgenda] {
            if (self->updated.empty()) return writeAgenda();
            self->Swap(contactsPath, stagedPath, self->updated, "Contacts.cdb", writeAgenda);
        });
    }

    void Adopt(const Left& left, const std::string& staged, const std::string& path, const std::string& name,
               std::function<void()> then) {
        if (!left.adopt) return then();
        auto self = shared_from_this();
        remote->Rename(staged, path, [self, name, then](int32_t s) {
            if (s != errNone) return self->Fail(name + ": " + ErrorText(s));
            then();
        });
    }

    // Copies of the Psion's files as they are, kept until the next sync. After one that stopped while writing,
    // the copies from before it are put aside for good, and so is a staged file that's about to be written over.
    bool KeepCopies(bool writes) {
        std::error_code ec;
        fs::create_directories(keep, ec);
        const bool unfinished = fs::exists(keep / "unfinished", ec);
        bool ok = true;
        auto copy = [&](const std::string& name, bool there, const Bytes& data) {
            const fs::path file = keep / name;
            if (unfinished && fs::exists(file, ec)) {
                const Bytes before = Contents(file);
                if ((!there || before != data) && !PutAside(name, before)) {
                    ok = false;
                    return;
                }
            }
            if (there) ok = Save(file, data) && ok;
        };
        copy("Contacts.cdb", hasContacts, original);
        copy("Agenda", hasAgenda, agendaOriginal);
        if (contactsLeft.found && !contactsLeft.adopt) ok = PutAside("Contacts.cdb", contactsLeft.data) && ok;
        if (agendaLeft.found && !agendaLeft.adopt) ok = PutAside("Agenda", agendaLeft.data) && ok;
        if (ok && writes) {
            const std::string made = Made("Contacts.cdb", updated) + Made("Agenda", agendaUpdated);
            ok = Save(keep / "unfinished", Bytes(made.begin(), made.end()));
        }
        return ok;
    }
    // The marker of a sync that's writing lists the files it stages.
    static std::string Made(const std::string& name, const Bytes& data) {
        return name + " " + frondSync::Sha256Hex(data.data(), data.size()) + "\n";
    }
    // A staged file that the profile's own stopped sync made: the profile forgot that sync, so the merge starts
    // from the copy it began with, or what it sent would come back as new.
    bool FromCopy(const std::string& name, const Bytes& staged, Bytes& from) {
        const Bytes marker = Contents(keep / "unfinished");
        const std::string text(marker.begin(), marker.end());
        std::error_code ec;
        if (text.find(Made(name, staged)) == std::string::npos || !fs::exists(keep / name, ec)) return false;
        from = Contents(keep / name);
        return true;
    }
    static Bytes Contents(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    static bool Save(const fs::path& file, const Bytes& data) {
        fs::path part = file;
        part += ".part";
        std::ofstream out(part, std::ios::binary);
        out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
        out.close();
        std::error_code ec;
        if (out) fs::rename(part, file, ec);
        return out && !ec;
    }
    // Under a name of its own, once for the same contents.
    bool PutAside(const std::string& name, const Bytes& data) {
        std::error_code ec;
        for (int i = 1;; i++) {
            const std::string aside = name + " (" + std::to_string(i) + ")";
            if (fs::exists(keep / aside, ec)) {
                if (Contents(keep / aside) == data) return true;
                continue;
            }
            if (ec || !Save(keep / aside, data)) return false;
            keptNote += " A copy from a sync that stopped is in " + (keep / aside).u8string() + ".";
            return true;
        }
    }

    // Opening the changed document lets EPOC register its alarms. The normal sync restart restores
    // any Agenda window that was open before the link job.
    void RefreshAgendaAlarms() {
        auto self = shared_from_this();
        remote->Programs('C', [self](int32_t status, std::vector<Rpcs::Process> programs) {
            if (status != errNone) return self->Fail("Agenda could not update its alarms: " + ErrorText(status));
            for (const auto& p : programs) self->agendaPreviousProcesses.insert(p.id);
            // The fixed RPCS program field holds 128 bytes including the terminating zero.
            const bool documentFits = self->agendaPath.size() < 128;
            self->remote->Exec(documentFits ? self->agendaPath : agendaProgram,
                               documentFits ? std::string{} : self->agendaPath, [self](int32_t s) {
                if (s != errNone) return self->Fail("Agenda could not open to update its alarms: " + ErrorText(s));
                // RPCS accepts the launch before Agenda has opened the file and registered its alarms.
                self->remote->AfterGuestTime(agendaStartNs, [self] { self->WaitForAgenda(agendaPollTries); });
            });
        });
    }

    void WaitForAgenda(int tries) {
        auto self = shared_from_this();
        remote->Programs('C', [self, tries](int32_t s, std::vector<Rpcs::Process> programs) {
            if (s != errNone) return self->Fail("Agenda could not update its alarms: " + ErrorText(s));
            const auto path = FoldPath(self->agendaPath);
            const auto command = FoldPath(agendaProgram) + " " + path;
            const auto running = std::find_if(programs.begin(), programs.end(), [&](const Rpcs::Process& p) {
                if (self->agendaPreviousProcesses.count(p.id) || !IsAgendaProcess(p.id))
                    return false;
                const auto args = FoldPath(p.arguments);
                return args == path || args == command;
            });
            if (running == programs.end()) {
                if (tries > 1)
                    return self->remote->AfterGuestTime(agendaPollNs, [self, tries] { self->WaitForAgenda(tries - 1); });
                return self->Fail("Agenda did not open to update its alarms.");
            }
            const auto id = running->id;
            self->remote->Stop(id, [self, id](int32_t stopped) {
                if (stopped != errNone && stopped != errNotFound)
                    return self->Fail("Agenda could not close: " + ErrorText(stopped));
                self->remote->AfterGuestTime(agendaPollNs, [self, id] { self->WaitForAgendaClosed(id, agendaPollTries); });
            });
        });
    }

    void WaitForAgendaClosed(const std::string& id, int tries) {
        auto self = shared_from_this();
        remote->Programs('C', [self, id, tries](int32_t s, std::vector<Rpcs::Process> programs) {
            if (s != errNone) return self->Fail("Agenda could not close: " + ErrorText(s));
            if (std::any_of(programs.begin(), programs.end(), [&id](const Rpcs::Process& p) { return p.id == id; })) {
                if (tries == agendaPollTries / 2) {
                    // The app may have appeared in the process list before it could handle Close.
                    return self->remote->Stop(id, [self, id, tries](int32_t stopped) {
                        if (stopped != errNone && stopped != errNotFound)
                            return self->Fail("Agenda could not close: " + ErrorText(stopped));
                        self->remote->AfterGuestTime(agendaPollNs, [self, id, tries] {
                            self->WaitForAgendaClosed(id, tries - 1);
                        });
                    });
                }
                if (tries > 1)
                    return self->remote->AfterGuestTime(agendaPollNs, [self, id, tries] {
                        self->WaitForAgendaClosed(id, tries - 1);
                    });
                return self->Fail("Agenda did not close after updating its alarms.");
            }
            self->ReadRefreshedAgenda();
        });
    }

    void ReadRefreshedAgenda() {
        auto self = shared_from_this();
        auto data = std::make_shared<Bytes>();
        Retry(inUseTries, [self, data](std::function<void(int32_t)> next) {
            self->remote->Read(self->agendaPath, [data, next](int32_t s, Bytes d) {
                *data = std::move(d);
                next(s);
            });
        }, [self, data](int32_t s) {
            if (s != errNone) return self->Fail("Agenda could not close: " + ErrorText(s));
            std::string error;
            const auto hash = frondSync::Sha256Hex(data->data(), data->size());
            if (!self->profile.SetDeviceValue(self->key, self->agendaFingerprintKey, hash, &error))
                return self->Fail(error);
            self->Finish();
        });
    }

    // The file is in place; the profile's changes wait for Keep.
    void Finish() {
        if (hasContacts) {
            message = "Contacts synced: " + std::to_string(counts.uploaded) + " to the Psion, " +
                      std::to_string(counts.downloaded) + " from it, " + std::to_string(counts.deleted) + " deleted";
            if (counts.conflicts) message += ", " + std::to_string(counts.conflicts) + " changed on both sides kept as copies";
            message += ".";
        } else {
            message = "Contacts aren't available on this device.";
        }
        if (agenda && agendaNote.empty()) {
            const auto& a = agendaCounts;
            message += " Agenda synced: " + std::to_string(a.uploaded) + " to the Psion, " + std::to_string(a.downloaded) +
                       " from it, " + std::to_string(a.deleted) + " deleted";
            if (a.conflicts) message += ", " + std::to_string(a.conflicts) + " changed on both sides kept as copies";
            message += ".";
        }
        if (agenda && !agenda->Note().empty()) message += " " + agenda->Note();
        if (!agendaNote.empty()) message += " " + agendaNote;
        message += keptNote;
        if (openForAlarms) message += " Open Agenda to register changed alarms.";
        auto done = std::move(finished);
        done({errNone, message});
    }

    bool Keep(std::string& error) {
        // The actions are marked done inside the transaction, then it's committed: a failure anywhere drops it all.
        if (sync && !sync->Commit(error)) return false;
        if (agenda && !agenda->Finish(error)) return false;
        if (changeOpen) {
            if (!profile.CommitPimChange(error)) return false;
            changeOpen = false;
        }
        sync.reset();
        agenda.reset();
        std::error_code ec;
        if (!keep.empty()) fs::remove(keep / "unfinished", ec);
        if (!profile.IsOpen()) return true;
        assignment.lastSync = frondSync::NowSeconds();
        std::string ignored;
        library.FinishAssignment(assignment, ignored);
        profile.Log(key, "Psion sync: " + message);
        return true;
    }

    // Drops the profile's changes, then logs why.
    void Drop(const std::string& why) {
        finished = {};
        sync.reset();
        agenda.reset();
        if (changeOpen) profile.RollBackPimChange();
        changeOpen = false;
        if (profile.IsOpen() && !key.empty()) profile.Log(key, "Psion sync: " + why);
    }
};

namespace {
void EndStatus(bool ok, const std::string& message) {
    SyncManager::Get().Update([&](SyncStatus& s) {
        s.state = ok ? SyncStatus::State::done : SyncStatus::State::failed;
        s.message = message;
        ++s.syncs;
    });
}
}  // namespace

PsionPimSync::PsionPimSync(bool hasContacts, bool infrared, AgendaAlarms agendaAlarms)
    : hasContacts(hasContacts), infrared(infrared), agendaAlarms(agendaAlarms) {}

PsionPimSync::~PsionPimSync() {
    if (!owns || settled) return;
    std::string message = "The sync stopped before it ended.";
    Settle(false, message);
}

void PsionPimSync::UseOptions(const frondSync::SyncOptions& options) {
    chosen = std::make_shared<frondSync::SyncOptions>(options);
}

void PsionPimSync::Start(Remote& remote, std::function<void(JobResult)> done) {
    auto& manager = SyncManager::Get();
    if (owns || manager.Status().state == SyncStatus::State::syncing) return done({-1, "A sync is already running."});
    if (!hasContacts && (chosen ? *chosen : manager.Options()).machineKey.empty())
        return done({-1, "Choose a machine in Sync settings before syncing Agenda."});
    owns = true;
    manager.Update([this](SyncStatus& s) {
        const auto count = s.syncs;
        s = {};
        s.syncs = count;
        s.state = SyncStatus::State::syncing;
        s.transport = infrared ? "infrared" : "serial";
        s.stage = "connecting";
    });
    session = std::make_shared<Session>();
    session->remote = &remote;
    session->hasContacts = hasContacts;
    session->agendaAlarms = agendaAlarms;
    session->chosenOptions = chosen;
    session->review = review;
    session->previewOnly = previewOnly;
    auto kept = session;
    std::function<bool(const std::string&)> filter;
    if (!hasContacts) filter = IsAgendaProcess;
    WithProgramsClosed(remote, 'C', [kept](std::function<void(JobResult)> finished) {
        kept->finished = std::move(finished);
        kept->Start();
    }, std::move(done), std::move(filter));
}

bool PsionPimSync::Settle(bool ok, std::string& message) {
    if (!owns || settled) return true;
    if (session) session->remote = nullptr;
    if (ok) {
        std::string error;
        if (session && !session->Keep(error)) {
            message = "The sync profile couldn't be saved: " + error;
            return false;
        }
        settled = true;
        EndStatus(true, session && !session->message.empty() ? session->message : message);
        session.reset();
        return true;
    }
    settled = true;
    if (session) session->Drop(message);
    session.reset();
    EndStatus(false, message);
    return true;
}

}  // namespace frondPlp
