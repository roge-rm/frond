#include "NewtonSync.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <ctime>
#include <set>
#include <stdexcept>

#include "PimRecovery.h"
#include "PimSync.h"
#include "Sha256.h"
#include "SyncManager.h"
#include "newton/PimRecords.h"

namespace frondSync {
namespace {
using frondNewton::AppendWord;
using frondNewton::DockMessage;
using frondNewton::DockProtocol;
using frondNewton::Nsof;
using frondNewton::ReadWord;
using frondNewton::Tag;
using frondNewton::Utf16;
using frondNewton::Word;
using Kind = Nsof::Kind;
using Id = Nsof::Id;
using frondNewton::Soup;
using frondNewton::rawKey;
using frondNewton::soupFor;
using frondNewton::boolean;
using frondNewton::container;
using frondNewton::integer;
using frondNewton::remove;
using frondNewton::set;
using frondNewton::symbol;

int number(std::string_view value) {
    int result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    return parsed.ec == std::errc() && parsed.ptr == value.data() + value.size() ? result : 0;
}

void require(bool ok, const std::string& error) {
    if (!ok) throw std::runtime_error(error.empty() ? "Could not sync the Newton." : error);
}

std::string commandName(uint32_t tag) {
    const auto bytes = Word(tag);
    return std::string(bytes.begin(), bytes.end());
}

void send(DockProtocol& dock, uint32_t tag, const Bytes& data = {}) {
    if (!dock.Send(tag, data) || !dock.Result())
        throw std::runtime_error(commandName(tag) + ": " + dock.Error());
}

Bytes request(DockProtocol& dock, uint32_t tag, uint32_t reply, const Bytes& data = {}) {
    DockMessage message;
    if (!dock.Send(tag, data) || !dock.Expect(reply, message))
        throw std::runtime_error(commandName(tag) + ": " + dock.Error());
    return std::move(message.body);
}

std::set<uint32_t> readIds(DockProtocol& dock, uint32_t command, uint32_t reply) {
    const auto ids = request(dock, command, reply);
    require(ids.size() >= 4 && !(ids.size() % 4) && ReadWord(ids.data()) == ids.size() / 4 - 1 &&
                ids.size() <= 4 * (1u + 65536), "Invalid Newton record list.");
    std::set<uint32_t> result;
    for (size_t i = 4; i < ids.size(); i += 4)
        require(result.insert(ReadWord(ids.data() + i)).second, "Duplicate Newton record ID.");
    return result;
}

std::string hash(const Bytes& data) {
    return Sha256Hex(data.data(), data.size());
}

uint32_t nowOnNewton(DockProtocol& dock, uint32_t watermark) {
    const auto time = request(dock, Tag("stme"), Tag("time"), Word(watermark));
    require(time.size() == 4, "Invalid Newton sync time.");
    return ReadWord(time.data());
}

class GroupedTasks {
   public:
    explicit GroupedTasks(DockProtocol& dock) : dock(dock) {}

    std::set<uint32_t> Read(const std::set<uint32_t>& ids) {
        std::set<uint32_t> result;
        for (const auto id : ids) {
            Day day;
            day.id = id;
            const auto raw = request(dock, Tag("rete"), Tag("entr"), Word(id));
            size_t offset = 0;
            require(day.graph.Read(raw, offset, day.root) && offset == raw.size(), "Invalid Newton task day.");
            day.date = day.graph.Integer(day.graph.Slot(day.root, "date")).value_or(0);
            const auto array = day.graph.Slot(day.root, "topics");
            const auto* topics = day.graph.Get(array);
            require(topics && (topics->kind == Kind::array || topics->kind == Kind::plainArray),
                    "Invalid Newton task topics.");
            day.topics = array;
            const auto children = topics->values;
            bool changed = false;
            for (const auto child : children) {
                if (day.graph.Get(child)->kind != Kind::frame) continue;
                auto unique = day.graph.Integer(day.graph.Slot(child, "unique")).value_or(0);
                if (unique <= 0 || known.count({id, unique})) {
                    unique = next(day);
                    set(day.graph, child, "unique", integer(day.graph, unique));
                    changed = true;
                }
                used.insert(unique);
                result.insert(Track(id, unique));
            }
            if (changed) Save(day);
            days.emplace(id, std::move(day));
        }
        return result;
    }

