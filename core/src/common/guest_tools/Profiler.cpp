#include "Profiler.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numeric>
#include <sstream>
#include <tuple>

#include "ToolText.h"

#ifdef __linux__
#include <link.h>

#include <cstring>
#endif

namespace frondTools {
namespace {

uint64_t wallNow() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}

#ifndef _WIN32
std::optional<uint64_t> clockNow(clockid_t clock) {
    timespec time{};
    if (!clock_gettime(clock, &time)) return uint64_t(time.tv_sec) * 1000000000 + uint64_t(time.tv_nsec);
    return {};
}
#endif

// The program's linker build id, or empty where there is none.
std::string buildId() {
    std::string text;
#ifdef __linux__
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* out) {
        for (unsigned i = 0; i < info->dlpi_phnum; ++i) {
            const auto& header = info->dlpi_phdr[i];
            if (header.p_type != PT_NOTE) continue;
            const auto* note = reinterpret_cast<const char*>(info->dlpi_addr + header.p_vaddr);
            const auto* end = note + header.p_memsz;
            while (end - note >= 12) {
                uint32_t sizes[3];
                std::memcpy(sizes, note, sizeof(sizes));
                const size_t name = (size_t(sizes[0]) + 3) & ~size_t{3}, data = (size_t(sizes[1]) + 3) & ~size_t{3};
                if (name > size_t(end - note - 12) || data > size_t(end - note - 12) - name) break;
                if (sizes[2] == 3 && sizes[0] == 4 && !std::memcmp(note + 12, "GNU", 4)) {
                    char hex[3];
                    for (uint32_t at = 0; at < sizes[1]; ++at) {
                        std::snprintf(hex, sizeof(hex), "%02x", uint8_t(note[12 + name + at]));
                        *static_cast<std::string*>(out) += hex;
                    }
                    return 1;
                }
                note += 12 + name + data;
            }
        }
        return 1;  // The program itself comes first
    }, &text);
#endif
    return text;
}

// CSV doubles its quotes. Line breaks are escaped first, so every record stays on one line.
std::string csvText(const std::string& text) {
    std::string out = "\"";
    for (const char value : text) {
        if (value == '"') out += "\"\"";
        else if (uint8_t(value) < 0x20 || uint8_t(value) > 0x7e || value == '\\') out += escaped({value});
        else out += value;
    }
    return out + '"';
}

// marker:ID[#HIT] or pc:HEX[@SPACE][/ISA][#HIT]
bool parseTrigger(std::string text, ProfileTrigger& trigger, bool thumb) {
    uint64_t value;
    if (const auto at = text.find('#'); at != text.npos) {
        if (!number(text.substr(at + 1), value) || !value) return false;
        trigger.hit = value;
        text.resize(at);
    }
    if (text.rfind("marker:", 0) == 0) {
        trigger.kind = ProfileTrigger::Kind::marker;
        text.erase(0, 7);
    } else if (text.rfind("pc:", 0) == 0) {
        trigger.kind = ProfileTrigger::Kind::pc;
        text.erase(0, 3);
        if (const auto at = text.find('/'); at != text.npos) {
            const auto isa = text.substr(at + 1);
            if (!thumb || (isa != "arm" && isa != "thumb")) return false;
            trigger.isa = isa == "arm" ? Isa::arm : Isa::thumb;
            text.resize(at);
        }
        if (const auto at = text.find('@'); at != text.npos) {
            if (!number(text.substr(at + 1), value, UINT32_MAX - 1)) return false;
            trigger.space = uint32_t(value);
            text.resize(at);
        }
    } else return false;
    if (!number(text, value, UINT32_MAX, trigger.kind == ProfileTrigger::Kind::pc)) return false;
    trigger.value = uint32_t(value);
    return true;
}

const char* isaName(Isa isa) { return isa == Isa::arm ? "arm" : isa == Isa::thumb ? "thumb" : ""; }

uint32_t rowHash(const ProfilePlace& place, int32_t range) {
    uint64_t hash = (uint64_t(place.space) << 32 | place.pc) * 0x9e3779b97f4a7c15ull;
    hash ^= (uint64_t(uint32_t(range)) << 3 | uint64_t(place.isa) << 1 | place.privileged) * 0xc2b2ae3d27d4eb4full;
    hash += (uint64_t(place.physical.has_value()) << 32 | place.physical.value_or(0)) * 0x165667b19e3779f9ull;
    return uint32_t(hash >> 32 ^ hash >> 15);
}

bool same(const ProfilePlace& a, const ProfilePlace& b) {
    return a.pc == b.pc && a.space == b.space && a.privileged == b.privileged && a.isa == b.isa &&
           a.physical == b.physical && a.modified == b.modified;
}

void addOptional(std::optional<uint64_t>& sum, const std::optional<uint64_t>& part) {
    if (sum && part) *sum += *part;
    else sum.reset();
}

}  // namespace

Profiler::HostCpu Profiler::HostCpu::now() {
    HostCpu now;
#ifndef _WIN32
    now.guestThread = clockNow(CLOCK_THREAD_CPUTIME_ID);
    now.process = clockNow(CLOCK_PROCESS_CPUTIME_ID);
#endif
#ifdef __linux__
    std::error_code error;
    for (std::filesystem::directory_iterator at("/proc/self/task", error), end; !error && at != end; at.increment(error)) {
        uint64_t id;
        if (!number(at->path().filename().string(), id, INT32_MAX)) continue;
        // The kernel's clock for a thread's CPU time, by its number
        const auto ns = clockNow(clockid_t(~uint32_t(id) << 3 | 6));
        if (!ns) continue;
        Thread thread;
        thread.id = int(id);
        thread.ns = *ns;
        std::getline(std::ifstream(at->path() / "comm"), thread.name);
        now.threads.push_back(std::move(thread));
    }
#endif
    return now;
}

void Profiler::HostCpu::add(const HostCpu& from, const HostCpu& to) {
    if (guestThread && from.guestThread && to.guestThread) *guestThread += *to.guestThread - *from.guestThread;
    if (process && from.process && to.process) *process += *to.process - *from.process;
    for (auto& thread : threads)
        for (const auto& late : to.threads) {
            if (late.id != thread.id) continue;
            for (const auto& early : from.threads)
                if (early.id == thread.id) thread.ns += late.ns - early.ns;
        }
}

