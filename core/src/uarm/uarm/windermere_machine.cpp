#include "windermere_machine.h"

#include "psion_5mx_board.h"
#include "psion5_board.h"
#include "osaris_board.h"
#include "geofox_board.h"
#include "geofox_pccard.h"
#include "geofox_modem.h"
#include "netbook_ethernet.h"
#include "psion_wavelan.h"
#include "netpad_gsm.h"
#include "clps6700.h"
#include "audio_queue.h"
#include "psion7_board.h"
#include "netpad_board.h"
#include "psion7_keys.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "CPCrc.h"
#include "CPU.h"
#include "MMU.h"
#include "arm710_cost.h"
#include "arm920_state.h"
#include "machine_state_archive.h"
#include "RAM.h"
#include "ROM.h"
#include "rom_read_hook.h"
#include "mem.h"
#include "pace_patch.h"
#include "sa1100_cost.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "xscale_cost.h"

namespace {
    constexpr uint32_t cs1Base = 0x10000000, csSize = 0x10000000;
    // Most clocks one interpreter call runs, so timers and interrupts are seen this often.
    constexpr uint32_t batch = 256;
    // Most clocks one Fast span runs between looks at the clocks; events end spans before this.
    constexpr uint32_t fastSpan = 1u << 22;
    // Fast charges every instruction fastClocksNum / fastClocksDen clocks, Exact's average on EPOC's boot
    // (509M busy clocks for 143.9M instructions), so Original runs about as many instructions a second as a
    // real Revo. The cost model is off in Fast; one charge for translated blocks, the lean path and the
    // interpreter keeps Fast's results the same whichever of them ran an instruction.
    constexpr uint64_t fastClocksNum = 7, fastClocksDen = 2;
    constexpr uint32_t hz512k = 512000, hz2k = 2000, hz32k = 32768;

    // EPOC 1.06's register polls the poll skip takes, each found by its read's pc and the return address
    // into the loop, and only where the ROM holds the code (CRC-32 of each range, ROM at virtual 0x50000000):
    // - 0x5000434c and 0x500043dc: EKern's wait for the BQ2018's HDQ reply (0x50004320), which polls PD7
    //   (0x5000dd4c) and INTSR's raw bits (0x5000e100) until PD7 goes low (or high), a raw bit in 0x321e
    //   changes, or r5 passes 0xf9f. With no gauge on PD7 it runs to 0xf9f passes, 45 times a minute.
    // - 0x5000c998: a wait for TC2's raw interrupt bit (0x5000e10c with r0 0x200).
    // The same TC2 wait in the Series 5mx family's EPOC 1.05: 0x50009ac8 (0x5000b41c) in the Series 5mx UK 260
    // and MC218 259 ROMs, 0x5000bac8 (0x5000d41c) in both Pro 1.05 (319) images. The Pro's OS runs from DRAM, so
    // its code is checked through the MMU each time the loop is seen (dram) rather than in the ROM at start.
    // Between events INTSR and the port pins don't change, and these passes don't store, so a pass that
    // leaves the registers (bar the counter), CPSR and the cost model's tags as it found them repeats exactly.
    struct CodeRange { uint32_t from, to, crc; };
    struct PollLoop {
        uint32_t readPc, lr;
        int counter;     // the register counting passes, -1 for none
        uint32_t limit;  // the loop leaves once the counter passes this
        CodeRange code[4];
        bool dram;       // the code is in DRAM: checked at the loop, on a machine with boot flash
        uint32_t stackCaller = 0;  // saved return address for the Eiger wait
    };
    constexpr PollLoop windermerePollLoops[] = {
        {0x5000e104, 0x5000436c, 5, 0xf9f,
         {{0x5000434c, 0x5000438c, 0x0e37578d}, {0x50004454, 0x50004458, 0xcf3b69d3},
          {0x5000e100, 0x5000e10c, 0xf2570207}, {0x5000dd4c, 0x5000dd80, 0x9dae7856}}, false},
        {0x5000e104, 0x500043fc, 5, 0xf9f,
         {{0x500043dc, 0x5000441c, 0xa8384086}, {0x50004454, 0x50004458, 0xcf3b69d3},
          {0x5000e100, 0x5000e10c, 0xf2570207}, {0x5000dd4c, 0x5000dd80, 0x9dae7856}}, false},
        {0x5000e110, 0x5000c9a0, -1, 0,
         {{0x5000c998, 0x5000c9a8, 0x39c10ba7}, {0x5000e10c, 0x5000e11c, 0x029bd56c}}, false},
        {0x5000b420, 0x50009ad0, -1, 0,
         {{0x50009ac8, 0x50009ad8, 0xc6e874b8}, {0x5000b41c, 0x5000b42c, 0x029bd56c}}, false},
        {0x5000d420, 0x5000bad0, -1, 0,
         {{0x5000bac8, 0x5000bad8, 0xc6e874b8}, {0x5000d41c, 0x5000d42c, 0x029bd56c}}, true},
    };
    // All four Series 5 1.01 (145) images share the TC2 wait, its bit test and the INTSR reader.
    // The helper saves r4 and lr on the stack. The same two DRAM words are written on every pass.
    constexpr PollLoop series5PollLoops[] = {
        {0x5001884c, 0x5001870c, -1, 0,
         {{0x5001b420, 0x5001b430, 0x51a8db09}, {0x500186fc, 0x50018714, 0x88422567},
          {0x50018848, 0x50018854, 0x56fe0577}}, false, 0x5001b428},
    };
    // The same TC2 wait in both Osaris 1.02 (209) images.
    constexpr PollLoop osarisPollLoops[] = {
        {0x50004144, 0x50003e74, -1, 0,
         {{0x5000be40, 0x5000be50, 0xd752ab3b}, {0x50003e64, 0x50003e7c, 0xc9c586f2},
          {0x50004140, 0x5000414c, 0x56fe0577}}, false, 0x5000be48},
    };
    constexpr PollLoop geofoxPollLoops[] = {
        {0x500192f0, 0x500191b0, -1, 0,
         {{0x5001bf94, 0x5001bfa4, 0x4687d672}, {0x500191a0, 0x500191b8, 0x88422567},
          {0x500192ec, 0x500192f8, 0x56fe0577}}, false, 0x5001bf9c},
    };
    constexpr uint32_t eigerTc2Mask = 1u << 9;
    struct PollTable {
        const PollLoop* loops;
        unsigned size;
    };
    PollTable pollTable(WindermereOptions::Asic asic) {
        if (asic == WindermereOptions::Asic::eiger7111) return {osarisPollLoops, std::size(osarisPollLoops)};
        if (asic == WindermereOptions::Asic::eiger7110) return {series5PollLoops, std::size(series5PollLoops)};
        if (asic == WindermereOptions::Asic::eigerGeofox) return {geofoxPollLoops, std::size(geofoxPollLoops)};
        if (asic == WindermereOptions::Asic::windermere) return {windermerePollLoops, std::size(windermerePollLoops)};
        return {};  // SA-11x0 has no qualified register polls yet.
    }
    constexpr uint32_t epocRomVa = 0x50000000;

    struct StrongArmOstWait {
        uint32_t physicalBase, read, stub, stubBranch;
        uint32_t return1, return2;
    };

    const StrongArmOstWait& strongArmOstWait(const WindermereOptions& options, uint32_t read) {
        static constexpr StrongArmOstWait series7{0, 0x50026f20, 0x50004d1c, 0xea00887e,
                                                   0x50004e14, 0x500078b4};
        static constexpr StrongArmOstWait netBookBoot{0, 0x50029170, 0x50006d1c, 0xea008912,
                                                       0x50006e14, 0x500098b4};
        static constexpr StrongArmOstWait netBookOs{0xc8000000, 0x5002918c, 0x50006c74, 0xea008943,
                                                     0x50006d6c, 0x5000989c};
        static constexpr StrongArmOstWait netPad174{0, 0x500298f8, 0x50007590, 0xea0088d7,
                                                      0x50007688, 0x5000a01c};
        static constexpr StrongArmOstWait netPad247{0, 0x5002a3f4, 0x500079d4, 0xea008a85,
                                                      0x50007ae0, 0x5000a6a8};
        if (options.netPad) return options.netPad247 ? netPad247 : netPad174;
        if (!options.netBook) return series7;
        return read == netBookBoot.read ? netBookBoot : netBookOs;
    }
    // Fewest passes worth a skip.
    constexpr uint64_t pollMinPasses = 4;
    // Passes that didn't repeat before a loop is left alone until the next event.
    constexpr unsigned pollRetries = 4;

    // The Pro's v1.09 bootloader reading a CompactFlash sector into DRAM, lr the ATA data port:
    // 0x8280 LDRH r0,[lr]; STRH r0,[r2],#2; LDRH r0,[lr]; STRH r0,[r2],#2; SUBS r3,r3,#1; BHI 0x8280. A pass
    // from just after the read at 0x8280 to just after the next is 6 instructions: two stores, two reads.
    constexpr uint32_t copyReadPc = 0x8280;
    constexpr CodeRange copyCode{0x826c, 0x8298, 0x0d04feea};
    constexpr uint64_t copyPassInstructions = 6;

    // n / d, with a 64-bit division when n fits (the 128-bit one is a library call).
    inline __uint128_t div128(__uint128_t n, uint64_t d) {
        return (n >> 64) ? n / d : __uint128_t(uint64_t(n) / d);
    }

    uint64_t mulDiv(uint64_t a, uint64_t b, uint64_t c, uint64_t& rest) {
        const __uint128_t total = __uint128_t(a) * b + rest;
        if (!(total >> 64)) {
            const uint64_t t = uint64_t(total);
            rest = t % c;
            return t / c;
        }
        rest = uint64_t(total % c);
        return uint64_t(total / c);
    }
}

std::unique_ptr<WindermereMachine> WindermereMachine::create(const WindermereOptions& options, std::vector<uint8_t> rom,
                                                             std::string& error) {
    return create(options, std::move(rom), options.asic != WindermereOptions::Asic::windermere, error);
}

std::unique_ptr<WindermereMachine> WindermereMachine::create(const WindermereOptions& options, std::vector<uint8_t> rom,
                                                             bool fast, std::string& error) {
    if (options.strongArm() && options.cpuModel != ArmCpuModel::sa1100) {
        error = "StrongARM needs an SA-11x0 CPU";
        return nullptr;
    }
    const uint32_t chip = options.romChipBytes, chip1 = options.cs1Bytes();
    const auto validChip = [](uint32_t bytes) { return bytes && !(bytes & (bytes - 1)) && bytes <= csSize; };
    const size_t romBytes = size_t(chip) + chip1;
    if (!validChip(chip) || (chip1 && !validChip(chip1)) || rom.size() > romBytes ||
        rom.size() % 4 || rom.empty()) {
        error = "the firmware does not fit the mapped chips";
        return nullptr;
    }
    const uint32_t bankBytes = options.ramBankBytes ? options.ramBankBytes : options.ramBytes;
    if (!options.ramBytes || (options.ramBytes & (options.ramBytes - 1)) || options.ramBytes > bankSize ||
        bankBytes % MEMORY_BUFFER_GRANULARITY || options.ramBytes % bankBytes ||
        options.ramBytes / bankBytes > (options.strongArm() ? 4u : 2u) ||
        (options.strongArm() && bankBytes > 0x08000000)) {
        error = "DRAM must be a power of two up to 256 MiB";
        return nullptr;
    }
    // Fast is the machine's own (setFastEngine): the CPU is made without the PXA's per-instruction JIT.
    if (!cpuSetFastEngine(false)) {
        error = "the engine could not be picked";
        return nullptr;
    }
    std::unique_ptr<WindermereMachine> m(new WindermereMachine(options));
    // A short image reads as 0xff past its end.
    m->romImage.assign(romBytes, 0xff);
    std::memcpy(m->romImage.data(), rom.data(), rom.size());
    m->romCrc = crc::CRC32(m->romImage.data(), m->romImage.size());
    m->mem = memInit();
    // uARM has no teardown for the bus or CPU, which live as long as the process, as with the other machines.
    // The bus has one ROM slot, so CS0 (the bootstrap and EKern) gets it and CS1 goes through access().
    m->primaryRom = romInit(m->mem, 0, m->romImage.data(), chip);
    romSetWriteHook(m->primaryRom, [](void* context, uint32_t pa, uint_fast8_t size, const void* data) {
        auto& m = *static_cast<WindermereMachine*>(context);
        if (m.options.netBook) return m.writeNetBookFlash(pa, size, data);
        if (m.options.netPad247) return m.writeNetPadFlash(pa, size, data);
        if (m.thera && Psion7Flash::contains(pa)) return m.writeSeries7Flash(pa, pa, size, data);
        uint32_t value = 0;
        if (size <= 4) std::memcpy(&value, data, size);
        return m.refuse(pa, size, true, value, "write to ROM");
    }, m.get());
    if (!memoryBufferAllocate(&m->ramMemory, options.ramBytes)) {
        error = "DRAM could not be allocated";
        return nullptr;
    }
    m->ramBuffer = m->ramMemory.buffer;
    ramSetNoFramebuffer(ramInit(m->mem, nullptr, dramBase, m->ramBankBytes(), &m->ramMemory, true));
    // CS1, the copies past the first in CS0 and the DRAM bank, everything between and the empty banks go
    // through access(), which folds the copies and refuses the rest.
    bool mapped = true;
    if (chip < csSize) {
        mapped &= memRegionAdd(m->mem, chip, csSize - chip, access, m.get());
    }
    mapped &= memRegionAdd(m->mem, cs1Base, csSize, access, m.get());
    mapped &= memRegionAdd(m->mem, 2 * csSize, dramBase - 2 * csSize, access, m.get());
    const uint32_t firstSpan = m->sa11x0 && options.ramBankBytes ? m->ramBankSpan() : bankSize;
    uint32_t upper = dramBase + bankBytes;
    const unsigned directBanks = m->sa11x0 ? m->dramBanks : 1;
    for (unsigned bank = 1; bank < directBanks; ++bank) {
        const uint32_t address = dramBase + bank * m->ramBankSpan();
        if (upper < address) mapped &= memRegionAdd(m->mem, upper, address - upper, access, m.get());
        MemoryBuffer buffer;
        if (!memoryBufferGetSubBuffer(&m->ramMemory, &buffer, bank * bankBytes, bankBytes)) {
            error = "a DRAM bank could not be mapped";
            return nullptr;
        }
        ramSetNoFramebuffer(ramInit(m->mem, nullptr, address, bankBytes, &buffer, false));
        upper = address + bankBytes;
    }
    if (upper < dramBase + firstSpan) {
        mapped &= memRegionAdd(m->mem, upper, dramBase + firstSpan - upper, access, m.get());
        upper = dramBase + firstSpan;
    }
    // The bus's regions end below 4 GiB, so the last byte stays unmapped.
    mapped &= memRegionAdd(m->mem, upper, 0xffffffffu - upper, access, m.get());
    if (!mapped) {
        error = "the bus could not be mapped";
        return nullptr;
    }
    auto* patches = initPatchDispatch();
    m->cpuCore = cpuInit(0, m->mem, ARM_MEMORY_SYSTEM_MMU, false, false, -1, options.cpuid, 0, patches, new PacePatch{},
                         createSystemState(), options.cpuModel);
    if (!m->cpuCore) {
        error = "the CPU could not be made";
        return nullptr;
    }
    patchDispatchSetCpu(patches, m->cpuCore);
    // Fast keys code by the first copy of DRAM (leanPage folds the copies onto one buffer).
    const uint32_t bankSpan = m->ramBankSpan();
    cpuArm920SetRamMirror(m->cpuCore, dramBase, bankBytes, dramBase + m->dramBanks * bankSpan, bankSpan);
    if (!m->sa11x0) cpuSetCostModel(m->cpuCore, true, uint8_t(cost::Core::arm710t), true);
    cpuSetUndefinedHook(m->cpuCore, undefinedTaken, m.get());
    const auto table = pollTable(options.asic);
    for (unsigned n = 0; n < table.size; ++n) {
        const auto& loop = table.loops[n];
        bool found = !loop.dram || options.bootFlash;
        for (const CodeRange& r : loop.code) {
            if (!r.to || loop.dram) continue;
            const uint32_t at = r.from - epocRomVa;
            found &= r.to - epocRomVa <= chip && crc::CRC32(m->romImage.data() + at, r.to - r.from) == r.crc;
        }
        if (found) m->pollLoopsFound |= 1u << n;
    }
    m->copyLoopFound = !m->eiger && !m->sa11x0 && options.bootFlash && copyCode.to <= chip &&
                       crc::CRC32(m->romImage.data() + copyCode.from, copyCode.to - copyCode.from) == copyCode.crc;
    if (const char* skip = std::getenv("FROND_POLL_SKIP"); skip && !std::strcmp(skip, "0")) m->pollSkip = false;
    m->bufferedNetBookReads = options.netBook;
    if (const char* skip = std::getenv("FROND_COPY_SKIP"); skip && !std::strcmp(skip, "0")) {
        m->copyLoopFound = false;
        m->bufferedNetBookReads = false;
    }
    if (m->bufferedNetBookReads) {
        cpuSa1100SetCfRead(m->cpuCore, [](void* context, uint16_t* words, unsigned count) -> unsigned {
            auto& machine = *static_cast<WindermereMachine*>(context);
            if (machine.mmioTrace || !machine.history.empty()) return 0;
            return machine.series7Cards[series7CompactFlash].readIoDataHalfwords(words, count);
        }, m.get());
    }
    m->start();
    if (fast) m->setFastEngine(true);
    return m;
}

// The pass start a poll skip compares the next pass with.
struct WindermereMachine::PollMark {
    unsigned loop = 0;
    uint64_t serial = 0, cycles = 0, idle = 0, eventAt = 0, retired = 0;
    uint32_t regs[16]{}, cpsr = 0;
    unsigned misses = 0;
    Arm710CostState cost;
};

void WindermereMachine::setClockMultiplier(uint64_t num, uint64_t den) {
    if (!num || !den) num = den = 1;
    multiplierNum = num;
    multiplierDen = den;
    fixedHz = 0;
}

void WindermereMachine::setClockRate(uint64_t hz) {
    multiplierNum = multiplierDen = 1;
    fixedHz = hz;
}

uint64_t WindermereMachine::runHz() const {
    const uint64_t hz = sa11x0 ? sa11x0->cpuHz() :
                        options.cpuModel == ArmCpuModel::arm7100 ? cost::kArm7100Hz : soc.cpuHz();
    if (fixedHz) return std::max(fixedHz, hz);
    if (multiplierNum == multiplierDen) return hz;
    return std::max<uint64_t>(1, uint64_t(__uint128_t(hz) * multiplierNum / multiplierDen));
}