    Bytes Topic(uint32_t id) {
        auto& day = days.at(locations.at(id).first);
        const auto topic = Find(day, locations.at(id).second);
        auto graph = day.graph;
        set(graph, topic, "date", integer(graph, day.date));
        Bytes bytes;
        require(graph.Write(topic, bytes, 2), "Could not read a Newton task.");
        return bytes;
    }

    uint32_t Put(const Bytes& payload, std::optional<uint32_t> id) {
        Nsof input;
        Id root;
        size_t offset = 0;
        require(input.Read(payload, offset, root) && offset == payload.size(), "Invalid Newton task.");
        const auto date = input.Integer(input.Slot(root, "date")).value_or(0);
        if (id) {
            auto& previous = days.at(locations.at(*id).first);
            if (previous.date == date) {
                const auto old = Find(previous, locations.at(*id).second);
                const auto fresh = CopyTopic(previous, input, root, locations.at(*id).second);
                auto* array = previous.graph.Get(previous.topics);
                const auto position = std::find(array->values.begin(), array->values.end(), old);
                *position = fresh;
                Save(previous);
                return *id;
            }
        }

        auto existing = std::find_if(days.begin(), days.end(), [&](const auto& entry) { return entry.second.date == date; });
        Day created;
        Day& day = existing == days.end() ? created : existing->second;
        if (existing == days.end()) {
            day.date = date;
            day.root = container(day.graph, Kind::frame);
            day.topics = container(day.graph, Kind::plainArray);
            set(day.graph, day.root, "class", symbol(day.graph, "todo"));
            set(day.graph, day.root, "date", integer(day.graph, date));
            set(day.graph, day.root, "topics", day.topics);
        }
        const int unique = next(day);
        const auto topic = CopyTopic(day, input, root, unique);
        day.graph.Get(day.topics)->values.push_back(topic);
        uint32_t group = day.id;
        if (existing == days.end()) {
            Bytes encoded;
            require(day.graph.Write(day.root, encoded, 2), "Could not create a Newton task day.");
            const auto added = request(dock, Tag("adde"), Tag("adid"), encoded);
            require(added.size() == 4, "The Newton did not return the new task day ID.");
            day.id = ReadWord(added.data());
            group = day.id;
            // cent requires the ID in the frame on subsequent writes.
            set(day.graph, day.root, "_uniqueID", integer(day.graph, int(day.id)));
            days.emplace(day.id, std::move(created));
        } else {
            Save(day);
        }
        if (id) Erase(*id);
        return Track(group, unique);
    }

    void Erase(uint32_t id) {
        const auto [group, unique] = locations.at(id);
        auto& day = days.at(group);
        const auto node = Find(day, unique);
        auto& children = day.graph.Get(day.topics)->values;
        children.erase(std::find(children.begin(), children.end(), node));
        Save(day);
    }

   private:
    struct Day {
        Nsof graph;
        Id root{}, topics{};
        uint32_t id{};
        int date{};
    };

    int next(const Day& day) {
        const auto& children = day.graph.Get(day.topics)->values;
        while (used.count(counter) || std::any_of(children.begin(), children.end(), [&](Id child) {
            return day.graph.Integer(day.graph.Slot(child, "unique")) == counter;
        })) ++counter;
        require(counter < (1 << 29), "The Newton task IDs are exhausted.");
        used.insert(counter);
        return counter++;
    }

    uint32_t Track(uint32_t group, int unique) {
        const auto key = std::make_pair(group, unique);
        known.insert(key);
        auto bytes = Word(group);
        AppendWord(bytes, uint32_t(unique));
        const auto digest = hash(bytes);
        uint32_t id = 0;
        std::from_chars(digest.data(), digest.data() + 8, id, 16);
        require(locations.emplace(id, key).second, "Overlapping Newton task IDs.");
        return id;
    }

    static Id Find(const Day& day, int unique) {
        for (const auto child : day.graph.Get(day.topics)->values)
            if (day.graph.Integer(day.graph.Slot(child, "unique")) == unique) return child;
        throw std::runtime_error("The Newton task disappeared.");
    }

