#include "PsionSync.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>

#include "EpocAgenda.h"
#include "EpocPim.h"
#include "EpocStore.h"
#include "PsionSyncJournal.h"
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
const std::string noAgenda = "There's no Agenda file on the Psion yet.";
const std::string agendaProgram = "Z:\\System\\Apps\\Agenda\\Agenda.app";
// The apps let go of their files a moment after they close: in-use answers are tried again, each try a
// round trip on the link.
constexpr int inUseTries = 80;
const char* const journalKey = "psion-sync-journal";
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
    frondSync::SyncJudge* judge{nullptr};
    std::optional<std::string> expected;
    bool changedMeanwhile{false};
    bool previewOnly{false}, checkpointed{false};
    using Journal = PsionSyncJournal;
    using Step = Journal::Step;
    // A file a stopped sync left under its staging name.
    struct Left {
        bool found{false};
        bool adopt{false};  // the real one is gone and this is the whole file, to be given its name back
        Bytes data;
    } contactsLeft, agendaLeft;
    bool contactsMissing{false}, agendaMissing{false};
    fs::path keep;  // the profile's copies of this Psion's files, and the journal
    std::string keptNote;
    // What the last sync wrote down when it didn't end, and this one's own.
    std::optional<Journal> before;
    Journal journal;
    bool journalSaved{false};
    // Whether the file found is surely the one the last sync knew, so nothing in its copy is only there.
    bool contactsSure{true}, agendaSure{true};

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
                self->contactsMissing = missing;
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
                    self->agendaNote = noAgenda;
                }
                self->agendaMissing = missing;
                self->Merge();
            });
        });
    }

    // Writes a file under another name, then swaps it in for the old one.
    void Swap(const std::string& path, const std::string& staged, const Bytes& data, const std::string& name,
              Journal::File& noted, std::function<void()> then) {
        auto self = shared_from_this();
        remote->Write(staged, data, [self, path, staged, name, &noted, then](int32_t s) {
            if (s != errNone) return self->Fail(name + ": " + ErrorText(s));
            if (!self->Mark(noted, Step::deleting)) {
                self->remote->Delete(staged, [](int32_t) {});
                return self->Fail("Couldn't write in " + self->keep.u8string() + ".");
            }
            self->Retry(inUseTries, [self, path](std::function<void(int32_t)> next) { self->remote->Delete(path, next); },
                        [self, path, staged, name, &noted, then](int32_t d) {
                if (d != errNone && d != errNotFound) {
                    // With its answer lost the old file may be gone, and the staged one the only copy.
                    if (d != errDisconnected) {
                        self->Mark(noted, Step::none);
                        self->remote->Delete(staged, [](int32_t) {});
                    }
                    return self->Fail(name + ": " + ErrorText(d));
                }
                self->Mark(noted, Step::renaming);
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
        auto skipped = [&](PimKind kind) {
            const PimAction action = profile.GetPimAction(key, kind);
            return (judge ? judge->Action(kind, action) : action) == PimAction::skip;
        };
        if (skipped(PimKind::calendar) && skipped(PimKind::tasks)) return;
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
        agenda = std::make_unique<frondSync::EpocAgendaSync>(profile, key, scope, judge);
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

    // Everything the merge goes by: both sides, their links, the rules, and which device and profile.
    std::string PlanToken(const std::vector<std::string>& scopes) {
        using frondSync::PimKind;
        auto hash = [](const Bytes& b) { return frondSync::Sha256Hex(b.data(), b.size()); };
        std::string all = hash(original) + (hasAgenda ? hash(agendaOriginal) : "") + "\n" + key + "\n" + std::to_string(info.id);
        if (judge) all += "\n" + judge->Text();
        std::string error;
        for (const auto& scope : scopes) {
            all += "\nlinks";
            for (const auto& l : profile.PimLinks(scope, error))
                all += ";" + std::to_string(l.guestId) + "." + std::to_string(l.recordId) + "." + std::to_string(l.revision) +
                       "." + l.guestHash;
        }
        if (!error.empty()) throw std::runtime_error(error);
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
            std::string error, contactsScope;
            int64_t next = 0;
            Found contactsFound, agendaFound;
            if (hasContacts) {
                Stage("contacts");
                frondSync::EpocContacts book;
                if (!book.Load(original, error)) throw std::runtime_error("Contacts.cdb: " + error);
                Identify(book.Identity());
                contactsScope = "/contacts/" + book.Identity();
                contactsFound.next = book.NextId();
                for (const auto& c : book.Contacts()) contactsFound.hashes[uint32_t(c.id)] = c.hash;
            } else {
                Identify({});
            }
            keep = fs::u8path(library.ProfilePath(info)) / "psion" /
                   frondSync::Sha256Hex(reinterpret_cast<const uint8_t*>(key.data()), key.size()).substr(0, 16);
            ReadJournal();
            Journal::Links contactsLinks, agendaLinks;
            if (hasContacts) {
                contactsLinks = Resolve(before ? &before->contacts : nullptr, contactsPath, original, contactsLeft,
                                        contactsFound, journal.contacts, contactsSure);
                if (contactsLeft.found && contactsMissing && !contactsLeft.adopt)
                    throw std::runtime_error("Contacts.cdb is gone from the Psion, but a sync that stopped left Contacts.frond "
                                             "in C:\\System\\Data. Sync with the profile used then, or rename it to Contacts.cdb.");
            } else if (before) {
                journal.contacts = before->contacts;
            }
            if (hasAgenda) {
                frondSync::EpocAgenda book;
                std::string why;
                next = 0;
                if (book.Load(agendaOriginal, why)) {
                    agendaFound.next = book.LastUid();
                    for (const auto& i : book.Items()) agendaFound.hashes[i.uid] = i.hash;
                }
                agendaLinks = Resolve(before ? &before->agenda : nullptr, FoldPath(agendaPath), agendaOriginal, agendaLeft,
                                      agendaFound, journal.agenda, agendaSure);
                if (agendaMissing && !agendaLeft.adopt) {
                    hasAgenda = false;
                    agendaOriginal.clear();
                    agendaNote = "The Agenda file is gone from the Psion, but a sync that stopped left it as " + agendaPath +
                                 ".frond. Sync with the profile used then, or rename it.";
                }
            }
            if (!hasAgenda && before) journal.agenda = before->agenda;
            const std::string scope = key + "/" + assignment.generation;
            using frondSync::PimKind;
            const std::vector<std::string> contactScopes{scope + contactsScope};
            const std::vector<std::string> agendaScopes{scope + "/agenda/" + PimKindName(PimKind::calendar),
                                                        scope + "/agenda/" + PimKindName(PimKind::tasks)};
            if (review) {
                auto scopes = agendaScopes;
                if (hasContacts) scopes.push_back(contactScopes[0]);
                token = PlanToken(scopes);
                if (judge && expected && *expected != token) judge->planOnly = true;
            }
            if (!profile.BeginPimChange(error)) throw std::runtime_error(error);
            changeOpen = true;
            std::map<int64_t, int64_t> revisions;
            for (const PimKind kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks}) {
                std::vector<frondSync::PimRecord> records;
                if (!profile.ReadPimRecords(kind, true, records, error)) throw std::runtime_error(error);
                for (const auto& r : records) revisions[r.id] = r.revision;
            }
            if (hasContacts) {
                Apply(contactsLinks, contactScopes);
                sync = std::make_unique<frondSync::EpocContactSync>(profile, key, scope, true, judge);
                if (!sync->Run(original, updated, counts, error)) throw std::runtime_error(error);
                frondSync::EpocContacts book;
                if (!updated.empty() && book.Load(updated, error)) next = book.NextId();
                Note(journal.contacts, updated, next, contactScopes, revisions);
            }
            if (hasAgenda) {
                Apply(agendaLinks, agendaScopes);
                MergeAgenda(scope, error);
                frondSync::EpocAgenda book;
                if (!agendaUpdated.empty() && book.Load(agendaUpdated, error)) next = book.LastUid();
                Note(journal.agenda, agendaUpdated, next, agendaScopes, revisions);
            }
            // Committed with the rest, so a journal that couldn't be removed isn't taken up again.
            if (!profile.SetDeviceValue(key, journalKey, journal.id, &error)) throw std::runtime_error(error);
        } catch (const std::exception& e) {
            if (judge && judge->Stopped()) return EndUnwritten();
            return Fail(e.what());
        }
        // A staged file nothing will be written over goes, or it could be taken for the real one later.
        const bool cleanContacts = contactsLeft.found && !contactsLeft.adopt && updated.empty();
        const bool cleanAgenda = hasAgenda && agendaLeft.found && !agendaLeft.adopt && agendaUpdated.empty();
        const bool writes = !updated.empty() || !agendaUpdated.empty() || contactsLeft.adopt || agendaLeft.adopt ||
                            cleanContacts || cleanAgenda;
        if (review && !review({hasContacts, bool(agenda), counts, agendaCounts, writes, token, agendaNote})) return EndUnwritten();
        auto self = shared_from_this();
        auto go = [self, writes, cleanContacts, cleanAgenda] { self->WriteBack(writes, cleanContacts, cleanAgenda); };
        // The Psion was in the user's hands while they thought about it.
        if (!writes || !judge || !judge->Asked()) return go();
        StillSame(hasContacts, contactsMissing ? stagedPath : contactsPath, original, "Contacts.cdb", [self, go] {
            self->StillSame(self->hasAgenda, self->agendaMissing ? self->agendaPath + ".frond" : self->agendaPath,
                            self->agendaOriginal, "Agenda", go);
        });
    }

    void EndUnwritten() {
        auto done = std::move(finished);
        done({errCancelled, "Nothing was written."});
    }

    void StillSame(bool there, const std::string& path, const Bytes& was, const std::string& name, std::function<void()> then) {
        if (!there) return then();
        auto self = shared_from_this();
        remote->Read(path, [self, &was, name, then](int32_t s, Bytes now) {
            if (s != errNone) return self->Fail(name + ": " + ErrorText(s));
            if (now != was) {
                self->changedMeanwhile = true;
                return self->Fail(name + " changed on the Psion during the sync. Nothing was written. Sync again.");
            }
            then();
        });
    }

    void WriteBack(bool writes, bool cleanContacts, bool cleanAgenda) {
        if (!KeepCopies(writes) && writes) return Fail("Couldn't keep a copy of the Psion's files in " + keep.u8string() + ".");
        if (writes) Stage("writing");
        auto self = shared_from_this();
        auto writeAgenda = [self, cleanAgenda] {
            const std::string staged = self->agendaPath + ".frond";
            self->Adopt(self->agendaLeft, staged, self->agendaPath, "Agenda", [self, staged, cleanAgenda] {
                // The sync that was stopped may not have got to the alarms.
                self->openForAlarms = self->hasAgenda && self->journal.agenda.behind;
                if (cleanAgenda) return self->Clean(staged, "Agenda", [self] { self->Finish(); });
                if (self->agendaUpdated.empty()) return self->Finish();
                self->Swap(self->agendaPath, staged, self->agendaUpdated, "Agenda", self->journal.agenda, [self] {
                    if (self->agenda->AlarmsChanged()) {
                        self->openForAlarms = self->agendaAlarms != AgendaAlarms::refresh;
                        if (!self->openForAlarms) return self->RefreshAgendaAlarms();
                    }
                    self->Finish();
                });
            });
        };
        Adopt(contactsLeft, stagedPath, contactsPath, "Contacts.cdb", [self, writeAgenda, cleanContacts] {
            if (cleanContacts) return self->Clean(stagedPath, "Contacts.frond", writeAgenda);
            if (self->updated.empty()) return writeAgenda();
            self->Swap(contactsPath, stagedPath, self->updated, "Contacts.cdb", self->journal.contacts, writeAgenda);
        });
    }

    // ---- What a sync that stopped left

    struct Found {
        int64_t next{0};
        std::map<uint32_t, std::string> hashes;  // of each entry
    };
    static std::string HashOf(const Bytes& b) { return frondSync::Sha256Hex(b.data(), b.size()); }

    void ReadJournal() {
        std::error_code ec;
        const fs::path file = keep / "unfinished";
        if (fs::exists(file, ec)) {
            before.emplace();
            if (!before->Load(file)) {
                before.emplace();
                before->contacts.step = before->agenda.step = Step::unsure;
            } else if (before->id == profile.DeviceValue(key, journalKey)) {
                before.reset();
            }
        }
        std::random_device random;
        for (int i = 0; i < 4; i++) journal.id += std::to_string(random()) + (i < 3 ? "-" : "");
    }

    // Tells which file this is, the one the last sync found or the one it wrote, and answers the links that go
    // with it. Also settles whether a staged file is really this Psion's own.
    Journal::Links Resolve(const Journal::File* old, const std::string& path, const Bytes& data, Left& left,
                           const Found& found, Journal::File& now, bool& sure) {
        const std::string hash = HashOf(data);
        now = {};
        now.path = path;
        now.was = hash;
        if (!old) {
            left.adopt = false;
            return {};
        }
        now.behind = old->Changed();
        now.aside = old->aside;
        // Another document, or a journal that can't be read, says nothing about this file.
        const bool same = old->path == path;
        const bool wrote = same && !old->made.empty() && old->step != Step::none;
        if (left.adopt) {
            left.adopt = same && (hash == old->was || (wrote && hash == old->made));
            if (!left.adopt) return {};
        }
        enum { asFound, asWritten, either } which = asFound;
        if (wrote && hash == old->made) which = asWritten;
        else if (hash == old->was || old->step == Step::none) which = asFound;
        // The rename took the staged file with it, so what's here is what was written, changed on the Psion since.
        else if (wrote && old->step == Step::renaming && !left.found && found.next >= old->madeNext) which = asWritten;
        else if (old->step == Step::unsure || !left.found) which = either, sure = false;
        else sure = false;  // the old file changed since, or a new one the user made
        if (!same) {
            sure = !old->Changed();
            return {};
        }
        now.base = which == asWritten ? old->next : old->base;
        // Entries just as they were written are linked right whichever file this is.
        if (which == either)
            for (const auto& link : old->next) {
                const auto entry = found.hashes.find(link.second.guestId);
                if (entry != found.hashes.end() && frondSync::EpocContacts::SameHash(entry->second, link.second.guestHash)) now.base.push_back(link);
            }
        return now.base;
    }

    // Gives the profile back the links of a sync it forgot, before the merge.
    void Apply(const Journal::Links& links, const std::vector<std::string>& scopes) {
        std::string error;
        for (const auto& scope : scopes) {
            std::multimap<int64_t, uint32_t> linked;
            for (const auto& l : profile.PimLinks(scope, error)) linked.emplace(l.recordId, l.guestId);
            if (!error.empty()) throw std::runtime_error(error);
            for (const auto& [in, link] : links) {
                if (in != scope || !profile.FindPimRecord(link.recordId)) continue;
                const auto [from, to] = linked.equal_range(link.recordId);
                for (auto it = from; it != to; ++it)
                    if (it->second != link.guestId && !profile.RemovePimLink(scope, it->second, error))
                        throw std::runtime_error(error);
                if (!profile.SavePimLink(scope, link, error)) throw std::runtime_error(error);
            }
        }
    }

    // What the file as written stands for. Records the merge itself changed are left out, as the profile
    // forgets those with the sync and takes them from the Psion again.
    void Note(Journal::File& file, const Bytes& made, int64_t next, const std::vector<std::string>& scopes,
              const std::map<int64_t, int64_t>& revisions) {
        if (made.empty()) return;
        file.made = HashOf(made);
        file.madeNext = next;
        std::string error;
        for (const auto& scope : scopes)
            for (const auto& link : profile.PimLinks(scope, error)) {
                const auto was = revisions.find(link.recordId);
                if (was != revisions.end() && was->second == link.revision) file.next.push_back({scope, link});
            }
        if (!error.empty()) throw std::runtime_error(error);
    }

    // On disk before the step itself. With a checkpoint nothing of a sync that stops stays on the Psion.
    bool Mark(Journal::File& file, Step step) {
        if (checkpointed || !journalSaved) return true;
        file.step = step;
        return SaveJournal();
    }
    bool SaveJournal() {
        const std::string text = journal.Text();
        return Save(keep / "unfinished", Bytes(text.begin(), text.end()));
    }
    void PuttingBack(const std::string& path, bool done) {
        for (auto* file : {&journal.contacts, &journal.agenda})
            if (FoldPath(file->path) == FoldPath(path)) Mark(*file, done ? Step::none : Step::unsure);
    }

    void Clean(const std::string& staged, const std::string& name, std::function<void()> then) {
        auto self = shared_from_this();
        remote->Delete(staged, [self, name, then](int32_t s) {
            // One that won't go does no harm: the journal says it isn't the real one.
            if (s == errDisconnected) return self->Fail(name + ": " + ErrorText(s));
            then();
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

    // Copies of the Psion's files as they are, kept until the next sync. After one that stopped while changing a
    // file, the copy from before it is put aside for good. The ones after that only when they may hold something
    // the file doesn't.
    bool KeepCopies(bool writes) {
        std::error_code ec;
        fs::create_directories(keep, ec);
        bool ok = true;
        auto copy = [&](const std::string& name, bool there, const Bytes& data, const Journal::File* old, Journal::File& now,
                        bool sure, const Left& left) {
            const fs::path file = keep / name;
            const bool changed = old && old->Changed();
            if (changed && !(now.aside && sure) && fs::exists(file, ec)) {
                const Bytes last = Contents(file);
                if (!there || last != data) {
                    if (!PutAside(name, last)) {
                        ok = false;
                        return;
                    }
                    now.aside = true;
                }
            }
            if (!there) return;
            ok = Save(file, data) && ok;
            // A staged file of ours holds nothing the real one and the profile don't, unless the real one is new.
            if (left.found && !left.adopt && !(old && old->path == now.path && sure)) ok = PutAside(name, left.data) && ok;
        };
        copy("Contacts.cdb", hasContacts, original, before ? &before->contacts : nullptr, journal.contacts, contactsSure,
             contactsLeft);
        copy("Agenda", hasAgenda, agendaOriginal, before ? &before->agenda : nullptr, journal.agenda, agendaSure, agendaLeft);
        if (ok && (writes || before)) ok = journalSaved = SaveJournal();
        return ok;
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
    session->judge = judge;
    session->expected = expected;
    session->previewOnly = previewOnly;
    session->checkpointed = checkpointed;
    auto kept = session;
    std::function<bool(const std::string&)> filter;
    if (!hasContacts) filter = IsAgendaProcess;
    WithProgramsClosed(remote, 'C', [kept](std::function<void(JobResult)> finished) {
        kept->finished = std::move(finished);
        kept->Start();
    }, std::move(done), std::move(filter));
}

void PsionPimSync::PuttingBack(const std::string& path, bool done) {
    if (session) session->PuttingBack(path, done);
}

bool PsionPimSync::ChangedMeanwhile() const { return session && session->changedMeanwhile; }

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
