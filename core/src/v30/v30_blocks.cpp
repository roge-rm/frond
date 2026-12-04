#include "v30_cpu.h"
#include "v30_cost.h"

#include <algorithm>

namespace v30 {
namespace {
constexpr unsigned pageSize = 0x10000;

uint64_t pack(const uint8_t* bytes, unsigned size) {
    uint64_t value = 0;
    for (unsigned i = 0; i < size; ++i)
        value |= uint64_t(bytes[i]) << (8 * i);
    return value;
}
}

Cpu::Decoded Cpu::decodeRom(const uint8_t* code) {
    Decoded d;
    int segment = -1;
    if ((code[0] & 0xe7) == 0x26) {
        segment = (code[0] >> 3) & 3;
        ++code;
        d.clocks = cost::prefix;
        d.length = 1;
    }
    const uint8_t opcode = code[0];
    const unsigned modrm = code[1];
    const unsigned rm = modrm & 7, reg = (modrm >> 3) & 7;
    const auto wordAt = [](const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); };
    d.clocks += cost::base[opcode];
    d.word = opcode & 1;
    ++d.length;

    auto address = [&] {
        const unsigned mod = modrm >> 6;
        d.memory = mod != 3;
        d.modrm = modrm;
        d.segment = segment >= 0 ? segment : (rm == 2 || rm == 3 || (rm == 6 && mod)) ? SS : DS;
        unsigned size = 2;
        if (mod == 1) {
            d.displacement = int8_t(code[size++]);
        } else if (mod == 2 || (mod == 0 && rm == 6)) {
            d.displacement = wordAt(code + size);
            size += 2;
        }
        d.length += size - 1;
        return size;
    };
    auto immediate = [&](unsigned at, bool wide, bool sign = false) {
        d.immediate = true;
        d.value = wide ? wordAt(code + at) : sign ? uint16_t(int8_t(code[at])) : code[at];
        d.length += wide ? 2 : 1;
    };
    auto form = [&](unsigned memory, unsigned registers) {
        d.clocks = (d.memory ? memory : registers) + (segment >= 0 ? cost::prefix : 0);
    };