    static Id CopyNode(Nsof& output, const Nsof& input, Id id, std::map<Id, Id>& seen) {
        if (const auto found = seen.find(id); found != seen.end()) return found->second;
        const auto result = output.Add({});
        seen.emplace(id, result);
        auto node = *input.Get(id);
        if (node.type != Nsof::missing) node.type = CopyNode(output, input, node.type, seen);
        for (auto& key : node.keys) key = CopyNode(output, input, key, seen);
        for (auto& value : node.values) value = CopyNode(output, input, value, seen);
        *output.Get(result) = std::move(node);
        return result;
    }

    static Id CopyTopic(Day& day, const Nsof& input, Id root, int unique) {
        std::map<Id, Id> seen;
        const auto copied = CopyNode(day.graph, input, root, seen);
        remove(day.graph, copied, "date");
        set(day.graph, copied, "unique", integer(day.graph, unique));
        set(day.graph, day.root, "needsSort", boolean(day.graph, true));
        return copied;
    }

    void Save(Day& day) {
        Bytes encoded;
        require(day.graph.Write(day.root, encoded, 2), "Could not update the Newton task day.");
        send(dock, Tag("cent"), encoded);
    }

    DockProtocol& dock;
    std::map<uint32_t, Day> days;
    std::map<uint32_t, std::pair<uint32_t, int>> locations;
    std::set<std::pair<uint32_t, int>> known;
    std::set<int> used;
    int counter{1};
};

class MergeSoup {
   public:
    MergeSoup(DockProtocol& dock, SyncProfile& profile, std::string key, std::string scope,
              const Soup& soup, PimSyncCounts& counts, bool slow)
        : dock(dock), profile(profile), key(std::move(key)), scope(std::move(scope)),
          soup(soup), counts(counts), slow(slow) {}

