#include "PsionSync.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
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
            if (s == errNotFound || s == errPathNotFound) {
                self->message = "There are no contacts on the Psion yet. Open Contacts there once, then sync.";
                auto done = std::move(self->finished);
                return done({errNone, self->message});
            }
            if (s != errNone) return self->Fail("Contacts.cdb: " + ErrorText(s));
            self->original = std::move(*data);
            self->ReadAgendaSettings();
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
            if (s == errNotFound || s == errPathNotFound) {
                self->agendaNote = "There's no Agenda file on the Psion yet.";
            } else if (s != errNone) {
                return self->Fail("Agenda: " + ErrorText(s));
            } else {
                self->agendaOriginal = std::move(*data);
                self->hasAgenda = true;
            }
            self->Merge();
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
                    self->remote->Delete(staged, [](int32_t) {});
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
            // A copy of the Psion's file as it was, kept in the profile until the next sync.
            const fs::path keep = fs::u8path(library.ProfilePath(info)) / "psion" /
                                  frondSync::Sha256Hex(reinterpret_cast<const uint8_t*>(key.data()), key.size()).substr(0, 16);
            std::error_code ec;
            fs::create_directories(keep, ec);
            if (hasContacts)
                std::ofstream(keep / "Contacts.cdb", std::ios::binary)
                    .write(reinterpret_cast<const char*>(original.data()), std::streamsize(original.size()));
            if (hasAgenda)
                std::ofstream(keep / "Agenda", std::ios::binary)
                    .write(reinterpret_cast<const char*>(agendaOriginal.data()), std::streamsize(agendaOriginal.size()));
            if (review) token = PlanToken();
            if (!profile.BeginPimChange(error)) throw std::runtime_error(error);
            changeOpen = true;
            const std::string scope = key + "/" + assignment.generation;
            if (hasContacts) {
                sync = std::make_unique<frondSync::EpocContactSync>(profile, key, scope, true);
                if (!sync->Run(original, updated, counts, error)) throw std::runtime_error(error);
            }
            if (hasAgenda) MergeAgenda(scope, error);
        } catch (const std::exception& e) {
            return Fail(e.what());
        }
        if (review && !review({hasContacts, bool(agenda), counts, agendaCounts,
                               !updated.empty() || !agendaUpdated.empty(), token, agendaNote})) {
            auto done = std::move(finished);
            return done({errCancelled, "Nothing was written."});
        }
        if (!updated.empty() || !agendaUpdated.empty()) Stage("writing");
        auto self = shared_from_this();
        auto writeAgenda = [self] {
            if (self->agendaUpdated.empty()) return self->Finish();
            const std::string staged = self->agendaPath + ".frond";
            self->remote->Read(staged, [self, staged](int32_t s, Bytes) {
                if (s == errNone) return self->Fail("Agenda: " + Latin1ToUtf8(staged) + " already exists.");
                if (s != errNotFound) return self->Fail("Agenda: " + ErrorText(s));
                self->Swap(self->agendaPath, staged, self->agendaUpdated, "Agenda", [self] {
                    if (self->agenda->AlarmsChanged()) {
                        if (self->agendaAlarms == AgendaAlarms::refresh) return self->RefreshAgendaAlarms();
                        self->openForAlarms = true;
                    }
                    self->Finish();
                });
            });
        };
        if (updated.empty()) return writeAgenda();
        Swap(contactsPath, stagedPath, updated, "Contacts.cdb", writeAgenda);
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
