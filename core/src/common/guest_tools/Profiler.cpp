#include "Profiler.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <limits>
#include <numeric>
#include <sstream>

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

std::optional<uint64_t> cpuNow() {
#ifndef _WIN32
    timespec time{};
    if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time)) return uint64_t(time.tv_sec) * 1000000000 + uint64_t(time.tv_nsec);
#endif
    return {};
}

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

// Guest text can hold any byte: one above 0x7f is written as its Latin-1 character.
std::string escaped(const std::string& text) {
    std::string out;
    for (const char value : text) {
        const auto byte = uint8_t(value);
        if (byte == '"' || byte == '\\') (out += '\\') += value;
        else if (byte == '\n') out += "\\n";
        else if (byte == '\r') out += "\\r";
        else if (byte == '\t') out += "\\t";
        else if (byte < 0x20 || byte > 0x7e) {
            char code[8];
            std::snprintf(code, sizeof(code), "\\u%04x", byte);
            out += code;
        } else out += value;
    }
    return out;
}

std::string quoted(const std::string& text) { return '"' + escaped(text) + '"'; }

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

std::string hex(uint32_t value) {
    char text[12];
    std::snprintf(text, sizeof(text), "0x%08x", value);
    return text;
}

bool number(const std::string& text, uint64_t& value, uint64_t limit = UINT64_MAX, bool hexOnly = false) {
    std::string digits = text;
    unsigned base = hexOnly ? 16 : 10;
    if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) {
        digits.erase(0, 2);
        base = 16;
    }
    if (digits.empty() || digits.size() > 20) return false;
    uint64_t result = 0;
    for (const char digit : digits) {
        unsigned part;
        if (digit >= '0' && digit <= '9') part = unsigned(digit - '0');
        else if (digit >= 'a' && digit <= 'f') part = unsigned(digit - 'a') + 10;
        else if (digit >= 'A' && digit <= 'F') part = unsigned(digit - 'A') + 10;
        else return false;
        if (part >= base || result > (UINT64_MAX - part) / base) return false;
        result = result * base + part;
    }
    if (result > limit) return false;
    value = result;
    return true;
}

// marker:ID[#HIT] or pc:HEX[@SPACE][#HIT]
bool parseTrigger(std::string text, ProfileTrigger& trigger) {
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

const char* modeName(ProfileMode mode) {
    return mode == ProfileMode::every ? "every" : mode == ProfileMode::ranges ? "ranges" : "sampled";
}

uint32_t rowHash(uint32_t pc, uint32_t space, int32_t range, bool privileged) {
    uint64_t hash = (uint64_t(space) << 32 | pc) * 0x9e3779b97f4a7c15ull;
    hash ^= (uint64_t(uint32_t(range)) << 1 | privileged) * 0xc2b2ae3d27d4eb4full;
    return uint32_t(hash >> 32 ^ hash >> 15);
}

}  // namespace

void Profiler::Row::add(const ProfileSample& part) {
    units += part.units;
    instructions += part.instructions;
    for (unsigned i = 0; i < values.size(); ++i) values[i] += part.values[i];
}

void Profiler::Row::add(const Row& other) {
    samples += other.samples;
    units += other.units;
    instructions += other.instructions;
    for (unsigned i = 0; i < values.size(); ++i) values[i] += other.values[i];
}

uint64_t Profiler::nanoseconds(uint64_t units) const {
    const uint64_t second = target.clockHz * target.unitsPerCycle;
    return units / second * 1000000000 + units % second * 1000000000 / second;
}

uint64_t Profiler::milliseconds() const { return nanoseconds(now()) / 1000000; }

// Windows

Profiler::Status Profiler::start(ProfileOptions next) {
    if (running()) return Status::busy;
    if (next.label.size() > maxName || (next.mode == ProfileMode::sampled && next.interval < minInterval) ||
        next.interval > UINT32_MAX || next.length > UINT64_MAX / 4 / target.unitsPerCycle || !next.repeat)
        return Status::argument;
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
    finish(now(), retired());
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
    if (window && (window->options.mode != ProfileMode::sampled || window->options.stop.kind == ProfileTrigger::Kind::pc))
        return true;
    if (beginPending && (options.mode != ProfileMode::sampled || options.stop.kind == ProfileTrigger::Kind::pc)) return true;
    return armed && options.start.kind == ProfileTrigger::Kind::pc;
}

