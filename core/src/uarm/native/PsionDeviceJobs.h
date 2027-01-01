#ifndef FROND_PSION_DEVICE_JOBS_H
#define FROND_PSION_DEVICE_JOBS_H

// The runner's file, install, backup and restore jobs on an emulated Psion, over the shared device API. A job runs
// the machine itself until it ends, so all of it is on the emulation thread. PsionMachine is what it needs of the
// machine; PsionJobs.h has the real one.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Palm OS's errNone macro would break the PLP headers' own errNone.
#pragma push_macro("errNone")
#undef errNone
#include "device/PsionDevice.h"
#include "plp/PlpServices.h"
#include "sync/PsionBackup.h"
#include "sync/SyncManager.h"
#pragma pop_macro("errNone")

namespace frondNative {

struct PsionJobReply {
    bool ok{false};
    std::string code{"failed"}, message;
};

// A frontend path ("/Documents/Notes", "/" for the root) as the EPOC path on drive, Latin-1. False for a
// name EPOC won't take.
inline bool psionPath(const std::string& path, char drive, std::string& out, bool root = true) {
    if (path.empty() || path.front() != '/' || path.size() > 255) return false;
    if (path == "/") {
        out = std::string(1, drive) + ":\\";
        return root;
    }
    if (path.back() == '/') return false;
    out = std::string(1, drive) + ":";
    size_t start = 1;
    while (start <= path.size()) {
        const auto end = std::min(path.find('/', start), path.size());
        const std::string name = path.substr(start, end - start);
        if (name.empty() || name == "." || name == ".." || name.front() == ' ' || name.back() == ' ') return false;
        for (unsigned char c : name)
            if (c < 32 || std::strchr("\\:*?\"<>|", c)) return false;
        out += "\\" + frondPlp::Utf8ToLatin1(name);
        start = end + 1;
    }
    return true;
}

class PsionMachine {
   public:
    virtual ~PsionMachine() = default;
    // A checkpoint in memory, and the machine put back to it.
    virtual bool Save() = 0;
    virtual bool Load() = 0;
    // Starts the link on the machine's port, null with why when it can't.
    virtual frondPlp::Host* Connect(PsionJobReply& why) = 0;
    // Ends it. keep: it still works, so it can stay up for the next job.
    virtual void Disconnect(bool keep) = 0;
    // Runs a little guest time and moves the link's bytes.
    virtual void Run() = 0;
    // The machine stopped, or its port was taken away.
    virtual bool Stopped() = 0;
    virtual uint64_t LinkNs() const = 0;  // the link's clock
    virtual uint64_t Moved() const = 0;   // bytes over the link in this job, both ways
    virtual std::string NoAnswer() const = 0;
};

// Why a job has to end before it's done, looked at between slices.
class PsionJobWatch {
   public:
    PsionJobWatch(PsionMachine& machine, const std::function<bool()>& cancelled, uint64_t expectedBytes)
        : machine(machine), cancelled(cancelled), expected(expectedBytes), start(machine.LinkNs()), asked(start) {}
    // False once the job has to end; reply says why.
    bool Go(PsionJobReply& reply) {
        const uint64_t now = machine.LinkNs();
        if (cancelled && (!started || now - asked >= askNs)) {
            started = true;
            asked = now;
            if (cancelled()) return reply = {false, "cancelled", "Cancelled."}, false;
        }
        if (machine.Stopped()) return reply = {false, "failed", "The machine stopped during the job."}, false;
        // The guest time a job gets grows with the bytes it moves.
        if (now - start >= frondPlp::JobLimitNs(std::max(expected, machine.Moved())))
            return reply = {false, "timeout", "The Psion stopped answering during the job."}, false;
        return true;
    }
    uint64_t Ns() const { return machine.LinkNs() - start; }