    void Run(const Bytes& name, const std::set<std::string>& taskSoups) {
        action = profile.GetPimAction(key, soup.kind);
        if (action == PimAction::skip) return;
        send(dock, Tag("ssou"), name);

        const auto links = profile.PimLinks(scope, error);
        require(error.empty(), error);
        for (const auto& link : links) byId.emplace(link.guestId, link);
        auto ids = readIds(dock, Tag("gids"), Tag("sids"));
        if (soup.kind == PimKind::tasks && dock.Dante()) {
            tasks.emplace(dock);
            ids = tasks->Read(ids);
        }
        const auto previous = number(profile.DeviceValue(scope, "newton-watermark"));
        const auto now = nowOnNewton(dock, 0);
        guestTime = now;
        const bool fast = !tasks && !slow && action == PimAction::synchronize && previous > 0 &&
                          uint32_t(previous) <= now;
        std::set<uint32_t> changed;
        if (fast) {
            nowOnNewton(dock, uint32_t(previous - 1));  // Entries modified in the same minute can follow a sync.
            changed = readIds(dock, Tag("gcid"), Tag("cids"));
        }
        auto belongs = [&](const PimRecord& record) {
            if (!selectedFor(soup, record)) return false;
            if (soup.kind == PimKind::tasks && taskSoups.size() > 1) {
                // Keep tasks in their original soup when the Newton has it.
                const auto destination = record.extras.find(frondNewton::soupKey);
                auto target = taskSoups.end();
                if (destination != record.extras.end())
                    target = taskSoups.find(std::string(destination->second.begin(), destination->second.end()));
                if (target == taskSoups.end()) target = taskSoups.find("To Do List");
                if (target == taskSoups.end()) target = taskSoups.begin();
                if (soup.name != *target) return false;
            }
            return true;
        };
        PimRecovery recovery;
        std::vector<PimRecord> records;
        std::map<uint32_t, PimRecord> unlinked;
        if (action == PimAction::synchronize &&
            std::any_of(ids.begin(), ids.end(), [&](uint32_t id) { return !byId.count(id); })) {
            std::set<int64_t> linked;
            for (const auto& link : links) linked.insert(link.recordId);
            require(profile.ReadPimRecords(soup.kind, false, records, error), error);
            for (const auto& record : records)
                if (!linked.count(record.id) && belongs(record)) recovery.Add(record);
            const auto fields = frondNewton::conduitFields(soup.kind);
            for (const auto id : ids) {
                if (byId.count(id)) continue;
                PimRecord guest;
                if (!decode(soup, read(id), guest)) continue;
                recovery.Consider(id, guest, [&](const PimRecord& local) {
                    if (local.category != guest.category) return false;
                    for (const auto& name : fields) {
                        const auto a = local.fields.find(name);
                        const auto b = guest.fields.find(name);
                        if (a == local.fields.end() && b == guest.fields.end()) continue;
                        if (a == local.fields.end() || b == guest.fields.end() || a->second != b->second) return false;
                    }
                    return true;
                });
                unlinked.emplace(id, std::move(guest));
            }
        }
        for (const auto id : ids) {
            const auto existing = byId.find(id);
            const bool linked = existing != byId.end();
            PimRecord local;
            if (linked) {
                const auto found = profile.FindPimRecord(existing->second.recordId);
                require(found.has_value(), "The sync profile is missing a linked Newton record.");
                local = *found;
                matched.insert(local.id);
                if (fast && !changed.count(id) && !local.deleted && !local.archived &&
                    local.revision == existing->second.revision) continue;
            }
            if (!linked && action == PimAction::synchronize) {
                const auto item = unlinked.find(id);
                if (item == unlinked.end()) continue;
                auto& guest = item->second;
                const auto [decision, record] = recovery.Find(id, guest);
                if (!record || decision == SyncDecision::both) {
                    const auto added = download(id, std::move(guest), {});
                    require(recovery.Remember(profile, added, error), error);
                    if (record) ++counts.conflicts;
                } else {
                    matched.insert(record->id);
                    if (decision != SyncDecision::defer) require(recovery.Remember(profile, record->id, error), error);
                    if (decision == SyncDecision::handheld) download(id, std::move(guest), *record);
                    if (decision == SyncDecision::computer) upload(*record, id, &guest.extras.at(rawKey));
                    if (decision == SyncDecision::apply) link(id, *record, guest.extras.at(rawKey));
                }
                continue;
            }
            const auto raw = read(id);
            PimRecord guest;
            if (!decode(soup, raw, guest)) continue;
            if (!linked) {
                if (action == PimAction::desktopOverwrites) erase(id);
                else download(id, std::move(guest), {});
                continue;
            }
            const bool desktopChanged = local.revision != existing->second.revision;
            const bool guestChanged = hash(raw) != existing->second.guestHash;
            if (action == PimAction::desktopOverwrites) {
                if (local.deleted || local.archived) erase(id);
                else if (desktopChanged || guestChanged) upload(local, id, &raw);
            } else if (action == PimAction::handheldOverwrites) {
                if (desktopChanged || guestChanged || local.deleted) download(id, std::move(guest), local);
            } else if (guestChanged && desktopChanged && !local.deleted && !local.archived) {
                PimRecord projected;
                const auto uploaded = encode(soup, local, &raw, int(guestTime));
                if (decode(soup, uploaded, projected) && projected.fields == guest.fields &&
                    projected.category == guest.category) {
                    link(id, local, raw);
                } else {
                    download(id, std::move(guest), {});
                    upload(local, std::nullopt, &raw);
                    ++counts.conflicts;
                }
            } else if (guestChanged) {
                download(id, std::move(guest), local);
            } else if (local.deleted || local.archived) {
                erase(id);
            } else if (desktopChanged) {
                upload(local, id, &raw);
            }
        }
        for (const auto& link : links) {
            if (ids.count(link.guestId)) continue;
            const auto local = profile.FindPimRecord(link.recordId);
            require(local.has_value(), "The sync profile is missing a linked Newton record.");
            require(profile.RemovePimLink(scope, link.guestId, error), error);
            if (local->deleted || local->archived) continue;
            matched.insert(local->id);
            if (action == PimAction::desktopOverwrites ||
                (action == PimAction::synchronize && local->revision != link.revision)) upload(*local, std::nullopt);
            else {
                require(profile.DeletePimRecord(local->id, local->revision, error), error);
                ++counts.deleted;
            }
        }
        std::vector<PimRecord> outgoing;
        require(profile.ReadPimRecords(soup.kind, false, outgoing, error), error);
        for (const auto& record : outgoing) {
            if (record.archived || matched.count(record.id) || recovery.Held(record.id) || !belongs(record)) continue;
            if (action == PimAction::handheldOverwrites) {
                require(profile.DeletePimRecord(record.id, record.revision, error), error);
                ++counts.deleted;
            } else {
                upload(record, std::nullopt);
            }
        }
        // Keep zero for soups without per-entry modification data.
        const auto stamp = now && canIncrement ? std::to_string(now) : std::string();
        require(profile.SetDeviceValue(scope, "newton-watermark", stamp, &error), error);
    }

