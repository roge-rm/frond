#pragma once
#include "be300_cf.h"
#include "be300_dock.h"
#include <memory>
#include "../common/be300_image.h"
#include "vr41xx_units.h"
#include <cstring>
#include <algorithm>
#include "../uarm/uarm/audio_queue.h"

struct Be300Board : MipsBus {
    using Bytes = be300Image::Bytes;
    Bytes raw, asic = Bytes(0x300000), ram = Bytes(16 << 20);
    Vr41xxUnits units{MipsChip::VR4131};
    uint8_t rom[16384]{};
    unsigned command{}, address{}, addressBytes{}, column{}, page{};
    uint8_t buffer[528]{}, status = 0x40;

    std::shared_ptr<be300::DockLink> dock;
    be300::Uart uart;
    uint32_t dockClocks{};
    uint8_t usbFifo[64]{};
    bool socketEvent{};
    uint8_t setupIndex{}, lineState{};
    void usbIrq() {
        unsigned status = 0;
        for (int i=0; i<12; i+=4) status |= asic[0x1464+i] & ~asic[0x1470+i];
        if (status) asic[0x1324] |= 16;
        else asic[0x1324] &= ~16u;
        interrupt(7, (asic[0x1324] & asic[0x132c]) != 0);
    }
    // COM7 bulk OUT uses the receive FIFO. EP1 bulk IN uses the RAM DMA ring.
    void usbPoll() {
        if (!(asic[0x1308]&1) || asic[0x14d8]) return;
        unsigned speed;
        bool ready;
        uint8_t modem = dock->status(speed,ready);
        uint8_t state = ((modem & 32) ? 1 : 0) | ((modem & 16) ? 2 : 0);
        if (!asic[0x1534]) {
            asic[0x1450] |= 128;
            asic[0x1534] = 1;
            asic[0x146c] |= 4;
            usbIrq();
            return;
        }
        if (state != lineState && !(asic[0x1468]&1)) {
            // SET_CONTROL_LINE_STATE on the default interface.
            setupIndex = 0;
            lineState = state;
            asic[0x1468] |= 0x21;
            usbIrq();
            return;
        }
        if (asic[0x1454]&16) { asic[0x1454] &= ~16u; asic[0x1464] |= 4; usbIrq(); }
        if (!ready) return;
        uint8_t value{};
        while (asic[0x14d8] < 64 && dock->byte(value,false))
            usbFifo[asic[0x14d8]++] = value;
        asic[0x1454] |= 8;
        asic[0x1468] |= 4;
        usbIrq();
    }
    void dockIrq() {
        if (dock && asic[0x8010] == 12) usbPoll();
        if (dock && asic[0x8010] == 8) {
            uart.poll(*dock);
            if (uart.reason() != 1) asic[0x8004] |= 16;
        }
        interrupt(4, (asic[0x8004] & asic[0x8005]) != 0);
    }
    void plug(std::shared_ptr<be300::DockLink> link, bool usb) {
        if (dock) dock->stop(true);
        dock = std::move(link);
        uart = {};
        dockClocks = 0;
        setupIndex = lineState = asic[0x1534] = 0;
        asic[0x14d8] = 0;
        asic[0x1454] &= ~8u;
        asic[0x1468] &= ~4u;
        interrupt(7,false);
        asic[0x8010] = dock ? (usb ? 12 : 8) : 0;
        socketEvent = true;
        asic[0x8004] = 1;
        dockIrq();
    }
    // usb.dll writes one descriptor byte per word starting at 0x153c.
    Bytes descriptor(unsigned type) const {
        if (!dock || asic[0x8010] != 12 || !(asic[0x1308]&1)) return {};
        unsigned start = type == 1 ? 0x153c : 0x1584;
        unsigned length = type == 1 ? asic[start] : asic[start + 8];
        if ((type != 1 && type != 2) || length > (0x1620-start)/4) return {};
        Bytes out;
        for (unsigned i=0; i<length; ++i) out.push_back(asic[start+4*i]);
        return out;
    }

    Be300Cf cf;
    // nk 800a9810 checks bit 1 for a card change and bit 0 for ATA.
    void cfIrq() {
        asic[0xa03c] = (asic[0xa03c] & 2) | (cf.link ? cf.link->irq() : cf.camera.inserted ? cf.camera.irq : cf.ata.Irq());
        interrupt(0, asic[0xa03c] != 0);
    }
    template<class Blocks>
    bool insertCf(Blocks& blocks, bool writable) {
        if (!cf.insert(blocks, writable)) return false;
        asic[0xa008] = 1;
        asic[0xa03c] = 2;
        interrupt(0,true);
        return true;
    }
    bool insertCommunications(Be300Communications& card) {
        if (cf.occupied()) return false;
        cf.link = &card;
        asic[0xa008] = 1;
        asic[0xa03c] = 2;
        interrupt(0,true);
        return true;
    }
    bool insertCamera(CameraSource source) {
        if (cf.occupied()) return false;
        cf.camera.source = source;
        cf.camera.inserted = true;
        asic[0xa008] = 1;
        asic[0xa03c] = 2;
        interrupt(0,true);
        return true;
    }
    bool ejectCf() {
        if (!cf.occupied() || (cf.bus.sectors && !cf.bus.flush(cf.bus.context))) return false;
        if (cf.link && cf.link->disconnect) cf.link->disconnect(cf.link->context);
        cf.camera.disarm();
        detachCf();
        return true;
    }
    void detachCf() {
        cf = {};
        asic[0xa008] = 2;
        asic[0xa03c] = 2;
        interrupt(0,true);
    }