WindermereMachine::WindermereMachine(const WindermereOptions& options)
    : asic(options.strongArm()
               ? Asic{Sa11x0::base, Sa11x0::size, &WindermereMachine::strongArmMmio}
               : options.asic == WindermereOptions::Asic::windermere
                     ? Asic{Windermere::base, Windermere::size, &WindermereMachine::windermereMmio}
                     : Asic{Eiger::base, (options.asic == WindermereOptions::Asic::eiger7111 ? 2 : 1) * Eiger::bankSize,
                            &WindermereMachine::eigerMmio}),
      dramBanks(options.ramBankBytes ? options.ramBytes / options.ramBankBytes : 1),
      options(options) {
    if (options.strongArm()) {
        sa11x0.emplace(options.asic == WindermereOptions::Asic::sa1110);
        sa11x0->serialTx = [this](unsigned port, uint8_t byte, uint64_t remainingNs) {
            PeerTime t(*this, elapsedNs - remainingNs);
            if (port == 1 && netPad && netPad->fpga.scannerPowered()) netPad->scanner.write(byte);
            if (port == 2) infraredSend(byte);
            if (port == 3) serialSend(byte);
            if (uartSink) uartSink(port - 1, byte);
        };
        if (options.netPad) {
            netPad.emplace(options.netPad247);
            netPad->scanner.startSsi();
            sa11x0->card = [this](unsigned slot, Sa11x0::CardSpace space, uint32_t offset, unsigned size,
                                  bool write, uint32_t& value) {
                if (slot == 0 && netPadGsm) {
                    netPadGsm->access(space, offset, size, write, value);
                    updateNetPadIrq();
                } else if (slot == 0 && waveLan) {
                    waveLan->access(space, offset, size, write, value, elapsedNs);
                    updateNetPadIrq();
                } else if (!write) value = UINT32_MAX;
                return true;
            };
            strongArmMicrophone = [this] {
                return microphoneSample ? int16_t(revoSound::alaw(microphoneSample())) : 0;
            };
            sa11x0->sspTransfer = [this](uint16_t tx, uint64_t) { return netPadAdcTransfer(tx); };
        }
        if (options.thera) {
            thera.emplace(options.eeprom, options.netBook ? psion7Board::netBookAdcConversionNs :
                                                              PsionThera::series7AdcConversionNs);
            // The netBook loader arms IREQ after issuing a read and polling the task file.
            if (options.netBook)
                for (auto& card : series7Cards) card.setReadDelay(25'000);
            sa11x0->card = [this](unsigned slot, Sa11x0::CardSpace space, uint32_t offset, unsigned size,
                                  bool write, uint32_t& value) {
                if (slot == series7PcCard && pcCardModem) {
                    uint8_t bytes[4];
                    if (write) std::memcpy(bytes, &value, size);
                    pcCardModem->accessWindow(space == Sa11x0::CardSpace::attribute, space == Sa11x0::CardSpace::io,
                                             offset, size, write, bytes);
                    if (!write) {
                        value = UINT32_MAX;
                        std::memcpy(&value, bytes, size);
                    }
                } else if (slot == series7PcCard && waveLan) {
                    waveLan->access(space, offset, size, write, value, elapsedNs);
                } else if (slot == series7PcCard && pcCardEthernet) {
                    pcCardEthernet->access(space, offset, size, write, value, elapsedNs);
                } else {
                    series7Cards[slot].access(space, offset, size, write, value);
                }
                updateSeries7CardPins();
                return true;
            };
            strongArmMicrophone = [this] {
                if (microphoneSample && sa11x0->sspReceiveEnabled()) return int16_t(revoSound::alaw(microphoneSample()));
                return int16_t(0);
            };
            sa11x0->sspTransfer = [this](uint16_t tx, uint64_t remainingNs) {
                int32_t level;
                const uint16_t rx = thera->codecTransfer(tx, strongArmMicrophone, level);
                if (strongArmAudioPush && thera->codecGain()) strongArmSound.codec(elapsedNs - remainingNs, level, strongArmAudioPush);
                return rx;
            };
            sa11x0->sspStopped = [this] { thera->resetCodecPhase(); };
        }
    }
    else if (options.asic != WindermereOptions::Asic::windermere)
        eiger.emplace(soc, options.asic == WindermereOptions::Asic::eiger7111);
    if (osaris()) osarisCard = std::make_unique<ClPs6700>();
    if (geofox()) {
        geofoxCard = std::make_unique<GeofoxPcCard>();
        eiger->geofoxClock = true;
        eiger->syncTransfer = [this](uint8_t command) -> uint16_t {
            const bool eepromSelected = soc.gpio.pin(WinGpio::c, 2);
            if (eepromSelected && (command & 0xf0) == 0xc0)
                return this->options.series5Eeprom.words[command & 0xf];
            if (!eepromSelected && command == 0x80) {
                const auto word = geofoxPointer.transfer();
                updateGeofoxPointerLine();
                return word;
            }
            return 0xffff;
        };
        eiger->wideKeyboardRows = [this](uint8_t kscan) { return geofoxKeys::scan(geofoxMatrix, kscan); };
    }
    if (eiger) series5Eeprom.Load(options.series5Eeprom);
    if (options.series5mx || series5Etna() || geofox())
        soc.codec.capture = [this] {
            return codecPowered() && microphoneSample ? microphoneSample() : WinCodec::silence;
        };
    for (unsigned n = 0; n < 2; ++n)
        soc.uarts[n].sink = [this, n](uint8_t byte, uint64_t at) {
            PeerTime t(*this, at);
            if (n == 0) infraredSend(byte);
            if (n == serialUartIndex()) serialSend(byte);
            if (uartSink) uartSink(n, byte);
        };
    for (unsigned c = 0; c < 8; ++c) soc.ssp.channel[c] = options.adc[c];
    soc.pinsChanged = [this] { pins(); };
    soc.uarts[0].changed = [this] {
        if (sharedUart()) bindSharedUart();
        irWasOn = !infraredOn();
        infraredChanged();
        if (sharedUart()) serialDtrChanged();
    };
    soc.keyboardRows = [this](uint8_t kscan) { return keyboardRows(kscan); };
    eeprom.load(options.eeprom);
    powerIn.battery = options.adc[revoPower::batteryChannel];
    powerIn.reference = options.adc[revoPower::referenceChannel];
    if (thera) powerIn.mains = true;
}

void WindermereMachine::captureNetPadState(StateWriter& archive) {
    if (!netPad) return;
    bool swapped = false;
    netPad->state(archive, false, swapped);
    if (options.netPad247) archive.DoBool(netPadFlashIdentifier);
    sa11x0->stateInternalSerialHost(archive, 1);
    archive.DoBool(pen).DoBuffer16(touchRaw, 2);
}

bool WindermereMachine::setNetPadMmc(bool inserted, bool locked) {
    if (!netPad) return false;
    auto& mmc = netPad->mmc;
    const bool wasInserted = mmc.present();
    if (inserted) {
        if (!mmc.mount(sdCardStore(NetPadMmc::storeSlot), locked)) return false;
    } else {
        mmc.eject();
    }
    if (wasInserted != inserted) {
        netPad->fpga.setMmcMediaChanged();
        updateNetPadIrq();
        updateLines();
    }
    return true;
}

bool WindermereMachine::scanNetPadBarcode(std::string_view code, std::string& why) {
    if (!netPad || !netPad->fpga.scannerPowered() || !sa11x0->uartRxEnabled(1)) {
        why = "Open the scanner on the netPad first";
        return false;
    }
    if (code.empty() || code.size() > 247 ||
        std::any_of(code.begin(), code.end(), [](unsigned char c) { return c < 0x20 || c > 0x7e; })) {
        why = "Use 1 to 247 printable ASCII characters";
        return false;
    }
    if (netPad->scanner.pending()) {
        why = "The scanner is sending data";
        return false;
    }
    if (!netPad->scanner.scan(code)) {
        why = "The scanner could not send the barcode";
        return false;
    }
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    return true;
}

void WindermereMachine::setNetPadPower(const NetPadPic::Power& power) {
    if (!netPad) return;
    netPad->pic.setPower(power);
    netPad->fpga.setMains(power.mains);
    updateNetPadIrq();
    updateLines();
}

void WindermereMachine::setPower(const revoPower::Inputs& in) {
    const bool wasLow = powerIn.batteryLow;
    powerIn = in;
    // An empty Geofox battery renewed off DC simulates inserting fresh cells.
    if (geofox() && wasLow && !in.batteryLow && !in.mains) eiger->registers().sysFlags |= Eiger::newBatteryFlag;
    applyPower(!wasLow);
    if (!thera && !eiger && !options.series5mx) gauge.setCharge(in.gaugeCounts, revoPower::chargeEfficiency);
}

// The inputs on the blocks; with rise, a battery low line that is up raises its FIQ. The line is a level: it
// stays up while the setting is 0 off mains, so a reset (rise set) latches it again.
void WindermereMachine::applyPower(bool rise) {
    if (thera) {
        thera->setPower(powerIn.battery, powerIn.reference, powerIn.mains, powerIn.batteryLow);
        return;
    }
    soc.ssp.channel[revoPower::batteryChannel] = powerIn.battery;
    soc.ssp.channel[revoPower::referenceChannel] = powerIn.reference;
    soc.power.mains = powerIn.mains;
    uint8_t& b = soc.gpio.input[WinGpio::b];
    if (eiger) {
        eiger->mainBattery = powerIn.battery;
        eiger->reference = powerIn.reference;
        // The 6 V jack is sampled through a divider. The backup cell is independent.
        eiger->dcJack = powerIn.mains ? 3000 : 0;
    } else if (!eiger && !options.series5mx) {
        b = uint8_t(powerIn.charger ? b | 0x80 : b & ~0x80);
    }
    if (rise && powerIn.batteryLow) soc.intc.raise(winIrq::batteryLow);
    updateLines();
}

// UART1's peer through HostInfrared. The UART polls it each byte time while enabled; bytes only pass while
// the transceiver is on.
struct WindermereMachine::InfraredPort final : HostInfraredPort {
    explicit InfraredPort(WindermereMachine& m) : m(m) {}
    WindermereMachine& m;
    SerialHostHooks hooks{};

    // A byte slot's own time while the UART is at one, else the machine's.
    uint64_t Time() override { return m.peerTimeSet ? m.peerTimeNs : m.elapsedNs; }
    bool SetHooks(const SerialHostHooks* next) override {
        hooks = next ? *next : SerialHostHooks{};
        if (m.sharedUart()) m.bindSharedUart();
        else Bind();
        return true;
    }
    void Bind() {
        if (m.sa11x0) {
            auto& host = m.sa11x0->serialHosts[1];
            host = {};
            m.sa11x0->clearSerialHostPhase(2);
            if (!hooks.pending || !hooks.read) return;
            host.active = [this] { return m.infraredOn(); };
            host.read = [this](uint64_t remainingNs) {
                PeerTime t(m, m.elapsedNs - remainingNs);
                return hooks.pending(hooks.context) ? hooks.read(hooks.context) : hostUartNone;
            };
            return;
        }
        WinUart& u = m.soc.uarts[0];
        if (!hooks.pending || !hooks.read) {
            u.live = nullptr;
            u.pending = nullptr;
            u.take = nullptr;
            return;
        }
        u.live = [this] { return m.infraredOn() && hooks.pending && hooks.read; };
        u.pending = [this](uint64_t at) {
            PeerTime t(m, at);
            return hooks.pending(hooks.context);
        };
        u.take = [this](uint8_t& byte, uint64_t at) {
            PeerTime t(m, at);
            const auto value = hooks.read(hooks.context);
            if (value & ~0xffu) return false;
            byte = uint8_t(value);
            return true;
        };
    }
    // EPOC turns the UART off and on around a speed change.
    bool PowerEnabled() override { return m.infraredPowered(); }
    bool ReceiveEnabled() override { return m.infraredOn(); }
    HostUartMode Mode() override {
        if (m.sa11x0) return {m.sa11x0->uartBaud(2), m.sa11x0->uartFormat(2), m.infraredOn(),
                             m.infraredPowered() && m.sa11x0->uartTxEnabled(2)};
        const WinUart& u = m.soc.uarts[0];
        return {u.baud(), u.fcr & 0x6e, m.infraredOn(), m.infraredOn()};
    }
    void Kick() override {}
    bool HostIoPaused() override { return false; }
    bool Sleeping() override { return m.inStandby(); }
    bool KeyboardAttached() override { return false; }
};

// Bytes from the RS-232 cable arrive in the UART's receive slots while the guest has RTS up.
struct WindermereMachine::SerialPort final : HostUartPort {
    explicit SerialPort(WindermereMachine& m) : m(m) {}
    WindermereMachine& m;
    Read read{};
    Write write{};
    Active active{};
    Detached detached{};
    void* context{};
    uint32_t disables = 0;
    bool wasOn = false;

    WinUart& uart() const { return m.soc.uarts[m.serialUartIndex()]; }
    bool Attach(Read r, Write w, Active a, Detached d, void* c) override {
        read = r;
        write = w;
        active = a;
        detached = d;
        context = c;
        wasOn = ReceiverEnabled();
        if (m.sharedUart()) m.bindSharedUart();
        else Bind();
        return true;
    }
    void Bind() {
        if (m.sa11x0) {
            auto& host = m.sa11x0->serialHosts[2];
            host = {};
            m.sa11x0->clearSerialHostPhase(3);
            if (!read) return;
            host.active = [this] { return WantsInput(); };
            host.read = [this](uint64_t remainingNs) {
                PeerTime t(m, m.elapsedNs - remainingNs);
                return !active || active(context) ? read(context) : hostUartNone;
            };
            return;
        }
        WinUart& u = uart();
        u.live = [this] { return read && ReceiverEnabled() && (!active || active(context)); };
        u.pending = [this](uint64_t at) {
            PeerTime t(m, at);
            return WantsInput() && (!active || active(context));
        };
        u.take = [this](uint8_t& byte, uint64_t at) {
            PeerTime t(m, at);
            const auto value = read(context);
            if (value & ~0xffu) return false;
            byte = uint8_t(value);
            return true;
        };
    }
    // The host lets go: the cable is out, so the lines drop.
    void Detach() override {
        Release();
        m.setSerialInputs(0);
    }
    // A reset or a load made a new machine: the host attaches again. Its lines stay as they were, so the guest
    // sees no change it didn't save.
    void Replaced() {
        if (!context) return;
        const auto notify = detached;
        void* const host = context;
        Release();
        if (notify) notify(host);
    }
    void Release() {
        read = nullptr;
        write = nullptr;
        active = nullptr;
        detached = nullptr;
        context = nullptr;
        if (m.sharedUart()) m.bindSharedUart();
        else if (m.sa11x0) Bind();
        else {
            WinUart& u = uart();
            u.live = nullptr;
            u.pending = nullptr;
            u.take = nullptr;
        }
    }
    bool SetInputs(uint8_t asserted) override {
        m.setSerialInputs(asserted);
        return true;
    }
    bool WantsInput() const override {
        return ReceiverEnabled() && m.serialRts() &&
               (m.sa11x0 ? m.sa11x0->uartRxRoom(3) : uart().rxCount < uart().fifoDepth());
    }
    bool ReceiverEnabled() const override {
        return (m.sa11x0 ? m.sa11x0->uartRxEnabled(3) : uart().enabled()) && m.serialPowered();
    }
    uint32_t DisableCount() const override {
        auto& self = const_cast<SerialPort&>(*this);
        const bool on = ReceiverEnabled();
        if (self.wasOn && !on) ++self.disables;
        self.wasOn = on;
        return disables;
    }
    void Kick() override {}
    HostUartMode Mode() const override {
        if (m.sa11x0) return {m.sa11x0->uartBaud(3), m.sa11x0->uartFormat(3), ReceiverEnabled(),
                             m.serialPowered() && m.sa11x0->uartTxEnabled(3)};
        const WinUart& u = uart();
        return {u.baud(), u.fcr & 0x6e, ReceiverEnabled(), ReceiverEnabled()};
    }
    // DTR reaches the cable only with the RS-232 driver on.
    bool ModemSide(uint64_t& nowNs, bool& dtr) const override {
        nowNs = m.uartTimeNs();
        dtr = m.serialPowered() && m.serialDtr();
        return true;
    }
    bool DtrEdges(uint32_t& drops, uint32_t& rises) const override {
        drops = m.dtrDrops;
        rises = m.dtrRises;
        return true;
    }
};

// Keep both attachments on a shared UART when the guest switches modes.
void WindermereMachine::bindSharedUart() {
    WinUart& uart = soc.uarts[0];
    if (uart.sir() && irPort) irPort->Bind();
    else if (!uart.sir() && dockPort && dockPort->read) dockPort->Bind();
    else {
        uart.live = nullptr;
        uart.pending = nullptr;
        uart.take = nullptr;
    }
}

HostUartPort* WindermereMachine::serialPort() {
    if (!dockPort) dockPort = std::make_unique<SerialPort>(*this);
    return dockPort.get();
}

// Euart1 on the Osaris drives PD3 for cable power, PD4 for RTS and PD5 for DTR.
bool WindermereMachine::serialPowered() const {
    if (netPad) return !sa11x0->sleeping() && sa11x0->gpioLevel(18);
    if (thera) return !sa11x0->sleeping() && sa11x0->gpioLevel(21);
    if (geofox()) return !soc.uarts[0].sir();
    const auto port = osaris() ? WinGpio::d : WinGpio::c;
    return (!sharedUart() || !soc.uarts[0].sir()) && soc.gpio.output(port, 3) && soc.gpio.pin(port, 3);
}

bool WindermereMachine::serialRts() const {
    if (netPad) return netPad->fpga.serialRts();
    if (thera) return !sa11x0->gpioLevel(19);
    const auto port = osaris() ? WinGpio::d : WinGpio::c;
    const unsigned pin = osaris() ? 4 : 0;
    return soc.gpio.output(port, pin) && !soc.gpio.pin(port, pin);
}

bool WindermereMachine::serialDtr() const {
    if (netPad) return netPad->fpga.serialDtr();
    if (thera) return !sa11x0->gpioLevel(17);
    const auto port = osaris() ? WinGpio::d : WinGpio::c;
    const unsigned pin = osaris() ? 5 : 1;
    return soc.gpio.output(port, pin) && soc.gpio.pin(port, pin) == geofox();
}

void WindermereMachine::setSerialInputs(uint8_t asserted) {
    serialInputs = asserted;
    if (netPad) {
        updateNetPadSerialInputs();
        updateLines();
        return;
    }
    if (thera) {
        updateSeries7SerialInputs();
        updateLines();
        return;
    }
    const bool dsrHigh = bool(asserted & hostUartDsr) != geofox();
    soc.uarts[serialUartIndex()].setModemInputs((asserted & hostUartCts ? 0 : 1) | (dsrHigh ? 2 : 0) |
                                (asserted & hostUartDcd ? 0 : 4));
    if (eiger) eiger->uartLines();
    else soc.uartLines();
    updateLines();
}

void WindermereMachine::bindNetPadScanner() {
    auto& host = sa11x0->serialHosts[0];
    if (!netPad->fpga.scannerPowered()) {
        host = {};
        sa11x0->clearSerialHostPhase(1);
        return;
    }
    host.active = [this] {
        return netPad->fpga.scannerAcceptsData() && netPad->scanner.pending() &&
               sa11x0->uartRxEnabled(1) && sa11x0->uartRxRoom(1);
    };
    host.read = [this](uint64_t) { return netPad->scanner.read(); };
}

void WindermereMachine::updateNetPadSerialInputs() {
    const uint8_t asserted = serialPowered() ? serialInputs : 0;
    netPad->fpga.setModemPins((asserted & hostUartDsr ? 0 : 1) | (asserted & hostUartCts ? 0 : 2) |
                             (asserted & hostUartDcd ? 0 : 4));
    updateNetPadIrq();
}

void WindermereMachine::updateSeries7SerialInputs() {
    // The RS-232 transceiver presents active-low inputs on the three modem pins.
    const uint8_t asserted = serialPowered() ? serialInputs : 0;
    sa11x0->setGpio(16, !(asserted & hostUartCts));
    sa11x0->setGpio(18, !(asserted & hostUartDsr));
    sa11x0->setGpio(20, !(asserted & hostUartDcd));
}

void WindermereMachine::serialSend(uint8_t byte) {
    if (dockPort && dockPort->write && serialPowered()) dockPort->write(byte, dockPort->context);
}

void WindermereMachine::serialReplaced() {
    if (dockPort) dockPort->Replaced();
}

uint64_t WindermereMachine::uartTimeNs() const { return peerTimeSet ? peerTimeNs : elapsedNs; }

HostInfraredPort* WindermereMachine::infraredPort() {
    if (!irPort) irPort = std::make_unique<InfraredPort>(*this);
    return irPort.get();
}

bool WindermereMachine::infraredPowered() const {
    if (netPad) return !sa11x0->sleeping() && sa11x0->uartSir() && !(netPad->fpga.powerConfig() & 5);
    if (thera) return !sa11x0->sleeping() && sa11x0->uartSir();
    if (geofox()) return soc.uarts[0].sir();
    const auto port = osaris() ? WinGpio::e : WinGpio::c;
    const unsigned pin = osaris() ? 0 : 5;
    return soc.gpio.output(port, pin) && soc.gpio.pin(port, pin);
}

bool WindermereMachine::infraredOn() const {
    if (sa11x0) return infraredPowered() && sa11x0->uartRxEnabled(2);
    const WinUart& u = soc.uarts[0];
    return u.enabled() && u.sir() && infraredPowered();
}

void WindermereMachine::infraredSend(uint8_t byte) {
    const bool transmitting = sa11x0 ? infraredPowered() && sa11x0->uartTxEnabled(2) : infraredOn();
    if (irPort && irPort->hooks.write && transmitting) irPort->hooks.write(byte, irPort->hooks.context);
}

// The transceiver went on or off, or UART1's mode changed: the peer looks again.
void WindermereMachine::infraredChanged() {
    const bool on = infraredOn();
    if (on == irWasOn) return;
    irWasOn = on;
    if (irPort && irPort->hooks.modeChanged) irPort->hooks.modeChanged(irPort->hooks.context);
}

void WindermereMachine::infraredReplaced() {
    irWasOn = infraredOn();
    if (irPort && irPort->hooks.replaced) irPort->hooks.replaced(irPort->hooks.context);
}

WindermereMachine::~WindermereMachine() {
    cpuDropJit(cpuCore);
    if (ramMemory.buffer) memoryBufferRelease(&ramMemory);
}

// Guest time and the clock counts carry on through a reset; they start at 0 with the machine.
void WindermereMachine::bootStrongArm(Sa11x0::Reset cause) {
    strongArmJitRetry = strongArmOstMark = 0;
    strongArmOstRead = false;
    const uint64_t oldHz = runHz();
    sa11x0->reset(cause, options.rtcStart);
    if (thera) {
        if (cause != Sa11x0::Reset::sleep) {
            series7Flash.reset();
            netBookFlash.reset();
            updateFlashReadHook();
        }
        if (cause != Sa11x0::Reset::sleep) {
            thera->reset();
            theraIrqs = 0;
            if (series7LegacySockets) {
                std::swap(series7Cards[0], series7Cards[1]);
                series7LegacySockets = false;
            }
            for (auto& card : series7Cards) card.resetController();
            if (pcCardModem) pcCardModem->reset();
            if (pcCardEthernet) pcCardEthernet->setPins(false, true);
            if (waveLan) waveLan->setPins(false, true);
            applyPower(false);
            if (pen) thera->setPen(true, touchRaw[0], touchRaw[1]);
        }
        thera->resetCodecPhase();
        strongArmSound.restart(elapsedNs);
        // The ROM arms GPIO24's rising edge to wake when the lid opens.
        sa11x0->setGpio(24, lidOpen);
        updateTheraPins();
        updateSeries7SerialInputs();
        infraredChanged();
        if (cause != Sa11x0::Reset::sleep) {
            serialReplaced();
            infraredReplaced();
        }
        serialDtrChanged();
    }
    if (netPad) {
        if (cause != Sa11x0::Reset::sleep) {
            const auto power = netPad->pic.power();
            netPad->fpga = NetPadFpga(options.netPad247);
            netPad->pic = NetPadPic(options.netPad247);
            if (netPadFlashIdentifier) {
                netPadFlashIdentifier = false;
                updateFlashReadHook();
            }
            netPad->pic.setPower(power);
            netPad->pic.setBoardOptions(options.netPadTransflective, true);
            netPad->fpga.setMains(power.mains);
            netPad->mmc.resetInterface();
            netPad->scanner.startSsi();
            bindNetPadScanner();
            netPad->adc = 0;
            netPad->adcLow = false;
            serialReplaced();
            infraredReplaced();
        }
        netPad->ac97.reset();
        strongArmSound.restart(elapsedNs);
        sa11x0->setGpio(netpadBoard::penIrq, pen, false);
        updateNetPadGpio();
        updateNetPadSerialInputs();
        serialDtrChanged();
        infraredChanged();
    }
    const uint64_t newHz = runHz();
    nsRest = uint64_t(__uint128_t(nsRest) * newHz / oldHz);
    cpuReset(cpuCore, 0);
    cpuSa1100EnableZeroBankBurst(cpuCore);
    if (irqLine) cpuIrq(cpuCore, false, false);
    if (fiqLine) cpuIrq(cpuCore, true, false);
    irqLine = fiqLine = halt = false;
    undefinedPending = false;
    stopped = {};
    updateLines();
}

void WindermereMachine::boot(bool cold) {
    if (sa11x0) {
        bootStrongArm(cold ? Sa11x0::Reset::hardware : Sa11x0::Reset::software);
        return;
    }
    soc.reset(options.rtcStart);
    if (eiger) eiger->reset(cold);
    etna.reset();
    if (osarisCard) osarisCard->reset();
    if (geofoxCard) geofoxCard->reset();
    if (pcCardModem) pcCardModem->reset();
    if (cold) {
        soc.power.flags |= WinPower::coldStart;
        soc.rtc.keepNextSet = options.keepClockOnColdStart;
    } else if (options.bootFlash) {
        soc.power.flags |= WinPower::warmStart;
    }
    for (unsigned p = 0; p < WinGpio::count; ++p) soc.gpio.input[p] = options.pinLevels[p];
    if (osaris()) soc.gpio.input[WinGpio::b] = uint8_t((osarisModifiers ^ 15) << 4);
    applyCase();
    for (unsigned c = 0; c < 8; ++c) soc.ssp.channel[c] = options.adc[c];
    applyPower(true);
    eeprom.resetPins();
    series5Eeprom.ResetPins();
    pins();
    cpuReset(cpuCore, 0);
    // Translated and decoded code goes: a hard reset has cleared DRAM behind the CPU's back.
    if (fastOn) {
        cpuDropTranslatedCode(cpuCore);
        cpuArm920LeanReset(cpuCore);
    }
    if (irqLine) cpuIrq(cpuCore, false, false);
    if (fiqLine) cpuIrq(cpuCore, true, false);
    irqLine = fiqLine = halt = standby = false;
    // Keys held and the pen stay where they are across a reset. On held through it is only the pin's level:
    // no press was seen, so WUON and EINT2 stay clear.
    soc.power.wakeLevel = wakeKeyDown();
    if (geofox()) {
        geofoxPointer = {};
        geofoxPointer.setTouch(pen);
        updateGeofoxPointerLine();
    } else if (pen && eiger) {
        eiger->setDigitiser(true, touchRaw[0], touchRaw[1]);
    } else if (pen) {
        soc.ssp.channel[revoBoard::touchXChannel] = touchRaw[0];
        soc.ssp.channel[revoBoard::touchYChannel] = touchRaw[1];
        soc.intc.raise(winIrq::eint3);
    }
    stopped = {};
    undefinedPending = false;
    pollHit = 0;
    pollQuietUntil = 0;
    pollMark.reset();
    copyHit = false;
    copyQuietUntil = 0;
    copyMark.reset();
    soc.timeNs = elapsedNs;
    infraredReplaced();
    serialReplaced();
    // The lines are as the host left them; a reset has no change to latch.
    setSerialInputs(serialInputs);
    soc.uarts[serialUartIndex()].modemChanged = false;
    if (sharedUart()) bindSharedUart();
    if (hasEtna()) updateEtnaLines();
    if (osarisCard) updateOsarisCardLines();
    if (eiger) eiger->advanceUarts(elapsedNs);
    else soc.uartLines();
    updateLines();
}

void WindermereMachine::softReset() {
    const uint32_t seconds = soc.rtc.seconds, sub = soc.rtc.sub;
    boot(false);
    soc.rtc.seconds = seconds;
    soc.rtc.sub = sub;
}

void WindermereMachine::hardReset(uint32_t rtcSeconds) {
    std::memset(ramBuffer, 0, options.ramBytes);
    options.rtcStart = rtcSeconds;
    start();
}

void WindermereMachine::forwardClock(uint64_t seconds) {
    if (sa11x0) {
        sa11x0->forwardClock(seconds);
        updateLines();
        return;
    }
    const uint32_t untilMatch = soc.rtc.match - soc.rtc.seconds;
    // A saved machine's RTC can pass its match while the session is closed.
    soc.rtc.seconds = uint32_t(soc.rtc.seconds + seconds);
    if (soc.rtc.halvesSet) soc.rtc.keptSeconds = uint32_t(soc.rtc.keptSeconds + seconds);
    if (seconds >= (untilMatch ? uint64_t(untilMatch) : (uint64_t(1) << 32))) {
        soc.intc.raise(winIrq::rtcMatch);
        updateLines();
    }
}

uint32_t WindermereMachine::pc() const { return cpuGetRegisters(cpuCore)[15]; }

std::vector<uint32_t> WindermereMachine::recentPcs() const {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < history.size(); ++i) out.push_back(history[(historyNext + i) % history.size()]);
    return out;
}

