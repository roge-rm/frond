#include "MipsCpu.h"
#include "mips16_decode.h"

#include <limits>

namespace {
constexpr MipsCoreConfig chips[] = {
    {MipsChip::VR4101, 4100, 2, 1, 0, Accumulate::None},
    {MipsChip::VR4102, 4110, 8, 8, 0, Accumulate::Madd16},
    {MipsChip::VR4111, 4110, 16, 8, 0, Accumulate::Madd16},
    {MipsChip::VR4121, 4120, 16, 8, 0, Accumulate::Macc},
    {MipsChip::VR4122, 4120, 32, 16, 4, Accumulate::Macc},
    {MipsChip::VR4131, 4130, 16, 16, 8, Accumulate::Macc},
    {MipsChip::VR4181, 4110, 4, 4, 0, Accumulate::Madd16},
    {MipsChip::VR4181A, 4120, 8, 8, 4, Accumulate::Macc},
};

uint64_t word(uint64_t v) { return int32_t(v); }
template <typename T>
void divide(T a, T b, uint64_t& lo, uint64_t& hi) {
    if (!b) {
        lo = a < 0 ? 1 : -1;
        hi = a;
    } else if (std::numeric_limits<T>::is_signed && b == T(-1) && a == std::numeric_limits<T>::min()) {
        lo = a;
        hi = 0;
    } else {
        lo = a / b;
        hi = a % b;
    }
}
}  // namespace

MipsCpu::MipsCpu(MipsBus& bus, MipsChip chip) : config(chips[unsigned(chip)]), bus(bus) { reset(); }

MipsCpu::Fault MipsCpu::step() {
    uint64_t instruction;
    const bool compact = pc & 1;
    if ((!compact && (pc & 3))) {
        badAddress = pc;
        return LoadAddress;
    }
    unsigned size = compact ? 2 : 4;
    if (compact && !(cp0.reg[16] & (1 << 20))) { badAddress = pc; return LoadAddress; }
    uint32_t pa;
    if (auto f = translate(word(pc & ~1u), false, pa)) return f;
    if (!bus.read(pa, size, instruction)) return InstructionBus;
    if (timed) access(MipsBus::Fetch, pc & ~1u, pa, size);
    if (compact && mips16::pair(instruction)) {
        if (delay) return Reserved;
        uint64_t second;
        if (auto f = translate(word(pc + 1), false, pa)) return f;
        if (!bus.read(pa, 2, second)) return InstructionBus;
        if (timed) access(MipsBus::Fetch, pc + 1, pa, 2);
        instruction |= second << 16;
        size = 4;
    }
    auto d = compact ? mips16::decode(instruction) : mips16::Decoded{mips16::Normal, uint32_t(instruction)};
    return decodedStep(instruction, size, d.op, d.kind);
}

