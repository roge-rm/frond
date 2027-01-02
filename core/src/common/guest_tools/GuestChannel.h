#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "GuestJobs.h"
#include "Profiler.h"
#include "TimedInput.h"

// The guest channel: a guest program talks to Frond through one reserved instruction, only when a start
// option turned it on. Call numbers and results match tools/guest-channel/frond_channel.h.
namespace frondTools {

enum class ChannelCall : uint32_t {
    version, cycles, milliseconds, marker, log,
    profileStart, profileStop, profileLap,
    rangeAdd, rangeRetire, rangeRetireSpan, rangeName,
    jobHello, jobNext, jobText, jobStarted, jobPoll, jobDone,
    resultBegin, resultData, resultEnd,
    count,
};

enum class ChannelStatus : uint32_t {
    ok, unknownCall, badArgument, badPointer, notPresent, busy, limit, notRunning,
};

constexpr uint32_t channelVersion = 1;
constexpr uint32_t channelMagic = 0x444e5246;  // "FRND", so a stray use of the instruction stays an exception
constexpr uint32_t channelMaxText = 1024;
// A program asks for the channel with a harmless instruction of its CPU and the magic number (PREF and r0 on SH-3), and
// gets channelVersion in its place.

// How a CPU reads guest memory and names its address space. A read never raises a guest exception:
// notPresent is a page the guest must touch first, and address is then the byte that was missing.
struct ChannelHost {
    void* context{};
    ChannelStatus (*read)(void*, uint32_t address, uint8_t* out, uint32_t size, uint32_t& missing){};
    uint32_t (*space)(void*, uint32_t address){};
};

struct ChannelResult {
    ChannelStatus status{};
    uint64_t value{};
};

// A marker from the guest, or from the host between two steps.
inline void toolMarker(Profiler& profiler, GuestJobs& jobs, TimedInput& input, uint32_t id, uint32_t value, bool guest) {
    profiler.marker(id, value, guest);
    jobs.marker(id);
    input.marker(id);
}

inline ChannelResult channelCall(Profiler& profiler, GuestJobs& jobs, TimedInput& input, const ChannelHost& host, uint32_t call,
                                 const std::array<uint32_t, 4>& args) {
    const auto result = [](Profiler::Status status) -> ChannelResult {
        switch (status) {
            case Profiler::Status::ok: return {ChannelStatus::ok, 0};
            case Profiler::Status::busy: return {ChannelStatus::busy, 0};
            case Profiler::Status::limit: return {ChannelStatus::limit, 0};
            case Profiler::Status::stopped: return {ChannelStatus::notRunning, 0};
            default: return {ChannelStatus::badArgument, 0};
        }
    };
    const auto text = [&](uint32_t address, uint32_t size, uint32_t limit, std::string& out) -> ChannelResult {
        if (size > limit) return {ChannelStatus::badArgument, 0};
        if (!size) return {};
        if (uint64_t(address) + size > uint64_t{1} << 32) return {ChannelStatus::badPointer, 0};
        out.resize(size);
        uint32_t missing = 0;
        const auto status = host.read(host.context, address, reinterpret_cast<uint8_t*>(out.data()), size, missing);
        return {status, status == ChannelStatus::notPresent ? missing : 0};
    };
    const auto space = [&](uint32_t address) { return host.space(host.context, address); };
    const auto job = [](const GuestJobs::Answer& answer) -> ChannelResult {
        return {ChannelStatus::ok, uint64_t(answer.waitMs) << 32 | answer.first};
    };
    const auto stored = [](GuestJobs::Status status) {
        return status == GuestJobs::Status::ok ? ChannelStatus::ok
             : status == GuestJobs::Status::limit ? ChannelStatus::limit : ChannelStatus::badArgument;
    };
    std::string string;
    switch (ChannelCall(call)) {
        case ChannelCall::version: return {ChannelStatus::ok, channelVersion};
        case ChannelCall::cycles: return {ChannelStatus::ok, profiler.cycles()};
        case ChannelCall::milliseconds: return {ChannelStatus::ok, profiler.milliseconds()};
        case ChannelCall::marker:
            toolMarker(profiler, jobs, input, args[0], args[1], true);
            return {};
        case ChannelCall::log:
            if (const auto read = text(args[0], args[1], channelMaxText, string); read.status != ChannelStatus::ok) return read;
            jobs.log(string);
            profiler.log(std::move(string));
            return {};
        case ChannelCall::profileStart: {
            ProfileOptions options;
            if (args[0] > 2) return {ChannelStatus::badArgument, 0};
            options.mode = ProfileMode(args[0]);
            if (options.mode == ProfileMode::sampled) options.interval = args[1];
            if (const auto read = text(args[2], args[3], Profiler::maxName, string); read.status != ChannelStatus::ok) return read;
            options.label = std::move(string);
            return result(profiler.start(std::move(options)));
        }
        case ChannelCall::profileStop: return result(profiler.stop(true));
        case ChannelCall::profileLap:
            if (const auto read = text(args[0], args[1], Profiler::maxName, string); read.status != ChannelStatus::ok) return read;
            return result(profiler.lap(std::move(string), true));
        case ChannelCall::rangeAdd: return result(profiler.addJit(space(args[0]), args[0], args[1], args[2], args[3]));
        case ChannelCall::rangeRetire: return result(profiler.retireJit(args[0], args[1]));
        case ChannelCall::rangeRetireSpan: return result(profiler.retireSpan(space(args[0]), args[0], args[1]));
        case ChannelCall::rangeName:
            if (const auto read = text(args[2], args[3], Profiler::maxName, string); read.status != ChannelStatus::ok) return read;
            return result(profiler.addNamed(string, args[0], args[1], space(args[0])));
        case ChannelCall::jobHello: {
            GuestJobs::Answer answer;
            return jobs.hello(args[0], answer) ? job(answer) : ChannelResult{ChannelStatus::badArgument, 0};
        }
        case ChannelCall::jobNext: return job(jobs.next());
        case ChannelCall::jobText: {
            std::array<uint8_t, 8> bytes;
            if (!jobs.text(args[0], args[1], args[2], bytes)) return {ChannelStatus::badArgument, 0};
            uint64_t value = 0;
            for (unsigned i = 0; i < bytes.size(); ++i) value |= uint64_t(bytes[i]) << 8 * i;
            return {ChannelStatus::ok, value};
        }
        case ChannelCall::jobStarted: return job(jobs.started(args[0], args[1], args[2]));
        case ChannelCall::jobPoll: return job(jobs.poll(args[0]));
        case ChannelCall::jobDone: jobs.done(args[0], args[1], args[2]); return {};
        case ChannelCall::resultBegin: {
            uint32_t number = 0;
            if (const auto read = text(args[0], args[1], Profiler::maxName, string); read.status != ChannelStatus::ok) return read;
            const auto status = stored(jobs.resultBegin(std::move(string), number));
            return {status, number};
        }
        case ChannelCall::resultData:
            if (const auto read = text(args[1], args[2], channelMaxText, string); read.status != ChannelStatus::ok) return read;
            return {stored(jobs.resultData(args[0], string)), 0};
        case ChannelCall::resultEnd: return {stored(jobs.resultEnd(args[0])), 0};
        default: return {ChannelStatus::unknownCall, 0};
    }
}

}  // namespace frondTools
