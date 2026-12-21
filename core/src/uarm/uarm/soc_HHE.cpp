#include "soc_HHE.h"

#include "savestate/savestateAll.h"

#include <type_traits>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "CsrBcspRadio.h"
#include "HostUartPort.h"
#include "RAM.h"
#include "audio_queue.h"
#include "h4350_doc.h"
#include "Des.h"
#include "hhe_dsp_capture.h"
#include "hhe_dsp_aac.h"
#include "hhe_ifx_radio.h"
#include "hhe_bcm_cf.h"
#include "hhe_prism_cf.h"
#include "keys.h"
#include "mem.h"
#include "mmiodev_DiskOnChip.h"
#include "hhe_vz90_cf.h"
#include "MemoryStickCard.h"
#include "MemoryStickProCard.h"
#include "memory_buffer.h"

#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "../../../../vendor/minimp3/minimp3.h"

namespace {
constexpr uint64_t secondNs = 1000000000;
constexpr uint32_t timerHz = 1280000;
constexpr uint32_t watchdogHz = 32768;
constexpr uint32_t watchdogResetEnable = 0x10, watchdogRun = 1, watchdogLoad = 1u << 31;
constexpr uint32_t uartClock = 14745600;
constexpr uint32_t uartEnable = 1, uartSir = 2, uartLoopback = 0x80, uartTxEnable = 0x100, uartRxEnable = 0x200;
constexpr uint32_t uartRtsEnable = 0x4000, uartCtsEnable = 0x8000;
constexpr unsigned uartFifoTrigger[] = {2, 4, 8, 12, 14, 8, 8, 8};
constexpr uint32_t timerRun = 0x20, timerCompareEnable = 0x100;
constexpr unsigned irqTimer = 0, irqRtc = 4, irqUsb = 7, irqI2c = 11, irqPen = 12, irqKeys = 13, irqJog = 14;
constexpr unsigned irqExternal = 15, irqAudio = 17, irqDsp = 18, irqGe = 19, irqLcd = 20, irqCamera = 21, irqUart = 24;
constexpr unsigned externalFirst = 43, keyboardLine = 6, powerKeyLine = 28, voiceKeyLine = 29;
constexpr unsigned cameraControl = 2, cameraPixels = 3, cameraAddress = 4;
constexpr uint32_t cameraBusy = 0x04, cameraDone = 0x08, cameraMissed = 0x10, cameraStart = 0x100;
constexpr uint64_t cameraPeriodNs = secondNs / 30;
constexpr uint32_t uartGate = 1u << 8;
constexpr uint32_t cfAttribute = 0x80186000, cfCommon = 0x80186800, cfIo = 0x80187000, cfSlotBase = 0x80189000;
constexpr uint32_t bcmCfAttribute = 0x80184000, bcmCfCommon = 0x80184800, bcmCfIo = 0x80185000;
constexpr unsigned cfStatus = 0x10 / 4, cfChanges = 0x14 / 4, cfControl = 0x24 / 4, cfPower = 0x28 / 4;
constexpr unsigned cfIrqLine = 64 - externalFirst, vz90RemoteLine = 52 - externalFirst;
constexpr uint8_t cfOutputEnable = 0x80, cfReset = 0x10, cfPowerEnable = 0x02;
constexpr unsigned bcmCfPower = 0x2c / 4;
constexpr uint8_t bcmCfPowerEnable = 0x01;
constexpr unsigned bluetoothUart = 1, th55BluetoothWakeLine = 5;
constexpr uint32_t th55BluetoothIo = cfSlotBase + 0x28;
constexpr uint32_t bluetoothReset = 1u << 17;
constexpr uint32_t bluetoothPllMode = 0x2901;
constexpr uint32_t toneGate = 1u << 15, toneHz = 160000, queueHz = 44100;
constexpr uint32_t audioRun = 0x0100, audioIrqEnable = 0x8000, audioDone = 3;
constexpr unsigned audioControl = (0xe0 - 0xc0) / 4, audioLength = (0xec - 0xc0) / 4;

constexpr uint32_t usbStart = 1u << 16, usbOutReady = 1u << 17, usbSetupReady = 1u << 18;
constexpr uint32_t usbStall = 1u << 19, usbReset = 1u << 8, usbConfiguration = 1u << 16;
constexpr uint32_t usbDmaInFifo = 0x800b0114, usbDmaOutFifo = 0x800b0214;
constexpr unsigned usbEpCommand = 0, usbEpStatus = 1;
// Word 3 is scratch state for the bulk packet latch or PIO cursor.
constexpr unsigned usbBulkState = 3, usbBulkFifo = 5, usbBulkWords = 16;
constexpr unsigned usbDmaIn = 5, usbDmaOut = 6;

struct IoWindow {
    uint32_t base, size;
};

constexpr IoWindow ioWindows[] = {
    {HheSoc::ioBase, HheSoc::sramBase - HheSoc::ioBase},
    {HheSoc::sramBase + HheSoc::sramSize, HheSoc::docBase - HheSoc::sramBase - HheSoc::sramSize},
    {HheSoc::docBase + H4350Doc::windowBytes, 0x80280000 - HheSoc::docBase - H4350Doc::windowBytes},
    {0x90000000, 0x1000}, {0x9001f000, 0x1000},
};

struct Cascade {
    uint32_t registerBase;
    unsigned first, count, primary;
};

// The +0x500 group is enabled at primary bit 24. The UX50's IRQ dispatcher only scans 0–23.
constexpr Cascade cascades[] = {{0x200, 24, 4, 5}, {0x300, 28, 2, 9}, {0x400, 32, 11, 23}, {0x500, 30, 2, 24}};

constexpr uint32_t bit(unsigned n) { return uint32_t(1) << n; }

bool hheBufferRange(ArmMem* mem, uint32_t base, uint32_t size, bool write) {
    if (!mem) return false;
    const uint64_t end = uint64_t(base) + size;
    if ((base >= HheSoc::edramBase && end <= HheSoc::edramBase + HheSoc::edramSize) ||
        (base >= HheSoc::sramBase && end <= HheSoc::sramBase + HheSoc::sramSize))
        return memIsMemory(mem, base, size);
    return memIsBufferRange(mem, base, size, write);
}

bool hheDmaCopy(ArmMem* mem, uint32_t address, unsigned size, bool write, void* data) {
    if (!size) return true;
    if (!hheBufferRange(mem, address, size, write)) return false;
    auto* bytes = static_cast<uint8_t*>(data);
    for (unsigned i = 0; i < size;) {
        const unsigned length = (address + i) % 4 == 0 && size - i >= 4 ? 4 : 1;
        if (!memAccess(mem, address + i, length, write, bytes + i)) return false;
        i += length;
    }
    return true;
}

constexpr uint32_t wakePower = bit(0), wakeExternalPower = bit(2), wakeKeys = bit(3);
constexpr unsigned lowBatteryLine = 0, dcInputLine = 1, headphoneLine = 2;
constexpr unsigned cradleLine = 10, chargeLine = 11;
constexpr uint32_t gpioPowerInputs = bit(lowBatteryLine) | bit(dcInputLine) | bit(cradleLine) | bit(chargeLine);
constexpr uint32_t gpioPowerLed = bit(26), gpioChargeLed = bit(27), gpioTallyLed = bit(21);
constexpr uint32_t gpioLeds = gpioPowerLed | gpioChargeLed | gpioTallyLed;
constexpr uint32_t gpioUsbPullUp = bit(22), gpioAudioMute = bit(19);

uint32_t externalWakeSource(unsigned line) {
    switch (line) {
        case powerKeyLine: return wakePower;
        case lowBatteryLine:
        case dcInputLine:
        case cradleLine:
        case chargeLine: return wakeExternalPower;
        case keyboardLine:
        case voiceKeyLine: return wakeKeys;
        default: return 0;
    }
}

constexpr uint32_t keyScanEnable = bit(0), keyScanAck = bit(0), jogEnable = bit(1), jogAck = bit(0);
constexpr uint32_t memoryStickBase = 0x800d0000;
constexpr unsigned irqMemoryStick = 28, irqMemoryStickDma = 32, memoryStickDetectLine = 4;
constexpr uint16_t msFifoEmpty = bit(5), msError = bit(8), msCrcError = bit(9),
                   msComplete = bit(12), msCardIrq = bit(13), msReadReady = bit(14);
constexpr uint16_t msWrite = bit(8), msResetFifo = bit(9), msStart = bit(10), msAck = bit(11),
                   msIrqEnable = bit(13), msReset = bit(15);
constexpr uint16_t msDmaCommand = bit(10);
constexpr uint32_t msDmaDone = bit(0), msDmaError = bit(1);
constexpr uint32_t memoryStickDetect = bit(memoryStickDetectLine);
constexpr uint32_t gpioKeyInputs = bit(keyboardLine) | bit(25) | bit(powerKeyLine) | bit(voiceKeyLine);

// Scanner positions in the UX50 DAL table at 0x48b8c.
constexpr KeyId scannerKeys[] = {
    // The UX CAPTURE/REC button uses the same scanner line in Camera and Voice Recorder.
    keyIdHome, keyIdGraffiti, keyIdVoice, keyIdPower,
    keyIdHard4, keyIdHard3, keyIdHard2, keyIdHard1,
    keyInvalid, keyIdUp, keyInvalid, keyIdBack,
    keyInvalid, keyIdDown, keyInvalid, keyIdJogPress,
};

// Scanner positions in the TH55 DAL table at 0x46b94.
constexpr KeyId th55ScannerKeys[] = {
    keyIdHard4, keyIdHard3, keyIdHard2, keyIdHard1,
    keyInvalid, keyIdVoice, keyIdSelect, keyIdPower,
    keyInvalid, keyIdJogPress, keyInvalid, keyIdBack,
    keyInvalid, keyIdRight, keyInvalid, keyIdLeft,
};

// Scanner positions in the VZ90 DAL table at 0x4d760.
constexpr KeyId vz90ScannerKeys[] = {
    keyIdHome, keyIdHard4, keyIdHard2, keyIdHard1,
    keyInvalid, keyInvalid, keyInvalid, keyIdPower,
    keyIdJogPress, keyIdHard3, keyIdBack, keyInvalid,
    keyInvalid, keyInvalid, keyInvalid, keyInvalid,
};

// UX keys in DeviceControls.h order, using the DAL's table at 0x48b0c.
// Use the remaining punctuation code 0x0c for the @ key.
constexpr uint8_t uxScancodes[] = {
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0e,
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19,
    0x0c, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
    0x2a, 0x2c, 0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x63, 0x1c,
    0x1d, 0x0f, 0x60, 0x39, 0x72, 0x35, 0x65, 0x64, 0x66,
};

bool reg(uint32_t& stored, bool write, uint32_t& value, uint32_t mask = UINT32_MAX) {
    if (write)
        stored = value & mask;
    else
        value = stored;
    return true;
}

bool read(uint32_t source, bool write, uint32_t& value) {
    if (write) return false;
    value = source;
    return true;
}

bool interruptBank(uint32_t offset, uint32_t status, uint32_t& mask, uint32_t valid, bool write,
                   uint32_t& value, unsigned maskReadShift = 0) {
    switch (offset) {
        case 0x00: return read(status, write, value);
        case 0x04: return read(status & mask, write, value);
        case 0x08:
            if (write)
                mask |= value & valid;
            else
                value = mask << maskReadShift;
            return true;
        case 0x0c:
            if (!write) return false;
            mask &= ~(value & valid);
            return true;
        default: return false;
    }
}

uint64_t ticks(uint64_t ns, uint32_t rate, uint64_t& fraction) {
    if (ns < secondNs) {
        fraction += ns * rate;
        if (fraction < secondNs) return 0;
        const auto periods = fraction / secondNs;
        fraction -= periods * secondNs;
        return periods;
    }
    fraction += (ns % secondNs) * rate;
    const uint64_t periods = (ns / secondNs) * rate + fraction / secondNs;
    fraction %= secondNs;
    return periods;
}

bool passedCompare(uint32_t before, uint32_t compare, uint64_t elapsed) {
    const uint32_t distance = compare - before;
    return elapsed >= (distance ? distance : uint64_t(1) << 32);
}
}

struct HheSoc::MemoryStickHost {
    std::unique_ptr<MemoryStickCard> classic;
    MemoryStickProCard pro;
    struct Transfer {
        std::array<uint8_t, 1024> buffer{};
        uint16_t command = 0, length = 0, position = 0, error = 0;
        bool queued = false, active = false, write = false, complete = false, cardIrq = false;
        unsigned paddedLength() const { return (length + 7) & ~7u; }
    } transfer;
    struct Dma {
        uint32_t address = 0, length = 0, config = 0, status = 0;
        bool active = false;
    } dma;
    bool inserted = false, compatibleState = true;
    bool swapOnLoad = false, swapEject = false;

    ~MemoryStickHost() { releasePro(); }

    bool attached() const { return classic || pro.Present(); }

    void releasePro() {
        auto release = std::move(pro.store.release);
        pro.Detach();
        if (release) release();
    }

    void resetCard() {
        if (classic) classic->Reset();
        pro.Reset();
    }

    uint8_t cardInterrupt() const {
        return classic ? classic->Interrupt() : pro.Interrupt();
    }

    void start(bool write) {
        auto& t = transfer;
        if (!t.queued) return;
        const uint16_t command = t.command;
        t = {};
        t.command = command;
        t.length = command & 0x3ff;
        if (!t.length) t.length = 1024;
        t.write = write;
        const auto tpc = uint8_t(command >> 12);
        t.active = inserted && (write || (classic ? classic->TpcRead(tpc, t.buffer.data(), t.length)
                                                  : pro.TpcRead(tpc, t.buffer.data(), t.length)));
        if (!t.active) {
            t.error = msError;
            t.complete = true;
        }
    }

    void finish() {
        auto& t = transfer;
        const auto tpc = uint8_t(t.command >> 12);
        const bool cardEvent = classic ? tpc == 0xe || tpc == 2 ||
                                 (tpc == 0xd && (classic->state.operation == 3 || classic->state.operation == 4))
                                       : MemoryStickProCard::Event(tpc);
        bool ok = true;
        if (t.write) {
            ok = classic ? classic->TpcWrite(tpc, t.buffer.data(), t.length)
                         : pro.TpcWrite(tpc, t.buffer.data(), t.length);
        } else if (classic) {
            classic->FinishRead(tpc);
        } else {
            pro.FinishRead(tpc);
        }
        t.active = false;
        t.complete = true;
        t.cardIrq = ok && cardEvent;
        t.error = ok ? 0 : msCrcError;
    }

    uint16_t status() const {
        const auto& t = transfer;
        uint16_t value = t.error;
        if (!t.active) value |= msComplete;
        if (t.active && !t.write) value |= msReadReady;
        else value |= msFifoEmpty;
        if (!t.complete && t.cardIrq) {
            const auto irq = cardInterrupt();
            value |= msCardIrq | (irq & 1) | ((irq & 0xe0) >> 4);
        }
        return value;
    }

    void acknowledge() {
        if (transfer.complete) transfer.complete = false;
        else transfer.cardIrq = false;
    }

    template <typename H> void state(H& h) {
        const uint8_t kind = classic ? 1 : pro.Present() ? 2 : 0;
        const uint32_t size = classic ? classic->media.Blocks() : pro.Sectors();
        const uint32_t detail = classic ? classic->media.PagesPerBlock() : pro.AttributeSectors();
        auto savedKind = kind;
        auto savedSize = size;
        auto savedDetail = detail;
        h.Do8(savedKind).Do32(savedSize).Do32(savedDetail).DoBool(inserted);
        auto& t = transfer;
        h.Do16(t.command).Do16(t.length).Do16(t.position).Do16(t.error)
            .DoBool(t.queued).DoBool(t.active).DoBool(t.write).DoBool(t.complete).DoBool(t.cardIrq)
            .DoBuffer(t.buffer.data(), t.buffer.size());
        h.Do32(dma.address).Do32(dma.length).Do32(dma.config).Do32(dma.status).DoBool(dma.active);

        MemoryStickCard::State vacant;
        auto& c = classic ? classic->state : vacant;
        h.DoBuffer(c.reg.data(), c.reg.size()).DoBuffer(c.page.data(), c.page.size())
            .Do32(c.readStart).Do32(c.readSize).Do32(c.writeStart).Do32(c.writeSize)
            .Do32(c.operation).Do32(c.bufferFlags);
        auto& p = pro.state;
        h.DoBuffer(p.reg.data(), p.reg.size()).DoBuffer(p.page.data(), p.page.size())
            .Do32(p.readStart).Do32(p.readSize).Do32(p.writeStart).Do32(p.writeSize)
            .Do32(p.operation).Do32(p.address).Do32(p.remaining).Do32(p.open).Do32(p.loaded);
        if constexpr (std::is_same_v<H, LoadChunkHelper<Chunk>>) {
            compatibleState = savedKind ? savedKind == kind && savedSize == size && savedDetail == detail
                                        : !inserted && !savedSize && !savedDetail;
            if (swapOnLoad) {
                compatibleState = savedKind <= 2 && (savedKind || (!inserted && !savedSize && !savedDetail));
                inserted = false;
                transfer = {};
                dma = {};
                resetCard();
            } else if (!savedKind && kind) {
                resetCard();
            }
        }
    }

    bool valid() const {
        const auto& t = transfer;
        const unsigned encodedLength = t.command & 0x3ff;
        const unsigned length = encodedLength ? encodedLength : 1024;
        if (!compatibleState || (inserted && !attached()) ||
            (t.active && (!inserted || t.length != length || t.position >= t.paddedLength())) ||
            t.length > t.buffer.size() || t.position > t.paddedLength() || t.position % 4 ||
            (t.error & ~(msError | msCrcError)) || (dma.status & ~(msDmaDone | msDmaError))) return false;
        if (classic) return MemoryStickCard::Valid(classic->state, classic->media.Shape());
        return !pro.Present() || MemoryStickProCard::Valid(pro.state, pro.Sectors(), pro.AttributeSectors());
    }
};

struct HheSoc::DspStream {
    struct Reply {
        uint16_t code = 0, first = 0, second = 0;
    };

    std::array<Reply, 8> replies{};
    unsigned replyCount = 0;
    uint32_t programWords = 0;
    bool mp3 = false, playing = false, recording = false, paused = false;
    uint16_t format = 0;
    uint16_t leftVolume = 1024, rightVolume = 1024;
    uint64_t fraction = 0, capturedFrames = 0;
    uint32_t captureBlocks = 0, captureOffset = 0, captureSamples = 0;
    std::array<int16_t, 2 * hheDspCapture::imaSamplesPerBlock(0)> capturePcm{};
    hheDspCapture::AacEncoder aac;
    std::array<std::array<int16_t, 2 * hheDspCapture::AacEncoder::framesPerBlock>, 2> aacHistory{};
    uint32_t aacHistoryCount = 0;
    bool aacNeedsHistory = false;

    bool isAac() const { return format == 0x86 || format == 0x96; }
    unsigned captureRate() const {
        return isAac() ? hheDspCapture::AacEncoder::sampleRate : hheDspCapture::imaSampleRate(format);
    }
    unsigned captureChannels() const {
        return isAac() ? (format == 0x86 ? 2 : 1) : hheDspCapture::imaChannels(format);
    }
    unsigned captureBlockFrames() const {
        return isAac() ? hheDspCapture::AacEncoder::framesPerBlock : hheDspCapture::imaSamplesPerBlock(format);
    }
    unsigned captureBlockLimit() const {
        return isAac() ? 1 : 0x1000 / hheDspCapture::imaBytesPerBlock(format);
    }

