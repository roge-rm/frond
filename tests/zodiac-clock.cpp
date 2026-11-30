// The Zodiac's clock on the real 1.1 ROM (ZODIAC_ROM): a new machine given a host time starts at it, SetClock moves
// it on or back, and with no time the ROM's own 2004-01-01 09:00:01 stays. Each check asks the DAL's own clock
// reader. save writes a machine made with no host time (as repeatable runs, earlier sessions and saved bench states
// are); load takes a saved one into a machine made with a given host time, as opening a session and BENCH_ZODIAC_LOAD
// do, checks its clock went on from the save, catches it up and saves it again. One machine per process, so the
// arguments pick the case: new (default), zodiac1, rom-default, save OUT, load IN OUT CLOCK.
// Skips without ZODIAC_ROM.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "soc_IMX1.h"

namespace {
constexpr uint64_t hz = 100000000;
// The DAL's clock reader (soc_IMX1.h), Thumb: no arguments, Palm OS seconds in r0.
constexpr uint32_t dalClockRead = 0x20096fae;
// 2026-11-30 15:20:30 and 2004-01-01 09:00:01 in Palm OS seconds.
constexpr uint64_t hostTime = 3878841600ull + 15 * 3600 + 20 * 60 + 30, romDefault = 3155792401ull;

std::vector<uint8_t> readFile(const char* path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}

void runFor(SocIMX1& soc, uint64_t ms) {
    const uint64_t until = soc.GetTime() + ms * 1000000;
    while (soc.GetTime() < until && !soc.Halted()) soc.Run(hz / 100, hz);
}

// Waits for the guest's next call of the clock reader, runs it once more from there with the guest's own registers,
// puts them back and returns what it read.
uint64_t dalClock(SocIMX1& soc) {
    // A run ends the last call first.
    if (soc.GuestCallPending()) soc.Run(hz / 1000, hz);
    assert(soc.RunToGuestPc(dalClockRead | 1, 10 * hz, hz));
    uint32_t saved[16], cpsr = 0;
    assert(soc.GuestRegisters(saved, &cpsr));
    assert(soc.SetGuestRegister(14, zodiacInjectedReturn));
    assert(soc.ExecuteNative(hz, hz, nullptr, 0, [](uint32_t) {}));
    uint32_t after[16];
    assert(soc.GuestRegisters(after));
    // The call returned in ARM state; the jump puts the Thumb entry back.
    for (unsigned r = 0; r < 15; ++r) assert(soc.SetGuestRegister(r, saved[r]));
    assert(soc.JumpGuest(saved[15]) && soc.SetGuestRegister(16, cpsr));
    return after[0];
}

// The DAL's reading and GuestClock agree, and both are within a second of the clock set to at at guest time setAt
// (ns), run on since.
void expect(SocIMX1& soc, uint64_t at, uint64_t setAt, const char* what) {
    const uint64_t dal = dalClock(soc), guest = soc.GuestClock();
    const uint64_t expected = at + (soc.GetTime() - setAt) / 1000000000ull;
    std::printf("%s: DAL %llu, GuestClock %llu, expected %llu\n", what, (unsigned long long)dal,
                (unsigned long long)guest, (unsigned long long)expected);
    std::fflush(stdout);
    assert(dal + 1 >= expected && dal <= expected + 1);
    assert(guest + 1 >= dal && guest <= dal + 1);
}

SocIMX1* start(const std::vector<uint8_t>& rom, DeviceType5 device, uint64_t clock) {
    std::string why;
    SocIMX1* soc = SocIMX1::Create(rom.data(), rom.size(), why, device, clock);
    if (!soc) { std::fprintf(stderr, "create: %s\n", why.c_str()); std::exit(1); }
    soc->SetHostTimeLimit(false);
    // Past the DAL's start (well under a second of guest time).
    runFor(*soc, 2000);
    assert(!soc->Halted());
    return soc;
}
}  // namespace