// Leaves the time used since start.
void Profiler::HostCpu::subtract(const HostCpu& start) {
    const auto take = [](std::optional<uint64_t>& value, const std::optional<uint64_t>& from) {
        if (value && from) *value -= *from;
        else value.reset();
    };
    take(guestThread, start.guestThread);
    take(process, start.process);
    for (auto& thread : threads)
        for (const auto& early : start.threads)
            if (early.id == thread.id) thread.ns -= early.ns;
}

void Profiler::Row::add(const ProfileSample& part) {
    units += part.units;
    addOptional(instructions, part.instructions);
    for (unsigned i = 0; i < values.size(); ++i) values[i] += part.values[i];
}

void Profiler::Row::add(const Row& other) {
    samples += other.samples;
    units += other.units;
    addOptional(instructions, other.instructions);
    for (unsigned i = 0; i < values.size(); ++i) values[i] += other.values[i];
}

// Windows

Profiler::Status Profiler::start(ProfileOptions next) {
    if (running()) return Status::busy;
    if (next.label.size() > maxName || (next.mode == ProfileMode::sampled && next.interval < minInterval) ||
        next.interval > UINT32_MAX || next.length > UINT64_MAX / 4 / target.unitsPerCycle || !next.repeat)
        return Status::argument;
    if (target.totalsOnly) {
        if (next.start.kind == ProfileTrigger::Kind::pc || next.stop.kind == ProfileTrigger::Kind::pc) return Status::argument;
        next.mode = ProfileMode::totals;
    }
    options = std::move(next);
    options.start.seen = options.stop.seen = 0;
    finishPending = false;
    if (options.start.kind != ProfileTrigger::Kind::none) {
        repeatsLeft = options.repeat;
        armed = true;
    } else {
        repeatsLeft = 0;
        armed = false;
        beginPending = true;
        pendingEvent = nextEvent;
    }
    notify();
    return Status::ok;
}

Profiler::Status Profiler::stop(bool guest) {
    if (!running()) return Status::stopped;
    if (guest) {
        finishPending = true;
        return Status::ok;
    }
    prepare();
    disarm();
    finish(moment());
    notify();
    return Status::ok;
}

Profiler::Status Profiler::lap(std::string label, bool guest) {
    if (!running()) return Status::stopped;
    if (label.size() > maxName) return Status::argument;
    auto next = options;
    next.label = std::move(label);
    next.start = {};
    next.stop.seen = 0;
    if (!guest) {
        stop(false);
        return start(std::move(next));
    }
    prepare();
    // The open window keeps its own copy of its options.
    options = std::move(next);
    repeatsLeft = 0;
    finishPending = beginPending = true;
    pendingEvent = nextEvent;
    return Status::ok;
}

void Profiler::disarm() {
    armed = false;
    repeatsLeft = 0;
}

void Profiler::rearm() {
    if (beginPending || options.start.kind == ProfileTrigger::Kind::none || repeatsLeft < 2) return;
    --repeatsLeft;
    options.start.seen = options.stop.seen = 0;
    armed = true;
}

bool Profiler::everyInstruction() const {
    if (target.totalsOnly) return false;
    if (window && (window->options.mode != ProfileMode::sampled || window->options.stop.kind == ProfileTrigger::Kind::pc))
        return true;
    if (beginPending && (options.mode != ProfileMode::sampled || options.stop.kind == ProfileTrigger::Kind::pc)) return true;
    return armed && options.start.kind == ProfileTrigger::Kind::pc;
}

void Profiler::prepare() {
    if (beginPending && !window) {
        beginPending = false;
        begin(moment());
    }
}

void Profiler::begin(const Moment& at) {
    armed = false;
    window.emplace(Window{});
    auto& next = *window;
    next.id = ++windows;
    next.options = options;
    next.options.stop.seen = 0;
    next.start = at;
    next.clockHz = target.rate ? target.rate(target.context) : target.clockHz;
    if (!at.instructions)
        for (auto* row : {&next.outside, &next.interrupt, &next.unattributed, &next.running}) row->instructions.reset();
    if (target.compiled) next.compiledStart = target.compiled(target.context);
    if (target.deferred) next.deferredIn = target.deferred(target.context);
    next.counters.assign(target.counters.size(), 0);
    if (target.readCounters) target.readCounters(target.context, next.counters.data());
    next.firstEvent = pendingEvent;
    next.index.assign(4096, 0);
    next.waits.assign(target.waits.size() + target.hosted.size(), 0);
    next.waitSamples = next.waits;
    next.nextSample = at.units + options.interval * target.unitsPerCycle;
    found.valid = false;
    for (auto& [key, range] : jit) range.record = -1;
    for (auto& [key, range] : named) {
        range.record = int32_t(next.ranges.size());
        next.ranges.push_back({range, {}});
    }
    next.thread = std::this_thread::get_id();
    next.cpuStart = HostCpu::now();
    next.wallStart = wallNow();
}

void Profiler::finish(const Moment& at) {
    auto& done = *window;
    done.wallNs = wallNow() - done.wallStart;
    // A thread clock only compares with itself.
    if (done.thread != std::this_thread::get_id()) done.cpuStart.guestThread.reset();
    done.cpu = HostCpu::now();
    done.cpu.subtract(done.cpuStart);
    done.end = at;
    if (target.compiled) done.compiled = target.compiled(target.context) - done.compiledStart;
    if (target.deferred) done.deferredOut = target.deferred(target.context);
    std::vector<uint64_t> counters(target.counters.size());
    if (target.readCounters) target.readCounters(target.context, counters.data());
    for (size_t i = 0; i < counters.size(); ++i) done.counters[i] = counters[i] - done.counters[i];
    for (const auto& event : eventList)
        if (event.sequence >= done.firstEvent) done.events.push_back(event);
    const uint64_t oldest = eventList.empty() ? nextEvent : eventList.front().sequence;
    if (oldest > done.firstEvent) done.lostEvents = oldest - done.firstEvent;
    done.index = {};
    last = std::move(window);
    window.reset();
    finishPending = false;
    rearm();

    // A guest can end any number of windows; the files stop at a limit.
    constexpr unsigned maxFiles = 10000;
    if (output.empty() || files >= maxFiles) return;
    ++files;
    std::string error;
    if (!save(output + '-' + std::to_string(last->id), error)) {
        outputError = error;
        std::fprintf(stderr, "profile: %s\n", error.c_str());
        return;
    }
    std::ofstream file(output + "-windows.csv", last->id == 1 ? std::ios::trunc : std::ios::app);
    windowLine(file, last->id == 1);
}