    mp3dec_t decoder{};
    std::array<uint8_t, 8192> compressed{};
    uint32_t compressedSize = 0;
    bool playbackAwaitingAck = false;
    std::array<int16_t, MINIMP3_MAX_SAMPLES_PER_FRAME> pcm{};
    uint32_t frames = 0, position = 0, channels = 0, rate = 0;
    uint32_t resamplePhase = 0, requestCountdown = 0;
    uint64_t playedFrames = 0;
};

struct HheSoc::UartHost {
    explicit UartHost(HheSoc& soc) : soc(soc), serial(*this), infrared(*this) {}

    struct SerialPort final : HostUartPort {
        explicit SerialPort(UartHost& host) : host(host) {}

        bool Attach(Read read, Write write, Active active, Detached detached, void* context) override {
            if (host.ir.context || host.rs232.context || host.soc.asleep ||
                (host.soc.uarts[0].control & uartLoopback)) return false;
            host.rs232 = {context, read, write, active, detached, nullptr};
            return true;
        }

        void Detach() override {
            host.rs232 = {};
            if (!host.ir.context) host.receiveNs = 0;
            host.modemInputs = host.modemIrq = 0;
            host.soc.updateUartIrq(0);
        }

        bool SetInputs(uint8_t asserted) override {
            const auto changed = host.modemInputs ^ asserted;
            // PL011 modem interrupt order is RI, CTS, DCD, DSR.
            if (changed & hostUartRi) host.modemIrq |= bit(0);
            if (changed & hostUartCts) host.modemIrq |= bit(1);
            if (changed & hostUartDcd) host.modemIrq |= bit(2);
            if (changed & hostUartDsr) host.modemIrq |= bit(3);
            host.modemInputs = asserted;
            host.soc.updateUartIrq(0);
            return true;
        }

        bool WantsInput() const override {
            const auto& uart = host.soc.uarts[0];
            const auto limit = (uart.control & uartRtsEnable) && uart.depth() > 1
                                   ? uartFifoTrigger[(uart.levels >> 3) & 7] : uart.depth();
            return ReceiverEnabled() && uart.rx.count < limit;
        }

        bool ReceiverEnabled() const override { return Mode().receive; }
        uint32_t DisableCount() const override { return host.serialDisables; }
        void Kick() override { host.kick(); }
        HostUartMode Mode() const override { return host.mode(false); }

        UartHost& host;
    };

    struct InfraredPort final : HostInfraredPort {
        explicit InfraredPort(UartHost& host) : host(host) {}

        uint64_t Time() override { return host.soc.uartHostTimeNs; }

        bool SetHooks(const SerialHostHooks* hooks) override {
            if (hooks && (host.rs232.context || host.ir.context)) return false;
            host.ir = hooks ? *hooks : SerialHostHooks{};
            if (!host.rs232.context) host.receiveNs = 0;
            return true;
        }

        bool PowerEnabled() override { return host.enabled(true); }
        bool ReceiveEnabled() override { return Mode().receive; }
        HostUartMode Mode() override { return host.mode(true); }
        void Kick() override { host.kick(); }
        bool HostIoPaused() override { return false; }
        bool Sleeping() override { return host.soc.asleep; }
        bool KeyboardAttached() override { return false; }

        UartHost& host;
    };

    bool enabled(bool sir) const {
        const auto control = soc.uarts[0].control;
        return !soc.asleep && (soc.clockGates & uartGate) && (control & uartEnable) &&
               !(control & uartLoopback) && bool(control & uartSir) == sir;
    }

    HostUartMode mode(bool sir) const {
        const auto& uart = soc.uarts[0];
        const bool active = enabled(sir);
        const auto baud = uart.divisor || uart.fraction ? secondNs / uart.bitNs() : 0;
        return {uint32_t(baud), uart.line & 0x6e, active && bool(uart.control & uartRxEnable),
                active && bool(uart.control & uartTxEnable)};
    }

    const SerialHostHooks& hooks() const { return soc.uarts[0].control & uartSir ? ir : rs232; }

    void modeChanged(HostUartMode oldSerial, HostUartMode oldIr) {
        const auto changed = [](HostUartMode old, HostUartMode now) {
            return old.baud != now.baud || old.format != now.format || old.receive != now.receive ||
                   old.transmit != now.transmit;
        };
        const auto serialMode = mode(false), irMode = mode(true);
        if (oldSerial.receive && !serialMode.receive) ++serialDisables;
        if (changed(oldSerial, serialMode) || changed(oldIr, irMode)) receiveNs = 0;
        if (ir.modeChanged && changed(oldIr, irMode)) ir.modeChanged(ir.context);
    }

    bool hasPeer() const { return rs232.context || ir.context; }

    bool cts() const {
        return !rs232.context || (soc.uarts[0].control & (uartSir | uartLoopback)) ||
               (modemInputs & hostUartCts);
    }

    uint32_t flags() const {
        return (cts() ? bit(0) : 0) | (modemInputs & hostUartDsr ? bit(1) : 0) |
               (modemInputs & hostUartDcd ? bit(2) : 0) | (modemInputs & hostUartRi ? bit(8) : 0);
    }

    void kick() {
        if (receiveNs) return;
        const auto& uart = soc.uarts[0];
        const auto& peer = hooks();
        if ((uart.control & uartSir ? mode(true).receive && uart.rx.count < uart.depth() : serial.WantsInput()) &&
            peer.pending && peer.pending(peer.context))
            receiveNs = uart.characterNs();
    }

    void advanceReceive(uint64_t elapsedNs) {
        while (receiveNs && elapsedNs >= receiveNs) {
            elapsedNs -= receiveNs;
            receiveNs = 0;
            const auto& peer = hooks();
            const auto byte = peer.read(peer.context);
            if (byte != hostUartNone) soc.receiveUart(0, uint8_t(byte));
            kick();
        }
        if (receiveNs) receiveNs -= elapsedNs;
    }

    void replaced() {
        if (rs232.context) {
            const auto old = rs232;
            serial.Detach();
            if (old.replaced) old.replaced(old.context);
        }
        receiveNs = 0;
        if (ir.replaced) ir.replaced(ir.context);
    }

    HheSoc& soc;
    SerialPort serial;
    InfraredPort infrared;
    SerialHostHooks rs232{}, ir{};
    uint64_t receiveNs = 0;
    uint32_t serialDisables = 0, modemIrq = 0;
    uint8_t modemInputs = 0;
};

bool HheSoc::th55BtResetOnBit3() const {
    // SonyDAL selects between the two reset and wake pin layouts from boot info.
    uint32_t revision = 0;
    std::memcpy(&revision, edramBytes.data() + 0x43018, sizeof(revision));
    return revision == 0x11;
}

bool HheSoc::bluetoothPowered() const {
    if (pll0[0x28 / 4] != bluetoothPllMode) return false;
    if (th55) return cfSlot[cfPower] & bit(th55BtResetOnBit3() ? 3 : 2);
    return !(systemGpio[1] & bluetoothReset);
}

bool HheSoc::bluetoothCanReceive() const {
    const auto& uart = uarts[bluetoothUart];
    const auto limit = (uart.control & uartRtsEnable) && uart.depth() > 1
                           ? uartFifoTrigger[(uart.levels >> 3) & 7] : uart.depth();
    return uart.rx.count < limit;
}

void HheSoc::resetBluetooth() {
    if (bluetooth) bluetooth->Reset();
    if (ifxBluetooth) {
        ifxBluetooth->StateReplaced(bluetoothPowered());
        bluetoothCts = false;
        bluetoothNextNs = uartHostTimeNs + 1;
        setExternal(th55BluetoothWakeLine, false);
    }
}

bool HheSoc::bluetoothReady() const {
    const auto& uart = uarts[bluetoothUart];
    constexpr uint32_t enabled = uartEnable | uartTxEnable | uartRxEnable;
    return !asleep && bluetoothPowered() && (clockGates & (uartGate << bluetoothUart)) &&
           (uart.control & (enabled | uartLoopback | uartSir)) == enabled && uart.divisor == 1 && uart.fraction <= 1;
}

bool HheSoc::setBluetooth(const std::string& endpoint, std::string& error) {
    if (endpoint.empty()) {
        bluetooth.reset();
        if (ifxBluetooth) {
            ifxBluetooth.reset();
            setExternal(th55BluetoothWakeLine, false);
        }
        bluetoothNextNs = 0;
        bluetoothCts = false;
        error.clear();
        return true;
    }
    if (th55) {
        auto candidate = ifxBluetooth ? nullptr : std::make_unique<HheIfxRadio>();
        if (candidate) candidate->StateReplaced(bluetoothPowered());
        auto& radio = candidate ? *candidate : *ifxBluetooth;
        if (!radio.SetBackend(endpoint, error)) return false;
        if (candidate) ifxBluetooth = std::move(candidate);
        bluetoothPinsChanged();
        return true;
    }
    std::unique_ptr<CsrBcspRadio> candidate;
    if (!bluetooth) {
        const GetEmuTime time{[](void* context) { return static_cast<HheSoc*>(context)->uartHostTimeNs; }, this};
        candidate = std::make_unique<CsrBcspRadio>(time, CsrBcspRadio::Pins{
            [this] { return bluetoothPowered(); },
            [this] { return bluetoothReady(); },
            [this] { return bluetoothCanReceive(); },
            [this](bool asserted) { bluetoothCts = asserted; }
        });
    }
    auto& radio = candidate ? *candidate : *bluetooth;
    if (!radio.SetBackend(endpoint, error)) return false;
    if (candidate) bluetooth = std::move(candidate);
    bluetoothPinsChanged();
    return true;
}

std::string HheSoc::bluetoothState() const {
    if (ifxBluetooth) return ifxBluetooth->State();
    return bluetooth ? bluetooth->State() : "off";
}

void HheSoc::bluetoothPinsChanged() {
    if (!hasBluetooth()) return;
    if (ifxBluetooth) {
        const bool wake = cfSlot[cfPower] & bit(th55BtResetOnBit3() ? 2 : 3);
        ifxBluetooth->SetPins(bluetoothPowered(), wake);
        bluetoothCts = bluetoothReady() && ifxBluetooth->Cts();
        setExternal(th55BluetoothWakeLine, ifxBluetooth->WakeHost());
    } else {
        bluetooth->PinsChanged();
    }
    if (bluetoothNextNs <= uartHostTimeNs) bluetoothNextNs = uartHostTimeNs + 1;
}

void HheSoc::advanceBluetooth() {
    if (uartHostTimeNs < bluetoothNextNs) return;
    if (ifxBluetooth) {
        ifxBluetooth->Tick(uartHostTimeNs);
        bluetoothCts = bluetoothReady() && ifxBluetooth->Cts();
        setExternal(th55BluetoothWakeLine, ifxBluetooth->WakeHost());
    } else {
        bluetooth->Tick();
    }
    const auto& uart = uarts[bluetoothUart];
    const bool hasWire = ifxBluetooth ? bluetoothCanReceive() && ifxBluetooth->HasWire()
                                       : bluetooth->HasWire();
    if (bluetoothReady() && hasWire) {
        const auto byte = ifxBluetooth ? ifxBluetooth->Read() : bluetooth->Read();
        if (byte <= 0xff) receiveUart(bluetoothUart, uint8_t(byte));
        bluetoothNextNs = uartHostTimeNs + uart.characterNs();
    } else {
        bluetoothNextNs = uartHostTimeNs + 1000000;
    }
}

HostUartPort* HheSoc::serialPort() { return &uartHost->serial; }
HostInfraredPort* HheSoc::infraredPort() { return &uartHost->infrared; }

HheSoc::HheSoc(uint64_t id, NAND* nand, Model model)
    : memoryStick(std::make_unique<MemoryStickHost>()), dsp(std::make_unique<DspStream>()),
      uartHost(std::make_unique<UartHost>(*this)), edramBytes(edramSize), uniqueId(id),
      th55(model == Model::th55), vz90(model == Model::vz90) {
    systemGpio[1] = gpioLeds;
    if (vz90) vz90Cf = std::make_unique<HheVz90Cf>();
    setNand(nand);
}

void HheSoc::setNand(NAND* nand) {
    if (vz90) vz90Doc = std::make_unique<DiskOnChip>(nand);
    else if (nand) doc = std::make_unique<H4350Doc::Controller>(nand, H4350Doc::Geometry::clie);
}

HheSoc::~HheSoc() {
    setCameraSource(nullptr);
    unmap();
}

void HheSoc::traceDiskOnChip(bool enabled) {
    if (vz90Doc) vz90Doc->SetTrace(enabled);
}

bool HheSoc::compactFlashInserted() const { return vz90Cf && vz90Cf->present(); }

void HheSoc::ejectCompactFlash() {
    if (!vz90Cf) return;
    vz90Cf->eject();
    setExternal(HheVz90Cf::irqNumber - externalFirst, vz90Cf->irq());
}

bool HheSoc::attachCompactFlash(CfAta::Bus bus) {
    if (!vz90Cf || !vz90Cf->attachBlock(bus)) return false;
    setExternal(HheVz90Cf::irqNumber - externalFirst, vz90Cf->irq());
    return true;
}

void HheSoc::setCompactFlashWritable(bool writable) {
    if (!vz90Cf) return;
    vz90Cf->setWritable(writable);
    setExternal(HheVz90Cf::irqNumber - externalFirst, vz90Cf->irq());
}

bool HheSoc::map(ArmMem* mem) {
    if (!mem || busMemory) return false;
    busMemory = mem;
    if (!memRegionAdd(mem, docBase, H4350Doc::windowBytes, docAccess, this)) {
        unmap();
        return false;
    }
    for (const auto& window : ioWindows) {
        if (!memRegionAdd(mem, window.base, window.size, ioAccess, this)) {
            unmap();
            return false;
        }
    }

    const MemoryBuffer eBuffer{edramBytes.size(), sizeof(edramDirty), edramBytes.data(), edramDirty.data(), true};
    const MemoryBuffer sBuffer{sramBytes.size(), sizeof(sramDirty), sramBytes.data(), &sramDirty, true};
    edramRegion = ramInit(mem, nullptr, edramBase, edramSize, &eBuffer, false);
    sramRegion = ramInit(mem, nullptr, sramBase, sramSize, &sBuffer, false);
    const MemoryBuffer dspBuffer{dspRamBytes.size(), sizeof(dspRamDirty), dspRamBytes.data(), &dspRamDirty, true};
    dspRamRegion = ramInit(mem, nullptr, dspRamBase, dspRamSize, &dspBuffer, false);
    ramSetNoFramebuffer(edramRegion);
    ramSetNoFramebuffer(sramRegion);
    ramSetNoFramebuffer(dspRamRegion);
    return true;
}

void HheSoc::unmap() {
    if (!busMemory) return;
    memRegionRemove(busMemory, docBase, H4350Doc::windowBytes, this);
    for (const auto& window : ioWindows) memRegionRemove(busMemory, window.base, window.size, this);
    if (edramRegion) {
        memRegionRemove(busMemory, edramBase, edramSize, edramRegion);
        std::free(std::exchange(edramRegion, nullptr));
    }
    if (sramRegion) {
        memRegionRemove(busMemory, sramBase, sramSize, sramRegion);
        std::free(std::exchange(sramRegion, nullptr));
    }
    if (dspRamRegion) {
        memRegionRemove(busMemory, dspRamBase, dspRamSize, dspRamRegion);
        std::free(std::exchange(dspRamRegion, nullptr));
    }
    busMemory = nullptr;
}

bool HheSoc::docAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
    auto& soc = *static_cast<HheSoc*>(context);
    // The empty DiskOnChip 2000 window shares its address with the CF socket registers.
    if ((soc.th55 && pa == th55BluetoothIo) || ((soc.wifi || soc.vz90) && pa >= cfSlotBase && pa < cfSlotBase + 0x40) ||
        (soc.vz90 && HheVz90Cf::handles(pa)))
        return ioAccess(context, pa, size, write, data);
    if (soc.busSync) soc.busSync(soc.busSyncContext);
    if (soc.vz90Doc) {
        if (soc.vz90Doc->AccessVz90(pa - docBase, size, write, data)) return true;
        if (!write) std::memset(data, 0xff, size);
        return true;
    }
    return H4350Doc::Controller::AccessClie(soc.doc.get(), pa - docBase, size, write, data);
}

bool HheSoc::ioAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
    auto& soc = *static_cast<HheSoc*>(context);
    if (soc.busSync) soc.busSync(soc.busSyncContext);
    auto* bytes = static_cast<uint8_t*>(data);
    uint32_t value = 0;
    if (write && size <= 4)
        for (unsigned lane = 0; lane < size; ++lane) value |= uint32_t(bytes[lane]) << (8 * lane);
    if (!soc.access(pa, size, write, value)) return false;
    if (!write)
        for (unsigned lane = 0; lane < size; ++lane) bytes[lane] = uint8_t(value >> (8 * lane));
    return true;
}

bool HheSoc::access(uint32_t pa, unsigned size, bool write, uint32_t& value) {
    if (th55 && pa == th55BluetoothIo && (size == 1 || size == 2 || size == 4)) {
        if (write) {
            cfSlot[cfPower] = value & 0xf;
            bluetoothPinsChanged();
        } else {
            value = cfSlot[cfPower];
        }
        if (traceCf) traceCf(pa, size, write, value, true);
        return true;
    }
    if (vz90Cf && HheVz90Cf::handles(pa)) {
        const bool ok = vz90Cf->access(pa, size, write, value);
        if (traceCf) traceCf(pa, size, write, value, ok);
        setExternal(HheVz90Cf::irqNumber - externalFirst, vz90Cf->irq());
        if (ok) return true;
    }
    const bool cfWindow = (th55 || vz90) ? pa >= bcmCfAttribute && pa < cfAttribute
                               : pa >= cfAttribute && pa < docBase;
    if (wifi && (cfWindow || (pa >= cfSlotBase && pa < cfSlotBase + 0x40))) {
        const bool ok = cfAccess(pa, size, write, value);
        if (ok && !write && size < 4) value &= (uint32_t(1) << (size * 8)) - 1;
        if (traceCf) traceCf(pa, size, write, value, ok);
        if (ok) return true;
    }
    if ((size == 1 || size == 2 || size == 4) && (pa & 3) == 0 &&
        ((pa & 0xffff0000) == memoryStickBase
             ? memoryStickRegisters(pa & 0xffff, size, write, value)
             : registers(pa, write, value))) {
        if (!write && size < 4) value &= (uint32_t(1) << (size * 8)) - 1;
        return true;
    }
    if (!unknown) unknown = UnknownAccess{pa, size, write, value};
    return false;
}

void HheSoc::attachWifi() {
    if (wifi) return;
    if (th55 || vz90) wifi = std::make_unique<HheBcmCf>();
    else wifi = std::make_unique<HhePrismCf>();
}

void HheSoc::setWifiNetwork(bool available) {
    if (wifi) wifi->setNetworkAvailable(available);
    updateCfIrq();
}

void HheSoc::updateCfIrq() {
    setExternal(cfIrqLine, wifi && wifi->irq());
}

bool HheSoc::receiveWifi(const std::vector<uint8_t>& frame) {
    const bool accepted = wifi && wifi->receive(frame);
    updateCfIrq();
    return accepted;
}