void Profiler::prepare() {
    if (beginPending && !window) {
        beginPending = false;
        begin(now(), retired());
    }
}

void Profiler::begin(uint64_t units, uint64_t instructions) {
    armed = false;
    window.emplace();
    auto& next = *window;
    next.id = ++windows;
    next.options = options;
    next.options.stop.seen = 0;
    next.start = units;
    next.startInstructions = instructions;
    next.firstEvent = pendingEvent;
    next.index.assign(4096, 0);
    next.waits.assign(target.waits.size(), 0);
    next.waitSamples.assign(target.waits.size(), 0);
    next.nextSample = units + options.interval * target.unitsPerCycle;
    found.valid = false;
    for (auto& [key, range] : jit) range.record = -1;
    for (auto& [key, range] : named) {
        range.record = int32_t(next.ranges.size());
        next.ranges.push_back({range, {}});
    }
    next.thread = std::this_thread::get_id();
    next.cpuStart = cpuNow();
    next.wallStart = wallNow();
}

void Profiler::finish(uint64_t units, uint64_t instructions) {
    auto& done = *window;
    done.wallNs = wallNow() - done.wallStart;
    // A thread clock only compares with itself.
    if (const auto cpu = cpuNow(); cpu && done.cpuStart && done.thread == std::this_thread::get_id()) done.cpuNs = *cpu - *done.cpuStart;
    done.end = units;
    done.endInstructions = instructions;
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
    appendWindowLine(output + "-windows.csv");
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

Profiler::Row* Profiler::row(uint32_t pc, uint32_t space, bool privileged, int32_t range) {
    auto& rows = window->rows;
    auto& index = window->index;
    const auto slot = [&](uint32_t rowPc, uint32_t rowSpace, bool rowPrivileged, int32_t rowRange) {
        size_t at = rowHash(rowPc, rowSpace, rowRange, rowPrivileged) & (index.size() - 1);
        while (index[at]) {
            const auto& row = rows[index[at] - 1];
            if (row.pc == rowPc && row.space == rowSpace && row.range == rowRange && row.privileged == rowPrivileged) break;
            at = (at + 1) & (index.size() - 1);
        }
        return at;
    };
    size_t at = slot(pc, space, privileged, range);
    if (index[at]) return &rows[index[at] - 1];
    if (rows.size() >= maxRows) return nullptr;
    if (2 * (rows.size() + 1) > index.size()) {
        index.assign(index.size() * 2, 0);
        for (size_t i = 0; i < rows.size(); ++i)
            index[slot(rows[i].pc, rows[i].space, rows[i].privileged, rows[i].range)] = uint32_t(i + 1);
        at = slot(pc, space, privileged, range);
    }
    Row next;
    next.pc = pc;
    next.space = space;
    next.privileged = privileged;
    next.range = range;
    next.hasPhysical = target.physical && target.physical(target.context, pc, next.physical);
    rows.push_back(next);
    index[at] = uint32_t(rows.size());
    return &rows.back();
}

// Markers and log text

void Profiler::pushEvent(Event event) {
    event.sequence = nextEvent++;
    event.units = now();
    event.instructions = retired();
    eventText += event.message.size();
    eventList.push_back(std::move(event));
    while (eventList.size() > maxEvents || eventText > maxEventText) {
        eventText -= eventList.front().message.size();
        eventList.pop_front();
        ++lostEvents;
    }
}

void Profiler::marker(uint32_t id, uint32_t value) {
    Event event;
    event.id = id;
    event.value = value;
    const auto sequence = nextEvent;
    pushEvent(std::move(event));
    using Kind = ProfileTrigger::Kind;
    if (window && !finishPending) {
        if (!hit(window->options.stop, Kind::marker, id, anySpace)) return;
        finishPending = true;
        // One marker can end a window and start the next.
        if (options.start.kind != Kind::marker || options.start.value != id || options.start.hit != 1 || repeatsLeft < 2) return;
        --repeatsLeft;
        beginPending = true;
        pendingEvent = sequence;
    } else if (armed && hit(options.start, Kind::marker, id, anySpace)) {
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

bool Profiler::hit(ProfileTrigger& trigger, ProfileTrigger::Kind kind, uint32_t value, uint32_t space) {
    return trigger.kind == kind && trigger.value == value && (trigger.space == anySpace || trigger.space == space) &&
           ++trigger.seen == trigger.hit;
}

uint64_t Profiler::unitsToSample() const {
    if (!window) return UINT64_MAX;
    uint64_t end = UINT64_MAX;
    if (window->options.mode == ProfileMode::sampled) end = window->nextSample;
    if (window->options.length) end = std::min(end, window->start + window->options.length * target.unitsPerCycle);
    const auto at = now();
    return end == UINT64_MAX ? end : end > at ? end - at : 1;
}

void Profiler::beginStep(uint32_t pc, uint32_t space, bool executed, uint64_t units, uint64_t instructions) {
    if (!executed) return;
    if (window && hit(window->options.stop, ProfileTrigger::Kind::pc, pc, space)) finish(units, instructions);
    if (!window && armed && hit(options.start, ProfileTrigger::Kind::pc, pc, space)) {
        pendingEvent = nextEvent;
        begin(units, instructions);
    }
}

void Profiler::add(const ProfileSample& part) {
    if (!window) return;
    if (window->options.mode == ProfileMode::sampled) {
        window->runningUnits += part.units;
        window->runningInstructions += part.instructions;
        return;
    }
    const auto range = resolve(part.pc, part.space);
    if (range < 0 && window->options.mode == ProfileMode::ranges) {
        window->outside.add(part);
        return;
    }
    if (auto* at = row(part.pc, part.space, part.privileged, range)) at->add(part);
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

void Profiler::addWait(unsigned wait, uint64_t units) {
    if (window) window->waits[wait] += units;
}

bool Profiler::sampleDue() const {
    return window && window->options.mode == ProfileMode::sampled && now() >= window->nextSample;
}

void Profiler::sample(uint32_t pc, uint32_t space, bool privileged, int wait) {
    const uint64_t step = window->options.interval * target.unitsPerCycle, at = now();
    // A step longer than the interval counts for every sample point it passed.
    const uint64_t weight = (at - window->nextSample) / step + 1;
    window->nextSample += weight * step;
    window->samples += weight;
    Hit next;
    next.units = at;
    next.weight = uint32_t(std::min<uint64_t>(weight, UINT32_MAX));
    if (wait >= 0) {
        next.wait = int16_t(wait);
        window->waitSamples[size_t(wait)] += weight;
    } else {
        next.pc = pc;
        next.space = space;
        next.privileged = privileged;
        next.range = resolve(pc, space);
        if (auto* found = row(pc, space, privileged, next.range)) found->samples += weight;
        else window->unattributed.samples += weight;
    }
    if (window->hits.size() < maxSamples) window->hits.push_back(next);
    else ++window->lostSamples;
}

void Profiler::endStep() {
    if (!window) return;
    const auto& limit = window->options.length;
    if (finishPending || (limit && now() - window->start >= limit * target.unitsPerCycle)) finish(now(), retired());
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
    Row sum;
    for (const auto& row : done.rows) sum.add(row);
    for (const auto* row : {&done.outside, &done.interrupt, &done.unattributed}) sum.add(*row);
    return sum;
}

bool Profiler::balanced(const Window& done) const {
    const auto waits = std::accumulate(done.waits.begin(), done.waits.end(), uint64_t{});
    if (done.options.mode == ProfileMode::sampled)
        return done.runningUnits + waits == done.end - done.start &&
               done.runningInstructions == done.endInstructions - done.startInstructions;
    // An unattributed step has no split.
    const auto sum = total(done);
    uint64_t parts = done.unattributed.units;
    for (unsigned i = 0; i < target.columns.size(); ++i)
        if (target.columns[i].cost) parts += sum.values[i] - done.unattributed.values[i];
    return parts == sum.units && sum.units + waits == done.end - done.start &&
           sum.instructions == done.endInstructions - done.startInstructions;
}

std::string Profiler::costs(const Row& row) const {
    std::string text = "\"cycles\":" + cyclesText(row.units) + ",\"instructions\":" + std::to_string(row.instructions);
    for (unsigned i = 0; i < target.columns.size(); ++i) {
        const auto& column = target.columns[i];
        text += std::string(",\"") + column.name + (column.cost ? "_cycles\":" : "\":") +
                (column.cost ? cyclesText(row.values[i]) : std::to_string(row.values[i]));
    }
    return text;
}

void Profiler::writeJson(std::ostream& out) const {
    if (!last) return;
    const auto& done = *last;
    const bool sampled = done.options.mode == ProfileMode::sampled;
    const auto build = buildId();
    out << "{\"format\":\"frond-profile\",\"schema\":" << profileSchema << ",\n\"window\":" << done.id
        << ",\"label\":" << quoted(done.options.label) << ",\"machine\":" << quoted(target.machine) << ",\"cpu\":"
        << quoted(target.cpu) << ",\"engine\":" << quoted(target.engine);
    if (!build.empty()) out << ",\"build\":\"" << build << '"';
    out << ",\"clock_hz\":" << target.clockHz << ",\"mode\":\"" << modeName(done.options.mode) << "\",\"estimate\":"
        << (sampled ? "true" : "false");
    if (sampled)
        out << ",\"interval_cycles\":" << done.options.interval << ",\"samples\":" << done.samples;
    out << ",\n\"start\":{\"cycle\":" << cyclesText(done.start) << ",\"ns\":" << nanoseconds(done.start)
        << ",\"instruction\":" << done.startInstructions << "},\"end\":{\"cycle\":" << cyclesText(done.end) << ",\"ns\":"
        << nanoseconds(done.end) << ",\"instruction\":" << done.endInstructions << "},\n\"cycles\":"
        << cyclesText(done.end - done.start) << ",\"ns\":" << nanoseconds(done.end) - nanoseconds(done.start)
        << ",\"instructions\":" << done.endInstructions - done.startInstructions << ",\"wall_ns\":" << done.wallNs;
    if (done.cpuNs) out << ",\"guest_thread_cpu_ns\":" << *done.cpuNs;
    out << ",\"balanced\":" << (balanced(done) ? "true" : "false");
    out << ",\n\"waiting\":{";
    for (size_t i = 0; i < done.waits.size(); ++i) {
        out << (i ? "," : "") << '"' << target.waits[i] << "_cycles\":" << cyclesText(done.waits[i]);
        if (sampled) out << ",\"" << target.waits[i] << "_samples\":" << done.waitSamples[i];
    }
    out << '}';
    if (sampled) {
        out << ",\n\"running\":{\"cycles\":" << cyclesText(done.runningUnits) << ",\"instructions\":"
            << done.runningInstructions << "},\"unattributed_samples\":" << done.unattributed.samples;
    } else {
        out << ",\n\"running\":{" << costs(total(done)) << "},\n\"interrupt_entry\":{" << costs(done.interrupt)
            << "},\n\"unattributed\":{" << costs(done.unattributed) << '}';
        if (done.options.mode == ProfileMode::ranges) out << ",\n\"outside_ranges\":{" << costs(done.outside) << '}';
    }

    std::map<uint32_t, Row> spaces;
    std::vector<Row> ranges(done.ranges.size());
    for (const auto& row : done.rows) {
        spaces[row.space].add(row);
        if (row.range >= 0) ranges[size_t(row.range)].add(row);
    }
    const auto measured = [&](const Row& row) {
        return sampled ? "\"samples\":" + std::to_string(row.samples) : costs(row);
    };
    out << ",\n\"spaces\":[";
    bool first = true;
    for (const auto& [space, row] : spaces) {
        out << (first ? "\n" : ",\n") << "{\"space\":" << space << ',' << measured(row) << '}';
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
    std::partial_sort(top.begin(), top.begin() + std::ptrdiff_t(shown), top.end(), [&](const Row* a, const Row* b) {
        const auto left = sampled ? a->samples : a->units, right = sampled ? b->samples : b->units;
        return left != right ? left > right : std::pair(a->space, a->pc) < std::pair(b->space, b->pc);
    });
    for (size_t i = 0; i < shown; ++i) {
        const auto& row = *top[i];
        out << (i ? ",\n" : "\n") << "{\"pc\":\"" << hex(row.pc) << "\",\"space\":" << row.space << ",\"privileged\":"
            << (row.privileged ? "true" : "false");
        if (row.range >= 0) out << ",\"range\":" << row.range;
        out << ',' << measured(row) << '}';
    }
    out << "],\n\"events\":[";
    first = true;
    for (const auto& event : done.events) {
        out << (first ? "\n" : ",\n") << "{\"sequence\":" << event.sequence << ",\"cycle\":" << cyclesText(event.units)
            << ",\"ns\":" << nanoseconds(event.units) << ",\"instruction\":" << event.instructions;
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
    out << "schema,kind,window,label,name,cycle,ns,instruction,pc,physical,space,slot,privileged,range,tag,generation,"
           "id,value,samples,cycles,instructions";
    for (const auto& column : target.columns) out << ',' << column.name << (column.cost ? "_cycles" : "");
    out << '\n';
    const auto label = csvText(done.options.label);
    const auto lead = [&](const char* kind, const std::string& name) {
        out << profileSchema << ',' << kind << ',' << done.id << ',' << label << ',' << (name.empty() ? "" : csvText(name));
    };
    const auto blank = [&](unsigned count) { while (count--) out << ','; };
    const auto values = [&](const Row& row) {
        out << ',' << cyclesText(row.units) << ',' << row.instructions;
        for (unsigned i = 0; i < target.columns.size(); ++i)
            out << ',' << (target.columns[i].cost ? cyclesText(row.values[i]) : std::to_string(row.values[i]));
        out << '\n';
    };
    const auto noValues = [&] {
        blank(2 + unsigned(target.columns.size()));
        out << '\n';
    };
    const auto place = [&](uint32_t pc, bool hasPhysical, uint32_t physical, uint32_t space, bool privileged, int32_t range) {
        out << ',' << hex(pc) << ',' << (hasPhysical ? hex(physical) : "") << ',' << space << ',';
        if (target.slotShift && (pc >> target.slotShift) <= target.slotCount) out << (pc >> target.slotShift);
        out << ',' << privileged << ',';
        if (range < 0) {
            out << ",,";
        } else {
            const auto& at = done.ranges[size_t(range)].range;
            out << range << ',';
            if (at.jit) out << at.tag << ',' << at.generation;
            else out << ',';
        }
        out << ",,";
    };
    const auto rangeName = [&](int32_t range) { return range < 0 ? std::string() : done.ranges[size_t(range)].range.name; };
    const auto whole = [&](const char* kind, const std::string& name, const Row& row) {
        lead(kind, name);
        blank(13);
        out << ',';
        if (sampled) {
            out << row.samples;
            noValues();
        } else {
            values(row);
        }
    };

    // The window's own totals come from the machine's counters.
    lead("window", modeName(done.options.mode));
    out << ',' << cyclesText(done.start) << ',' << nanoseconds(done.start) << ',' << done.startInstructions;
    blank(10);
    out << ',';
    if (sampled) out << done.samples;
    out << ',' << cyclesText(done.end - done.start) << ',' << done.endInstructions - done.startInstructions;
    blank(unsigned(target.columns.size()));
    out << '\n';
    for (size_t i = 0; i < done.waits.size(); ++i) {
        lead("waiting", target.waits[i]);
        blank(13);
        out << ',';
        if (sampled) out << done.waitSamples[i];
        out << ',' << cyclesText(done.waits[i]) << ",0";
        blank(unsigned(target.columns.size()));
        out << '\n';
    }
    if (!sampled) whole("interrupt", "", done.interrupt);
    if (done.options.mode == ProfileMode::ranges) whole("outside", "", done.outside);
    whole("unattributed", "", done.unattributed);
    for (const auto& row : done.rows) {
        lead("pc", rangeName(row.range));
        blank(3);
        place(row.pc, row.hasPhysical, row.physical, row.space, row.privileged, row.range);
        out << ',';
        if (sampled) {
            out << row.samples;
            noValues();
        } else {
            values(row);
        }
    }
    for (const auto& event : done.events) {
        lead(event.text ? "log" : "marker", event.message);
        out << ',' << cyclesText(event.units) << ',' << nanoseconds(event.units) << ',' << event.instructions;
        blank(8);
        if (event.text) blank(2);
        else out << ',' << event.id << ',' << event.value;
        out << ',';
        noValues();
    }
    for (const auto& sample : done.hits) {
        lead("sample", sample.wait >= 0 ? target.waits[size_t(sample.wait)] : rangeName(sample.range));
        out << ',' << cyclesText(sample.units) << ',' << nanoseconds(sample.units) << ',';
        if (sample.wait >= 0) blank(10);
        else place(sample.pc, false, 0, sample.space, sample.privileged, sample.range);
        out << ',' << sample.weight;
        noValues();
    }
}

std::string Profiler::windowFields(const Window& done) const {
    return cyclesText(done.start) + ',' + cyclesText(done.end) + ',' + std::to_string(nanoseconds(done.start)) + ',' +
           std::to_string(nanoseconds(done.end)) + ',' + cyclesText(done.end - done.start) + ',' +
           std::to_string(done.endInstructions - done.startInstructions) + ',' + std::to_string(done.wallNs) + ',' +
           (done.cpuNs ? std::to_string(*done.cpuNs) : "") + ',' + (balanced(done) ? "1" : "0");
}

void Profiler::appendWindowLine(const std::string& path) const {
    std::ofstream file(path, last->id == 1 ? std::ios::trunc : std::ios::app);
    if (last->id == 1)
        file << "schema,window,label,machine,engine,clock_hz,build,mode,start_cycle,end_cycle,start_ns,end_ns,cycles,"
                "instructions,wall_ns,guest_thread_cpu_ns,balanced\n";
    file << profileSchema << ',' << last->id << ',' << csvText(last->options.label) << ',' << csvText(target.machine) << ','
         << target.engine << ',' << target.clockHz << ',' << buildId() << ',' << modeName(last->options.mode) << ','
         << windowFields(*last) << '\n';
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
                     << cyclesText(now() - window->start) << " rows=" << window->rows.size() << " samples=" << window->samples;
    if (last) text << " last=" << last->id << " last_cycles=" << cyclesText(last->end - last->start) << " last_instructions="
                   << last->endInstructions - last->startInstructions << " balanced=" << balanced(*last);
    if (!outputError.empty()) text << " error=" << quoted(outputError);
    return text.str();
}

std::string Profiler::events(uint64_t from) const {
    constexpr size_t limit = 12000;
    std::string lines;
    uint64_t next = from;
    for (const auto& event : eventList) {
        if (event.sequence < from) continue;
        auto line = std::to_string(event.sequence) + ' ' + cyclesText(event.units) + ' ' +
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
    if (name == "profile-start") {
        ProfileOptions next;
        uint64_t value;
        for (const auto& word : words) {
            const auto equals = word.find('=');
            const auto key = word.substr(0, equals), text = equals == word.npos ? "" : word.substr(equals + 1);
            if (key == "label" && !text.empty()) next.label = text;
            else if (key == "mode" && text == "every") next.mode = ProfileMode::every;
            else if (key == "mode" && text == "ranges") next.mode = ProfileMode::ranges;
            else if (key == "mode" && text == "sampled") next.mode = ProfileMode::sampled;
            else if (key == "interval" && number(text, value)) next.interval = value;
            else if (key == "length" && number(text, value)) next.length = value;
            else if (key == "repeat" && number(text, value)) next.repeat = value;
            else if (key == "start" && parseTrigger(text, next.start)) continue;
            else if (key == "stop" && parseTrigger(text, next.stop)) continue;
            else return {false, "argument", "Unknown profile setting " + word + '.'};
        }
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
