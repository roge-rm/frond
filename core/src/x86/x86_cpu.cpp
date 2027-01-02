#include "x86_cpu.h"

#include <algorithm>
#include <limits>

namespace frond::x86 {
namespace {
constexpr uint32_t elanSignature = 0x4a0;  // Am486 model A, stepping zero.

constexpr uint32_t mask(unsigned bytes) {
    return bytes == 4 ? 0xffffffffu : (1u << (bytes * 8)) - 1;
}

constexpr uint32_t sign(unsigned bytes) { return 1u << (bytes * 8 - 1); }

constexpr uint32_t extend(uint32_t value, unsigned bytes) {
    return (value ^ sign(bytes)) - sign(bytes);
}

constexpr int64_t signedValue(uint32_t value, unsigned bytes) {
    return (value & sign(bytes)) ? int64_t(value) - (int64_t{1} << (bytes * 8))
                                 : int64_t(value);
}

constexpr bool parity(uint32_t byte) {
    byte ^= byte >> 4;
    return (0x9669u >> (byte & 15)) & 1;
}

constexpr bool isCode(const Segment& segment) { return (segment.attr & 0x18) == 0x18; }
constexpr bool isData(const Segment& segment) { return (segment.attr & 0x18) == 0x10; }
constexpr unsigned dpl(const Segment& segment) { return (segment.attr >> 5) & 3; }
}

CodeView Bus::codeBytes(uint32_t) { return {}; }
uint32_t Bus::in(uint16_t, unsigned bytes) { return mask(bytes); }
void Bus::out(uint16_t, unsigned, uint32_t) {}

Cpu::Cpu(Bus& bus, Model model, Engine engine)
    : bus(bus), model(model), decodedCache(engine == Engine::fast ? 1024 : 0) {
    reset();
}

void Cpu::reset() {
    shutdown = false;
    s = {};
    s.segments[CS] = {0xf000, 0xffff0000, 0xffff, 0x9b};
    s.ldtr = s.tr = {0, 0, 0, 0};
    s.cr0 = model == Model::i486 ? 0x60000010 : 0x10;
    s.regs[EDX] = model == Model::i486 ? elanSignature : 0x300;
    s.dr[6] = 0xffff0ff0;
    s.dr[7] = 0x400;
    opcode = faultVector = 0;
    fetched = 0;
    instructionAddress = linearIp();
}

bool Cpu::restore(const State& state) {
    if (((state.cr0 & 0x80000001) == 0x80000000) || (state.eflags & VM) ||
        !(state.eflags & 2) || state.interruptShadow > afterSs) return false;
    shutdown = false;
    s = state;
    for (auto& slot : decodedCache) slot.length = 0;
    fastFetching = false;
    opcode = faultVector = 0;
    fetched = 0;
    instructionAddress = linearIp();
    return true;
}

// The 386 and Am486 use two levels of 4 KiB pages. Walk on each access so
// CR3 changes and INVLPG never leave a stale translation in the decoder.
uint32_t Cpu::translate(uint32_t linear, bool write, bool system) const {
    const bool user = !system && cpl() == 3;
    const auto access = uint16_t((write ? 2 : 0) | (user ? 4 : 0));
    const auto directory = (s.cr3 & ~0xfffu) + (linear >> 22) * 4;
    const auto pde = bus.read(directory, 4);
    if (!(pde & 1)) throw Fault{14, access, linear};
    const auto table = (pde & ~0xfffu) + ((linear >> 12) & 1023) * 4;
    const auto pte = bus.read(table, 4);
    if (!(pte & 1)) throw Fault{14, access, linear};
    const bool protectWrites = user || (model == Model::i486 && (s.cr0 & 0x10000));
    if ((user && !(pde & pte & 4)) || (write && protectWrites && !(pde & pte & 2)))
        throw Fault{14, uint16_t(access | 1), linear};
    if (!(pde & 0x20)) bus.write(directory, 4, pde | 0x20);
    const auto updated = pte | 0x20 | (write ? 0x40 : 0);
    if (updated != pte) bus.write(table, 4, updated);
    return (pte & ~0xfffu) | (linear & 0xfff);
}

uint32_t Cpu::readPaged(uint32_t address, unsigned bytes, bool system, bool modify) const {
    const auto physical = translate(address, modify, system);
    const unsigned first = 4096 - (address & 4095);
    if (bytes <= first) return bus.read(physical, bytes);
    const auto next = translate(address + first, modify, system);
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        value |= bus.read(i < first ? physical + i : next + i - first, 1) << (8 * i);
    return value;
}

void Cpu::writePaged(uint32_t address, unsigned bytes, uint32_t value, bool system) {
    const auto physical = translate(address, true, system);
    const unsigned first = 4096 - (address & 4095);
    if (bytes <= first) return bus.write(physical, bytes, value);
    // Check the second page before changing the first one.
    const auto next = translate(address + first, true, system);
    for (unsigned i = 0; i < bytes; ++i)
        bus.write(i < first ? physical + i : next + i - first, 1, uint8_t(value >> (8 * i)));
}

void Cpu::checkWrite(uint32_t address, unsigned bytes) const {
    if (!paging()) return;
    translate(address, true, false);
    const unsigned first = 4096 - (address & 4095);
    if (bytes > first) translate(address + first, true, false);
}

uint32_t Cpu::fetch(unsigned bytes) {
    if (fetched + bytes > 15) throw Fault{13, 0};
    if (fastFetching) {
        uint32_t value = 0;
        for (unsigned i = 0; i < bytes; ++i) value |= uint32_t(instructionBytes[fetched++]) << (i * 8);
        s.eip += bytes;
        return value;
    }
    const uint32_t address = memoryAddress({0, CS, s.eip, false}, bytes, false, true);
    const uint32_t value = readLinear(address, bytes) & mask(bytes);
    s.eip += bytes;
    for (unsigned i = 0; i < bytes; ++i) instructionBytes[fetched++] = uint8_t(value >> (i * 8));
    return value;
}

uint32_t Cpu::getReg(unsigned index, unsigned bytes) const {
    if (bytes == 1 && index >= 4) return (s.regs[index - 4] >> 8) & 0xff;
    return s.regs[index] & mask(bytes);
}

void Cpu::setReg(unsigned index, unsigned bytes, uint32_t value) {
    if (bytes == 1 && index >= 4) {
        s.regs[index - 4] = (s.regs[index - 4] & ~0xff00u) | ((value & 0xff) << 8);
        return;
    }
    s.regs[index] = (s.regs[index] & ~mask(bytes)) | (value & mask(bytes));
}

Cpu::Operand Cpu::decode(unsigned modrm) {
    const unsigned mode = modrm >> 6, rm = modrm & 7;
    if (mode == 3) return {rm, 0, 0, true};
    uint32_t address = 0;
    unsigned segment = DS;
    if (addressBytes == 2) {
        switch (rm) {
            case 0: address = s.regs[EBX] + s.regs[ESI]; break;
            case 1: address = s.regs[EBX] + s.regs[EDI]; break;
            case 2: address = s.regs[EBP] + s.regs[ESI]; segment = SS; break;
            case 3: address = s.regs[EBP] + s.regs[EDI]; segment = SS; break;
            case 4: address = s.regs[ESI]; break;
            case 5: address = s.regs[EDI]; break;
            case 6:
                if (mode == 0) address = fetch(2);
                else { address = s.regs[EBP]; segment = SS; }
                break;
            case 7: address = s.regs[EBX]; break;
        }
    } else {
        unsigned base = rm;
        if (rm == ESP) {
            const unsigned sib = fetch();
            const unsigned index = (sib >> 3) & 7;
            if (index != ESP) address = s.regs[index] << (sib >> 6);
            base = sib & 7;
        }
        if (mode == 0 && base == EBP) address += fetch(4);
        else {
            address += s.regs[base];
            if (base == EBP || base == ESP) segment = SS;
        }
    }
    if (mode == 1) address += extend(fetch(), 1);
    if (mode == 2) address += fetch(addressBytes);
    if (segmentOverride >= 0) segment = unsigned(segmentOverride);
    return {0, segment, address & mask(addressBytes), false};
}

uint32_t Cpu::memoryAddress(const Operand& operand, unsigned bytes, bool write, bool instruction) const {
    const auto& segment = s.segments[operand.segment];
    const uint8_t failure = operand.segment == SS ? 12 : 13;
    const uint64_t end = uint64_t(operand.offset) + bytes - 1;
    const bool expandDown = isData(segment) && (segment.attr & 4);
    if (expandDown ? operand.offset <= segment.limit ||
                         end > mask(segment.wide() ? 4 : 2)
                   : end > segment.limit)
        throw Fault{failure, 0};
    if (protectedMode() &&
        (!(segment.attr & 0x80) ||
         (write && (!isData(segment) || !(segment.attr & 2))) ||
         (!write && !instruction && isCode(segment) && !(segment.attr & 2))))
        throw Fault{failure, 0};
    return segment.base + operand.offset;
}

uint32_t Cpu::get(Operand operand, unsigned bytes, bool modify) {
    if (operand.reg) return getReg(operand.index, bytes);
    // A read-modify-write checks write access before reading either page.
    const auto address = memoryAddress(operand, bytes, modify);
    return readLinear(address, bytes, false, modify) & mask(bytes);
}

void Cpu::put(Operand operand, unsigned bytes, uint32_t value) {
    if (operand.reg) setReg(operand.index, bytes, value);
    else writeLinear(memoryAddress(operand, bytes, true), bytes, value & mask(bytes));
}

void Cpu::push(unsigned bytes, uint32_t value) {
    const unsigned width = s.segments[SS].wide() ? 4 : 2;
    const auto offset = (getReg(ESP, width) - bytes) & mask(width);
    put({0, SS, offset, false}, bytes, value);
    setReg(ESP, width, offset);
}

uint32_t Cpu::pop(unsigned bytes) {
    const unsigned width = s.segments[SS].wide() ? 4 : 2;
    const auto offset = getReg(ESP, width);
    const auto value = get({0, SS, offset, false}, bytes);
    setReg(ESP, width, offset + bytes);
    return value;
}

Segment Cpu::descriptor(uint16_t selector) const {
    const bool local = selector & 4;
    const uint16_t error = selector & ~3u;
    if (local && !(s.ldtr.attr & 0x80)) throw Fault{13, error};
    const uint32_t base = local ? s.ldtr.base : s.gdtr.base;
    const uint32_t limit = local ? s.ldtr.limit : s.gdtr.limit;
    const unsigned offset = selector & 0xfff8;
    if (offset + 7 > limit) throw Fault{13, error};
    const uint32_t lower = readLinear(base + offset, 4, true);
    const uint32_t upper = readLinear(base + offset + 4, 4, true);
    uint32_t length = (lower & 0xffff) | (upper & 0xf0000);
    if (upper & 0x800000) length = (length << 12) | 0xfff;
    return {selector, (lower >> 16) | ((upper & 0xff) << 16) | (upper & 0xff000000),
            length, uint16_t((upper >> 8) & 0xf0ff)};
}

void Cpu::loadSegment(unsigned index, uint16_t selector) {
    if (!protectedMode()) {
        auto& segment = s.segments[index];
        segment.selector = selector;
        segment.base = uint32_t(selector) << 4;
        if (index == CS) segment.attr = 0x9b;
        return;
    }
    const uint16_t error = selector & ~3u;
    if (error == 0) {
        if (index == CS || index == SS) throw Fault{13, 0};
        s.segments[index] = {selector, 0, 0, 0};
        return;
    }
    const unsigned rpl = selector & 3, level = cpl();
    auto entry = descriptor(selector);
    if (index == CS) {
        if (!isCode(entry) || ((entry.attr & 4) ? dpl(entry) > level :
                              (dpl(entry) != level || rpl > level))) throw Fault{13, error};
        entry.selector = error | level;
    } else if (index == SS) {
        if (!isData(entry) || !(entry.attr & 2) || rpl != level || dpl(entry) != level)
            throw Fault{13, error};
    } else if (!(isData(entry) || (isCode(entry) && (entry.attr & 2))) ||
               (!(isCode(entry) && (entry.attr & 4)) && (rpl > dpl(entry) || level > dpl(entry)))) {
        throw Fault{13, error};
    }
    if (!(entry.attr & 0x80)) throw Fault{uint8_t(index == SS ? 12 : 11), error};
    if (!(entry.attr & 1)) {
        const auto base = (selector & 4) ? s.ldtr.base : s.gdtr.base;
        writeLinear(base + (selector & 0xfff8) + 5, 1, (entry.attr | 1) & 0xff, true);
        entry.attr |= 1;
    }
    s.segments[index] = entry;
}

void Cpu::jump(uint32_t offset, unsigned bytes) {
    offset &= mask(bytes);
    if (offset > s.segments[CS].limit) throw Fault{13, 0};
    s.eip = offset;
}

void Cpu::farJump(uint16_t selector, uint32_t offset) {
    loadSegment(CS, selector);
    jump(offset, 4);
}

void Cpu::vector(uint8_t number, bool software, bool hasError, uint16_t error) {
    const auto flags = s.eflags;
    const auto cs = s.segments[CS].selector;
    const auto ip = s.eip;
    if (!protectedMode()) {
        const unsigned offset = unsigned(number) * 4;
        if (offset + 3 > s.idtr.limit) throw Fault{13, 0};
        const auto handler = readLinear(s.idtr.base + offset, 4, true);
        push(2, flags);
        push(2, cs);
        push(2, ip);
        farJump(handler >> 16, handler & 0xffff);
        s.eflags &= ~(IF | TF | AC);
    } else {
        const unsigned offset = unsigned(number) * 8;
        const uint16_t idtError = uint16_t(offset + 2);
        if (offset + 7 > s.idtr.limit) throw Fault{13, idtError};
        const auto lower = readLinear(s.idtr.base + offset, 4, true);
        const auto upper = readLinear(s.idtr.base + offset + 4, 4, true);
        const unsigned type = (upper >> 8) & 31;
        if (type != 6 && type != 7 && type != 14 && type != 15) throw Fault{13, idtError};
        if (software && (((upper >> 13) & 3) < cpl())) throw Fault{13, idtError};
        if (!(upper & 0x8000)) throw Fault{11, idtError};
        const unsigned width = type >= 14 ? 4 : 2;
        const uint32_t target = (lower & 0xffff) | (width == 4 ? upper & 0xffff0000 : 0);
        const auto selector = uint16_t(lower >> 16);
        const auto handler = descriptor(selector);
        if (!isCode(handler) || dpl(handler) != cpl()) throw Fault{13, uint16_t(selector & ~3u)};
        if (target > handler.limit) throw Fault{13, 0};
        push(width, flags);
        push(width, cs);
        push(width, ip);
        if (hasError) push(width, error);
        farJump(selector & ~3u, target);
        s.eflags &= ~(TF | NT | RF | VM);
        if ((type & 1) == 0) s.eflags &= ~IF;
    }
    s.halted = false;
    s.interruptShadow = 0;
}

bool Cpu::interrupt(uint8_t number) {
    if (!(s.eflags & IF) || s.interruptShadow) return false;
    return deliverExternal(number);
}

bool Cpu::nmi() {
    if (s.nmiBlocked || s.interruptShadow == afterSs || !deliverExternal(2)) return false;
    s.nmiBlocked = true;
    return true;
}

bool Cpu::deliverExternal(uint8_t number) {
    const State entry = s;
    try {
        vector(number, false);
        s.cycles += 20;
        return true;
    } catch (Fault fault) {
        raiseFault(entry, fault);
        return true;
    }
}

void Cpu::flagsFromStack(uint32_t value, unsigned bytes) {
    uint32_t change = 0x7fd5;
    if (bytes == 4 && model == Model::i486) change |= AC | (1u << 21);  // Élan has a writable CPUID bit.
    if (cpl() != 0) change &= ~IOPL;
    if (cpl() > ((s.eflags & IOPL) >> 12)) change &= ~IF;
    s.eflags = (s.eflags & ~change) | (value & change) | 2;
}

void Cpu::setFlag(uint32_t flag, bool value) {
    if (value) s.eflags |= flag;
    else s.eflags &= ~flag;
}

void Cpu::setSzp(uint32_t value, unsigned bytes) {
    value &= mask(bytes);
    setFlag(SF, value & sign(bytes));
    setFlag(ZF, value == 0);
    setFlag(PF, parity(value));
}

uint32_t Cpu::alu(unsigned op, unsigned bytes, uint32_t lhs, uint32_t rhs) {
    const uint32_t carry = (op == 2 || op == 3) && (s.eflags & CF);
    uint32_t result = 0;
    switch (op) {
        case 0: case 2: {
            const uint64_t sum = uint64_t(lhs) + rhs + carry;
            result = uint32_t(sum);
            setFlag(CF, sum > mask(bytes));
            setFlag(OF, (~(lhs ^ rhs) & (lhs ^ result)) & sign(bytes));
            setFlag(AF, (lhs ^ rhs ^ result) & 16);
            break;
        }
        case 3: case 5: case 7:
            result = lhs - rhs - carry;
            setFlag(CF, lhs < uint64_t(rhs) + carry);
            setFlag(OF, ((lhs ^ rhs) & (lhs ^ result)) & sign(bytes));
            setFlag(AF, (lhs ^ rhs ^ result) & 16);
            break;
        case 1: result = lhs | rhs; break;
        case 4: result = lhs & rhs; break;
        case 6: result = lhs ^ rhs; break;
    }
    if (op == 1 || op == 4 || op == 6) s.eflags &= ~(CF | OF | AF);
    setSzp(result, bytes);
    return result & mask(bytes);
}

bool Cpu::condition(unsigned code) const {
    const auto f = s.eflags;
    bool result = false;
    switch (code >> 1) {
        case 0: result = f & OF; break;
        case 1: result = f & CF; break;
        case 2: result = f & ZF; break;
        case 3: result = f & (CF | ZF); break;
        case 4: result = f & SF; break;
        case 5: result = f & PF; break;
        case 6: result = bool(f & SF) != bool(f & OF); break;
        case 7: result = (f & ZF) || (bool(f & SF) != bool(f & OF)); break;
    }
    return result != bool(code & 1);
}

Cpu::Decoded Cpu::decodeFast(CodeView code, bool wide) {
    Decoded decoded;
    decoded.wide = wide;
    decoded.width = decoded.addressWidth = wide ? 4 : 2;
    unsigned at = 0;
    while (at < code.size && at < 15) {
        if (code.data[at] == 0x66) decoded.width = wide ? 2 : 4;
        else if (code.data[at] == 0x67) decoded.addressWidth = wide ? 2 : 4;
        else break;
        ++at;
    }
    if (at == code.size || at == 15) return {};
    decoded.prefixLength = at;
    const unsigned op = code.data[at++];
    // These register operations and in-segment branches cannot fault after fetch.
    if ((op >= 0x40 && op <= 0x4f) || (op >= 0x90 && op <= 0x99) ||
        op == 0x9e || op == 0x9f || op == 0xf5 || op == 0xf8 || op == 0xf9 ||
        op == 0xfc || op == 0xfd) {
    } else if (op == 0xe9 && decoded.width <= (wide ? 4 : 2)) {
        at += decoded.width;
    } else if (op == 0xc0 || op == 0xc1 || (op >= 0xd0 && op <= 0xd3)) {
        if (at == code.size || code.data[at++] < 0xc0) return {};
        if (op < 0xd0) ++at;
    } else if (op == 0xfe || op == 0xff) {
        // Only register INC and DEC.
        if (at == code.size || (code.data[at++] & 0xf0) != 0xc0) return {};
    } else if ((op >= 0x70 && op <= 0x7f) || (op >= 0xe0 && op <= 0xe3) || op == 0xeb) {
        ++at;
    } else if (op >= 0xb0 && op <= 0xbf) {
        at += op & 8 ? decoded.width : 1;
    } else if (op == 0xa8 || op == 0xa9 || (op < 0x40 && (op & 7) >= 4 && (op & 7) <= 5)) {
        at += op & 1 ? decoded.width : 1;
    } else if ((op < 0x40 && (op & 7) < 4) || (op >= 0x80 && op <= 0x8b)) {
        if (at == code.size || code.data[at++] < 0xc0) return {};
        if (op >= 0x80 && op <= 0x83) at += op == 0x81 ? decoded.width : 1;
    } else {
        return {};
    }
    if (at > code.size || at > decoded.bytes.size()) return {};
    decoded.length = at;
    std::copy_n(code.data, at, decoded.bytes.begin());
    return decoded;
}

bool Cpu::tryFast(unsigned& firstByte) {
    const auto& cs = s.segments[CS];
    const bool wide = cs.wide();
    // Full-size CS bounds make near branch targets safe. Keep unusual descriptor
    // types and all segment-limit faults on the Exact path.
    if (!isCode(cs) || !(cs.attr & 0x80) || cs.limit < mask(wide ? 4 : 2) || s.eip > cs.limit) return false;
    const auto address = linearIp();
    const auto code = bus.codeBytes(address);
    if (!code.size) return false;
    firstByte = code.data[0];
    auto& decoded = decodedCache[(address ^ (address >> 10)) & (decodedCache.size() - 1)];
    // Revalidate the actual mapping and bytes, including for RAM, before reuse.
    if (!decoded.length || decoded.address != address || decoded.wide != wide ||
        decoded.length > code.size ||
        !std::equal(decoded.bytes.begin(), decoded.bytes.begin() + decoded.length, code.data)) {
        const auto candidate = decodeFast(code, wide);
        if (!candidate.length) {
            // Keep the fault-capable interpreter, but fetch operands from this instruction's mapping.
            if (code.size >= instructionBytes.size() && uint64_t(s.eip) + instructionBytes.size() - 1 <= cs.limit &&
                uint64_t(address) + instructionBytes.size() - 1 <= UINT32_MAX) {
                std::copy_n(code.data, instructionBytes.size(), instructionBytes.begin());
                fastFetching = true;
            }
            return false;
        }
        decoded = candidate;
        decoded.address = address;
    }
    if (uint64_t(s.eip) + decoded.length - 1 > cs.limit) return false;

    instructionAddress = address;
    instructionWide = wide;
    start = s.eip;
    fetched = unsigned(decoded.prefixLength) + 1;
    operandBytes = decoded.width;
    addressBytes = decoded.addressWidth;
    stackBytes = s.segments[SS].wide() ? 4 : 2;
    repeat = 0;
    lock = false;
    segmentOverride = -1;
    faultVector = 0;
    instructionBytes = decoded.bytes;
    opcode = instructionBytes[decoded.prefixLength];
    s.eip += fetched;
    s.interruptShadow = unshadowed;
    fastFetching = true;
    execute(opcode);
    fastFetching = false;
    s.cycles += 2 + fetched;
    ++s.instructions;
    ++fastInstructions;
    return true;
}

StepResult Cpu::step() {
    if (shutdown) return StepResult::fault;
    if (s.halted) return StepResult::halted;
    fastFetching = false;
    unsigned firstByte = 256;
    if (!decodedCache.empty() && !paging() && tryFast(firstByte)) return StepResult::executed;
    const State entry = s;
    instructionAddress = linearIp();
    instructionWide = s.segments[CS].wide();
    start = s.eip;
    opcode = faultVector = 0;
    fetched = repeat = 0;
    lock = false;
    segmentOverride = -1;
    operandBytes = addressBytes = s.segments[CS].wide() ? 4 : 2;
    stackBytes = s.segments[SS].wide() ? 4 : 2;
    try {
        unsigned op;
        if (firstByte < 256) {
            op = firstByte;
            instructionBytes[fetched++] = uint8_t(firstByte);
            ++s.eip;
        } else {
            op = fetch();
        }
        for (;; op = fetch()) {
            switch (op) {
                case 0x26: segmentOverride = ES; break;
                case 0x2e: segmentOverride = CS; break;
                case 0x36: segmentOverride = SS; break;
                case 0x3e: segmentOverride = DS; break;
                case 0x64: segmentOverride = FS; break;
                case 0x65: segmentOverride = GS; break;
                case 0x66: operandBytes = s.segments[CS].wide() ? 2 : 4; break;
                case 0x67: addressBytes = s.segments[CS].wide() ? 2 : 4; break;
                case 0xf0: lock = true; break;
                case 0xf2: case 0xf3: repeat = op; break;
                default: goto decoded;
            }
        }
    decoded:
        opcode = op;
        s.interruptShadow = unshadowed;
        if (!execute(op)) throw Fault{6, 0};
        s.cycles += 2 + fetched;
        if (!repeat || s.eip != start) ++s.instructions;
        return s.halted ? StepResult::halted : StepResult::executed;
    } catch (Fault fault) {
        return raiseFault(entry, fault);
    }
}

StepResult Cpu::raiseFault(const State& entry, Fault fault) {
    const auto contributory = [](unsigned number) {
        return number == 0 || (number >= 9 && number <= 13);
    };
    const bool nmiBlocked = s.nmiBlocked;
    auto cr2 = entry.cr2;
    for (;;) {
        s = entry;
        s.nmiBlocked = nmiBlocked;
        if (fault.vector == 14) cr2 = fault.address;
        s.cr2 = cr2;
        faultVector = fault.vector;
        try {
            vector(fault.vector, false, fault.vector == 8 || (fault.vector >= 10 && fault.vector <= 14),
                   fault.error);
            s.cycles += 20;
            return StepResult::executed;
        } catch (Fault next) {
            if (next.vector == 14) cr2 = next.address;
            if (fault.vector == 8) {
                s = entry;
                s.cr2 = cr2;
                s.cycles += 20;
                shutdown = true;
                return StepResult::fault;
            }
            // 80386 PRM table 9-4. A benign exception can give way to another fault.
            const bool second = contributory(next.vector);
            const bool doubleFault = (contributory(fault.vector) && second) ||
                                     (fault.vector == 14 && (second || next.vector == 14));
            fault = doubleFault ? Fault{8, 0} : next;
        }
    }
}

#include "x86_execute.ipp"
#include "x86_extended.ipp"

}