    Be300Board() {
        units.gpio(10, false);
        units.gpio(0, false);
        battery(100, true);
        asic[0xa0e0] = 1;  // 16 MiB installed
        asic[0xa0c1] = 0x71;  // Companion identification
        asic[0x3c4] = 1;  // Codec ready
        asic[0xa008] = 2;  // CF empty
        asic[0xa440] = 1;  // NAND ready
#if FROND_BE300_MODEL
        // Fitted to the fastest be300-bench2 samples from a real unit. Two PClocks
        // are one bus clock. The write-back is one SDRAM burst, like READS. The
        // others are effective fits and hold any wait the model doesn't separate.
        costs.fetchLine = 36;
        costs.dataLine = 38;
        costs.writeback = 14;
        costs.portWrite = 50;
        costs.tlbRefill = 40;
        costs.multiply = 0;
        ramReadTiming = ioReadTiming = true;
        fillPixelClocks = 6;
        copyPixelClocks = 11;
        glyphPixelClocks = 29;
        linePixelClocks = 21;
#endif
    }

    static uint64_t load(const uint8_t* p, unsigned n) {
        uint64_t v = 0;
        while (n) v = v * 256 + p[--n];
        return v;
    }
    static void store(uint8_t* p, unsigned n, uint64_t v) {
        while (n--) { *p++ = v; v >>= 8; }
    }

#if FROND_BE300_NAND_TIMING
    // Probe only. The transfer itself is immediate and pending waits are local to a run.
    unsigned nandProgramUs{}, nandEraseUs{}, nandReadUs{}, nandByteNs{};
    uint64_t nandBusy{}, readBusy{}, dmaBusy{};
    uint64_t nandClocks(unsigned us) const {
        return (uint64_t(us) * units.hz + 999999) / 1000000;
    }
    uint64_t nandPollClocks(uint32_t pa) const override {
        if (pa == 0x0a00a440 && load(&asic[0xa440], 4) == 1) return nandBusy;
        if (pa == 0x0a001cd0 && !load(&asic[0x1cd0], 4)) return dmaBusy;
        return 0;
    }
#endif
    void latch(uint8_t byte) {
        if (asic[0xa414] == 3) {
            if (raw.size() == 528 * 32768) {
                auto p = raw.data() + page * 528;
                if (byte == 0x10 && command == 0x80 && addressBytes == 3) {
#if FROND_BE300_NAND_TIMING
                    if (timeNand) nandBusy = nandClocks(nandProgramUs);
#endif
                    for (unsigned i = 0; i < 528; ++i) p[i] &= buffer[i];
                }
                if (byte == 0xd0 && command == 0x60 && addressBytes == 2) {
#if FROND_BE300_NAND_TIMING
                    if (timeNand) nandBusy = nandClocks(nandEraseUs);
#endif
                    std::memset(raw.data() + (page & ~31u) * 528, 255, 32 * 528);
                }
            }
            command = byte;
            address = addressBytes = 0;
        } else if (asic[0xa414] == 6 && addressBytes < 3) {
            address |= unsigned(byte) << (8 * addressBytes++);
            if (command == 0x60) {
                page = address & 32767;
            } else if (addressBytes == 3) {
                page = address >> 8 & 32767;
                column = (address & 255) + (command == 0x50 ? 512 : command == 1 ? 256 : 0);
                std::memset(buffer, 255, sizeof buffer);
#if FROND_BE300_NAND_TIMING
                if (timeNand) readBusy = (command == 0 || command == 1 || command == 0x50) ?
                    nandClocks(nandReadUs) : 0;
#endif
                if (command != 0x80 && raw.size() == 528 * 32768)
                    std::memcpy(buffer, raw.data() + page * 528, sizeof buffer);
            }
        }
    }