bool HheSoc::cfAccess(uint32_t pa, unsigned size, bool write, uint32_t& value) {
    if ((size != 1 && size != 2 && size != 4) || pa % size) return false;
    const bool powerEnabled = (th55 || vz90) ? (cfSlot[bcmCfPower] & bcmCfPowerEnable) :
                                     (cfSlot[cfPower] & cfPowerEnable);
    if (pa >= cfSlotBase) {
        if (pa % 4) return false;
        const auto index = (pa - cfSlotBase) / 4;
        if (!write) {
            static constexpr std::array<uint8_t, 4> signature{2, 1, 0, 0};
            if (index < signature.size()) value = signature[index];
            else if (index == cfStatus)
                value = powerEnabled &&
                        (cfSlot[cfControl] & (cfOutputEnable | cfReset)) == cfOutputEnable ? 1 : 0;
            else value = cfSlot[index];
        } else if (index == cfChanges) {
            cfSlot[index] &= ~value;
        } else if (index > cfStatus) {
            const bool reset = index == cfControl && !(cfSlot[index] & cfReset) && (value & cfReset);
            cfSlot[index] = value;
            const bool powerRequested = (th55 || vz90) ? (cfSlot[bcmCfPower] & bcmCfPowerEnable) :
                                             (cfSlot[cfPower] & cfPowerEnable);
            const bool powered = powerRequested && (cfSlot[cfControl] & cfOutputEnable);
            wifi->setPowered(powered);
            if (powered && reset) wifi->reset();
        }
        updateCfIrq();
        return true;
    }

    bool ok = true;
    const uint32_t attributeBase = (th55 || vz90) ? bcmCfAttribute : cfAttribute;
    const uint32_t commonBase = (th55 || vz90) ? bcmCfCommon : cfCommon;
    const uint32_t ioBase = (th55 || vz90) ? bcmCfIo : cfIo;
    if (pa >= ioBase) ok = wifi->access(pa - ioBase, size, write, value);
    else if (pa < commonBase) ok = wifi->attribute(pa - attributeBase, size, write, value);
    else if (th55 || vz90) ok = wifi->access(pa - commonBase, size, write, value);
    else if (!write) value = UINT32_MAX;
    updateCfIrq();
    return ok;
}

std::optional<HheSoc::UnknownAccess> HheSoc::takeUnknownAccess() {
    return std::exchange(unknown, {});
}

bool HheSoc::Fifo::push(uint8_t byte, unsigned limit) {
    if (count >= limit) return false;
    bytes[(head + count++) & 15] = byte;
    return true;
}

uint8_t HheSoc::Fifo::pop() {
    if (!count) return 0;
    --count;
    const auto byte = bytes[head];
    head = (head + 1) & 15;
    return byte;
}

uint64_t HheSoc::Uart::bitNs() const {
    const uint32_t scaledDivisor = divisor * 64 + fraction;
    return std::max(uint64_t(1), uint64_t(scaledDivisor) * secondNs / (4 * uartClock));
}

uint64_t HheSoc::Uart::characterNs() const {
    const unsigned bits = 1 + (5 + ((line >> 5) & 3)) + (line & 2 ? 1 : 0) + (line & 8 ? 2 : 1);
    return bits * bitNs();
}

uint32_t HheSoc::Uart::rawIrq() const {
    if (!(control & uartEnable)) return 0;
    const unsigned rxTrigger = depth() == 1 ? 1 : uartFifoTrigger[(levels >> 3) & 7];
    const unsigned txTrigger = depth() == 1 ? 0 : uartFifoTrigger[levels & 7];
    return (rx.count >= rxTrigger ? bit(4) : 0) | (tx.count <= txTrigger ? bit(5) : 0) |
           (timeout ? bit(6) : 0) | (errors << 7);
}

uint32_t HheSoc::Uart::flags() const {
    return bit(0) | (txNs || tx.count ? bit(3) : 0) | (!rx.count ? bit(4) : 0) |
           (tx.count >= depth() ? bit(5) : 0) | (rx.count >= depth() ? bit(6) : 0) |
           (!tx.count ? bit(7) : 0);
}

bool HheSoc::Uart::access(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            if (write) {
                if ((control & (uartEnable | uartTxEnable)) == (uartEnable | uartTxEnable))
                    tx.push(uint8_t(value), depth());
            } else {
                value = rx.pop() | (errors << 8);
                timeout = false;
                rxNs = 0;
            }
            return true;
        case 0x04:
            if (write) errors = 0;
            else value = errors;
            return true;
        case 0x18: return read(flags(), write, value);
        case 0x20: return reg(irLp, write, value, 0xff);
        case 0x24: return reg(divisor, write, value, 0xffff);
        case 0x28: return reg(fraction, write, value, 0x3f);
        case 0x2c:
            if (write && ((line ^ value) & 0x10)) {
                tx = {};
                rx = {};
                rxNs = 0;
                timeout = false;
            }
            return reg(line, write, value, 0xff);
        case 0x30: return reg(control, write, value, 0xffff);
        case 0x34: return reg(levels, write, value, 0x3f);
        case 0x38: return reg(mask, write, value, 0x7ff);
        case 0x3c: return read(rawIrq(), write, value);
        case 0x40: return read(rawIrq() & mask, write, value);
        case 0x1c:
        case 0x44:
            // The stock driver reads both interrupt-clear slots when saving the UART.
            if (!write) return read(0, write, value);
            if (value & bit(6)) {
                rxNs = 0;
                timeout = false;
            }
            errors &= ~(value >> 7);
            return true;
        case 0x48: return reg(dma, write, value, 7);
        default:
            if (offset >= 0xfe0 && offset <= 0xffc) {
                constexpr uint8_t id[] = {0x11, 0x10, 0x14, 0x00, 0x0d, 0xf0, 0x05, 0xb1};
                return read(id[(offset - 0xfe0) / 4], write, value);
            }
            return false;
    }
}

bool HheSoc::receiveUart(unsigned port, uint8_t byte) {
    if (port >= uarts.size() || !(clockGates & (uartGate << port))) return false;
    auto& uart = uarts[port];
    if ((uart.control & (uartEnable | uartRxEnable)) != (uartEnable | uartRxEnable)) return false;
    const bool accepted = uart.rx.push(byte, uart.depth());
    if (!accepted) uart.errors |= bit(3);
    uart.rxNs = 0;
    uart.timeout = false;
    updateUartIrq(port);
    return accepted;
}

void HheSoc::advanceUart(unsigned port, uint64_t elapsedNs) {
    auto& uart = uarts[port];
    if (!(clockGates & (uartGate << port)) || !(uart.control & uartEnable)) return;
    if (uart.rx.count && !uart.timeout) {
        const uint64_t limit = 32 * uart.bitNs();
        if (uart.rxNs >= limit || elapsedNs >= limit - uart.rxNs)
            uart.timeout = true;
        else
            uart.rxNs += elapsedNs;
    }

    if (port == 0 && uartHost->receiveNs) uartHost->advanceReceive(elapsedNs);
    while (uart.txNs || uart.tx.count) {
        if (!uart.txNs) {
            if (uart.control & uartCtsEnable) {
                if (port == 0 && !uartHost->cts()) break;
                if (port == bluetoothUart && hasBluetooth() && !bluetoothCts) break;
            }
            uart.sending = uart.tx.pop();
            uart.txNs = uart.characterNs();
        }
        const auto used = std::min(elapsedNs, uart.txNs);
        elapsedNs -= used;
        uart.txNs -= used;
        if (uart.txNs) break;
        if (uart.control & uartLoopback)
            receiveUart(port, uart.sending);
        else {
            if (port == 0) {
                const auto& peer = uartHost->hooks();
                if (peer.write) peer.write(uart.sending, peer.context);
            }
            if (port == bluetoothUart) {
                if (ifxBluetooth) ifxBluetooth->Write(uart.sending);
                else if (bluetooth) bluetooth->Write(uart.sending);
            }
            if (transmitUart) transmitUart(port, uart.sending, port == 0 && (uart.control & uartSir));
        }
        if (!elapsedNs) break;
    }
    updateUartIrq(port);
}

void HheSoc::updateUartIrq(unsigned port) {
    const auto& uart = uarts[port];
    const auto modem = port == 0 && (uart.control & uartEnable) ? uartHost->modemIrq : 0;
    setInterrupt(irqUart + port, (clockGates & (uartGate << port)) && ((uart.rawIrq() | modem) & uart.mask));
}

uint32_t HheSoc::mainStatus() const {
    uint32_t status = mainLine;
    for (unsigned i = 0; i < subLine.size(); ++i)
        if (subLine[i] & subMask[i]) status |= bit(cascades[i].primary);
    if (extStatus & extMask) status |= bit(irqExternal);
    return status;
}

void HheSoc::setInterrupt(unsigned interrupt, bool asserted) {
    if (interrupt < irqUart) {
        const auto line = bit(interrupt);
        if (interrupt == irqKeys && asserted && !(mainLine & line) && !holdKey) wakeIf(wakeMask & wakeKeys);
        mainLine = asserted ? mainLine | line : mainLine & ~line;
        return;
    }
    for (unsigned i = 0; i < subLine.size(); ++i) {
        const auto& cascade = cascades[i];
        if (interrupt >= cascade.first && interrupt - cascade.first < cascade.count) {
            const auto line = bit(interrupt - cascade.first);
            auto& bank = subLine[i];
            bank = asserted ? bank | line : bank & ~line;
            return;
        }
    }
    if (interrupt >= externalFirst) setExternal(interrupt - externalFirst, asserted);
}

void HheSoc::setExternal(unsigned line, bool asserted) {
    if (line >= 32) return;
    const auto mask = bit(line);
    const bool inputsWithBothEdges = mask & (gpioPowerInputs | bit(headphoneLine) | memoryStickDetect);
    if (asserted != bool(extLine & mask) && (asserted || inputsWithBothEdges)) {
        extStatus |= mask;
        if (line != keyboardLine || !holdKey) wakeIf(wakeMask & externalWakeSource(line));
    }
    extLine = asserted ? extLine | mask : extLine & ~mask;
}

bool HheSoc::interruptRegisters(uint32_t offset, bool write, uint32_t& value) {
    if (offset < 0x10) return interruptBank(offset, mainStatus(), mainMask, 0x01ffffff, write, value);
    if (offset >= 0x100 && offset < 0x110)
        return interruptBank(offset - 0x100, mainStatus(), fastMask, 0x103, write, value);
    for (unsigned i = 0; i < subLine.size(); ++i) {
        const auto& bank = cascades[i];
        if (offset >= bank.registerBase && offset < bank.registerBase + 0x10)
            return interruptBank(offset - bank.registerBase, subLine[i], subMask[i], bit(bank.count) - 1,
                                 write, value, bank.registerBase == 0x400 ? 9 : 0);
    }
    return false;
}

uint64_t HheSoc::idleAdvanceLimitNs(bool batchUart) const {
    uint64_t limit = secondNs - rtcFraction;
    if (asleep) return limit;
    if (cameraRemainingNs) limit = std::min(limit, cameraRemainingNs);
    if (wifi) limit = std::min(limit, wifi->idleAdvanceLimitNs());
    if (wdRemaining && (wdConfig & watchdogResetEnable) && (wdControl & watchdogRun))
        limit = std::min(limit, (wdRemaining * secondNs - wdFraction + watchdogHz - 1) / watchdogHz);
    for (unsigned port = 0; port < uarts.size(); ++port) {
        const auto& uart = uarts[port];
        if (!(clockGates & (uartGate << port)) || !(uart.control & uartEnable)) continue;
        const bool rxTiming = uart.rx.count && !uart.timeout;
        // A queued byte starts on the next CPU charge and may change the FIFO IRQ.
        const bool cts = port == 0 ? uartHost->cts() : port != bluetoothUart || !hasBluetooth() || bluetoothCts;
        const bool txReady = !(uart.control & uartCtsEnable) || cts;
        if ((!uart.txNs && uart.tx.count && txReady) || (!batchUart && (rxTiming || uart.txNs))) return 0;
        if (uart.txNs) limit = std::min(limit, uart.txNs);
        if (!port && uartHost->receiveNs) limit = std::min(limit, uartHost->receiveNs);
        if (rxTiming) {
            const uint64_t timeout = 32 * uart.bitNs();
            if (uart.rxNs >= timeout) return 0;
            limit = std::min(limit, timeout - uart.rxNs);
        }
    }

    if (hasBluetooth() && bluetoothPowered())
        limit = std::min(limit, bluetoothNextNs > uartHostTimeNs ? bluetoothNextNs - uartHostTimeNs : 0);

    for (unsigned channel = 0; channel < audioDma.size(); ++channel) {
        if (!audioRunning(channel)) continue;
        const auto& dma = audioDma[channel];
        const uint64_t remaining = audio[audioLength + 4 * channel] - dma.position;
        const uint32_t rate = audioRate();
        limit = std::min(limit, (remaining * secondNs - dma.fraction + rate - 1) / rate);
    }
    if (dsp->playing && !dsp->paused) {
        unsigned outputFrames = dsp->requestCountdown;
        if (dsp->playbackAwaitingAck) {
            unsigned untilAck = 1;
            if (dsp->position < dsp->frames) {
                const auto units = (dsp->frames - dsp->position) * queueHz - dsp->resamplePhase;
                untilAck = (units + dsp->rate - 1) / dsp->rate;
            }
            outputFrames = std::min(outputFrames, untilAck);
        }
        if (outputFrames) {
            const auto remaining = outputFrames * secondNs - toneFraction;
            limit = std::min(limit, (remaining + queueHz - 1) / queueHz);
        }
    }
    if (dsp->recording && !dsp->paused && dsp->captureBlocks) {
        const uint64_t frames = dsp->captureBlockFrames() * dsp->captureBlocks -
                                dsp->captureSamples;
        const uint32_t rate = dsp->captureRate();
        limit = std::min(limit, (frames * secondNs - dsp->fraction + rate - 1) / rate);
    }
    if (!(timerControl & timerRun) || !(timerControl & timerCompareEnable) || timerPending)
        return limit;
    const uint32_t distance = timerCompare - timerCounter;
    const uint64_t periods = distance ? distance : uint64_t(1) << 32;
    const uint64_t timerNext = (periods * secondNs - timerFraction + timerHz - 1) / timerHz;
    return std::min(limit, timerNext);
}

uint64_t HheSoc::timerCountAfter(uint64_t elapsedNs) const {
    auto fraction = timerFraction;
    return uint64_t(timerCounter) + ((timerControl & timerRun) ? ticks(elapsedNs, timerHz, fraction) : 0);
}

void HheSoc::advance(uint64_t elapsedNs) {
    uartHostTimeNs += elapsedNs;
    if (asleep) {
        forwardClock(ticks(elapsedNs, 1, rtcFraction));
        return;
    }
    if (wdRemaining && (wdConfig & watchdogResetEnable) && (wdControl & watchdogRun)) {
        const auto clocks = ticks(elapsedNs, watchdogHz, wdFraction);
        if (clocks >= wdRemaining) {
            wdRemaining = 0;
            resetCause = 0;
            resetRequested = true;
        } else {
            wdRemaining -= uint32_t(clocks);
        }
    }
    if (timerControl & timerRun) {
        const uint64_t elapsed = ticks(elapsedNs, timerHz, timerFraction);
        if ((timerControl & timerCompareEnable) && passedCompare(timerCounter, timerCompare, elapsed))
            timerPending = true;
        timerCounter += uint32_t(elapsed);
        setInterrupt(irqTimer, timerEnable && timerPending);
    }
    forwardClock(ticks(elapsedNs, 1, rtcFraction));
    if (cameraRemainingNs) advanceCamera(elapsedNs);
    if (wifi && wifi->advance(elapsedNs)) updateCfIrq();
    const bool dspActive = !dsp->paused && (dsp->playing || (dsp->recording && dsp->captureBlocks));
    if (dspActive || ((clockGates & toneGate) && (tone[1] & 1)) || audioRunning(0) || audioRunning(1))
        advanceSound(elapsedNs);
    for (unsigned port = 0; port < uarts.size(); ++port)
        if (clockGates & (uartGate << port)) advanceUart(port, elapsedNs);
    if (hasBluetooth() && bluetoothPowered()) advanceBluetooth();
}

bool HheSoc::timerRegisters(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            // Boot uses the free-running counter before switching on the OS tick.
            if (write && (!(value & timerRun) || ((value & timerCompareEnable) &&
                                                 !(timerControl & timerCompareEnable)))) {
                timerCounter = 0;
                timerFraction = 0;
            }
            return reg(timerControl, write, value);
        case 0x04:
            if (write) {
                // The DAL uses 1 to acknowledge without changing the interrupt enable.
                if (value & 1) timerPending = false;
                if (value & 0x10) timerEnable = value & 1;
                setInterrupt(irqTimer, timerEnable && timerPending);
            } else {
                value = (timerEnable ? 0x10 : 0) | (timerPending ? 1 : 0);
            }
            return true;
        case 0x08: return reg(timerCompare, write, value);
        case 0x0c: return read(timerCounter, write, value);
        default: return false;
    }
}

void HheSoc::wakeIf(bool event) {
    if (asleep && event) {
        asleep = false;
        resetCause = 8;
        resetRequested = true;
    }
}

void HheSoc::updateRtcIrq() {
    setInterrupt(irqRtc, rtcPending && (rtcEnable & 1));
    wakeIf(rtcPending && (rtcWake & 1));
}

void HheSoc::setClock(uint32_t palmSeconds) {
    rtcSeconds = palmSeconds;
    rtcFraction = 0;
}

void HheSoc::forwardClock(uint64_t seconds) {
    if (passedCompare(rtcSeconds, rtcAlarm, seconds)) rtcPending = true;
    rtcSeconds += uint32_t(seconds);
    updateRtcIrq();
}

bool HheSoc::rtcRegisters(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            if (write) {
                if (value & 1) rtcPending = false;
            } else {
                value = rtcPending;
            }
            break;
        case 0x04: reg(rtcEnable, write, value); break;
        case 0x08: return reg(rtcControl, write, value);
        case 0x0c: return read(0, write, value);
        case 0x10: return reg(rtcSeconds, write, value);
        case 0x14: return reg(rtcAlarm, write, value);
        case 0x18: reg(rtcWake, write, value); break;
        default: return false;
    }
    updateRtcIrq();
    return true;
}