MipsCpu::Fault MipsCpu::decodedStep(uint32_t instruction, unsigned size, uint32_t expanded, unsigned kind) {
    const bool compact = pc & 1;
    if (trace) trace(*this, instruction);
    uint32_t next = delay ? target : pc + size;
    const bool slot = delay;
    delay = false;
    r[0] = 0;
    Fault fault = Ok;
    const auto previous = cost.load;
    if (!compact) {
        if (timed) {
            if (slot && instruction) cost.pair = false;
            issue(instruction);
        }
        fault = execute(instruction, next);
    } else {
        mips16::Decoded decoded{mips16::Kind(kind), expanded};
        unsigned op = decoded.op, major = op >> 26, rt = op >> 16 & 31;
        if (timed) issue(op);
        switch (decoded.kind) {
            case mips16::Normal: fault = execute(op, next); break;
            case mips16::Invalid: fault = Reserved; break;
            case mips16::Branch:
                if (slot) fault = Reserved;
                else if ((r[op >> 21 & 31] == 0) == (major == 4)) next += int16_t(op) * 2;
                break;
            case mips16::PcRelative: {
                uint32_t base = (slot ? branchPc : pc) & (major == 55 ? ~7u : ~3u);
                if (major == 9) r[rt] = word(base + int16_t(op));
                else if (major == 25) r[rt] = word(base) + int16_t(op);
                else fault = transfer(major, base + int16_t(op), rt);
                break;
            }
            case mips16::Jump: case mips16::Call:
                if (slot) {
                    fault = Reserved;
                    break;
                }
                delay = true;
                if (decoded.kind == mips16::Call)
                    target = (next & 0xf0000000) | ((op & 0x3ffffff) << 2) | (major == 3);
                else
                    target = r[op >> 21 & 31];
                if (decoded.kind == mips16::Call || (op & 63) == 9) r[31] = word(next + 2);
                break;
        }
    }
    if (timed && bus.costs) {
        const auto op = compact ? expanded : instruction;
        // Translation records the effective address, including PC-relative MIPS16 loads.
        if (fault == Ok && op >> 26 == 35 && !(cp0.reg[12] & 4 && !(faultAddress >> 31)))
            cost.wordLoad(faultAddress, op >> 21 & 31, op >> 16 & 31, previous, r[op >> 16 & 31],
                          bus.costs->pageChange, bus.costs->pageReplace);
        else cost.word = {};
    }
    if (timed && compact && !slot && (delay || next != pc + size)) predict(true, delay ? target : next);
    if (delay) branchPc = pc;
    r[0] = 0;
    if (fault != Ok)
        delay = slot;
    else
        pc = next;
    return fault;
}

