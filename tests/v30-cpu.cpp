#include "v30_cpu.h"
#include "v30_disasm.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace v30;

namespace {
struct Transfer {
    bool write;
    uint16_t port;
    uint8_t value;
};

struct Memory : Bus {
    std::array<uint8_t, 1 << 20> ram{};
    std::vector<std::pair<uint32_t, uint8_t>> writes;
    std::vector<Transfer> io;
    bool pollBusy = false;

    uint8_t read8(uint32_t address) override { return ram.at(address); }
    void write8(uint32_t address, uint8_t value) override {
        ram.at(address) = value;
        writes.emplace_back(address, value);
    }
    uint8_t in8(uint16_t port) override {
        io.push_back({false, port, 0xff});
        return 0xff;
    }
    void out8(uint16_t port, uint8_t value) override {
        io.push_back({true, port, value});
    }
    bool busy() override { return pollBusy; }
};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

unsigned number() {
    unsigned n;
    if (!(std::cin >> n)) throw std::runtime_error("incomplete single-step packet");
    return n;
}

using Registers = std::array<uint16_t, 14>;

Registers readRegisters() {
    Registers state;
    for (auto& value : state) value = number();
    return state;
}

int oracle(const char* group) {
    Memory bus;
    std::vector<uint32_t> loaded;
    std::vector<uint8_t> expectedMemory(bus.ram.size());
    std::cin.tie(nullptr);
    unsigned index, failures = 0, count = 0;
    while (std::cin >> index) {
        Cpu cpu(bus);
        const Registers initial = readRegisters(), final = readRegisters();
        std::copy_n(initial.begin(), 8, cpu.r.begin());
        std::copy_n(initial.begin() + 8, 4, cpu.s.begin());
        cpu.ip = initial[12];
        cpu.flags = initial[13];

        for (unsigned n = number(); n; --n) {
            unsigned address = number(), value = number();
            bus.ram.at(address) = expectedMemory.at(address) = value;
            loaded.push_back(address);
        }
        std::vector<uint32_t> finalAddresses;
        for (unsigned n = number(); n; --n) {
            unsigned address = number(), value = number();
            expectedMemory.at(address) = value;
            finalAddresses.push_back(address);
        }
        std::vector<std::pair<uint32_t, uint8_t>> expectedWrites;
        for (unsigned n = number(); n; --n) {
            unsigned address = number(), value = number();
            expectedWrites.emplace_back(address, value);
        }
        std::array<uint8_t, 6> queue;
        unsigned size = number();
        require(size <= queue.size(), "bad queue length");
        for (unsigned i = 0; i < size; ++i) queue[i] = number();
        cpu.seedQueue(queue.data(), size);
        std::vector<Transfer> transfers;
        for (unsigned n = number(); n; --n) {
            bool write = number();
            uint16_t port = number();
            uint8_t value = number();
            transfers.push_back({write, port, value});
        }

        Result result = cpu.step();
        bool failed = false;
        auto difference = [&](const char* field, unsigned got, unsigned want) {
            if (!failed && failures < 3)
                std::fprintf(stderr, "%s[%u] %s got %04x expected %04x\n",
                             group, index, field, got, want);
            failed = true;
        };
        if (result != Result::ok) difference("step", unsigned(result), unsigned(Result::ok));
        Registers actual;
        std::copy(cpu.r.begin(), cpu.r.end(), actual.begin());
        std::copy(cpu.s.begin(), cpu.s.end(), actual.begin() + 8);
        actual[12] = cpu.ip;
        actual[13] = cpu.flags;
        static constexpr const char* names[] = {
            "ax","cx","dx","bx","sp","bp","si","di","es","cs","ss","ds","ip","flags"
        };
        for (unsigned i = 0; i < actual.size(); ++i)
            if (actual[i] != final[i]) difference(names[i], actual[i], final[i]);
        auto checkByte = [&](uint32_t address) {
            if (bus.ram[address] != expectedMemory[address]) {
                char field[24];
                std::snprintf(field, sizeof(field), "RAM[%05x]", address);
                difference(field, bus.ram[address], expectedMemory[address]);
            }
        };
        if (bus.writes.size() != expectedWrites.size())
            difference("write count", bus.writes.size(), expectedWrites.size());
        for (size_t i = 0; i < std::min(bus.writes.size(), expectedWrites.size()); ++i) {
            const auto& [address, value] = bus.writes[i];
            const auto& [wantAddress, wantValue] = expectedWrites[i];
            if (address != wantAddress) difference("write address", address, wantAddress);
            if (value != wantValue) difference("write value", value, wantValue);
        }
        for (const auto& write : bus.writes) checkByte(write.first);
        for (auto address : finalAddresses) checkByte(address);
        if (bus.io.size() != transfers.size()) difference("I/O count", bus.io.size(), transfers.size());
        for (size_t i = 0; i < std::min(bus.io.size(), transfers.size()); ++i) {
            const auto& a = bus.io[i];
            const auto& b = transfers[i];
            if (a.port != b.port) difference("I/O port", a.port, b.port);
            if (a.write != b.write) difference("I/O direction", a.write, b.write);
            if (a.value != b.value) difference("I/O value", a.value, b.value);
        }
        failures += failed;
        ++count;
        for (const auto& write : bus.writes) bus.ram[write.first] = 0;
        for (auto address : finalAddresses) expectedMemory[address] = 0;
        for (auto address : loaded) bus.ram[address] = expectedMemory[address] = 0;
        bus.io.clear();
        bus.writes.clear();
        loaded.clear();
    }
    if (failures) std::fprintf(stderr, "%s: %u of %u captures failed\n", group, failures, count);
    return failures || !count;
}

void traces() {
    auto check = [](std::initializer_list<uint8_t> bytes, uint16_t ip,
                    const char* text, size_t length) {
        auto trace = disassemble(bytes.begin(), bytes.size(), ip);
        require(trace.text == text && trace.length == length, text);
    };
    check({0x26, 0x8b, 0x46, 0xfe}, 0, "es: mov ax, word [bp-0x02]", 4);
    check({0x0f, 0x1e, 0xc4, 0x09}, 0, "not1 ah, 0x09", 4);
    check({0xeb, 0x01}, 0xfffd, "jmp 0x0000", 2);
    check({0xe8, 0x01}, 0, "<truncated>", 0);
}

void controls() {
    Memory bus;
    Cpu cpu(bus);
    require(cpu.s[CS] == 0xffff && cpu.ip == 0, "reset vector");
    cpu.s[CS] = 0;
    bus.ram[0] = 0x9b;  // POLL
    bus.ram[1] = 0xfb;  // STI
    bus.ram[2] = 0xf4;  // HLT
    bus.pollBusy = true;
    require(cpu.step() == Result::poll, "POLL on busy input");
    bus.pollBusy = false;
    require(cpu.step() == Result::ok && cpu.ip == 1, "POLL resume");
    cpu.irq(0x78);
    require(cpu.step() == Result::ok && cpu.ip == 2, "STI");
    cpu.step();
    require(cpu.ip == 3, "HLT after STI");
    bus.write16(0x78 * 4, 0x400);
    require(cpu.step() == Result::ok && cpu.ip == 0x400, "IRQ wakes HLT");
    require(bus.read16(cpu.r[SP]) == 3, "interrupt return IP");
    bus.ram[0x400] = 0xf4;
    cpu.step();
    require(cpu.step() == Result::halted, "halted without IRQ");
    bus.write16(2 * 4, 0x500);
    cpu.nmi();
    require(cpu.step() == Result::ok && cpu.ip == 0x500, "NMI wakes HLT with IF clear");

    cpu.reset();
    cpu.s[CS] = 0;
    bus.ram[0] = 0x90;  // NOP
    bus.ram[1] = 0x40;  // INC AX
    bus.ram[2] = 0xeb;  // JMP 0001
    bus.ram[3] = 0xfd;
    cpu.step();
    bus.ram[1] = 0x48;  // DEC AX
    cpu.step();
    require(cpu.r[AX] == 1, "prefetched instruction survived memory write");
    cpu.step();
    require(cpu.ip == 1, "short branch target");
    cpu.step();
    require(cpu.r[AX] == 0, "taken branch discarded prefetch");

    cpu.reset();
    cpu.s[CS] = 0xfffe;
    cpu.ip = 0x15;
    bus.ram[0xffff5] = 0x0f;
    bus.ram[0xffff6] = 0xff;
    bus.ram[0xffff7] = 0x37;
    require(cpu.step() == Result::brkem && cpu.start == 0x15, "BRKEM stop address");
}
// Keep word transfers visible to the board. The V20 captures use an 8-bit bus.
struct LaneBus : Memory {
    using Access = std::pair<uint32_t, unsigned>;
    std::vector<Access> reads, stores, inputs, outputs;