int WindermereMachine::dramBank(uint32_t address) const {
    if (address < dramBase) return -1;
    const unsigned bank = (address - dramBase) >> ramBankShift();
    return bank < dramBanks ? int(bank) : -1;
}

bool WindermereMachine::readDram(uint32_t address, void* data, size_t n) const {
    const int bank = dramBank(address);
    const uint32_t bytes = ramBankBytes();
    if (bank < 0 || n > bytes) return false;
    auto* out = static_cast<uint8_t*>(data);
    const auto* ram = ramBuffer + bank * bytes;
    // The bank repeats: a read that runs past its end goes on from its start.
    const uint32_t at = address & (bytes - 1);
    const size_t first = std::min<size_t>(n, bytes - at);
    std::memcpy(out, ram + at, first);
    std::memcpy(out + first, ram, n - first);
    return true;
}

bool WindermereMachine::writeDram(uint32_t address, const void* data, size_t n) {
    const int bank = dramBank(address);
    const uint32_t bytes = ramBankBytes();
    if (bank < 0 || n > bytes) return false;
    auto* in = static_cast<const uint8_t*>(data);
    auto* ram = ramBuffer + bank * bytes;
    const uint32_t at = address & (bytes - 1);
    for (size_t i = 0; i < n; ++i) ram[(at + i) & (bytes - 1)] = in[i];
    // Fast: drops translated code the write lands on, as a CPU store does.
    if (fastOn && n) {
        const size_t first = std::min<size_t>(n, bytes - at);
        const uint32_t base = dramBase + bank * ramBankSpan();
        cpuArm920LeanStoredBytes(cpuCore, base + at, uint32_t(first));
        if (first < n) cpuArm920LeanStoredBytes(cpuCore, base, uint32_t(n - first));
    }
    return true;
}

bool WindermereMachine::englishProKeyboard() const {
    if (!options.bootFlash) return false;
    const auto word = [this](uint32_t offset) {
        uint32_t value = 0;
        readDram(dramBase + offset, &value, sizeof(value));
        return value;
    };
    // The stock loader writes the handoff word at +8 after either CF or serial recovery.
    // Build 319's English patch has an 11 MiB logical ROM, where the German image has 16 MiB.
    return word(0x08) == 0xabbadaba && word(0x80) == 0x013f0501 && word(0x84) == 0x4fcbb000 &&
           word(0x90) == 0x00b00000;
}

bool WindermereMachine::screenGrey(std::vector<uint8_t>& grey, unsigned& width, unsigned& height) const {
    WinFrame frame;
    if (!screen(frame)) return false;
    const unsigned c = contrast();
    width = frame.width;
    height = frame.height;
    uint8_t shades[256];
    for (unsigned level = 0; level < 256; ++level) shades[level] = revoBoard::shade(uint8_t(level), c);
    grey.resize(frame.level.size());
    for (size_t i = 0; i < grey.size(); ++i) grey[i] = shades[frame.level[i]];
    return true;
}

unsigned WindermereMachine::contrast() const {
    if (netPad) return std::clamp(int(netPad->fpga.contrast()) + userContrast, 0, 31);
    if (thera) return std::clamp(int(thera->contrast()) + userContrast, 0, 31);
    const unsigned pump = (soc.pumpcon >> (soc.power.mains ? 4 : 0)) & 15;
    const auto& gpio = soc.gpio;
    const int guest = series5Etna() ? psion5Board::contrast(pump, gpio.data[WinGpio::b], gpio.ddr[WinGpio::b]) :
                      osaris() ? ((soc.pumpcon >> (soc.power.mains ? 12 : 8)) & 15) * 2 :
                      eiger ? pump : revoBoard::contrast(gpio.data[WinGpio::b], gpio.data[WinGpio::d]);
    const int c = guest + userContrast;
    return unsigned(c < 0 ? 0 : c > 31 ? 31 : c);
}

unsigned WindermereMachine::strongArmBacklightLevel() const {
    if (!lcdOn()) return 0;
    if (netPad) return netPad->fpga.backlight();
    return thera ? thera->backlightLevel() : 0;
}

bool WindermereMachine::backlightOn() const {
    if (netPad || thera) return strongArmBacklightLevel() != 0;
    if (geofox()) return lcdOn() && soc.gpio.output(WinGpio::d, 1) && soc.gpio.pin(WinGpio::d, 1);
    if (osaris()) return lcdOn() && soc.gpio.output(WinGpio::e, 2) && soc.gpio.pin(WinGpio::e, 2);
    return (options.series5mx || series5Etna()) && lcdOn() && soc.gpio.output(WinGpio::c, 4) &&
           soc.gpio.pin(WinGpio::c, 4);
}

bool WindermereMachine::notifyLightOn() const {
    return thera && sa11x0->gpioLevel(14);
}

bool WindermereMachine::recorderLightOn() const {
    return (options.series5mx || series5Etna()) && soc.gpio.output(WinGpio::d, 4) &&
           soc.gpio.pin(WinGpio::d, 4);
}

bool WindermereMachine::codecPowered() const {
    if (netPad) return !inStandby() && netPad->ac97.powered();
    if (thera) return !inStandby() && thera->codecPowered();
    if (geofox()) return soc.gpio.output(WinGpio::b, 6) && soc.gpio.pin(WinGpio::b, 6);
    if (osaris()) return false;
    return soc.gpio.output(WinGpio::d, 0) && soc.gpio.pin(WinGpio::d, 0);
}

uint32_t WindermereMachine::codecGain() const {
    if (thera) return inStandby() ? 0 : thera->codecGain();
    if (osaris()) return 0;
    const auto& gpio = soc.gpio;
    if (geofox()) {
        if (!codecPowered() || !gpio.output(WinGpio::b, 5) || !gpio.pin(WinGpio::b, 5)) return 0;
        // The two gain levels follow the stock volume control on PB7.
        return gpio.output(WinGpio::b, 7) && gpio.pin(WinGpio::b, 7) ? 32768 : 65536;
    }
    if (!options.series5mx && !series5Etna()) return revoSound::codecGain(gpio);
    if ((gpio.driven(WinGpio::d) & gpio.data[WinGpio::d] & 3) != 3) return 0;
    // VOLO and VOL1 are in the ETNA port rather than Windermere port E.
    return (4u - (etna.port & 3u)) * 16384;
}

bool WindermereMachine::validKey(unsigned column, unsigned row) const {
    if (netPad) return column == 0 && row < NetPadFpga::keyCount;
    if (thera) return psion7Keys::valid(column, row);
    if (geofox()) return column < geofoxKeys::columns && row < geofoxKeys::rows;
    return (column < 8 && row < 7) || (osaris() && column == osarisBoard::modifierColumn && row < 4);
}

void WindermereMachine::setKey(unsigned column, unsigned row, bool down) {
    if (!validKey(column, row)) return;
    if (netPad) {
        netPad->fpga.setKey(row, down);
        updateNetPadIrq();
        updateLines();
        return;
    }
    if (thera) {
        thera->setKey(column, row, down);
        updateTheraPins();
        updateLines();
        return;
    }
    if (geofox()) {
        auto& keys = geofoxMatrix[column];
        const uint16_t bit = uint16_t(1u << row);
        if (down) keys |= bit;
        else keys &= ~bit;
        return;
    }
    uint8_t& keys = column < 8 ? matrix[column] : osarisModifiers;
    if (down) keys |= uint8_t(1u << row);
    else keys &= uint8_t(~(1u << row));
    if (osaris()) {
        auto& b = soc.gpio.input[WinGpio::b];
        b = uint8_t((b & 15) | ((osarisModifiers ^ 15) << 4));
        eiger->refreshKeyboard();
        if (standby && !powerIn.batteryLow && eiger->keyboardWake()) {
            setStandby(false);
            halt = false;
        }
        updateLines();
    }
    driveWakePin(wakeKeyDown());
}

void WindermereMachine::driveWakePin(bool level) {
    if (level == soc.power.wakeLevel) return;
    if (eiger) {
        // Eiger has a dedicated wake input and reports its level and latched edge in SYSFLG.
        soc.power.wakeLevel = level;
        if (level && standby && eiger->wakeEnabled() && !powerIn.batteryLow) {
            soc.power.flags |= Windermere::wuon;
            setStandby(false);
            halt = false;
        }
    } else {
        soc.wakePin(level);
        if (options.series5mx && level) standby = false;
    }
    updateLines();
}

void WindermereMachine::pulseWakePin() {
    driveWakePin(true);
    driveWakePin(wakeKeyDown());
}

bool WindermereMachine::wakeKeyDown() const {
    if (geofox()) return geofoxPowerKey;
    if (osaris()) return keyDown(osarisBoard::onColumn, osarisBoard::onRow);
    return keyDown(revoBoard::onColumn, revoBoard::onRow) ||
           ((options.series5mx || series5Etna()) && (keyDown(0, 6) || keyDown(1, 6) || keyDown(7, 5)));
}

void WindermereMachine::applyCase() {
    if (geofox()) return;
    if (osaris()) {
        if (lidOpen) soc.intc.raise(winIrq::eint1);
        else soc.intc.clear(winIrq::eint1);
        return;
    }
    auto& pins = soc.gpio.input[WinGpio::b];
    // ECust reads PB6 high for a closed case. EPOC polls it for automatic switch-off.
    pins = uint8_t(lidOpen ? pins & ~0x40 : pins | 0x40);
}

void WindermereMachine::setCaseOpen(bool open) {
    if (geofox() || open == lidOpen) return;
    lidOpen = open;
    if (thera) {
        sa11x0->setGpio(24, open);
        updateLines();
        return;
    }
    applyCase();
    if (osaris()) {
        if (open && standby && !powerIn.batteryLow && (soc.intc.enabled & (1u << winIrq::eint1))) {
            setStandby(false);
            halt = false;
        }
        updateLines();
        return;
    }
    // ECust drives PB6 high before standby when opening the case should wake the machine.
    if (open && standby && soc.gpio.output(WinGpio::b, 6) && soc.gpio.pin(WinGpio::b, 6)) {
        pulseWakePin();
        if (!eiger) standby = false;
    }
}

// Port A while KSCAN drives the columns: 0 all high, 8 + n column n alone; 1 (all low) and 2 (none) give
// no rows.
uint8_t WindermereMachine::keyboardRows(uint8_t kscan) const {
    uint8_t rows = 0;
    if (kscan == 0)
        for (uint8_t m : matrix) rows |= m;
    else if (kscan >= 8)
        rows = matrix[kscan - 8];
    return rows & 0x7f;
}

void WindermereMachine::updateGeofoxPointerLine() {
    if (geofoxPointer.hasPacket()) soc.intc.raise(winIrq::eint2);
    else soc.intc.clear(winIrq::eint2);
}

void WindermereMachine::setPointerPosition(int x, int y) {
    if (!geofox()) return;
    geofoxPointer.moveTo(x, y);
    updateGeofoxPointerLine();
    updateLines();
}

void WindermereMachine::movePointerBy(int dx, int dy) {
    if (!geofox()) return;
    geofoxPointer.moveBy(dx, dy);
    updateGeofoxPointerLine();
    updateLines();
}

void WindermereMachine::setPointerTouch(bool down) {
    if (!geofox()) return;
    pen = down;
    geofoxPointer.setTouch(down);
    updateGeofoxPointerLine();
    updateLines();
}

void WindermereMachine::setPointerMenu(bool down) {
    if (!geofox()) return;
    geofoxPointer.setMenu(down);
    updateGeofoxPointerLine();
    updateLines();
}

bool WindermereMachine::powerKeyDown() const {
    if (netPad) return netPad->powerKey;
    return thera ? keyDown(psion7Keys::powerColumn, psion7Keys::powerRow) : geofoxPowerKey;
}

void WindermereMachine::setPowerKey(bool down) {
    if (netPad) {
        if (netPad->powerKey == down) return;
        netPad->powerKey = down;
        // While asleep the button wakes the SA-1110 without an EPOC off key event.
        netPad->fpga.setPowerKey(down && !inStandby());
        updateNetPadIrq();
        updateLines();
        return;
    }
    if (thera) {
        setKey(psion7Keys::powerColumn, psion7Keys::powerRow, down);
        return;
    }
    if (!geofox()) return;
    geofoxPowerKey = down;
    driveWakePin(down);
}

void WindermereMachine::setPen(bool down, int x, int y) {
    if (netPad) {
        pen = down;
        if (down) {
            unsigned rawX, rawY;
            const auto [px, py] = netpadBoard::landscapePoint(x, y, options.netPadPortrait);
            netpadBoard::touchReading(px, py, rawX, rawY);
            touchRaw[0] = rawX;
            touchRaw[1] = rawY;
        }
        sa11x0->setGpio(netpadBoard::penIrq, down);
        updateLines();
        return;
    }
    if (thera) {
        pen = down;
        if (down) {
            unsigned rawX, rawY;
            psion7Board::touchReading(x, y, rawX, rawY);
            touchRaw[0] = rawX;
            touchRaw[1] = rawY;
        }
        thera->setPen(down, touchRaw[0], touchRaw[1]);
        updateTheraPins();
        updateLines();
        return;
    }
    if (geofox()) {
        pen = down;
        if (down) geofoxPointer.moveTo(x, y);
        geofoxPointer.setTouch(down);
        updateGeofoxPointerLine();
        updateLines();
        return;
    }
    const bool pressed = down && !pen;
    pen = down;
    if (eiger) {
        if (down) {
            if (osaris()) osarisBoard::touchReading(x, y, touchRaw[0], touchRaw[1]);
            else psion5Board::touchReading(x, y, touchRaw[0], touchRaw[1]);
        }
        eiger->setDigitiser(down, touchRaw[0], touchRaw[1]);
        if (osaris() && pressed && standby && !powerIn.batteryLow && (soc.intc.enabled & (1u << winIrq::eint2))) {
            setStandby(false);
            halt = false;
        }
        // EPOC leaves PD7 driven high in standby when tapping the screen should wake it.
        if (!osaris() && pressed && standby && soc.gpio.output(WinGpio::d, 7) && soc.gpio.pin(WinGpio::d, 7))
            pulseWakePin();
        updateLines();
        return;
    }
    if (down) {
        if (options.series5mx) psion5mxBoard::touchReading(x, y, touchRaw[0], touchRaw[1]);
        else revoBoard::touchReading(x, y, touchRaw[0], touchRaw[1]);
        soc.ssp.channel[revoBoard::touchXChannel] = touchRaw[0];
        soc.ssp.channel[revoBoard::touchYChannel] = touchRaw[1];
        // The 5mx ADC's power-down mode enables PENIRQ only with PD1 and PD0 clear.
        const bool penWake = (soc.ssp.lastCommand & 3) == 0;
        if (!options.series5mx || !standby || penWake) soc.intc.raise(winIrq::eint3);
        if (options.series5mx && pressed && penWake) standby = false;
    } else {
        soc.intc.clear(winIrq::eint3);
    }
    updateLines();
}

bool WindermereMachine::setSeries7Card(Series7Slot slot, bool inserted, bool locked) {
    if (!thera || (slot == series7PcCard && inserted && (pcCardModem || pcCardEthernet || waveLan))) return false;
    auto& card = series7Cards[series7Socket(slot)];
    if (inserted) {
        if (!card.present() && !card.attach(sdCardStore(slot), locked)) return false;
    } else {
        card.detach();
    }
    updateSeries7CardPins();
    updateLines();
    return true;
}

void WindermereMachine::setSeries7CardWriteProtect(Series7Slot slot, bool locked) {
    if (!thera) return;
    series7Cards[series7Socket(slot)].setWriteProtected(locked);
    updateSeries7CardPins();
    updateLines();
}

bool WindermereMachine::compactFlashInserted() const {
    if (thera) return series7CardInserted(series7CompactFlash);
    if (geofoxCard) return geofoxCard->present() && cardStoreEpoch == sdCardStore(1).epoch();
    if (osarisCard) return osarisCard->present() && cardStoreEpoch == sdCardStore(1).epoch();
    return hasEtna() && etna.present();
}

bool WindermereMachine::insertCompactFlash(bool writeProtected) {
    if (thera) return setSeries7Card(series7CompactFlash, true, writeProtected);
    if (pcCardModem) return false;
    if (geofoxCard || osarisCard) {
        if (cardStoreEpoch != sdCardStore(1).epoch()) {
            if (geofoxCard) geofoxCard->detach();
            else osarisCard->detach();
        }
        const auto sectors = sdCardStore(1).sectorCount();
        if (!sectors || sectors > CfAta::maxSectors) return false;
        const CfAta::Bus media{uint32_t(sectors), !writeProtected, true, nullptr,
            [](void*, uint32_t sector, uint8_t* data) { return sdCardStore(1).read(sector, data); },
            [](void*, uint32_t sector, const uint8_t* data) { return sdCardStore(1).write(sector, data); },
            [](void*) { return bool(sdCardStore(1).snapshot()); }, nullptr};
        if (!(geofoxCard ? geofoxCard->attach(media) : osarisCard->attach(media))) return false;
        cardStoreEpoch = sdCardStore(1).epoch();
        soc.intc.raise(winIrq::mediaChange);
        cardStoreId = {};
        const char* id = sdCardStore(1).getId();
        std::memcpy(cardStoreId.data(), id, std::min(std::strlen(id), cardStoreId.size()));
        if (geofoxCard) updateGeofoxCardLines();
        else updateOsarisCardLines();
        return true;
    }
    if (!hasEtna() || !etna.attach(writeProtected)) return false;
    soc.intc.raise(winIrq::mediaChange);
    updateEtnaLines();
    return true;
}

void WindermereMachine::ejectCompactFlash() {
    if (thera) {
        setSeries7Card(series7CompactFlash, false);
        return;
    }
    if (!compactFlashInserted()) return;
    if (geofoxCard) {
        geofoxCard->detach();
        soc.intc.raise(winIrq::mediaChange);
        updateGeofoxCardLines();
        return;
    }
    if (osarisCard) {
        osarisCard->detach();
        soc.intc.raise(winIrq::mediaChange);
        updateOsarisCardLines();
        return;
    }
    etna.detach();
    soc.intc.raise(winIrq::mediaChange);
    updateEtnaLines();
}

void WindermereMachine::setCompactFlashWriteProtect(bool locked) {
    if (thera) {
        setSeries7CardWriteProtect(series7CompactFlash, locked);
        return;
    }
    if (!compactFlashInserted()) return;
    if (geofoxCard) {
        geofoxCard->setWriteProtected(locked);
        updateGeofoxCardLines();
        return;
    }
    if (osarisCard) {
        osarisCard->setWriteProtected(locked);
        updateOsarisCardLines();
        return;
    }
    etna.setWriteProtected(locked);
    updateEtnaLines();
}

bool WindermereMachine::setPcCardModem(bool inserted, std::string& error) {
    if (!geofoxCard && !thera) return false;
    if (inserted == bool(pcCardModem)) return true;
    if (inserted) {
        if (thera && series7LegacySockets) {
            error = "Restart the Series 7 to update its saved card sockets.";
            return false;
        }
        if (pcCardEthernet || waveLan) {
            error = "Eject the PC Card network card first.";
            return false;
        }
        if (thera ? series7CardInserted(series7PcCard) : compactFlashInserted()) {
            error = "Eject the PC Card storage card first.";
            return false;
        }
        auto card = std::make_unique<GeofoxModem>(this, [](void* context) {
            return static_cast<WindermereMachine*>(context)->nanoseconds();
        });
        if (!card->start(error)) return false;
        pcCardModem = std::move(card);
    } else {
        pcCardModem.reset();
    }
    if (thera) {
        updateSeries7CardPins();
        updateLines();
    } else {
        soc.intc.raise(winIrq::mediaChange);
        updateGeofoxCardLines();
    }
    return true;
}

std::string WindermereMachine::pcCardModemState() const {
    return pcCardModem ? pcCardModem->describe() : "off";
}

bool WindermereMachine::setPcCardEthernet(bool inserted, std::string& error) {
    if (!options.netBook) return false;
    if (inserted == bool(pcCardEthernet)) return true;
    if (inserted) {
        if (series7CardInserted(series7PcCard) || pcCardModem || waveLan) {
            error = "Eject the current PC Card first.";
            return false;
        }
        auto card = std::make_unique<NetBookEthernet>();
        if (!card->valid()) {
            error = "Couldn't start the virtual Ethernet network.";
            return false;
        }
        pcCardEthernet = std::move(card);
    } else {
        pcCardEthernet.reset();
    }
    updateSeries7CardPins();
    updateLines();
    return true;
}

bool WindermereMachine::setWaveLan(bool inserted, std::string& error) {
    if (!options.netBook && !netPad) {
        error = "WaveLAN is unavailable for this machine.";
        return false;
    }
    if (inserted == bool(waveLan)) return true;
    if (inserted) {
        if (thera && (series7CardInserted(series7PcCard) || pcCardModem || pcCardEthernet)) {
            error = "Eject the current PC Card first.";
            return false;
        }
        if (netPadGsm) {
            error = "Eject the GSM card first.";
            return false;
        }
        auto card = std::make_unique<PsionWaveLan>();
        if (!card->valid()) {
            error = "Couldn't start the virtual Wi-Fi network.";
            return false;
        }
        waveLan = std::move(card);
    } else {
        waveLan.reset();
    }
    if (netPad) updateNetPadIrq();
    else updateSeries7CardPins();
    updateLines();
    return true;
}

bool WindermereMachine::waveLanAssociated() const {
    return waveLan && waveLan->associated();
}

std::unique_ptr<NetPadGsm> WindermereMachine::makeNetPadGsm() {
    auto network = std::make_unique<frondNet::SlirpIp>();
    if (!network->Valid()) return {};
    return std::make_unique<NetPadGsm>(this, [](void* context) {
        return static_cast<WindermereMachine*>(context)->elapsedNs;
    }, std::move(network));
}

bool WindermereMachine::setNetPadGsm(bool inserted, std::string& error) {
    if (!netPadGsmSupported()) {
        error = "GSM requires netPad firmware build 247.";
        return false;
    }
    if (inserted == bool(netPadGsm)) return true;
    if (inserted) {
        if (waveLan) {
            error = "Eject the WaveLAN card first.";
            return false;
        }
        netPadGsm = makeNetPadGsm();
        if (!netPadGsm) {
            error = "Couldn't start the virtual GSM network.";
            return false;
        }
    } else {
        netPadGsm.reset();
    }
    updateNetPadIrq();
    updateLines();
    return true;
}

bool WindermereMachine::netPadGsmConnected() const {
    return netPadGsm && netPadGsm->connected();
}

void WindermereMachine::updateGeofoxCardLines() {
    if (geofoxCard->present() && !compactFlashInserted()) {
        geofoxCard->detach();
        soc.intc.raise(winIrq::mediaChange);
    }
    auto& gpio = soc.gpio;
    const bool fiveVolts = gpio.pin(WinGpio::d, 3);
    const bool socketSupply = gpio.pin(WinGpio::d, 2) || fiveVolts;
    const bool reset = gpio.pin(WinGpio::e, 3);
    if (fiveVolts) gpio.input[WinGpio::e] |= 4;
    else gpio.input[WinGpio::e] &= ~4;
    geofoxCard->setPins({socketSupply, reset});
    if (pcCardModem) pcCardModem->setGeofoxPins({fiveVolts, reset || gpio.pin(WinGpio::d, 7)});
    eiger->mediaDetectHigh = !geofoxCard->detected() && !(pcCardModem && pcCardModem->present());
    // Geofox's PC Card IREQ is dispatched through EINT1 by the board driver.
    if (pcCardModem ? pcCardModem->interrupt() : geofoxCard->interrupt()) soc.intc.raise(winIrq::eint1);
    else soc.intc.clear(winIrq::eint1);
    updateLines();
}