void Profiler::hostPaused(bool on) {
    if (on) {
        pausedWall = wallNow();
        pausedCpu = HostCpu::now();
        return;
    }
    if (!window) return;
    window->wallStart += wallNow() - pausedWall;
    window->cpuStart.add(pausedCpu, HostCpu::now());
}

Profiler::Checkpoint Profiler::checkpoint() const {
    Checkpoint saved;
    saved.jit = jit;
    saved.named = named;
    return saved;
}

void Profiler::leaveRun(const char* why) {
    if (running()) {
        prepare();
        window->endedBy = why;
        stop(false);
    }
    disarm();
    notify();
}

void Profiler::restore(const Checkpoint& saved) {
    jit = saved.jit;
    named = saved.named;
    for (auto* ranges : {&jit, &named})
        for (auto& [key, range] : *ranges) range.record = -1;
    found.valid = false;
}

// Ranges

void Profiler::retire(Live::iterator range) {
    if (window && range->second.record >= 0) window->ranges[size_t(range->second.record)].retired = now();
    jit.erase(range);
    found.valid = false;
}

Profiler::Status Profiler::retireSpan(uint32_t space, uint32_t start, uint32_t length) {
    const uint64_t end = uint64_t(start) + length;
    if (!length || end > uint64_t{1} << 32) return Status::argument;
    bool any = false;
    const auto within = [&](uint32_t key) {
        auto at = jit.lower_bound({key, start});
        // Live ranges in a space never overlap, so only the one before start can reach into it.
        if (at != jit.begin()) {
            const auto before = std::prev(at);
            if (before->first.first == key && uint64_t(before->second.start) + before->second.length > start) at = before;
        }
        while (at != jit.end() && at->first.first == key && at->second.start < end) {
            const auto next = std::next(at);
            retire(at);
            at = next;
            any = true;
        }
    };
    if (space == anySpace) {
        std::vector<uint32_t> spaces;
        for (auto at = jit.begin(); at != jit.end(); at = jit.upper_bound({at->first.first, UINT32_MAX}))
            spaces.push_back(at->first.first);
        for (const auto key : spaces) within(key);
    } else {
        within(space);
        within(anySpace);
    }
    return any ? Status::ok : Status::argument;
}

Profiler::Status Profiler::addJit(uint32_t space, uint32_t start, uint32_t length, uint32_t tag, uint32_t generation) {
    if (!length || uint64_t(start) + length > uint64_t{1} << 32) return Status::argument;
    retireSpan(space, start, length);
    if (jit.size() >= maxLiveRanges) return Status::limit;
    Range range;
    range.start = start;
    range.length = length;
    range.space = space;
    range.tag = tag;
    range.generation = generation;
    range.jit = true;
    range.added = now();
    jit.emplace(std::make_pair(space, start), std::move(range));
    found.valid = false;
    return Status::ok;
}

Profiler::Status Profiler::retireJit(uint32_t tag, uint32_t generation) {
    bool any = false;
    for (auto at = jit.begin(); at != jit.end();) {
        const auto next = std::next(at);
        if (at->second.tag == tag && at->second.generation == generation) {
            retire(at);
            any = true;
        }
        at = next;
    }
    return any ? Status::ok : Status::argument;
}

Profiler::Status Profiler::addNamed(const std::string& name, uint32_t start, uint32_t length, uint32_t space) {
    const uint64_t end = uint64_t(start) + length;
    if (name.empty() || name.size() > maxName || !length || end > uint64_t{1} << 32) return Status::argument;
    if (named.size() >= maxNamedRanges) return Status::limit;
    for (const auto& [key, range] : named)
        if (range.space == space && range.start < end && uint64_t(range.start) + range.length > start) return Status::argument;
    Range range;
    range.name = name;
    range.start = start;
    range.length = length;
    range.space = space;
    range.added = now();
    if (window && window->ranges.size() < maxRangeRecords) {
        range.record = int32_t(window->ranges.size());
        window->ranges.push_back({range, {}});
    }
    named.emplace(std::make_pair(space, start), std::move(range));
    found.valid = false;
    return Status::ok;
}

void Profiler::clearNamed() {
    for (const auto& [key, range] : named)
        if (window && range.record >= 0) window->ranges[size_t(range.record)].retired = now();
    named.clear();
    found.valid = false;
}

void Profiler::clearJit() {
    while (!jit.empty()) retire(jit.begin());
}

// Narrows the span around pc that has the same answer, and takes the range pc is in.
void Profiler::look(Live& ranges, uint32_t space, uint32_t pc, Range*& match) {
    auto at = ranges.upper_bound({space, pc});
    if (at != ranges.end() && at->first.first == space) found.high = std::min<uint64_t>(found.high, at->second.start);
    if (at == ranges.begin()) return;
    --at;
    if (at->first.first != space) return;
    auto& range = at->second;
    const uint64_t end = uint64_t(range.start) + range.length;
    if (pc < end) {
        found.low = std::max<uint64_t>(found.low, range.start);
        found.high = std::min(found.high, end);
        if (!match) match = &range;
    } else {
        found.low = std::max(found.low, end);
    }
}

int32_t Profiler::resolve(uint32_t pc, uint32_t space) {
    if (!found.valid || found.space != space || pc < found.low || pc >= found.high) {
        found = {true, space, 0, uint64_t{1} << 32, nullptr};
        for (auto* ranges : {&jit, &named}) {
            look(*ranges, space, pc, found.range);
            if (space != anySpace) look(*ranges, anySpace, pc, found.range);
        }
    }
    if (!found.range) return -1;
    if (found.range->record < 0) {
        if (window->ranges.size() >= maxRangeRecords) {
            ++window->lostRanges;
            return -1;
        }
        found.range->record = int32_t(window->ranges.size());
        window->ranges.push_back({*found.range, {}});
    }
    return found.range->record;
}