bool HheSoc::i2cRegisters(uint32_t offset, bool write, uint32_t& value) {
    if (offset >= i2c.size() * 4) return false;
    const auto cameraWrite = th55 ? HheIndexedCameraModule::writeAddress : HheCameraModule::writeAddress;
    const auto cameraRead = th55 ? HheIndexedCameraModule::readAddress : HheCameraModule::readAddress;
    const auto eepromWrite = [&] { return (th55 || vz90) && i2cAddress == HheMgkeyEeprom::writeAddress; };
    const auto eepromRead = [&] { return (th55 || vz90) && i2cAddress == HheMgkeyEeprom::readAddress; };
    const auto reading = [&] {
        return i2cAddress == 0x3d || i2cAddress == 0x7f || (!vz90 && i2cAddress == cameraRead) || eepromRead() ||
               (vz90 && i2cAddress == 0x4f);
    };
    if (!write) {
        if (offset == 0x0c && reading()) {
            value = i2cAddress == 0x7f ? i2cOutput : 0xff;
            if (i2cReadRemaining) {
                if (i2cAddress == cameraRead)
                    value = th55 ? th55CameraModule.read() :
                                   cameraModule.read((i2c[2] & 0xf) + 1 - i2cReadRemaining);
                if (eepromRead()) value = mgkeyEeprom.read();
                --i2cReadRemaining;
                if (vz90 && i2cAddress == 0x3d) value = 0x20;
                if (vz90 && i2cAddress == 0x4f) value = vz90Gpio[vz90GpioIndex];
                if (!vz90 && i2cAddress == 0x3d && keyboard.count) {
                    value = keyboard.pop();
                    setExternal(keyboardLine, false);
                    if (keyboard.count) setExternal(keyboardLine, true);
                }
            }
            return true;
        }
        return read(i2c[offset / 4], false, value);
    }

    switch (offset) {
        case 0x00: i2c[0] &= ~value; break;
        case 0x04:
            i2c[1] = value & 0xff;
            if ((value & 0x80) && (clockGates & bit(12))) {
                const bool ack = i2cAddress == 0x3c || i2cAddress == 0x3d || i2cAddress == 0x34 ||
                                 i2cAddress == 0x7e || i2cAddress == 0x7f || (!vz90 && i2cAddress == cameraRead) ||
                                 (vz90 && (i2cAddress == 0x4e || i2cAddress == 0x4f)) ||
                                 eepromRead() || (eepromWrite() && (!(value & 2) || mgkeyEeprom.finish())) ||
                                 (!vz90 && i2cAddress == cameraWrite &&
                                  (th55 ? th55CameraModule.transfer(value & 1) :
                                          (!(value & 2) || cameraModule.finish())));
                if (ack) i2c[0] &= ~0x20;
                else i2c[0] |= 0x20;
                if (i2cAddress == 0x34 && codecByteCount == codecBytes.size()) {
                    codec.WriteControl(codecBytes[0], codecBytes[1]);
                    codecByteCount = 0;
                }
                if (i2cAddress == 0x7e && i2cWritePending) {
                    i2cOutput = i2cWriteByte;
                    i2cWritePending = false;
                    i2cOutputWritten = true;
                }
                if ((value & 8) && reading()) {
                    const auto count = i2c[8 / 4] & 0xf;
                    i2c[8 / 4] = count | (count << 4);
                    i2cReadRemaining = count + 1;
                }
                if (value & 2) {
                    i2cFirstByte = true;
                    codecByteCount = 0;
                }
                i2c[0x28 / 4] = 1;
            }
            break;
        case 0x0c:
            if (i2cFirstByte) {
                i2cAddress = value & 0xff;
                vz90I2cFirstData = true;
                if (eepromWrite()) mgkeyEeprom.begin();
                if (!vz90 && i2cAddress == cameraWrite) {
                    if (th55) th55CameraModule.begin();
                    else cameraModule.begin();
                }
                i2cFirstByte = false;
                i2cReadRemaining = 0;
                i2cWritePending = false;
                codecByteCount = 0;
            } else if (i2cAddress == 0x34 && codecByteCount < codecBytes.size()) {
                codecBytes[codecByteCount++] = value & 0xff;
            } else if (vz90 && i2cAddress == 0x3c) {
                if (vz90I2cFirstData) vz90OledBrightness = std::min(value & 0xff, 100u);
                vz90I2cFirstData = false;
            } else if (vz90 && i2cAddress == 0x4e) {
                if (vz90I2cFirstData) vz90GpioIndex = value & 3;
                else if (vz90GpioIndex) vz90Gpio[vz90GpioIndex] = value & 0xff;
                vz90I2cFirstData = false;
            } else if (!vz90 && i2cAddress == cameraWrite) {
                if (th55) th55CameraModule.write(value & 0xff);
                else cameraModule.write(value & 0xff);
            } else if (eepromWrite()) {
                mgkeyEeprom.write(value & 0xff);
            } else if (i2cAddress == 0x7e) {
                i2cWriteByte = value & 0xff;
                i2cWritePending = true;
            }
            break;
        case 0x1c:
            i2c[0x1c / 4] = value & 0xffff;
            // The EEPROM's address write can end without STOP before a combined read.
            if (!value && eepromWrite() && !i2cFirstByte) {
                if (!mgkeyEeprom.finish()) i2c[0] |= 0x20;
                i2cFirstByte = true;
            }
            break;
        case 0x20: i2c[0x20 / 4] = 0; break;
        case 0x28: i2c[0x28 / 4] &= ~value; break;
        case 0x2c:
            i2c[0] = 0;
            i2c[0x28 / 4] = 0;
            i2cAddress = 0;
            i2cFirstByte = true;
            i2cReadRemaining = 0;
            i2cWritePending = false;
            codecByteCount = 0;
            break;
        default: i2c[offset / 4] = value & 0xffff; break;
    }
    setInterrupt(irqI2c, i2c[0x28 / 4] & 1);
    return true;
}

void HheSoc::setCameraSource(const CameraSource* source) {
    if (cameraSource.disarm) cameraSource.disarm(cameraSource.context);
    cameraSource = source ? *source : CameraSource{};
    if (cameraFences && cameraSource.fence) cameraSource.fence(cameraSource.context, true);
}

void HheSoc::fenceCameraSource(bool fence) {
    const bool wasFenced = cameraFences != 0;
    if (fence) ++cameraFences;
    else if (cameraFences) --cameraFences;
    if (wasFenced != (cameraFences != 0) && cameraSource.fence)
        cameraSource.fence(cameraSource.context, cameraFences != 0);
}

bool HheSoc::cameraRegisters(uint32_t offset, bool write, uint32_t& value) {
    if ((offset & 3) || offset >= camera.size() * 4) return false;
    auto& word = camera[offset / 4];
    if (!write || offset / 4 != cameraControl) return reg(word, write, value);

    const uint32_t status = (word & (cameraDone | cameraMissed)) & ~value;
    word = (value & ~(cameraStart | cameraBusy | cameraDone | cameraMissed)) | status;
    if (value & cameraStart) {
        cameraDmaAddress = camera[cameraAddress];
        cameraDmaPixels = camera[cameraPixels];
        cameraRemainingNs = cameraPeriodNs;
    }
    if (cameraRemainingNs) word |= cameraBusy;
    setInterrupt(irqCamera, status != 0);
    return true;
}

bool HheSoc::transferCameraFrame() {
    static constexpr std::pair<uint32_t, uint32_t> sizes[] = {
        {160, 112}, {160, 120}, {176, 144}, {320, 240}, {352, 288}, {640, 480},
    };
    const auto size = std::find_if(std::begin(sizes), std::end(sizes), [&](const auto& dimensions) {
        const auto [width, height] = dimensions;
        return width * height == cameraDmaPixels ||
               (th55 && width * (height + 1) == cameraDmaPixels);
    });
    if (size == std::end(sizes) || (cameraDmaAddress & 31) ||
        !hheBufferRange(busMemory, cameraDmaAddress, cameraDmaPixels * 2, true)) return false;

    const auto [width, height] = *size;
    const uint32_t activePixels = width * height;
    cameraRgb.resize(activePixels * 3);
    if (cameraFences || !cameraSource.pull ||
        !cameraSource.pull(cameraSource.context, width, height, cameraFrame, cameraRgb.data()))
        cameraTestPattern(width, height, cameraFrame, cameraRgb.data());

    // CameraIF DMA puts the two half-width chroma planes before luma.
    const uint32_t uAddress = cameraDmaAddress;
    const uint32_t vAddress = uAddress + cameraDmaPixels / 2;
    const uint32_t yAddress = uAddress + cameraDmaPixels;
    for (uint32_t i = 0; i < activePixels; i += 64) {
        alignas(uint64_t) uint8_t y[64], u[32], v[32];
        for (unsigned j = 0; j < 64; j += 2) {
            const auto* a = cameraRgb.data() + 3 * (i + j);
            int y0, cb0, cr0, y1, cb1, cr1;
            cameraRgbToYcc(a, y0, cb0, cr0);
            cameraRgbToYcc(a + 3, y1, cb1, cr1);
            y[j] = uint8_t(y0);
            y[j + 1] = uint8_t(y1);
            u[j / 2] = uint8_t((cb0 + cb1 + 1) / 2);
            v[j / 2] = uint8_t((cr0 + cr1 + 1) / 2);
        }
        if (!memAccess<64, true>(busMemory, yAddress + i, y) ||
            !memAccess<32, true>(busMemory, uAddress + i / 2, u) ||
            !memAccess<32, true>(busMemory, vAddress + i / 2, v)) return false;
    }
    // CamLib v2 counts a trailing scanline in each DMA plane and skips it when copying.
    if (cameraDmaPixels > activePixels) {
        alignas(uint32_t) uint8_t line[640]{};
        if (!hheDmaCopy(busMemory, yAddress + activePixels, width, true, line)) return false;
        std::fill_n(line, width / 2, 128);
        if (!hheDmaCopy(busMemory, uAddress + activePixels / 2, width / 2, true, line) ||
            !hheDmaCopy(busMemory, vAddress + activePixels / 2, width / 2, true, line)) return false;
    }
    ++cameraFrame;
    return true;
}

void HheSoc::advanceCamera(uint64_t elapsedNs) {
    if (elapsedNs < cameraRemainingNs) {
        cameraRemainingNs -= elapsedNs;
        return;
    }
    cameraRemainingNs = 0;
    camera[cameraControl] &= ~cameraBusy;
    camera[cameraControl] |= transferCameraFrame() ? cameraDone : cameraMissed;
    setInterrupt(irqCamera, true);
}

void HheSoc::setUsbCable(bool attached) {
    const bool connected = usbConnected();
    usbCable = attached;
    updateUsbConnection(connected);
}

bool HheSoc::usbConnected() const {
    return usbCable && (usbPullUp || (systemGpio[0] & ~systemGpio[1] & gpioUsbPullUp));
}

bool HheSoc::usbListening() const {
    return usbConnected() && !(usbControl & 1) && (usb.mask & usbReset) && (usb.mask & 1);
}

void HheSoc::updateUsbConnection(bool wasConnected) {
    const bool connected = usbConnected();
    if (connected && !wasConnected) ++usb.enableCount;
    if (connected != wasConnected && usbNotify) usbNotify(usbNotifyContext);
}

void HheSoc::updateUsbIrq() {
    setInterrupt(irqUsb, !(usbControl & 1) && (usb.status & usb.mask));
    if (usbNotify) usbNotify(usbNotifyContext);
}

void HheSoc::resetUsbDma() {
    usb.dma = {};
    setInterrupt(irqMemoryStickDma + usbDmaIn, false);
    setInterrupt(irqMemoryStickDma + usbDmaOut, false);
}

void HheSoc::resetUsbBus() {
    usb.endpoints = {};
    usb.control = {};
    resetUsbDma();
    usb.address = usb.request = usb.requestValue = 0;
    usb.configured = 0;
    usb.standardStatus = false;
    usb.status = usbReset;
    updateUsbIrq();
}

UsbDevicePort HheSoc::usbDevicePort() {
    static const UsbDevicePort::Operations ops{
        [](void* p) {
            auto& soc = *static_cast<HheSoc*>(p);
            if (!soc.usbListening()) return false;
            soc.resetUsbBus();
            return true;
        },
        [](void*) { return false; },
        [](void* p) { return static_cast<HheSoc*>(p)->usbConnected(); },
        [](void* p) { return static_cast<HheSoc*>(p)->usbListening(); },
        [](void*) { return false; },
        [](void* p) { return static_cast<HheSoc*>(p)->usb.enableCount; },
        [](void* p) { return static_cast<HheSoc*>(p)->usb.address; },
        [](void* p, void (*fn)(void*), void* ctx) {
            auto& soc = *static_cast<HheSoc*>(p);
            soc.usbNotify = fn;
            soc.usbNotifyContext = ctx;
        },
        [](void* p, const uint8_t* data) { return static_cast<HheSoc*>(p)->usbSetup(data); },
        [](void* p, const uint8_t* data, unsigned size) { return static_cast<HheSoc*>(p)->usbOut(0, data, size); },
        [](void* p, uint8_t* data, unsigned* size) { return static_cast<HheSoc*>(p)->usbIn(0, data, size, false); },
        [](void* p, uint8_t ep, const uint8_t* data, unsigned size) {
            return static_cast<HheSoc*>(p)->usbOut(ep, data, size);
        },
        [](void* p, uint8_t ep, uint8_t* data, unsigned* size) {
            return static_cast<HheSoc*>(p)->usbIn(ep & 15, data, size, false);
        },
        [](void* p, uint8_t ep, unsigned* size) {
            return static_cast<HheSoc*>(p)->usbIn(ep & 15, nullptr, size, true);
        },
    };
    return {this, ops};
}

UsbPacketResult HheSoc::usbSetup(const uint8_t* data) {
    if (!usbListening()) return UsbPacketResult::Disabled;
    auto& control = usb.control;
    control[0] = control[1] = control[4] = control[5] = 0;
    for (unsigned i = 0; i < 8; ++i)
        control[4 + i / 4] |= uint32_t(data[i]) << (8 * (i % 4));
    usb.request = data[1];
    usb.requestValue = data[2];
    usb.standardStatus = data[0] == 0 && !data[6] && !data[7];
    control[1] = usbSetupReady;
    usb.status |= 1;
    updateUsbIrq();
    return UsbPacketResult::Ack;
}

UsbPacketResult HheSoc::usbOut(unsigned ep, const uint8_t* data, unsigned size) {
    if (!usbListening()) return UsbPacketResult::Disabled;
    if (ep != 0 && ep != 2 && ep != 5) return UsbPacketResult::Stall;
    if (ep && !usb.configured) return UsbPacketResult::Nak;
    auto* regs = ep ? usb.endpoints[ep - 1].data() : usb.control.data();
    if (size > (ep ? 64u : 8u)) return UsbPacketResult::Stall;
    if (regs[usbEpCommand] & usbStall) return UsbPacketResult::Stall;
    if (ep == 2) {
        auto& dma = usb.dma[1];
        const auto length = regs[usbEpCommand] & 0xffffu;
        if (!(regs[usbEpCommand] & usbStart) || !dma.active || size > length)
            return UsbPacketResult::Nak;
        std::array<uint8_t, 64> buffer{};
        if (size) std::copy_n(data, size, buffer.data());
        const bool ok = dma.peer == usbDmaOutFifo && size <= dma.length &&
                        hheDmaCopy(busMemory, dma.address, size, true, buffer.data());
        if (ok) {
            dma.address += size;
            dma.length -= size;
            regs[usbEpCommand] = usbStart | (length - size);
        }
        if (!ok || !dma.length || size < 64 || size == length) {
            dma.active = false;
            dma.status = ok ? msDmaDone : msDmaError;
            setInterrupt(irqMemoryStickDma + usbDmaOut, true);
            regs[usbEpCommand] = 0;
            if (ok) {
                regs[usbEpStatus] |= usbOutReady | size;
                usb.status |= bit(ep);
            }
            updateUsbIrq();
        }
        return ok ? UsbPacketResult::Ack : UsbPacketResult::Stall;
    }
    if ((regs[usbEpStatus] & usbOutReady) || (ep && !(regs[usbEpCommand] & usbOutReady)))
        return UsbPacketResult::Nak;
    auto* fifo = regs + (ep ? usbBulkFifo : 6);
    if (ep == 5) regs[usbBulkState] = 0;
    for (unsigned i = 0; i < size; ++i) {
        if (i % 4 == 0) fifo[i / 4] = 0;
        fifo[i / 4] |= uint32_t(data[i]) << (8 * (i % 4));
    }
    regs[usbEpStatus] |= usbOutReady | size;
    if (ep == 5 && size < 64) regs[usbEpCommand] &= ~usbOutReady;
    usb.status |= bit(ep);
    updateUsbIrq();
    return UsbPacketResult::Ack;
}

UsbPacketResult HheSoc::usbIn(unsigned ep, uint8_t* data, unsigned* size, bool peek) {
    if (!usbListening()) return UsbPacketResult::Disabled;
    if (ep > 4 || ep == 2) return UsbPacketResult::Stall;
    if (ep && !usb.configured) return UsbPacketResult::Nak;
    auto* regs = ep ? usb.endpoints[ep - 1].data() : usb.control.data();
    if (regs[usbEpCommand] & usbStall) return UsbPacketResult::Stall;
    if (!(regs[usbEpCommand] & usbStart)) return UsbPacketResult::Nak;
    const auto length = std::min(regs[usbEpCommand] & 0xffffu, ep && ep != 3 ? 64u : 8u);
    if (ep == 1 && length && !regs[usbBulkState]) return UsbPacketResult::Nak;
    if (peek) {
        *size = length;
        return UsbPacketResult::Ack;
    }
    const auto* fifo = regs + (ep == 3 ? 4 : ep ? usbBulkFifo : 8);
    for (unsigned i = 0; i < length; ++i) data[i] = fifo[i / 4] >> (8 * (i % 4));
    *size = length;
    if (!ep && usb.standardStatus && !length) {
        if (usb.request == 5) usb.address = usb.requestValue & 0x7f;
        if (usb.request == 9) {
            usb.configured = usb.requestValue;
            usb.status |= usbConfiguration;
        }
        usb.standardStatus = false;
    }
    regs[usbEpCommand] &= ~usbStart;
    if (ep == 1) regs[usbBulkState] = 0;
    if (ep == 1 && (regs[0] & 0xffff) > 64) {
        regs[0] = usbStart | ((regs[0] & 0xffff) - 64);
        transferUsbDma(usbDmaIn);
        return UsbPacketResult::Ack;
    }
    regs[usbEpStatus] |= usbStart;
    usb.status |= bit(ep);
    updateUsbIrq();
    return UsbPacketResult::Ack;
}

bool HheSoc::usbRegisters(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x08:
            if (write && (value & 1) && !(usbControl & 1)) {
                const auto generation = usb.enableCount + usbConnected();
                usb = {};
                usb.enableCount = generation;
                usbPullUp = 0;
                resetUsbDma();
            }
            reg(usbControl, write, value);
            break;
        case 0x10:
            if (write) usb.status &= ~value;
            else value = usb.status;
            break;
        case 0x14: reg(usb.mask, write, value); break;
        case 0x20:
            // The descriptor FIFO accepts a byte at once and is ready for the next one.
            if (!write) value = 0x200;
            return true;
        case 0x24: return read(usb.configured & 3, write, value);
        case 0x30: {
            const bool connected = usbConnected();
            reg(usbPullUp, write, value, 1);
            if (write) updateUsbConnection(connected);
            break;
        }
        default: {
            const auto ep = offset >> 8;
            auto* regs = usb.control.data();
            auto word = (offset - 0x80) / 4;
            if (ep) {
                if (ep > usb.endpoints.size()) return false;
                regs = usb.endpoints[ep - 1].data();
                word = (offset & 0xff) / 4;
                if (word >= usb.endpoints[0].size()) return false;
            } else if (offset < 0x80 || word >= usb.control.size()) return false;
            if (ep == 4 || ep == 5) {
                // Each access to the bulk FIFO advances by one word.
                auto& position = regs[usbBulkState];
                if (word == usbBulkFifo && write == (ep == 4)) {
                    if (position < usbBulkWords) reg(regs[usbBulkFifo + position++], write, value);
                    else if (!write) value = 0;
                    return true;
                }
                if (word == usbBulkState) {
                    if (!write) value = 0;
                    return true;
                }
                if (ep == 4 && word == usbEpCommand && write) position = 0;
            }
            if (write && word == usbEpStatus) {
                const auto ack = value & (usbStart | usbOutReady | usbSetupReady | usbStall);
                regs[word] &= ~ack;
                if (ack & usbOutReady) regs[word] &= ~0x7fu;
            } else {
                reg(regs[word], write, value);
            }
            if (write && ep == 1 && word == usbEpCommand) {
                regs[usbBulkState] = 0;
                transferUsbDma(usbDmaIn);
            }
            break;
        }
    }
    if (write) updateUsbIrq();
    return true;
}

bool HheSoc::usbDmaRegisters(uint32_t offset, bool write, uint32_t& value) {
    const auto channel = offset / 0x1000;
    if (channel != usbDmaIn && channel != usbDmaOut) return false;
    auto& dma = usb.dma[channel - usbDmaIn];
    const bool toUsb = channel == usbDmaIn;
    switch (offset % 0x1000) {
        case 0x00: return reg(toUsb ? dma.address : dma.peer, write, value);
        case 0x04: return reg(toUsb ? dma.peer : dma.address, write, value);
        case 0x08: return reg(dma.length, write, value);
        case 0x14: return reg(dma.config, write, value);
        case 0x18:
            if (!write) return read(dma.active, false, value);
            dma.active = value & 1;
            transferUsbDma(channel);
            return true;
        case 0x24:
        case 0x28:
            if (!write) return read(dma.status, false, value);
            dma.status &= ~value;
            setInterrupt(irqMemoryStickDma + channel, dma.status & (msDmaDone | msDmaError));
            return true;
        default: return false;
    }
}