    if (opcode < 0x40 && (opcode & 7) <= 5) {
        d.op = BlockOp::alu;
        d.group = opcode >> 3;
        if (opcode & 4) {
            d.dst = AX;
            immediate(1, d.word);
        } else {
            address();
            d.toMemory = d.memory && !(opcode & 2);
            d.writes = d.toMemory && d.group != 7;
            d.dst = opcode & 2 ? reg : rm;
            d.src = opcode & 2 ? rm : reg;
            form(d.writes ? 16 : 11, 2);
        }
    } else if ((opcode & 0xfc) == 0x80 || opcode == 0xa8 || opcode == 0xa9) {
        d.op = BlockOp::alu;
        d.dst = AX;
        if (opcode >= 0xa8) {
            d.group = 12; // TEST updates flags without writing the operand.
            immediate(1, d.word);
        } else {
            d.group = reg;
            d.dst = rm;
            immediate(address(), opcode == 0x81, opcode == 0x83);
            d.toMemory = d.memory;
            d.writes = d.memory && reg != 7;
            form(d.writes ? 18 : 13, 4);
        }
    } else if ((opcode & 0xfc) == 0x88) {
        d.op = BlockOp::move;
        address();
        d.dst = opcode & 2 ? reg : rm;
        d.src = opcode & 2 ? rm : reg;
        d.writes = d.toMemory = d.memory && !(opcode & 2);
        form(d.toMemory ? 9 : 11, 2);
    } else if ((opcode & 0xfc) == 0xa0) {
        d.op = BlockOp::move;
        d.memory = true;
        d.modrm = 6;
        d.segment = segment < 0 ? unsigned(DS) : unsigned(segment);
        d.displacement = wordAt(code + 1);
        d.length += 2;
        d.writes = d.toMemory = opcode & 2;
    } else if (opcode == 0x84 || opcode == 0x85) {
        d.op = BlockOp::alu;
        address();
        d.dst = reg;
        d.src = rm;
        d.group = 12;
        form(10, 2);
    } else if ((opcode & 0xf8) == 0x90 || ((opcode & 0xfe) == 0x86 && modrm >= 0xc0)) {
        d.op = BlockOp::exchange;
        d.dst = opcode >= 0x90 ? opcode & 7 : rm;
        d.src = opcode >= 0x90 ? unsigned(AX) : reg;
        if (opcode >= 0x90) d.word = true;
        else ++d.length;
    } else if ((opcode & 0xf0) == 0xb0 || opcode == 0xc6 || opcode == 0xc7) {
        d.op = BlockOp::immediate;
        if (opcode >= 0xc6) {
            d.dst = rm;
            immediate(address(), d.word);
            d.writes = d.toMemory = d.memory;
            form(11, 4);
        } else {
            d.dst = opcode & 7;
            d.word = opcode & 8;
            immediate(1, d.word);
        }
    } else if (opcode == 0x8d && modrm < 0xc0) {
        d.op = BlockOp::address;
        address();
        d.dst = reg;
        form(4, 0);
    } else if ((opcode & 0xf0) == 0x40) {
        d.op = BlockOp::adjust;
        d.word = true;
        d.dst = opcode & 7;
        d.group = bool(opcode & 8);
    } else if ((opcode & 0xfe) == 0xfe && reg <= 1) {
        d.op = BlockOp::adjust;
        address();
        d.dst = rm;
        d.group = reg;
        d.writes = d.memory;
        form(16, 2);
    } else if ((opcode & 0xfe) == 0xd0 && modrm >= 0xc0) {
        d.op = BlockOp::shift;
        d.dst = rm;
        d.group = reg;
        ++d.length;
        form(14, 2);
    } else if ((opcode & 0xf0) == 0x50) {
        d.op = opcode & 8 ? BlockOp::pop : BlockOp::push;
        d.dst = opcode & 7;
        d.writes = !(opcode & 8);
    } else if ((opcode & 0xf0) == 0x70) {
        d.op = BlockOp::jcc;
        d.group = opcode;
        immediate(1, false, true);
    } else if (opcode == 0xe2) {
        d.op = BlockOp::loop;
        immediate(1, false, true);
    } else if (opcode == 0xe8 || opcode == 0xeb || opcode == 0xe9) {
        d.op = opcode == 0xe8 ? BlockOp::call : BlockOp::jump;
        d.writes = opcode == 0xe8;
        immediate(1, opcode != 0xeb, true);
    } else if (opcode == 0xc2 || opcode == 0xc3) {
        d.op = BlockOp::ret;
        if (opcode == 0xc2) immediate(1, true);
    } else if ((opcode & 0xfe) == 0xf6 && (reg == 2 || reg == 3)) {
        d.op = BlockOp::unary;
        address();
        d.dst = rm;
        d.group = reg;
        d.writes = d.memory;
        form(16, 2);
    } else if (opcode == 0xac || opcode == 0xad || opcode == 0xae || opcode == 0xaf ||
               opcode == 0xd6 || opcode == 0xd7) {
        d.op = opcode < 0xae ? BlockOp::lods : opcode < 0xb0 ? BlockOp::scas : BlockOp::xlat;
        d.segment = segment < 0 ? unsigned(DS) : unsigned(segment);
    } else if ((opcode & 0xfc) == 0xe4) {
        d.op = opcode & 2 ? BlockOp::output : BlockOp::input;
        immediate(1, false);
    }
    return d;
}

unsigned Cpu::romOffset(const Decoded& d) const {
    unsigned offset = d.displacement;
    switch (d.modrm & 7) {
        case 0: return offset + r[BX] + r[SI];
        case 1: return offset + r[BX] + r[DI];
        case 2: return offset + r[BP] + r[SI];
        case 3: return offset + r[BP] + r[DI];
        case 4: return offset + r[SI];
        case 5: return offset + r[DI];
        case 6: return offset + (d.modrm >> 6 ? r[BP] : 0);
        default: return offset + r[BX];
    }
}