Profiler::Row* Profiler::row(const ProfilePlace& place, int32_t range) {
    auto& rows = window->rows;
    auto& index = window->index;
    const auto slot = [&](const ProfilePlace& wanted, int32_t wantedRange) {
        size_t at = rowHash(wanted, wantedRange) & (index.size() - 1);
        while (index[at]) {
            const auto& row = rows[index[at] - 1];
            if (row.range == wantedRange && same(row.place, wanted)) break;
            at = (at + 1) & (index.size() - 1);
        }
        return at;
    };
    size_t at = slot(place, range);
    if (index[at]) return &rows[index[at] - 1];
    if (rows.size() >= maxRows) return nullptr;
    if (2 * (rows.size() + 1) > index.size()) {
        index.assign(index.size() * 2, 0);
        for (size_t i = 0; i < rows.size(); ++i) index[slot(rows[i].place, rows[i].range)] = uint32_t(i + 1);
        at = slot(place, range);
    }
    if (target.describeSpace && !window->spaces.count(place.space))
        window->spaces.emplace(place.space, target.describeSpace(target.context, place.space));
    Row next;
    next.place = place;
    next.range = range;
    rows.push_back(next);
    index[at] = uint32_t(rows.size());
    return &rows.back();
}

// Markers and log text

void Profiler::pushEvent(Event event) {
    event.sequence = nextEvent++;
    event.at = moment();
    eventText += event.message.size();
    eventList.push_back(std::move(event));
    while (eventList.size() > maxEvents || eventText > maxEventText) {
        eventText -= eventList.front().message.size();
        eventList.pop_front();
        ++lostEvents;
    }
}

void Profiler::marker(uint32_t id, uint32_t value, bool guest) {
    Event event;
    event.id = id;
    event.value = value;
    const auto sequence = nextEvent;
    pushEvent(std::move(event));
    using Kind = ProfileTrigger::Kind;
    if (window && !finishPending) {
        if (!hit(window->options.stop, Kind::marker, id, nullptr)) return;
        finishPending = true;
        // One marker can end a window and start the next.
        if (options.start.kind == Kind::marker && options.start.value == id && options.start.hit == 1 && repeatsLeft >= 2) {
            --repeatsLeft;
            beginPending = true;
            pendingEvent = sequence;
        }
        if (!guest) {
            finish(moment());
            notify();
        }
    } else if (armed && hit(options.start, Kind::marker, id, nullptr)) {
        armed = false;
        beginPending = true;
        pendingEvent = sequence;
        notify();
    }
}

void Profiler::log(std::string text) {
    Event event;
    event.text = true;
    event.message = std::move(text);
    if (event.message.size() > maxLog) event.message.resize(maxLog);
    pushEvent(std::move(event));
}

// Steps

bool Profiler::hit(ProfileTrigger& trigger, ProfileTrigger::Kind kind, uint32_t value, const ProfilePlace* place) {
    if (trigger.kind != kind || trigger.value != value) return false;
    if (place && ((trigger.space != anySpace && trigger.space != place->space) ||
                  (trigger.isa != Isa::none && trigger.isa != place->isa)))
        return false;
    return ++trigger.seen == trigger.hit;
}

uint64_t Profiler::unitsToSample() const {
    if (!window) return UINT64_MAX;
    uint64_t end = UINT64_MAX;
    if (window->options.mode == ProfileMode::sampled) end = window->nextSample;
    if (window->options.length) end = std::min(end, window->start.units + window->options.length * target.unitsPerCycle);
    const auto at = now();
    return end == UINT64_MAX ? end : end > at ? end - at : 1;
}

void Profiler::beginStep(const ProfilePlace& place, bool executed, const Moment& before) {
    if (!executed) return;
    if (window && hit(window->options.stop, ProfileTrigger::Kind::pc, place.pc, &place)) finish(before);
    if (!window && armed && hit(options.start, ProfileTrigger::Kind::pc, place.pc, &place)) {
        pendingEvent = nextEvent;
        begin(before);
    }
}

void Profiler::add(const ProfileSample& part) {
    if (!window) return;
    if (window->options.mode == ProfileMode::sampled) {
        window->running.add(part);
        return;
    }
    const auto range = resolve(part.pc, part.space);
    if (range < 0 && window->options.mode == ProfileMode::ranges) {
        window->outside.add(part);
        return;
    }
    if (auto* at = row(part, range)) at->add(part);
    else window->unattributed.add(part);
}

void Profiler::addInterrupt(const ProfileSample& part) {
    if (!window) return;
    if (window->options.mode == ProfileMode::sampled) add(part);
    else window->interrupt.add(part);
}

void Profiler::addUnattributed(const ProfileSample& part) {
    if (!window) return;
    if (window->options.mode == ProfileMode::sampled) add(part);
    else window->unattributed.add(part);
}

void Profiler::addSettled(uint64_t units) {
    if (!window) return;
    ProfileSample part;
    part.units = units;
    window->settled += units;
    addUnattributed(part);
}

void Profiler::addWait(unsigned wait, uint64_t units) {
    if (window) window->waits[wait] += units;
}

void Profiler::addHosted(unsigned routine, uint64_t units) {
    if (window) window->waits[target.waits.size() + routine] += units;
}

const char* Profiler::waitName(size_t wait) const {
    return wait < target.waits.size() ? target.waits[wait] : target.hosted[wait - target.waits.size()];
}

bool Profiler::sampleDue() const {
    return window && window->options.mode == ProfileMode::sampled && now() >= window->nextSample;
}

void Profiler::sample(const ProfilePlace& place, int wait) {
    const uint64_t step = window->options.interval * target.unitsPerCycle, at = now();
    // A step longer than the interval counts for every sample point it passed.
    const uint64_t weight = (at - window->nextSample) / step + 1;
    window->nextSample += weight * step;
    window->samples += weight;
    Hit next;
    next.units = at;
    next.ns = target.nanoseconds(target.context);
    next.weight = uint32_t(std::min<uint64_t>(weight, UINT32_MAX));
    if (wait >= 0) {
        next.wait = int16_t(wait);
        window->waitSamples[size_t(wait)] += weight;
    } else {
        next.place = place;
        next.range = resolve(place.pc, place.space);
        if (auto* found = row(place, next.range)) found->samples += weight;
        else window->unattributed.samples += weight;
    }
    if (window->hits.size() < maxSamples) window->hits.push_back(next);
    else ++window->lostSamples;
}