    static constexpr unsigned frame = 0x200000;
    bool resetRequested{};
    unsigned scan{}, penX{}, penY{}, bank{};
    bool down{};
    void inputIrq() {
        interrupt(9, asic[0x304] & asic[0x305]);
    }
    // The driver subtracts each pair, adds 4095 and halves the result.
    // Leave headroom at both ends of the resistive panel.
    void touch(unsigned x, unsigned y, bool pressed) {
        penX = 256 + (x < 240 ? x : 239) * 15;
        penY = 192 + (y < 378 ? y : 377) * 10;
        if (pressed == down) return;
        down = pressed;
        scan = 0;
        asic[0x304] |= 1;
        inputIrq();
    }
    void sample(unsigned clocks) {
        // The CE driver programs a 45 ms scan interval.
        if (!down || (scan += clocks) < units.hz * 9 / 200) return;
        scan = 0;
        unsigned flag = bank ? 16 : 8;
        unsigned a = bank ? 0x350 : 0x320;
        if (asic[0x304] & flag) {
            asic[0x304] |= 4;
        } else {
            store(&asic[a], 4, penX);
            store(&asic[a+4], 4, 4095-penX);
            store(&asic[a+8], 4, penY);
            store(&asic[a+12], 4, 4095-penY);
            asic[0x304] |= flag;
            bank ^= 1;
        }
        inputIrq();
    }
    uint64_t watchdog{};
    uint8_t contrast = 0xc1, shift{};
    void battery(unsigned percent, bool ac) {
        units.gpio(12, !ac);
        units.gpio(2, ac && percent < 100);
        // Five gwes bands, EEPROM defaults at 3.7 and 4.2 V.
        unsigned adc = percent <= 10 ? 0xbb0 : percent <= 25 ? 0xbf8 :
                       percent <= 50 ? 0xc44 : percent <= 75 ? 0xcc0 : 0xd96;
        store(&asic[0x390], 2, adc);
    }
    void powerFail(bool fail) {
        units.gpio(11, !fail);
        units.gpio(10, fail);
    }
    unsigned brightness() const {
        if (!(asic[0x980] && (asic[0x1128] & 1))) return 0;
        unsigned duty = load(&asic[0x98c], 2);
        return duty >= 3339 ? 1 : duty >= 2553 ? 2 : duty >= 1964 ? 3 : duty >= 981 ? 4 : 5;
    }
    void powerWrite(unsigned a, unsigned v) {
        if (a == 0xc4c) {
            if ((v & 2) && !(asic[a] & 2)) shift = uint8_t(shift * 2 + ((v >> 2) & 1));
            if ((v & 1) && !(asic[a] & 1)) contrast = shift;
        }
        if (a == 0x7800 && v == 0x5c && asic[0x7804] == 0x35) {
            watchdog = 0;
            asic[0x7834] = 0;
        }
        if (a == 0x7808 && v == 0x3a && asic[0x780c] == 0x53) asic[0x7834] = 3;
        if ((a == 0x7808 || a == 0x7814) && asic[0x7834] == 3)
            watchdog = uint64_t(a == 0x7814 ? uint8_t(v) : asic[0x7814]) * units.hz;
    }
    // The emulator thread owns the producer. Playback can be disconnected without stopping DMA.
    AudioQueue* audioQueue{};
    void (*pushFrame)(AudioQueue*, uint32_t){};
    void setAudioQueue(AudioQueue* q) {
        audioQueue = q;
        pushFrame = q ? audioQueuePush : nullptr;
    }
    uint64_t audioClock{};
    unsigned audioPhase{}, dmaBank{}, dmaOffset{}, buzzerPhase{};
    bool doubleRate{};

    unsigned sampleRate() const {
        constexpr unsigned rates[] = {22050,11025,22050,16000,8000,8000,8000,8000};
        return rates[(asic[0x880] >> 4) & 7] * (doubleRate ? 2 : 1);
    }
    bool waveActive() const {
        return (asic[0x8a0] & asic[0x898] & 1) && (asic[0x880] & 8);
    }
    void sound(unsigned clocks) {
        // The sample clock keeps running through silence, even with no host queue.
        audioClock += uint64_t(clocks) * 44100;
        if (audioClock >= units.hz) emitSamples();
    }
    [[gnu::noinline]] void emitSamples() {
        const bool wave = waveActive();
        const bool buzz = asic[0x9a0] & asic[0x1128] & 1;
        while (audioClock >= units.hz) {
            audioClock -= units.hz;
            int left = 0, right = 0;
            if (wave) {
                unsigned base = 0x8b0 + dmaBank * 8;
                unsigned start = load(&asic[base],4) & 0x1fffffff;
                unsigned end = load(&asic[base+4],4) & 0x1fffffff;
                unsigned bytes = (asic[0x888] & 2) ? 2 : 4;
                uint64_t pos = uint64_t(start) + dmaOffset;
                if (pos+bytes <= ram.size() && pos+bytes-1 <= end) {
                    left = int16_t(load(&ram[pos],2));
                    right = bytes == 2 ? left : int16_t(load(&ram[pos+2],2));
                }
                audioPhase += sampleRate();
                if (audioPhase >= 44100) {
                    audioPhase -= 44100;
                    if (pos+bytes > end || pos+bytes >= ram.size()) {
                        asic[0x8a8] |= 1 << dmaBank;
                        interrupt(8,true);
                        dmaBank ^= 1;
                        dmaOffset = 0;
                    } else dmaOffset += bytes;
                }
            }
            if (buzz) {
                unsigned period = 1 + load(&asic[0x9a4],2);
                int level = buzzerPhase > load(&asic[0x9a8],2) ? 4096 : -4096;
                left += level;
                right += level;
                buzzerPhase = (buzzerPhase + 32) % period; // 1,411,200 Hz PWM
            }
            if (pushFrame) pushFrame(audioQueue, uint16_t(std::clamp(left,-32768,32767)) |
                (uint32_t(uint16_t(std::clamp(right,-32768,32767))) << 16));
        }
    }
    // Only wave DMA reads RAM or raises an interrupt at a sample boundary.
    bool batchSilent{};
    [[gnu::noinline]] uint64_t beforeSample(uint64_t remaining) const {
        return std::min(remaining, (units.hz - audioClock - 1) / 44100 + 1);
    }
    unsigned clockBudget(const MipsCpu& cpu, uint64_t remaining) const {
        if (cf.link || dock || cf.camera.running() || resetRequested || !remaining ||
            audioClock >= units.hz) return 0;
        auto end = remaining;
#if defined(__GNUC__) || defined(__clang__)
        if (__builtin_expect(!batchSilent || waveActive(), false)) end = beforeSample(remaining);
#else
        if (!batchSilent || waveActive()) end = beforeSample(remaining);
#endif
#if FROND_BE300_POLL
        if (copyBusy) end = std::min(end, copyBusy);
#endif
#if FROND_BE300_MODEL
        if (lineBusy) end = std::min(end, lineBusy);
#endif
#if FROND_BE300_NAND_TIMING
        if (nandBusy) end = std::min(end, nandBusy);
        if (dmaBusy) end = std::min(end, dmaBusy);
#endif
        if (watchdog) end = std::min(end, watchdog);
        if (down) {
            unsigned period = units.hz * 9 / 200;
            if (scan >= period) return 0;
            end = std::min<uint64_t>(end, period - scan);
        }
        return std::min<uint64_t>(end - 1, units.clockBudget(cpu, batchSilent));
    }
    bool quiet(const MipsCpu& cpu, unsigned clocks) const {
#if FROND_BE300_POLL
        if (copyBusy && clocks >= copyBusy) return false;
#endif
#if FROND_BE300_MODEL
        if (lineBusy && clocks >= lineBusy) return false;
#endif
#if FROND_BE300_NAND_TIMING
        if ((nandBusy && clocks >= nandBusy) || (dmaBusy && clocks >= dmaBusy)) return false;
#endif
#if defined(__GNUC__) || defined(__clang__)
        bool group = __builtin_expect(batchSilent && !waveActive(), true);
#else
        bool group = batchSilent && !waveActive();
#endif
        return !cf.link && !dock && !cf.camera.running() && !resetRequested && (!watchdog || watchdog > clocks) &&
               (!down || scan + clocks < units.hz * 9 / 200) &&
               (group || audioClock + uint64_t(clocks) * 44100 < units.hz) && units.quiet(cpu, clocks, batchSilent);
    }

