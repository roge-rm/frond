#pragma once

// The Sony Ericsson P800, P900 and P910i's PC connection service on TCP port 20000 of the PC link, as far as
// it sets up and starts a remote sync. Requests are {1, command, length} and a payload, replies
// {1, command, status, length} and a payload. All words are 32 bits, low byte first, and text is
// a count and one word per character.
//
// The phone keeps each PC's settings as a named profile with a task per database. It keeps its sync
// anchors with the tasks, so a profile that is already there is changed and not made again.

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "SyncMl.h"
#include "net/MRouterFiles.h"

namespace frondSync {

class ConSvr {
   public:
    using Bytes = frondNet::mRouterFiles::Bytes;
    struct Task {
        std::string name, database;  // database is the PC's name for it
        uint32_t adapter{0};
        bool enabled{true};
        bool operator==(const Task& o) const {
            return name == o.name && database == o.database && adapter == o.adapter && enabled == o.enabled;
        }
    };
    static constexpr uint32_t contactsAdapter = 0x100065ff, calendarAdapter = 0x10003a5c;

    explicit ConSvr(frondNet::mRouterFiles::Stream& stream) : stream(stream) { Expect(hello, Word(1)); }

    // What the phone can sync, each with its own name. Changes nothing.
    struct Adapter {
        uint32_t id{0};
        std::string name;
    };
    std::vector<Adapter> Adapters() {
        const auto data = Expect(adapters, {});
        std::vector<Adapter> out;
        for (Reader in{data}; in.More();) {
            const auto id = in.Word();
            out.push_back({id, in.Text()});
        }
        return out;
    }

    // Makes the phone's profile of this name match, and gives its ID. One that has another address or other databases is
    // replaced, or refused if replace is off.
    uint32_t Prepare(const std::string& name, const std::string& uri, const std::vector<Task>& tasks, bool replace = true) {
        const auto id = Find(name);
        if (id) {
            auto profile = Read(id, name);
            if (profile.uri == uri && SameTasks(profile.tasks, tasks)) {
                bool changed = false;
                for (const auto& task : tasks)
                    for (auto& kept : profile.tasks)
                        if (kept.task.database == task.database && kept.task.enabled != task.enabled) {
                            Put(profile.raw, kept.flagAt, task.enabled);
                            changed = true;
                        }
                if (changed) Expect(update, profile.raw);
                return id;
            }
            if (!replace) throw SyncMlRefusal("The phone already has other Remote sync settings called " + name + ".");
            Expect(remove, Named(id, name));
        }
        auto payload = Word(0);
        for (const auto& text : {name, std::string("frond"), std::string("frond"), std::string(), std::string(), uri}) Add(payload, text);
        Add(payload, 0);
        Add(payload, std::string("Basic"));
        Add(payload, httpTransport);
        Add(payload, std::string("HTTP"));
        // The P800's Remote sync closes with an error when a task's names aren't its adapter's own.
        const auto offered = Adapters();
        for (const auto& task : tasks) {
            std::string adapter;
            for (const auto& o : offered)
                if (adapter.empty() && o.id == task.adapter) adapter = o.name;
            if (adapter.empty()) throw std::runtime_error("The phone can't sync " + task.name + ".");
            Add(payload, 0);
            Add(payload, adapter);
            Add(payload, task.adapter);
            Add(payload, adapter);
            Add(payload, 0);
            Add(payload, std::string());
            Add(payload, 0);
            Add(payload, task.database);
            Add(payload, task.enabled);
        }
        Expect(create, payload);
        const auto made = Find(name);
        if (!made) throw std::runtime_error("The phone didn't keep Frond's sync settings.");
        return made;
    }
    void Start(uint32_t id, const std::string& name) { Expect(start, Named(id, name)); }
    void Stop(uint32_t id, const std::string& name) { Call(stop, Named(id, name)); }
    // How the phone is running. Backup and restore run without its programs, so their files are closed.
    enum class Mode : uint32_t { restore = 2, backup = 1, normal = 3 };
    Mode RunningMode() {
        const auto data = Expect(getMode, {});
        if (data.size() != 4) throw std::runtime_error("The phone gave an answer Frond doesn't know.");
        return Mode(Get(data.data()));
    }
    // The phone restarts into the mode, or back out of it.
    void Enter(Mode mode) { Expect(setMode, Word(uint32_t(mode))); }
    void Leave() { Expect(setMode, Word(0)); }
    // The phone refuses to list its profiles while a sync runs or its Control panel is open.
    bool Busy() { return Call(list, {}).status != 0; }