void Profiler::endStep() {
    if (!window) return;
    const auto& limit = window->options.length;
    if (finishPending || (limit && now() - window->start.units >= limit * target.unitsPerCycle)) finish(moment());
}

// Output

std::string Profiler::cyclesText(uint64_t units) const {
    auto text = std::to_string(units / target.unitsPerCycle);
    if (const auto part = units % target.unitsPerCycle) {
        const auto thousandths = part * 1000 / target.unitsPerCycle;
        char fraction[8];
        std::snprintf(fraction, sizeof(fraction), ".%03u", unsigned(thousandths));
        text += fraction;
        while (text.back() == '0') text.pop_back();
    }
    return text;
}

Profiler::Row Profiler::total(const Window& done) const {
    if (done.options.mode == ProfileMode::sampled) return done.running;
    Row sum;
    for (const auto& row : done.rows) sum.add(row);
    for (const auto* row : {&done.outside, &done.interrupt, &done.unattributed}) sum.add(*row);
    return sum;
}

std::optional<uint64_t> Profiler::windowInstructions(const Window& done) const {
    if (!done.start.instructions || !done.end.instructions) return {};
    return *done.end.instructions - *done.start.instructions;
}

std::optional<bool> Profiler::balanced(const Window& done) const {
    // Estimates on either side agree or don't by chance.
    if (target.estimatedTotals) return {};
    const auto waits = std::accumulate(done.waits.begin(), done.waits.end(), uint64_t{});
    const auto sum = total(done);
    if (sum.units + waits != done.end.units - done.start.units) return false;
    if (const auto instructions = windowInstructions(done); instructions && sum.instructions && instructions != sum.instructions)
        return false;
    if (done.options.mode == ProfileMode::sampled) return true;
    // An unattributed step has no split.
    uint64_t parts = done.unattributed.units;
    bool split = false;
    for (unsigned i = 0; i < target.columns.size(); ++i) {
        if (target.columns[i].kind != ColumnKind::cost) continue;
        split = true;
        parts += sum.values[i] - done.unattributed.values[i];
    }
    return !split || parts == sum.units;
}

// What the window really ran with, whatever engine was asked for. Empty when the machine doesn't count it.
const char* Profiler::ran(const Window& done) const {
    const auto instructions = windowInstructions(done);
    if (!target.compiled || !instructions) return "";
    return !done.compiled ? "interpreter" : done.compiled >= *instructions ? target.compiledName : "mixed";
}

std::string Profiler::columnName(const ProfileColumn& column) const {
    return std::string(column.name) + (column.kind == ColumnKind::cost ? "_cycles" : "");
}

std::string Profiler::columnValue(const ProfileColumn& column, uint64_t value) const {
    return column.kind == ColumnKind::cost ? cyclesText(value) : std::to_string(value);
}

std::string Profiler::costs(const Row& row) const {
    std::string text = "\"cycles\":" + cyclesText(row.units);
    if (row.instructions) text += ",\"instructions\":" + std::to_string(*row.instructions);
    for (unsigned i = 0; i < target.columns.size(); ++i)
        text += ",\"" + columnName(target.columns[i]) + "\":" + columnValue(target.columns[i], row.values[i]);
    return text;
}

