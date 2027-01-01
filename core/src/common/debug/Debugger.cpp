#include "Debugger.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>

#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "PosixCompat.h"
#endif

namespace Debug {
namespace {
constexpr size_t maxBreakpoints = 64, maxWatchpoints = 16, maxSpaceLimits = 64, maxRetries = 8;
constexpr uint32_t maxWatchSize = 4096;
constexpr size_t historyDefault = 32, historyPrinted = 1024, historyOnStop = 16;
constexpr unsigned maxHistoriesWritten = 32;
// Guest cycles an interrupted instruction's retry is waited for.
constexpr uint64_t retryCycles = 100'000'000;
constexpr unsigned pollSteps = 1024, idleWeight = 64;

template <typename... Args>
std::string format(const char* pattern, Args... args) {
    char text[192];
    std::snprintf(text, sizeof(text), pattern, args...);
    return text;
}

std::string_view word(std::string_view& text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    const auto result = text.substr(0, text.find(' '));
    text.remove_prefix(result.size());
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    return result;
}

bool wholeNumber(std::string_view text, uint32_t& value) {
    if (text.substr(0, 2) == "0x") text.remove_prefix(2);
    return Gdb::number(text, value) && text.empty();
}

std::string place(const Instruction& in) {
    const auto& late = in.passedOn;
    return format("event %03x at %08x, asid %02x, address %08x, cycle %" PRIu64 "\n", late.event ? late.event : in.event,
                  late.event ? late.pc : in.pc, in.addressSpace, late.event ? late.address : in.faultAddress, in.cycle);
}
}  // namespace

void History::add(const Instruction& in) {
    if (entries.empty()) entries.resize(capacity);
    entries[next] = {in.cycle, in.pc, in.status, in.addressSpace, in.event, in.faultAddress,
                     in.opcode.value_or(0), in.opcode.has_value(), missed && used};
    missed = false;
    next = (next + 1) % capacity;
    used = std::min(used + 1, capacity);
}

void History::clear() {
    next = used = 0;
    missed = false;
}

std::string History::text(const Target& target, size_t count) const {
    count = std::min(count, used);
    std::string out;
    for (size_t i = 0; i < count; ++i) {
        const auto& e = entries[(next + capacity - count + i) % capacity];
        if (e.gap && i) out += "(instructions not recorded)\n";
        out += format("%12" PRIu64 "  %08x  asid %02x  sr %08x  ", e.cycle, e.pc, e.addressSpace, e.status);
        out += e.fetched ? format("%04x  ", e.opcode) + target.disassemble(e.opcode, e.pc) : "----";
        if (e.event) out += format("  [event %03x, address %08x]", e.event, e.faultAddress);
        out += '\n';
    }
    return out;
}

bool Debugger::start(const Options& options, std::string& error) {
    if (!options.historyFaults.empty() && !parseFaults(options.historyFaults, writeFaults)) {
        error = "unknown fault in \"" + options.historyFaults + "\", use " + faultNames(~0u);
        return false;
    }
    historyFile = options.historyFile;
    return !options.port || listenOn(*options.port, error);
}

bool Debugger::parseFaults(std::string_view names, uint32_t& set) const {
    uint32_t result = 0;
    while (!names.empty()) {
        const auto name = names.substr(0, names.find(','));
        names.remove_prefix(std::min(names.size(), name.size() + 1));
        const auto& all = target.faults();
        const auto found = std::find_if(all.begin(), all.end(), [&](const FaultClass& f) { return name == f.name; });
        if (found == all.end()) return false;
        result |= 1u << (found - all.begin());
    }
    set = result;
    return true;
}

std::string Debugger::faultNames(uint32_t set) const {
    std::string out;
    const auto& all = target.faults();
    for (size_t i = 0; i < all.size(); ++i)
        if (set >> i & 1) out += (out.empty() ? "" : ",") + std::string(all[i].name);
    return out.empty() ? "off" : out;
}

bool Debugger::inSpace(uint32_t address, uint32_t space) const {
    for (const auto& limit : spaceLimits)
        if (limit.address == address) return limit.space == space;
    return !onlySpace || *onlySpace == space;
}

bool Debugger::breakpointHit() {
    if (breakpoints.empty()) return false;
    const auto pc = target.pc();
    if (std::none_of(breakpoints.begin(), breakpoints.end(), [=](const Breakpoint& b) { return b.address == pc; }))
        return false;
    const auto space = target.addressSpace(), stack = target.stack();
    if (!inSpace(pc, space)) return false;
    const auto now = target.cycles();
    return std::none_of(retries.begin(), retries.end(), [=](const Retry& r) {
        return r.pc == pc && r.space == space && r.stack == stack && now - r.cycle < retryCycles;
    });
}

void Debugger::boundary(bool idle) {
    if (!attached()) {
        if (listener < 0) return;
        if (waitForClient) {
            waitForClient = false;
            accept(true);
        } else if ((polls += idle ? idleWeight : 1) >= pollSteps) {
            polls = 0;
            accept(false);
        }
        if (!attached()) return;
    }
    if (!pendingStop.empty()) {
        stop(std::move(pendingStop));
        pendingStop.clear();
    } else if (state != State::stopped) {
        if ((polls += idle ? idleWeight : 1) >= pollSteps) {
            polls = 0;
            receive(false);
        }
        // A step runs its instruction whatever is at its address.
        if (attached() && state == State::running && !steppingOver && !idle && breakpointHit()) stop("S05");
    }
    if (state == State::stopped) serve();
}

void Debugger::serve() {
    if (!attached() || state != State::stopped) return;
    target.waiting(true);
    while (attached() && state == State::stopped) receive(true);
    target.waiting(false);
}

void Debugger::halted(const std::string& why) {
    if (!attached() && listener >= 0) accept(waitForClient);
    waitForClient = false;
    while (attached()) {
        if (state != State::stopped) {
            console(why + "\n");
            stop("S0a");
        }
        serve();
    }
}

void Debugger::completed(const Instruction& in) {
    history.add(in);
    const bool first = steppingOver;
    steppingOver = false;
    const auto same = [&](const Retry& r) {
        return r.pc == in.pc && r.space == in.addressSpace && r.stack == in.stack;
    };
    if (in.retired) {
        if (!retries.empty()) retries.erase(std::remove_if(retries.begin(), retries.end(), same), retries.end());
    } else if (first && std::none_of(retries.begin(), retries.end(), same)) {
        if (retries.size() == maxRetries) retries.erase(retries.begin());
        retries.push_back({in.pc, in.addressSpace, in.stack, in.cycle});
    }

    const auto classes = (in.event || in.passedOn.event) && (stopFaults | writeFaults) ? target.classify(in) : 0;
    if (classes & writeFaults) writeHistory(in, classes & writeFaults);
    if (!attached()) return;

    if (state == State::stepping) pendingStop = "S05";
    if (in.retired) {
        for (const auto& w : watchpoints) {
            for (unsigned i = 0; i < in.accessCount; ++i) {
                const auto& a = in.accesses[i];
                if (w.type != 4 && (w.type == 2) != a.write) continue;
                if (uint64_t(a.address) + a.size <= w.address || uint64_t(w.address) + w.size <= a.address ||
                    !inSpace(w.address, in.addressSpace))
                    continue;
                pendingStop = format("T05%s:%x;", w.type == 2 ? "watch" : w.type == 3 ? "rwatch" : "awatch",
                                     std::max(a.address, w.address));
            }
        }
    }
    if ((classes & stopFaults) && (!onlySpace || *onlySpace == in.addressSpace)) {
        const auto set = classes & stopFaults;
        unsigned index = 0;
        while (!(set >> index & 1)) ++index;
        console(std::string(target.faults()[index].meaning) + ": " + place(in) +
                history.text(target, historyOnStop));
        pendingStop = format("S%02x", target.faults()[index].signal);
    }
}

void Debugger::writeHistory(const Instruction& in, uint32_t classes) {
    if (historiesWritten == maxHistoriesWritten) return;
    ++historiesWritten;
    auto* file = historyFile.empty() ? stderr : std::fopen(historyFile.c_str(), historiesWritten == 1 ? "w" : "a");
    if (!file) {
        std::fprintf(stderr, "cannot write %s\n", historyFile.c_str());
        writeFaults = 0;
        return;
    }
    std::fprintf(file, "fault %s: %s%s\n", faultNames(classes).c_str(), place(in).c_str(),
                 history.text(target, historyPrinted).c_str());
    if (historiesWritten == maxHistoriesWritten) {
        std::fprintf(file, "%u faults written, later ones are left out\n", historiesWritten);
        writeFaults = 0;
    }
    if (file == stderr) std::fflush(file);
    else std::fclose(file);
}

void Debugger::stop(std::string reason) {
    state = State::stopped;
    steppingOver = false;
    stopPc = target.pc();
    stopReason = std::move(reason);
    reply(stopReason);
}

bool Debugger::resume(std::string_view in) {
    bool step;
    if (in.substr(0, 6) == "vCont;") {
        // One thread, so the first action is the one that counts. Signals aren't passed to the guest.
        in.remove_prefix(6);
        if (in.empty()) return false;
        const char action = in.front();
        in.remove_prefix(1);
        uint32_t signal;
        if ((action == 'C' || action == 'S') && !Gdb::number(in, signal)) return false;
        if (action != 'c' && action != 'C' && action != 's' && action != 'S') return false;
        if (!in.empty() && in.front() != ':' && in.front() != ';') return false;
        step = action == 's' || action == 'S';
    } else {
        const char action = in.front();
        in.remove_prefix(1);
        step = action == 's' || action == 'S';
        uint32_t value;
        if (action == 'C' || action == 'S') {
            if (!Gdb::number(in, value)) return false;
            if (!in.empty() && !Gdb::take(in, ';')) return false;
        }
        if (!in.empty()) {
            if (!Gdb::number(in, value) || !in.empty()) return false;
            target.setPc(value);
        }
    }
    state = step ? State::stepping : State::running;
    steppingOver = step || target.pc() == stopPc;
    polls = 0;
    return true;
}

std::string Debugger::breakpointCommand(std::string_view in) {
    const bool add = in.front() == 'Z';
    in.remove_prefix(1);
    uint32_t type, address, size;
    if (!Gdb::number(in, type) || !Gdb::take(in, ',') || !Gdb::number(in, address) || !Gdb::take(in, ',') ||
        !Gdb::number(in, size) || !in.empty())
        return "E01";
    if (type > 4) return "";
    const auto change = [&](auto& list, auto value, size_t limit) -> std::string {
        const auto found = std::find_if(list.begin(), list.end(), [&](const auto& item) {
            return item.address == address && item.type == type;
        });
        if (!add) {
            if (found != list.end()) list.erase(found);
        } else if (found != list.end()) {
            *found = value;
        } else {
            if (list.size() == limit) return "E05";
            list.push_back(value);
        }
        return "OK";
    };
    if (type < 2) {
        if (!target.validBreakpoint(address, size)) return "E01";
        return change(breakpoints, Breakpoint{address, size, uint8_t(type)}, maxBreakpoints);
    }
    if (!size || size > maxWatchSize || !Gdb::range(address, size)) return "E01";
    return change(watchpoints, Watchpoint{address, size, uint8_t(type)}, maxWatchpoints);
}

std::string Debugger::addressSpaceCommand(std::string_view text) {
    const auto first = word(text), second = word(text);
    uint32_t address = 0, space = 0;
    if (!text.empty()) return {};
    if (!first.empty() && second.empty()) {
        if (first == "any") {
            onlySpace.reset();
            spaceLimits.clear();
        } else if (wholeNumber(first, space)) onlySpace = space;
        else return {};
    } else if (!first.empty()) {
        if (!wholeNumber(first, address) || (second != "any" && !wholeNumber(second, space))) return {};
        const auto found = std::find_if(spaceLimits.begin(), spaceLimits.end(),
                                        [=](const SpaceLimit& l) { return l.address == address; });
        if (second == "any") {
            if (found != spaceLimits.end()) spaceLimits.erase(found);
        } else if (found != spaceLimits.end()) found->space = space;
        else if (spaceLimits.size() == maxSpaceLimits) return "Too many limits.\n";
        else spaceLimits.push_back({address, space});
    }
    auto out = format("current asid %02x\n", target.addressSpace());
    out += onlySpace ? format("stops limited to asid %02x\n", *onlySpace) : "stops in any asid\n";
    for (const auto& limit : spaceLimits) out += format("%08x limited to asid %02x\n", limit.address, limit.space);
    return out;
}

std::string Debugger::monitor(std::string_view text) {
    const auto name = word(text);
    if (name == "asid") return addressSpaceCommand(text);
    if (name == "cycles" && text.empty())
        return format("cycles %" PRIu64 " instructions %" PRIu64 "\n", target.cycles(), target.instructions());
    if (name == "faults") {
        if (!text.empty() && text != "off" && !parseFaults(text, stopFaults)) return {};
        if (text == "off") stopFaults = 0;
        auto out = "stop on: " + faultNames(stopFaults) + "\n";
        if (text.empty())
            for (const auto& fault : target.faults()) out += format("  %-14s %s\n", fault.name, fault.meaning);
        return out;
    }
    if (name == "history") {
        uint32_t count = historyDefault;
        if (text == "on" || text == "off") {
            historyOn = text == "on";
            return "history " + std::string(text) + "\n";
        }
        if (text == "clear") {
            history.clear();
            return "history cleared\n";
        }
        if (!text.empty()) {
            // A plain decimal count
            count = 0;
            for (char c : text) {
                if (c < '0' || c > '9' || text.size() > 6) return {};
                count = count * 10 + unsigned(c - '0');
            }
        }
        const auto out = history.text(target, std::min<size_t>(count, historyPrinted));
        return out.empty() ? "no instructions recorded\n" : out;
    }
    if (name == "help" && text.empty())
        return "asid [ASID|any]          show or limit every stop to an address space\n"
               "asid ADDR ASID|any       limit the breakpoint or watchpoint at an address\n"
               "faults [LIST|off]        show or choose the guest faults to stop on\n"
               "history [COUNT]          the last instructions, up to 1024\n"
               "history on|off|clear     record all the time, or only while stepping each instruction\n"
               "cycles                   emulated cycles and instructions so far\n";
    return {};
}

void Debugger::command(std::string_view in) {
    // Only interrupts and ACKs are accepted while the guest runs.
    if (state != State::stopped) return reply("E16");
    if (in.find('\0') != in.npos) return reply("E01");
    std::string out;
    uint32_t address = 0, size = 0, number = 0;
    std::array<uint8_t, Gdb::packetSize / 2> bytes{};
    constexpr std::string_view features = "qXfer:features:read:target.xml:";
    const auto readRegister = [&](unsigned index) -> std::string {
        const auto value = target.readRegister(index);
        if (!value) return "xxxxxxxx";
        const uint8_t raw[] = {uint8_t(*value), uint8_t(*value >> 8), uint8_t(*value >> 16), uint8_t(*value >> 24)};
        return Gdb::encodeHex(raw, 4);
    };

    if (in.empty()) {
    } else if (in.substr(0, 6) == "qRcmd,") {
        in.remove_prefix(6);
        if (in.size() % 2 || !Gdb::decodeHex(in, bytes.data(), in.size() / 2)) return reply("E01");
        const auto result = monitor({reinterpret_cast<const char*>(bytes.data()), in.size() / 2});
        if (result.empty()) return reply("E01");
        console(result);
        out = "OK";
    } else if (in == "qSupported" || in.substr(0, 11) == "qSupported:") {
        out = "PacketSize=1000;qXfer:features:read+";
    } else if (in.substr(0, features.size()) == features) {
        in.remove_prefix(features.size());
        const auto xml = "<?xml version=\"1.0\"?><!DOCTYPE target SYSTEM \"gdb-target.dtd\"><target><architecture>" +
                         std::string(target.architecture()) + "</architecture></target>";
        if (!Gdb::number(in, address) || !Gdb::take(in, ',') || !Gdb::number(in, size) || !in.empty() || !size ||
            address > xml.size())
            out = "E01";
        else {
            size = uint32_t(std::min<size_t>({size, Gdb::packetSize - 1, xml.size() - address}));
            out = (address + size == xml.size() ? "l" : "m") + xml.substr(address, size);
        }
    } else if (in == "?") out = stopReason;
    else if (in == "qAttached") out = "1";
    else if (in == "qC") out = "QC1";
    else if (in == "qfThreadInfo") out = "m1";
    else if (in == "qsThreadInfo") out = "l";
    else if (in == "Hg0" || in == "Hg1" || in == "Hg-1" || in == "Hc0" || in == "Hc1" || in == "Hc-1" ||
             in == "T1" || in == "qSymbol::") out = "OK";
    else if (in == "vCont?") out = "vCont;c;C;s;S";
    else if (in == "D" || in.substr(0, 2) == "D;") {
        reply("OK");
        disconnect();
        std::fprintf(stderr, "GDB detached; emulation continues\n");
        return;
    } else if (in == "g") {
        for (unsigned i = 0; i < target.registerCount(); ++i) out += readRegister(i);
    } else if (Gdb::take(in, 'p')) {
        out = !Gdb::number(in, number) || !in.empty() || number >= target.registerCount() ? "E01" : readRegister(number);
    } else if (Gdb::take(in, 'P')) {
        out = Gdb::number(in, number) && Gdb::take(in, '=') && number < target.registerCount() &&
                      Gdb::decodeHex(in, bytes.data(), 4) &&
                      target.writeRegister(number, Gdb::littleEndian(bytes.data())) ? "OK" : "E01";
    } else if (in.front() == 'm' || in.front() == 'M') {
        const bool write = in.front() == 'M';
        in.remove_prefix(1);
        if (!Gdb::number(in, address) || !Gdb::take(in, ',') || !Gdb::number(in, size) ||
            !Gdb::range(address, size) || size > bytes.size() ||
            (write ? !Gdb::take(in, ':') || !Gdb::decodeHex(in, bytes.data(), size) : !in.empty()))
            out = "E01";
        else if (write) out = target.writeMemory(address, bytes.data(), size) == size ? "OK" : "E0e";
        else {
            const auto got = target.readMemory(address, bytes.data(), size);
            out = size && !got ? "E0e" : Gdb::encodeHex(bytes.data(), got);
        }
    } else if (in.front() == 'Z' || in.front() == 'z') out = breakpointCommand(in);
    else if (in.substr(0, 6) == "vCont;" || in.front() == 'c' || in.front() == 's' || in.front() == 'C' ||
             in.front() == 'S') {
        if (resume(in)) return;  // The reply is the next stop.
        out = "E01";
    }
    // Anything else, kill and restart included, gets the empty reply and leaves the guest alone.
    reply(out);
}

// Long text goes in several packets.
void Debugger::console(std::string_view text) {
    constexpr size_t part = Gdb::packetSize / 2 - 1;
    while (!text.empty() && attached()) {
        reply("O" + Gdb::encodeHex(text.substr(0, part)));
        text.remove_prefix(std::min(part, text.size()));
    }
}

void Debugger::reply(std::string_view data) {
    lastReply = Gdb::frame(data);
    // disconnect() clears lastReply while the send runs.
    const auto wire = lastReply;
    send(wire);
}

#ifdef _WIN32
Debugger::~Debugger() = default;
bool Debugger::listenOn(unsigned, std::string& error) {
    error = "the GDB server isn't available on Windows";
    return false;
}
void Debugger::accept(bool) {}
void Debugger::disconnect() {}
bool Debugger::send(std::string_view) { return false; }
void Debugger::receive(bool) {}
#else
Debugger::~Debugger() {
    if (client >= 0) close(client);
    if (listener >= 0) close(listener);
}

bool Debugger::listenOn(unsigned port, std::string& error) {
    listener = frondPosix::Socket(AF_INET, SOCK_STREAM | frondPosix::kCloexec, 0);
    const int one = 1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(uint16_t(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    if (listener < 0 || port > 65535 ||
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) ||
        bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener, 1) ||
        getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size)) {
        error = std::string("gdb listen failed: ") + std::strerror(errno);
        return false;
    }
    waitForClient = true;
    std::fprintf(stderr, "GDB listening on 127.0.0.1:%u; waiting for debugger\n", ntohs(address.sin_port));
    return true;
}