void HheSoc::transferUsbDma(unsigned channel) {
    if (channel != usbDmaIn) return;
    auto& dma = usb.dma[0];
    auto& ep = usb.endpoints[0];
    if (!dma.active || !(ep[0] & usbStart) || ep[usbBulkState]) return;
    const auto count = std::min(ep[0] & 0xffffu, 64u);
    if (!count) return;
    // The DMA descriptor rounds the final short packet up to a word.
    const auto padded = std::min(dma.length, (count + 3) & ~3u);
    const bool ok = dma.peer == usbDmaInFifo && padded >= count &&
                    hheDmaCopy(busMemory, dma.address, padded, false, ep.data() + usbBulkFifo);
    if (ok) {
        ep[usbBulkState] = 1;
        dma.address += padded;
        dma.length -= padded;
        if (dma.length) return;
    } else {
        ep[usbEpCommand] &= ~usbStart;
    }
    dma.active = false;
    dma.status = ok ? msDmaDone : msDmaError;
    setInterrupt(irqMemoryStickDma + channel, true);
}

bool HheSoc::attachMemoryStick(std::unique_ptr<MemoryStickCard>&& card, bool inserted) {
    if (!card || !card->media.Present() || memoryStick->inserted) return false;
    memoryStick->releasePro();
    memoryStick->classic = std::move(card);
    memoryStick->resetCard();
    if (inserted) setMemoryStickInserted(true);
    return true;
}

bool HheSoc::attachMemoryStickPro(MsProStore&& store, bool inserted, bool writeProtected) {
    if (memoryStick->inserted || !store.sectors || !store.read || !store.write ||
        store.attribute.empty() || store.attribute.size() % 512) return false;
    memoryStick->classic.reset();
    memoryStick->releasePro();
    memoryStick->pro.Attach(std::move(store), writeProtected);
    if (inserted) setMemoryStickInserted(true);
    return true;
}

bool HheSoc::setMemoryStickInserted(bool inserted) {
    auto& host = *memoryStick;
    if (!host.attached() || host.inserted == inserted) return false;
    const auto command = host.transfer.command;
    const bool interrupted = host.transfer.active || host.transfer.queued ||
                             (host.transfer.error && (command & msDmaCommand));
    host.inserted = inserted;
    host.transfer = {};
    if (!inserted && interrupted) {
        host.transfer.command = command;
        host.transfer.error = msError;
        host.transfer.complete = true;
    }
    host.resetCard();
    if (host.dma.active) {
        host.dma.active = false;
        host.dma.status |= msDmaDone | msDmaError;
        setInterrupt(irqMemoryStickDma, true);
    }
    updateMemoryStickIrq();
    setExternal(memoryStickDetectLine, inserted);
    return true;
}

void HheSoc::detachMemoryStick() {
    if (memoryStick->inserted) setMemoryStickInserted(false);
    memoryStick->classic.reset();
    memoryStick->releasePro();
}

MemoryStickController* msCtrlrInitHhe(HheSoc& soc) { return msCtrlrInitForSlot(soc); }

bool HheSoc::memoryStickInserted() const { return memoryStick->inserted; }

void HheSoc::swapMemoryStickOnLoad(bool swap) { memoryStick->swapOnLoad = swap; }

void HheSoc::finishMemoryStickSwap() {
    if (!memoryStick->swapEject) return;
    memoryStick->swapEject = false;
    updateMemoryStickIrq();
    setInterrupt(irqMemoryStickDma, false);
    setExternal(memoryStickDetectLine, false);
}

MemoryStickCard* HheSoc::classicMemoryStick() { return memoryStick->classic.get(); }

const MemoryStickCard* HheSoc::classicMemoryStick() const { return memoryStick->classic.get(); }

MemoryStickProCard* HheSoc::memoryStickProCard() {
    return memoryStick->pro.Present() ? &memoryStick->pro : nullptr;
}

const MsProStore* HheSoc::proMemoryStick() const {
    return memoryStick->pro.Present() ? &memoryStick->pro.store : nullptr;
}

void HheSoc::updateMemoryStickIrq() {
    const auto& host = *memoryStick;
    setInterrupt(irqMemoryStick, (memoryStickControl & msIrqEnable) &&
                                 (host.transfer.complete || host.transfer.cardIrq));
}

bool HheSoc::memoryStickRegisters(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    auto& host = *memoryStick;
    auto& transfer = host.transfer;
    switch (offset) {
        case 0x00:
            if (!write) return read(transfer.command, false, value);
            transfer.command = uint16_t(value);
            transfer.queued = true;
            if (memoryStickControl & msStart) host.start(memoryStickControl & msWrite);
            break;
        case 0x08:
            if (size != 4) return false;
            if (!transfer.active || transfer.write != write || (transfer.command & msDmaCommand)) {
                if (!write) value = 0;
                return true;
            }
            if (!write) value = 0;
            for (unsigned i = 0; i < size; ++i) {
                if (transfer.position < transfer.length) {
                    if (write) transfer.buffer[transfer.position] = uint8_t(value >> (8 * i));
                    else value |= uint32_t(transfer.buffer[transfer.position]) << (8 * i);
                }
                ++transfer.position;
            }
            if (transfer.position == transfer.paddedLength()) host.finish();
            break;
        case 0x10: return read(host.status(), write, value);
        case 0x18:
            if (!write) return read(memoryStickControl, false, value);
            if (value & (msReset | msResetFifo)) transfer = {};
            if (value & msAck) host.acknowledge();
            memoryStickControl = value & (0xffff ^ (msReset | msResetFifo | msAck));
            if (memoryStickControl & msStart) host.start(memoryStickControl & msWrite);
            break;
        case 0x20: return reg(memoryStickMode, write, value, 0xffff);
        default: return false;
    }
    transferMemoryStickDma();
    updateMemoryStickIrq();
    return true;
}

bool HheSoc::memoryStickDmaRegisters(uint32_t offset, bool write, uint32_t& value) {
    auto& dma = memoryStick->dma;
    switch (offset) {
        case 0x00: return reg(dma.address, write, value);
        case 0x04: return reg(dma.length, write, value);
        case 0x08:
            if (!write) return read(dma.active, false, value);
            dma.active = value & 1;
            if (dma.active) {
                transferMemoryStickDma();
                updateMemoryStickIrq();
            }
            return true;
        case 0x0c:
            if (write && (value & 1)) dma.active = false;
            return read(0, write, value);
        case 0x14: return reg(dma.config, write, value);
        case 0x18:
            if (!write) return read(dma.status, false, value);
            dma.status &= ~value;
            setInterrupt(irqMemoryStickDma, dma.status & msDmaDone);
            return true;
        default: return false;
    }
}

void HheSoc::transferMemoryStickDma() {
    auto& host = *memoryStick;
    auto& dma = host.dma;
    auto& transfer = host.transfer;
    if (!dma.active || !(transfer.command & msDmaCommand) ||
        (!transfer.active && !transfer.complete && !transfer.error)) return;

    constexpr unsigned burst = 32;
    const uint32_t direction = transfer.write ? 0x23 : 0x03;
    bool ok = transfer.active && busMemory && dma.config == direction &&
              dma.length == transfer.length && !(dma.address % burst || dma.length % burst) &&
              memIsMemory(busMemory, dma.address, dma.length);
    for (unsigned i = 0; ok && i < dma.length; i += burst) {
        auto* bytes = transfer.buffer.data() + i;
        ok = transfer.write ? memAccess<burst, false>(busMemory, dma.address + i, bytes)
                            : memAccess<burst, true>(busMemory, dma.address + i, bytes);
    }
    dma.active = false;
    dma.status = msDmaDone | (ok ? 0 : msDmaError);
    setInterrupt(irqMemoryStickDma, true);
    if (ok) {
        transfer.position = transfer.length;
        host.finish();
    } else {
        transfer.active = false;
        transfer.error = msError;
        transfer.complete = true;
        transfer.cardIrq = false;
    }
}

void HheSoc::setPen(unsigned x, unsigned y, bool down) {
    down = down && !holdKey;
    // The scanner reports ADC coordinates with the axes reversed.
    const unsigned maxX = th55 ? 319 : 479, maxY = th55 ? 479 : 319;
    const unsigned sensorX = (maxX - std::min(x, maxX)) * 479 / maxX;
    const unsigned sensorY = (maxY - std::min(y, maxY)) * 319 / maxY;
    penX = 55 + (sensorX * 4096 + 1060) / 2120;
    penY = 110 + (sensorY * 4096 + 774) / 1548;
    if (down && !penDown) penPending = true;
    penDown = down;
    setInterrupt(irqPen, penPending && (penIrq & 1));
}

uint32_t HheSoc::powerInputs() const {
    uint32_t levels = gpioPowerInputs;
    if (battery.ExternalPower()) levels &= ~bit(dcInputLine);
    if (cradled) levels &= ~bit(cradleLine);
    if (cradled && battery.ChargeInProgress()) levels &= ~bit(chargeLine);
    if (!battery.ExternalPower() && !battery.Percent()) levels &= ~bit(lowBatteryLine);
    return levels;
}

void HheSoc::setBattery(const BatteryPower& value, bool useCradle) {
    battery = value;
    cradled = battery.ExternalPower() && useCradle;
    const auto levels = powerInputs();
    for (const unsigned line : {lowBatteryLine, dcInputLine, cradleLine, chargeLine})
        setExternal(line, !(levels & bit(line)));
}

bool HheSoc::setRemoteSample(bool connected, unsigned sample) {
    if (!vz90 || sample > 0xfff || (!connected && sample)) return false;
    if (vz90RemoteConnected == connected && vz90RemoteSample == sample) return true;
    vz90RemoteConnected = connected;
    vz90RemoteSample = sample;
    setExternal(vz90RemoteLine, true);
    setExternal(vz90RemoteLine, false);
    return true;
}

void HheSoc::setHeadphones(bool in) {
    headphones = in;
    setExternal(headphoneLine, in);
}

uint32_t HheSoc::batterySample() const {
    // A 3.4–4.09 V battery and the UX50's 100k/220k divider into a 3.0 V ADC.
    const uint32_t sample = 800 + battery.Percent() * 160 / 100;
    return sample + (cradled ? 22 : battery.ExternalPower() ? 7 : 0);
}

AttentionState HheSoc::attention() const {
    const uint32_t lit = systemGpio[0] & ~systemGpio[1];
    // SonyDAL uses expander bits 3 and 5 for the stock power and charge indicators.
    const bool green = i2cOutputWritten ? !(i2cOutput & bit(3)) : lit & gpioPowerLed;
    const bool amber = i2cOutputWritten ? !(i2cOutput & bit(5)) : lit & gpioChargeLed;
    return {uint8_t(amber ? AttentionState::amber : green ? AttentionState::green : 0),
            false, bool(lit & gpioTallyLed)};
}

void HheSoc::setKey(unsigned keyId, bool down) {
    const auto& buttons = vz90 ? vz90ScannerKeys : th55 ? th55ScannerKeys : scannerKeys;
    if (keyId == keyIdHold) {
        if (holdKey == down) return;
        holdKey = down;
        if (holdKey) {
            for (const auto key : buttons) setKey(key, false);
            setPen(0, 0, false);
        }
        return;
    }
    if (holdKey && down) return;

    if (!th55 && !vz90 && keyId >= keyIdGeofoxKeyboard && keyId - keyIdGeofoxKeyboard < std::size(uxScancodes)) {
        const auto code = uxScancodes[keyId - keyIdGeofoxKeyboard];
        queueKeyboardScancode(code | (down ? 0 : 0x80));
        return;
    }

    if (keyId == keyIdJogUp || keyId == keyIdJogDown) {
        if (down && (jogControl & jogEnable) &&
            jogNotches.push(keyId == keyIdJogUp, jogNotches.bytes.size()))
            setInterrupt(irqJog, true);
        return;
    }

    if (keyId == keyInvalid) return;
    const auto position = std::find(std::begin(buttons), std::end(buttons), keyId);
    if (position == std::end(buttons)) return;
    const auto mask = bit(position - std::begin(buttons));
    if (down == bool(keyState & mask)) return;
    keyState ^= mask;

    if (keyId == keyIdPower) {
        setExternal(powerKeyLine, down);
    } else if (!th55 && keyId == keyIdVoice) {
        setExternal(voiceKeyLine, down);
    } else if (keys[0x2c / 4] & keyScanEnable) {
        setInterrupt(irqKeys, true);
    }
}

bool HheSoc::queueKeyboardScancode(uint8_t code) {
    if (!code || code == 0xff) return false;
    if (holdKey && !(code & 0x80)) return true;
    if (!keyboard.push(code, keyboard.bytes.size())) return false;
    setExternal(keyboardLine, true);
    return true;
}

bool HheSoc::adcRegisters(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            if ((th55 || vz90) && !write) return read(adcCommand & ~1u, false, value);
            return reg(adcCommand, write, value, 0xffff);
        case 0x04:
            switch (adcCommand & ~1u) {
                case 0x9d22:
                    return read(th55 && penDown ? penY : 0, write, value);
                case 0x9d24:
                    return read(th55 && penDown ? penX : 0, write, value);
                case 0xaf22: return read(vz90 && penDown ? penY : 0, write, value);
                case 0xaf24: return read(vz90 && penDown ? penX : 0, write, value);
                case 0x0722: return read(penDown ? penY : 0, write, value);
                case 0x0724: return read(penDown ? penX : 0, write, value);
                case 0x1d28: return read(batterySample(), write, value);
                case 0x1d2e: return read(vz90 ? vz90RemoteSample : 0, write, value);
                case 0x1d20:
                case 0x1d2a:
                case 0x1d2c: return read(512, write, value);
                default: return read(0, write, value);
            }
        case 0x08:
            reg(penIrq, write, value);
            setInterrupt(irqPen, penPending && (penIrq & 1));
            return true;
        case 0x0c:
            if (write) {
                if (value & 1) {
                    penPending = false;
                    setInterrupt(irqPen, false);
                }
            } else {
                value = penDown ? 1 : 0;
            }
            return true;
        case 0x14:
            if (!write) value = 0;
            return true;
        default: return false;
    }
}

bool HheSoc::keyRegisters(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x10: return read(keyState, write, value);
        case 0x20: return read(keys[0x1c / 4] ? 2 : 0, write, value);
        case 0x24:
            if (write) {
                keys[offset / 4] = value & ~keyScanAck & 0xffff;
                if (value & keyScanAck) setInterrupt(irqKeys, false);
            } else {
                value = keys[offset / 4] | keyScanAck;
            }
            return true;
        case 0x2c:
            if (write && !(value & keyScanEnable)) setInterrupt(irqKeys, false);
            return reg(keys[offset / 4], write, value, 0xffff);
        case 0x34: return read(0, write, value);
        case 0x00:
        case 0x0c:
        case 0x14:
        case 0x18:
        case 0x1c:
        case 0x28:
        case 0x30: return reg(keys[offset / 4], write, value, 0xffff);
        default: return false;
    }
}

bool HheSoc::jogRegisters(uint32_t offset, bool write, uint32_t& value) {
    if (offset == 0) {
        const uint32_t status = jogNotches.count
            ? bit(4) | (jogNotches.bytes[jogNotches.head] ? bit(6) : 0) : 0;
        return read(status, write, value);
    }
    if (offset != 4) return false;
    if (write) {
        if (value & jogAck) jogNotches.pop();
        jogControl = value & ~jogAck & 0xffff;
        if (!(jogControl & jogEnable)) jogNotches = {};
        setInterrupt(irqJog, jogNotches.count != 0);
    } else {
        value = jogControl;
    }
    return true;
}

uint32_t HheSoc::audioRate() const {
    // AudioLibrary sets the sample-rate divider in clock register +0x18.
    switch ((clocks[0x18 / 4] >> 8) & 0xf) {
        case 1: return 24000;
        case 2: return 16000;
        case 3: return 12000;
        case 4: return 8000;
        case 8: return 44100;
        case 9: return 22050;
        case 11: return 11025;
        default: return 48000;
    }
}

bool HheSoc::audioRunning(unsigned channel) const {
    const unsigned base = channel * 4;
    return ((audio[audioControl + base] & audioRun) || audioDma[channel].drain) &&
           audio[audioLength + base] && (clocks[0x14 / 4] & 1) && (power[0x14 / 4] & 2);
}

AudioInputDemand HheSoc::audioInputDemand() const {
    if (dsp->recording && !dsp->paused) {
        return codec.InputDemand(!asleep, true, dsp->captureRate(), 1, 1,
                                 AudioInputRoute::internalMic, true);
    }
    return codec.InputDemand(!asleep && audioRunning(1), true, audioRate(), 1, 1,
                             AudioInputRoute::internalMic, true);
}

void HheSoc::advanceSound(uint64_t elapsedNs) {
    if (dsp->recording && !dsp->paused && dsp->captureBlocks) advanceDspCapture(elapsedNs);
    const bool dspPlaying = dsp->playing && !dsp->paused;
    const uint32_t period = tone[0x10 / 4] * queueHz, duty = tone[0x14 / 4] * queueHz;
    const bool beeping = (clockGates & toneGate) && (tone[1] & 1) &&
                         period > 2 * toneHz && duty && duty < period;
    const auto advanceDma = [&](uint64_t ns) {
        if (audioRunning(0)) advanceAudioDma(0, ns);
        if (audioRunning(1)) advanceAudioDma(1, ns);
    };

    if (!dspPlaying && (!audioQueue || (!beeping && !audioRunning(0)))) {
        advanceDma(elapsedNs);
        if (beeping) {
            const auto frames = ticks(elapsedNs, queueHz, toneFraction);
            tonePhase = (tonePhase + (frames % period) * toneHz) % period;
        }
        return;
    }

    while (elapsedNs) {
        const bool playing = audioRunning(0);
        if (!dspPlaying && !playing && !beeping) {
            advanceDma(elapsedNs);
            return;
        }
        const auto toFrame = (secondNs - toneFraction + queueHz - 1) / queueHz;
        const auto step = std::min(elapsedNs, toFrame);
        advanceDma(step);
        elapsedNs -= step;
        if (!ticks(step, queueHz, toneFraction)) continue;
        const uint32_t dspFrame = dspPlaying ? nextDspPlaybackFrame() : 0;
        if (!audioQueue) continue;
        const bool unmuted = !(systemGpio[1] & gpioAudioMute);
        const bool pcmActive = playing && (audio[(0xc4 - 0xc0) / 4] & 0x20);
        const auto speaker = vz90 ? Wm8750::SpeakerRoute::stereo : Wm8750::SpeakerRoute::differential;
        const uint32_t pcm = unmuted && (pcmActive || dspPlaying)
            ? codec.OutputFrame(dspPlaying ? dspFrame : audioFrame, headphones, 0x30, true, speaker)
            : 0;
        int32_t level = 0;
        if (beeping) {
            level = tonePhase < duty ? int32_t(uint64_t(period - duty) * 8192 / period)
                                     : -int32_t(uint64_t(duty) * 8192 / period);
            tonePhase += toneHz;
            if (tonePhase >= period) tonePhase -= period;
        }
        const auto left = uint16_t(std::clamp(int16_t(pcm) + level, -32768, 32767));
        const auto right = uint16_t(std::clamp(int16_t(pcm >> 16) + level, -32768, 32767));
        audioQueuePush(audioQueue, left | (uint32_t(right) << 16));
    }
}

void HheSoc::updateAudioIrq() {
    const auto active = [](uint32_t control) {
        return (control & audioIrqEnable) && (control & audioDone);
    };
    setInterrupt(irqAudio, active(audio[audioControl]) || active(audio[audioControl + 4]));
}