    void advance(MipsCpu& cpu, unsigned clocks) {
        if (dock && (dockClocks += clocks) >= 1024) {
            dockClocks %= 1024;
            dockIrq();
        }
        units.advance(cpu, clocks);
        sample(clocks);
        if (cpu.cp0.power == MipsCpu::Suspend) {
            // The compare timer keeps running while the CPU sleeps.
            auto clocksToTick = uint32_t(cpu.cp0.reg[11] - cpu.cp0.reg[9]);
            if (clocksToTick > 8192) clocksToTick = 8192;
            // The BE-300 divider is two after the alarm wake, 16 PClocks per MasterOut tick.
            unsigned wait = clocksToTick ? clocksToTick * 16 : 16;
            cpu.cost.cycles += wait;
            units.advance(cpu, wait);
            clocks += wait;
            sample(wait);
        }
#if FROND_BE300_POLL
        copyBusy -= std::min<uint64_t>(copyBusy, clocks);
#endif
#if FROND_BE300_MODEL
        lineBusy -= std::min<uint64_t>(lineBusy, clocks);
#endif
#if FROND_BE300_NAND_TIMING
        for (auto pending : {&nandBusy, &dmaBusy, &readBusy})
            *pending -= std::min<uint64_t>(*pending, clocks);
#endif
        if (cf.link && (asic[0xa000]&1) && cf.link->advance(clocks,units.hz)) cfIrq();
        if (cf.camera.inserted && (asic[0xa000]&1) && cf.camera.advance(clocks,units.hz)) cfIrq();
        sound(clocks);
        if (watchdog) {
            if (clocks < watchdog) watchdog -= clocks;
            else {
                watchdog = 0;
                asic[0x7834] = 0;
                asic[0x7812] |= 1;
                resetRequested = true;
            }
        }
        if (resetRequested) {
            resetRequested = false;
#if FROND_BE300_POLL
            copyBusy = 0;
#endif
#if FROND_BE300_MODEL
            lineBusy = 0;
#endif
#if FROND_BE300_NAND_TIMING
            nandBusy = dmaBusy = readBusy = 0;
#endif
            units.resetCpu(cpu);
        }
    }
    uint32_t interruptLines{};
    enum Key { Ok = 2, Escape, Up, Down, Right, Left, Menu = 12, Power = 15 };
    void key(Key key, bool held) {
        unsigned bit = 1u << key;
        unsigned keys = load(&asic[0xa044], 2);
        store(&asic[0xa044], 2, held ? keys | bit : keys & ~bit);
        interrupt(1, (load(&asic[0xa044], 2) & load(&asic[0xa040], 2)) != 0);
    }

    void restart(MipsCpu& cpu, bool reset) {
        uint64_t pins{};
        units.read(0xf000144,2,pins);
#if FROND_BE300_POLL
        if (reset) copyBusy = 0;
#endif
#if FROND_BE300_MODEL
        if (reset) lineBusy = 0;
#endif
#if FROND_BE300_NAND_TIMING
        if (reset) nandBusy = dmaBusy = readBusy = 0;
#endif
        units.restart(cpu,reset);
        if (reset && dock) {
            uart = {};
            dock->stop(false);
            asic[0x8004] = 1;
            dockIrq();
        }
        for (unsigned pin : {2u, 10u, 11u, 12u}) units.gpio(pin,pins & (1u << pin));
    }

    // Hold Power for full initialisation or OK for Safe Mode until the guest samples it.
    void resetSwitch(MipsCpu& cpu) {
        resetRequested = false;
        restart(cpu, true);
        asic[0xa07a] &= ~4u;  // Arm the reset latch for the first kernel read.
        asic[0xa07c] |= 4;  // External reset, sampled by the kernel before the OK key.
        updateInterrupts();
    }
    bool wakePower(MipsCpu& cpu) {
        if (cpu.cp0.power != MipsCpu::Hibernate) return false;
        // The warm start checks the latched wake keys at A042 after the user releases Power.
        store(&asic[0xa042], 2, load(&asic[0xa044], 2));
        resetRequested = false;
        restart(cpu, false);
        asic[0xa07c] &= ~4u;
        updateInterrupts();
        return true;
    }