bool WindermereMachine::geofoxCardAccess(uint32_t address, unsigned size, bool write, void* data) {
    if (size != 1 && size != 2 && size != 4) return refuse(address, size, write, 0, "wide Geofox PC Card access");
    catchUp();
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    mmioSeen = true;
    updateGeofoxCardLines();
    if (address == GeofoxPcCard::registerBase) {
        if (!write) {
            const uint32_t status = pcCardModem ? pcCardModem->status() : geofoxCard->status();
            std::memcpy(data, &status, size);
        }
    } else {
        const uint32_t offset = address - GeofoxPcCard::cardBase;
        auto* bytes = static_cast<uint8_t*>(data);
        if (!(pcCardModem ? pcCardModem->access(offset, size, write, bytes)
                         : geofoxCard->access(offset, size, write, bytes)))
            return refuse(address, size, write, 0, "unmapped Geofox PC Card access");
        updateGeofoxCardLines();
    }
    if (mmioTrace) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        mmioTrace(cpuGetCurInstrPC(cpuCore), address, size, write, value);
    }
    return true;
}

void WindermereMachine::updateOsarisCardLines() {
    auto& b = soc.gpio.input[WinGpio::b];
    b = uint8_t((b & ~1u) | (eiger->cardEnabled() && osarisCard->readyPin() ? 1u : 0u));
    if (osarisCard->interrupt()) soc.intc.raise(winIrq::extFiq);
    else soc.intc.clear(winIrq::extFiq);
    updateLines();
}

bool WindermereMachine::osarisCardAccess(uint32_t address, unsigned size, bool write, void* data) {
    if (size != 1 && size != 2 && size != 4) return refuse(address, size, write, 0, "wide CL-PS6700 access");
    catchUp();
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    mmioSeen = true;
    if (osarisCard->present() && !compactFlashInserted()) osarisCard->detach();
    if (!eiger->cardEnabled()) {
        if (!write) std::memset(data, 0xff, size);
    } else if (!osarisCard->access(address - ClPs6700::cardBase, size, write, static_cast<uint8_t*>(data))) {
        return refuse(address, size, write, 0, "unmapped CL-PS6700 register");
    }
    updateOsarisCardLines();
    if (mmioTrace) {
        uint32_t value = 0;
        std::memcpy(&value, data, size);
        mmioTrace(cpuGetCurInstrPC(cpuCore), address, size, write, value);
    }
    return true;
}

void WindermereMachine::updateEtnaLines() {
    if (options.series5mx) {
        auto& input = soc.gpio.input[WinGpio::d];
        input = uint8_t((input & ~0x80u) | (etna.present() ? 0x80u : 0));
    }
    // ETNA's child interrupts go through IrqExt1. MCEOI acknowledges the separate door edge.
    if (etna.interrupt()) soc.intc.raise(winIrq::eint1);
    else soc.intc.clear(winIrq::eint1);
    updateLines();
}

bool WindermereMachine::strongArmFrame(Sa11x0::Frame& frame) const {
    if (!sa11x0 || !sa11x0->frame([this](uint32_t pa, void* data, size_t size) {
            return readDram(pa, data, size);
        }, frame)) return false;
    if (netPadPortrait()) {
        const unsigned width = frame.width, height = frame.height;
        std::vector<uint16_t> rotated(frame.rgb565.size());
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                rotated[(width - 1 - x) * height + y] = frame.rgb565[y * width + x];
        frame.rgb565.swap(rotated);
        std::swap(frame.width, frame.height);
    }
    return true;
}

bool WindermereMachine::screen(WinFrame& out) const {
    const auto read = [this](uint32_t pa, void* d, size_t n) { return readDram(pa, d, n); };
    if (sa11x0) {
        Sa11x0::Frame frame;
        if (!strongArmFrame(frame)) return false;
        out = {};
        out.width = frame.width;
        out.height = frame.height;
        out.bpp = frame.depth;
        out.level.resize(frame.rgb565.size());
        for (size_t i = 0; i < frame.rgb565.size(); ++i) {
            const unsigned pixel = frame.rgb565[i];
            const unsigned r = pixel >> 11, g = (pixel >> 5) & 63, b = pixel & 31;
            out.level[i] = uint8_t(15 - ((r * 2 + g * 3 + b) * 15 + 141) / 282);
        }
        return true;
    }
    return eiger ? eiger->screen(standby, read, out) : winLcdDecode(soc.lcd, read, out);
}

// An undefined instruction stops the run: EPOC's boot isn't known to use any on purpose.
void WindermereMachine::undefinedTaken(void* context, uint32_t pc, uint32_t instr) {
    auto& m = *static_cast<WindermereMachine*>(context);
    if (m.undefinedPending) return;
    m.undefinedPending = true;
    m.undefinedPc = pc;
    m.undefinedInstr = instr;
    if (m.eiger || m.sa11x0) cpuSetSlowPath(m.cpuCore, SLOW_PATH_REASON_RESCHEDULE);
}

bool WindermereMachine::refuse(uint32_t address, unsigned size, bool write, uint32_t value, const std::string& text) {
    if (stopped.stop == WinStop::running || stopped.stop == WinStop::budget) {
        stopped.stop = WinStop::refused;
        stopped.pc = cpuGetCurInstrPC(cpuCore);
        stopped.address = address;
        stopped.size = uint8_t(size);
        stopped.write = write;
        stopped.value = value;
        stopped.text = text;
    }
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    return false;
}

std::string WindermereMachine::stopText() const {
    char line[256];
    switch (stopped.stop) {
        case WinStop::running: return "running";
        case WinStop::budget: return "clock budget reached";
        case WinStop::refused:
            if (stopped.write)
                std::snprintf(line, sizeof line, "refused %u-byte write of %08x at %08x, pc %08x: ", stopped.size,
                              stopped.value, stopped.address, stopped.pc);
            else
                std::snprintf(line, sizeof line, "refused %u-byte read at %08x, pc %08x: ", stopped.size,
                              stopped.address, stopped.pc);
            return line + stopped.text;
        case WinStop::idleNoWake: return "halted with no interrupt that can come";
        case WinStop::undefined:
            std::snprintf(line, sizeof line, "undefined instruction %08x at %08x (or a form the CPU doesn't model)",
                          stopped.value, stopped.pc);
            return line;
    }
    return "?";
}

void WindermereMachine::updateFlashReadHook() {
    if (options.netPad247) {
        const auto read = [](void* context, uint32_t pa, uint_fast8_t size, uint8_t* data) {
            static_cast<WindermereMachine*>(context)->readNetPadFlash(pa, size, data);
        };
        romSetReadHook(primaryRom, 0, 4, netPadFlashIdentifier ? +read : nullptr, this);
        return;
    }
    if (options.netBook) {
        const auto read = [](void* context, uint32_t pa, uint_fast8_t size, uint8_t* data) {
            static_cast<WindermereMachine*>(context)->readNetBookFlash(pa, size, data);
        };
        romSetReadHook(primaryRom, 0, options.romChipBytes, netBookFlash.arrayMode() ? nullptr : +read, this);
        return;
    }
    const auto read = [](void* context, uint32_t pa, uint_fast8_t size, uint8_t* data) {
        static_cast<WindermereMachine*>(context)->readSeries7Flash(pa, size, data);
    };
    romSetReadHook(primaryRom, Psion7Flash::base, Psion7Flash::base + Psion7Flash::size,
                   series7Flash.overridesRom() ? +read : nullptr, this);
}

void WindermereMachine::flashModeChanged() {
    updateFlashReadHook();
    cpuArm920LeanFlush(cpuCore);
    cpuDropTranslatedCode(cpuCore);
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
}

bool WindermereMachine::writeNetPadFlash(uint32_t address, uint_fast8_t size, const void* data) {
    uint32_t value = 0;
    if (size <= 4) std::memcpy(&value, data, size);
    const uint32_t offset = address & (options.romChipBytes - 1);
    if (offset || size != 4 || (value != 0x00900090 && value != 0xffffffff))
        return refuse(address, size, true, value, "unmodelled netPad flash command");
    const bool identifier = value == 0x00900090;
    if (netPadFlashIdentifier != identifier) {
        netPadFlashIdentifier = identifier;
        flashModeChanged();
    }
    return true;
}

void WindermereMachine::readNetPadFlash(uint32_t offset, unsigned size, uint8_t* data) {
    // The boot code reads the Intel manufacturer ID from both 16-bit lanes.
    constexpr uint8_t intelId[] = {0x89, 0, 0x89, 0};
    if (netPadFlashIdentifier && offset + size <= sizeof intelId) std::memcpy(data, intelId + offset, size);
    else std::memcpy(data, romImage.data() + offset, size);
}

bool WindermereMachine::writeNetBookFlash(uint32_t address, uint_fast8_t size, const void* data) {
    if ((size == 1 || size == 2 || size == 4) && !(address & 1)) {
        const uint8_t command = *static_cast<const uint8_t*>(data);
        const bool wasArray = netBookFlash.arrayMode();
        if (netBookFlash.write(command)) {
            if (netBookFlash.arrayMode() != wasArray) flashModeChanged();
            return true;
        }
        return refuse(address, size, true, command, "unmodelled netBook flash command");
    }
    return refuse(address, size, true, 0, "unaligned netBook flash command");
}

void WindermereMachine::readNetBookFlash(uint32_t offset, unsigned size, uint8_t* data) {
    if (netBookFlash.arrayMode()) std::memcpy(data, romImage.data() + offset, size);
    else netBookFlash.read(offset, size, data);
}

void WindermereMachine::readSeries7Flash(uint32_t offset, unsigned size, uint8_t* data) {
    const uint32_t at = offset - Psion7Flash::base;
    if (series7Flash.arrayMode())
        std::memcpy(data, series7Flash.data(romImage.data() + Psion7Flash::base) + at, size);
    else
        series7Flash.read(at, size, data);
}

bool WindermereMachine::writeSeries7Flash(uint32_t address, uint32_t offset, uint_fast8_t size, const void* data) {
    const uint32_t at = offset - Psion7Flash::base;
    uint32_t value = 0;
    if (size == 4 && !(at & 3)) {
        std::memcpy(&value, data, size);
        const bool wasArray = series7Flash.arrayMode();
        if (series7Flash.write(romImage.data() + Psion7Flash::base, at, value)) {
            if (series7Flash.arrayMode() != wasArray) flashModeChanged();
            return true;
        }
    }
    return refuse(address, size, true, value, "unmodelled Series 7 flash command");
}

bool WindermereMachine::access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& m = *static_cast<WindermereMachine*>(context);
    if (m.thera && address >= PsionThera::base && address < 2 * csSize) {
        m.catchUp();
        m.mmioSeen = true;
        uint32_t value = 0;
        if (write && size <= 4) std::memcpy(&value, data, size);
        const auto divisor = m.thera->buzzerDivisor();
        const bool level = m.thera->buzzerLevel();
        if (!m.thera->access(address - PsionThera::base, size, write, value))
            return m.refuse(address, size, write, value, "unmodelled Thera register");
        if (!write) std::memcpy(data, &value, size);
        if (m.mmioTrace) m.mmioTrace(cpuGetCurInstrPC(m.cpuCore), address, size, write, value);
        if (write) {
            if (divisor != m.thera->buzzerDivisor() || level != m.thera->buzzerLevel()) m.updateTheraBuzzer();
            m.updateTheraPins();
            m.updateLines();
            cpuSetSlowPath(m.cpuCore, SLOW_PATH_REASON_RESCHEDULE);
        }
        return true;
    }
    if (m.netPad && address >= NetPadFpga::base && address < NetPadFpga::base + NetPadFpga::span) {
        m.catchUp();
        m.mmioSeen = true;
        uint32_t value = 0;
        if (write && size <= 4) std::memcpy(&value, data, size);
        const unsigned offset = address - NetPadFpga::base;
        auto& board = *m.netPad;
        const bool ready = board.fpga.done();
        const bool scannerWasPowered = board.fpga.scannerPowered();
        const bool audio = ready && offset >= 0x200 && offset <= 0x208;
        const bool mmc = ready && offset >= 0x100 && offset <= 0x108;
        const bool mapped = audio ? board.ac97.access(offset - 0x200, size, write, value, m.elapsedNs) :
                            mmc ? board.mmc.access(offset - 0x100, size, write, value, m.elapsedNs) :
                                  board.fpga.access(offset, size, write, value, board.mmc.present(),
                                                    m.waveLan || m.netPadGsm,
                                                    m.netPadGsm ? m.netPadGsm->ready() : m.waveLan && m.waveLan->ready());
        if (!mapped)
            return m.refuse(address, size, write, value, "unmodelled netPad FPGA register");
        if (!write) std::memcpy(data, &value, size);
        if (m.mmioTrace) m.mmioTrace(cpuGetCurInstrPC(m.cpuCore), address, size, write, value);
        if (write) {
            m.sa11x0->setGpio(netpadBoard::fpgaInit, m.netPad->fpga.init());
            m.sa11x0->setGpio(netpadBoard::fpgaDone, board.fpga.done());
            if ((board.fpga.done() && !ready) || offset == 0x20) {
                board.mmc.power(board.fpga.powerConfig() & 0x40);
                if (scannerWasPowered != board.fpga.scannerPowered()) {
                    if (scannerWasPowered) board.scanner.startSsi();
                    m.bindNetPadScanner();
                }
                m.infraredChanged();
            }
            if (offset == 0x1e) m.serialDtrChanged();
            m.updateNetPadIrq();
            m.updateLines();
            cpuSetSlowPath(m.cpuCore, SLOW_PATH_REASON_RESCHEDULE);
        }
        return true;
    }
    // ROM copies: each chip select repeats its chip.
    if (address < 2 * csSize) {
        if (m.options.bootFlash || (address >= cs1Base && !m.options.cs1Bytes())) {
            if (!write) std::memset(data, 0xff, size);
            return true;
        }
        const bool second = address >= cs1Base;
        const uint32_t chip = second ? m.options.cs1Bytes() : m.options.romChipBytes;
        const uint32_t offset = address & (chip - 1);
        if (offset + size > chip) return m.refuse(address, size, write, 0, "ROM access across a copy");
        const auto* rom = m.romImage.data() + (second ? m.options.romChipBytes : 0);
        if (m.options.netBook && !second) {
            if (write) return m.writeNetBookFlash(address, size, data);
            m.readNetBookFlash(offset, size, static_cast<uint8_t*>(data));
            return true;
        }
        if (m.options.netPad247 && !second) {
            if (write) return m.writeNetPadFlash(address, size, data);
            m.readNetPadFlash(offset, size, static_cast<uint8_t*>(data));
            return true;
        }
        if (m.thera && !second && Psion7Flash::contains(offset) && Psion7Flash::contains(offset + size - 1)) {
            if (write) return m.writeSeries7Flash(address, offset, size, data);
            m.readSeries7Flash(offset, size, static_cast<uint8_t*>(data));
            return true;
        }
        if (write) return m.refuse(address, size, write, 0, "write to ROM");
        std::memcpy(data, rom + offset, size);
        return true;
    }
    if (m.sa11x0 && address >= Sa11x0::cardBase && address < Sa11x0::cardEnd && size <= 4) {
        uint32_t value = 0;
        // The CPU still charges the bus access and stops at device events. A buffered read within a sector
        // moves only the ATA cursor. The last read sets up the next sector and must settle the device clocks.
        if (m.bufferedNetBookReads && !m.mmioTrace && !write && size == 4 && address == 0x30000000 &&
            m.series7Cards[series7CompactFlash].readIoDataWord(value)) {
            std::memcpy(data, &value, sizeof(value));
            return true;
        }
        m.catchUp();
        m.mmioSeen = true;
        if (write) std::memcpy(&value, data, size);
        if (!m.sa11x0->accessCard(address, size, write, value))
            return m.refuse(address, size, write, value, "unmodelled StrongARM card window");
        if (!write) std::memcpy(data, &value, size);
        if (m.mmioTrace) m.mmioTrace(cpuGetCurInstrPC(m.cpuCore), address, size, write, value);
        m.updateLines();
        cpuSetSlowPath(m.cpuCore, SLOW_PATH_REASON_RESCHEDULE);
        return true;
    }
    const uint32_t bankBytes = m.ramBankBytes();
    const int bank = m.dramBank(address);
    if (bank >= 0) {
        const uint32_t offset = address & (bankBytes - 1);
        if (offset + size > bankBytes) return m.refuse(address, size, write, 0, "DRAM access across a copy");
        const uint32_t at = offset + bank * bankBytes;
        if (write) std::memcpy(m.ramBuffer + at, data, size);
        else std::memcpy(data, m.ramBuffer + at, size);
        return true;
    }
    // The empty banks: writes go nowhere, reads give 0. ASSUMPTION "Windermere empty DRAM bank": an empty
    // bank reads 0, which fails the bootstrap's pattern test as any value but the written one would.
    if (address >= dramBase + (m.sa11x0 ? 0x08000000 : bankSize)) {
        const bool zeroBankBurst = m.sa11x0 && !write && size == 32 && address >= 0xe0000000 && address < 0xe8000000;
        m.emptyBankAccesses += zeroBankBurst ? 8 : 1;
        if (!write) std::memset(data, 0, size);
        return true;
    }
    if (address >= m.asic.base && address - m.asic.base < m.asic.size) {
        if (size != 1 && size != 2 && size != 4) return m.refuse(address, size, write, 0, "register access wider than a word");
        if (address & (size - 1)) return m.refuse(address, size, write, 0, "unaligned register access");
        uint32_t value = 0;
        if (write) std::memcpy(&value, data, size);
        if (!(m.*m.asic.access)(address - m.asic.base, size, write, value)) return false;
        if (!write) std::memcpy(data, &value, size);
        return true;
    }
    if (m.geofoxCard && (address == GeofoxPcCard::registerBase ||
                        (address >= GeofoxPcCard::cardBase && address < Eiger::base)))
        return m.geofoxCardAccess(address, size, write, data);
    if (m.osarisCard && address >= ClPs6700::cardBase && address - ClPs6700::cardBase < ClPs6700::size)
        return m.osarisCardAccess(address, size, write, data);
    if (m.hasEtna() && address >= psion5mxBoard::etnaBase &&
        address < psion5mxBoard::etnaBase + psion5mxBoard::etnaSize && size <= 4) {
        uint32_t value = 0;
        if (write) std::memcpy(&value, data, size);
        if (!m.etnaAccess(address - psion5mxBoard::etnaBase, size, write, value)) return false;
        if (!write) std::memcpy(data, &value, size);
        return true;
    }
    if (m.hasEtna() && address >= PsionEtna::cardBase &&
        address < PsionEtna::cardBase + 4 * PsionEtna::windowSize && (size == 1 || size == 2 || size == 4)) {
        m.catchUp();
        cpuSetSlowPath(m.cpuCore, SLOW_PATH_REASON_RESCHEDULE);
        m.mmioSeen = true;
        // The bootloader's sector copy read: the batch ends after it, so run() can look at the pass.
        if (m.copyLoopFound && m.pollSkip && m.history.empty() && !m.mmioTrace && !write && size == 2 &&
            cpuGetCurInstrPC(m.cpuCore) == copyReadPc)
            m.copyHit = true;
        m.etna.accessCard(address - PsionEtna::cardBase, size, write, static_cast<uint8_t*>(data), m.series5Etna());
        m.updateEtnaLines();
        if (m.mmioTrace) {
            uint32_t value = 0;
            std::memcpy(&value, data, size);
            m.mmioTrace(cpuGetCurInstrPC(m.cpuCore), address, size, write, value);
        }
        return true;
    }
    uint32_t value = 0;
    if (write && size <= 4) std::memcpy(&value, data, size);
    return m.refuse(address, size, write, value, "nothing is mapped here");
}

bool WindermereMachine::etnaAccess(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    if ((size != 1 && size != 2 && size != 4) || offset >= 0x10 || (offset & (size - 1)))
        return refuse(psion5mxBoard::etnaBase + offset, size, write, value, "unmapped ETNA register");
    catchUp();
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    mmioSeen = true;
    if (write) {
        for (unsigned i = 0; i < size; ++i) etna.writeReg(offset + i, uint8_t(value >> (8 * i)));
        if (offset <= PsionEtna::portA && offset + size > PsionEtna::portA) pins();
    } else {
        const auto output = series5Eeprom.DataOut();
        const bool eepromBit = series5Etna() ? !output.driven || output.high : eeprom.dataOut();
        value = 0;
        for (unsigned i = 0; i < size; ++i)
            value |= uint32_t(etna.readReg(offset + i, eepromBit, options.bootFlash)) << (8 * i);
    }
    updateEtnaLines();
    if (mmioTrace) mmioTrace(cpuGetCurInstrPC(cpuCore), psion5mxBoard::etnaBase + offset, size, write, value);
    return true;
}

bool WindermereMachine::eigerMmio(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    catchUp();
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    mmioSeen = true;
    soc.timeNs = elapsedNs;
    if (series5Etna() && write && offset == 0x500) eiger->cardSupply = etna.powered() ? 3300 : 0;
    if (osaris() && !write && offset == 0) {
        const auto out = series5Eeprom.DataOut();
        auto& input = soc.gpio.input[WinGpio::a];
        input = uint8_t((input & 0x7f) | (out.driven && out.high ? 0x80 : 0));
    }
    if (eiger->access(offset, size, write, value) != WinAccess::ok)
        return refuse(asic.base + offset, size, write, value, "unmodelled Eiger register");
    if (mmioTrace) mmioTrace(cpuGetCurInstrPC(cpuCore), asic.base + offset, size, write, value);
    if (fastOn && !write && size == 4 && offset == Eiger::intStatus && !(value & eigerTc2Mask))
        notePollRead();
    if (osarisCard && offset == 0x1100 && write) updateOsarisCardLines();
    else updateLines();
    return true;
}

bool WindermereMachine::windermereMmio(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    // The registers see the time at the instruction doing the access, and the batch ends after it, as the
    // access may have moved the next event.
    catchUp();
    cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    mmioSeen = true;
    soc.timeNs = elapsedNs;
    // PD7 reads the line: the gauge's level where the host lets go.
    if (!options.series5mx && offset == 0xe0c && !write) {
        uint8_t& d = soc.gpio.input[WinGpio::d];
        d = uint8_t(gauge.released(elapsedNs) ? d | 0x80 : d & ~0x80);
    }
    const uint32_t written = value;
    if (soc.access(offset, size, write, value) != WinAccess::ok) {
        char text[64];
        std::snprintf(text, sizeof text, "Windermere register %03x isn't modelled", offset);
        return refuse(Windermere::base + offset, size, write, written, text);
    }
    if (mmioTrace) mmioTrace(cpuGetCurInstrPC(cpuCore), Windermere::base + offset, size, write, value);
    // INTSR's raw bits read by a poll loop: the batch ends after it, so run() can look at the pass.
    if (offset == 0x504 && !write) notePollRead();
    if (options.series5mx && write && (offset == 0xe04 || offset == 0xe14)) updateEtnaLines();
    else updateLines();
    return true;
}

// The board's pins after a GPIO change: the EEPROM on PB0 (CS), PB1 (clock), PE2 (data in), PE3 (data out),
// and the gauge on PD7, which the host pulls low where it drives the pin with a 0.
void WindermereMachine::pins() {
    if (series5Etna()) {
        const auto& gpio = soc.gpio;
        series5Eeprom.Pins(gpio.pin(WinGpio::b, 0), gpio.pin(WinGpio::b, 1), true, (etna.port & 4) != 0);
    } else if (osaris()) {
        auto& gpio = soc.gpio;
        series5Eeprom.Pins(gpio.pin(WinGpio::b, 3), gpio.pin(WinGpio::b, 2), true, gpio.pin(WinGpio::d, 6));
    } else if (options.series5mx) {
        const auto& g = soc.gpio;
        eeprom.pins(g.pin(WinGpio::b, 0), g.pin(WinGpio::b, 1), true, (etna.port & 4) != 0);
        etna.setPowerDisabled(g.output(WinGpio::b, 7) && (g.data[WinGpio::b] & 0x80));
    } else if (geofoxCard) {
        updateGeofoxCardLines();
    } else {
        revoEepromPins(soc, eeprom);
        gauge.setRate(soc.cpuHz(), runHz());
        gauge.host(soc.gpio.output(WinGpio::d, 7) && !(soc.gpio.data[WinGpio::d] & 0x80), elapsedNs);
    }
    infraredChanged();
    serialDtrChanged();
}