MipsCpu::Fault MipsCpu::execute(uint32_t op, uint32_t& next) {
    const unsigned major = op >> 26, rs = op >> 21 & 31, rt = op >> 16 & 31;
    const unsigned rd = op >> 11 & 31, sa = op >> 6 & 31, fn = op & 63;
    const uint64_t a = r[rs], b = r[rt], imm = int16_t(op);
    const int64_t x = a, y = b;
    auto branch = [&](bool taken, bool likely, uint32_t destination) {
        if (timed) {
            predict(taken, destination);
            if (!taken && bus.costs && be300BranchPair(pc, op)) cost.pair = true;
        }
        if (!taken && likely) {
            next += 4;
        } else {
            delay = true;
            target = taken ? destination : pc + 8;
        }
        return Ok;
    };
    const uint32_t relative = pc + 4 + uint32_t(imm) * 4;
    auto add = [&](unsigned dest, uint64_t rhs, bool sub, bool wide, bool check) {
        const uint64_t sum = sub ? a - rhs : a + rhs;
        const uint64_t sign = uint64_t(1) << (wide ? 63 : 31);
        if (check && ((a ^ sum) & (a ^ (sub ? rhs : ~rhs)) & sign)) return Overflow;
        r[dest] = wide ? sum : word(sum);
        return Ok;
    };

    switch (major) {
        case 0:
            switch (fn) {
                case 0: r[rd] = word(b << sa); break;
                case 2: r[rd] = word(uint32_t(b) >> sa); break;
                case 3: r[rd] = int32_t(b) >> sa; break;
                case 4: r[rd] = word(b << (a & 31)); break;
                case 6: r[rd] = word(uint32_t(b) >> (a & 31)); break;
                case 7: r[rd] = int32_t(b) >> (a & 31); break;
                case 8: case 9:
                    if (fn == 9) r[rd] = word(pc + 8);
                    return branch(true, false, a);
                case 12: return Syscall;
                case 13: return Break;
                case 15: break;  // SYNC on a single CPU
                case 16: r[rd] = hi; break;
                case 17: hi = a; break;
                case 18: r[rd] = lo; break;
                case 19: lo = a; break;
                case 20: r[rd] = b << (a & 63); break;
                case 22: r[rd] = b >> (a & 63); break;
                case 23: r[rd] = y >> (a & 63); break;
                case 24: case 25: {
                    uint64_t p = fn == 24 ? word(a) * word(b) : uint64_t(uint32_t(a)) * uint32_t(b);
                    lo = word(p);
                    hi = word(p >> 32);
                    break;
                }
                case 26: divide<int32_t>(a, b, lo, hi); break;
                case 27:
                    divide<uint32_t>(a, b, lo, hi);
                    lo = word(lo);
                    hi = word(hi);
                    break;
                case 28: case 29: {
                    // Four half products also work on 32-bit hosts without __int128.
                    uint64_t low = uint64_t(uint32_t(a)) * uint32_t(b);
                    uint64_t mid = (a >> 32) * uint32_t(b) + (low >> 32);
                    uint64_t carry = (mid >> 32);
                    mid = uint32_t(mid) + (b >> 32) * uint32_t(a);
                    hi = (a >> 32) * (b >> 32) + carry + (mid >> 32);
                    if (fn == 28) hi -= (x < 0 ? b : 0) + (y < 0 ? a : 0);
                    lo = a * b;
                    break;
                }
                case 30: divide<int64_t>(a, b, lo, hi); break;
                case 31: divide<uint64_t>(a, b, lo, hi); break;
                case 32: case 33: case 34: case 35:
                case 44: case 45: case 46: case 47:
                    return add(rd, b, fn & 2, fn >= 44, !(fn & 1));
                case 36: r[rd] = a & b; break;
                case 37: r[rd] = a | b; break;
                case 38: r[rd] = a ^ b; break;
                case 39: r[rd] = ~(a | b); break;
                case 40: case 41: {
                    const auto mode = config.accumulate;
                    if (mode == Accumulate::None || (sa & 6) ||
                        (mode == Accumulate::Madd16 && (rd || sa))) return Reserved;
                    uint64_t product = (sa & 1) ? uint64_t(uint32_t(a)) * uint32_t(b) : word(a) * word(b);
                    uint64_t result = product + (fn == 41 ? lo : (hi << 32) | uint32_t(lo));
                    if (sa & 16) {
                        if (sa & 1) {
                            if (result >> 32) result = UINT64_MAX;
                        } else if (word(result) != result) {
                            result = int64_t(result) < 0 ? INT32_MIN : INT32_MAX;
                        }
                    }
                    if (fn == 41) {
                        lo = result;
                    } else {
                        lo = word(result);
                        hi = word(result >> 32);
                    }
                    r[rd] = sa & 8 ? hi : lo;
                    break;
                }
                case 42: r[rd] = x < y; break;
                case 43: r[rd] = a < b; break;
                case 48: return x >= y ? Trap : Ok;
                case 49: return a >= b ? Trap : Ok;
                case 50: return x < y ? Trap : Ok;
                case 51: return a < b ? Trap : Ok;
                case 52: return a == b ? Trap : Ok;
                case 54: return a != b ? Trap : Ok;
                case 56: case 60: r[rd] = b << (sa + (fn & 4 ? 32 : 0)); break;
                case 58: case 62: r[rd] = b >> (sa + (fn & 4 ? 32 : 0)); break;
                case 59: case 63: r[rd] = y >> (sa + (fn & 4 ? 32 : 0)); break;
                default: return Reserved;
            }
            break;
        case 1:
            switch (rt) {
                case 0: case 1: case 2: case 3: case 16: case 17: case 18: case 19:
                    if (rt & 16) r[31] = word(pc + 8);
                    return branch((rt & 1) ? x >= 0 : x < 0, rt & 2, relative);
                case 8: return x >= int64_t(imm) ? Trap : Ok;
                case 9: return a >= imm ? Trap : Ok;
                case 10: return x < int64_t(imm) ? Trap : Ok;
                case 11: return a < imm ? Trap : Ok;
                case 12: return a == imm ? Trap : Ok;
                case 14: return a != imm ? Trap : Ok;
                default: return Reserved;
            }
        case 2: case 3: case 29:
            if (major == 29 && !(cp0.reg[16] & (1 << 20))) return Reserved;
            if (major != 2) r[31] = word(pc + 8);
            return branch(true, false, ((pc + 4) & 0xf0000000) | ((op & 0x3ffffff) << 2) | (major == 29));
        case 4: case 20: return branch(a == b, major == 20, relative);
        case 5: case 21: return branch(a != b, major == 21, relative);
        case 6: case 22: return branch(x <= 0, major == 22, relative);
        case 7: case 23: return branch(x > 0, major == 23, relative);
        case 8: case 9: case 24: case 25: return add(rt, imm, false, major >= 24, !(major & 1));
        case 10: r[rt] = x < int64_t(imm); break;
        case 11: r[rt] = a < imm; break;
        case 12: r[rt] = a & uint16_t(op); break;
        case 13: r[rt] = a | uint16_t(op); break;
        case 14: r[rt] = a ^ uint16_t(op); break;
        case 15: r[rt] = word(op << 16); break;
        case 16: return control(op, next);
        case 47: {
            if (!kernel() && !(cp0.reg[12] & (1 << 28))) return Coprocessor;
            uint32_t pa;
            if (auto f = translate(a + imm, false, pa)) return f;
            if ((rt & 3) < 2) access(rt & 1 ? MipsBus::Read : MipsBus::Fetch, a + imm, pa, 0, rt >> 2);
            ++cp0.decodeEpoch;
            break;
        }
        case 17: case 18: case 49: case 50: case 53: case 54:
        case 57: case 58: case 61: case 62: cop = major & 3; return Coprocessor;
        default: return transfer(major, a + imm, rt);
    }
    return Ok;
}