   private:
    static constexpr uint64_t askNs = 20000000;
    PsionMachine& machine;
    const std::function<bool()>& cancelled;
    const uint64_t expected, start;
    uint64_t asked;
    bool started{false};
};

// EPOC answers within a few ms when Remote link is on; this leaves it time to wake.
constexpr int psionAnswerMs = 15000;

// Loads the checkpoint after a failed job and says how the Psion is now.
inline void putPsionBack(PsionMachine& machine, std::string& message, const std::string& detail) {
    const auto add = [&](const char* text) { message += (!message.empty() && message.back() == '.' ? " " : ". ") + std::string(text); };
    if (machine.Load()) return add("The Psion is as it was before.");
    if (!detail.empty()) message = detail;
    add("The checkpoint couldn't be loaded back.");
}

using PsionWork = std::function<frondDevice::Error(frondDevice::Session&, std::string& message)>;

// Runs work with a session on the machine's link. A job that changes the Psion gets a checkpoint first, and a failure
// loads it.
inline PsionJobReply runPsionDeviceJob(PsionMachine& machine, frondDevice::PsionOptions options, const PsionWork& work,
                                       const std::function<bool()>& cancelled, uint64_t expectedBytes = 0) {
    using frondDevice::ErrorCode;
    const bool changes = options.access == frondDevice::Access::readWrite;
    if (changes && !machine.Save()) return {false, "checkpoint", "The machine couldn't be checkpointed before the job."};
    PsionJobReply reply;
    frondPlp::Host* host = machine.Connect(reply);
    if (!host) return reply;
    struct Line final : frondDevice::PsionLine {
        Line(PsionMachine& machine, const std::function<bool()>& cancelled, uint64_t expected)
            : machine(machine), watch(machine, cancelled, expected) {}
        bool Wait(int) override {
            if (closed || !watch.Go(why)) return !(closed = true);
            machine.Run();
            return true;
        }
        void Wake() override {}
        void Close() override {}
        uint64_t NowNs() const override { return machine.LinkNs(); }
        PsionMachine& machine;
        PsionJobWatch watch;
        PsionJobReply why;  // set once it's closed
        bool closed{false};
    } line(machine, cancelled, expectedBytes);
    options.openMs = psionAnswerMs;
    options.checkpointed = changes;
    std::function<void(std::string)> syncFailed;
    if (changes) options.syncFailed = [&](auto end) { syncFailed = std::move(end); };
    std::string detail;  // what the adapter says of a file it couldn't finish
    {
        auto session = frondDevice::OpenPsion(*host, line, options);
        frondDevice::Error error = session.error;
        if (session.ok()) error = work(*session.value, reply.message);
        if (error.ok()) {
            reply = {true, "done", reply.message};
        } else if (line.closed) {
            reply = line.why;
        } else if (!session.ok() && error.code == ErrorCode::timedOut) {
            reply = {false, "no-link", machine.NoAnswer()};
        } else {
            reply = {false, "psion", error.message};
        }
        if (error.code == ErrorCode::uncertain || error.code == ErrorCode::incomplete) {
            detail = (line.closed ? reply.message + " " : "") + error.message;
            // It's about what's on the Psion, which the checkpoint takes back.
            if (!line.closed && changes) reply.message = frondPlp::ErrorText(error.native ? error.native : frondPlp::errDisconnected);
        }
    }
    machine.Disconnect(!line.closed && host->ncp.Ready());
    if (!reply.ok && changes) putPsionBack(machine, reply.message, detail);
    if (syncFailed) syncFailed(reply.message);
    return reply;
}

// The sync window's sync, with the sync manager's folder, profile and machine.
inline PsionJobReply syncPsion(PsionMachine& machine, frondDevice::PsionOptions options, const std::function<bool()>& cancelled) {
    using frondDevice::ErrorCode;
    options.access = frondDevice::Access::readWrite;
    options.idleMs = 3600000;  // JobLimitNs is what ends this one
    return runPsionDeviceJob(machine, options, [&](frondDevice::Session& session, std::string& message) -> frondDevice::Error {
        const auto chosen = frondSync::SyncManager::Get().Options();
        if (options.hasContacts == false && chosen.machineKey.empty())
            return {ErrorCode::failed, {}, 0, true, "Choose a machine in Sync settings before syncing Agenda."};
        frondDevice::SyncRequest request;
        request.root = chosen.root;
        request.profile = chosen.profile;
        request.deviceKey = chosen.machineKey;
        frondDevice::JobControl control;
        control.decideMatch = [](const auto& c) { return frondSync::SyncManager::Get().DecideMatch(c); };
        auto done = session.Sync(request, control);
        if (done.ok()) return message = done.value.message, done.error;
        // The checkpoint takes back whatever was half done, so only the reason counts.
        if (done.error.code == ErrorCode::uncertain || done.error.code == ErrorCode::incomplete) done.error.code = ErrorCode::failed;
        if (!done.value.message.empty()) done.error.message = done.value.message;
        return done.error;
    }, cancelled);
}

// ---- The jobs on C:, with paths as psionPath takes them

// Its space and entries, a line each: "space", used and size, then "d" or "f", the size and hexName's name.
inline frondDevice::Error listPsion(frondDevice::Session& session, const std::string& path,
                                    const std::function<std::string(const std::string&)>& hexName, std::string& text) {
    const auto volumes = session.Volumes();
    if (!volumes.ok()) return volumes.error;
    uint64_t size = 0, free = 0;
    for (const auto& v : volumes.value)
        if (v.id == "C") size = v.size.value_or(0), free = v.free.value_or(0);
    const auto entries = session.List({"C", path});
    if (!entries.ok()) return entries.error;
    text = "space\t" + std::to_string(size - std::min(size, free)) + "\t" + std::to_string(size) + "\n";
    for (const auto& e : entries.value)
        text += std::string(e.folder ? "d\t" : "f\t") + std::to_string(e.size.value_or(0)) + "\t" + hexName(e.name) + "\n";
    return {};
}

inline frondDevice::Error getPsion(frondDevice::Session& session, const std::string& path, std::vector<uint8_t>& out) {
    return session.Read({"C", path}, [&](const uint8_t* data, size_t size) {
        out.insert(out.end(), data, data + size);
        return true;
    }).error;
}

// Beside the old file, which it takes the place of once it's whole.
inline frondDevice::Error putPsion(frondDevice::Session& session, const std::string& path, const std::vector<uint8_t>& data) {
    size_t at = 0;
    return session.Write({"C", path}, frondDevice::WriteMode::replace, [&](uint8_t* out, size_t most) {
        const size_t n = std::min(most, data.size() - at);
        std::copy_n(data.begin() + std::ptrdiff_t(at), n, out);
        at += n;
        return long(n);
    }).error;
}

// A backup, restore or install: its report's text is the reply.
inline frondDevice::Error psionReport(frondDevice::Result<frondDevice::JobReport> result, std::string& message) {
    message = result.value.message;
    return result.error;
}

}  // namespace frondNative

#endif