void WindermereMachine::serialDtrChanged() {
    const bool dtr = serialPowered() && serialDtr();
    if (dtr != cableDtr) {
        cableDtr = dtr;
        ++(dtr ? dtrRises : dtrDrops);
    }
}

void WindermereMachine::notePollRead() {
    if (!pollLoopsFound || !pollSkip || !history.empty()) return;
    if (eiger && cycleCount < pollQuietUntil) return;
    const uint32_t pc = cpuGetCurInstrPC(cpuCore), lr = cpuGetRegisters(cpuCore)[14];
    const auto table = pollTable(options.asic);
    for (unsigned n = 0; n < table.size; ++n)
        if ((pollLoopsFound >> n & 1) && table.loops[n].readPc == pc && table.loops[n].lr == lr)
            pollHit = n + 1;
}

bool WindermereMachine::strongArmMmio(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    // Reading the OS timer counter moves no event: delay loops poll it, and the span goes on.
    if (write || offset != 0x10000010) mmioSeen = true;
    catchUp();
    const uint64_t beforeHz = write ? runHz() : 0;
    const uint32_t address = Sa11x0::base + offset;
    const bool wasSleeping = sa11x0->sleeping();
    if (!sa11x0->access(address, size, write, value))
        return refuse(address, size, write, value, "unmodelled StrongARM register");
    if (write) {
        const bool sleepChanged = wasSleeping != sa11x0->sleeping();
        if (sleepChanged) updateTheraBuzzer();
        if (netPad && (sleepChanged || (address >= 0x90040004 && address <= 0x9004000c)))
            updateNetPadGpio();
        if (netPad || thera) {
            if (sleepChanged || (address >= 0x90040004 && address <= 0x9004000c)) {
                if (netPad) updateNetPadSerialInputs();
                else updateSeries7SerialInputs();
                serialDtrChanged();
            }
            if (sleepChanged || (address >= 0x80030000 && address <= 0x80040060))
                infraredChanged();
        }
        const uint64_t afterHz = runHz();
        if (afterHz != beforeHz) nsRest = uint64_t(__uint128_t(nsRest) * afterHz / beforeHz);
        cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
        updateLines();
    } else if (address == 0x80010014 || address == 0x80030014 || address == 0x80050014 || address == 0x8007006c) {
        // Reading data can clear a receive FIFO interrupt.
        updateLines();
    }
    if (!write) {
        if (fastOn) notePollRead();
        if (pollSkip && history.empty() && !mmioTrace && address == 0x90000010 && size == 4) {
            const uint32_t pc = cpuGetCurInstrPC(cpuCore);
            const auto& wait = strongArmOstWait(options, pc);
            const uint32_t link = cpuGetRegisters(cpuCore)[14];
            strongArmOstRead = pc == wait.read && (link == wait.return1 || link == wait.return2);
        }
        if (pollHit || strongArmOstRead) cpuSetSlowPath(cpuCore, SLOW_PATH_REASON_RESCHEDULE);
    }
    if (mmioTrace) mmioTrace(cpuGetCurInstrPC(cpuCore), address, size, write, value);
    return true;
}

void WindermereMachine::updateLines() {
    const unsigned pins = sa11x0 ? sa11x0->interruptPins() : 0;
    const bool irq = sa11x0 ? (pins & 1) != 0 : eiger ? eiger->irq() : soc.intc.irq();
    const bool fiq = sa11x0 ? (pins & 2) != 0 : soc.intc.fiq();
    if (irq != irqLine) { cpuIrq(cpuCore, false, irq); irqLine = irq; }
    if (fiq != fiqLine) { cpuIrq(cpuCore, true, fiq); fiqLine = fiq; }
}

void WindermereMachine::setStrongArmAudioQueue(AudioQueue* queue) {
    setStrongArmAudioOutput(queue ? RevoSound::Push([queue](uint32_t frame) { audioQueuePush(queue, frame); }) : RevoSound::Push{});
}

void WindermereMachine::setStrongArmAudioOutput(RevoSound::Push push) {
    if (!sa11x0) return;
    strongArmAudioPush = std::move(push);
    strongArmSound.restart(elapsedNs);
    if (netPad) {
        netPadSpeaker = {};
        if (strongArmAudioPush) netPadSpeaker = [this](uint64_t ns, int16_t sample) {
            if (sa11x0->gpioLevel(netpadBoard::speakerEnable))
                strongArmSound.codec(ns, sample, strongArmAudioPush);
        };
    }
    updateTheraBuzzer();
}