   private:
    Bytes read(uint32_t id) {
        if (tasks) return tasks->Topic(id);
        auto raw = request(dock, Tag("rete"), Tag("entr"), Word(id));
        Nsof graph;
        Id root;
        size_t offset = 0;
        require(graph.Read(raw, offset, root) && offset == raw.size(), "Invalid Newton record.");
        if (!graph.Integer(graph.Slot(root, "_modTime"))) canIncrement = false;
        return raw;
    }

    void erase(uint32_t id) {
        if (tasks) tasks->Erase(id);
        else {
            auto payload = Word(1);
            AppendWord(payload, id);
            send(dock, Tag("dele"), payload);
        }
        require(profile.RemovePimLink(scope, id, error), error);
        ++counts.deleted;
    }

    void link(uint32_t id, const PimRecord& local, const Bytes& raw) {
        require(profile.SavePimLink(scope, {id, local.id, local.revision, hash(raw)}, error), error);
        matched.insert(local.id);
    }

    int64_t download(uint32_t id, PimRecord guest, PimRecord local) {
        if (local.id) {
            // Keep metadata and fields supplied by another conduit.
            const auto before = local;
            local.category = guest.category;
            local.deleted = false;
            for (const auto& key : frondNewton::conduitFields(soup.kind)) local.fields.erase(key);
            local.fields.insert(guest.fields.begin(), guest.fields.end());
            KeepEditedPim(before, local);
            for (auto& [name, raw] : guest.extras) local.extras[name] = std::move(raw);
        } else {
            local = std::move(guest);
        }
        require(profile.SavePimRecord(local, error), error);
        link(id, local, local.extras.at(rawKey));
        ++counts.downloaded;
        return local.id;
    }

    void upload(const PimRecord& local, std::optional<uint32_t> current, const Bytes* raw = nullptr) {
        auto payload = encode(soup, local, raw, int(guestTime));
        if (tasks) {
            const auto before = current;
            current = tasks->Put(payload, current);
            if (before && *before != *current) require(profile.RemovePimLink(scope, *before, error), error);
        } else if (!current) {
            Nsof graph;
            Id root;
            size_t offset = 0;
            require(graph.Read(payload, offset, root), "Invalid Newton upload.");
            remove(graph, root, "_uniqueID");
            remove(graph, root, "_modTime");
            require(graph.Write(root, payload, graph.Version()), "Invalid Newton upload.");
            const auto added = request(dock, Tag("adde"), Tag("adid"), payload);
            require(added.size() == 4, "The Newton did not return the new record ID.");
            current = ReadWord(added.data());
        } else {
            if (soup.legacy) {
                // ROM 1.3 treats the change timestamp as an integer even in stock records that omit it.
                Nsof graph;
                Id root;
                size_t offset = 0;
                require(guestTime < (1u << 29) && graph.Read(payload, offset, root), "Invalid Newton change timestamp.");
                set(graph, root, "_modtime", integer(graph, int(guestTime)));
                require(graph.Write(root, payload, graph.Version()), "Invalid Newton upload.");
            }
            send(dock, Tag("cent"), payload);
        }
        link(*current, local, read(*current));
        ++counts.uploaded;
    }