void HheSoc::advanceAudioDma(unsigned channel, uint64_t elapsedNs) {
    auto& dma = audioDma[channel];
    const unsigned controlReg = audioControl + 4 * channel;
    const auto length = audio[controlReg + 3];
    uint64_t frames = ticks(elapsedNs, audioRate(), dma.fraction);
    if (!frames) return;
    const auto demand = channel == 1
        ? codec.InputDemand(!asleep && audioRunning(1), true, audioRate(), 1, 1,
                            AudioInputRoute::internalMic, true)
        : AudioInputDemand{};
    bool completed = false;
    while (frames) {
        const unsigned count = std::min(frames, uint64_t(length - dma.position));
        const uint32_t start = audio[controlReg + 1 + dma.buffer] + 4 * dma.position;
        if (channel == 0) {
            const uint32_t address = start + 4 * (count - 1);
            audioFrame = 0;
            if (address <= dspRamBytes.size() - 4) {
                for (unsigned byte = 0; byte < 4; ++byte)
                    audioFrame |= uint32_t(dspRamBytes[address + byte]) << (byte * 8);
            }
        } else {
            for (unsigned sample = 0; sample < count; ++sample) {
                // The HHE capture word puts the right codec sample in its low half.
                const auto samples = codec.InputFrame(demand, 1);
                const auto frame = (samples << 16) | (samples >> 16);
                const uint32_t address = start + 4 * sample;
                if (address > dspRamBytes.size() - 4) continue;
                for (unsigned byte = 0; byte < 4; ++byte)
                    dspRamBytes[address + byte] = uint8_t(frame >> (byte * 8));
                dspRamDirty |= bit(address >> 10);
            }
        }
        frames -= count;
        dma.position += count;
        if (dma.position < length) continue;
        audio[controlReg] |= bit(dma.buffer);
        dma.buffer ^= 1;
        dma.position = 0;
        completed = true;
        if (dma.drain && !--dma.drain) {
            dma.fraction = 0;
            break;
        }
    }
    if (completed) updateAudioIrq();
}

bool HheSoc::audioRegisters(uint32_t offset, bool write, uint32_t& value) {
    if (offset == 0xd8 || offset == 0xdc) {
        const unsigned channel = (offset - 0xd8) / 4;
        if (write || (power[0x3c / 4] & 1)) return reg(dspAudioPosition[channel], write, value);
        return read(audioDma[channel].position, false, value);
    }
    if (offset == 0xe0 || offset == 0xf0) {
        auto& dma = audioDma[(offset - 0xe0) / 0x10];
        auto& control = audio[(offset - 0xc0) / 4];
        if (write) {
            if ((value & 0x80) || ((value & audioRun) && !(control & audioRun))) {
                dma = {};
                if (offset == 0xe0) audioFrame = 0;
            } else if ((control & audioRun) && !(value & audioRun) && audio[(offset - 0xc0) / 4 + 3]) {
                // The AudioLibrary waits for two more completions after requesting a stop.
                dma.drain = 2;
            }
            control = (value & 0xfffc) | (control & audioDone & ~value);
            updateAudioIrq();
        } else {
            value = control;
        }
        return true;
    }
    if (offset == 0xec || offset == 0xfc) {
        auto& dma = audioDma[(offset - 0xec) / 0x10];
        auto& length = audio[(offset - 0xc0) / 4];
        reg(length, write, value, 0xffff);
        if (write && dma.position >= length) {
            dma.position = 0;
            dma.fraction = 0;
        }
        return true;
    }
    if (offset == 0xc0 || offset == 0xc4) return reg(audio[(offset - 0xc0) / 4], write, value, 0xffff);
    if (offset >= 0xe4 && offset <= 0xf8) return reg(audio[(offset - 0xc0) / 4], write, value, 0xfffc);
    return false;
}

void HheSoc::updateDspIrq() {
    setInterrupt(irqDsp, (dspMailbox[7] & 1) && dspMailbox[8]);
}

void HheSoc::resetDspStream() {
    dsp = std::make_unique<DspStream>();
}

void HheSoc::dspReply(unsigned code, unsigned status, uint16_t first, uint16_t second) {
    const DspStream::Reply reply{uint16_t(code << 10 | status), first, second};
    if (!dspMailbox[8]) {
        dspMailbox[8] = reply.code;
        dspMailbox[9] = reply.first;
        dspMailbox[10] = reply.second;
        std::fill(dspMailbox.begin() + 11, dspMailbox.end(), 0);
    } else if (dsp->replyCount < dsp->replies.size()) {
        dsp->replies[dsp->replyCount++] = reply;
    }
    updateDspIrq();
}

void HheSoc::nextDspReply() {
    dspMailbox[8] = 0;
    if (dspPendingReply) {
        const auto reply = std::exchange(dspPendingReply, 0);
        dspReply(reply >> 10, reply & 0x3ff);
    } else if (dsp->replyCount) {
        const auto reply = dsp->replies.front();
        --dsp->replyCount;
        std::move(dsp->replies.begin() + 1, dsp->replies.begin() + 1 + dsp->replyCount,
                  dsp->replies.begin());
        dspReply(reply.code >> 10, reply.code & 0x3ff, reply.first, reply.second);
    }
    updateDspIrq();
}

void HheSoc::dspPlaybackRequest() {
    const auto request = (0x1a << 10) | 2;
    const auto end = dsp->replies.begin() + dsp->replyCount;
    if (dspMailbox[8] != request &&
        std::none_of(dsp->replies.begin(), end, [&](const auto& reply) { return reply.code == request; }))
        dspReply(0x1a, 2);
    dsp->requestCountdown = 1152;
}

void HheSoc::startDspPlayback() {
    dsp->playing = true;
    dsp->paused = false;
    dsp->requestCountdown = 1;
}

void HheSoc::stopDspPlayback() {
    if (dsp->playing) dspReply(0x1f, 0);
    dsp->playing = false;
    dsp->paused = false;
    dsp->requestCountdown = 0;
    dsp->compressedSize = dsp->position = dsp->frames = dsp->resamplePhase = 0;
    finishDspPlaybackData();
    dsp->playedFrames = 0;
    dsp->decoder = {};
}

void HheSoc::queueDspPlaybackData() {
    if (dsp->playbackAwaitingAck) return;
    const auto start = dspMailbox[1];
    const auto end = dspMailbox[2];
    if (!dsp->mp3 || start < 0x4000 || end < start || end > 0x6000) {
        dspReply(9);
        return;
    }
    const unsigned offset = (start - 0x4000) * 2;
    const unsigned length = (end - start) * 2 + ((dspMailbox[5] >> 1) & 1);
    if (!length || length > dspRamBytes.size() - offset || length > 4096 ||
        length > dsp->compressed.size() - dsp->compressedSize) {
        dspReply(9);
        return;
    }
    std::copy_n(dspRamBytes.data() + offset, length, dsp->compressed.data() + dsp->compressedSize);
    dsp->compressedSize += length;
    // The driver may stop at EOF as soon as the last command completes.
    dsp->playbackAwaitingAck = true;
}

void HheSoc::finishDspPlaybackData() {
    if (std::exchange(dsp->playbackAwaitingAck, false)) dspReply(9);
}

uint32_t HheSoc::nextDspPlaybackFrame() {
    if (dsp->position >= dsp->frames && dsp->mp3) {
        dsp->position -= dsp->frames;
        dsp->frames = 0;
        unsigned offset = 0;
        while (dsp->compressedSize - offset >= 4) {
            const auto* header = dsp->compressed.data() + offset;
            if (!hdr_valid(header)) {
                ++offset;
                continue;
            }
            const unsigned bytes = hdr_frame_bytes(header, 0);
            if (!bytes) {
                ++offset;
                continue;
            }
            const unsigned frameSize = bytes + hdr_padding(header);
            if (frameSize > dsp->compressedSize - offset) break;

            mp3dec_frame_info_t info{};
            const int frames = mp3dec_decode_frame(&dsp->decoder, header, frameSize, dsp->pcm.data(), &info);
            offset += frameSize;
            if (frames > 0) {
                dsp->frames = frames;
                dsp->channels = info.channels;
                dsp->rate = info.hz;
                break;
            }
        }
        dsp->compressedSize -= offset;
        if (offset) std::memmove(dsp->compressed.data(), dsp->compressed.data() + offset, dsp->compressedSize);
        if (!dsp->frames) finishDspPlaybackData();
    }
    if (dsp->requestCountdown && !--dsp->requestCountdown) {
        if (!dsp->playbackAwaitingAck && !dsp->frames) dspPlaybackRequest();
        else dsp->requestCountdown = 1152;
    }
    if (dsp->position >= dsp->frames) {
        if (!dsp->mp3) dspAudioPosition[0] = ++dsp->playedFrames / 1152;
        return 0;
    }
    const unsigned at = dsp->position * dsp->channels;
    const auto left = dsp->pcm[at] * int(dsp->leftVolume) / 1024;
    const auto right = dsp->pcm[at + dsp->channels - 1] * int(dsp->rightVolume) / 1024;
    dsp->resamplePhase += dsp->rate;
    dsp->position += dsp->resamplePhase / queueHz;
    dsp->resamplePhase %= queueHz;
    if (dsp->position >= dsp->frames && dsp->compressedSize < 4) finishDspPlaybackData();
    dspAudioPosition[0] = ++dsp->playedFrames / 1152;
    return uint16_t(std::clamp(left, -32768, 32767)) |
           (uint32_t(uint16_t(std::clamp(right, -32768, 32767))) << 16);
}

void HheSoc::finishDspCapture() {
    dspReply(0x11, 0, dsp->captureOffset - 0x1000);
    dsp->captureBlocks = dsp->captureSamples = 0;
}

void HheSoc::advanceDspCapture(uint64_t elapsedNs) {
    const unsigned channels = dsp->captureChannels();
    const unsigned samples = dsp->captureBlockFrames();
    const unsigned rate = dsp->captureRate();
    auto frames = ticks(elapsedNs, rate, dsp->fraction);
    if (!frames) return;
    const auto demand = audioInputDemand();
    while (frames && dsp->captureBlocks) {
        --frames;
        const auto samplesIn = codec.InputFrame(demand, 1);
        const auto offset = channels * dsp->captureSamples++;
        // Mono takes RINPUT1. A stereo block keeps codec left then right.
        dsp->capturePcm[offset] = int16_t(channels == 1 ? samplesIn >> 16 : samplesIn);
        if (channels == 2) dsp->capturePcm[offset + 1] = int16_t(samplesIn >> 16);
        ++dsp->capturedFrames;
        if (dsp->captureSamples != samples) continue;

        auto* destination = dspRamBytes.data() + dsp->captureOffset;
        unsigned bytes = 0;
        if (dsp->isAac()) {
            if (dsp->aacNeedsHistory) {
                std::array<uint8_t, hheDspCapture::AacEncoder::maxBlockBytes> discard{};
                for (unsigned i = 0; i < dsp->aacHistoryCount; ++i)
                    dsp->aac.encodeBlock(dsp->aacHistory[i].data(), channels, discard.data(), discard.size());
                dsp->aacNeedsHistory = false;
            }
            bytes = dsp->aac.encodeBlock(dsp->capturePcm.data(), channels, destination, 0x2000 - dsp->captureOffset);
            if (dsp->aacHistoryCount == dsp->aacHistory.size()) {
                dsp->aacHistory[0] = dsp->aacHistory[1];
                --dsp->aacHistoryCount;
            }
            auto& history = dsp->aacHistory[dsp->aacHistoryCount++];
            std::copy_n(dsp->capturePcm.begin(), samples * channels, history.begin());
        } else {
            bytes = hheDspCapture::imaBytesPerBlock(dsp->format);
            hheDspCapture::encodeImaBlock(dsp->capturePcm.data(), dsp->format, destination);
        }
        if (bytes) {
            const unsigned lastPage = (dsp->captureOffset + bytes - 1) >> 10;
            for (unsigned page = dsp->captureOffset >> 10; page <= lastPage; ++page) dspRamDirty |= bit(page);
        }
        dsp->captureOffset += bytes;
        dsp->captureSamples = 0;
        if (!--dsp->captureBlocks) dspReply(0x11, bytes ? 0 : 1, dsp->captureOffset - 0x1000);
    }
    dspAudioPosition[1] = dsp->capturedFrames * queueHz / (rate * 1024);
}

void HheSoc::dspCommand(uint32_t command) {
    switch (command) {
        case 1:
            if (dspMailbox[1] == 0) {
                if (dspMailbox[3] == 0x600) dsp->programWords = 0;
                dsp->programWords += dspMailbox[4];
            }
            break;
        case 3:
            // The UX50 mode 4 program occupies DSP words 0x0600 through 0x32ff.
            dsp->mp3 = dsp->programWords == 0x2d00;
            break;
        case 8:
            if (dspMailbox[1] == 1) {
                dspReply(8, 0, 1);
                dspReply(0x1f, 4);
                startDspPlayback();
            } else {
                dspReply(8, 0, 1);
                stopDspPlayback();
            }
            return;
        case 9:
            queueDspPlaybackData();
            return;
        case 0x0a: {
            const auto position = dspAudioPosition[dsp->recording ? 1 : 0];
            dspReply(command, 0, position >> 16, position);
            return;
        }
        case 0x0b:
            dsp->paused = dspMailbox[1] != 0;
            dspReply(command, 0, uint16_t(dspMailbox[1]));
            dspReply(0x1f, dsp->paused ? 0 : 4);
            return;
        case 0x0e:
            dsp->leftVolume = std::min(dspMailbox[1], 1024u);
            dsp->rightVolume = std::min(dspMailbox[2], 1024u);
            break;
        case 0x0f:
            // Ping completion precedes the boot-ready event.
            dspReply(2, 2);
            dspReply(5);
            return;
        case 0x10: {
            const bool start = dspMailbox[1] == 2;
            dspReply(command, 0, start ? 2 : 1);
            if (start) {
                dsp->format = uint16_t(dspMailbox[2]);
                dsp->recording = dsp->format <= 7 || dsp->isAac();
                dsp->paused = false;
                dsp->captureBlocks = dsp->captureSamples = dsp->aacHistoryCount = 0;
                dsp->aacNeedsHistory = false;
                dsp->capturedFrames = dsp->fraction = 0;
                dsp->aac.reset();
                dspReply(0x1e, 4);
            } else {
                if (dsp->captureBlocks) finishDspCapture();
                dsp->recording = false;
                dspReply(0x1e, 0);
            }
            return;
        }
        case 0x11:
            if (!dsp->recording || dspMailbox[1] != 0x4800 || !dspMailbox[2] ||
                dspMailbox[2] > dsp->captureBlockLimit() || dsp->captureBlocks) {
                dspReply(command, 1);
            } else {
                dsp->captureOffset = 0x1000;
                dsp->captureBlocks = dspMailbox[2];
            }
            return;
        case 0x13:
            dsp->paused = dspMailbox[1] != 0;
            // On resume the driver submits its next capture buffer when status is 1.
            dspReply(command, !dsp->paused && dsp->recording, uint16_t(dspMailbox[1]));
            if (dsp->paused && dsp->captureBlocks) finishDspCapture();
            dspReply(0x1e, dsp->paused ? 0 : 4);
            return;
        default:
            // The guest also uses the mailbox for silent synth and media modes.
            if (command > 0x1b) return;
            break;
    }
    dspReply(command);
}

bool HheSoc::dspRegisters(uint32_t offset, bool write, uint32_t& value) {
    if (offset >= dspMailbox.size() * 4) return false;
    const auto index = offset / 4;
    if (!write) {
        value = dspMailbox[index];
        return true;
    }
    if (!index) {
        if ((power[0x3c / 4] & 1) && value) dspCommand(value);
    } else if (index == 8 && !value) {
        nextDspReply();
    } else {
        dspMailbox[index] = value;
        updateDspIrq();
    }
    return true;
}

bool HheSoc::desRegisters(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            if (write && (value & bit(15))) {
                desWords.fill(0);
                desMode = 0;
            }
            return reg(desControl, write, value, 0x7fff);
        case 0x08: return reg(desMode, write, value);
        case 0x10: return read(0, write, value);
        case 0x18: {
            if (!write) return false;
            // MgSys submits four setup blocks before the separate, keyed ECB firmware upload.
            if (value >= 0x1500 && value <= 0x1503) return true;
            if (value != 0 && value != 1 && value != 0x10 && value != 0x11) return false;
            constexpr unsigned key = 0, input = 2, iv = 4, output = 6;
            // Register words hold the bytes in ARM memory order.
            const auto load = [&](unsigned index) {
                return (uint64_t(__builtin_bswap32(desWords[index])) << 32) |
                       __builtin_bswap32(desWords[index + 1]);
            };
            const auto store = [&](unsigned index, uint64_t data) {
                desWords[index] = __builtin_bswap32(uint32_t(data >> 32));
                desWords[index + 1] = __builtin_bswap32(uint32_t(data));
            };
            const auto data = load(input);
            const bool encrypt = value & 1;
            const bool chained = value & 0x10;
            if (encrypt) {
                store(output, frondDes::block(data ^ (chained ? load(output) : 0), load(key), true));
            } else {
                store(output, frondDes::block(data, load(key), false) ^ (chained ? load(iv) : 0));
                if (chained) store(iv, data);
            }
            return true;
        }
        default:
            return offset >= 0x40 && offset <= 0x5c &&
                   reg(desWords[(offset - 0x40) / 4], write, value);
    }
}

namespace {
constexpr uint32_t geDirectDone = bit(1), geListDone = bit(2), geError = bit(8);

struct GeSize {
    uint32_t width, height;
    explicit GeSize(uint32_t word) : width((word & 0xffff) + 1), height((word >> 16) + 1) {}

    bool fits(uint32_t pitch) const {
        return width <= pitch && uint64_t(width) * height <= HheSoc::edramSize / 2;
    }
};

uint32_t gePitch(uint32_t word) { return (word & 0xffff) + 1; }

bool geRange(ArmMem* mem, uint32_t base, uint32_t pitch, GeSize size, unsigned bytes, bool write) {
    if (!mem || !size.fits(pitch)) return false;
    const uint64_t span = (uint64_t(pitch) * (size.height - 1) + size.width) * bytes;
    return span <= UINT32_MAX && base + span <= (uint64_t(1) << 32) &&
           hheBufferRange(mem, base, uint32_t(span), write);
}

uint16_t geReadPixel(ArmMem* mem, uint32_t address, unsigned bytes) {
    uint8_t pixel[2]{};
    memAccess(mem, address, bytes, false, pixel);
    return pixel[0] | (uint16_t(pixel[1]) << 8);
}

void geWritePixel(ArmMem* mem, uint32_t address, unsigned bytes, uint16_t value) {
    uint8_t pixel[]{uint8_t(value), uint8_t(value >> 8)};
    memAccess(mem, address, bytes, true, pixel);
}

uint16_t geRop(uint8_t op, uint16_t pattern, uint16_t src, uint16_t dst) {
    if (op == 0xcc) return src;
    uint16_t result = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (!(op & bit(i))) continue;
        result |= (i & 4 ? pattern : uint16_t(~pattern)) &
                  (i & 2 ? src : uint16_t(~src)) &
                  (i & 1 ? dst : uint16_t(~dst));
    }
    return result;
}

uint16_t geBlend(uint16_t src, uint16_t dst, uint32_t alpha) {
    const auto channel = [&](unsigned shift, unsigned mask) {
        return (((src >> shift & mask) * alpha + (dst >> shift & mask) * (255 - alpha) + 127) /
                255) << shift;
    };
    return channel(11, 31) | channel(5, 63) | channel(0, 31);
}