void WindermereMachine::updateTheraBuzzer() {
    if (!thera || !strongArmAudioPush) return;
    // The ROM programs half-periods from the 3.6864 MHz Thera clock.
    const unsigned divisor = inStandby() ? 0 : thera->buzzerDivisor();
    constexpr uint64_t tickEighthNs = (8'000'000'000ull + 1'843'200) / 3'686'400;
    strongArmSound.buzzer(elapsedNs, !inStandby() && thera->buzzerLevel(), divisor != 0, divisor, divisor,
                          tickEighthNs, strongArmAudioPush);
}

void WindermereMachine::updateSeries7CardPins() {
    const auto control = thera->pcmciaControl();
    for (unsigned slot = 0; slot < 2; ++slot) {
        const bool power = thera->cardPowered(slot);
        const bool reset = control & (4u << slot);
        if (slot == series7PcCard && pcCardModem) {
            pcCardModem->setPins({power, reset});
            thera->setCardPins(slot, true, pcCardModem->ready(), pcCardModem->interrupt());
        } else if (slot == series7PcCard && waveLan) {
            waveLan->setPins(power, reset);
            thera->setCardPins(slot, true, waveLan->ready(), waveLan->interrupt());
        } else if (slot == series7PcCard && pcCardEthernet) {
            pcCardEthernet->setPins(power, reset);
            thera->setCardPins(slot, true, pcCardEthernet->ready(), pcCardEthernet->interrupt());
        } else {
            auto& card = series7Cards[slot];
            card.setPins(power, reset);
            thera->setCardPins(slot, card.present(), card.ready(), card.interrupt());
        }
    }
    // The line signals again when one interrupt ends with others still waiting. GPIO10 only sees falling edges, and
    // the stock card code clears its flag before the card's interrupt ends, so another one waiting would be lost.
    // Inferred from that code, not measured.
    const uint32_t irqs = thera->irqSources();
    if (irqs && (theraIrqs & ~irqs)) sa11x0->setGpio(10, true);
    theraIrqs = irqs;
    sa11x0->setGpio(10, !irqs);
}

void WindermereMachine::updateNetPadGpio() {
    auto& arm = *sa11x0;
    const bool done = netPad->fpga.done();
    // The 247 board's PROGRAM line is pulled high when the GPIO is released.
    const bool program = options.netPad247 ? !arm.gpioDrivingLow(netpadBoard::fpgaProgram)
                                           : arm.gpioLevel(netpadBoard::fpgaProgram);
    netPad->fpga.program(program);
    if (done && !netPad->fpga.done()) {
        netPad->ac97.reset();
        netPad->mmc.resetInterface();
        netPad->scanner.startSsi();
        bindNetPadScanner();
    }
    arm.setGpio(netpadBoard::fpgaInit, netPad->fpga.init());
    arm.setGpio(netpadBoard::fpgaDone, netPad->fpga.done());
    arm.setGpio(netpadBoard::scl, true);
    netPad->pic.drive(!arm.gpioDrivingLow(netpadBoard::scl), !arm.gpioDrivingLow(netpadBoard::sda));
    arm.setGpio(netpadBoard::sda, netPad->pic.dataHigh());
    arm.setGpio(netpadBoard::picBusy, false);
    if (!arm.gpioLevel(netpadBoard::penSelect)) netPad->adcLow = false;
    updateNetPadIrq();
}

void WindermereMachine::updateNetPadIrq() {
    if (waveLan) {
        waveLan->setPins(netPad->fpga.internalCardPowered(), netPad->fpga.internalCardReset());
        if (waveLan->takeInterruptEdge()) netPad->fpga.latchInternalCardIrq();
    }
    if (netPadGsm) {
        netPadGsm->setPins(netPad->fpga.internalCardPowered(), netPad->fpga.internalCardReset());
        if (netPadGsm->takeInterruptEdge()) netPad->fpga.latchInternalCardIrq();
    }
    netPad->fpga.setPicIrq(netPad->pic.interrupt());
    sa11x0->setGpio(netpadBoard::fpgaIrq, netPad->fpga.irq());
    sa11x0->setGpio(netpadBoard::keyIrq, netPad->powerKey || netPad->fpga.keyIrq());
}

uint16_t WindermereMachine::netPadAdcTransfer(uint16_t tx) {
    if (!sa11x0->gpioLevel(netpadBoard::penSelect)) return 0;
    if (tx & 0x8000) {
        const unsigned channel = (tx >> 12) & 7;
        switch (channel) {
            case 1: netPad->adc = touchRaw[1]; break;
            case 3: netPad->adc = pen ? 700 : 0; break;
            case 4: netPad->adc = pen ? 1700 : 0; break;
            case 5: netPad->adc = touchRaw[0]; break;
            default: netPad->adc = netPad->pic.adc(channel); break;
        }
        netPad->adcLow = true;
        return netPad->adc >> 9;
    }
    if (!netPad->adcLow) return 0;
    netPad->adcLow = false;
    return (netPad->adc & 0x1ff) << 3;
}

void WindermereMachine::updateTheraPins() {
    updateSeries7CardPins();
    sa11x0->setGpio(1, thera->keyIrq());
}

void WindermereMachine::catchUp() {
    // A register access in a late span: the charges owed come first.
    if (lateOwed || cpuSa1100Late(cpuCore)) strongArmLateSettle();
    const uint64_t done = cpuCyclesInProgress(cpuCore);
    if (done > batchAdvanced) {
        settle(done - batchAdvanced);
        batchAdvanced = done;
    }
}

void WindermereMachine::settle(uint64_t ran) {
    if (flatFastTiming()) chargeFast(ran);
    else advance(ran);
}

// Moves every clock domain on by clocks at the CPU clock as it is now.
// The StrongARM boards' part of advance, out of line so the Windermere and Eiger path stays short.
void WindermereMachine::advanceStrongArm(uint64_t ns) {
    const bool changed = sa11x0->advance(ns);
    if (thera) {
        const uint32_t old = thera->irqSources();
        thera->advance(ns);
        bool cardChanged = false;
        if (options.netBook)
            for (auto& card : series7Cards) cardChanged |= card.advance(ns);
        if (cardChanged || old != thera->irqSources()) {
            updateTheraPins();
            updateLines();
            return;
        }
    }
    bool audioIrq = false;
    if (netPad && elapsedNs >= netPad->mmc.nextEvent()) netPad->mmc.advance(elapsedNs);
    if (netPad && netPad->ac97.powered() && elapsedNs >= netPad->ac97.nextEvent()) {
        const unsigned flags = netPad->ac97.advance(elapsedNs, strongArmMicrophone, netPadSpeaker);
        if (flags) {
            netPad->fpga.setAudioIrq(flags);
            updateNetPadIrq();
            audioIrq = true;
        }
    }
    if (changed || audioIrq) updateLines();
}

void WindermereMachine::advance(uint64_t clocks) {
    const uint64_t hz = runHz();
    if (!clocks) return;
    cycleCount += clocks;
    const uint64_t ns = mulDiv(clocks, 1000000000, hz, nsRest);
    elapsedNs += ns;
    if (sa11x0) {
        advanceStrongArm(ns);
        return;
    }
    const uint64_t t32k = mulDiv(clocks, hz32k, hz, rest32k);
    soc.timeNs = elapsedNs;
    if (eiger && standby) {
        if (osaris()) series5Eeprom.Advance(ns);
        soc.rtc.advance(t32k, soc.intc);
        updateLines();
        return;
    }
    const uint64_t t512k = mulDiv(clocks, hz512k, hz, rest512k);
    const uint64_t t2k = mulDiv(clocks, hz2k, hz, rest2k);
    soc.advance(t512k, t2k, t32k);
    if (eiger) {
        series5Eeprom.Advance(ns);
        eiger->advanceUarts(elapsedNs);
    } else {
        eeprom.advance(ns);
        revoEepromSample(soc, eeprom);
        soc.advanceUarts(elapsedNs);
    }
    updateLines();
}

// CPU clocks to the next timer underflow, tick or second, UINT64_MAX with none due.
uint64_t WindermereMachine::cyclesToEvent() const {
    const uint64_t hz = runHz();
    uint64_t best = UINT64_MAX;
    auto consider = [&](uint64_t ticks, uint64_t domainHz, uint64_t rest) {
        if (ticks == UINT64_MAX) return;
        // Clocks c with (c * domainHz + rest) / hz >= ticks.
        const __uint128_t need = __uint128_t(ticks) * hz;
        const uint64_t c = need <= rest ? 1 : uint64_t(div128(need - rest + domainHz - 1, domainHz));
        best = std::min(best, std::max<uint64_t>(c, 1));
    };
    // Host work, on the first clock that reaches hostNextNs (advance's nanoseconds and their remainder).
    if (hostNextNs != UINT64_MAX && hostService)
        consider(hostNextNs > elapsedNs ? hostNextNs - elapsedNs : 0, 1000000000, nsRest);
    if (pcCardModem && !inStandby()) {
        const uint64_t at = pcCardModem->nextEvent();
        if (at != UINT64_MAX) consider(at > elapsedNs ? at - elapsedNs : 0, 1000000000, nsRest);
    }
    if (pcCardEthernet && !inStandby()) {
        const uint64_t at = pcCardEthernet->nextEvent();
        if (at != UINT64_MAX) consider(at > elapsedNs ? at - elapsedNs : 0, 1000000000, nsRest);
    }
    if (netPadGsm && !inStandby()) {
        const uint64_t at = netPadGsm->nextEvent();
        if (at != UINT64_MAX) consider(at > elapsedNs ? at - elapsedNs : 0, 1000000000, nsRest);
    }
    if (waveLan && !inStandby()) {
        const uint64_t at = waveLan->nextEvent();
        if (at != UINT64_MAX) consider(at > elapsedNs ? at - elapsedNs : 0, 1000000000, nsRest);
    }
    if (sa11x0) {
        consider(sa11x0->nsToEvent(), 1000000000, nsRest);
        if (thera) consider(thera->nsToEvent(), 1000000000, nsRest);
        if (netPad) {
            const uint64_t at = std::min(netPad->mmc.nextEvent(), netPad->ac97.nextEvent());
            if (at != UINT64_MAX) consider(at > elapsedNs ? at - elapsedNs : 0, 1000000000, nsRest);
        }
        if (options.netBook)
            for (const auto& card : series7Cards) consider(card.nsToEvent(), 1000000000, nsRest);
        return best;
    }
    consider(soc.rtc.ticksToEvent(), hz32k, rest32k);
    if (eiger && standby) return best;
    for (const WinTimer& t : soc.timers) {
        if (!t.enabled()) continue;
        if (t.fastClock()) consider(t.ticksToEvent(), hz512k, rest512k);
        else consider(t.ticksToEvent(), hz2k, rest2k);
    }
    // The codec's next sample, which may raise its interrupt.
    consider(soc.codec.ticksToEvent(), hz512k, rest512k);
    // The gauge's next level change on PD7, so a poll on the pin sees it at its time.
    const uint64_t gaugeAt = gauge.nextChange(elapsedNs);
    if (gaugeAt != UINT64_MAX) consider(gaugeAt - elapsedNs, 1000000000, nsRest);
    // A byte finishing on a UART, or the next one due in from the infrared peer.
    for (const WinUart& u : soc.uarts) {
        const uint64_t at = u.nextEvent();
        if (at != UINT64_MAX) consider(at > elapsedNs ? at - elapsedNs : 0, 1000000000, nsRest);
    }
    return best;
}

void WindermereMachine::setStandby(bool sleeping) {
    if (standby == sleeping) return;
    standby = sleeping;
    if (sleeping && osarisCard) {
        osarisCard->standby();
        updateOsarisCardLines();
    }
    if (eiger && soc.buzzerChanged) soc.buzzerChanged();
}

void WindermereMachine::step(uint64_t clocks) {
    batchAdvanced = 0;
    const uint32_t ran = cpuCycleAnyKind(cpuCore, uint32_t(std::max<uint64_t>(clocks, 1)));
    const uint64_t total = ran ? ran : 1;
    settle(total - std::min(total, batchAdvanced));
    batchAdvanced = 0;
    if (undefinedPending && stopped.stop == WinStop::running) {
        stopped.stop = WinStop::undefined;
        stopped.pc = undefinedPc;
        stopped.value = undefinedInstr;
    }
    undefinedPending = false;
    if (sa11x0) {
        halt = cpuArm920Waiting(cpuCore);
        return;
    }
    if (soc.haltRequested) {
        soc.haltRequested = false;
        halt = true;
    }
    if (soc.standbyRequested) {
        soc.standbyRequested = false;
        if (!eiger || !eiger->pending()) setStandby(true);
    }
}

WinStop WindermereMachine::run(uint64_t clocks) {
    ++runSerial;
    if (stopped.stop == WinStop::budget) stopped.stop = WinStop::running;
    if (stopped.stop != WinStop::running) return stopped.stop;
    const uint64_t target = cycleCount + clocks;
    if (sa11x0) {
        strongArmOstMark = 0;
        updateLines();
    }
    while (stopped.stop == WinStop::running) {
        if (sa11x0) {
            const auto cause = sa11x0->takeReset();
            if (cause != Sa11x0::Reset::none) bootStrongArm(cause);
        }
        // Host work due: before the budget check, so work due at a slice end comes before the next slice. It
        // goes on in HALT and standby too; only an interrupt it raises ends them.
        if (elapsedNs >= hostNextNs && hostService) {
            hostNextNs = UINT64_MAX;
            hostService();
            if (sa11x0) updateLines();
            continue;
        }
        if (pcCardModem && !inStandby() && pcCardModem->nextEvent() <= elapsedNs) {
            pcCardModem->service(elapsedNs);
            if (thera) {
                updateSeries7CardPins();
                updateLines();
            } else {
                updateGeofoxCardLines();
            }
        }
        if (pcCardEthernet && !inStandby() && pcCardEthernet->nextEvent() <= elapsedNs) {
            pcCardEthernet->service(elapsedNs);
            updateSeries7CardPins();
            updateLines();
        }
        if (netPadGsm && !inStandby() && netPadGsm->nextEvent() <= elapsedNs) {
            // The UART stays asserted if a receive interrupt arrives during the FPGA acknowledge.
            if (netPadGsm->service(elapsedNs)) netPad->fpga.latchInternalCardIrq();
            updateNetPadIrq();
            updateLines();
        }
        if (waveLan && !inStandby() && waveLan->nextEvent() <= elapsedNs) {
            waveLan->service(elapsedNs);
            if (netPad) updateNetPadIrq();
            else updateSeries7CardPins();
            updateLines();
        }
        if (cycleCount >= target) {
            stopped.stop = WinStop::budget;
            break;
        }
        // In Eiger standby only the RTC runs. A match can wake the CPU if its interrupt is enabled.
        if (halt || inStandby()) {
            const bool awake = sa11x0 ? !sa11x0->sleeping() && sa11x0->idleWake() :
                               eiger && standby ? !powerIn.batteryLow && (soc.intc.status() & (1u << winIrq::rtcMatch)) :
                               eiger ? eiger->pending() : soc.intc.status() != 0;
            if (awake) {
                halt = false;
                if (sa11x0) cpuArm920EndWait(cpuCore);
                else setStandby(false);
                continue;
            }
            uint64_t skip = cyclesToEvent();
            if (skip == UINT64_MAX && !sa11x0) {
                stopped.stop = WinStop::idleNoWake;
                stopped.pc = pc();
                break;
            }
            skip = std::min(skip, target - cycleCount);
            idleCount += skip;
            advance(skip);
            continue;
        }
        const bool fast = fastOn && history.empty();
        const uint64_t window = !fast ? batch : sa11x0 && !cpuSa1100Late(cpuCore) ? 32 * batch : fastSpan;
        const uint64_t n = history.empty() ? std::min<uint64_t>({window, cyclesToEvent(), target - cycleCount}) : 1;
        if (fast && sa11x0) {
            if (cpuSa1100Late(cpuCore)) runStrongArmLate(n);
            else runStrongArmFast(n);
        } else if (fast && eiger) {
            uint32_t instructions = 0;
            const uint32_t clocks = cpuArm7100RunJit(cpuCore, uint32_t(n), &instructions);
            if (instructions) {
                jitRetiredCount += instructions;
                advance(clocks);
            } else {
                // Stay in the interpreter until MMIO, an event or the end of this window.
                step(n);
            }
        } else if (fast) {
            runFast(n);
        } else {
            const uint32_t stepPc = pc();
            if (!history.empty()) {
                history[historyNext] = stepPc;
                historyNext = (historyNext + 1) % history.size();
            }
            step(n);
            if (!history.empty() && stepHook) stepHook(stepPc);
        }
        if (strongArmOstRead) {
            strongArmOstRead = false;
            if (stopped.stop == WinStop::running && !halt) strongArmOstPass(target);
        }
        if (pollHit) {
            const unsigned loop = pollHit - 1;
            pollHit = 0;
            if (stopped.stop == WinStop::running && !halt && !standby) pollPass(loop, target);
        }
        if (copyHit) {
            copyHit = false;
            if (stopped.stop == WinStop::running && !halt && !standby) copyPass(target);
        }
    }
    if (strongArmAudioPush) strongArmSound.advanceTo(elapsedNs, strongArmAudioPush);
    return stopped.stop;
}

void WindermereMachine::runStrongArmFast(uint32_t clocks) {
    // CF PIO and its per-sector idle/clock switches run more cheaply in the interpreter while a read is active.
    if ((options.netBook && series7Cards[series7CompactFlash].reading()) || cycleCount < strongArmJitRetry) {
        step(clocks);
        return;
    }
    // Register-only blocks have one issue cycle and one uncached fetch per instruction.
    // Allow for half-clock issue and a full final block before the next event.
    const uint64_t reserve = uint64_t(cpuArm920JitMaxUnchecked(cpuCore)) * (2 + Sa1100WriteBuffer::firstWord);
    if (clocks <= reserve || !cpuArm920JitCanRun(cpuCore)) {
        step(clocks);
        return;
    }
    uint32_t instructions;
    int stop;
    const uint32_t ran = cpuArm920RunJit(cpuCore, uint32_t(clocks - reserve), &stop, 0, &instructions);
    if (instructions) {
        jitRetiredCount += instructions;
        advance(ran);
    } else {
        strongArmJitRetry = cycleCount + 4096;
        step(clocks);
    }
}

// Fast with late charges (cpuSa1100SetLate): translated blocks first, then the lean path, then the interpreter for
// an instruction both refuse, as runFast. Blocks and the lean path take issue clocks; the cache and write buffer
// charges come at the settle after each part, before the time goes on. Each part's budget is what's left of the
// span at the recent issue share, so its charges about fill the rest. The span ends after a register access, as
// it may have moved the next event or hit a poll.
void WindermereMachine::runStrongArmLate(uint64_t clocks) {
    const uint64_t end = cycleCount + clocks;
    // A run passes its budget by a block at most, at two issue clocks an instruction.
    const uint64_t slack = uint64_t(cpuArm920JitMaxUnchecked(cpuCore)) * 2;
    uint32_t leanCount = UINT32_MAX;
    mmioSeen = false;
    const auto broken = [&] { return mmioSeen || pollHit || copyHit || strongArmOstRead; };
    bool firstPart = true;
    lateShareSteady = false;
    for (;;) {
        // Parts with the charges owed, until the estimated clock is near the end or a clock switch waits for its
        // bus read or fill, which only the model sees.
        for (;;) {
            if (stopped.stop != WinStop::running || halt || cpuSa1100ClockSwitchWaiting(cpuCore)) break;
            uint64_t owedCharges = strongArmLateOwed();
            // Near the end the estimate is put right first, as the share can be far out (a cache clean loop).
            if (lateOwed && cycleCount + 2 * owedCharges + 4 * lateTail >= end) {
                strongArmLateSettle();
                owedCharges = 0;
            }
            if (cycleCount + owedCharges + lateTail >= end) break;
            if (options.netBook && series7Cards[series7CompactFlash].reading()) break;
            const uint64_t left = end - cycleCount - owedCharges - lateTail;
            // Half the estimate, each run a share sample, the first of a span short: a share far out (a cold
            // cache after idle) mustn't take a run past the end.
            const uint64_t budget = std::min<uint64_t>(std::max<uint64_t>((left * lateIssueShare) >> 17, 16),
                                                       firstPart ? lateFirstPart : cpuLateMaxBudget);
            firstPart = false;
            uint64_t issue = 0;
            bool settle = false;
            if (leanCount == UINT32_MAX && budget > 2 * slack && cpuArm920JitCanRun(cpuCore)) {
                int stop = arm920JitExit;
                uint32_t instructions = 0;
                issue = cpuArm920RunJit(cpuCore, uint32_t(budget - slack), &stop, 0, &instructions);
                jitRetiredCount += instructions;
                if (!instructions || (stop != arm920JitBudget && stop != arm920JitHalt))
                    leanCount = stop == arm920JitExit ? 0 : stop == arm920JitCold || instructions < 4 ? 512 : 1;
                else
                    settle = true;
            } else if (leanCount) {
                uint32_t blNext = ~0u, leanClocks = 0;
                uint64_t bus = 0;
                const uint32_t count = leanCount == UINT32_MAX ? UINT32_MAX / 2 : leanCount;
                const uint32_t ran = cpuArm920RunLeanFor(cpuCore, uint32_t(budget), count, &blNext, &bus, &leanClocks);
                leanRetiredCount += ran;
                issue = leanClocks;
                leanCount = ran && ran == count ? UINT32_MAX : 0;
                if (ran && leanClocks >= budget) {
                    leanCount = UINT32_MAX;
                    settle = true;
                }
            } else {
                leanCount = UINT32_MAX;
                const uint64_t before = cycleCount, settles = lateSettles;
                step(1);
                if (settles == lateSettles) lateOwed += cycleCount - before;  // else settled at the access
                ++stepRetiredCount;
            }
            if (issue) {
                lateOwed += issue;
                advance(issue);
            }
            if (broken()) break;
            // A run that used its budget settles, so the next budget starts from the real clock; short parts (exits,
            // steps) leave their charges owed, as nothing reads the clock until a register access or the tail.
            if (settle && (!lateShareSteady || lateOwed >= lateSettleIssue)) strongArmLateSettle();
        }
        if (broken()) {
            strongArmLateSettle();
            return;
        }
        // Local: the guest thread works out each charge as it comes (cpuSa1100LateLocal), so the span ends at the
        // first instruction whose clock with its charges reaches the end, as Exact's batch does, and a waiting clock
        // switch is taken at its read or fill. A lean run to the clocks left, its charges taken off its budget,
        // then the instruction that reaches the end; while a switch waits, short runs.
        {
            const uint64_t charges = cpuSa1100LateLocal(cpuCore, true);
            advance(charges);
            lateIssueShareSample(lateOwed, charges);
            lateOwed = 0;
        }
        bool one = false;
        while (cycleCount < end && stopped.stop == WinStop::running && !halt) {
            const bool waiting = cpuSa1100ClockSwitchWaiting(cpuCore);
            if (!waiting && !one && end - cycleCount > 2 * lateTail &&
                !(options.netBook && series7Cards[series7CompactFlash].reading()))
                break;
            const uint64_t left = end - cycleCount;
            uint64_t issue = 0;
            if (options.netBook && series7Cards[series7CompactFlash].reading()) {
                // CF PIO and its per-sector idle and clock switches: the interpreter, as runStrongArmFast, in short
                // steps that end once issue and charges reach the cap, so the clock jumps no further past end than
                // one instruction's charges, as Exact's. A longer jump would take the card's and the Thera's
                // interrupts together (one GPIO 10 edge, which the netBook loader loses).
                const uint32_t cap = uint32_t(std::min<uint64_t>(left, 32));
                cpuSa1100LateStepCap(cpuCore, cap);
                step(cap);
                cpuSa1100LateStepCap(cpuCore, 0);
            } else {
                uint32_t blNext = ~0u, leanClocks = 0;
                uint64_t bus = 0;
                const uint32_t budget = one ? UINT32_MAX / 2 : uint32_t(std::min<uint64_t>(left, waiting ? 64 : lateTailStep));
                const uint32_t ran = cpuArm920RunLeanFor(cpuCore, budget, one ? 1 : UINT32_MAX / 2, &blNext, &bus, &leanClocks);
                if (ran) {
                    leanRetiredCount += ran;
                    issue = leanClocks;
                    one = !one;
                } else {
                    step(1);
                    ++stepRetiredCount;
                    one = false;
                }
            }
            if (issue) advance(issue);
            advance(cpuSa1100LateLocal(cpuCore, true));
            if (broken()) break;
        }
        advance(cpuSa1100LateLocal(cpuCore, false));
        if (cycleCount >= end || broken() || stopped.stop != WinStop::running || halt) break;
    }
}

// Hands the late charges owed so far to the clock, and takes the recent issue share from them.
void WindermereMachine::strongArmLateSettle() {
    ++lateSettles;
    const uint64_t charges = cpuSa1100LateSettle(cpuCore);
    advance(charges);
    lateIssueShareSample(lateOwed, charges);
    lateOwed = 0;
}

void WindermereMachine::lateIssueShareSample(uint64_t issue, uint64_t charges) {
    if (issue + charges < 64) return;
    const uint32_t share = uint32_t((issue << 16) / (issue + charges));
    lateShareSteady = (share > lateIssueShare ? share - lateIssueShare : lateIssueShare - share) < lateShareSteadyBy;
    lateIssueShare = (3 * lateIssueShare + share) / 4;
}

// The charges owed for the issue clocks since the last settle, at the recent share.
uint64_t WindermereMachine::strongArmLateOwed() const {
    return lateIssueShare ? (lateOwed * ((1u << 16) - lateIssueShare)) / lateIssueShare : 0;
}

// The stock waits return here after reading OSCR, just before MOV PC,LR.
void WindermereMachine::strongArmOstPass(uint64_t target) {
    uint32_t* regs = cpuGetRegisters(cpuCore);
    const uint32_t link = regs[14], limit = regs[4], counter = regs[0];
    const bool same = strongArmOstMark && strongArmOstLink == link && strongArmOstLimit == limit;
    const uint64_t pass = cycleCount - strongArmOstMark;
    const bool stable = same && pass && pass == strongArmOstClocks;
    strongArmOstMark = cycleCount;
    strongArmOstLink = link;
    strongArmOstLimit = limit;
    strongArmOstClocks = same && pass <= 128 ? uint32_t(pass) : 0;
    // Keep the same CMP flags throughout. Leave wraparound and the last read to the interpreter.
    const uint32_t cpsr = cpuGetRegExternal(cpuCore, ARM_REG_NUM_CPSR);
    const auto& wait = strongArmOstWait(options, regs[15] - 4);
    if (!stable || regs[15] != wait.read + 4 || (link != wait.return1 && link != wait.return2) ||
        counter >= limit || ((counter ^ limit) >> 31) ||
        (cpsr >> 28) != 8 || cycleCount >= target || !cpuSa1100ChargeReadOnlyPoll(cpuCore, 0))
        return;
    const uint64_t event = cyclesToEvent();
    if (!event) return;
    const uint64_t room = std::min(event - 1, target - cycleCount);
    uint64_t best = room / pass;
    if (best < 16) return;

    const std::array<uint32_t, 7> addresses = {
        wait.read + 4, link, link + 4, link - 4, wait.stub, wait.stub + 4, wait.read,
    };
    // BL is at LR - 4, with its displacement relative to PC + 8.
    const uint32_t call = 0xeb000000u | (((wait.stub - (link + 4)) >> 2) & 0x00ffffffu);
    const std::array<uint32_t, 7> words = {
        0xe1a0f00e, 0xe1500004, 0x3afffffc, call, 0xe59f0000, wait.stubBranch, 0xe5900000,
    };
    const auto physical = [&](uint32_t va) { return wait.physicalBase + (va - epocRomVa); };
    for (unsigned i = 0; i < words.size(); ++i) {
        uint32_t word, pa;
        if (!cpuArm920ExactPeekFetch(cpuCore, addresses[i], &word, &pa) ||
            pa != physical(addresses[i]) || word != words[i]) return;
    }
    uint32_t pa, word;
    bool cached;
    const uint32_t literal = wait.stub + 8;
    if (!cpuArm920ExactPeekRead(cpuCore, literal, &pa, &word, &cached) || !cached || pa != physical(literal) ||
        word != 0x58008010 || !cpuSa1100PeekUncachedWord(cpuCore, word, 0x90000010))
        return;
    uint32_t issueClocks = 0;
    for (uint32_t instruction : words) issueClocks += cost::armCost(instruction, cost::Core::sa1100);
    // The pass's uncached read: Exact's bus charge, or the late model's for the same drained write buffer.
    if (pass != issueClocks * cpuSa1100JitIssueScale(cpuCore) +
                    (cpuSa1100Late(cpuCore) ? cpuSa1100LateReadClocks() : cpuSa1100FetchClocks(cpuCore)) ||
        sa11x0->osCounterAfter(0) != counter)
        return;

    const uint64_t hz = runHz();
    const auto readAfter = [&](uint64_t passes) {
        const uint64_t ns = uint64_t((__uint128_t(passes * pass) * 1000000000 + nsRest) / hz);
        return sa11x0->osCounterAfter(ns);
    };
    if (readAfter(best) >= limit) {
        uint64_t first = 0;
        while (first + 1 < best) {
            const uint64_t middle = (first + best) / 2;
            if (readAfter(middle) < limit) first = middle;
            else best = middle;
        }
        best = first;
    }
    if (best < 16 || !cpuSa1100ChargeReadOnlyPoll(cpuCore, best * pass)) return;
    regs[0] = uint32_t(readAfter(best));
    advance(best * pass);
    strongArmOstMark = cycleCount;
    ++pollSkipCount;
    pollSkipClockCount += best * pass;
}

// Fast: about clocks clocks with no event due. Translated blocks run first, then the lean path, then the
// interpreter for one instruction where both refuse (register accesses, CP15 writes, aborts, interrupts, code
// not compiled yet). Neither touches the registers and no event falls inside the span, so their time is owed
// and applied in one go before an interpreter step and at the span's end (chargeFast). The span ends after a
// register access (it may have moved the next event or hit a poll loop), HALT or standby.
void WindermereMachine::runFast(uint64_t clocks) {
    const uint64_t end = cycleCount + clocks;
    const uint32_t slack = cpuArm920JitMaxUnchecked(cpuCore);
    uint32_t leanCount = UINT32_MAX;
    bool blPending = false;
    mmioSeen = false;
    // Instructions until the span's end, with nothing owed: the fewest whose charge reaches it.
    auto instructionsLeft = [&]() -> uint64_t {
        if (cycleCount >= end) return 0;
        const __uint128_t need = __uint128_t(end - cycleCount) * fastClocksDen;
        return need <= fastRest ? 1 : uint64_t(div128(need - fastRest + fastClocksNum - 1, fastClocksNum));
    };
    uint64_t left = instructionsLeft(), owed = 0;
    while (left && stopped.stop == WinStop::running && !halt && !standby) {
        // A translated run passes its budget by a block at most (slack instructions) and charges each instruction
        // at least one, so with two blocks less it ends before the span does; the lean path runs the rest exactly.
        if (leanCount == UINT32_MAX && !blPending && left > 2 * uint64_t(slack) && cpuArm920JitCanRun(cpuCore)) {
            int stop = arm920JitExit;
            uint32_t instructions = 0;
            const uint32_t budget = uint32_t(std::min<uint64_t>(left - 2 * uint64_t(slack), UINT32_MAX / 2));
            cpuArm920RunJit(cpuCore, budget, &stop, budget, &instructions);
            if (instructions) {
                jitRetiredCount += instructions;
                owed += instructions;
                left -= std::min<uint64_t>(left, instructions);
                if (stop == arm920JitBudget || stop == arm920JitHalt) continue;
            }
            // An exit is at an instruction the lean path can't run either (a register access, a fault, a CP15
            // write), so it goes straight to the step. Code not compiled yet or a run that keeps stopping straight
            // away goes to the lean path a while.
            leanCount = stop == arm920JitExit ? 0 : stop == arm920JitCold || instructions < 4 ? 512 : 1;
            continue;
        }
        if (!blPending && leanCount) {
            uint32_t blNext = ~0u, leanClocks = 0;
            uint64_t bus = 0;
            const uint32_t count = uint32_t(std::min<uint64_t>(left, leanCount));
            leanCount = UINT32_MAX;
            const uint32_t ran = cpuArm920RunLeanFor(cpuCore, UINT32_MAX / 2, count, &blNext, &bus, &leanClocks);
            if (ran) {
                leanRetiredCount += ran;
                owed += ran;
                left -= std::min<uint64_t>(left, ran);
                blPending = blNext != ~0u;
                if (ran == count) continue;
            }
            if (!left || blPending) continue;
        }
        // A BL suffix after a lean prefix, or an instruction neither the JIT nor the lean path runs: the
        // interpreter, with the same charge, at the time it runs at.
        blPending = false;
        leanCount = UINT32_MAX;
        if (owed) chargeFast(std::exchange(owed, 0));
        step(1);
        ++stepRetiredCount;
        if (mmioSeen || pollHit || copyHit) break;
        left = instructionsLeft();
    }
    if (owed) chargeFast(owed);
}

void WindermereMachine::chargeFast(uint64_t instructions) {
    uint64_t rest = fastRest;
    const uint64_t clocks = mulDiv(instructions, fastClocksNum, fastClocksDen, rest);
    fastRest = rest;
    advance(clocks);
}

bool WindermereMachine::setFastEngine(bool fast) {
    if (fast == fastOn) return true;
    if (eiger && options.cpuModel != ArmCpuModel::arm7100) return false;
    // The netBook and netPad's Fast translates data accesses with late charges, the Series 7's runs register-only
    // blocks, which are faster there.
    const bool saLate = !thera || options.netBook;
    if (sa11x0 && fast && saLate) {
        cpuSa1100SetLate(cpuCore, true);
        cpuSa1100SetArrayPage(cpuCore, arrayPage);
    }
    cpuArm920SetLean(cpuCore, fast ? leanPage : nullptr, fast ? leanGuard : nullptr, this);
    if (fast && !cpuArm920SetJit(cpuCore, true)) {
        cpuArm920SetLean(cpuCore, nullptr, nullptr, this);
        if (sa11x0) cpuSa1100SetLate(cpuCore, false);
        return false;
    }
    if (!fast) cpuArm920SetJit(cpuCore, false);
    if (!eiger && !sa11x0) {
        cpuArm920LeanReset(cpuCore);
        cpuSetCostModel(cpuCore, !fast, uint8_t(cost::Core::arm710t), !fast);
    }
    if (sa11x0 && fast && cpuSa1100Late(cpuCore)) cpuArm920LeanReset(cpuCore);
    if (sa11x0 && !fast) cpuSa1100SetLate(cpuCore, false);
    fastOn = fast;
    strongArmJitRetry = strongArmOstMark = 0;
    strongArmOstRead = false;
    return true;
}

// DRAM (repeating through its bank) and both ROM chip selects (each repeating its chip, read only): plain
// memory with no time and no side effect, which Fast reads and writes from host memory. counted marks DRAM,
// whose pages can hold code that stores drop.
uint8_t* WindermereMachine::leanPage(void* context, uint32_t pa, bool write, bool* counted) {
    return static_cast<WindermereMachine*>(context)->plainPage(pa, write, counted, false);
}

// StrongARM late charges: the flash's array whatever mode it's in (cpuSa1100SetArrayPage).
const uint8_t* WindermereMachine::arrayPage(void* context, uint32_t pa) {
    bool counted;
    return static_cast<WindermereMachine*>(context)->plainPage(pa, false, &counted, true);
}

uint8_t* WindermereMachine::plainPage(uint32_t pa, bool write, bool* counted, bool array) {
    auto& m = *this;
    *counted = false;
    const int bank = m.dramBank(pa);
    if (bank >= 0) {
        *counted = true;
        const uint32_t bytes = m.ramBankBytes();
        return m.ramBuffer + bank * bytes + (pa & (bytes - 1) & ~0xfffu);
    }
    // The StrongARM's zero bank (cache cleaning reads it): a page of zeros, so translated loads run there.
    if (m.sa11x0 && !write && pa >= 0xe0000000 && pa < 0xe8000000) {
        alignas(4096) static uint8_t zeros[4096];
        return zeros;
    }
    if (write || pa >= 2 * csSize) return nullptr;
    if (m.options.bootFlash) return pa < m.options.romChipBytes ? m.romImage.data() + (pa & ~0xfffu) : nullptr;
    const bool second = pa >= cs1Base;
    const uint32_t chip = second ? m.options.cs1Bytes() : m.options.romChipBytes;
    if (!chip) return nullptr;
    const uint32_t offset = pa & (chip - 1) & ~0xfffu;
    if (m.options.netBook && !m.netBookFlash.arrayMode() && !array) return nullptr;
    if (m.netPadFlashIdentifier && !second && offset == 0 && !array) return nullptr;
    if (m.thera && !second && Psion7Flash::contains(offset)) {
        auto& flash = m.series7Flash;
        if (!flash.arrayMode() && !array) return nullptr;
        return flash.data(m.romImage.data() + Psion7Flash::base) + (offset - Psion7Flash::base);
    }
    return m.romImage.data() + (second ? m.options.romChipBytes : 0) + offset;
}

// Every instruction class the lean path asks about runs there as in the interpreter.
bool WindermereMachine::leanGuard(uint32_t, const uint32_t*, uint32_t, uint32_t) { return true; }

// A poll loop's read has just run (the batch ended after it). The first time, the registers, CPSR, cost model
// and time are kept; at the next read of the same loop in the same run call, with no event between, a pass
// that took only busy clocks and left all of it as it was (the counter one on) repeats exactly up to the next
// event: those passes go at once, as their clocks, with the counter where they would leave it. The passes
// before the next event, the run's end or the counter's last two are left to the interpreter. After a skip,
// or pollRetries passes that didn't repeat, the loop runs as it is until the next event. No mark is kept or
// compared while an unmasked interrupt is due.
void WindermereMachine::pollPass(unsigned loop, uint64_t target) {
    const PollLoop& l = pollTable(options.asic).loops[loop];
    uint32_t* r = cpuGetRegisters(cpuCore);
    if (cycleCount < pollQuietUntil || r[15] != l.readPc + 4 || !pollCodeHere(loop)) return;
    const uint32_t cpsr = cpuGetRegExternal(cpuCore, ARM_REG_NUM_CPSR);
    // An interrupt the CPU will take next, as in copyPass: a cached handler that leaves the loop's registers
    // as they were (one that masks its source leaves INTSR's raw bits as they were too) would run inside the
    // next pass and make it look like a long pass that repeats. No mark until it has been taken.
    if ((irqLine && !(cpsr & ARM_SR_I)) || (fiqLine && !(cpsr & ARM_SR_F))) {
        if (pollMark) pollMark->serial = 0;
        return;
    }
    const uint64_t toEvent = cyclesToEvent();
    const uint64_t eventAt = toEvent == UINT64_MAX ? UINT64_MAX : cycleCount + toEvent;
    const uint64_t quietUntil = eiger ? std::min(eventAt, target) : eventAt;
    PollMark* mark = pollMark.get();
    auto keep = [&] {
        if (!pollMark) pollMark = std::make_unique<PollMark>();
        mark = pollMark.get();
        if (!cpuArm710CostCapture(cpuCore, mark->cost)) return;
        mark->loop = loop;
        mark->serial = runSerial;
        mark->cycles = cycleCount;
        mark->retired = jitRetiredCount + leanRetiredCount + stepRetiredCount;
        mark->idle = idleCount;
        mark->eventAt = eventAt;
        mark->misses = 0;
        std::memcpy(mark->regs, r, sizeof mark->regs);
        mark->cpsr = cpsr;
    };
    if (!mark || mark->loop != loop || mark->serial != runSerial || mark->cycles >= cycleCount) {
        keep();
        return;
    }
    // A pass that didn't repeat (the first pass often fills cache lines) is tried again from here, a few
    // times before the loop is left to run as it is until the next event.
    auto retry = [&] {
        if (++mark->misses >= pollRetries) pollQuietUntil = quietUntil;
        const unsigned misses = mark->misses;
        keep();
        mark->misses = misses;
    };
    const uint64_t pass = cycleCount - mark->cycles;
    if (cycleCount >= mark->eventAt || idleCount != mark->idle || cpsr != mark->cpsr || pass > 4096) return retry();
    for (unsigned i = 0; i < 15; ++i) {
        const uint32_t want = mark->regs[i] + (int(i) == l.counter ? 1u : 0u);
        if (r[i] != want) return retry();
    }
    Arm710CostState cost;
    if (!cpuArm710CostCapture(cpuCore, cost)) return retry();
    const bool flat = flatFastTiming();
    const uint64_t passInstructions = jitRetiredCount + leanRetiredCount + stepRetiredCount - mark->retired;
    if (flat && (!passInstructions || passInstructions > 4096)) return retry();
    const cost::Arm710Cache &a = mark->cost.cache, &b = cost.cache;
    bool drained = true;
    for (uint64_t d : a.drain) drained &= d <= mark->cost.clock;
    if (!flat && (!drained || a.random != b.random || std::memcmp(a.tag, b.tag, sizeof a.tag))) return retry();
    if (!flat && a.next != b.next) {
        // Two buffered stack stores can rotate through the four slots. Compare two passes in that case.
        if (eiger && b.next == (a.next + 2) % cost::Arm710Cache::kBuffer && !b.emptyWait(cost.clock)) return;
        return retry();
    }
    if (eiger && b.emptyWait(cost.clock)) return retry();
    pollQuietUntil = quietUntil;
    mark->serial = 0;
    // Passes that end before the next event and the run's end, including rounded flat charges.
    auto fit = [&](uint64_t clocks) -> uint64_t {
        if (!flat) return clocks / pass;
        const __uint128_t room = __uint128_t(clocks) * fastClocksDen;
        return room < fastClocksDen ? 0 : uint64_t((room - fastClocksDen) / (__uint128_t(passInstructions) * fastClocksNum));
    };
    uint64_t passes = std::min(toEvent == UINT64_MAX ? UINT64_MAX : fit(toEvent - 1),
                               fit(target - std::min(target, cycleCount)));
    if (l.counter >= 0) {
        const uint32_t n = r[l.counter];
        if (n + 2 > l.limit) return;
        passes = std::min<uint64_t>(passes, l.limit - n - 2);
    }
    if (passes < pollMinPasses) return;
    const uint64_t before = cycleCount;
    if (flat) {
        chargeFast(passes * passInstructions);
    } else {
        advance(passes * pass);
        cost.clock += passes * pass;
        cpuArm710CostApply(cpuCore, cost);
    }
    const uint64_t clocks = cycleCount - before;
    if (l.counter >= 0) r[l.counter] += uint32_t(passes);
    ++pollSkipCount;
    pollSkipClockCount += clocks;
}

// A loop whose code is in DRAM (the Pro's OS) is taken only while its code is there at the virtual addresses
// it runs from; the rest were checked in the ROM at start.
bool WindermereMachine::pollCodeHere(unsigned loop) const {
    const PollLoop& entry = pollTable(options.asic).loops[loop];
    if (eiger) {
        const uint32_t* regs = cpuGetRegisters(cpuCore);
        const uint32_t sp = regs[13];
        if (regs[4] != eigerTc2Mask || (sp & 7)) return false;
        // The stock stack is in the second DRAM bank. Eight-byte alignment keeps both words in one MMU subpage.
        const uint32_t cpsr = cpuGetRegExternal(cpuCore, ARM_REG_NUM_CPSR);
        const bool privileged = (cpsr & ARM_SR_M) != ARM_SR_MODE_USR;
        const auto stack = mmuTranslateInspectAccess(cpuGetMMU(cpuCore), sp, privileged, true);
        uint32_t caller;
        if (!MMU_TRANSLATE_RESULT_OK(stack) ||
            !readDram(MMU_TRANSLATE_RESULT_PA(stack) + 4, &caller, sizeof caller) || caller != entry.stackCaller)
            return false;
        for (const CodeRange& r : entry.code) {
            if (!r.to) continue;
            uint32_t pa;
            if (!cpuInspectMapping(cpuCore, r.from, r.to - r.from, pa) || pa != r.from - epocRomVa)
                return false;
        }
        return true;
    }
    if (!entry.dram) return true;
    for (const CodeRange& r : entry.code) {
        if (!r.to) continue;
        uint8_t code[64];
        if (r.to - r.from > sizeof code || !cpuInspectRead(cpuCore, r.from, code, r.to - r.from) ||
            crc::CRC32(code, r.to - r.from) != r.crc)
            return false;
    }
    return true;
}

// The Pro bootloader's sector copy (copyReadPc): its read at 0x8280 has just run. As in pollPass, the first time the
// registers, CPSR, cost model and time are kept, and at the next read in the same run call, with no event between, a
// pass that took only busy clocks, moved r2 on 4 and r3 back 1, left the other registers (bar r0, the data) and CPSR
// as they were and the cost model's tags, random state and drained write buffer as they were repeats exactly, data
// apart. The passes up to the next event, the run's end, the loop's last two passes or the
// sector's last read then go at once: the reads take their bytes from the sector buffer as the data port gives them,
// the stores put them in DRAM, and the time is the passes' clocks. The loop's code is checked where it runs, as the MMU
// sees it.
void WindermereMachine::copyPass(uint64_t target) {
    uint32_t* r = cpuGetRegisters(cpuCore);
    if (cycleCount < copyQuietUntil || r[15] != copyReadPc + 4) return;
    const uint32_t cpsr = cpuGetRegExternal(cpuCore, ARM_REG_NUM_CPSR);
    // An interrupt the CPU will take next: its handler would run inside the next pass and, being cached and
    // leaving the registers as they were, make it look like a long pass that repeats. The event that raised it
    // can end just as the read does, so eventAt doesn't see it. No mark until it has been taken.
    if ((soc.intc.irq() && !(cpsr & ARM_SR_I)) || (soc.intc.fiq() && !(cpsr & ARM_SR_F))) {
        if (copyMark) copyMark->serial = 0;
        return;
    }
    const uint64_t toEvent = cyclesToEvent();
    PollMark* mark = copyMark.get();
    auto keep = [&] {
        if (!copyMark) copyMark = std::make_unique<PollMark>();
        mark = copyMark.get();
        if (!cpuArm710CostCapture(cpuCore, mark->cost)) return;
        mark->serial = runSerial;
        mark->cycles = cycleCount;
        mark->retired = jitRetiredCount + leanRetiredCount + stepRetiredCount;
        mark->idle = idleCount;
        mark->eventAt = toEvent == UINT64_MAX ? UINT64_MAX : cycleCount + toEvent;
        mark->misses = 0;
        std::memcpy(mark->regs, r, sizeof mark->regs);
        mark->cpsr = cpsr;
    };
    if (!mark || mark->serial != runSerial || mark->cycles >= cycleCount) {
        keep();
        return;
    }
    auto retry = [&] {
        if (++mark->misses >= pollRetries) copyQuietUntil = toEvent == UINT64_MAX ? UINT64_MAX : cycleCount + toEvent;
        const unsigned misses = mark->misses;
        keep();
        mark->misses = misses;
    };
    const uint64_t pass = cycleCount - mark->cycles;
    if (cycleCount >= mark->eventAt || idleCount != mark->idle || cpsr != mark->cpsr || pass > 4096) return retry();
    for (unsigned i = 1; i < 15; ++i) {
        const uint32_t want = mark->regs[i] + (i == 2 ? 4u : i == 3 ? ~0u : 0u);
        if (r[i] != want) return retry();
    }
    Arm710CostState cost;
    if (!cpuArm710CostCapture(cpuCore, cost)) return retry();
    const uint64_t passInstructions = jitRetiredCount + leanRetiredCount + stepRetiredCount - mark->retired;
    if (fastOn && passInstructions != copyPassInstructions) return retry();
    const cost::Arm710Cache &a = mark->cost.cache, &b = cost.cache;
    bool drained = true;
    for (uint64_t d : a.drain) drained &= d <= mark->cost.clock;
    for (uint64_t d : b.drain) drained &= d <= cost.clock;
    if (!fastOn &&
        (!drained || a.random != b.random || a.next != b.next || std::memcmp(a.tag, b.tag, sizeof a.tag)))
        return retry();
    uint8_t code[copyCode.to - copyCode.from];
    if (!cpuInspectRead(cpuCore, copyCode.from, code, sizeof code) || crc::CRC32(code, sizeof code) != copyCode.crc)
        return retry();
    mark->serial = 0;
    // Passes that end before the next event and the run's end, as in pollPass.
    auto fit = [&](uint64_t clocks) -> uint64_t {
        if (!fastOn) return clocks / pass;
        const __uint128_t room = __uint128_t(clocks) * fastClocksDen;
        return room < fastClocksDen ? 0 : uint64_t((room - fastClocksDen) / (__uint128_t(copyPassInstructions) * fastClocksNum));
    };
    uint64_t passes = std::min(toEvent == UINT64_MAX ? UINT64_MAX : fit(toEvent - 1),
                               fit(target - std::min(target, cycleCount)));
    // r3 counts the passes left with this one; the last two stay with the interpreter (BHI falls through).
    passes = std::min<uint64_t>(passes, r[3] < 2 ? 0 : r[3] - 2);
    // Each pass reads 4 bytes; the read that ends the sector (the next sector, the interrupt) stays too.
    // lr is a virtual address (the bootloader runs with the MMU on, mapped flat); the data port is where it maps.
    const MMUTranslateResult lr = mmuTranslateInspect(cpuGetMMU(cpuCore), r[14], false);
    const uint32_t port = MMU_TRANSLATE_RESULT_PA(lr) - PsionEtna::cardBase;
    const unsigned readable =
        MMU_TRANSLATE_RESULT_OK(lr) && port < 4 * PsionEtna::windowSize ? etna.cardDataReadable(port) : 0;
    passes = std::min<uint64_t>(passes, readable < 2 ? 0 : (readable - 2) / 4);
    uint32_t pa = 0;
    if (passes < pollMinPasses || !cpuInspectMapping(cpuCore, r[2], uint32_t(4 * passes), pa) || pa < dramBase ||
        pa - dramBase >= options.ramBytes || options.ramBytes - (pa - dramBase) < 4 * passes)
        return;
    // DRAM gets r0's halfword, then each byte read but the last read's, which is left in r0.
    uint8_t bytes[CfAta::sectorBytes];
    const unsigned n = unsigned(4 * passes);
    bytes[0] = uint8_t(r[0]);
    bytes[1] = uint8_t(r[0] >> 8);
    etna.accessCard(port, n, false, bytes + 2);
    updateEtnaLines();
    writeDram(pa, bytes, n);
    r[0] = uint32_t(bytes[n]) | uint32_t(bytes[n + 1]) << 8;
    r[2] += n;
    r[3] -= uint32_t(passes);
    const uint64_t before = cycleCount;
    if (fastOn) {
        chargeFast(passes * copyPassInstructions);
    } else {
        advance(passes * pass);
        cost.clock += passes * pass;
        cpuArm710CostApply(cpuCore, cost);
    }
    ++copySkipCount;
    copySkipClockCount += cycleCount - before;
}

// Machine state in machine_state_archive.h's container. Sections: identity, the CPU as cpuArm920CaptureState
// keeps it (registers, CP15 and TLB, the instruction continuation after an MMU switch), the ARM710T cost
// model, DRAM, the Windermere blocks, the EEPROM, the gauge, the machine's own inputs, counts and clock
// remainders, and the codec's FIFO. A version 7 state (before the codec section) loads with the FIFO empty.
namespace {
    constexpr uint32_t winStateRevision = 1;
    constexpr uint32_t secIdentity = stateFourcc("WINI"), secCpu = stateFourcc("CPU "), secIcache = stateFourcc("ICAC"),
                       secTlb = stateFourcc("TLB "), secCost = stateFourcc("C710"), secDram = stateFourcc("DRAM"),
                       secBlocks = stateFourcc("BLKS"), secEeprom = stateFourcc("EEPR"), secMachine = stateFourcc("MACH"),
                       secGauge = stateFourcc("BQ18"), secCodec = stateFourcc("CODC"), secEtna = stateFourcc("ETNA"),
                       secPsion5mx = stateFourcc("5MXP"), secRevoBoard = stateFourcc("REVB"), secEiger = stateFourcc("EIGR"),
                       secOsaris = stateFourcc("OSAR"), secGeofox = stateFourcc("GFOX");
    constexpr uint32_t eigerCodecVersion = 9;
    constexpr uint64_t layoutFor(uint32_t version) {
        return stateLayoutMix(stateLayoutMix(0xcbf29ce484222325ull, 0x57494e44), version);
    }
    constexpr uint32_t oldestVersion = 7;
    constexpr uint64_t asicLayout(uint32_t version, WindermereOptions::Asic asic) {
        return asic == WindermereOptions::Asic::windermere ? layoutFor(version) :
               stateLayoutMix(layoutFor(version), stateFourcc("EIGR") + uint32_t(asic));
    }
    // The CPU, fetch continuation and TLB sections' version, pinned for the Revo's saved sessions. When the
    // ARM920T state changes for another machine, add a reader here for the Revo's old sections first.
    constexpr uint32_t winCpuVersion = 1;
    static_assert(Arm920SavedState::stateVersion == winCpuVersion,
                  "the ARM920T saved state changed: decide how Windermere states made with version 1 still load");

    struct MachineFields {
        uint64_t counts[10]{};
        bool flags[6]{};
        uint8_t matrix[8]{};
        uint16_t touch[2]{};
        uint32_t contrast = 0;
        template <class A> void state(A& a) {
            for (auto& c : counts) a.Do64(c);
            for (auto& f : flags) a.DoBool(f);
            a.DoBuffer(matrix, sizeof matrix).DoBuffer16(touch, 2).Do32(contrast);
            bool rows = true;
            for (uint8_t m : matrix) rows &= m < 0x80;
            a.Require(rows && touch[0] < 4096 && touch[1] < 4096, "inputs");
        }
    };
}

namespace {
constexpr uint32_t series7Version = 2;
constexpr uint32_t secStrongArm = stateFourcc("SA11"), secStrongArmDcache = stateFourcc("DCAC"),
                   secStrongArmCpu = stateFourcc("SCPU"), secThera = stateFourcc("THRA"),
                   secStrongArmCard = stateFourcc("PCMC"), secSeries7Flash = stateFourcc("FLSH"),
                   secPcCardModem = stateFourcc("PCCM"), secNetBookFlash = stateFourcc("NBFL");
constexpr uint64_t series7LegacyLayout = stateLayoutMix(layoutFor(series7Version), secStrongArm);
constexpr uint64_t series7Layout = stateLayoutMix(series7LegacyLayout, secStrongArmCard);
constexpr uint64_t series7ModemLayout = stateLayoutMix(series7Layout, secPcCardModem);
constexpr uint64_t netBookLayout = stateLayoutMix(series7Layout, secNetBookFlash);
constexpr uint64_t netBookModemLayout = stateLayoutMix(netBookLayout, secPcCardModem);
constexpr uint32_t secPcCardEthernet = stateFourcc("PCEN");
constexpr uint64_t netBookEthernetLayout = stateLayoutMix(netBookLayout, secPcCardEthernet);
constexpr uint32_t secWaveLan = stateFourcc("WLAN");
constexpr uint64_t netBookWaveLanLayout = stateLayoutMix(netBookLayout, secWaveLan);
constexpr uint32_t secNetPad = stateFourcc("NPAD");
constexpr uint64_t netPadLayout = stateLayoutMix(series7LegacyLayout, secNetPad);
constexpr uint64_t netPadWaveLanLayout = stateLayoutMix(netPadLayout, secWaveLan);
constexpr uint32_t secNetPadGsm = stateFourcc("NPGS");
constexpr uint64_t netPadGsmLayout = stateLayoutMix(netPadLayout, secNetPadGsm);

struct StrongArmFields {
    uint64_t clocks = 0, idle = 0, ns = 0, remainder = 0, hz = 0, emptyBank = 0;
    bool halt = false, pen = false, lidOpen = false;
    uint16_t touch[2]{};
    revoPower::Inputs power;

    template <class A> void state(A& a) {
        a.Do64(clocks).Do64(idle).Do64(ns).Do64(remainder).Do64(hz).Do64(emptyBank);
        a.DoBool(halt).DoBool(pen).DoBool(lidOpen).DoBuffer16(touch, 2);
        a.Do16(power.battery).Do16(power.reference).DoBool(power.mains).DoBool(power.charger)
            .DoBool(power.batteryLow).DoBool(power.chargeLight);
        a.Require(idle <= clocks && remainder < hz, "StrongARM clock phase");
        a.Require(touch[0] < 4096 && touch[1] < 4096 && power.battery < 4096 && power.reference < 4096,
                  "StrongARM external input");
    }
};
}

std::optional<WindermereMachine::NetPadDisplay> WindermereMachine::savedNetPadDisplay(const uint8_t* data, size_t size) {
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok || file.coreRevision != winStateRevision ||
        (file.layoutFingerprint != netPadLayout && file.layoutFingerprint != netPadWaveLanLayout &&
         file.layoutFingerprint != netPadGsmLayout)) return std::nullopt;
    const auto* identity = file.find(secIdentity);
    if (!identity || identity->version != series7Version) return std::nullopt;
    auto state = file.reader(*identity);
    uint32_t ram, flash, romCrc;
    NetPadDisplay display;
    state.Do32(ram).Do32(flash).Do32(romCrc).DoBool(display.transflective).DoBool(display.portrait);
    if (!state.complete()) return std::nullopt;
    return display;
}

