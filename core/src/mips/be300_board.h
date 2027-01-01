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
    // EP1 is empty after a full poll interval. usb.dll acknowledges the old event just after its command.
    void usbSent() {
        asic[0x1454] |= 16;
        dockClocks = 0;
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
        asic[0xa03c] = (asic[0xa03c] & 2) | (cf.link ? cf.link->irq() : cf.camera.inserted ? cf.camera.irq : !cf.busy() && cf.ata.Irq());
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

    // Two PClocks per bus clock. Uncached RAM waits include bus turnaround,
    // estimated from FrondBench word transfers on a BE-300. Later words
    // use a single bus clock. ASIC waits use the stock IO0SPEEDREG settings.
    static constexpr Costs stalls{
        16 << 20, 0x0a000000, 0x300000,
        36, 36, 12,  // Instruction and data refills, write-back
        30, 2,       // Uncached RAM reads
        22, 26, 50,  // ASIC reads and writes
        40, 0, 16,   // TLB refill, multiply, uncached RAM store
        4, 5,        // Changes and replacements in mapped pointer chains
        6,           // Index invalidation, estimated from single and bulk page commits
        40,          // General exception entry, estimated as for a TLB refill
        true, true}; // Jumps between mapped and direct segments, subword store overlap
    // Data moves on the command and only the busy bits wait. Drawing and the RAM to
    // display DMA are fitted, in PClocks per pixel of the whole rectangle. The NAND
    // times are estimates from the Samsung K9F2808U0B datasheet, not measurements.
    struct Times {
        unsigned fill = 6, copy = 11, glyph = 29, line = 21;
        unsigned programUs = 200, eraseUs = 2000, readUs = 10, byteNs = 50;
        unsigned resetUs = 5, resetProgramUs = 10, resetEraseUs = 500;
    } times;
    // PClocks left, always under a second. A page read only delays the DMA that follows it.
    uint64_t drawBusy{}, lineBusy{}, nandBusy{}, dmaBusy{}, readBusy{};
    void clearBusy() {
        drawBusy = lineBusy = nandBusy = dmaBusy = readBusy = 0;
        if (cf.program) {
            cf.program = 0;
            cfIrq();
        }
    }
    // The drivers wait before each command. One that comes early runs after the work
    // still pending, and the cap keeps a guest that never waits inside the saved range.
    uint64_t queued(uint64_t busy, uint64_t clocks) const {
        return std::min<uint64_t>(busy + clocks, units.hz - 1);
    }
    void spend(uint64_t clocks) {
        if (auto busy = cf.busy()) {
            cf.program -= std::min(busy, clocks);
            if (!cf.program) cfIrq();
        }
        for (auto busy : {&drawBusy, &lineBusy, &nandBusy, &dmaBusy, &readBusy})
            *busy -= std::min(*busy, clocks);
    }
    // Pending work goes on while the CPU hibernates and only the RTC counts.
    void forwardTicks(uint64_t ticks) {
        units.forwardTicks(ticks);
        spend(std::min<uint64_t>(ticks, 32768) * units.hz / 32768);
    }
    bool wakeAlarm(MipsCpu& cpu) {
        auto ticks = units.alarmTicks();
        if (!units.wakeAlarm(cpu)) return false;
        spend(std::min<uint64_t>(ticks, 32768) * units.hz / 32768);
        return true;
    }
    uint64_t nandClocks(unsigned us) const {
        return (uint64_t(us) * units.hz + 999999) / 1000000;
    }
    uint64_t pollClocks(uint32_t pa) const override {
        if (pa == 0x0a000234 && !load(&asic[0x234], 4)) return drawBusy;
        if (pa == 0x0a00a440 && load(&asic[0xa440], 4) == 1) return nandBusy;
        if (pa == 0x0a001cd0 && !load(&asic[0x1cd0], 4)) return dmaBusy;
        return 0;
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
        costs = &stalls;
    }

    static uint64_t load(const uint8_t* p, unsigned n) {
        uint64_t v = 0;
        while (n) v = v * 256 + p[--n];
        return v;
    }
    static void store(uint8_t* p, unsigned n, uint64_t v) {
        while (n--) { *p++ = v; v >>= 8; }
    }

    void latch(uint8_t byte) {
        if (asic[0xa414] == 3) {
            if (raw.size() == 528 * 32768) {
                auto p = raw.data() + page * 528;
                if (byte == 0x10 && command == 0x80 && addressBytes == 3) {
                    nandBusy = queued(nandBusy, nandClocks(times.programUs));
                    for (unsigned i = 0; i < 528; ++i) p[i] &= buffer[i];
                }
                if (byte == 0xd0 && command == 0x60 && addressBytes == 2) {
                    nandBusy = queued(nandBusy, nandClocks(times.eraseUs));
                    std::memset(raw.data() + (page & ~31u) * 528, 255, 32 * 528);
                }
                // A reset cuts the wait to the datasheet's 5, 10 or 500 us maximum. Only
                // an erase has more than a program left. A second reset does nothing.
                if (byte == 0xff && command != 0xff) {
                    auto left = nandClocks(!nandBusy ? times.resetUs : nandBusy > nandClocks(times.programUs)
                        ? times.resetEraseUs : times.resetProgramUs);
                    nandBusy = nandBusy ? std::min(nandBusy, left) : left;
                    readBusy = 0;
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
                readBusy = command == 0 || command == 1 || command == 0x50 ? nandClocks(times.readUs) : 0;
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
        if (drawBusy | lineBusy | nandBusy | dmaBusy)
            for (auto busy : {drawBusy, lineBusy, nandBusy, dmaBusy})
                if (busy) end = std::min(end, busy);
        if (auto busy = cf.busy()) end = std::min(end, busy);
        if (watchdog) end = std::min(end, watchdog);
        if (down) {
            unsigned period = units.hz * 9 / 200;
            if (scan >= period) return 0;
            end = std::min<uint64_t>(end, period - scan);
        }
        return std::min<uint64_t>(end - 1, units.clockBudget(cpu, batchSilent));
    }
    bool quiet(const MipsCpu& cpu, unsigned clocks) const {
        for (auto busy : {drawBusy, lineBusy, nandBusy, dmaBusy, cf.busy()})
            if (busy && clocks >= busy) return false;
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
            if (auto busy = cf.busy()) clocksToTick = std::min<uint64_t>(clocksToTick, (busy + 15) / 16);
            // The BE-300 divider is two after the alarm wake, 16 PClocks per MasterOut tick.
            unsigned wait = clocksToTick ? clocksToTick * 16 : 16;
            cpu.cost.cycles += wait;
            units.advance(cpu, wait);
            clocks += wait;
            sample(wait);
        }
        if (drawBusy | lineBusy | nandBusy | dmaBusy | readBusy | cf.program) spend(clocks);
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
            clearBusy();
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
        if (reset) clearBusy();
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

    void draw() {
        auto reg = [&](unsigned i) { return unsigned(load(&asic[0x200 + i], 2)); };
        unsigned mode = reg(0), w = reg(8), h = reg(12);
        unsigned dst = reg(16) | reg(20) << 16, src = reg(24) | reg(28) << 16;
        int dx = mode & 0x400 ? -2 : 2, dy = mode & 0x800 ? -512 : 512;
        asic[0x234] = 0;
        if (!w || w > 256 || !h || h > 2048) return;
        const unsigned rates[] = {times.fill, times.copy, times.glyph, 0};
        // Estimate the setup time left after CPU overhead on small fills and copies.
        // Large fills take another bus clock per 16 pixels.
        const unsigned rate = rates[mode & 3], pixels = w * h;
        if (rate) {
            const unsigned burst = (mode & 3) == 0 ? pixels / 16 * 2 : 0;
            drawBusy = queued(drawBusy, 600 + uint64_t(rate) * pixels + burst);
        }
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
        // At most one page, so the product fits.
        if (valid && n && !(asic[0x1cd4] & 1))
            dmaBusy = queued(std::max(dmaBusy, readBusy), (uint64_t(n) * times.byteNs * units.hz + 999999999) / 1000000000);
        if (valid) transfer(ram.data() + offset, n, asic[0x1cd4] & 1);
        asic[0x1cd0] = 0;
        asic[0x1cf4] = valid ? 1 : 2;
    }

    // Fast can group NAND commands and parity, DMA setup and passive ASIC
    // registers. The DMA trigger at 0x1cd0 can change RAM during dispatch.
    static bool quietWord(MipsBus& bus, unsigned pa) {
        unsigned a = pa - 0x0a000000u;
        if (a >= 0x10000 || (a & 3)) return false;
        if ((a >= 0xa400 && a <= 0xa4c0) || (a >= 0x1cc0 && a <= 0x1cf4 && a != 0x1cd0) ||
            a == 0x1120 || a == 0x112c || a == 0x1134 || a == 0x1b20 || a == 0x1b10 || a == 0x1b50)
            return static_cast<Be300Board&>(bus).batchSilent;
        return false;
    }
    // A program, erase, reset or page read changes a wait on this latch write.
    bool startsNand(uint8_t value) const {
        return asic[0xa414] == 3 ? value == 0x10 || value == 0xd0 || value == 0xff : asic[0xa414] == 6 && addressBytes == 2;
    }
    // Display memory the CPU reads and writes like RAM. Drawing commands finish at once.
    static uint8_t* picture(MipsBus& bus, unsigned pa, unsigned n) {
        pa -= 0x0a000000u + frame;
        return pa <= 0x100000 - n ? static_cast<Be300Board&>(bus).asic.data() + frame + pa : nullptr;
    }
    // NAND data transfers advance the buffer without changing RAM,
    // timers or IRQs. Keep the normal transfer and parity updates.
    static bool quietRead(MipsBus& bus, unsigned pa, unsigned n, uint64_t& value) {
        if (auto p = picture(bus, pa, n)) return value = load(p, n), true;
        // VR timer period, masks and control stay fixed until written.
        // Leave the live counters and pending interrupts to single steps.
        if (n == 2 && (pa == 0x0f000118 || pa == 0x0f00008c ||
                       pa == 0x0f000046 || pa == 0x0f0000a6) &&
            static_cast<Be300Board&>(bus).batchSilent) return bus.read(pa, n, value);
        // Leave a busy status to the runner's poll shortcuts.
        if (pa == 0x0a00a440 && static_cast<Be300Board&>(bus).nandBusy) return false;
        if (n == 4 && quietWord(bus, pa)) return bus.read(pa, n, value);
        return pa == 0x0a00b000 && (n == 1 || n == 2 || n == 4) && bus.read(pa, n, value);
    }
    static bool quietWrite(MipsBus& bus, unsigned pa, unsigned n, uint64_t value) {
        return pa - 0x0a00b000u <= 1 && n == 1 && bus.write(pa, n, value);
    }

    // Drawing only touches ASIC memory.
    static bool quietMappedRead(MipsBus& bus, unsigned pa, unsigned n, uint64_t& value) {
        if (auto p = picture(bus, pa, n)) return value = load(p, n), true;
        auto& b = static_cast<Be300Board&>(bus);
        if ((pa == 0x0a000234 && b.drawBusy) || (pa == 0x0a00a440 && b.nandBusy)) return false;
        return n == 4 && (pa == 0x0a000230 || pa == 0x0a000234 || quietWord(bus, pa)) && bus.read(pa, n, value);
    }
    static bool canWriteGlyph(MipsBus&, unsigned pa) {
        return !(pa & 1) && pa - (0x0a000000u + frame) < 0x100000 && (pa & 511) >= 480;
    }
    static bool quietGraphicsWrite(MipsBus& bus, unsigned pa, unsigned n, uint64_t value) {
        // The command at 0x234 starts its wait at an instruction boundary.
        bool reg = n == 4 && !(pa & 3) && pa - 0x0a000200u < 0x34;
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
        if (auto p = picture(bus, pa, n)) return store(p, n, value), true;
        if (n == 4 && quietWord(bus, pa))
            return !(pa == 0x0a00a420 && static_cast<Be300Board&>(bus).startsNand(value)) && bus.write(pa, n, value);
        return n == 1 ? quietWrite(bus, pa, n, value) : quietGraphicsWrite(bus, pa, n, value);
    }

    unsigned waitCycles(Access, uint32_t pa, unsigned bytes) override {
        // CF reads on a BE-300 take about 150 us extra per sector. Spread this
        // over the PIO transfers in either direction, on top of the ASIC waits.
        if (pa - 0x0a00c000u >= 0x1000 || bytes > 8 || !cf.bus.sectors || !(asic[0xa000] & 1)) return 0;
        unsigned reg = Be300Cf::ataRegister(pa - 0x0a000000);
        return reg == 0 || reg == 8 || reg == 9 ? 48 * bytes : 0;
    }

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
                v = cf.access(a,n,false,0,asic[0xa000] & 1,units.hz);
                cfIrq();
            } else if (a == 0xb000) {
                uint8_t data[8]{};
                transfer(data, n, false);
                v = load(data, n);
            } else if (a == 0xa420 && command == 0x70) v = nandBusy ? status & ~0x40u : status;
            else v = load(&asic[a], n);
            if ((a == 0x234 && drawBusy) || (a == 0xa00 && lineBusy) || (a == 0x1cd0 && dmaBusy)) v |= 1;
            if (a == 0xa440 && nandBusy) v &= ~1ull;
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
                cf.access(a,n,true,v,asic[0xa000] & 1,units.hz);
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
            if (a == 0xa000 && !(v & 1) && cf.program) {
                cf.ata = {};
                cf.program = 0;
                cfIrq();
            }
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
                    if (v & 4) usbSent();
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
                        usbSent();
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
            // Bits 1 and 2 start the two conversions with the converter on in bit 3. gwes uses 2.
            if (a == 0x300 && ((v & 0x1e) == 10 || (v & 0x1e) == 12)) {
                asic[0x304] |= 0x40;
                inputIrq();
            }
            if (a == 0x300) asic[a] &= ~1u;  // Touch reset completes.
            if (a == 0xa00 && (v & 1)) {
                unsigned src = load(&asic[0xa10],4) & 0x1fffffff;
                unsigned dst = load(&asic[0xa14],4);
                uint64_t size = load(&asic[0xa08],4)*4;
                if (src+size <= ram.size() && dst+size <= asic.size()-frame) {
                    std::memcpy(asic.data()+frame+dst, ram.data()+src, size);
                    lineBusy = queued(lineBusy, size / 2 * times.line);
                }
                asic[a] = 0;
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