void Debugger::accept(bool wait) {
    fcntl(listener, F_SETFL, wait ? 0 : O_NONBLOCK);
    do {
        client = ::accept(listener, nullptr, nullptr);
    } while (client < 0 && errno == EINTR);
    if (client < 0) return;
    // macOS hands on the listener's flags.
    fcntl(client, F_SETFL, 0);
    fcntl(client, F_SETFD, FD_CLOEXEC);
    const int one = 1;
    setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    const timeval timeout{2, 0};
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    state = State::stopped;
    stopPc = target.pc();
    stopReason = "S05";
    std::fprintf(stderr, "GDB connected\n");
}

void Debugger::disconnect() {
    if (client >= 0) close(client);
    client = -1;
    state = State::running;
    steppingOver = historyOn = false;
    stopFaults = 0;
    breakpoints.clear();
    watchpoints.clear();
    spaceLimits.clear();
    onlySpace.reset();
    retries.clear();
    pendingStop.clear();
    lastReply.clear();
    reader.reset();
}

bool Debugger::send(std::string_view data) {
    while (!data.empty() && attached()) {
        const auto n = ::send(client, data.data(), data.size(), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            disconnect();
            return false;
        }
        data.remove_prefix(size_t(n));
    }
    return attached();
}

void Debugger::receive(bool wait) {
    // Bounds the work of one poll while the guest runs, even if a client floods the socket.
    size_t budget = Gdb::packetSize * 2;
    while (attached() && budget--) {
        char c;
        const auto n = recv(client, &c, 1, wait ? 0 : MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n <= 0) return disconnect();
        using Event = Gdb::PacketReader::Event;
        switch (reader.feed(c)) {
            case Event::none: break;
            case Event::interrupt: if (state != State::stopped) stop("S02"); break;
            case Event::resend: {
                const auto last = lastReply;
                send(last);
                break;
            }
            case Event::refused: send("-"); break;
            case Event::packet:
                if (send("+")) {
                    const auto packet = reader.packet();
                    command(packet);
                    if (wait && state != State::stopped) return;
                }
                break;
        }
    }
}
#endif

}  // namespace Debug
