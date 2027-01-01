#ifndef FROND_NOKIA_E90_SECURE_H
#define FROND_NOKIA_E90_SECURE_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "CPU.h"
#include "MMU.h"
#include "mem.h"

// The E90's kernel calls the OMAP2420's on-chip secure side through one Thumb routine in SecLdd. That side isn't
// emulated, so these answer the calls in its place as a blank phone's would, with a made up key. Nothing is kept
// between calls, every answer comes from the guest's own registers and memory.
namespace nokiaE90Secure {
constexpr uint32_t gateway = 0xcb1eed00;

// The answers go by return addresses in this one core, 300.34.84, so nothing is answered on any other.
inline bool knownCore(const std::vector<uint8_t>& core) {
    constexpr size_t coreBytes = 20230144;
    // The jump to the gateway, and the calls before the return addresses used below.
    constexpr std::pair<uint32_t, uint32_t> code[] = {
        {0x113418, 0xe8bd4070}, {0x11341c, 0xe12fff1c}, {0x114070, 0xebfffcc3}, {0x114074, 0xe3500007},
        {0x114330, 0xebfffc13}, {0x11446c, 0xebfffbc4}, {0x114668, 0xebfffb45}};
    if (core.size() != coreBytes) return false;
    return std::all_of(std::begin(code), std::end(code), [&](const auto& word) {
        const auto* at = core.data() + word.first;
        return (at[0] | at[1] << 8 | at[2] << 16 | uint32_t(at[3]) << 24) == word.second;
    });
}

// AES-128, encrypting one block at a time (FIPS-197).
class Aes128 {
   public:
    using Block = std::array<uint8_t, 16>;

    explicit Aes128(const Block& key) {
        uint8_t p = 1, q = 1;
        do {  // p goes through every value but zero and q is its inverse.
            p = uint8_t(p ^ (p << 1) ^ ((p >> 7) * 0x1b));
            q ^= q << 1;
            q ^= q << 2;
            q ^= q << 4;
            if (q & 0x80) q ^= 0x09;
            uint8_t value = q, turned = q;
            for (int i = 0; i < 4; ++i) {
                turned = uint8_t((turned << 1) | (turned >> 7));
                value ^= turned;
            }
            sbox[p] = value ^ 0x63;
        } while (p != 1);
        sbox[0] = 0x63;

        std::copy(key.begin(), key.end(), keys.begin());
        uint8_t round = 1;
        for (size_t i = 16; i < keys.size(); i += 4) {
            uint8_t t[4];
            std::copy_n(&keys[i - 4], 4, t);
            if (i % 16 == 0) {
                std::rotate(t, t + 1, t + 4);
                for (auto& byte : t) byte = sbox[byte];
                t[0] ^= round;
                round = doubled(round);
            }
            for (size_t j = 0; j < 4; ++j) keys[i + j] = keys[i - 16 + j] ^ t[j];
        }
    }

    void encrypt(Block& block) const {
        addKey(block, 0);
        for (unsigned round = 1; round <= 10; ++round) {
            Block s;
            for (unsigned i = 0; i < 16; ++i) s[i] = sbox[block[(i + 4 * (i % 4)) % 16]];
            if (round < 10) {
                for (unsigned c = 0; c < 16; c += 4) {
                    const uint8_t all = s[c] ^ s[c + 1] ^ s[c + 2] ^ s[c + 3], first = s[c];
                    for (unsigned r = 0; r < 4; ++r)
                        s[c + r] ^= all ^ doubled(s[c + r] ^ (r < 3 ? s[c + r + 1] : first));
                }
            }
            block = s;
            addKey(block, round);
        }
    }

   private:
    static uint8_t doubled(uint8_t x) { return uint8_t((x << 1) ^ ((x >> 7) * 0x1b)); }
    void addKey(Block& block, unsigned round) const {
        for (unsigned i = 0; i < 16; ++i) block[i] ^= keys[round * 16 + i];
    }