    // eeprom.dll clocks an I2C byte address followed by a repeated start for reads.
    struct Eeprom {
        uint8_t bytes[256]{}, address{}, shift{}, bits{};
        enum Phase { Idle, Device, Address, WriteData, ReadData } phase = Idle;
        bool scl = true, sda = true, output = true;
        void line(bool clock, bool high) {
            if (!clock) {
                if (scl && sda != high) {
                    phase = high ? Idle : Device;
                    bits = 0;
                    shift = 0;
                    output = true;
                }
                sda = high;
                return;
            }
            if (scl == high) return;
            scl = high;
            if (phase == Idle) return;
            if (!high) { output = true; return; }
            if (bits++ < 8) {
                if (phase == ReadData)
                    output = bytes[address] & (256 >> bits);
                else shift = (shift << 1) | sda;
                return;
            }
            output = false;
            switch (phase) {
                case Device:
                    if ((shift & 0xfe) != 0xa0) { phase = Idle; output = true; }
                    else phase = shift & 1 ? ReadData : Address;
                    break;
                case Address: address = shift; phase = WriteData; break;
                case WriteData: bytes[address++] = shift; break;
                case ReadData:
                    ++address;
                    output = sda;
                    if (sda) phase = Idle;
                    break;
                default: break;
            }
            bits = shift = 0;
        }
    } eeprom;
    void updateInterrupts() {
        unsigned pending = 0;
        for (unsigned bit = 0; bit < 16; ++bit)
            if ((asic[0x10 + 4*bit] & 12) == 12) pending |= interruptLines & (1u << bit);
        store(&asic[4], 4, pending);
        units.gpio(0, (asic[8] & 1) && pending);
    }
    void interrupt(unsigned bit, bool active) {
        if (bit >= 16) return;
        if (active) interruptLines |= 1u << bit;
        else interruptLines &= ~(1u << bit);
        updateInterrupts();
    }
    uint16_t pixel(unsigned x, unsigned y) const {
        return x < 240 && y < 320 && (asic[0xc2c] & 1)
            ? load(&asic[frame + 512*y + 2*x], 2) : 0;
    }

#if FROND_BE300_POLL
    // Probe only. Pixels move immediately, the busy interval is local to this run.
    unsigned copyPixelClocks{};
    uint64_t copyBusy{};
    uint64_t pollClocks(uint32_t pa) const override {
        return pa == 0x0a000234 && !load(&asic[0x234], 4) ? copyBusy : 0;
    }
#endif
#if FROND_BE300_MODEL
    // PClocks per pixel of the whole rectangle, and per pixel sent by the RAM
    // to display DMA. The pixels still move at once and a save doesn't keep
    // the time left.
    unsigned fillPixelClocks{}, glyphPixelClocks{}, linePixelClocks{};
    uint64_t lineBusy{};
    unsigned writeStall(uint32_t pa, unsigned bytes) const override {
        if (pa < 0x0a000000 || uint64_t(pa) + bytes > 0x0a000000 + asic.size()) return 0;
        return costs.portWrite * (((pa & 3) + bytes + 3) / 4);
    }
#endif
    void draw() {
        auto reg = [&](unsigned i) { return unsigned(load(&asic[0x200 + i], 2)); };
        unsigned mode = reg(0), w = reg(8), h = reg(12);
        unsigned dst = reg(16) | reg(20) << 16, src = reg(24) | reg(28) << 16;
        int dx = mode & 0x400 ? -2 : 2, dy = mode & 0x800 ? -512 : 512;
        asic[0x234] = 0;
        if (!w || w > 256 || !h || h > 2048) return;
#if FROND_BE300_POLL
        if ((mode & 3) == 1) copyBusy = uint64_t(copyPixelClocks) * w * h;
#endif
#if FROND_BE300_MODEL
        if ((mode & 3) == 0) copyBusy = uint64_t(fillPixelClocks) * w * h;
        if ((mode & 3) == 2) copyBusy = uint64_t(glyphPixelClocks) * w * h;
#endif
        const unsigned bytes = 2*w, left = dx < 0 ? bytes - 2 : 0;
        uint8_t fill[512];
        if ((mode & 3) == 0) {
            unsigned colour = reg(4);
            for (unsigned i = 0; i < bytes; i += 2) store(fill+i, 2, colour);
        }
        for (unsigned y = 0; y < h; ++y) {
            // Keep row order. Overlapping pixels can read an earlier write on the same row.
            unsigned dest = (dst & 0xfffff) + y*dy - left;
            if (dest <= 0x100000 - bytes) {
                if ((mode & 3) == 0) {
                    std::memcpy(&asic[frame+dest], fill, bytes);
                    continue;
                }
                unsigned source = (src & 0xfffff) + y*dy - left;
                if ((mode & 3) == 1 && source <= 0x100000 - bytes &&
                    (source + bytes <= dest || dest + bytes <= source)) {
                    std::memcpy(&asic[frame+dest], &asic[frame+source], bytes);
                    continue;
                }
            }
            for (unsigned x = 0; x < w; ++x) {
                unsigned delta = y*dy + x*dx;
                unsigned d = (dst & 0xfffff) + delta, s = (src & 0xfffff) + delta;
                if (d >= 0xfffff) continue;
                unsigned colour = reg(4);
                switch (mode & 3) {
                    case 0: break;
                    case 1:
                        if (s >= 0xfffff) continue;
                        colour = load(&asic[frame+s], 2);
                        break;
                    case 2: {
                        // The driver stages glyph rows in the padding after pixel 239.
                        unsigned bit = x + (reg(40) & 7);
                        unsigned offset = frame + 512*y + 480 + bit/8;
                        if (bit >= 32*8 || offset >= asic.size()) continue;
                        if (!(asic[offset] & (128 >> (bit&7)))) continue;
                        break;
                    }
                    default: return;
                }
                store(&asic[frame+d], 2, colour);
            }
        }
    }
    unsigned symbols{};
    uint64_t parity{};