uint16_t geRgb565(uint8_t y, int u, int v, bool fullRange) {
    const int luma = fullRange ? y * 256 : 298 * std::max(0, int(y) - 16);
    auto clamp = [](int colour) { return std::clamp((colour + 128) >> 8, 0, 255); };
    return ((clamp(luma + (fullRange ? 359 : 409) * v) & 0xf8) << 8) |
           ((clamp(luma - (fullRange ? 88 : 100) * u - (fullRange ? 183 : 208) * v) & 0xfc) << 3) |
           (clamp(luma + (fullRange ? 454 : 516) * u) >> 3);
}
}

void HheSoc::geFinish(uint32_t status) {
    geStatus |= status;
    setInterrupt(irqGe, geStatus & geControl);
}

bool HheSoc::geRaster(const GePacket& p) {
    const unsigned opcode = p[0] & 7;
    const uint8_t rop = p[0] >> 8;
    const bool stretch = opcode == 6, blend = opcode == 4, masked = opcode == 3;
    // The DAL's CA packet without a second address fills the surface in word 2.
    const bool fill = opcode == 2 && rop == 0xca && p[4] == 0 && p[5] == 0;
    // The destination comes first, as in the masked copy to the LCD frame.
    const GeSize target(p[3]), source(stretch ? p[6] : p[3]);
    // Stretch uses byte samples on each surface with its planar flag set.
    const unsigned targetBytes = stretch ? ((p[0] & bit(11)) ? 1 : 2) : ((p[0] & 0x18) ? 2 : 1);
    const unsigned sourceBytes = stretch ? ((p[0] & bit(15)) ? 1 : 2) : targetBytes;
    const uint32_t targetPitch = gePitch(p[1]), sourcePitch = gePitch(p[4]);
    const uint32_t targetAddr = p[2], sourceAddr = p[5];
    const bool needSource = !fill && (stretch || blend || ((rop ^ (rop >> 2)) & 0x33));
    const bool needTarget = !fill && (masked || blend || (!stretch && ((rop ^ (rop >> 1)) & 0x55)));
    if (!geRange(busMemory, targetAddr, targetPitch, target, targetBytes, true) ||
        (needSource && !geRange(busMemory, sourceAddr, sourcePitch, source, sourceBytes, false)))
        return false;

    const GeSize maskSize(((target.height - 1) << 16) | ((target.width - 1) / 8));
    if (masked && !geRange(busMemory, p[6], maskSize.width, maskSize, 1, false)) return false;

    const uint32_t xScale = p[7] & 0xffff, yScale = p[7] >> 16;
    const uint64_t sourceEnd = sourceAddr + (uint64_t(sourcePitch) * (source.height - 1) + source.width) * sourceBytes;
    const uint64_t targetEnd = targetAddr + (uint64_t(targetPitch) * (target.height - 1) + target.width) * targetBytes;
    const bool overlap = needSource && sourceAddr < targetEnd && targetAddr < sourceEnd;
    std::vector<uint16_t> savedSource;
    if (overlap) {
        savedSource.reserve(source.width * source.height);
        for (uint32_t y = 0; y < source.height; ++y)
            for (uint32_t x = 0; x < source.width; ++x)
                savedSource.push_back(geReadPixel(busMemory, sourceAddr + (y * sourcePitch + x) * sourceBytes, sourceBytes));
    }

    for (uint32_t y = 0; y < target.height; ++y) {
        const uint32_t sy = stretch ? std::min((y * yScale) >> 8, source.height - 1) : y;
        for (uint32_t x = 0; x < target.width; ++x) {
            const uint32_t sx = stretch ? std::min((x * xScale) >> 8, source.width - 1) : x;
            const uint32_t address = targetAddr + (y * targetPitch + x) * targetBytes;
            uint16_t pixel = uint16_t(p[7]);
            if (needSource) {
                pixel = overlap ? savedSource[sy * source.width + sx]
                                : geReadPixel(busMemory, sourceAddr + (sy * sourcePitch + sx) * sourceBytes, sourceBytes);
            }
            const uint16_t previous = needTarget ? geReadPixel(busMemory, address, targetBytes) : 0;
            if (blend) {
                pixel = geBlend(pixel, previous, p[7] & 0xff);
            } else if (masked) {
                const uint32_t maskAddress = p[6] + y * maskSize.width + x / 8;
                const bool selected = geReadPixel(busMemory, maskAddress, 1) & bit(7 - x % 8);
                // GE2D.prc uses E8 with a packed one-bit stencil and an all-ones colour mask.
                pixel = selected ? (rop == 0xe8 ? pixel : geRop(rop, uint16_t(p[7]), pixel, previous)) : previous;
            } else if (!fill && !stretch) {
                pixel = geRop(rop, uint16_t(p[7]), pixel, previous);
            }
            geWritePixel(busMemory, address, targetBytes, pixel);
        }
    }
    return true;
}

bool HheSoc::geYuv(const GePacket& p) {
    const unsigned format = (p[0] >> 4) & 3;
    const bool display = (p[0] & 7) == 1;
    const uint32_t yPitch = gePitch(p[4]), chromaPitch = (yPitch + 1) / 2;
    const unsigned chromaYShift = format == 3 ? 1 : 0;
    // CameraIF's format 2 has the same full-range samples that go to the JPEG encoder.
    const bool fullRange = format == 2;
    GeSize size(p[3]);
    uint32_t targetAddr = p[2], targetPitch = gePitch(p[1]);
    if (display) {
        const auto screen = lcdScanout();
        if (!screen || screen->depth != 16) return false;
        const uint32_t x = p[2] & 0xffff, y = p[2] >> 16;
        if (x >= screen->width || y >= screen->height) return true;
        size.width = std::min(size.width, screen->width - x);
        size.height = std::min(size.height, screen->height - y);
        targetAddr = edramBase + screen->frame + 2 * (y * screen->width + x);
        targetPitch = screen->width;
    }
    const GeSize chroma(((size.height - 1) >> chromaYShift) << 16 | ((size.width - 1) / 2));
    if (!geRange(busMemory, targetAddr, targetPitch, size, 2, true) ||
        !geRange(busMemory, p[5], yPitch, size, 1, false) ||
        !geRange(busMemory, p[6], chromaPitch, chroma, 1, false) ||
        !geRange(busMemory, p[7], chromaPitch, chroma, 1, false))
        return false;

    for (uint32_t y = 0; y < size.height; ++y) {
        const uint32_t chromaOffset = (y >> chromaYShift) * chromaPitch;
        for (uint32_t x = 0; x < size.width; ++x) {
            const uint8_t luma = geReadPixel(busMemory, p[5] + y * yPitch + x, 1);
            const int u = geReadPixel(busMemory, p[6] + chromaOffset + x / 2, 1) - 128;
            const int v = geReadPixel(busMemory, p[7] + chromaOffset + x / 2, 1) - 128;
            geWritePixel(busMemory, targetAddr + 2 * (y * targetPitch + x), 2, geRgb565(luma, u, v, fullRange));
        }
    }
    return true;
}

bool HheSoc::geExecute(const GePacket& packet) {
    switch (packet[0] & 7) {
        case 0: return packet[0] == 0x80 || packet[0] == 0;
        case 1:
        case 7: return geYuv(packet);
        case 2:
        case 3:
        case 4:
        case 6: return geRaster(packet);
        default: return false;
    }
}

void HheSoc::geList(uint32_t address) {
    GePacket packet;
    geListWords = 0;
    // A list ends in a zero packet. The address must stay in physical RAM or ROM.
    for (unsigned i = 0; i < 4096; ++i) {
        if ((address & 3) || !hheBufferRange(busMemory, address, sizeof(packet), false) ||
            !memAccess<32, false>(busMemory, address, packet.data()))
            break;
        geListWords += packet.size();
        if (!packet[0]) {
            geFinish(geListDone);
            return;
        }
        if (!geExecute(packet)) break;
        ++geCommands;
        if (address > UINT32_MAX - sizeof(packet)) break;
        address += sizeof(packet);
    }
    geFinish(geError);
}

bool HheSoc::geRegisters(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            if (write) {
                geControl = value;
                setInterrupt(irqGe, geStatus & geControl);
            } else {
                value = geControl;
            }
            return true;
        case 0x04:
            if (write) {
                geStatus &= ~value;
                setInterrupt(irqGe, geStatus & geControl);
            } else {
                value = geStatus;
            }
            return true;
        case 0x08:
            if (write) {
                geListAddress = value;
                geList(value);
            } else {
                value = geListAddress;
            }
            return true;
        case 0x0c:
            if (!write) return false;
            ++geFifoWords;
            geFifo[geFifoCount++] = value;
            if (geFifoCount == geFifo.size()) {
                geFifoCount = 0;
                if (geExecute(geFifo)) {
                    ++geCommands;
                    geFinish(geDirectDone);
                } else {
                    geFinish(geError);
                }
            }
            return true;
        case 0x10:
            if (!write) return read(0, false, value);
            if (value & 1) geFifoCount = 0;
            return true;
        case 0x14: return reg(geDebugRegister, write, value);
        case 0x18: return read(geDebugRegister == 0 ? geFifoWords : geListWords, write, value);
        case 0x1c: return read(geStatus, write, value);
        default: return false;
    }
}

std::optional<HheSoc::LcdScanout> HheSoc::lcdScanout() const {
    if (!(lcd[0] & 1) || !frameOffset) return {};
    const auto mode = lcd[0x08 / 4] >> 28;
    if (mode < 0xd) return {};
    constexpr uint32_t depths[] = {8, 15, 16};
    return LcdScanout{*frameOffset, secondLayerOffset, (lcd[0x0c / 4] & 0x1ff) + 1,
                      (lcd[0x10 / 4] & 0x1ff) + 1, depths[mode - 0xd], secondLayerOffset};
}

uint8_t HheSoc::backlightLevel() const {
    if (asleep || holdKey) return 0;
    if (vz90) return vz90OledBrightness * 255 / 100;
    return std::max(0, 255 - int(backlightDuty * 30 / 16));
}

bool HheSoc::lcdRegisters(uint32_t offset, bool write, uint32_t& value) {
    if (offset == 0x04) {
        if (write) {
            lcd[1] &= ~value;
            setInterrupt(irqLcd, lcd[1] & 1);
        } else {
            value = lcd[1];
        }
        return true;
    }
    if (offset == 0x28) {
        if (!write) {
            value = 0;
            return true;
        }
        if (value & 2) secondLayerOffset = lcd[0x18 / 4] & (edramSize - 1);
        if ((value & 1) && (lcd[0] & 1)) {
            frameOffset = lcd[0x20 / 4] & (edramSize - 1);
            lcd[1] |= 1;
            setInterrupt(irqLcd, true);
        }
        return true;
    }
    return offset < lcd.size() * 4 && reg(lcd[offset / 4], write, value);
}

bool HheSoc::powerRegisters(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x10:
            if (write) power[0x14 / 4] = value & 1 ? bit(1) : 0;
            return reg(power[offset / 4], write, value);
        case 0x14: return read(power[offset / 4], write, value);
        case 0x1c:
            if (write) resetCause &= ~value;
            else value = resetCause;
            return true;
        case 0x20: return reg(wakeMask, write, value);
        case 0x34:
        case 0x38:
            if (write) {
                auto& status = power[0x3c / 4];
                if (offset == 0x34) {
                    const bool rebootDsp = (status & 1) && (value & bit(16));
                    status |= value;
                    if (rebootDsp) dspReply(5);
                } else {
                    status &= ~value;
                }
                if (!(status & 1)) {
                    dspMailbox.fill(0);
                    dspAudioPosition.fill(0);
                    dspPendingReply = 0;
                    resetDspStream();
                    updateDspIrq();
                }
            }
            return reg(power[offset / 4], write, value);
        case 0x3c: return read(power[offset / 4], write, value);
        case 0x44: return read(0x22300000, write, value);
        case 0x50: return reg(powerTransition, write, value, ~bit(16));
        case 0x54: return reg(sleepControl, write, value);
        case 0x58:
            if (write && !value && (sleepControl & 1)) {
                asleep = true;
                setCameraSource(nullptr);
            }
            return reg(sleepRequest, write, value);
        case 0x68:
            if (write) uniqueReady = value == 5;
            else value = uniqueReady ? 0x8000 : 0;
            return true;
        case 0x6c: return read(uint32_t(uniqueId), write, value);
        case 0x70: return read(uint32_t(uniqueId >> 32), write, value);
        default:
            return offset < power.size() * 4 && reg(power[offset / 4], write, value);
    }
}

bool HheSoc::takeReset() { return std::exchange(resetRequested, false); }

void HheSoc::resetFromIpl(bool waking) {
    setCameraSource(nullptr);
    if (doc) doc->Reset();
    if (vz90Doc) vz90Doc->Reset();
    if (vz90Cf && !waking) {
        vz90Cf->reset();
        setExternal(HheVz90Cf::irqNumber - externalFirst, false);
    }
    resetRequested = asleep = false;
    if (!waking) {
        if (th55) cfSlot[cfPower] = 0;
        resetBluetooth();
        uartHost->replaced();
        resetCause = 0;
        const auto usbGeneration = usb.enableCount + usbConnected();
        usbControl = usbPullUp = 0;
        usb = {};
        usb.enableCount = usbGeneration;
        updateUsbIrq();
        resetUsbDma();
        if (wifi) {
            cfSlot.fill(0);
            wifi->setPowered(false);
            updateCfIrq();
        }
        camera = {};
        cameraModule = {};
        th55CameraModule = {};
        cameraFrame = cameraRemainingNs = 0;
        cameraDmaAddress = cameraDmaPixels = 0;
        setInterrupt(irqCamera, false);
        dspMailbox.fill(0);
        dspAudioPosition.fill(0);
        dspPendingReply = 0;
        resetDspStream();
        updateDspIrq();
        memoryStickControl = memoryStickMode = 0;
        memoryStick->transfer = {};
        memoryStick->dma = {};
        memoryStick->resetCard();
        updateMemoryStickIrq();
        setInterrupt(irqMemoryStickDma, false);
    }
    wdControl = wdConfig = wdCounter = wdRemaining = 0;
    wdFraction = 0;
}

void HheSoc::clearRam() {
    std::fill(edramBytes.begin(), edramBytes.end(), 0);
    sramBytes.fill(0);
    dspRamBytes.fill(0);
    edramDirty.fill(UINT32_MAX);
    sramDirty = dspRamDirty = UINT32_MAX;
}

template <typename H>
void HheSoc::State(H& h, uint32_t version) {
    const auto fifoState = [&](Fifo& fifo) {
        h.DoBuffer(fifo.bytes.data(), fifo.bytes.size()).Do32(fifo.head).Do32(fifo.count);
    };
    const auto words = [&](auto& array) { h.DoBuffer32(array.data(), array.size()); };

    h.DoBuffer(edramBytes.data(), edramBytes.size()).DoBuffer(sramBytes.data(), sramBytes.size())
        .DoBuffer(dspRamBytes.data(), dspRamBytes.size());
    for (auto& uart : uarts) {
        h.Do32(uart.errors).Do32(uart.irLp).Do32(uart.divisor).Do32(uart.fraction)
            .Do32(uart.line).Do32(uart.control).Do32(uart.levels).Do32(uart.mask).Do32(uart.dma)
            .DoBool(uart.timeout).Do64(uart.txNs).Do64(uart.rxNs).Do8(uart.sending);
        fifoState(uart.rx);
        fifoState(uart.tx);
    }
    words(subLine);
    words(subMask);
    h.Do32(mainLine).Do32(mainMask).Do32(fastMask).Do32(extLine).Do32(extStatus).Do32(extMask)
        .Do32(timerControl).Do32(timerEnable).Do32(timerCompare).Do32(timerCounter).Do64(timerFraction)
        .DoBool(timerPending).Do32(rtcSeconds).Do32(rtcAlarm).Do32(rtcEnable).Do32(rtcWake)
        .Do32(rtcControl).DoBool(rtcPending).Do64(rtcFraction)
        .Do32(wdControl).Do32(wdConfig).Do32(wdCounter).Do32(wdRemaining).Do64(wdFraction)
        .DoBool(resetRequested).DoBool(asleep)
        .Do32(codeMHz).Do32(frequencyMHz).Do32(clockGates).Do32(resetCause).Do32(wakeMask)
        .Do32(powerTransition).Do32(sleepControl).Do32(sleepRequest).Do64(uniqueId).DoBool(uniqueReady);
    words(i2c);
    h.Do8(i2cAddress).DoBool(i2cFirstByte).Do32(i2cReadRemaining);
    fifoState(keyboard);
    h.Do32(usbControl).Do32(usbPullUp).Do32(memoryStickControl).Do32(memoryStickMode)
        .Do32(adcCommand).Do32(penIrq).Do16(penX).Do16(penY).DoBool(penDown).DoBool(penPending);
    words(keys);
    h.Do32(keyState).Do32(jogControl).DoBool(holdKey);
    fifoState(jogNotches);
    words(tone);
    h.Do32(backlightDuty);
    words(audio);
    h.Do32(audioDma[0].position).Do32(audioDma[0].buffer).Do32(audioDma[0].drain)
        .Do64(audioDma[0].fraction).Do32(dspBanks).Do32(dspBankControl).Do32(geControl).Do32(geStatus).Do32(geListAddress)
        .Do32(geDebugRegister).Do32(geFifoWords).Do32(geListWords);
    words(geFifo);
    h.Do32(geFifoCount).Do64(geCommands);
    words(lcd);
    uint32_t frame = frameOffset.value_or(UINT32_MAX);
    h.Do32(frame).Do32(secondLayerOffset);
    if constexpr (std::is_same_v<H, LoadChunkHelper<Chunk>>) {
        if (frame == UINT32_MAX) frameOffset.reset();
        else frameOffset = frame;
    }
    words(systemGpio);
    for (auto& port : gpio) words(port);
    words(bus);
    words(power);
    words(gates);
    words(clocks);
    words(pll0);
    words(pll1);
    words(speed);
    words(sdram);
    if (doc) doc->State(h);
    if (version >= 2) {
        words(auxiliaryTimerControl);
        h.Do8(i2cOutput).Do8(i2cWriteByte).DoBool(i2cWritePending).DoBool(i2cOutputWritten)
            .Do64(toneFraction).Do32(tonePhase);
    }
    if (version >= 3) {
        h.Do32(desControl).Do32(desMode);
        words(desWords);
        h.Do32(audioDma[1].position).Do32(audioDma[1].buffer).Do32(audioDma[1].drain)
            .Do64(audioDma[1].fraction).Do32(audioFrame);
        h.DoBuffer(codecBytes.data(), codecBytes.size()).Do8(codecByteCount);
        words(dspMailbox);
        words(dspAudioPosition);
        h.Do16(dspPendingReply);
    }
    if (version >= 4) {
        h.Do32(dsp->replyCount);
        for (auto& reply : dsp->replies) h.Do16(reply.code).Do16(reply.first).Do16(reply.second);
        h.Do32(dsp->programWords).DoBool(dsp->mp3).DoBool(dsp->playing).DoBool(dsp->recording)
            .DoBool(dsp->paused).Do16(dsp->format).Do16(dsp->leftVolume).Do16(dsp->rightVolume)
            .Do64(dsp->fraction).Do64(dsp->capturedFrames).Do32(dsp->captureBlocks)
            .Do32(dsp->captureOffset).Do32(dsp->captureSamples);
        for (auto& sample : dsp->capturePcm) h.Do16(sample);
        h.Do32(dsp->aacHistoryCount);
        for (auto& block : dsp->aacHistory)
            for (auto& sample : block) h.Do16(sample);
        if constexpr (std::is_same_v<H, LoadChunkHelper<Chunk>>) dsp->aacNeedsHistory = dsp->aacHistoryCount != 0;

        const auto decoderSample = [&](float& value) {
            uint32_t bits;
            static_assert(sizeof(bits) == sizeof(value));
            std::memcpy(&bits, &value, sizeof(bits));
            h.Do32(bits);
            if constexpr (std::is_same_v<H, LoadChunkHelper<Chunk>>) {
                std::memcpy(&value, &bits, sizeof(value));
                if (!std::isfinite(value) || std::abs(value) > 1e10f) value = 0;
            }
        };
        for (auto& channel : dsp->decoder.mdct_overlap)
            for (auto& value : channel) decoderSample(value);
        for (auto& value : dsp->decoder.qmf_state) decoderSample(value);
        h.Do32(dsp->decoder.reserv).Do32(dsp->decoder.free_format_bytes)
            .DoBuffer(dsp->decoder.header, sizeof(dsp->decoder.header))
            .DoBuffer(dsp->decoder.reserv_buf, sizeof(dsp->decoder.reserv_buf))
            .DoBuffer(dsp->compressed.data(), dsp->compressed.size()).Do32(dsp->compressedSize)
            .DoBool(dsp->playbackAwaitingAck);
        for (auto& sample : dsp->pcm) h.Do16(sample);
        h.Do32(dsp->frames).Do32(dsp->position).Do32(dsp->channels).Do32(dsp->rate)
            .Do32(dsp->resamplePhase).Do32(dsp->requestCountdown).Do64(dsp->playedFrames);
    }
    if (version >= 5) memoryStick->state(h);
    if (version >= 6) {
        words(usb.control);
        h.Do32(usb.dma[0].peer).Do32(usb.dma[1].peer);
        for (auto& endpoint : usb.endpoints) words(endpoint);
        for (auto& dma : usb.dma)
            h.Do32(dma.address).Do32(dma.length).Do32(dma.config).Do32(dma.status).DoBool(dma.active);
        h.Do32(usb.status).Do32(usb.mask).Do32(usb.configured).Do32(usb.enableCount)
            .Do8(usb.address).Do8(usb.request).Do8(usb.requestValue).DoBool(usb.standardStatus);
    }

}