void Profiler::writeJson(std::ostream& out) const {
    if (!last) return;
    const auto& done = *last;
    const bool sampled = done.options.mode == ProfileMode::sampled;
    const auto flag = [](bool on) { return on ? "true" : "false"; };
    const auto instructionField = [](const char* name, const std::optional<uint64_t>& value) {
        return value ? std::string(",\"") + name + "\":" + std::to_string(*value) : std::string();
    };
    const auto moment = [&](const Moment& at) {
        return "\"cycle\":" + cyclesText(at.units) + ",\"ns\":" + std::to_string(at.ns) +
               instructionField("instruction", at.instructions);
    };
    const auto placeFields = [&](const ProfilePlace& place) {
        auto text = "\"pc\":\"" + hex(place.pc) + '"';
        if (place.modified) text += ",\"modified_pc\":\"" + hex(*place.modified) + '"';
        if (place.physical) text += ",\"physical\":\"" + hex(*place.physical) + '"';
        if (place.isa != Isa::none) text += std::string(",\"isa\":\"") + isaName(place.isa) + '"';
        return text + ",\"space\":" + std::to_string(place.space) + ",\"privileged\":" + flag(place.privileged);
    };
    const auto build = buildId();
    out << "{\"format\":\"frond-profile\",\"schema\":" << profileSchema << ",\n\"window\":" << done.id
        << ",\"label\":" << quoted(done.options.label) << ",\"machine\":" << quoted(target.machine) << ",\"cpu\":"
        << quoted(target.cpu) << ",\"engine_requested\":" << quoted(target.engine);
    if (const std::string engine = ran(done); !engine.empty())
        out << ",\"engine_ran\":" << quoted(engine) << ",\"compiled_instructions\":" << done.compiled;
    if (!target.timing.empty()) out << ",\"timing\":" << quoted(target.timing);
    if (!build.empty()) out << ",\"build\":\"" << build << '"';
    out << ",\"clock_hz\":" << done.clockHz << ",\"clock_changed\":" << flag(done.clockChanged) << ",\"mode\":\""
        << modeName(done.options.mode) << "\",\"rows_estimate\":" << flag(sampled) << ",\"totals_estimate\":"
        << flag(target.estimatedTotals) << ",\"instruction_unit\":" << quoted(target.instructionUnit);
    if (sampled)
        out << ",\"interval_cycles\":" << done.options.interval << ",\"samples\":" << done.samples;
    out << ",\n\"start\":{" << moment(done.start) << "},\"end\":{" << moment(done.end) << "},\n\"cycles\":"
        << cyclesText(done.end.units - done.start.units) << ",\"ns\":" << done.end.ns - done.start.ns
        << instructionField("instructions", windowInstructions(done)) << ",\"wall_ns\":" << done.wallNs;
    if (done.cpu.guestThread) out << ",\"guest_thread_cpu_ns\":" << *done.cpu.guestThread;
    if (done.cpu.process) out << ",\"process_cpu_ns\":" << *done.cpu.process;
    if (!done.cpu.threads.empty()) {
        // Threads that share a name are added up.
        std::map<std::string, uint64_t> names;
        for (const auto& thread : done.cpu.threads) names[thread.name] += thread.ns;
        out << ",\n\"thread_cpu_ns\":{";
        const char* comma = "";
        for (const auto& [name, ns] : names) {
            out << comma << quoted(name) << ':' << ns;
            comma = ",";
        }
        out << '}';
    }
    if (const auto agrees = balanced(done)) out << ",\"balanced\":" << flag(*agrees);
    if (done.endedBy) out << ",\"ended_by\":" << quoted(done.endedBy);
    if (target.deferred)
        out << ",\n\"deferred\":{\"in_cycles\":" << cyclesText(done.deferredIn) << ",\"out_cycles\":"
            << cyclesText(done.deferredOut) << ",\"unattributed_cycles\":" << cyclesText(done.settled) << '}';
    for (const auto kind : {ColumnKind::count, ColumnKind::cost, ColumnKind::work}) {
        out << (kind == ColumnKind::count ? ",\n\"columns\":{\"counts\":[" : kind == ColumnKind::cost ? "],\"charged\":[" : "],\"work\":[");
        const char* comma = "";
        for (const auto& column : target.columns) {
            if (column.kind != kind) continue;
            out << comma << '"' << columnName(column) << '"';
            comma = ",";
        }
    }
    out << "]}";
    for (const bool host : {false, true}) {
        if (target.counters.empty()) break;
        out << (host ? ",\"host_counters\":{" : ",\n\"counters\":{");
        const char* comma = "";
        for (size_t i = 0; i < target.counters.size(); ++i) {
            if (target.counters[i].host != host) continue;
            out << comma << '"' << target.counters[i].name << "\":" << done.counters[i];
            comma = ",";
        }
        out << '}';
    }
    out << ",\n\"waiting\":{";
    for (size_t i = 0; i < done.waits.size(); ++i) {
        const bool first = !i || i == target.waits.size();
        if (i && first) out << "},\n\"hosted\":{";
        out << (first ? "" : ",") << '"' << waitName(i) << "_cycles\":" << cyclesText(done.waits[i]);
        if (sampled) out << ",\"" << waitName(i) << "_samples\":" << done.waitSamples[i];
    }
    out << '}';
    if (sampled) {
        out << ",\n\"running\":{\"cycles\":" << cyclesText(done.running.units)
            << instructionField("instructions", done.running.instructions) << "},\"unattributed_samples\":"
            << done.unattributed.samples;
    } else {
        out << ",\n\"running\":{" << costs(total(done)) << "},\n\"interrupt_entry\":{" << costs(done.interrupt)
            << "},\n\"unattributed\":{" << costs(done.unattributed) << '}';
        if (done.options.mode == ProfileMode::ranges) out << ",\n\"outside_ranges\":{" << costs(done.outside) << '}';
    }

    std::map<uint32_t, Row> spaces;
    std::vector<Row> ranges(done.ranges.size());
    for (const auto& row : done.rows) {
        spaces[row.place.space].add(row);
        if (row.range >= 0) ranges[size_t(row.range)].add(row);
    }
    const auto measured = [&](const Row& row) {
        return sampled ? "\"samples\":" + std::to_string(row.samples) : costs(row);
    };
    out << ",\n\"spaces\":[";
    bool first = true;
    for (const auto& [space, row] : spaces) {
        out << (first ? "\n" : ",\n") << "{\"space\":" << space;
        if (const auto found = done.spaces.find(space); found != done.spaces.end())
            for (const auto& [name, value] : found->second) out << ',' << quoted(name) << ':' << quoted(value);
        out << ',' << measured(row) << '}';
        first = false;
    }
    out << "],\n\"ranges\":[";
    for (size_t i = 0; i < done.ranges.size(); ++i) {
        const auto& record = done.ranges[i];
        const auto& range = record.range;
        out << (i ? ",\n" : "\n") << "{\"range\":" << i << ",\"kind\":\"" << (range.jit ? "jit" : "named") << '"';
        if (range.jit) out << ",\"tag\":" << range.tag << ",\"generation\":" << range.generation;
        else out << ",\"name\":" << quoted(range.name);
        out << ",\"start\":\"" << hex(range.start) << "\",\"length\":" << range.length;
        if (range.space != anySpace) out << ",\"space\":" << range.space;
        out << ",\"added_cycle\":" << cyclesText(range.added);
        if (record.retired) out << ",\"retired_cycle\":" << cyclesText(*record.retired);
        out << ',' << measured(ranges[i]) << '}';
    }
    out << "],\n\"top\":[";
    std::vector<const Row*> top;
    for (const auto& row : done.rows) top.push_back(&row);
    const auto shown = std::min<size_t>(top.size(), 100);
    const auto order = [](const Row* row) {
        const auto& place = row->place;
        return std::tuple(place.space, place.pc, place.isa, place.privileged, place.physical, row->range);
    };
    std::partial_sort(top.begin(), top.begin() + std::ptrdiff_t(shown), top.end(), [&](const Row* a, const Row* b) {
        const auto left = sampled ? a->samples : a->units, right = sampled ? b->samples : b->units;
        return left != right ? left > right : order(a) < order(b);
    });
    for (size_t i = 0; i < shown; ++i) {
        const auto& row = *top[i];
        out << (i ? ",\n" : "\n") << '{' << placeFields(row.place);
        if (row.range >= 0) out << ",\"range\":" << row.range;
        out << ',' << measured(row) << '}';
    }
    out << "],\n\"events\":[";
    first = true;
    for (const auto& event : done.events) {
        out << (first ? "\n" : ",\n") << "{\"sequence\":" << event.sequence << ',' << moment(event.at);
        if (event.text) out << ",\"kind\":\"log\",\"text\":" << quoted(event.message);
        else out << ",\"kind\":\"marker\",\"id\":" << event.id << ",\"value\":" << event.value;
        out << '}';
        first = false;
    }
    out << "],\n\"lost\":{\"events\":" << done.lostEvents << ",\"samples\":" << done.lostSamples << ",\"ranges\":"
        << done.lostRanges << "}}\n";
}