    uint8_t read8(uint32_t address) override {
        reads.emplace_back(address, 1);
        return ram.at(address);
    }
    uint16_t read16(uint32_t address) override {
        reads.emplace_back(address, 2);
        return ram.at(address) | (ram.at((address + 1) & 0xfffff) << 8);
    }
    void write8(uint32_t address, uint8_t value) override {
        stores.emplace_back(address, 1);
        ram.at(address) = value;
    }
    void write16(uint32_t address, uint16_t value) override {
        stores.emplace_back(address, 2);
        ram.at(address) = value;
        ram.at((address + 1) & 0xfffff) = value >> 8;
    }
    uint8_t in8(uint16_t port) override {
        inputs.emplace_back(port, 1);
        return port == 0 ? 0x34 : 0x12;
    }
    uint16_t in16(uint16_t port) override {
        inputs.emplace_back(port, 2);
        return 0x5678;
    }
    void out8(uint16_t port, uint8_t value) override {
        outputs.emplace_back(port, 1);
        Memory::out8(port, value);
    }
    void out16(uint16_t port, uint16_t value) override {
        outputs.emplace_back(port, 2);
        Memory::out8(port, value);
        Memory::out8(port + 1, value >> 8);
    }
};

void busTransfers() {
    using Accesses = std::vector<LaneBus::Access>;
    LaneBus bus;
    Cpu cpu(bus);
    cpu.s[CS] = 0;
    cpu.ip = 1;
    bus.ram[1] = 0x90;
    cpu.step();
    require(bus.reads == Accesses{{1, 1}, {2, 2}, {4, 2}},
            "odd prefetch starts on the high lane and continues with aligned words");

    cpu.ip = 0;
    cpu.flush();
    bus.reads.clear();
    bus.ram[0] = 0x90;
    cpu.step();
    require(bus.reads == Accesses{{0, 2}, {2, 2}, {4, 2}}, "aligned six-byte prefetch");
    cpu.step();
    require(bus.reads.size() == 3, "prefetch waits for two free bytes");

    // Seed each test instruction so earlier prefetches cannot affect it.
    const auto run = [&](uint8_t opcode, uint16_t address = 0) {
        const uint8_t code[] = {opcode, uint8_t(address), uint8_t(address >> 8), 0x90, 0x90, 0x90};
        cpu.seedQueue(code, sizeof(code));
        require(cpu.step() == Result::ok, "bus transfer step");
    };
    cpu.s[DS] = 0x100;
    cpu.r[AX] = 0x1234;
    run(0xa3, 2);
    require(bus.stores == Accesses{{0x1002, 2}}, "aligned word store");
    bus.stores.clear();
    run(0xa3, 0xffff);
    require(bus.stores == Accesses{{0x10fff, 1}, {0x1000, 1}} &&
            bus.ram[0x10fff] == 0x34 && bus.ram[0x1000] == 0x12, "split store wraps offset");
    cpu.r[AX] = 0;
    run(0xa1, 0xffff);
    require(cpu.r[AX] == 0x1234 && bus.reads.size() >= 2 &&
            bus.reads[bus.reads.size() - 2] == LaneBus::Access{0x10fff, 1} &&
            bus.reads.back() == LaneBus::Access{0x1000, 1}, "split load wraps offset");

    cpu.r[DX] = 0xfffe;
    run(0xed);
    require(cpu.r[AX] == 0x5678 && bus.inputs == Accesses{{0xfffe, 2}}, "aligned word input");
    run(0xef);
    require(bus.outputs == Accesses{{0xfffe, 2}}, "aligned word output");
    cpu.r[DX] = 0xffff;
    bus.inputs.clear();
    bus.outputs.clear();
    bus.io.clear();
    run(0xed);
    require(cpu.r[AX] == 0x3412 && bus.inputs == Accesses{{0xffff, 1}, {0, 1}}, "split input lanes");
    run(0xef);
    require(bus.outputs == Accesses{{0xffff, 1}, {0, 1}} &&
            bus.io.size() == 2 && bus.io[0].value == 0x12 && bus.io[1].value == 0x34, "split output lanes");
}

void segmentInterrupts() {
    Memory bus;
    Cpu cpu(bus);
    cpu.s[CS] = 0;
    cpu.r[AX] = 0x100;
    cpu.r[SP] = 0x800;
    const uint8_t stackChange[] = {0x8e, 0xd0, 0xbc, 0x00, 0x02};  // MOV SS, AX / MOV SP, 0200
    std::copy_n(stackChange, sizeof(stackChange), bus.ram.begin());
    bus.write16(2 * 4, 0x500);
    require(cpu.step() == Result::ok && cpu.s[SS] == 0x100, "load new SS");
    cpu.nmi();
    require(cpu.step() == Result::ok && cpu.ip == 5 && cpu.r[SP] == 0x200,
            "MOV SS holds NMI through MOV SP");
    require(cpu.step() == Result::ok && cpu.ip == 0x500 && cpu.r[SP] == 0x1fa &&
            bus.read16(0x11fa) == 5, "latched NMI uses new SS:SP");

    for (bool memory : {false, true}) {
        for (bool trap : {false, true}) {
            cpu.reset();
            cpu.s[CS] = 0;
            cpu.s[SS] = 0x100;
            cpu.r[SP] = 0x200;
            cpu.r[BX] = 0x600;
            cpu.flags |= trap ? TF : IF;
            unsigned vector = trap ? 1 : 0x78;
            bus.write16(vector * 4, 0x700);
            bus.ram[0] = 0x8c;
            bus.ram[1] = memory ? 0x17 : 0xd2;  // MOV [BX], SS or MOV DX, SS
            bus.ram[2] = 0x40;                 // INC AX
            require(cpu.step() == Result::ok && cpu.ip == 2, "MOV from segment suppresses trap");
            require((memory ? bus.read16(0x600) : cpu.r[DX]) == 0x100, "MOV from segment operand");
            if (!trap) cpu.irq(vector);
            require(cpu.step() == Result::ok && cpu.r[AX] == 1, "instruction after MOV from segment");
            if (!trap) {
                require(cpu.ip == 3, "MOV from segment delays IRQ");
                cpu.step();
            }
            require(cpu.ip == 0x700 && bus.read16(0x11fa) == 3,
                    "MOV from segment releases interrupt after following instruction");
        }
    }
}

void carryLoops() {
    Memory bus;
    for (uint8_t prefix : {0x64, 0x65}) {
        for (uint8_t opcode : {0xe0, 0xe1}) {
            for (bool carry : {false, true}) {
                for (unsigned count : {1u, 2u}) {
                    Cpu cpu(bus);
                    cpu.s[CS] = 0;
                    cpu.r[CX] = count;
                    cpu.flags |= carry ? CF : ZF;
                    bus.ram[0] = prefix;
                    bus.ram[1] = opcode;
                    bus.ram[2] = 0x10;
                    bool taken = count > 1 && (opcode == 0xe1 ? carry : !carry);
                    require(cpu.step() == Result::ok && cpu.r[CX] == count - 1 &&
                            cpu.ip == (taken ? 0x13 : 3), "carry-prefixed LOOP condition and count");
                }
            }
        }
    }
}

void repeatInterrupt() {
    struct InterruptBus : Memory {
        Cpu* target = nullptr;
        void write8(uint32_t address, uint8_t value) override {
            Memory::write8(address, value);
            if (address == 0x100) target->irq(0x78);
        }
    } bus;
    Cpu cpu(bus);
    bus.target = &cpu;
    cpu.s[CS] = 0;
    cpu.flags |= IF;
    cpu.r[AX] = 0x5a;
    cpu.r[CX] = 2;
    cpu.r[DI] = 0x100;
    bus.ram[0] = 0xf3;
    bus.ram[1] = 0xaa;  // REP STOSB
    bus.write16(0x78 * 4, 0x400);
    bus.ram[0x400] = 0xcf;  // IRET

    require(cpu.step() == Result::ok && cpu.ip == 0 && cpu.r[CX] == 1 &&
            cpu.r[DI] == 0x101 && bus.ram[0x101] == 0, "IRQ between REP iterations");
    cpu.step();
    require(cpu.ip == 0x400 && bus.read16(cpu.r[SP]) == 0, "interrupted REP saves prefix IP");
    cpu.step();
    cpu.step();
    require(cpu.ip == 2 && !cpu.r[CX] && bus.ram[0x100] == 0x5a && bus.ram[0x101] == 0x5a,
            "IRET resumes remaining REP iterations");
}

}

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    try {
        if (argc == 3 && std::strcmp(argv[1], "--single-step") == 0)
            return oracle(argv[2]);
        require(argc == 1, "unexpected arguments");
        controls();
        busTransfers();
        repeatInterrupt();
        segmentInterrupts();
        carryLoops();
        traces();
        std::puts("V30 CPU checks passed");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return EXIT_FAILURE;
    }
}