bool WindermereMachine::saveStrongArmState(std::vector<uint8_t>& out, std::string& why) {
    auto cpu = std::make_unique<Sa1100SavedState>();
    cpuSa1100LateSync(cpuCore);
    if ((!thera && !netPad) || (stopped.stop != WinStop::running && stopped.stop != WinStop::budget) ||
        !cpuSa1100CaptureState(cpuCore, *cpu)) {
        why = "the StrongARM machine isn't between instructions";
        return false;
    }
    const bool cardsMounted = series7Cards[0].present() || series7Cards[1].present();
    const uint64_t layout = netPad ? (waveLan ? netPadWaveLanLayout : netPadGsm ? netPadGsmLayout : netPadLayout) :
                            options.netBook ? (waveLan ? netBookWaveLanLayout : pcCardEthernet ? netBookEthernetLayout : pcCardModem ? netBookModemLayout : netBookLayout) :
                            pcCardModem ? series7ModemLayout :
                            series7LegacySockets || !cardsMounted ? series7LegacyLayout : series7Layout;
    StateContainerWriter file(out, winStateRevision, layout, 0);
    auto section = [&](uint32_t id, auto visit) {
        auto a = file.begin(id, series7Version);
        visit(a);
        file.end();
    };
    section(secIdentity, [&](auto& a) {
        a.Fixed32(options.ramBytes).Fixed32(options.romChipBytes).Fixed32(romCrc);
        if (netPad) a.FixedBool(options.netPadTransflective).FixedBool(options.netPadPortrait);
    });
    section(secCpu, [&](auto& a) { cpu->stateCpu(a); });
    section(secIcache, [&](auto& a) { cpu->stateIcache(a); });
    section(secTlb, [&](auto& a) { cpu->stateTlb(a); });
    section(secStrongArmDcache, [&](auto& a) { cpu->stateDcache(a); });
    section(secStrongArmCpu, [&](auto& a) { cpu->state(a); });
    section(secDram, [&](auto& a) { a.DoBuffer(ramBuffer, options.ramBytes); });
    section(secStrongArm, [&](auto& a) { sa11x0->state(a); });
    if (netPad) section(secNetPad, [&](auto& a) {
        bool swapped = false;
        uint32_t contrast = userContrast;
        netPad->state(a, false, swapped);
        sa11x0->stateInternalSerialHost(a, 1);
        a.Do32(contrast);
        if (options.netPad247) a.DoBool(netPadFlashIdentifier);
    });
    else {
        section(secThera, [&](auto& a) { thera->state(a); });
        if (options.netBook) section(secNetBookFlash, [&](auto& a) { netBookFlash.state(a); });
        else section(secSeries7Flash, [&](auto& a) { series7Flash.state(a); });
        section(secStrongArmCard, [&](auto& a) {
            for (unsigned slot = 0; slot < 2; ++slot)
                series7Cards[slot].state(a, sdCardStore(series7LegacySockets ? 1 - slot : slot), false);
        });
        if (pcCardModem) section(secPcCardModem, [&](auto& a) { pcCardModem->state(a); });
        if (pcCardEthernet) section(secPcCardEthernet, [&](auto& a) { pcCardEthernet->state(a); });
    }
    if (waveLan) section(secWaveLan, [&](auto& a) { waveLan->state(a); });
    if (netPadGsm) section(secNetPadGsm, [&](auto& a) { netPadGsm->state(a); });
    StrongArmFields f{cycleCount, idleCount, elapsedNs, nsRest, runHz(), emptyBankAccesses,
                     halt, pen, lidOpen, {touchRaw[0], touchRaw[1]}, powerIn};
    section(secMachine, [&](auto& a) { f.state(a); });
    file.finish();
    return true;
}