void Profiler::writeCsv(std::ostream& out) const {
    if (!last) return;
    const auto& done = *last;
    const bool sampled = done.options.mode == ProfileMode::sampled;
    enum Field : unsigned {
        name, cycle, ns, instruction, pc, modified, physical, isa, space, slot, privileged, range, tag, generation,
        id, value, samples, cycles, instructions, fieldCount
    };
    out << "schema,kind,window,label,name,cycle,ns,instruction,pc,modified_pc,physical,isa,space,address_slot,privileged,"
           "range,tag,generation,id,value,samples,cycles,instructions";
    for (const auto& column : target.columns) out << ',' << columnName(column);
    out << '\n';
    const auto label = csvText(done.options.label);
    std::array<std::string, fieldCount> fields;  // Of the next line, all blank after it
    const auto line = [&](const char* kind, const Row* values = nullptr) {
        out << profileSchema << ',' << kind << ',' << done.id << ',' << label;
        for (auto& field : fields) {
            out << ',' << field;
            field.clear();
        }
        for (unsigned i = 0; i < target.columns.size(); ++i) {
            out << ',';
            if (values) out << columnValue(target.columns[i], values->values[i]);
        }
        out << '\n';
    };
    const auto named = [&](const std::string& text) { fields[name] = text.empty() ? "" : csvText(text); };
    const auto optional = [](const std::optional<uint64_t>& number) { return number ? std::to_string(*number) : std::string(); };
    const auto at = [&](const Moment& moment) {
        fields[cycle] = cyclesText(moment.units);
        fields[ns] = std::to_string(moment.ns);
        fields[instruction] = optional(moment.instructions);
    };
    const auto place = [&](const ProfilePlace& where, int32_t in) {
        fields[pc] = hex(where.pc);
        if (where.modified) fields[modified] = hex(*where.modified);
        if (where.physical) fields[physical] = hex(*where.physical);
        fields[isa] = isaName(where.isa);
        fields[space] = std::to_string(where.space);
        if (target.slotShift && (where.pc >> target.slotShift) <= target.slotCount)
            fields[slot] = std::to_string(where.pc >> target.slotShift);
        fields[privileged] = where.privileged ? "1" : "0";
        if (in < 0) return;
        const auto& found = done.ranges[size_t(in)].range;
        named(found.name);
        fields[range] = std::to_string(in);
        if (found.jit) {
            fields[tag] = std::to_string(found.tag);
            fields[generation] = std::to_string(found.generation);
        }
    };
    const auto whole = [&](const char* kind, const Row& row) {
        if (sampled) {
            fields[samples] = std::to_string(row.samples);
            line(kind);
        } else {
            fields[cycles] = cyclesText(row.units);
            fields[instructions] = optional(row.instructions);
            line(kind, &row);
        }
    };

    // The window's own totals come from the machine's counters.
    named(modeName(done.options.mode));
    at(done.start);
    if (sampled) fields[samples] = std::to_string(done.samples);
    fields[cycles] = cyclesText(done.end.units - done.start.units);
    fields[instructions] = optional(windowInstructions(done));
    line("window");
    for (size_t i = 0; i < done.waits.size(); ++i) {
        named(waitName(i));
        if (sampled) fields[samples] = std::to_string(done.waitSamples[i]);
        fields[cycles] = cyclesText(done.waits[i]);
        line(i < target.waits.size() ? "waiting" : "hosted");
    }
    for (size_t i = 0; i < target.counters.size(); ++i) {
        named(target.counters[i].name);
        fields[value] = std::to_string(done.counters[i]);
        line(target.counters[i].host ? "host_counter" : "counter");
    }
    if (target.deferred) {
        for (const auto& [text, units] : {std::pair("in", done.deferredIn), {"out", done.deferredOut}, {"unattributed", done.settled}}) {
            named(text);
            fields[cycles] = cyclesText(units);
            line("deferred");
        }
    }
    for (const auto& [number, description] : done.spaces) {
        for (const auto& [text, content] : description) {
            named(text + '=' + content);
            fields[space] = std::to_string(number);
            line("space");
        }
    }
    if (!sampled) whole("interrupt", done.interrupt);
    if (done.options.mode == ProfileMode::ranges) whole("outside", done.outside);
    whole("unattributed", done.unattributed);
    for (const auto& row : done.rows) {
        place(row.place, row.range);
        whole("pc", row);
    }
    for (const auto& event : done.events) {
        named(event.message);
        at(event.at);
        if (!event.text) {
            fields[id] = std::to_string(event.id);
            fields[value] = std::to_string(event.value);
        }
        line(event.text ? "log" : "marker");
    }
    for (const auto& sample : done.hits) {
        if (sample.wait >= 0) named(waitName(size_t(sample.wait)));
        else place(sample.place, sample.range);
        fields[cycle] = cyclesText(sample.units);
        fields[ns] = std::to_string(sample.ns);
        fields[samples] = std::to_string(sample.weight);
        line("sample");
    }
}

void Profiler::windowLine(std::ostream& file, bool header) const {
    const auto& done = *last;
    const auto optional = [](const std::optional<uint64_t>& number) { return number ? std::to_string(*number) : std::string(); };
    if (header)
        file << "schema,window,label,machine,engine_requested,engine_ran,clock_hz,clock_changed,build,mode,rows_estimate,"
                "totals_estimate,start_cycle,end_cycle,start_ns,end_ns,cycles,instructions,instruction_unit,wall_ns,"
                "guest_thread_cpu_ns,balanced,process_cpu_ns\n";
    const auto agrees = balanced(done);
    file << profileSchema << ',' << done.id << ',' << csvText(done.options.label) << ',' << csvText(target.machine) << ','
         << target.engine << ',' << ran(done) << ',' << done.clockHz << ',' << done.clockChanged << ',' << buildId() << ','
         << modeName(done.options.mode) << ',' << (done.options.mode == ProfileMode::sampled) << ','
         << target.estimatedTotals << ',' << cyclesText(done.start.units) << ',' << cyclesText(done.end.units) << ','
         << done.start.ns << ',' << done.end.ns << ',' << cyclesText(done.end.units - done.start.units) << ','
         << optional(windowInstructions(done)) << ',' << target.instructionUnit << ',' << done.wallNs << ','
         << optional(done.cpu.guestThread) << ',' << (agrees ? *agrees ? "1" : "0" : "") << ',' << optional(done.cpu.process) << '\n';
}