int main(int argc, char** argv) {
    const char* romPath = std::getenv("ZODIAC_ROM");
    if (!romPath || !*romPath) {
        std::printf("zodiac clock: skipped, needs ZODIAC_ROM\n");
        return 0;
    }
    const auto rom = readFile(romPath);
    const std::string mode = argc > 1 ? argv[1] : "new";
    if (mode == "rom-default") {
        SocIMX1* soc = start(rom, deviceTypeZodiac2, 0);
        expect(*soc, romDefault, 0, "no host time");
        std::printf("zodiac clock rom-default: PASS\n");
        return 0;
    }
    // One machine per process, so a state goes through a file, after the guest time and clock it was saved at.
    if (mode == "save" || mode == "load") {
        if (argc < (mode == "save" ? 3 : 5)) {
            std::fprintf(stderr, "usage: save OUT | load IN OUT CLOCK\n");
            return 2;
        }
        SocIMX1* soc = nullptr;
        if (mode == "save") {
            soc = start(rom, deviceTypeZodiac2, 0);
        } else {
            const auto file = readFile(argv[2]);
            assert(file.size() > 16);
            uint64_t savedAt, savedClock;
            std::memcpy(&savedAt, file.data(), 8);
            std::memcpy(&savedClock, file.data() + 8, 8);
            std::vector<uint8_t> state(file.begin() + 16, file.end());
            std::string why;
            soc = SocIMX1::Create(rom.data(), rom.size(), why, deviceTypeZodiac2, std::strtoull(argv[4], nullptr, 10));
            if (!soc) { std::fprintf(stderr, "create: %s\n", why.c_str()); return 1; }
            soc->SetHostTimeLimit(false);
            if (!soc->Load(state.size(), state.data())) { std::fprintf(stderr, "load refused\n"); return 1; }
            expect(*soc, savedClock, savedAt, "loaded");
            if (soc->GuestCallPending()) soc->Run(hz / 1000, hz);
            const uint64_t setAt = soc->GetTime();
            assert(soc->SetClock(hostTime));
            expect(*soc, hostTime, setAt, "caught up");
            runFor(*soc, 2000);
            expect(*soc, hostTime, setAt, "caught up, running");
        }
        if (soc->GuestCallPending()) soc->Run(hz / 1000, hz);
        const uint64_t savedAt = soc->GetTime(), savedClock = soc->GuestClock();
        assert(soc->Save());
        const auto buffer = soc->GetSavestate();
        std::ofstream out(argv[mode == "save" ? 2 : 3], std::ios::binary);
        out.write(reinterpret_cast<const char*>(&savedAt), 8);
        out.write(reinterpret_cast<const char*>(&savedClock), 8);
        out.write(static_cast<const char*>(buffer.data), std::streamsize(buffer.size));
        assert(out.flush());
        std::printf("zodiac clock %s: PASS\n", mode.c_str());
        return 0;
    }
    SocIMX1* soc = start(rom, mode == "zodiac1" ? deviceTypeZodiac1 : deviceTypeZodiac2, hostTime);
    expect(*soc, hostTime, 0, "new");
    // On by 3 days 5:10:07, over midnight, then back 10 days; the clock runs on from each, and the day interrupt
    // SetClock leaves waiting is taken.
    const uint64_t later = hostTime + 3 * 86400 + 5 * 3600 + 10 * 60 + 7;
    if (soc->GuestCallPending()) soc->Run(hz / 1000, hz);
    uint64_t setAt = soc->GetTime();
    assert(soc->SetClock(later));
    expect(*soc, later, setAt, "forward");
    runFor(*soc, 3000);
    expect(*soc, later, setAt, "forward, running");
    const uint64_t back = later - 10 * 86400;
    setAt = soc->GetTime();
    assert(soc->SetClock(back));
    expect(*soc, back, setAt, "back");
    runFor(*soc, 2000);
    expect(*soc, back, setAt, "back, running");
    // The DAL saved the new count to low memory for its next start.
    uint32_t saved[2];
    assert(soc->ReadGuest(zodiacSavedClock, saved, sizeof saved));
    assert(saved[0] == ~saved[1] && saved[1] == back / 3600 - back / 3600 % 24);
    std::printf("zodiac clock %s: PASS\n", mode.c_str());
    return 0;
}