    void result(uint64_t bits) {
        for (unsigned i = 0; i < 4; ++i)
            store(&asic[0xa4a0 + i * 4], 4, (bits >> (16 * i)) & 65535);
    }

    void transfer(uint8_t* p, unsigned n, bool program) {
        if (column > 528 || n > 528 - column) {
            if (!program) std::memset(p, 255, n);
            return;
        }
        if (program) std::memcpy(buffer + column, p, n);
        else std::memcpy(p, buffer + column, n);
        column += n;
        if (column == 520 && asic[0xa464] == 7) {
            be300Image::encode(buffer);
            result(load(buffer + 520, 8));
        }
    }

    void dma() {
        const unsigned offset = load(&asic[0x1cdc], 4);
        const unsigned n = load(&asic[0x1cd8], 4);
        bool valid = offset <= ram.size() && n <= ram.size() - offset &&
                     column <= 528 && n <= 528 - column;
#if FROND_BE300_NAND_TIMING
        if (timeNand && valid && n && !(asic[0x1cd4] & 1)) {
            uint64_t ns = uint64_t(n) * nandByteNs;
            dmaBusy = readBusy + ns / 1000000000 * units.hz +
                (ns % 1000000000 * units.hz + 999999999) / 1000000000;
        }
#endif
        if (valid) transfer(ram.data() + offset, n, asic[0x1cd4] & 1);
        asic[0x1cd0] = 0;
        asic[0x1cf4] = valid ? 1 : 2;
    }

    // Fast can group NAND commands and parity, DMA setup and passive ASIC
    // registers. The DMA trigger at 0x1cd0 can change RAM during dispatch.
    static bool quietWord(MipsBus& bus, unsigned pa) {
#if FROND_BE300_NAND_TIMING || FROND_BE300_READS
        (void)bus;
        (void)pa;
        return false;
#else
        unsigned a = pa - 0x0a000000u;
        if (a >= 0x10000 || (a & 3)) return false;
        if ((a >= 0xa400 && a <= 0xa4c0) || (a >= 0x1cc0 && a <= 0x1cf4 && a != 0x1cd0) ||
            a == 0x1120 || a == 0x112c || a == 0x1134 || a == 0x1b20 || a == 0x1b10 || a == 0x1b50)
            return static_cast<Be300Board&>(bus).batchSilent;
        return false;
#endif
    }
    // NAND data transfers advance the buffer without changing RAM,
    // timers or IRQs. Keep the normal transfer and parity updates.
    static bool quietRead(MipsBus& bus, unsigned pa, unsigned n, uint64_t& value) {
        // VR timer period, masks and control stay fixed until written.
        // Leave the live counters and pending interrupts to single steps.
        if (n == 2 && (pa == 0x0f000118 || pa == 0x0f00008c ||
                       pa == 0x0f000046 || pa == 0x0f0000a6) &&
            static_cast<Be300Board&>(bus).batchSilent) return bus.read(pa, n, value);
        if (n == 4 && quietWord(bus, pa)) return bus.read(pa, n, value);
        return pa == 0x0a00b000 && (n == 1 || n == 2 || n == 4) && bus.read(pa, n, value);
    }
    static bool quietWrite(MipsBus& bus, unsigned pa, unsigned n, uint64_t value) {
        return pa - 0x0a00b000u <= 1 && n == 1 && bus.write(pa, n, value);
    }