bool HheSoc::StateValid() const {
    const auto fifoValid = [](const Fifo& fifo) {
        return fifo.head < fifo.bytes.size() && fifo.count <= fifo.bytes.size();
    };
    for (unsigned channel = 0; channel < audioDma.size(); ++channel) {
        const auto& dma = audioDma[channel];
        const auto length = audio[audioLength + 4 * channel];
        if (dma.position >= std::max(length, 1u) || dma.buffer > 1 || dma.drain > 2 ||
            dma.fraction >= secondNs) return false;
    }
    if (dsp->replyCount > dsp->replies.size() || dsp->compressedSize > dsp->compressed.size() ||
        dsp->frames > dsp->pcm.size() / 2 || dsp->position > dsp->frames + 1 || dsp->channels > 2 ||
        (dsp->frames && (!dsp->channels || dsp->rate < 8000 || dsp->rate > 48000)) ||
        dsp->resamplePhase >= queueHz || dsp->requestCountdown > 1152 || dsp->fraction >= secondNs ||
        dsp->leftVolume > 1024 || dsp->rightVolume > 1024 ||
        dsp->decoder.reserv < 0 || unsigned(dsp->decoder.reserv) > sizeof(dsp->decoder.reserv_buf) ||
        dsp->decoder.free_format_bytes != 0) return false;
    if (dsp->aacHistoryCount > dsp->aacHistory.size()) return false;
    if (dsp->recording && dsp->format > 7 && !dsp->isAac()) return false;
    if (dsp->captureBlocks) {
        if (!dsp->recording || dsp->captureOffset < 0x1000 || dsp->captureOffset >= 0x2000 ||
            dsp->captureBlocks > dsp->captureBlockLimit() ||
            dsp->captureSamples >= dsp->captureBlockFrames()) return false;
        if (!dsp->isAac() && dsp->captureBlocks >
            (0x2000 - dsp->captureOffset) / hheDspCapture::imaBytesPerBlock(dsp->format)) return false;
        if (dsp->isAac() && dsp->captureOffset != 0x1000) return false;
    }
    return frequencyMHz > 0 && frequencyMHz <= 127 && codeMHz <= 127 &&
           rtcFraction < secondNs && timerFraction < secondNs &&
           wdFraction < secondNs && wdRemaining < watchdogLoad && toneFraction < secondNs &&
           (!tonePhase || tonePhase < tone[0x10 / 4] * queueHz) &&
           codecByteCount <= codecBytes.size() &&
           geFifoCount <= geFifo.size() && (!frameOffset || *frameOffset < edramSize) &&
           secondLayerOffset < edramSize && fifoValid(keyboard) && fifoValid(jogNotches) &&
           std::all_of(uarts.begin(), uarts.end(), [&](const Uart& uart) {
               return fifoValid(uart.rx) && fifoValid(uart.tx);
           }) && memoryStick->valid() && (!doc || doc->StateValid());
}

template <typename T>
void HheSoc::Save(T& savestate) {
    const unsigned version = vz90 ? 10 : th55 ? 9 : 8;
    auto chunk = savestate.GetChunk(ChunkType::hheBoard, version);
    if (!chunk) return;
    SaveChunkHelper helper(*chunk);
    State(helper, version);
    bool wifiPresent = bool(wifi);
    helper.DoBool(wifiPresent);
    if (wifi) {
        auto bytes = wifi->save();
        helper.DoBuffer(cfSlot.data(), cfSlot.size()).Do32(uint32_t(bytes.size()))
            .DoBuffer(bytes.data(), bytes.size());
    }
    helper.DoBuffer32(camera.data(), camera.size()).Do64(cameraFrame).Do64(cameraRemainingNs)
        .Do32(cameraDmaAddress).Do32(cameraDmaPixels);
    cameraModule.State(helper);
    if (th55) {
        th55CameraModule.State(helper);
        mgkeyEeprom.State(helper);
        helper.Do8(cfSlot[0x28 / 4]);
    }
    if (vz90Doc) {
        vz90Doc->State(helper);
        vz90Cf->saveLoad(helper);
        mgkeyEeprom.State(helper);
        helper.DoBuffer(vz90Gpio.data(), vz90Gpio.size()).Do8(vz90GpioIndex)
            .Do8(vz90OledBrightness).DoBool(vz90I2cFirstData)
            .DoBool(vz90RemoteConnected).Do16(vz90RemoteSample);
    }
    codec.Save(savestate);
}

void HheSoc::Load(SavestateLoader<ChunkType>& loader) {
    uint32_t version = 0;
    auto chunk = loader.GetChunkOrFail(ChunkType::hheBoard, 10, "HHE board", version);
    if (!chunk) return;
    if (th55 != (version == 9) || vz90 != (version == 10)) {
        loader.NotifyError();
        return;
    }
    uartHost->replaced();
    setCameraSource(nullptr);
    LoadChunkHelper helper(*chunk);
    auxiliaryTimerControl = {};
    desControl = desMode = 0;
    desWords.fill(0);
    audioDma[1] = {};
    audioFrame = 0;
    codecBytes.fill(0);
    codecByteCount = 0;
    dspMailbox.fill(0);
    dspAudioPosition.fill(0);
    dspPendingReply = 0;
    resetDspStream();
    memoryStick->inserted = false;
    memoryStick->compatibleState = true;
    memoryStick->transfer = {};
    memoryStick->dma = {};
    memoryStick->resetCard();
    usb = {};
    State(helper, version);
    memoryStick->swapEject = std::exchange(memoryStick->swapOnLoad, false);
    codec.Load(loader);
    cfSlot.fill(0);
    bool wifiPresent = version == 7;
    if (version >= 8) helper.DoBool(wifiPresent);
    if (wifiPresent) {
        uint32_t size = 0;
        helper.DoBuffer(cfSlot.data(), cfSlot.size()).Do32(size);
        if (!size || size > HheWifiCf::maxSnapshotBytes) {
            loader.NotifyError();
            return;
        }
        std::vector<uint8_t> bytes(size);
        helper.DoBuffer(bytes.data(), bytes.size());
        attachWifi();
        if (!wifi->load(bytes.data(), size)) loader.NotifyError();
    } else if (wifi) {
        wifi->setPowered(false);
    }
    updateCfIrq();
    camera = {};
    cameraModule = {};
    th55CameraModule = {};
    cameraFrame = cameraRemainingNs = 0;
    cameraDmaAddress = cameraDmaPixels = 0;
    if (version >= 8) {
        helper.DoBuffer32(camera.data(), camera.size()).Do64(cameraFrame).Do64(cameraRemainingNs)
            .Do32(cameraDmaAddress).Do32(cameraDmaPixels);
        cameraModule.State(helper);
        if (!cameraModule.valid() || cameraRemainingNs > cameraPeriodNs ||
            bool(cameraRemainingNs) != bool(camera[cameraControl] & cameraBusy)) loader.NotifyError();
    }
    if (version == 9) {
        th55CameraModule.State(helper);
        mgkeyEeprom.State(helper);
        helper.Do8(cfSlot[0x28 / 4]);
        if (!th55CameraModule.valid() || !mgkeyEeprom.valid()) loader.NotifyError();
    }
    if (vz90Doc) {
        vz90Doc->State(helper);
        vz90Doc->InvalidateReads();
        vz90Cf->saveLoad(helper);
        mgkeyEeprom.State(helper);
        helper.DoBuffer(vz90Gpio.data(), vz90Gpio.size()).Do8(vz90GpioIndex)
            .Do8(vz90OledBrightness).DoBool(vz90I2cFirstData)
            .DoBool(vz90RemoteConnected).Do16(vz90RemoteSample);
        if (!vz90Doc->StateValid() || !vz90Cf->restore(cfSwapOnLoad) || !mgkeyEeprom.valid() ||
            vz90GpioIndex >= vz90Gpio.size() || vz90OledBrightness > 100 ||
            vz90RemoteSample > 0xfff || (!vz90RemoteConnected && vz90RemoteSample)) loader.NotifyError();
        setExternal(HheVz90Cf::irqNumber - externalFirst, vz90Cf->irq());
    }
    // The provider's HCI session stays outside checkpoints.
    resetBluetooth();
    setInterrupt(irqCamera, camera[cameraControl] & (cameraDone | cameraMissed));
    if (version < 2) {
        i2cOutput = 0xff;
        i2cWriteByte = 0;
        i2cWritePending = false;
        i2cOutputWritten = false;
        tonePhase = 0;
        toneFraction = 0;
    }
    if (!StateValid() || usb.address > 127) loader.NotifyError();
    updateUsbIrq();
    for (unsigned i = 0; i < usb.dma.size(); ++i)
        setInterrupt(irqMemoryStickDma + usbDmaIn + i, usb.dma[i].status & (msDmaDone | msDmaError));
    updateMemoryStickIrq();
    setInterrupt(irqMemoryStickDma, memoryStick->dma.status & msDmaDone);
    edramDirty.fill(UINT32_MAX);
    sramDirty = dspRamDirty = UINT32_MAX;
}

template void HheSoc::Save(Savestate<ChunkType>&);
template void HheSoc::Save(SavestateProbe<ChunkType>&);

bool HheSoc::registers(uint32_t pa, bool write, uint32_t& value) {
    const uint32_t block = pa & 0xffff0000;
    const uint32_t offset = pa & 0xffff;

    switch (block) {
        case 0x80000000: return interruptRegisters(offset, write, value);
        case 0x80010000: return timerRegisters(offset, write, value);
        case 0x80020000:
        case 0x80030000:
            // Suspend saves and restores the two unused timer controls.
            return offset == 0 && reg(auxiliaryTimerControl[(block >> 16) - 0x8002], write, value);
        case 0x80040000:
            switch (offset) {
                case 0x00:
                    if (write && (value & watchdogLoad) && (wdControl & watchdogRun)) {
                        wdRemaining = value & ~watchdogLoad;
                        wdFraction = 0;
                    }
                    return reg(wdCounter, write, value);
                case 0x04: return reg(wdConfig, write, value);
                case 0x08: return reg(wdControl, write, value);
                case 0x0c: return read(0, write, value);
                default: return false;
            }
        case 0x80050000: return rtcRegisters(offset, write, value);
        case 0x80060000:
        case 0x80070000:
        case 0x80080000:
        case 0x80090000: {
            const unsigned port = (block >> 16) - 0x8006;
            auto& uart = uarts[port];
            const bool hostModeWrite = !port && write && uartHost->hasPeer() &&
                                       (offset == 0x24 || offset == 0x28 || offset == 0x2c || offset == 0x30);
            const auto serialMode = hostModeWrite ? uartHost->mode(false) : HostUartMode{};
            const auto irMode = hostModeWrite ? uartHost->mode(true) : HostUartMode{};
            if (!uart.access(offset, write, value)) return false;
            if (port == bluetoothUart && hasBluetooth()) {
                if (!write && offset == 0x18 && !bluetoothCts) value &= ~bit(0);
                if (write && offset >= 0x24 && offset <= 0x34) bluetoothPinsChanged();
            }
            if (!port && uartHost->hasPeer()) {
                if (hostModeWrite) uartHost->modeChanged(serialMode, irMode);
                if (write && (offset == 0x1c || offset == 0x44)) uartHost->modemIrq &= ~value;
                if (!write && offset == 0x18) value = (value & ~bit(0)) | uartHost->flags();
                if (!write && (offset == 0x3c || offset == 0x40) && (uart.control & uartEnable))
                    value |= uartHost->modemIrq & (offset == 0x40 ? uart.mask : UINT32_MAX);
            }
            updateUartIrq(port);
            return true;
        }
        case 0x800b0000: return usbRegisters(offset, write, value);
        case 0x800f0000: return desRegisters(offset, write, value);
        case 0x80100000: return i2cRegisters(offset, write, value);
        case 0x80110000: return adcRegisters(offset, write, value);
        case 0x80120000: return keyRegisters(offset, write, value);
        case 0x80130000: return jogRegisters(offset, write, value);
        case 0x80140000:
            if (write && (offset == 4 || offset == 0x10)) tonePhase = toneFraction = 0;
            return offset < tone.size() * 4 && (vz90 || offset != 0x0c) &&
                   reg(tone[offset / 4], write, value, offset == 0 ? 0x7fff : 0xffff);
        case 0x80150000:
            return offset == 0 && reg(backlightDuty, write, value, 0xff);
        case 0x80160000:
            if (offset == 0x00 && write) {
                const bool connected = usbConnected();
                systemGpio[0] = value;
                bluetoothPinsChanged();
                updateUsbConnection(connected);
                return true;
            }
            if (offset == 0x04) {
                // The TH55 lens cover is open while its active-low input is clear.
                const uint32_t lensCover = th55 ? bit(9) : 0;
                if (write) {
                    const bool connected = usbConnected();
                    systemGpio[1] = value & ~(memoryStickDetect | gpioPowerInputs | gpioKeyInputs | bit(headphoneLine) | lensCover);
                    bluetoothPinsChanged();
                    updateUsbConnection(connected);
                } else {
                    uint32_t pressed = holdKey ? bit(25) : 0;
                    if (keyboard.count) pressed |= bit(keyboardLine);
                    if (keyState & bit((th55 || vz90) ? 7 : 3)) pressed |= bit(powerKeyLine);
                    if (!th55 && !vz90 && (keyState & bit(2))) pressed |= bit(voiceKeyLine);
                    value = (systemGpio[1] & ~(gpioPowerInputs | bit(headphoneLine) | memoryStickDetect | lensCover)) |
                            powerInputs() | (gpioKeyInputs & ~pressed);
                    if (!memoryStick->inserted) value |= memoryStickDetect;
                    if (!headphones) value |= bit(headphoneLine);
                    if (vz90) {
                        // Cold revision straps select the dedicated jog press input.
                        value = (value & ~(bit(3) | bit(9) | bit(15))) | bit(20);
                        if (!vz90RemoteConnected) value |= bit(9);
                    }
                }
                return true;
            }
            if (offset == 0x14) return reg(extMask, write, value);
            if (offset == 0x18) {
                if (write) {
                    const uint32_t cfLevels = bit(cfIrqLine) |
                        (vz90 ? bit(HheVz90Cf::irqNumber - externalFirst) : 0);
                    extStatus = (extStatus & ~value) | (extLine & cfLevels);
                }
                else value = extStatus;
                return true;
            }
            return offset < systemGpio.size() * 4 && reg(systemGpio[offset / 4], write, value);
        case 0x80180000:
            return offset < bus.size() * 4 && reg(bus[offset / 4], write, value);
        case 0x80190000: return audioRegisters(offset, write, value);
        case 0x801a0000: return dspRegisters(offset, write, value);
        case 0x801b0000:
            // The reset and sleep paths wait for the gate commands to clear.
            if (offset == 0x08) {
                if (!write) value = 0;
                return true;
            }
            return offset < gates.size() * 4 && reg(gates[offset / 4], write, value);
        case 0x801c0000: return geRegisters(offset, write, value);
        case 0x801d0000: return lcdRegisters(offset, write, value);
        case 0x801e0000: return cameraRegisters(offset, write, value);
        case 0x80200000:
            if (offset == 0x0c) {
                const bool hostModeWrite = write && uartHost->hasPeer() && ((clockGates ^ value) & uartGate);
                const auto serialMode = hostModeWrite ? uartHost->mode(false) : HostUartMode{};
                const auto irMode = hostModeWrite ? uartHost->mode(true) : HostUartMode{};
                reg(clockGates, write, value);
                if (hostModeWrite) uartHost->modeChanged(serialMode, irMode);
                if (write) {
                    bluetoothPinsChanged();
                    for (unsigned port = 0; port < uarts.size(); ++port) updateUartIrq(port);
                }
                return true;
            }
            return offset < clocks.size() * 4 && reg(clocks[offset / 4], write, value);
        case 0x80210000: return powerRegisters(offset, write, value);
        case 0x80220000:
            if (offset == 0x28 && write) {
                pll0[offset / 4] = value;
                bluetoothPinsChanged();
                return true;
            }
            // The DAL polls the apply command until it clears, including after writing 1.
            if (offset == 0x2c) {
                if (!write) value = 0;
                return true;
            }
            return offset < pll0.size() * 4 && reg(pll0[offset / 4], write, value);
        case 0x80240000:
            // SonyDAL waits for the speed apply request to clear.
            if (offset == 0x18) return reg(speed[offset / 4], write, value, ~bit(0));
            if (offset == 0x24) {
                reg(codeMHz, write, value, 0x7f);
                // Zero is used while switching clock sources. Keep the preceding rate then.
                if (write && codeMHz) frequencyMHz = codeMHz;
                return true;
            }
            return offset < speed.size() * 4 && reg(speed[offset / 4], write, value);
        case 0x80250000:
            if (offset == 0x2c) {
                if (!write) value = 0;
                return true;
            }
            return offset < pll1.size() * 4 && reg(pll1[offset / 4], write, value);
        case 0x80260000: {
            if (memoryStickDmaRegisters(offset, write, value) || usbDmaRegisters(offset, write, value)) return true;
            const unsigned port = offset / 0x1000;
            const unsigned word = (offset % 0x1000) / 4;
            return port < gpio.size() && word < gpio[port].size() && reg(gpio[port][word], write, value);
        }
        case 0x90000000:
            if ((th55 || vz90) && offset == 0 && !write) {
                // The AGA controller is ready and completes each SDRAM mode command.
                value = bit(4);
                if (sdram[1] == 1) value |= bit(8);
                if (sdram[1] == 2) value |= bit(9);
                return true;
            }
            return offset < sdram.size() * 4 &&
                   reg(sdram[offset / 4], write, value, offset == 0 ? ~bit(24) : UINT32_MAX);
        case 0x90010000:
            if (offset == 0xf000) return reg(dspBanks, write, value, 0xffff);
            if (offset == 0xf004) return reg(dspBankControl, write, value);
            return false;
        default: return false;
    }
}