void Cpu::consumeRom(unsigned length, unsigned fetchWait, unsigned base) {
    // Replicate fetch()'s refill points without reading immutable ROM again.
    const unsigned need = length + 4;
    unsigned transfers = 0;
    if (queueSize < need) {
        const unsigned odd = (ip + queueSize) & 1;
        transfers = (need - queueSize + 1 + odd) / 2;
        queueSize += 2 * transfers - odd;
    }
    ip += length;
    queueSize -= length;
    coreClocks = base;
    fetchClocks = transfers * (cost::busCycle + fetchWait);
    extraClocks = dataClocks = 0;
}

bool Cpu::runRomBlocks(unsigned budget, unsigned fetchWait, unsigned ioWait, bool writable) {
    if (!blocks || !budget || halted || polling || shadow != none || (flags & TF) || interruptPending())
        return false;

    const unsigned segment = unsigned(s[CS]) << 4;
    const unsigned initial = (segment + ip) & 0xfffff;
    const auto* page = bus.romPage(initial);
    if (!page)
        return false;
    const unsigned pageBase = initial & 0xf0000;
    unsigned offset = initial - pageBase;
    const unsigned firstAvailable = pageSize - std::max(offset, unsigned(ip));
    if (firstAvailable < 12 || queue != pack(page + offset, queueSize))
        return false;

    unsigned elapsed = 0, committed = 0;
    prefixClocks = repeatClocks = 0;
    while (elapsed < budget) {
        const unsigned available = pageSize - std::max(offset, unsigned(ip));
        if (available < 12)
            break;
        const auto* code = page + offset;
        auto& block = (*blocks)[(offset ^ (offset >> 5) ^ (pageBase >> 7)) & (blocks->size() - 1)];
        if (block.code != code || block.span + 5 > available) {
            block.code = code;
            block.count = block.span = 0;
            while (block.count < block.instructions.size() && block.span + 12 <= available) {
                auto d = decodeRom(code + block.span);
                if (d.op == BlockOp::stop)
                    break;
                block.instructions[block.count++] = d;
                block.span += d.length;
                if (d.op == BlockOp::jcc || d.op == BlockOp::jump || d.op == BlockOp::loop ||
                    d.op == BlockOp::call || d.op == BlockOp::ret)
                    break;
            }
        }
        if (!block.count)
            break;

        bool needsSingleStep = false;
        for (unsigned i = 0; i < block.count && elapsed < budget; ++i) {
            const auto& d = block.instructions[i];
            if ((!writable && d.writes) ||
                ((d.op == BlockOp::input || d.op == BlockOp::output) &&
                 !bus.blockIoSafe(d.value, d.op == BlockOp::output))) {
                needsSingleStep = true;
                break;
            }
            start = ip;
            consumeRom(d.length, fetchWait, d.clocks);
            bool taken = false;
            switch (d.op) {
                case BlockOp::alu: {
                    const unsigned address = d.memory ? romOffset(d) : 0;
                    const auto first = d.toMemory ? mem(d.segment, address, d.word) : reg(d.dst, d.word);
                    const auto second = d.immediate ? d.value :
                                        d.memory && !d.toMemory ? mem(d.segment, address, d.word) : reg(d.src, d.word);
                    const auto value = alu(d.group & 7, first, second, d.word);
                    if (d.writes) store(d.segment, address, d.word, value);
                    else if (d.group < 7) setReg(d.dst, d.word, value);
                    break;
                }
                case BlockOp::adjust:
                    if (d.memory) {
                        const auto address = romOffset(d);
                        const auto value = mem(d.segment, address, d.word);
                        store(d.segment, address, d.word, incdec(value, d.group, d.word));
                    } else {
                        setReg(d.dst, d.word, incdec(reg(d.dst, d.word), d.group, d.word));
                    }
                    break;
                case BlockOp::shift:
                    setReg(d.dst, d.word, shiftValue(reg(d.dst, d.word), d.group, d.word, 1));
                    break;
                case BlockOp::move:
                case BlockOp::immediate: {
                    const unsigned address = d.memory ? romOffset(d) : 0;
                    const auto value = d.immediate ? d.value :
                                       d.memory && !d.toMemory ? mem(d.segment, address, d.word) : reg(d.src, d.word);
                    if (d.toMemory) store(d.segment, address, d.word, value);
                    else setReg(d.dst, d.word, value);
                    break;
                }
                case BlockOp::exchange: {
                    const auto value = reg(d.dst, d.word);
                    setReg(d.dst, d.word, reg(d.src, d.word));
                    setReg(d.src, d.word, value);
                    break;
                }
                case BlockOp::address:
                    r[d.dst] = romOffset(d);
                    break;
                case BlockOp::push:
                    push(d.dst == SP ? uint16_t(r[SP] - 2) : r[d.dst]);
                    break;
                case BlockOp::pop:
                    r[d.dst] = pop();
                    break;
                case BlockOp::call:
                    push(ip);
                    taken = true;
                    break;
                case BlockOp::ret:
                    ip = pop();
                    r[SP] += d.value;
                    flush();
                    break;
                case BlockOp::jcc:
                    taken = condition(d.group);
                    if (taken) coreClocks += 14 - cost::base[d.group];
                    break;
                case BlockOp::loop:
                    taken = --r[CX] != 0;
                    if (taken) coreClocks += 13 - cost::base[0xe2];
                    break;
                case BlockOp::jump:
                    taken = true;
                    break;
                case BlockOp::lods:
                    setReg(AX, d.word, mem(d.segment, r[SI], d.word));
                    r[SI] += (flags & DF) ? -(1 + d.word) : 1 + d.word;
                    break;
                case BlockOp::xlat:
                    setReg(AX, false, mem(d.segment, r[BX] + reg(AX, false), false));
                    break;
                case BlockOp::scas:
                    alu(7, reg(AX, d.word), mem(ES, r[DI], d.word), d.word);
                    r[DI] += (flags & DF) ? -(1 + d.word) : 1 + d.word;
                    break;
                case BlockOp::unary: {
                    const unsigned address = d.memory ? romOffset(d) : 0;
                    auto value = d.memory ? mem(d.segment, address, d.word) : reg(d.dst, d.word);
                    value = d.group == 2 ? ~value : alu(5, 0, value, d.word);
                    if (d.memory) store(d.segment, address, d.word, value);
                    else setReg(d.dst, d.word, value);
                    break;
                }
                case BlockOp::input:
                case BlockOp::output:
                    if (elapsed != committed) bus.advanceBlock(elapsed - committed);
                    committed = elapsed;
                    dataClocks = cost::busCycle + ioWait;
                    extraClocks = ioWait;
                    if (d.op == BlockOp::input)
                        setReg(AX, d.word, d.word ? bus.in16(d.value) : bus.in8(d.value));
                    else if (d.word)
                        bus.out16(d.value, r[AX]);
                    else
                        bus.out8(d.value, r[AX]);
                    break;
                case BlockOp::stop:
                    break;
            }
            if (taken) {
                ip += d.value;
                flush();
            }
            lastClocks = instructionClocks();
            usePrefetchClocks(lastClocks);
            elapsed += lastClocks;
            ++retired;
        }

        const unsigned address = (segment + ip) & 0xfffff;
        if ((address & 0xf0000) != pageBase)
            break;
        offset = address - pageBase;
        if (needsSingleStep)
            break;
    }

    if (!elapsed)
        return false;
    if (queueSize)
        queue = pack(page + offset, queueSize);
    if (elapsed != committed)
        bus.advanceBlock(elapsed - committed);
    return true;
}

}