MipsCpu::Fault MipsCpu::transfer(unsigned op, uint64_t address, unsigned rt) {
    // U15509E section 2.1 reserves LL and SC on the VR4100 series.
    if (!config.llsc && (op == 48 || op == 52 || op == 56 || op == 60)) return Reserved;
    unsigned size;
    switch (op) {
        case 32: case 36: case 40: size = 1; break;
        case 33: case 37: case 41: size = 2; break;
        case 34: case 35: case 38: case 39: case 42: case 43: case 46:
        case 48: case 56: size = 4; break;
        case 26: case 27: case 44: case 45: case 52: case 55: case 60: case 63: size = 8; break;
        default: return Reserved;
    }
    const bool store = (op >= 40 && op < 48) || op >= 56;
    const bool left = op == 26 || op == 34 || op == 42 || op == 44;
    const bool right = op == 27 || op == 38 || op == 45 || op == 46;
    const unsigned offset = address & (size - 1);
    if (offset && !left && !right) {
        badAddress = address;
        return store ? StoreAddress : LoadAddress;
    }
    uint32_t addr;
    if (auto f = translate(address, store, addr)) return f;
    if ((cp0.reg[18] & (store ? 1 : 2)) && !cp0.reg[19] &&
        (addr >> 3) == (cp0.reg[18] >> 3)) return Watch;
    if (left) addr -= offset;
    const unsigned bytes = left ? offset + 1 : right ? size - offset : size;
    const unsigned shift = left ? 8 * (size - bytes) : 0;
    if (store) {
        const bool conditional = op == 56 || op == 60;
        const bool success = !conditional || (linked && reservation == addr);
        if (success && !bus.write(addr, bytes, r[rt] >> shift)) return DataBus;
        if (timed && success) access(MipsBus::Write, left ? address - offset : address, addr, bytes);
        linked = false;
        if (conditional) r[rt] = success;
    } else {
        uint64_t value;
        if (!bus.read(addr, bytes, value)) return DataBus;
        if (timed) access(MipsBus::Read, left ? address - offset : address, addr, bytes);
        if (left || right) {
            const uint64_t mask = (UINT64_MAX >> (64 - 8 * bytes)) << shift;
            value = (r[rt] & ~mask) | (value << shift);
        }
        if (op == 32) value = int8_t(value);
        if (op == 33) value = int16_t(value);
        if (size == 4 && op != 39) value = word(value);
        if (op == 48 || op == 52) {
            linked = true;
            reservation = addr;
        }
        r[rt] = value;
    }
    return Ok;
}