bool WindermereMachine::loadStrongArmState(const uint8_t* data, size_t size, std::string& why) {
    StateContainerReader file;
    if ((!thera && !netPad) || !data || file.open(data, size) != StateContainerError::ok ||
        (netPad ? file.layoutFingerprint != netPadLayout && file.layoutFingerprint != netPadWaveLanLayout &&
                  file.layoutFingerprint != netPadGsmLayout :
         options.netBook ? file.layoutFingerprint != netBookLayout && file.layoutFingerprint != netBookModemLayout &&
                           file.layoutFingerprint != netBookEthernetLayout && file.layoutFingerprint != netBookWaveLanLayout :
                           file.layoutFingerprint != series7Layout && file.layoutFingerprint != series7ModemLayout &&
                           file.layoutFingerprint != series7LegacyLayout) ||
        file.coreRevision != winStateRevision) {
        why = "the saved StrongARM machine has the wrong layout or is damaged";
        return false;
    }
    const bool hasModem = file.layoutFingerprint == series7ModemLayout || file.layoutFingerprint == netBookModemLayout;
    const bool hasEthernet = file.layoutFingerprint == netBookEthernetLayout;
    const bool hasWaveLan = file.layoutFingerprint == netBookWaveLanLayout ||
                            file.layoutFingerprint == netPadWaveLanLayout;
    const bool hasNetPadGsm = file.layoutFingerprint == netPadGsmLayout;
    if (hasNetPadGsm != (file.find(secNetPadGsm) != nullptr) || (hasNetPadGsm && !netPadGsmSupported())) {
        why = "the saved netPad GSM card doesn't fit";
        return false;
    }
    if (hasWaveLan != (file.find(secWaveLan) != nullptr)) {
        why = "the saved WaveLAN card doesn't fit";
        return false;
    }
    if (hasEthernet != (file.find(secPcCardEthernet) != nullptr)) {
        why = "the saved netBook PC Card Ethernet doesn't fit";
        return false;
    }
    const bool legacy = file.layoutFingerprint == series7LegacyLayout;
    if (hasModem != (file.find(secPcCardModem) != nullptr)) {
        why = "the saved StrongARM PC Card modem doesn't fit";
        return false;
    }
    auto section = [&](uint32_t id, const char* name, auto visit) {
        const auto* info = file.find(id);
        if (info && info->version == series7Version) {
            auto a = file.reader(*info);
            visit(a);
            if (a.complete()) return true;
        }
        why = std::string("the saved StrongARM ") + name + " doesn't fit";
        return false;
    };
    if (!section(secIdentity, "identity", [&](auto& a) {
            a.Fixed32(options.ramBytes).Fixed32(options.romChipBytes).Fixed32(romCrc);
            if (netPad) a.FixedBool(options.netPadTransflective).FixedBool(options.netPadPortrait);
        })) return false;
    auto cpu = std::make_unique<Sa1100SavedState>();
    if (!cpuSa1100CaptureState(cpuCore, *cpu)) {
        why = "the StrongARM machine isn't between instructions";
        return false;
    }
    if (!section(secCpu, "CPU", [&](auto& a) { cpu->stateCpu(a); }) ||
        !section(secIcache, "instruction cache", [&](auto& a) { cpu->stateIcache(a); }) ||
        !section(secTlb, "TLB", [&](auto& a) { cpu->stateTlb(a); }) ||
        !section(secStrongArmDcache, "data cache", [&](auto& a) { cpu->stateDcache(a); }) ||
        !section(secStrongArmCpu, "CPU timing", [&](auto& a) { cpu->state(a); })) return false;
    if (cpu->guardActive || !cpuArm920StateFits(cpuCore, *cpu)) {
        why = "the saved StrongARM CPU doesn't fit";
        return false;
    }
    for (const auto& segment : cpu->dataLines)
        for (const auto& line : segment)
            if (line.valid && (((line.pa | line.va) & 31) || (line.dirty && dramBank(line.pa) < 0))) {
                why = "the saved StrongARM data cache address doesn't fit";
                return false;
            }
    Sa11x0 peripheral = *sa11x0;
    std::optional<PsionThera> companion = thera;
    std::optional<NetPad> savedNetPad;
    bool mmcSwapped = false;
    bool savedNetPadFlashIdentifier = false;
    uint32_t savedContrast = 0;
    Psion7Flash flash;
    NetBookFlash bootFlash;
    Psion7Card cards[2]{series7Cards[0], series7Cards[1]};
    bool removedCards[2]{};
    StrongArmFields f;
    std::vector<uint8_t> dram(options.ramBytes);
    if (!section(secDram, "RAM", [&](auto& a) { a.DoBuffer(dram.data(), dram.size()); }) ||
        !section(secStrongArm, "SA-11x0", [&](auto& a) { peripheral.state(a); }) ||
        !section(secMachine, "clock and inputs", [&](auto& a) { f.state(a); })) return false;
    if (netPad) {
        savedNetPad.emplace(options.netPad247);
        savedNetPad->mmc = netPad->mmc;
        if (!section(secNetPad, "netPad board", [&](auto& a) {
            savedNetPad->state(a, netPadMmcSwapOnLoad, mmcSwapped);
            peripheral.stateInternalSerialHost(a, 1);
            a.Do32(savedContrast);
            if (options.netPad247) a.DoBool(savedNetPadFlashIdentifier);
            a.Require(int32_t(savedContrast) >= -31 && int32_t(savedContrast) <= 31 &&
                          (savedNetPad->ac97.nextEvent() == UINT64_MAX || savedNetPad->ac97.nextEvent() > f.ns) &&
                          (savedNetPad->mmc.nextEvent() == UINT64_MAX || savedNetPad->mmc.nextEvent() > f.ns),
                      "netPad clock and contrast");
        })) return false;
    } else if (!section(secThera, "Thera", [&](auto& a) { companion->state(a); }) ||
        !(options.netBook ? section(secNetBookFlash, "flash", [&](auto& a) { bootFlash.state(a); }) :
                            section(secSeries7Flash, "flash", [&](auto& a) { flash.state(a); })) ||
        !section(secStrongArmCard, "cards", [&](auto& a) {
            for (unsigned slot = 0; slot < 2; ++slot) {
                const unsigned store = legacy ? 1 - slot : slot;
                const bool allowSwap = store == series7PcCard ? series7PcCardSwapOnLoad : cfSwapOnLoad;
                a.Require(cards[slot].state(a, sdCardStore(store), allowSwap, &removedCards[slot]),
                          "card identity");
            }
        })) return false;

    const unsigned savedPcSocket = legacy ? series7CompactFlash : series7PcCard;
    const bool savedStoragePcCard = cards[savedPcSocket].present() || removedCards[savedPcSocket];
    std::unique_ptr<GeofoxModem> savedModem;
    if (hasModem) {
        if (savedStoragePcCard) {
            why = "the saved StrongARM PC Card slot has two cards";
            return false;
        }
        savedModem = std::make_unique<GeofoxModem>(this, [](void* context) {
            return static_cast<WindermereMachine*>(context)->nanoseconds();
        });
        if (!section(secPcCardModem, "PC Card modem", [&](auto& a) { savedModem->state(a); }) ||
            !savedModem->start(why)) return false;
    }

    std::unique_ptr<NetBookEthernet> savedEthernet;
    if (hasEthernet) {
        if (savedStoragePcCard) {
            why = "the saved netBook PC Card slot has two cards";
            return false;
        }
        savedEthernet = std::make_unique<NetBookEthernet>();
        if (!section(secPcCardEthernet, "PC Card Ethernet", [&](auto& a) { savedEthernet->state(a); })) return false;
        if (!savedEthernet->valid()) {
            why = "couldn't restore the virtual Ethernet network";
            return false;
        }
    }

    std::unique_ptr<PsionWaveLan> savedWaveLan;
    if (hasWaveLan) {
        if (thera && savedStoragePcCard) {
            why = "the saved netBook PC Card slot has two cards";
            return false;
        }
        savedWaveLan = std::make_unique<PsionWaveLan>();
        if (!savedWaveLan->valid()) {
            why = "couldn't restore the virtual Wi-Fi network";
            return false;
        }
        if (!section(secWaveLan, "WaveLAN", [&](auto& a) { savedWaveLan->state(a); })) return false;
    }

    std::unique_ptr<NetPadGsm> savedNetPadGsm;
    if (hasNetPadGsm) {
        savedNetPadGsm = makeNetPadGsm();
        if (!savedNetPadGsm) {
            why = "couldn't restore the virtual GSM network";
            return false;
        }
        if (!section(secNetPadGsm, "netPad GSM", [&](auto& a) { savedNetPadGsm->state(a); })) return false;
        savedNetPadGsm->restoreLinks();
    }

    // Every section and card identity is checked before changing the running machine.
    *sa11x0 = std::move(peripheral);
    if (savedNetPad) {
        *netPad = std::move(*savedNetPad);
        netPadFlashIdentifier = savedNetPadFlashIdentifier;
        userContrast = int32_t(savedContrast);
    }
    if (companion) *thera = std::move(*companion);
    series7Flash = std::move(flash);
    netBookFlash = bootFlash;
    updateFlashReadHook();
    std::move(std::begin(cards), std::end(cards), std::begin(series7Cards));
    // The guest keeps its saved socket mapping until reset, including for a replacement card.
    series7LegacySockets = legacy && (series7Cards[0].present() || series7Cards[1].present() ||
                                     removedCards[0] || removedCards[1]);
    const bool ioCardChanged = pcCardModem || savedModem || pcCardEthernet || savedEthernet || waveLan || savedWaveLan;
    pcCardModem = std::move(savedModem);
    pcCardEthernet = std::move(savedEthernet);
    waveLan = std::move(savedWaveLan);
    netPadGsm = std::move(savedNetPadGsm);
    std::memcpy(ramBuffer, dram.data(), dram.size());
    cpuSa1100ApplyState(cpuCore, *cpu);
    irqLine = cpu->waitingIrqs != 0;
    fiqLine = cpu->waitingFiqs != 0;
    cycleCount = f.clocks;
    idleCount = f.idle;
    elapsedNs = f.ns;
    nsRest = uint64_t(__uint128_t(f.remainder) * runHz() / f.hz);
    emptyBankAccesses = f.emptyBank;
    halt = f.halt;
    pen = f.pen;
    lidOpen = f.lidOpen;
    touchRaw[0] = f.touch[0];
    touchRaw[1] = f.touch[1];
    powerIn = f.power;
    batchAdvanced = 0;
    strongArmJitRetry = strongArmOstMark = 0;
    strongArmOstRead = false;
    stopped = {};
    undefinedPending = false;
    cpuDropTranslatedCode(cpuCore);
    // Late charges: the model goes on from the loaded caches, which the lean path can't read.
    if (fastOn && cpuSa1100Late(cpuCore)) cpuArm920LeanReset(cpuCore);
    serialReplaced();
    infraredReplaced();
    sa11x0->clearSerialHostPhase(2);
    sa11x0->clearSerialHostPhase(3);
    if (netPad) {
        bindNetPadScanner();
        if (mmcSwapped) netPad->fpga.setMmcMediaChanged();
        updateNetPadSerialInputs();
    } else {
        updateSeries7SerialInputs();
        theraIrqs = thera->irqSources();
        if (cfSwapOnLoad || removedCards[savedPcSocket] || (!legacy && ioCardChanged))
            updateSeries7CardPins();
        else if (legacy) sa11x0->setGpio(10, !thera->irq(), false);
        updateTheraBuzzer();
    }
    serialDtrChanged();
    strongArmSound.restart(elapsedNs);
    updateLines();
    return true;
}

bool WindermereMachine::saveState(std::vector<uint8_t>& out, std::string& why) {
    if (sa11x0) return saveStrongArmState(out, why);
    if (stopped.stop != WinStop::running && stopped.stop != WinStop::budget) {
        why = "the machine has stopped";
        return false;
    }
    auto cpu = std::make_unique<Arm920SavedState>();
    Arm710CostState costState;
    if (!cpuArm920CaptureState(cpuCore, *cpu) || !cpuArm710CostCapture(cpuCore, costState)) {
        why = "the CPU isn't between instructions";
        return false;
    }
    cpuDropTranslatedCode(cpuCore);
    StateContainerWriter file(out, winStateRevision, asicLayout(stateVersion, options.asic), 0);
    {
        auto a = file.begin(secIdentity, stateVersion);
        uint32_t ram = options.ramBytes, chip = options.romChipBytes, rom = romCrc;
        a.Fixed32(ram).Fixed32(chip).Fixed32(rom);
        if (options.romChip1Bytes) {
            uint32_t chip1 = options.cs1Bytes();
            a.Fixed32(chip1);
        }
        file.end();
    }
    { auto a = file.begin(secCpu, winCpuVersion); cpu->stateCpu(a); file.end(); }
    { auto a = file.begin(secIcache, winCpuVersion); cpu->stateIcache(a); file.end(); }
    { auto a = file.begin(secTlb, winCpuVersion); cpu->stateTlb(a); file.end(); }
    { auto a = file.begin(secCost, Arm710CostState::stateVersion); costState.state(a); file.end(); }
    { auto a = file.begin(secDram, stateVersion); a.DoBuffer(ramBuffer, options.ramBytes); file.end(); }
    { auto a = file.begin(secBlocks, stateVersion); soc.state(a); file.end(); }
    {
        auto a = file.begin(secEeprom, stateVersion);
        if (eiger) {
            auto chip = series5Eeprom.Save();
            RevoEeprom::microwireState<Microwire16x16>(a, chip);
        } else {
            auto chip = eeprom.saved();
            RevoEeprom::state(a, chip);
        }
        file.end();
    }
    { auto a = file.begin(secGauge, stateVersion); gauge.state(a); file.end(); }
    {
        auto a = file.begin(secCodec, eiger ? eigerCodecVersion : stateVersion);
        soc.codec.stateFifo(a);
        if (eiger) soc.codec.stateRecord(a);
        file.end();
    }
    {
        auto a = file.begin(secMachine, stateVersion);
        MachineFields f{{cycleCount, idleCount, elapsedNs, batchAdvanced, nsRest, rest512k, rest2k, rest32k,
                         emptyBankAccesses, fastRest},
                        {irqLine, fiqLine, halt, standby, pen, powerIn.batteryLow}};
        std::memcpy(f.matrix, matrix, sizeof matrix);
        f.touch[0] = touchRaw[0];
        f.touch[1] = touchRaw[1];
        f.contrast = uint32_t(userContrast);
        f.state(a);
        file.end();
    }
    if (eiger) {
        auto a = file.begin(secEiger, 1);
        eiger->registers().state(a);
        file.end();
    }
    if (hasEtna()) {
        auto a = file.begin(secEtna, 2);
        etna.state(a);
        file.end();
    }
    if (options.series5mx) {
        auto board = file.begin(secPsion5mx, 2);
        soc.codec.stateRecord(board);
        board.DoBool(lidOpen);
        board.Do8(soc.ssp.lastCommand);
        file.end();
    } else if (osarisCard) {
        auto board = file.begin(secOsaris, 1);
        ClPs6700 card = *osarisCard;
        const bool inserted = compactFlashInserted();
        if (!inserted) card.detach();
        uint32_t sectors = card.sectors();
        auto id = inserted ? cardStoreId : PsionEtna::CardId{};
        board.DoBool(lidOpen).Do8(osarisModifiers).DoBuffer(id.data(), id.size());
        card.state(board, sectors);
        file.end();
    } else if (geofoxCard) {
        auto board = file.begin(secGeofox, pcCardModem ? 2 : 1);
        GeofoxPcCard card = *geofoxCard;
        const bool inserted = compactFlashInserted();
        if (!inserted) card.detach();
        uint32_t sectors = card.sectors();
        auto id = inserted ? cardStoreId : PsionEtna::CardId{};
        bool us = geofoxUsKeyboard();
        board.DoBool(us).DoBool(geofoxPowerKey).DoBuffer16(geofoxMatrix.data(), geofoxMatrix.size())
             .DoBuffer(id.data(), id.size());
        geofoxPointer.state(board);
        card.state(board, sectors);
        if (pcCardModem) pcCardModem->state(board);
        file.end();
    } else {
        auto board = file.begin(secRevoBoard, 1);
        board.DoBool(lidOpen);
        file.end();
    }
    file.finish();
    return true;
}

bool WindermereMachine::loadState(const uint8_t* data, size_t size, std::string& why) {
    if (sa11x0) return loadStrongArmState(data, size, why);
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok) {
        why = "not a saved Windermere machine, or a damaged one";
        return false;
    }
    uint32_t version = 0;
    for (uint32_t v = oldestVersion; v <= stateVersion; ++v)
        if (file.layoutFingerprint == asicLayout(v, options.asic)) version = v;
    if (file.coreRevision != winStateRevision || !version) {
        why = "saved by another version of Frond's Windermere machine";
        return false;
    }
    auto open = [&](uint32_t fourcc, uint32_t version, StateReader& reader) {
        const auto* section = file.find(fourcc);
        if (!section || section->version != version) return false;
        reader = file.reader(*section);
        return true;
    };
    auto done = [&](StateReader& a, const char* what) {
        if (a.complete()) return true;
        why = std::string("the saved ") + what + (a.fixedMismatch() ? " was made for another machine" : " doesn't fit");
        return false;
    };
    StateReader a(nullptr, 0);
    if (!open(secIdentity, version, a)) { why = "not a saved Windermere machine"; return false; }
    uint32_t ram = options.ramBytes, chip = options.romChipBytes, rom = romCrc;
    a.Fixed32(ram).Fixed32(chip).Fixed32(rom);
    if (options.romChip1Bytes) {
        uint32_t chip1 = options.cs1Bytes();
        a.Fixed32(chip1);
    }
    if (!done(a, "machine")) return false;

    auto cpu = std::make_unique<Arm920SavedState>();
    Arm710CostState costState;
    if (!cpuArm920CaptureState(cpuCore, *cpu) || !cpuArm710CostCapture(cpuCore, costState)) {
        why = "the CPU isn't between instructions";
        return false;
    }
    struct Part { uint32_t fourcc; void (Arm920SavedState::*list)(StateReader&); const char* name; };
    const Part parts[] = {{secCpu, &Arm920SavedState::stateCpu<StateReader>, "CPU"},
                          {secIcache, &Arm920SavedState::stateIcache<StateReader>, "fetch continuation"},
                          {secTlb, &Arm920SavedState::stateTlb<StateReader>, "TLB"}};
    for (const auto& part : parts) {
        if (!open(part.fourcc, winCpuVersion, a)) { why = std::string("no saved ") + part.name; return false; }
        ((*cpu).*part.list)(a);
        if (!done(a, part.name)) return false;
    }
    // The ARM710T has no I-cache or data cache of its own; a state with either on isn't this CPU's.
    if (cpu->icacheEnabled || cpu->waiting || !cpuArm920StateFits(cpuCore, *cpu)) {
        why = "the saved CPU doesn't fit this one";
        return false;
    }
    if (!open(secCost, Arm710CostState::stateVersion, a)) { why = "no saved cost model"; return false; }
    costState.state(a);
    if (!done(a, "cost model")) return false;

    if (!open(secDram, version, a)) { why = "no saved DRAM"; return false; }
    std::vector<uint8_t> dram(options.ramBytes);
    a.DoBuffer(dram.data(), dram.size());
    if (!done(a, "DRAM")) return false;

    Windermere blocks;
    if (!open(secBlocks, version, a)) { why = "no saved blocks"; return false; }
    blocks.state(a);
    if (!done(a, "blocks")) return false;

    Eiger::Registers eigerState;
    if (eiger) {
        if (!open(secEiger, 1, a)) { why = "no saved Eiger registers"; return false; }
        eigerState.state(a);
        if (!done(a, "Eiger registers")) return false;
    }

    Microwire64x16::State chipState{};
    Microwire16x16::State series5ChipState{};
    if (!open(secEeprom, version, a)) { why = "no saved EEPROM"; return false; }
    if (eiger) RevoEeprom::microwireState<Microwire16x16>(a, series5ChipState);
    else RevoEeprom::state(a, chipState);
    if (!done(a, "EEPROM")) return false;

    RevoGauge gaugeState;
    if (!open(secGauge, version, a)) { why = "no saved gauge"; return false; }
    gaugeState.state(a);
    if (!done(a, "gauge")) return false;

    WinCodec codecState;
    codecState.fifoDepth = soc.codec.fifoDepth;
    if (version >= 8) {
        const bool wide = eiger && open(secCodec, eigerCodecVersion, a);
        if (!wide) {
            codecState.fifoDepth = WinCodec::depth;
            if (!open(secCodec, version, a)) { why = "no saved codec"; return false; }
        }
        codecState.stateFifo(a);
        if (wide) codecState.stateRecord(a);
        if (!done(a, "codec")) return false;
        if (eiger && !wide) codecState.expandTransmitFifo();
    }
    bool savedLidOpen = true;
    uint8_t adcCommand = 0xff;
    if (options.series5mx && file.find(secPsion5mx)) {
        const bool current = open(secPsion5mx, 2, a);
        if (!current && !open(secPsion5mx, 1, a)) { why = "unsupported saved 5mx board version"; return false; }
        codecState.stateRecord(a);
        a.DoBool(savedLidOpen);
        if (current) a.Do8(adcCommand);
        if (!done(a, "5mx board")) return false;
    }
    // The Revo family's case switch; older Revo states have no section and load open.
    if (!options.series5mx && !osarisCard && !geofoxCard && file.find(secRevoBoard)) {
        if (!open(secRevoBoard, 1, a)) { why = "unsupported saved Revo board version"; return false; }
        a.DoBool(savedLidOpen);
        if (!done(a, "Revo board")) return false;
    }

    MachineFields f;
    if (!open(secMachine, version, a)) { why = "no saved machine counts"; return false; }
    f.state(a);
    if (!done(a, "machine counts")) return false;
    if (f.counts[9] >= fastClocksDen) { why = "the saved machine counts don't fit"; return false; }
    const int contrastOffset = int32_t(f.contrast);
    if (contrastOffset < -31 || contrastOffset > 31) { why = "the saved contrast doesn't fit"; return false; }

    PsionEtna savedEtna;
    bool swapped = false;
    if (hasEtna()) {
        if (open(secEtna, 2, a)) {
            if (!savedEtna.restore(a, etna, cfSwapOnLoad, swapped)) {
                why = "the saved CompactFlash state doesn't match the card";
                return false;
            }
            if (!done(a, "ETNA registers")) return false;
        } else {
            if (series5Etna() || !open(secEtna, 1, a)) { why = "no saved ETNA registers"; return false; }
            if (etna.present() && !cfSwapOnLoad) { why = "the saved machine has no CompactFlash card"; return false; }
            if (etna.present()) {
                savedEtna = etna;
                savedEtna.reset();
                swapped = true;
            }
            a.Do8(savedEtna.port).Do8(savedEtna.wake);
            if (!done(a, "ETNA registers")) return false;
        }
    }

    ClPs6700 savedOsarisCard;
    uint8_t savedModifiers = 0;
    if (osarisCard) {
        if (!open(secOsaris, 1, a)) { why = "no saved Osaris board"; return false; }
        PsionEtna::CardId id{};
        uint32_t sectors = 0;
        a.DoBool(savedLidOpen).Do8(savedModifiers).DoBuffer(id.data(), id.size());
        a.Require(savedModifiers < 16, "Osaris modifiers");
        savedOsarisCard.state(a, sectors);
        a.Require((sectors == 0) == (id == PsionEtna::CardId{}), "CompactFlash identity");
        if (!done(a, "Osaris board")) return false;
        const ClPs6700* live = compactFlashInserted() ? osarisCard.get() : nullptr;
        const uint32_t liveSectors = live ? live->sectors() : 0;
        swapped = sectors != liveSectors || (sectors && id != cardStoreId);
        if (swapped && (!cfSwapOnLoad || (sectors && liveSectors))) {
            why = "the saved CompactFlash state doesn't match the card";
            return false;
        }
        savedOsarisCard.restoreBus(live, swapped);
    }

    GeofoxPcCard savedGeofoxCard;
    std::unique_ptr<GeofoxModem> savedGeofoxModem;
    GeofoxPointer savedPointer;
    decltype(geofoxMatrix) savedMatrix{};
    bool savedPowerKey = false, savedUs = false;
    if (geofoxCard) {
        const bool hasModem = open(secGeofox, 2, a);
        if (!hasModem && !open(secGeofox, 1, a)) { why = "no saved Geofox board"; return false; }
        PsionEtna::CardId id{};
        uint32_t sectors = 0;
        a.DoBool(savedUs).DoBool(savedPowerKey).DoBuffer16(savedMatrix.data(), savedMatrix.size())
            .DoBuffer(id.data(), id.size());
        for (uint16_t keys : savedMatrix) a.Require(keys < (1u << geofoxKeys::rows), "Geofox keyboard");
        a.Require(savedPowerKey == blocks.power.wakeLevel, "Geofox power key");
        savedPointer.state(a);
        savedGeofoxCard.state(a, sectors);
        a.Require((sectors == 0) == (id == PsionEtna::CardId{}), "PC Card identity");
        if (hasModem) {
            a.Require(!sectors, "Geofox PC Card socket");
            savedGeofoxModem = std::make_unique<GeofoxModem>(this, [](void* context) {
                return static_cast<WindermereMachine*>(context)->nanoseconds();
            });
            savedGeofoxModem->state(a);
        }
        if (!done(a, "Geofox board")) return false;
        const GeofoxPcCard* live = compactFlashInserted() ? geofoxCard.get() : nullptr;
        const uint32_t liveSectors = live ? live->sectors() : 0;
        swapped = sectors != liveSectors || (sectors && id != cardStoreId);
        if ((hasModem && liveSectors) || (swapped && (!cfSwapOnLoad || (sectors && liveSectors)))) {
            why = "the saved PC Card state doesn't match the card";
            return false;
        }
        savedGeofoxCard.restoreBus(live, swapped);
        if (savedGeofoxModem && !savedGeofoxModem->start(why)) return false;
    }

    // Nothing from here on can fail. The CPU's saved lines match irqLine and fiqLine.
    etna = savedEtna;
    cpuArm920ApplyState(cpuCore, *cpu);
    cpuArm710CostApply(cpuCore, costState);
    std::memcpy(ramBuffer, dram.data(), dram.size());
    {
        // The registers only; the callbacks stay this machine's.
        std::vector<uint8_t> bytes;
        StateWriter w(bytes);
        blocks.state(w);
        StateReader r(bytes.data(), bytes.size());
        soc.state(r);
    }
    {
        // A version 7 state has none: an empty FIFO with the sample clock from the start.
        std::vector<uint8_t> bytes;
        StateWriter w(bytes);
        codecState.stateFifo(w);
        codecState.stateRecord(w);
        StateReader r(bytes.data(), bytes.size());
        soc.codec.stateFifo(r);
        soc.codec.stateRecord(r);
    }
    if (eiger) eiger->registers() = eigerState;
    if (eiger) series5Eeprom.Load(series5ChipState);
    else eeprom.restore(chipState);
    gauge = gaugeState;
    uint64_t* targets[] = {&cycleCount, &idleCount, &elapsedNs, &batchAdvanced, &nsRest, &rest512k, &rest2k,
                           &rest32k, &emptyBankAccesses, &fastRest};
    for (size_t i = 0; i < std::size(targets); ++i) *targets[i] = f.counts[i];
    irqLine = f.flags[0];
    fiqLine = f.flags[1];
    halt = f.flags[2];
    standby = f.flags[3];
    pen = f.flags[4];
    // The battery low latch is in INTSR as saved; the line takes its saved level, so only a setting that
    // differs from it (setPower after the load) or a reset raises it again.
    powerIn.batteryLow = f.flags[5];
    applyPower(false);
    lidOpen = savedLidOpen;
    osarisModifiers = savedModifiers;
    if (options.series5mx) soc.ssp.lastCommand = adcCommand;
    applyCase();
    std::memcpy(matrix, f.matrix, sizeof matrix);
    touchRaw[0] = f.touch[0];
    touchRaw[1] = f.touch[1];
    userContrast = contrastOffset;
    stopped = {};
    undefinedPending = false;
    pollHit = 0;
    pollQuietUntil = 0;
    pollMark.reset();
    copyHit = false;
    copyQuietUntil = 0;
    copyMark.reset();
    cpuDropTranslatedCode(cpuCore);
    if (fastOn) cpuArm920LeanReset(cpuCore);
    soc.timeNs = elapsedNs;
    infraredReplaced();
    serialReplaced();
    setSerialInputs(serialInputs);
    if (sharedUart()) bindSharedUart();
    if (geofoxCard) {
        *geofoxCard = savedGeofoxCard;
        pcCardModem = std::move(savedGeofoxModem);
        setGeofoxKeyboard(savedUs);
        geofoxPowerKey = savedPowerKey;
        geofoxMatrix = savedMatrix;
        geofoxPointer = std::move(savedPointer);
        // Version 1 saved the card's interrupt on the external FIQ input.
        if (!pcCardModem) soc.intc.clear(winIrq::extFiq);
        if (swapped) soc.intc.raise(winIrq::mediaChange);
        updateGeofoxCardLines();
    }
    if (osarisCard) {
        *osarisCard = savedOsarisCard;
        if (swapped) soc.intc.raise(winIrq::mediaChange);
        updateOsarisCardLines();
    }
    if (hasEtna()) {
        if (swapped) soc.intc.raise(winIrq::mediaChange);
        updateEtnaLines();
    }
    return true;
}