    DockProtocol& dock;
    SyncProfile& profile;
    std::string key, scope, error;
    const Soup& soup;
    PimSyncCounts& counts;
    bool slow, canIncrement{true};
    uint32_t guestTime{};
    PimAction action{};
    std::set<int64_t> matched;
    std::map<uint32_t, PimLink> byId;
    std::optional<GroupedTasks> tasks;
};
}  // namespace

NewtonSync::~NewtonSync() {
    if (transaction) profile.RollBackPimChange();
}

bool NewtonSync::Run(DockProtocol& dock, const frondNewton::DockProgress& progress, std::string& summary) {
    try {
        const auto& info = dock.NewtonInfo();
        const size_t length = size_t(ReadWord(info.data())) + 4;
        const auto owner = Utf16(info.data() + length, info.size() - length);
        const auto id = ReadWord(info.data() + 4);
        auto& manager = SyncManager::Get();
        const auto options = manager.Options();
        std::string error;
        require(library.Open(manager.Root(), error), error);
        const auto key = options.machineKey.empty() ? "newton:" + std::to_string(id) + ":" + owner :
                                                      MachineDeviceKey(options.machineKey);
        const auto assigned = library.FindAssignment(key);
        std::optional<ProfileInfo> chosen;
        if (options.profile.empty() && assigned) {
            chosen = library.FindProfile(assigned->profileId);
        } else {
            const auto wanted = options.profile.empty() ? std::string("Default") : options.profile;
            chosen = library.FindProfile(wanted);
            if (!chosen) {
                ProfileInfo made;
                require(library.CreateProfile(wanted, made, error), error);
                chosen = std::move(made);
            }
        }
        require(chosen.has_value(), "Choose a sync profile for the Newton.");
        require(lock.Acquire(library.Root(), chosen->id, error), error);
        const auto current = library.FindProfile(chosen->id);
        require(current && current->folder == chosen->folder, "The sync profile changed.");
        require(profile.Open(library.ProfilePath(*chosen), error), error);
        require(library.Assign(key, chosen->id, error, "newton"), error);
        const auto selected = library.FindAssignment(key);
        require(selected && selected->profileId == chosen->id, "The Newton's sync profile assignment changed.");
        assignment = *selected;
        assignment.userName = owner;
        assignment.userId = id;
        manager.Update([&](SyncStatus& status) {
            status.state = SyncStatus::State::syncing;
            status.transport = "serial";
            status.profile = chosen->name;
            status.user = owner;
        });
        require(profile.BeginPimChange(error), error);
        transaction = true;
        std::vector<Bytes> names;
        uint32_t signature = 0;
        require(frondNewton::SelectSyncStore(dock, names, signature), dock.Error());
        const auto scope = key + "/" + assignment.generation + "/" + std::to_string(id) + "/" +
                           owner + "/" + std::to_string(signature);
        PimSyncCounts counts;
        unsigned complete = 0;
        std::set<PimKind> kinds;
        std::set<std::string> taskSoups;
        for (const auto& raw : names) {
            const auto soup = soupFor(Utf16(raw));
            if (soup && soup->kind == PimKind::tasks) taskSoups.insert(soup->name);
        }
        for (const auto& raw : names) {
            auto soup = soupFor(Utf16(raw));
            if (soup) {
                soup->legacy = !dock.Dante();
                manager.Update([&](SyncStatus& status) { status.stage = PimKindName(soup->kind); });
                MergeSoup(dock, profile, key, scope + "/" + soup->name, *soup, counts, assignment.slowNext).Run(raw, taskSoups);
                kinds.insert(soup->kind);
            }
            if (progress) progress(++complete, unsigned(names.size()));
        }
        require(!kinds.empty(), "The Newton reported no supported sync soups.");
        for (const auto kind : kinds)
            require(profile.FinishPimAction(key, kind, profile.GetPimAction(key, kind), error), error);
        assignment.lastSync = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        summary = std::to_string(counts.downloaded) + " downloaded, " +
                  std::to_string(counts.uploaded) + " uploaded, " + std::to_string(counts.deleted) +
                  " deleted, " + std::to_string(counts.conflicts) + " conflicts.";
        return true;
    } catch (const std::exception& error) {
        summary = error.what();
        return dock.Fail(summary);
    }
}

bool NewtonSync::Settle(bool ok, DockProtocol& dock, std::string& summary) {
    if (transaction) {
        std::string error;
        if (ok && !profile.CommitPimChange(error)) {
            summary = error;
            ok = dock.Fail(error);
        }
        if (!ok) profile.RollBackPimChange();
        else library.FinishAssignment(assignment, error);
        transaction = false;
        profile.Log(assignment.deviceKey, ok ? "Newton sync: " + summary : "Newton sync: " + dock.Error());
    }
    SyncManager::Get().Update([&](SyncStatus& status) {
        status.state = ok ? SyncStatus::State::done : SyncStatus::State::failed;
        status.message = ok ? summary : dock.Error();
        ++status.syncs;
    });
    return ok;
}

}  // namespace frondSync