    std::array<uint8_t, 256> sbox{};
    std::array<uint8_t, 176> keys{};
};

inline bool access(ArmCpu* cpu, uint32_t address, unsigned size, bool write, void* data) {
    const auto at = mmuTranslateInspect(cpuGetMMU(cpu), address, write);
    return MMU_TRANSLATE_RESULT_OK(at) && memAccess(cpuGetMem(cpu), MMU_TRANSLATE_RESULT_PA(at), size, write, data);
}

inline uint32_t load(ArmCpu* cpu, uint32_t address) {
    uint32_t value = 0;
    return access(cpu, address, 4, false, &value) ? value : 0;
}

inline bool store(ArmCpu* cpu, uint32_t address, uint32_t value) { return access(cpu, address, 4, true, &value); }

// PA_CRYPT operation 3 seals a client's data with the phone's own key. Here that's a CBC-MAC of the input under
// the made up key, stretched to the length asked for, so the same input always gives the same output.
inline void seal(ArmCpu* cpu) {
    static const Aes128 aes({'F', 'r', 'o', 'n', 'd', 'E', '9', '0', 'O', 'm', 'a', 'p', '2', '4', '2', '0'});
    constexpr uint32_t limit = 0x1800;
    // r4 is the result (status, output, output length), r10 the input and r11 the output. The caller's saved r7
    // is the request.
    const uint32_t result = cpuGetRegExternal(cpu, 4);
    const uint32_t input = cpuGetRegExternal(cpu, 10), output = cpuGetRegExternal(cpu, 11);
    const uint32_t request = load(cpu, cpuGetRegExternal(cpu, 13) + 12);
    const uint32_t inputBytes = load(cpu, request + 0x10), outputBytes = load(cpu, request + 0x14);
    if (!inputBytes || !outputBytes || inputBytes > limit || outputBytes > limit) return;

    Aes128::Block mac{};
    for (unsigned i = 0; i < 4; ++i) mac[i] = uint8_t(inputBytes >> (8 * i));
    aes.encrypt(mac);
    for (uint32_t i = 0; i < inputBytes; ++i) {
        uint8_t byte = 0;
        if (!access(cpu, input + i, 1, false, &byte)) return;
        mac[i % 16] ^= byte;
        if (i % 16 == 15 || i + 1 == inputBytes) aes.encrypt(mac);
    }
    Aes128::Block block{};
    for (uint32_t i = 0; i < outputBytes; ++i) {
        if (i % 16 == 0) {
            block = mac;
            for (unsigned k = 0; k < 4; ++k) block[k] ^= uint8_t((i / 16 + 1) >> (8 * k));
            aes.encrypt(block);
        }
        if (!access(cpu, output + i, 1, true, &block[i % 16])) return;
    }
    if (store(cpu, result + 8, outputBytes)) store(cpu, result, 1);
}

// Answers the call the CPU is about to make and returns to its caller. False if the code there isn't SecLdd's,
// which leaves the guest to run it.
inline bool answer(ArmCpu* cpu) {
    // b.n to the next line; push {lr}; bl 0xcb1eeea0; pop {pc}
    if (load(cpu, gateway) != 0xb500e7ff || load(cpu, gateway + 4) != 0xf8ccf000 ||
        (load(cpu, gateway + 8) & 0xffff) != 0xbd00)
        return false;

    const uint32_t back = cpuGetRegExternal(cpu, 14);
    switch (back) {
        // Three checks of the secure side's state. Their result word is still in a register, and 1 is ready.
        case 0x80114334: store(cpu, cpuGetRegExternal(cpu, 6), 1); break;
        case 0x8011466c:
        case 0x80114470: store(cpu, cpuGetRegExternal(cpu, 5), 1); break;
        case 0x80114074: seal(cpu); break;
    }
    // 1 is success for every call.
    cpuSetReg(cpu, 0, 1);
    const uint32_t cpsr = cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR);
    cpuSetReg(cpu, ARM_REG_NUM_CPSR, back & 1 ? cpsr | ARM_SR_T : cpsr & ~uint32_t(ARM_SR_T));
    cpuSetReg(cpu, 15, back & ~1u);
    return true;
}
}  // namespace nokiaE90Secure

#endif
