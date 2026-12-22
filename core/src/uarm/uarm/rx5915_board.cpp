#include "rx5915_board.h"

#include <cstdio>
#include <cstring>
#include <random>
#include <utility>

#include "machine_state_archive.h"

namespace {
    constexpr uint32_t secBoard = 0x35395852;  // "RX95"
    constexpr uint32_t boardStateVersion = 1;

    // The clock registers' virtual addresses, which nk's entry code writes before it turns the MMU on.
    constexpr uint32_t earlyClockBase = 0xb0c00000, earlyClockEnd = 0xb0c0001c;

    // MdocH1::State's calls on a section's archive.
    template <class A>
    class ChipArchive {
       public:
        class Pack8 {
           public:
            Pack8& operator<<(uint8_t& v) { bytes[count++] = &v; return *this; }
            uint8_t* bytes[4]{};
            unsigned count{0};
        };
        explicit ChipArchive(A& archive) : archive(archive) {}
        ChipArchive& Do(Pack8& pack) {
            for (unsigned i = 0; i < pack.count; ++i) archive.Do8(*pack.bytes[i]);
            return *this;
        }
        ChipArchive& Do16(uint16_t& v) { archive.Do16(v); return *this; }
        ChipArchive& Do32(uint32_t& v) { archive.Do32(v); return *this; }
        ChipArchive& DoBool(bool& v) { archive.DoBool(v); return *this; }
        ChipArchive& DoBuffer(void* data, size_t bytes) { archive.DoBuffer(data, bytes); return *this; }
        ChipArchive& DoBuffer16(uint16_t* data, size_t count) { archive.DoBuffer16(data, count); return *this; }
        ChipArchive& DoBuffer32(uint32_t* data, size_t count) { archive.DoBuffer32(data, count); return *this; }

       private:
        A& archive;
    };

    template <class A>
    void boardState(A& a, uint32_t& nextBoot, uint16_t& language, MdocH1& doc) {
        a.Do32(nextBoot);
        a.Do16(language);
        ChipArchive<A> chip(a);
        doc.State(chip);
    }

    bool knownBoot(uint32_t value) {
        switch (Rx5915Boot(value)) {
            case Rx5915Boot::warm: case Rx5915Boot::clean: case Rx5915Boot::formatStore: case Rx5915Boot::formatAll:
                return true;
        }
        return false;
    }
}

S3c2442Options Rx5915Board::options() {
    S3c2442Options options;
    options.ramBytes = 64u << 20;
    options.rx1950Board = false;
    // Only nGCS0 has a chip on it.
    options.debugBoardEmpty = false;
    options.wifiBusEmpty = false;
    options.rtcBinaryYear = true;
    // Sunday January 1 2006, 12:00, as the rx1950 starts.
    options.rtcStart = {uint8_t(2006 - 1950), 1, 1, 1, 12, 0, 0};
    return options;
}

Rx5915Doc::UniqueId Rx5915Board::newUniqueId() {
    std::random_device random;
    Rx5915Doc::UniqueId id;
    for (auto& byte : id) byte = uint8_t(random());
    return id;
}

Rx5915Board::Rx5915Board(S3c2442Machine& machine, NAND* nand, Rx5915Loader loader)
    : machine(machine), nand(nand), doc(nand), loader(std::move(loader)) {
    doc.SetReport([this](const char* what, uint32_t offset, uint16_t value, bool write) {
        char line[160];
        std::snprintf(line, sizeof line, "mDOC: %s, %s 0x%04x at offset 0x%04x, pc %08x", what, write ? "wrote" : "read",
                      value, offset, this->machine.pc());
        say(line);
    });
    machine.boardBus = this;
    machine.resetLoader = [this] { boot(); };
    machine.saveOwnerSections = [this](StateContainerWriter& file) {
        auto a = file.begin(secBoard, boardStateVersion);
        uint32_t next = uint32_t(nextBoot);
        boardState(a, next, this->loader.language, doc);
        file.end();
    };
}

Rx5915Board::~Rx5915Board() {
    machine.boardBus = nullptr;
    machine.resetLoader = nullptr;
    machine.saveOwnerSections = nullptr;
}

void Rx5915Board::say(const std::string& line) const {
    if (log) log(line);
    else std::fprintf(stderr, "rx5915: %s\n", line.c_str());
}

bool Rx5915Board::uniqueId(Rx5915Doc::UniqueId& id) const {
    std::vector<uint8_t> page(MdocH1::pageBytes);
    if (!MdocH1::ReadPage(nand, MdocH1::uniqueIdPage, page.data())) return false;
    std::memcpy(id.data(), page.data(), id.size());
    return true;
}

// Later resets are warm unless hardReset asks for another.
void Rx5915Board::boot() {
    const auto type = std::exchange(nextBoot, Rx5915Boot::warm);
    doc.Reset();
    Rx5915Doc::UniqueId id{};
    bootError.clear();
    if (!uniqueId(id)) bootError = "the flash has no unique ID page";
    else rx5915StartKernel(machine, loader, type, id, bootError);
    if (!bootError.empty()) say(bootError);
}

bool Rx5915Board::start(Rx5915Boot type, std::string& why) {
    nextBoot = type;
    boot();
    why = bootError;
    return why.empty();
}

void Rx5915Board::reset() {
    nextBoot = Rx5915Boot::warm;
    machine.reset();
}

void Rx5915Board::hardReset() {
    nextBoot = Rx5915Boot::formatStore;
    machine.powerOnReset();
}

bool Rx5915Board::flashAccess(uint32_t address, unsigned size, bool write, void* data) {
    if (!doc.Access(address, uint_fast8_t(size), write, data)) return false;
    ++accesses;
    if (docTrace) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        docTrace(address, size, write, value);
    }
    return true;
}

// The early clock writes reach no chip: the loader's settings stand.
S3cAccess Rx5915Board::ioAccess(uint32_t address, unsigned size, bool write, uint32_t& value) {
    if (address < earlyClockBase || address >= earlyClockEnd) return S3cAccess::unknown;
    if (!write || size != 4) return S3cAccess::unsupported;
    char line[96];
    std::snprintf(line, sizeof line, "clock write to %08x with the MMU off dropped, value %08x", address, value);
    say(line);
    return S3cAccess::ok;
}

bool Rx5915Board::loadState(const uint8_t* data, size_t size, std::string& why) {
    StateContainerReader file;
    if (file.open(data, size) != StateContainerError::ok) {
        why = "not a saved rx5915, or a damaged one";
        return false;
    }
    const auto* section = file.find(secBoard);
    if (!section || section->version != boardStateVersion) {
        why = "no saved rx5915 board, or one from another version";
        return false;
    }
    auto a = file.reader(*section);
    uint32_t next = 0;
    uint16_t language = 0;
    MdocH1 saved(doc);
    boardState(a, next, language, saved);
    if (!a.complete() || !knownBoot(next) || !saved.StateValid()) {
        why = "the saved flash chip doesn't fit";
        return false;
    }
    if (!machine.loadState(data, size, why)) return false;
    doc = saved;
    loader.language = language;
    nextBoot = Rx5915Boot(next);
    return true;
}