    // Drawing completes on the command write and only touches ASIC memory.
    static bool quietMappedRead(MipsBus& bus, unsigned pa, unsigned n, uint64_t& value) {
#if FROND_BE300_POLL
        if (pa == 0x0a000234 && static_cast<Be300Board&>(bus).copyBusy) return false;
#endif
        return n == 4 && (pa == 0x0a000230 || pa == 0x0a000234 || quietWord(bus, pa)) && bus.read(pa, n, value);
    }
    static bool canWriteGlyph(MipsBus&, unsigned pa) {
        return !(pa & 1) && pa - (0x0a000000u + frame) < 0x100000 && (pa & 511) >= 480;
    }
    static bool quietGraphicsWrite(MipsBus& bus, unsigned pa, unsigned n, uint64_t value) {
#if FROND_BE300_POLL
        // Start a timed command at an instruction boundary.
        if (pa == 0x0a000234 && static_cast<Be300Board&>(bus).copyPixelClocks) return false;
#endif
#if FROND_BE300_MODEL
        if (pa == 0x0a000234) return false;
#endif
        bool reg = n == 4 && !(pa & 3) && pa - 0x0a000200u <= 0x34;
        bool glyph = n == 2 && canWriteGlyph(bus, pa);
        return (reg || glyph) && bus.write(pa, n, value);
    }
    static bool quietNandPair(MipsBus& bus, unsigned pa, uint8_t low, uint8_t high) {
        if (pa != 0x0a00b000) return false;
        bus.write(pa, 1, low);
        bus.write(pa+1, 1, high);
        return true;
    }
    static bool quietDispatchWrite(MipsBus& bus, unsigned pa, unsigned n, uint64_t value) {
        if (n == 4 && quietWord(bus, pa)) return bus.write(pa, n, value);
        return n == 1 ? quietWrite(bus, pa, n, value) : quietGraphicsWrite(bus, pa, n, value);
    }

#if FROND_BE300_SDRAM
#if FROND_BE300_READS
    bool ramReadTiming{}, ioReadTiming{};
    unsigned readStall(uint32_t pa, unsigned bytes) const override {
        // Stock 32-bit bus, two PClocks per VTClock. Count the last word touched.
        unsigned extra = ((pa & 3) + bytes - 1) / 4;
        if (ramReadTiming && uint64_t(pa) + bytes <= ram.size())
            return 2 * (2 + 2 + extra);  // TRCD and CAS, consecutive SDRAM beats.
        if (ioReadTiming && pa >= 0x0a000000 && uint64_t(pa) + bytes <= 0x0a000000 + asic.size())
            // IO0SPEEDREG 0x1242. Assume IORDY, overlap the final two hold clocks.
            return 2 * (3 + 3 + 5 + 13 * extra);
        return 0;
    }
#endif
    FillCost fillCost() const override {
        return [](const MipsBus& bus, Access kind, uint32_t pa, unsigned bytes, uint32_t config) {
            if (uint64_t(pa) + bytes > static_cast<const Be300Board&>(bus).ram.size()) return 0u;
            // Stock SDRAMCNTREG 0x2642 and SDRAMMODEREG 0x29. Two PClocks per VTClock.
            // Assume a 32-bit bus, consecutive beats and the requested instruction first.
            bool streaming = kind == Fetch && !(config >> 31);
            unsigned beats = streaming ? 1 : bytes / 4;
#if FROND_BE300_MODEL
            // The fitted costs cover a streamed fetch and a 16-byte data line.
            auto& x = bus.costs;
            return kind == Fetch ? x.fetchLine + 2 * (beats - 1) : x.dataLine + 2 * (beats - 4);
#else
            return 2 * (2 + 2 + beats - 1);  // ACT to READ, CAS, remaining beats.
#endif
        };
    }
#endif
    FlatRam flatRam() override { return {ram.data(), unsigned(ram.size()), true}; }
    const uint8_t* direct(uint32_t a, unsigned n) const override {
        return uint64_t(a) + n <= ram.size() ? ram.data() + a : nullptr;
    }

