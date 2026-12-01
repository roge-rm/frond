// Frond SH-3 decoder.
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <cstdint>

namespace Dynarmic::SH3 {

enum class Op : uint8_t {
    illegal,
    storeIndexed, loadIndexed, storeDisplacement, loadDisplacement,
    storeIndirect, storePredecrement, loadIndirect, loadPostincrement,
    storeR0Displacement, loadR0Displacement, storeGbr, loadGbr,
    loadPcWord, loadPcLong, mova, movImmediate, movRegister, movT,
    addImmediate, add, addC, addV, sub, subC, subV, neg, negC,
    cmpEq, cmpHs, cmpGe, cmpHi, cmpGt, cmpStr, cmpPz, cmpPl, cmpImmediate,
    test, bitAnd, bitXor, bitOr, bitNot, testImmediate, andImmediate, xorImmediate, orImmediate,
    testMemory, andMemory, xorMemory, orMemory, tas,
    div0s, div0u, div1, mulLong, mulUnsignedWord, mulSignedWord, dmulUnsigned, dmulSigned, macLong, macWord,
    decrementTest, extract, swapByte, swapWord, zeroByte, zeroWord, extendByte, extendWord,
    rotateLeft, rotateRight, rotateCarryLeft, rotateCarryRight,
    shiftLeft, shiftRight, shiftArithmeticRight, shiftLeft2, shiftLeft8, shiftLeft16,
    shiftRight2, shiftRight8, shiftRight16, shiftArithmeticDynamic, shiftLogicalDynamic,
    storeControl, storeControlMemory, loadControl, loadControlMemory, storeGbrRegister, loadGbrRegister,
    storeSystem, storeSystemMemory, loadSystem, loadSystemMemory,
    clearMac, clearS, setS, clearT, setT, loadTlb, nop, prefetch, sleep,
    // PC-changing instructions are forbidden in a taken delay slot.
    bt, bf, btDelay, bfDelay, bra, bsr, braf, bsrf, jmp, jsr, rts, rte, trapa,
};

// SH7707 hardware manual §2.4.2, excluding unused encodings.
constexpr Op decode(uint16_t ins) {
    const auto low = ins & 0xf;
    const auto fields = ins & 0xff;
    const unsigned reg = (ins >> 4) & 0xf;
    switch (ins >> 12) {
        case 0:
            switch (low) {
                case 2: return reg == 1 ? Op::storeGbrRegister :
                               (reg <= 4 || reg >= 8) ? Op::storeControl : Op::illegal;
                case 3:
                    switch (reg) {
                        case 0: return Op::bsrf;
                        case 2: return Op::braf;
                        case 8: return Op::prefetch;
                        default: return Op::illegal;
                    }
                case 4: case 5: case 6: return Op::storeIndexed;
                case 7: return Op::mulLong;
                case 9:
                    if (reg == 2) return Op::movT;
                    if (ins == 0x0009) return Op::nop;
                    if (ins == 0x0019) return Op::div0u;
                    return Op::illegal;
                case 10: return reg <= 2 ? Op::storeSystem : Op::illegal;
                case 12: case 13: case 14: return Op::loadIndexed;
                case 15: return Op::macLong;
                default: break;
            }
            switch (ins) {
                case 0x0008: return Op::clearT;
                case 0x0018: return Op::setT;
                case 0x0028: return Op::clearMac;
                case 0x0038: return Op::loadTlb;
                case 0x0048: return Op::clearS;
                case 0x0058: return Op::setS;
                case 0x000b: return Op::rts;
                case 0x001b: return Op::sleep;
                case 0x002b: return Op::rte;
                default: return Op::illegal;
            }
        case 1: return Op::storeDisplacement;
        case 2:
            switch (low) {
                case 0: case 1: case 2: return Op::storeIndirect;
                case 4: case 5: case 6: return Op::storePredecrement;
                case 7: return Op::div0s;
                case 8: return Op::test;
                case 9: return Op::bitAnd;
                case 10: return Op::bitXor;
                case 11: return Op::bitOr;
                case 12: return Op::cmpStr;
                case 13: return Op::extract;
                case 14: return Op::mulUnsignedWord;
                case 15: return Op::mulSignedWord;
                default: return Op::illegal;
            }
        case 3:
            switch (low) {
                case 0: return Op::cmpEq;
                case 2: return Op::cmpHs;
                case 3: return Op::cmpGe;
                case 4: return Op::div1;
                case 5: return Op::dmulUnsigned;
                case 6: return Op::cmpHi;
                case 7: return Op::cmpGt;
                case 8: return Op::sub;
                case 10: return Op::subC;
                case 11: return Op::subV;
                case 12: return Op::add;
                case 13: return Op::dmulSigned;
                case 14: return Op::addC;
                case 15: return Op::addV;
                default: return Op::illegal;
            }
        case 4:
            switch (low) {
                case 2: return reg <= 2 ? Op::storeSystemMemory : Op::illegal;
                case 3: return (reg <= 4 || reg >= 8) ? Op::storeControlMemory : Op::illegal;
                case 6: return reg <= 2 ? Op::loadSystemMemory : Op::illegal;
                case 7: return (reg <= 4 || reg >= 8) ? Op::loadControlMemory : Op::illegal;
                case 10: return reg <= 2 ? Op::loadSystem : Op::illegal;
                case 12: return Op::shiftArithmeticDynamic;
                case 13: return Op::shiftLogicalDynamic;
                case 14: return reg == 1 ? Op::loadGbrRegister :
                                (reg <= 4 || reg >= 8) ? Op::loadControl : Op::illegal;
                case 15: return Op::macWord;
                default: break;
            }
            switch (fields) {
                case 0x00: case 0x20: return Op::shiftLeft;
                case 0x01: return Op::shiftRight;
                case 0x04: return Op::rotateLeft;
                case 0x05: return Op::rotateRight;
                case 0x08: return Op::shiftLeft2;
                case 0x09: return Op::shiftRight2;
                case 0x0b: return Op::jsr;
                case 0x10: return Op::decrementTest;
                case 0x11: return Op::cmpPz;
                case 0x15: return Op::cmpPl;
                case 0x18: return Op::shiftLeft8;
                case 0x19: return Op::shiftRight8;
                case 0x1b: return Op::tas;
                case 0x21: return Op::shiftArithmeticRight;
                case 0x24: return Op::rotateCarryLeft;
                case 0x25: return Op::rotateCarryRight;
                case 0x28: return Op::shiftLeft16;
                case 0x29: return Op::shiftRight16;
                case 0x2b: return Op::jmp;
                default: return Op::illegal;
            }
        case 5: return Op::loadDisplacement;
        case 6:
            switch (low) {
                case 0: case 1: case 2: return Op::loadIndirect;
                case 3: return Op::movRegister;
                case 4: case 5: case 6: return Op::loadPostincrement;
                case 7: return Op::bitNot;
                case 8: return Op::swapByte;
                case 9: return Op::swapWord;
                case 10: return Op::negC;
                case 11: return Op::neg;
                case 12: return Op::zeroByte;
                case 13: return Op::zeroWord;
                case 14: return Op::extendByte;
                case 15: return Op::extendWord;
            }
            return Op::illegal;
        case 7: return Op::addImmediate;
        case 8:
            switch ((ins >> 8) & 0xf) {
                case 0: case 1: return Op::storeR0Displacement;
                case 4: case 5: return Op::loadR0Displacement;
                case 8: return Op::cmpImmediate;
                case 9: return Op::bt;
                case 11: return Op::bf;
                case 13: return Op::btDelay;
                case 15: return Op::bfDelay;
                default: return Op::illegal;
            }
        case 9: return Op::loadPcWord;
        case 10: return Op::bra;
        case 11: return Op::bsr;
        case 12:
            switch ((ins >> 8) & 0xf) {
                case 0: case 1: case 2: return Op::storeGbr;
                case 3: return Op::trapa;
                case 4: case 5: case 6: return Op::loadGbr;
                case 7: return Op::mova;
                case 8: return Op::testImmediate;
                case 9: return Op::andImmediate;
                case 10: return Op::xorImmediate;
                case 11: return Op::orImmediate;
                case 12: return Op::testMemory;
                case 13: return Op::andMemory;
                case 14: return Op::xorMemory;
                case 15: return Op::orMemory;
            }
            return Op::illegal;
        case 13: return Op::loadPcLong;
        case 14: return Op::movImmediate;
        default: return Op::illegal;
    }
}

// A new body opcode needs a write form before the SH-3 JIT can use it.
enum class GprWrite { none, r0, n, nAndM, unknown };

constexpr GprWrite jitGprWrite(Op op) {
    switch (op) {
        case Op::loadPcWord: case Op::loadPcLong: case Op::loadIndirect: case Op::loadIndexed:
        case Op::loadDisplacement: case Op::movImmediate: case Op::movRegister: case Op::movT:
        case Op::addImmediate: case Op::add: case Op::addC: case Op::addV: case Op::sub:
        case Op::subC: case Op::subV: case Op::neg: case Op::negC: case Op::bitAnd: case Op::bitXor:
        case Op::bitOr: case Op::bitNot: case Op::decrementTest: case Op::extract:
        case Op::swapByte: case Op::swapWord: case Op::zeroByte: case Op::zeroWord:
        case Op::extendByte: case Op::extendWord: case Op::rotateLeft: case Op::rotateRight:
        case Op::rotateCarryLeft: case Op::rotateCarryRight: case Op::shiftLeft:
        case Op::shiftRight: case Op::shiftArithmeticRight: case Op::shiftLeft2:
        case Op::shiftLeft8: case Op::shiftLeft16: case Op::shiftRight2: case Op::shiftRight8:
        case Op::shiftRight16: case Op::shiftArithmeticDynamic: case Op::shiftLogicalDynamic:
        case Op::storeSystem: case Op::storeGbrRegister: case Op::div1: return GprWrite::n;
        case Op::loadR0Displacement: case Op::loadGbr: case Op::mova:
        case Op::andImmediate: case Op::xorImmediate: case Op::orImmediate: return GprWrite::r0;
        case Op::loadPostincrement: return GprWrite::nAndM;
        case Op::cmpEq: case Op::cmpHs: case Op::cmpGe: case Op::cmpHi: case Op::cmpGt:
        case Op::cmpStr: case Op::cmpPz: case Op::cmpPl: case Op::cmpImmediate: case Op::test:
        case Op::testImmediate: case Op::mulLong: case Op::mulUnsignedWord: case Op::mulSignedWord:
        case Op::dmulUnsigned: case Op::dmulSigned: case Op::loadSystem: case Op::clearMac:
        case Op::clearS: case Op::setS: case Op::setT: case Op::clearT: case Op::div0s:
        case Op::div0u: case Op::nop: case Op::loadGbrRegister: return GprWrite::none;
        default: return GprWrite::unknown;
    }
}

constexpr bool isJitBody(Op op) { return jitGprWrite(op) != GprWrite::unknown; }

constexpr bool isRegisterLoad(Op op) {
    switch (op) {
        case Op::loadIndexed: case Op::loadDisplacement: case Op::loadIndirect:
        case Op::loadPostincrement: case Op::loadR0Displacement: case Op::loadGbr:
            return true;
        default: return false;
    }
}

constexpr bool isPcRelative(Op op) {
    return op == Op::loadPcWord || op == Op::loadPcLong || op == Op::mova;
}

constexpr bool isJitConditional(Op op) { return op >= Op::bt && op <= Op::bfDelay; }
constexpr bool branchesOnT(Op op) { return op == Op::bt || op == Op::btDelay; }

constexpr bool hasJitDelaySlot(Op op) {
    return op >= Op::btDelay && op <= Op::rts;
}

constexpr bool isJitDelaySlot(Op op) {
    return isJitBody(op) && !isPcRelative(op) && !isRegisterLoad(op);
}

}  // namespace Dynarmic::SH3