bool Profiler::save(const std::string& prefix, std::string& error) const {
    if (!last) {
        error = "No profile window has finished.";
        return false;
    }
    for (const bool json : {true, false}) {
        const auto path = prefix + (json ? ".json" : ".csv");
        std::ofstream file(path, std::ios::trunc);
        if (json) writeJson(file);
        else writeCsv(file);
        file.flush();
        if (!file) {
            error = "Can't write " + path + '.';
            return false;
        }
    }
    return true;
}

std::string Profiler::state() const {
    std::ostringstream text;
    text << "state=" << (running() ? "running" : armed ? "waiting" : "stopped") << " windows=" << windows
         << " cycle=" << cyclesText(now()) << " live_ranges=" << jit.size() << " named_ranges=" << named.size()
         << " next_event=" << nextEvent;
    if (window) text << " mode=" << modeName(window->options.mode) << " window=" << window->id << " window_cycles="
                     << cyclesText(now() - window->start.units) << " rows=" << window->rows.size() << " samples=" << window->samples;
    if (last) {
        text << " last=" << last->id << " last_cycles=" << cyclesText(last->end.units - last->start.units);
        if (const auto instructions = windowInstructions(*last)) text << " last_instructions=" << *instructions;
        if (const auto agrees = balanced(*last)) text << " balanced=" << *agrees;
    }
    if (!outputError.empty()) text << " error=" << quoted(outputError);
    return text.str();
}

std::optional<uint64_t> Profiler::lastMarker(uint32_t id) const {
    for (auto event = eventList.rbegin(); event != eventList.rend(); ++event)
        if (!event->text && event->id == id) return event->sequence;
    return {};
}

std::string Profiler::events(uint64_t from) const {
    constexpr size_t limit = 12000;
    std::string lines;
    uint64_t next = from;
    for (const auto& event : eventList) {
        if (event.sequence < from) continue;
        auto line = std::to_string(event.sequence) + ' ' + cyclesText(event.at.units) + ' ' +
                    (event.text ? "log " + escaped(event.message)
                                : "marker " + std::to_string(event.id) + ' ' + std::to_string(event.value)) + '\n';
        if (!lines.empty() && lines.size() + line.size() > limit) break;
        lines += line;
        next = event.sequence + 1;
    }
    const uint64_t oldest = eventList.empty() ? nextEvent : eventList.front().sequence;
    return "next=" + std::to_string(next) + " more=" + (next < nextEvent && !lines.empty() ? "1" : "0") + " lost=" +
           std::to_string(oldest > from ? oldest - from : 0) + '\n' + lines;
}

Profiler::Reply Profiler::command(const std::string& name, const std::string& argument) {
    std::vector<std::string> words;
    std::istringstream input(argument);
    for (std::string word; words.size() < 64 && input >> word;) words.push_back(word);
    const auto reply = [&](Status status) -> Reply {
        switch (status) {
            case Status::ok: return {true, name, state()};
            case Status::busy: return {false, "busy", "A profile is already running."};
            case Status::stopped: return {false, "stopped", "No profile is running."};
            case Status::limit: return {false, "limit", "Too many ranges."};
            default: return {false, "argument", "Check the command's values."};
        }
    };
    if (name == "profile-state") return {true, name, state()};
    if (name == "profile-window") {
        if (!last) return {false, "stopped", "No profile window has finished."};
        std::ostringstream line;
        windowLine(line, true);
        return {true, name, line.str()};
    }
    if (name == "profile-start") {
        ProfileOptions next;
        uint64_t value;
        for (const auto& word : words) {
            const auto equals = word.find('=');
            const auto key = word.substr(0, equals), text = equals == word.npos ? "" : word.substr(equals + 1);
            if (key == "label" && !text.empty()) next.label = text;
            else if (key == "mode" && parseMode(text, next.mode)) continue;
            else if (key == "interval" && number(text, value)) next.interval = value;
            else if (key == "length" && number(text, value)) next.length = value;
            else if (key == "repeat" && number(text, value)) next.repeat = value;
            else if (key == "start" && parseTrigger(text, next.start, target.thumb)) continue;
            else if (key == "stop" && parseTrigger(text, next.stop, target.thumb)) continue;
            else return {false, "argument", "Unknown profile setting " + word + '.'};
        }
        if (target.totalsOnly && (next.start.kind == ProfileTrigger::Kind::pc || next.stop.kind == ProfileTrigger::Kind::pc))
            return {false, "unsupported", "A PC trigger needs the Exact engine on this machine."};
        return reply(start(std::move(next)));
    }
    if (name == "profile-stop") {
        const bool waiting = armed && !running();
        disarm();
        const auto status = waiting ? Status::ok : stop(false);
        std::string error;
        // A path saves the last window too when it ended by itself.
        if (!argument.empty() && (status == Status::ok || last)) {
            if (!save(argument, error)) return {false, "file", error};
            return reply(Status::ok);
        }
        return reply(status);
    }
    if (name == "profile-lap") return reply(lap(argument, false));
    if (name == "profile-range") {
        if (words.size() == 1 && words[0] == "clear") {
            clearNamed();
            return reply(Status::ok);
        }
        uint64_t start, length, space = anySpace;
        if (words.size() < 4 || words.size() > 5 || words[0] != "add" || !number(words[2], start, UINT32_MAX, true) ||
            !number(words[3], length, UINT32_MAX) || (words.size() == 5 && !number(words[4], space, UINT32_MAX - 1)))
            return {false, "argument", "Use add NAME START LENGTH [SPACE] or clear."};
        return reply(addNamed(words[1], uint32_t(start), uint32_t(length), uint32_t(space)));
    }
    if (name == "guest-log") {
        uint64_t from = 0;
        if (words.size() > 1 || (words.size() == 1 && !number(words[0], from)))
            return {false, "argument", "Use the next number from the last reply."};
        return {true, name, events(from)};
    }
    return {false, "unsupported", "Unknown profile command."};
}

}  // namespace frondTools