   private:
    enum Command : uint32_t { hello = 0, getMode = 1, setMode = 2, list = 0x64, read = 0x65, create = 0x66, update = 0x67, remove = 0x68, start = 0x69, stop = 0x6a, adapters = 0x6b };
    static constexpr uint32_t httpTransport = 0x10009f18;
    static constexpr size_t maxReply = 1u << 20;

    struct Reply {
        uint32_t status{0};
        Bytes data;
    };
    struct Kept {
        Task task;
        size_t flagAt{0};
    };
    struct Profile {
        std::string uri;
        std::vector<Kept> tasks;
        Bytes raw;
    };
    struct Reader {
        const Bytes& data;
        size_t at{0};
        bool More() const { return at < data.size(); }
        uint32_t Word() {
            if (data.size() - at < 4) throw std::runtime_error("The phone's sync settings are cut off.");
            const uint32_t value = Get(data.data() + at);
            at += 4;
            return value;
        }
        std::string Text() {
            const auto count = Word();
            if (count > (data.size() - at) / 4) throw std::runtime_error("The phone's sync settings are cut off.");
            std::string out;
            // Names Frond compares are ASCII; anything else only has to differ.
            for (uint32_t i = 0; i < count; ++i) {
                const auto c = Word();
                out += c < 0x80 ? char(c) : '?';
            }
            return out;
        }
    };

    static uint32_t Get(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
    static void Put(Bytes& out, size_t at, uint32_t value) {
        for (int i = 0; i < 4; ++i) out[at + size_t(i)] = uint8_t(value >> (8 * i));
    }
    static void Add(Bytes& out, uint32_t value) {
        out.resize(out.size() + 4);
        Put(out, out.size() - 4, value);
    }
    static void Add(Bytes& out, const std::string& text) {
        Add(out, uint32_t(text.size()));
        for (const char c : text) Add(out, uint32_t(uint8_t(c)));
    }
    static Bytes Word(uint32_t value) {
        Bytes out;
        Add(out, value);
        return out;
    }
    static Bytes Named(uint32_t id, const std::string& name) {
        auto out = Word(id);
        Add(out, name);
        return out;
    }

    Reply Call(uint32_t command, const Bytes& payload) {
        Bytes request;
        Add(request, 1);
        Add(request, command);
        Add(request, uint32_t(payload.size()));
        request.insert(request.end(), payload.begin(), payload.end());
        stream.Send(request.data(), request.size());
        uint8_t header[16];
        stream.Receive(header, sizeof(header));
        const auto length = Get(header + 12);
        if (Get(header) != 1 || Get(header + 4) != command || length > maxReply)
            throw std::runtime_error("The phone's sync service gave an answer Frond doesn't know.");
        Reply reply{Get(header + 8), Bytes(length)};
        if (length) stream.Receive(reply.data.data(), length);
        return reply;
    }
    Bytes Expect(uint32_t command, const Bytes& payload) {
        auto reply = Call(command, payload);
        if (reply.status)
            throw std::runtime_error("The phone's sync service is busy or refused (" + std::to_string(int32_t(reply.status)) + ").");
        return std::move(reply.data);
    }

    uint32_t Find(const std::string& name) {
        const auto data = Expect(list, {});
        Reader in{data};
        while (in.More()) {
            const auto id = in.Word();
            if (in.Text() == name) return id;
        }
        return 0;
    }
    Profile Read(uint32_t id, const std::string& name) {
        Profile out;
        out.raw = Expect(read, Named(id, name));
        Reader in{out.raw};
        in.Word();
        for (int i = 0; i < 5; ++i) in.Text();
        out.uri = in.Text();
        in.Word();
        in.Text();
        in.Word();
        in.Text();
        while (in.More()) {
            Kept kept;
            in.Word();
            kept.task.name = in.Text();
            kept.task.adapter = in.Word();
            in.Text();
            in.Word();
            in.Text();
            in.Word();
            kept.task.database = in.Text();
            kept.flagAt = in.at;
            kept.task.enabled = in.Word() != 0;
            out.tasks.push_back(kept);
        }
        return out;
    }
    static bool SameTasks(const std::vector<Kept>& kept, const std::vector<Task>& tasks) {
        if (kept.size() != tasks.size()) return false;
        for (const auto& task : tasks) {
            bool found = false;
            for (const auto& k : kept) found = found || (k.task.database == task.database && k.task.adapter == task.adapter);
            if (!found) return false;
        }
        return true;
    }

    frondNet::mRouterFiles::Stream& stream;
};

}  // namespace frondSync