    bool read(uint32_t a, unsigned n, uint64_t& v) override {
        // Empty expansion ROM and debug board sockets.
        if (a == 0x1e000000 || a - 0xc000120u < 0x410) { v = 0; return true; }
        if (a < ram.size() && n <= ram.size() - a) v = load(&ram[a], n);
        else if (a - 0x1fc00000u <= sizeof rom - n) v = load(rom + (a - 0x1fc00000u), n);
        else if (a - 0xa000000 <= asic.size() - n) {
            a -= 0xa000000;
            if (dock && asic[0x8010] == 12 && a == 0x14cc && setupIndex < 8) {
                uint8_t setup[8]{0x21,0x22,lineState};
                v = setup[setupIndex++];
                if (setupIndex == 8) { asic[0x1468] &= ~1u; usbIrq(); }
                return true;
            }
            if (dock && asic[0x8010] == 12 && a == 0x14d4 && asic[0x14d8] && asic[0x14d8] <= 64) {
                v = usbFifo[0];
                memmove(usbFifo,usbFifo+1,--asic[0x14d8]);
                if (!asic[0x14d8]) {
                    asic[0x1454] &= ~8u;
                    asic[0x1468] &= ~4u;
                    usbIrq();
                }
                return true;
            }
            if (dock && asic[0x8010] == 8 && a >= 0x8680 && a < 0x86a0) {
                v = uart.io(*dock,(a-0x8680)/4,false,0);
                dockIrq();
                return true;
            }
            if (a >= 0xc000 && (a < 0xe000 || (cf.camera.inserted && a < 0xe42e)) && cf.occupied()) {
                v = cf.access(a,n,false,0,asic[0xa000] & 1);
                cfIrq();
            } else if (a == 0xb000) {
                uint8_t data[8]{};
                transfer(data, n, false);
                v = load(data, n);
            } else if (a == 0xa420 && command == 0x70) v = status;
            else v = load(&asic[a], n);
#if FROND_BE300_POLL
            if (a == 0x234 && copyBusy) v |= 1;
#endif
#if FROND_BE300_MODEL
            if (a == 0xa00 && lineBusy) v |= 1;
#endif
#if FROND_BE300_NAND_TIMING
            if (a == 0xa440 && nandBusy) v &= ~1ull;
            if (a == 0x1cd0 && dmaBusy) v |= 1;
#endif
            if (a == 0x300) v = (v & ~0x3c00u) | (down ? 0x2000 : (v & 2) ? 0x1000 : 0x400);
            if (a == 0xa008 && (cf.camera.irq || (cf.link && cf.link->irq()))) v &= ~uint64_t(1);
            if (a == 0x1b10) v |= 0x40;  // No PC Card jacket (nk 8007b134)
            if (a == 0xa1a4) v = eeprom.output;
        } else return units.read(a, n, v);
        return true;
    }
    bool write(uint32_t a, unsigned n, uint64_t v) override {
        if (a - 0xc000120u < 0x410) return true;
        if (a < ram.size() && n <= ram.size() - a) store(&ram[a], n, v);
        else if (a - 0xa000000 <= asic.size() - n) {
            a -= 0xa000000;
            if (dock && asic[0x8010] == 8 && a >= 0x8680 && a < 0x86a0) {
                uart.io(*dock,(a-0x8680)/4,true,v);
                dockIrq();
                return true;
            }
            if (a == 0x8004 && (dock || socketEvent)) {
                if (v & 1) socketEvent = false;
                asic[a] &= ~v;
                if (n >= 2) asic[a+1] = v >> 8;
                dockIrq();
                return true;
            }
            if (a >= 0xc000 && (a < 0xe000 || (cf.camera.inserted && a < 0xe42e)) && cf.occupied()) {
                cf.access(a,n,true,v,asic[0xa000] & 1);
                cfIrq();
                return true;
            }
            if (a == 0xa034 && bool(v & 4) == cf.occupied()) {
                asic[0xa03c] &= ~2u;
                cfIrq();
                v &= ~4u;
            }
            if (a == 0xa03c || a == 0xa008) return true;
            if (a == 0x3c0 && (v & 0xf000) == 0xd000) doubleRate = v & 128;
            if (a == 0x8a0 && (!(v & 1) || !(asic[a] & 1)))
                dmaBank = dmaOffset = audioPhase = 0;
            if ((a == 0x8c8 || a == 0x8cc) && (v & 0x11)) {
                asic[0x8a8] = 0;
                interrupt(8,false);
            }
            if (a == 0x9a0 && !(v & 1)) buzzerPhase = 0;
            powerWrite(a, v);
            if (a == 0x304) {
                asic[a] &= ~v;
                if (n > 1) asic[a+1] = v >> 8;
                inputIrq();
                return true;
            }
            // cedmbltin acknowledges the watchdog reset latch at startup.
            if (a == 0x7810 && n == 4)
                v = (v & ~0x10000u) | (load(&asic[a], 4) & ~v & 0x10000u);
            if (a == 0x1cf4) asic[a] &= ~v;
            else store(&asic[a], n, v);
            // usb.dll clears the EP1 event after the cable has been removed.
            if (a >= 0x147c && a <= 0x1484) asic[a-24] &= v;
            if (dock && asic[0x8010] == 12 && a >= 0x1300 && a < 0x1500) {
                if (a == 0x1490) {
                    if (v & 1) asic[0x146c] |= 8;
                    if (v & 4) asic[0x1454] |= 16;
                    if (v & 16) asic[0x1324] |= 8;
                    asic[a] = 0;
                }
                if (a == 0x1328) asic[0x1324] &= ~v;
                if (a == 0x132c) asic[0x1324] &= v;
                if (a == 0x130c && (v & 1) && (asic[0x1310]&1)) {
                    unsigned offset = load(&asic[0x1320],4) & 0x1fffffff;
                    unsigned size = asic[0x131c];
                    if (size <= 64 && offset <= ram.size()-size) {
                        for (unsigned i=0;i<size;++i) dock->byte(ram[offset+i],true);
                        asic[0x1454] |= 16;  // EP1 packet sent, let usb.dll queue the next one.
                        asic[0x1324] |= 2;
                    }
                    asic[0x130c] = 0;
                }
                usbIrq();
            }
            if (a == 0xa19c || a == 0xa1a0) eeprom.line(a == 0xa19c, v & 1);
            if (a == 0xa040) interrupt(1, load(&asic[0xa044], 2) & v);
            if (a == 8 || (a >= 0x10 && a < 0x50)) updateInterrupts();
            if (a == 0xa0c8 && (asic[0xa0c4] & 4) && v == 10) resetRequested = true;
            if (a == 0xa0c0) asic[0xa0c1] = 0x71;
            if (a == 0x300 && (v & 0x1e) == 10) {
                asic[0x304] |= 0x40;
                inputIrq();
            }
            if (a == 0x300) asic[a] &= ~1u;  // Touch reset completes.
            if (a == 0xa00 && (v & 1)) {
                unsigned src = load(&asic[0xa10],4) & 0x1fffffff;
                unsigned dst = load(&asic[0xa14],4);
                uint64_t size = load(&asic[0xa08],4)*4;
                if (src+size <= ram.size() && dst+size <= asic.size()-frame)
                    std::memcpy(asic.data()+frame+dst, ram.data()+src, size);
                asic[a] = 0;
#if FROND_BE300_MODEL
                lineBusy = size / 2 * linePixelClocks;
#endif
            }
            if (a == 0x234 && (v & 1)) draw();
            if (a == 0xa420) latch(v);
            if (a == 0xa464 && v == 1) {
                symbols = 0;
                parity = 0;
            }
            // The reader feeds the six parity symbols high first after the spare.
            if (a == 0xa468 && symbols < 6) {
                ++symbols;
                parity = (parity << 10) | (v & 1023);
                if (symbols == 6) {
                    auto bits = be300Image::remainder(buffer, parity);
                    result(bits);
                    asic[0xa4c0] = (asic[0xa4c0] & ~1u) | (bits != 0);
                }
            }
            if (a >= 0xb000 && a < 0xb004) transfer(&asic[a], n, true);
            if (a == 0x1cd0 && (v & 1)) dma();
        } else return units.write(a, n, v);
        return true;
    }
};
