#include "TimedInput.h"

#include <algorithm>
#include <sstream>
#include <utility>

#include "ToolText.h"

namespace frondTools {

bool TimedInput::parse(const std::string& argument, Start& start, std::string& file, std::string& error) {
    start = {};
    std::istringstream words(argument);
    std::string when;
    words >> when;
    bool ok = true;
    if (when.rfind("marker:", 0) == 0) {
        auto text = when.substr(7);
        uint64_t value = 0;
        start.kind = Start::Kind::marker;
        if (const auto hit = text.find('#'); hit != text.npos) {
            ok = number(text.substr(hit + 1), start.hit) && start.hit;
            text.resize(hit);
        }
        ok = ok && number(text, value, UINT32_MAX);
        start.marker = uint32_t(value);
    } else if (when.rfind("cycle:", 0) == 0) {
        start.kind = Start::Kind::cycle;
        ok = number(when.substr(6), start.cycle, UINT64_MAX / 4);
    } else if (!when.empty() && when[0] == '+') {
        ok = number(when.substr(1), start.cycle, UINT64_MAX / 4);
    } else ok = when == "now";
    std::getline(words >> std::ws, file);
    for (const auto& [text, cycles] : {std::pair<std::string, bool>{"unit=cycles ", true}, {"unit=ms ", false}})
        if (file.rfind(text, 0) == 0) {
            start.cycles = cycles;
            file.erase(0, text.size());
            break;
        }
    if (ok && !file.empty()) return true;
    error = "Use now, +CYCLES, cycle:N or marker:ID[#HIT], then unit=cycles if the times are cycles, then a replay file.";
    return false;
}

bool TimedInput::arm(const Start& wanted, std::vector<Event> list, std::string& error) {
    const auto now = profiler->cycles();
    error.clear();
    if (pending()) error = "Input " + std::to_string(id) + " hasn't finished.";
    else if (list.empty() || list.size() > maxEvents) error = "Use 1 to " + std::to_string(maxEvents) + " events.";
    else if (wanted.kind == Start::Kind::cycle && wanted.cycle < now) error = "That cycle has passed. It is " + std::to_string(now) + " now.";
    else if (list.back().at > UINT64_MAX / 4 / (wanted.cycles ? 1 : clockHz)) error = "An event is too late.";
    if (!error.empty()) return false;
    events = std::move(list);
    delivered.clear();
    next = 0;
    start = wanted;
    start.seen = 0;
    based = false;
    id = ++lastId;
    if (start.kind != Start::Kind::marker) begin(start.kind == Start::Kind::now ? now + start.cycle : start.cycle);
    return true;
}

void TimedInput::begin(uint64_t cycle) {
    base = cycle;
    based = true;
    if (changedCall) changedCall(changedContext);
}

void TimedInput::marker(uint32_t marker) {
    if (!pending() || based || start.marker != marker || ++start.seen != start.hit) return;
    begin(profiler->cycles());
}

uint64_t TimedInput::requested(size_t index) const {
    const auto at = events[index].at;
    return base + (start.cycles ? at : at / 1000 * clockHz + at % 1000 * clockHz / 1000);
}

const TimedInput::Event* TimedInput::due() {
    const auto now = profiler->cycles();
    if (now < nextCycle()) return nullptr;
    delivered.push_back(now);
    return &events[next++];
}

Profiler::Reply TimedInput::state(const std::string& argument) const {
    uint64_t from = 0;
    if (!argument.empty() && !number(argument, from)) return {false, "argument", "Use an event's number."};
    if (events.empty()) return {true, "none", {}};
    const char* name = !pending() ? "finished" : based ? "running" : "armed";
    std::ostringstream text, lines;
    size_t index = size_t(std::min<uint64_t>(from, events.size()));
    for (; index < events.size() && lines.tellp() < 12000; ++index) {
        const auto& event = events[index];
        lines << index << " requested_cycle=";
        if (based) lines << requested(index);
        lines << " delivered_cycle=";
        if (index < next) lines << delivered[index] << " late_cycles=" << delivered[index] - requested(index);
        if (event.kind == Event::Kind::marker) lines << " marker " << event.id << ' ' << event.value;
        else if (event.kind == Event::Kind::key) lines << (event.down ? " key-down " : " key-up ") << event.id;
        else if (event.down) lines << " pen-down " << event.x << ' ' << event.y;
        else lines << " pen-up";
        lines << '\n';
    }
    text << "input=" << id << " state=" << name;
    if (start.kind == Start::Kind::marker) text << " marker=" << start.marker << " hit=" << start.hit;
    if (based) text << " start_cycle=" << base;
    text << " events=" << events.size() << " delivered=" << next << " next=" << index << '\n' << lines.str();
    return {true, name, text.str()};
}

void TimedInput::restore(const TimedInput& saved) {
    const auto last = lastId;
    const auto context = changedContext;
    const auto call = changedCall;
    *this = saved;
    lastId = last;
    setChanged(context, call);
}

}  // namespace frondTools
