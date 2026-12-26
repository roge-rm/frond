#ifndef FROND_IMX1_BOOTSTRAP_H
#define FROND_IMX1_BOOTSTRAP_H

#include "arm_diagnostic.h"
#include <cstdint>
#include <vector>

#include "guest_memory.h"
#include "imx1_aitc.h"
#include "imx1_cgm.h"
#include "imx1_clie_board.h"
#include "imx1_gpio.h"
#include "imx1_eim.h"
#include "imx1_timer.h"
#include "imx1_uart.h"
#include "imx1_sysctrl.h"
#include "zodiac_ymf768.h"
#include "imx1_bta.h"
#include "imx1_reset.h"
#include "imx1_mmcsd.h"
#include "imx1_i2c.h"
#include "imx1_asp.h"
#include "imx1_pwm.h"
#include "imx1_watchdog.h"
#include "imx1_rtc.h"
#include "imx1_reference_time.h"

enum class Imx1BootstrapAccess { ok, command, unmapped, width, reservedBits, sideEffect, externalInput, memoryUnavailable, sequence, resetRequest, possibleWatchdogTimeout, busTimeout, argument };

struct Imx1PcmState {
    uint32_t remaining = 0, source = 0, pendingSource = 0, fifoWords = 0, status = 0;
    uint32_t control = 0, transmitControl = 0, clockControl = 0;
    uint64_t transmittedWords = 0;
    bool dmaActive = false;
};

// What a memory-to-memory DMA reaches outside SRAM and SDRAM: the graphics memory on CS5. check looks at one
// beat with nothing changed; move makes it. clocks is the HCLK periods one CS5 beat takes; false where the bus
// can't take one now. The DMA is a bus master, so CPU mode and permissions play no part.
class Imx1DmaExternal {
   public:
    virtual ~Imx1DmaExternal() = default;
    virtual bool owns(uint32_t address) const = 0;
    virtual Imx1BootstrapAccess check(uint32_t address, uint32_t size, bool write) const = 0;
    virtual void move(uint32_t address, uint32_t size, bool write, uint32_t& value) = 0;
    virtual bool clocks(uint32_t& perBeat) const = 0;
    // A whole transfer's end at once, for the ones that can take it; false or null sends it a beat at a time.
    // checkRange sets status to what check gives for the first beat of size bytes in [address, address + count)
    // that isn't ok, or ok. span gives that range's bytes to read or write in place, and written records the
    // count / size writes made through it as move records each one.
    virtual bool checkRange(uint32_t, uint32_t, uint32_t, bool, Imx1BootstrapAccess&) const { return false; }
    virtual uint8_t* span(uint32_t, uint32_t, bool) { return nullptr; }
    virtual void written(uint32_t, uint32_t, uint32_t) {}
};

// Startup memory/register subset. External pin samples require an explicit input source.
class Imx1Bootstrap {
   public:
    explicit Imx1Bootstrap(bool aspPx1HighFromReset = false, bool aspUSampleKnown = false, uint16_t aspUSample = 0,
                           GuestMemory::Allocator<uint8_t> allocator = {})
        : asp(aspPx1HighFromReset, aspUSampleKnown, aspUSample), sram(0x20000, allocator),
          sdram{Sdram(allocator), Sdram(allocator)} {}
    // Atomic execution-thread contact/sample replacement, with AITC preview.
    Imx1BootstrapAccess replaceAspPenInputs(const Imx1AspPenInputs& inputs, bool commit = true);
    bool aspPenWakePossible(const Imx1AspPenInputs& inputs) const;
    const Imx1AspPenInputs& aspPenInputs() const { return asp.currentPenInputs(); }
    void setAspUInput(uint16_t word) { asp.setUInput(word); }
    uint16_t aspUInput() const { return asp.currentUInput(); }
    uint32_t gpioInputSample(unsigned port) const { return gpio.inputSample(port); }
    void setMmcsdEmptySlot(bool enabled) { SourceChange change(*this); mmcsd.setEmptySlot(enabled); }
    // The card in the MMCSD slot, or null. Card detect is a GPIO input the caller drives. The card already
    // in, or a card a loaded state's card section resumes (stateCard), keeps its transfer and DMA. Returns
    // true when it does.
    bool attachMmcsdCard(VSD* card) {
        SourceChange change(*this);
        if (mmcsd.attachCard(card)) return true;
        cardDma = {};
        return false;
    }
    VSD* mmcsdCard() const { return mmcsd.card(); }
    uint32_t mmcsdCardPulled() const { return mmcsd.cardPulled(); }
    void setMmcsdCardPulled(uint32_t pulled) { mmcsd.setCardPulled(pulled); }
    // The card section: saved only while a card is in, so a state with the slot empty keeps the BOOT layout.
    static constexpr uint32_t cardStateVersion = Imx1Mmcsd::cardStateVersion;
    template <class A> void stateCard(A& a) {
        SourceChange change(*this);
        mmcsd.stateCard(a);
        a.Do32(cardDma.active).DoBuffer32(cardDma.moved, 11);
        a.Require(!(cardDma.active & ~otherDmaMask()), "card dma channel");
        for (unsigned n = 0; n < otherDmaChannels() && a.ok(); ++n)
            a.Require(!(cardDma.active & (1u << n)) || ((dmaChannels[n][3] & 1) && cardDma.moved[n] <= dmaChannels[n][2]),
                      "card dma count");
    }
    // The memory DMA section: saved only while a memory-to-memory transfer is under way, so other states keep
    // the BOOT layout.
    static constexpr uint32_t memoryDmaStateVersion = 1;
    bool memoryDmaBusy() const { return memoryDma.active != 0; }
    template <class A> void stateMemoryDma(A& a) {
        SourceChange change(*this);
        a.Do32(memoryDma.active).DoBuffer32(memoryDma.remaining, 11);
        a.Require(!(memoryDma.active & ~otherDmaMask()) && !(memoryDma.active & cardDma.active), "memory dma channel");
        for (unsigned n = 0; n < otherDmaChannels() && a.ok(); ++n)
            a.Require(!(memoryDma.active & (1u << n)) ||
                      ((dmaChannels[n][3] & 9) == 1 && memoryDma.remaining[n]), "memory dma count");
    }
    // The unaligned SAR/DAR mask: saved only while a bit is set, in a section of its own, so other states keep
    // the BOOT layout and load with it clear.
    static constexpr uint32_t unalignedDmaStateVersion = 1;
    bool dmaUnalignedSet() const { return dmaUnaligned != 0; }
    template <class A> void stateUnalignedDma(A& a) {
        SourceChange change(*this);
        a.Do32(dmaUnaligned);
        a.Require(dmaUnaligned && !(dmaUnaligned & ~0x3fffffu), "unaligned dma mask");
    }
    // Graphics memory for memory-to-memory DMA, or none. Not saved.
    void setDmaExternal(Imx1DmaExternal* external) { dmaExternal = external; }
    // Called with the physical address of each 4 KiB page a DMA transfer writes, so decoded code from it goes.
    void setDmaStoreHook(void (*hook)(void*, uint32_t), void* context) { dmaStoreHook = hook; dmaStoreContext = context; }
    // Called with each 16-bit word SSI1 finishes sending and its slot (0 the frame sync slot, then 1), in
    // HCLK order, so Exact and Fast give the same words. An underrun's repeated word counts too. Not saved.
    void setPcmOutput(void (*hook)(void*, uint16_t, unsigned), void* context) { pcmHook = hook; pcmContext = context; }
    // Moves the PCM output to another board, as a state load replaces this one.
    void takePcmOutput(const Imx1Bootstrap& old) {
        pcmHook = old.pcmHook;
        pcmContext = old.pcmContext;
        fmOutputMuted = old.fmOutputMuted;
        toneHook = old.toneHook;
        toneContext = old.toneContext;
    }
    // Leaves the YMF768's FM out of the PCM output's words, for music played on the host instead. The chip still
    // mixes each word, so its state and everything the guest sees stay the same. Not saved.
    void setFmOutputMuted(bool muted) { fmOutputMuted = muted; }
    // The Zodiac's YMF768 on CS4, off unless enableYmf768 is called. Its FM output is added to SSI1's words on
    // their way to the PCM output, and its interrupt drives GPIO B15 (low while asserted). Saved in its own
    // section (stateYmf768), so a state saved before it existed loads with the chip reset.
    // driveLine false leaves GPIO B15 where it is, for a state load.
    void enableYmf768(bool driveLine = true) {
        ymfEnabled = true;
        if (driveLine) ymfDriveLine();
    }
    bool ymf768Enabled() const { return ymfEnabled; }
    // One CPU byte access to 0x15000000 (index) or 0x15000001 (data).
    Imx1BootstrapAccess ymf768Access(uint32_t address, uint32_t size, bool write, uint32_t& value) {
        if (address != 0x15000000 && address != 0x15000001) return Imx1BootstrapAccess::unmapped;
        if (size != 1) return Imx1BootstrapAccess::width;
        SourceChange change(*this);
        if (write) ymf.write(address & 1, uint8_t(value));
        else {
            const uint64_t reads = ymf.readyRegisterReads();
            value = ymf.read(address & 1);
            if (ymf.readyRegisterReads() != reads) ymf.noteReadyRead(elapsedReference);
        }
        if (!ymfDriveLine()) return Imx1BootstrapAccess::sideEffect;
        return Imx1BootstrapAccess::ok;
    }
    static constexpr uint32_t ymf768StateVersion = Imx1Ymf768::stateVersion;
    template <class A> void stateYmf768(A& a) { ymf.state(a); }
    // The chip's power steps under way, saved after stateYmf768 only while ymf768().readyBusy().
    static constexpr uint32_t ymf768ReadyStateVersion = Imx1Ymf768::readyStateVersion;
    template <class A> void stateYmf768Ready(A& a) { ymf.stateReady(a); }
    const Imx1Ymf768& ymf768() const { return ymf; }
    bool pwmDriving() const { return pwm.driving(); }
    // The PWM's square wave and PERCLK1 in Hz, for a speaker on its output. The hook is called before each write to the
    // PWM, with the machine at the time of the write. Not saved.
    Imx1Pwm::Tone pwmTone(uint64_t& numerator, uint64_t& denominator) const;
    void setToneHook(void (*hook)(void*), void* context) { toneHook = hook; toneContext = context; }
    // The SSI1 frame rate in frames a second as numerator / denominator, 0 when the serial side isn't
    // running in the qualified two-slot internal-clock set-up: the System PLL over PERCLK3 and 128.
    void pcmFrameRate(uint64_t& numerator, uint64_t& denominator) const;
    // A GPIO port's register by index (0 DDIR, 1 OCR1, 7 DR, 8 GIUS, 9 SSR, 14 GPR, ...).
    uint32_t gpioRegister(unsigned port, unsigned index) const { return gpio.registerValue(port, index); }
    // The board's own parts. A Zodiac has none of the CLIÉ's and never reaches them.
    void setBoard(Imx1Board kind) {
        board = kind;
        i2c.setSplitStart(clieBoard());
        clie.setAsic(kind == Imx1Board::clieTjAsic);
    }
    bool clieBoard() const { return board != Imx1Board::zodiac; }
    const Imx1ClieBoard& clieState() const { return clie; }
    // HCLK periods up to and including the one with the next end of frame, UINT64_MAX with the LCD controller off.
    uint64_t clieFrameHclk() const {
        const uint64_t clocks = clie.frameQuietPerclk2();
        return clocks == UINT64_MAX ? clocks : imx1StepsUntilDivided(clocks, cgm.perclk2Divider(), perclk2Phase, cgm.busDivider());
    }
    void setClieSamples(const Imx1ClieBoard::Samples& samples) { SourceChange change(*this); clie.setSamples(samples); }
    // The keys held down, as Imx1ClieBoard::Key bits. The matrix columns on port A follow, with their interrupts.
    Imx1BootstrapAccess setClieKeys(uint32_t pressed);
    // Saved in its own section, only by a CLIÉ.
    static constexpr uint32_t clieStateVersion = Imx1ClieBoard::stateVersion;
    template <class A> void stateClie(A& a) {
        SourceChange change(*this);
        clie.state(a);
        // The stick's DMA goes through the card channels.
        a.Do32(cardDma.active).DoBuffer32(cardDma.moved, 11);
        a.Require(!(cardDma.active & ~otherDmaMask()), "stick dma channel");
        for (unsigned n = 0; n < otherDmaChannels() && a.ok(); ++n)
            a.Require(!(cardDma.active & (1u << n)) || ((dmaChannels[n][3] & 1) && cardDma.moved[n] <= dmaChannels[n][2]),
                      "stick dma count");
    }
    // The USB host's side: the cable, and a packet or bus event on the controller.
    void setClieUsbCable(bool attached) { SourceChange change(*this); clie.usbCable = attached; clieUsbPins(); }
    template <class Change> auto clieUsbHost(Change change) {
        SourceChange source(*this);
        const auto result = change(clie.usb);
        if (cardDma.active) usbDmaService();
        return result;
    }
    void setClieStick(Imx1MemoryStickPort* stick) { SourceChange change(*this); clie.stick = stick; }
    // The card in the TJ37's socket, and a change its owner makes to it between runs.
    void setClieCard(Imx1CardPort* card) { SourceChange change(*this); clie.card = card; }
    template <class Change> void clieCard(Change change) {
        SourceChange source(*this);
        change();
        clieCardLine();
    }
    void setClieCamera(Imx1CameraPort* camera) { SourceChange change(*this); clie.camera = camera; }
    void setLcdcContrastOnly(bool enabled) { lcdcContrastOnly = enabled; }
    uint32_t lcdcContrastPhase() const { return contrastPhase; }
    // LCDC PWMR (0x0020502c) as last written: on the Zodiac its contrast output sets the speaker volume.
    uint32_t lcdcContrastControl() const { return pwmr; }
    bool setRtcInitialTime(Imx1RtcTime time) { SourceChange change(*this); syncReference(); return rtc.initialise(time); }
    bool forwardRtc(uint64_t seconds) { SourceChange change(*this); syncReference(); return rtc.forwardSeconds(seconds); }
    bool rtcTimeOfDay(uint32_t& seconds, bool& dayPending) { syncReference(); return rtc.timeOfDay(seconds, dayPending); }
    bool setRtcTimeOfDay(uint32_t seconds, bool dayEvent) {
        SourceChange change(*this);
        syncReference();
        return rtc.setTimeOfDay(seconds, dayEvent);
    }
    void setI2cScenario(bool enabled) { SourceChange change(*this); i2c.setSingleMasterScenario(enabled); }
    void setI2cBus(Imx1I2cBus* bus) { SourceChange change(*this); i2c.setBus(bus); }
    void setI2cObserver(Imx1I2cObserver observer, void* context) { SourceChange change(*this); i2c.setObserver(observer, context); }
    const Imx1I2c& i2cState() const { return i2c; }
    const Imx1Eim& eimState() const { return eim; }
    // Where an infrared or serial peer attaches. unit is 1 or 2. The UARTs can change behind the board's
    // back from then on, so their interrupt inputs are no longer kept between calls.
    Imx1Uart& uart(unsigned unit) {
        runCache.uartShared = true;
        runCache.sourcesValid = false;
        return unit == 1 ? uart1 : uart2;
    }
    const Imx1Uart& uartState(unsigned unit) const { return unit == 1 ? uart1 : uart2; }
    // Host wiring between runs, without uart()'s shared mode: the RTS input level (low is active), and
    // a peer that takes the characters sent and sends its own (Imx1Uart::setSource). unit is 1 or 2.
    void setUartRts(unsigned unit, bool low) { SourceChange change(*this); (unit == 1 ? uart1 : uart2).setRts(low); }
    void setUartPeer(unsigned unit, Imx1UartTransmit transmit, Imx1UartPending pending, Imx1UartTake take, void* context) {
        SourceChange change(*this);
        auto& port = unit == 1 ? uart1 : uart2;
        port.setPeer(transmit, context);
        port.setSource(pending, take, context);
    }
    // The bit rate from the System PLL as it runs, PERCLK1's divider and the UART's own, 0 when the PLL has none.
    uint64_t uartBitsPerSecond(unsigned unit) const {
        const auto pll = cgm.systemPllActiveRatio();
        if (!pll.denominator) return 0;
        const uint64_t perclk1 = uint64_t(32768) * pll.numerator / pll.denominator / cgm.perclk1Divider();
        return uartState(unit).bitsPerSecond(perclk1);
    }
    uint32_t dmaResetRemainingHclk() const { return dmaResetClocks; }
    uint32_t pcmDmaRemaining() const { return dmaPcmActive ? dmaChannels[pcmDma()][2] - dmaPcmCount : 0; }
    uint64_t pcmTransmittedWords() const { return ssi1Transmitted; }
    uint16_t pcmLastTransmittedWord() const { return ssi1LastTransmitted; }
    Imx1PcmState pcmState() const {
        return {pcmDmaRemaining(), dmaPcmSource, dmaChannels[pcmDma()][0], ssi1TxCount, dmaStatus,
                ssi1Words[0], ssi1Words[1], ssi1Words[3], ssi1Transmitted, dmaPcmActive};
    }
    // True when the PCM DMA can still read these RAM bytes, so a write to them has to come at its own time.
    bool pcmDmaReads(uint32_t address, uint32_t size) const {
        if (!dmaPcmActive) return false;
        const uint64_t end = uint64_t(address) + size, length = dmaChannels[pcmDma()][2];
        return (address < dmaPcmSource + length && end > dmaPcmSource) ||
               (address < dmaChannels[pcmDma()][0] + length && end > dmaChannels[pcmDma()][0]);
    }
    // Host address of the 4 KiB page at pa when every access to it is a plain memory access with no side
    // effect: SRAM, or SDRAM in normal mode. Writes also need the page clear of the PCM DMA. Null otherwise.
    // For the Fast engine; an SDRAM bank that was never touched gets its zero contents here.
    uint8_t* plainPage(uint32_t pa, bool write) {
        if (write && pcmDmaReads(pa, 0x1000)) return nullptr;
        if (pa >= 0x00300000 && pa < 0x00320000) return sram.data() + (pa - 0x00300000);
        if (pa < 0x08000000 || pa >= 0x10000000) return nullptr;
        auto& s = sdram[(pa - 0x08000000) >> 26];
        const uint32_t offset = pa & 0x03fff000;
        if (!s.bytes || (s.control & 0xf0000000) != 0x80000000 || !s.modeSet || offset >= s.bytes) return nullptr;
        if (s.ram.empty()) s.ram.resize(s.bytes);
        return s.ram.data() + offset;
    }
    // What a read of timer 1 or 2's counter gives after cycles more CPU cycles in this clock mode, then hclk
    // HCLK cycles (bus wait clocks, charged after the CPU cycles), with nothing charged. Only for cycles in which
    // no timer reaches its compare value. False for any other access, or when the sum is too big to work out in
    // one piece. With sameUntil, also the most cycles (at least cycles) that give the same count and that this
    // call would take; the result holds for those until the board changes (changeCount).
    bool timerCountAfter(uint32_t address, uint32_t size, uint64_t cycles, uint32_t mode, uint32_t& value,
                         uint64_t hclk = 0, uint64_t* sameUntil = nullptr) const;
    // MMCSD STATUS as a read gives it after cycles more CPU cycles in this clock mode, then hclk HCLK cycles, with
    // nothing charged; the same sums as timerCountAfter. Only inside the board's quiet time. False when the sum is
    // too big to work out in one piece, the slot gives no STATUS, or the time is past an MMCSD event a read has to
    // see charged (Imx1Mmcsd::statusAfterPerclk2); MMCSD and DMA register reads go to the step then.
    bool mmcsdStatusAfter(uint64_t cycles, uint32_t mode, uint64_t hclk, uint32_t& value) const;
    // Fast's card lookahead (Imx1Mmcsd::hardQuietPerclk2): the quiet time runs past MMCSD events that only change
    // STATUS, so every STATUS read inside it has to go through mmcsdStatusAfter. Host side, not saved; Exact leaves
    // it off.
    void setMmcsdLookahead(bool on) { mmcsdLookahead = on; }
    // With the lookahead: an MMCSD command register write (Imx1Mmcsd::latchAfterPerclk2) or a DMA channel 0 to 9
    // address, count or request register write to an idle channel, after cycles more CPU cycles and then hclk
    // HCLK cycles, taken with nothing charged. Neither changes an interrupt line or what bounds the quiet time.
    // False leaves the write to access after a charge.
    bool cardRegisterLatch(uint32_t address, uint32_t value, uint64_t cycles, uint32_t mode, uint64_t hclk);
    bool mmcsdLookaheadOn() const { return mmcsdLookahead; }
    // Moves on whenever the board's state can have changed, and is never the same for two boards.
    uint64_t changeCount() const { return runCache.changes; }
    static bool timerCountAddress(uint32_t address) { return address == 0x00202010 || address == 0x00203010; }
    // Registers whose reads change nothing access commits but the GPIO port's accessed mark, and read the same
    // anywhere in a span where no interrupt line or input changes: the ASP status and FIFO pointers, GPIO and AITC.
    // The ASP's write pointer moves only where a slot completes, which ends the span.
    // Also CGM CSCR, the timers' control, prescaler, compare, capture and status (the count has its own path) and DMA
    // DISR and DIMR: reads that change nothing but a timer's status-read flag, which a charge in between leaves as is.
    // And the RTC's registers: reads only mark it used, and the span ends at its next second or sampling period.
    // And DMA's error registers DBTOSR, DRTOSR, DSESR and DBOSR (0x0020900c-18), which read 0 and change nothing.
    // And MMCSD STATUS: a read changes nothing, and the span ends where the clock stop or command in progress does.
    // And the rest of the MMCSD registers up to RES_FIFO, and DMA channels 0 to 9's registers: plain register reads,
    // and a RES_FIFO read takes the next halfword of a response that was all in at its command's start.
    static bool quietReadAddress(uint32_t address) {
        const uint32_t timer = address & ~0x1000u;
        return address == 0x0021501c || address == 0x00215034 || (address >= 0x00214000 && address <= 0x00214034 && !(address & 3)) ||
               (address >= 0x00209080 && address < 0x00209300 && !(address & 3) && (address & 0x3f) < 0x1c) ||
               Imx1Gpio::registerName(address) || Imx1Aitc::registerName(address) ||
               address == 0x0021b000 || (timer >= 0x00202000 && timer <= 0x00202014 && timer != 0x00202010 && !(timer & 3)) ||
               address == 0x00209004 || address == 0x00209008 || (address >= 0x0020900c && address <= 0x00209018 && !(address & 3)) || (Imx1Rtc::registerName(address) && !(address & 3));
    }
    Imx1BootstrapAccess clockStatus() const;
    const Imx1ReferenceTime& referenceTime() const { return elapsedReference; }
    bool referenceChargeSupported(uint64_t n, uint64_t d) const {
        auto next = elapsedReference; return next.add(n, d);
    }
    bool gpioOutputPattern(unsigned port, uint32_t inputs, uint32_t high, uint32_t low) const {
        return gpio.outputPattern(port, inputs, high, low);
    }
    bool cs5PinsSelected(bool acknowledge) const { return gpio.cs5PinsSelected(acknowledge); }
    // Stop mode (MC9328MX1RM 12.4.3): with SPEN and MPEN clear both PLLs are off and only CLK32 runs,
    // so the CPU and every module on HCLK or a PERCLK stand still. The System PLL goes on until the
    // CLK32 edges of SD_CNT have passed, 16 HCLK at least (table 12-5), and an interrupt before that
    // keeps it on. An asserted IRQ or FIQ turns both PLLs on again (table 12-3), locked 300 us at most
    // later (12.4.2), taken as the nine CLK32 periods the stop mode wake uses (the idle wake of the MCU PLL is one).
    bool systemStopArmed() const { return systemStop == stopArmed; }
    bool systemStopped() const { return systemStop >= stopStopped; }
    // Whether the CPU's clock is off: stopped, or on FCLK (clock mode 3) with the MCU PLL off or still
    // locking after a wake. Only stop mode leaves a CPU on FCLK without the MCU PLL.
    bool cpuClockHeld(uint32_t cpuClockMode) const {
        return systemStopped() || (cpuClockMode == 3 && (systemStopArmed() || cgm.mcuWakePending()));
    }
    // The step a waiting CPU's time passes in: one HCLK period, or one CLK32 period in stop mode.
    Imx1PllRatio busReferencePeriod() const {
        if (systemStopped()) return {1, 1};
        const auto rate = cgm.systemPllActiveRatio();
        return {uint64_t(rate.denominator) * cgm.busDivider(), uint32_t(rate.numerator)};
    }
    // Elapsed HCLK periods while the CPU waits, independently of retired instructions.
    void advanceHclkCycles(uint32_t cycles);
    // HCLK periods that can pass in one advance before a peripheral changes state.
    // 1 while a model is busy in a way that isn't worked out ahead.
    uint64_t idleQuietHclk() const;
    Imx1AitcPending interruptPending() const;
    bool mcuWakePending() const { return cgm.mcuWakePending(); }
    bool mcuEnabled() const { return cgm.mcuEnabled(); }
    bool wakeMcuFromInterrupt() {
        const auto lines = interruptLines();
        const bool asserted = lines.irq == Imx1AitcLine::asserted || lines.fiq == Imx1AitcLine::asserted;
        if (!asserted) return false;
        runCache.changes = RunCache::nextChange();
        if (systemStop == stopStopped) { cgm.wakePlls(); systemStop = stopWaking; }
        else if (systemStop == stopArmed) { cgm.wakePlls(); systemStop = stopRunning; }
        else cgm.wakeMcuPll();
        return true;
    }
    bool gpioWakePossible(unsigned port, uint32_t value, uint32_t known) const {
        auto pins = gpio;
        if (pins.driveInput(port, value, known) != Imx1GpioAccess::ok) return false;
        auto controller = aitc;
        setInterruptInputs(controller, i2c, rtc, timer1, timer2, asp, pwm, pins);
        return controller.irq() == Imx1AitcLine::asserted || controller.fiq() == Imx1AitcLine::asserted;
    }
    bool idleWakePossible() const {
        // Stopped, time goes on in CLK32 periods whatever can interrupt, so the RTC keeps the time.
        if (systemStop != stopRunning) return true;
        auto candidate = aitc;
        uint64_t sources = rtc.futureInterrupts() | asp.futureInterrupts() |
            (mmcsd.canInterrupt() ? uint64_t(1) << 35 : 0) |
            (timer1.canInterrupt() ? uint64_t(1) << 59 : 0) |
            (timer2.canInterrupt() ? uint64_t(1) << 58 : 0) |
            (uart1.busy() ? uint64_t(0x3f) << 25 : 0) | (uart2.busy() ? uint64_t(0x3f) << 19 : 0) |
            ((pcmDmaEndPossible() || memoryDmaEndPossible()) ? uint64_t(1) << 61 : 0);
        candidate.setInputs(sources, ~uint64_t(0));
        return watchdog.enabled() || candidate.irq() == Imx1AitcLine::asserted ||
               candidate.fiq() == Imx1AitcLine::asserted || ymfWakePossible();
    }
    // The YMF768's sequencer will assert its line and B15 low would reach the CPU through GPIO and AITC.
    bool ymfWakePossible() const {
        if (!ymfEnabled || ymf.interrupt()) return false;
        const auto pll = cgm.systemPllActiveRatio();
        if (ymf.clocksUntilChange(pll.numerator, pll.denominator) == UINT64_MAX) return false;
        auto pins = gpio;
        if (pins.transitionInput(1, 0, 0x8000) != Imx1GpioAccess::ok) return false;
        auto controller = aitc;
        setInterruptInputs(controller, i2c, rtc, timer1, timer2, asp, pwm, pins);
        return controller.irq() == Imx1AitcLine::asserted || controller.fiq() == Imx1AitcLine::asserted;
    }
    struct InterruptLines { Imx1AitcLine irq, fiq; };
    InterruptLines interruptLines() const;
    void connectCpuInterrupts() { cpuInterruptsConnected = true; }
    void setMcuRetuneScenario(bool enabled) { mcuRetuneScenario = enabled; cgm.setMcuRetuneScenario(enabled); }
    void setSystemPllScenario(bool enabled) { cgm.setSystemPllScenario(enabled); }
    bool setGpioInput(unsigned port, uint32_t value) { runCache.driveSettled = false; return gpio.setInput(port, value); }
    Imx1BootstrapAccess updateGpioInput(unsigned port, uint32_t value, uint32_t known);
    bool setGpioInputMasked(unsigned port, uint32_t value, uint32_t mask) {
        runCache.driveSettled = false;
        return gpio.setInputMasked(port, value, mask);
    }
    bool reserveGpioInput(unsigned port, uint32_t mask) { runCache.driveSettled = false; return gpio.reserveInput(port, mask); }
    // Preview permits a peripheral and its GPIO/AITC effects to commit together.
    Imx1BootstrapAccess driveGpioInput(unsigned port, uint32_t value, uint32_t known,
                                      bool commit = true, bool baseline = false);
    // True when driving port with these levels again leaves the pins as they are, the CPU's interrupt
    // lines are connected and the AITC gate passes now. A drive of the same known lane with either level
    // is then accepted too: only that lane's pad changes, no status bit can become unknown, and the gate
    // depends only on which inputs are known.
    bool gpioDriveAccepted(unsigned port, uint32_t value, uint32_t known) const;
    // True when a drive of the single pin in known is accepted at both levels: the last committed drive was on
    // that pin and is accepted again now, and the other level would leave every GPIO interrupt output as known.
    bool gpioDriveBothAccepted(unsigned port, uint32_t known) const;
    // The known part of sourceInputs, and of the GPIO ports' AITC inputs.
    uint64_t sourceKnown(const Imx1Asp& analog) const;
    static uint64_t gpioKnown(const Imx1Gpio& pins);
    // interruptGate with the CPU's lines connected, where only which inputs are known matters.
    Imx1BootstrapAccess connectedGate(const Imx1Gpio& pins) const;
    // True when the last committed drive was this one, so driving it again changes nothing.
    bool gpioDriveSettled(unsigned port, uint32_t value, uint32_t known) const {
        const auto& c = runCache;
        return c.driveSettled && port == c.drivePort && value == c.driveValue && known == c.driveKnown;
    }
    // One atomic external event, including all GPIO pending effects and the AITC gate.
    Imx1BootstrapAccess transitionGpioInputs(const uint32_t (&values)[4], const uint32_t (&masks)[4], bool commit = true);
    bool setGpioDInput(uint32_t value) { return setGpioInput(3, value); }
    void setRamMiB(uint32_t size);
    // FastBus CPU cycles are BCLK cycles; both BCLK and PERCLK1 derive from System PLL.
    void advanceFastBusCycles(uint32_t cycles) { advanceCpuCycles(cycles, 0, false); }
    bool cpuClockModeSupported(uint32_t mode, bool assumeSettled) const {
        if (mode == 0) return !cgm.systemRestartRemaining() &&
            referenceRatioSupported(cgm.systemPllActiveRatio().numerator);
        if (mode != 3 || !cgm.mcuClockReady(assumeSettled)) return false;
        return asynchronousRatioSupported(cgm.systemPllActiveRatio()) &&
            referenceRatioSupported(cpuMcuRatio().numerator);
    }
    // Faster speed: in clock mode 3 the CPU's FCLK runs num / den times the MCU PLL's, so it retires that many
    // times the instructions per guest second while HCLK, the PERCLKs, the timers and every bus wait keep their
    // own rates. FastBus (mode 0) runs the CPU on BCLK, the bus clock itself, and stays as it is. While a System
    // PLL restart is pending the charge goes in at the MCU PLL's own rate, which the restart count is kept in.
    // Not session state: the run sets it.
    void setCpuClockMultiplier(uint32_t num, uint32_t den) {
        if (!num || !den) num = den = 1;
        const uint64_t g = imx1Gcd(num, den);
        cpuClockNum = uint32_t(num / g);
        cpuClockDen = uint32_t(den / g);
        cgm.setFclkMultiplier(cpuClockNum, cpuClockDen);
    }
    uint32_t cpuClockMultiplierNum() const { return cpuClockNum; }
    uint32_t cpuClockMultiplierDen() const { return cpuClockDen; }
    // The CPU's clock in mode 3 as a ratio of the reference: the MCU PLL's times the multiplier.
    Imx1PllRatio cpuMcuRatio() const { return cpuMcuRatio(cgm); }
    Imx1PllRatio cpuMcuRatio(const Imx1Cgm& clocks) const {
        const auto rate = clocks.mcuPllTargetRatio();
        if (cpuClockNum == cpuClockDen || clocks.systemRestartRemaining()) return rate;
        uint64_t numerator = rate.numerator * cpuClockNum, denominator = uint64_t(rate.denominator) * cpuClockDen;
        const uint64_t g = imx1Gcd(numerator, denominator);
        return {numerator / g, uint32_t(denominator / g)};
    }
    bool asynchronousRatioSupported(Imx1PllRatio system) const {
        return asynchronousRatioSupported(cgm, system);
    }
    static bool asynchronousRatioSupported(const Imx1Cgm& clocks, Imx1PllRatio system) {
        const auto pll = clocks.mcuPllTargetRatio();
        // DDI0151C 5.4 requires asynchronous FCLK strictly greater than BCLK.
        return pll.numerator * system.denominator * clocks.busDivider() >
               system.numerator * pll.denominator * clocks.mcuPrescaler();
    }
    Imx1PllRatio cpuReferencePeriod(uint32_t mode) const {
        const auto rate = mode == 3 ? cpuMcuRatio() : cgm.systemPllActiveRatio();
        return {uint64_t(rate.denominator) * (mode == 3 ? cgm.mcuPrescaler() : cgm.busDivider()),
                uint32_t(rate.numerator)};
    }
    // Finish a held-high System PLL interval before the next architectural bus access.
    // Returns elapsed independent reference units, without retiring CPU instructions.
    uint64_t finishSystemPllBusStall();
    bool systemPllBusStallPending() const { return cgm.systemRestartRemaining() != 0; }
    // Charge with the post-instruction mode, preserving System PLL and PERCLK1 fractions.
    void advanceCpuCycles(uint32_t cycles, uint32_t mode, bool assumeSettled);
    // advanceCpuCycles and then advanceHclkCycles(hclk), for Fast's charges inside a quiet span, with the peripherals
    // on the system clock advanced once for both. Where a stop or a PLL count is under way it makes the two calls,
    // the second only with clockStatus ok after the first.
    void advanceCpuThenHclk(uint32_t cycles, uint32_t mode, bool assumeSettled, uint32_t hclk);
    Imx1BootstrapAccess access(uint32_t address, uint32_t size, bool write, uint32_t& value, uint32_t cpuClockMode = 0);
    // Instruction reads cannot issue SDRAM commands or consume peripheral state.
    bool instructionRead(uint32_t address, uint32_t size, uint32_t& value) const;
    bool cacheMemoryRange(uint32_t address, uint32_t size, bool write) const;
    // A range of SDRAM in normal mode as it is in memory, null for any other or a bank nothing has written.
    const uint8_t* sdramBytes(uint32_t address, uint32_t size) const {
        if (address < 0x08000000 || !cacheMemoryRange(address, size, false)) return nullptr;
        const auto& s = sdram[(address - 0x08000000) >> 26];
        return s.ram.empty() ? nullptr : s.ram.data() + (address & 0x03ffffff);
    }
    // Each SDRAM bank's span [lo, hi) that cacheMemoryRange accepts every range inside, as lo, hi, lo, hi (0, 0 for
    // none). Kept wherever a bank's size, control or mode changes; the address holds for the board's life.
    const uint32_t* cacheRamWindows() const { return cacheWindows; }
    void emitDiagnosticMemory(const ArmDiagnosticSink&) const;
    bool instructionWord(uint32_t address, uint32_t& value) const;
    static const char* registerName(uint32_t address);
    // Writes that can change what plainPage gives: the DMA controller (the PCM DMA buffer) and the SDRAM
    // controller (bank modes).
    static bool plainPagesWrite(uint32_t address) {
        return (address & 0xfffff000) == 0x00209000 || (address & 0xfffff000) == 0x00221000;
    }
    // Everything plainPage reads but the addresses: two equal keys give the same pages. Outside register writes
    // the key only changes towards more plain pages (the PCM DMA ending or going back to its first buffer).
    struct PlainPagesKey {
        uint32_t pcmSource = 0, pcmStart = 0, pcmLength = 0, control[2] = {}, bytes[2] = {};
        bool pcmActive = false, modeSet[2] = {};
        bool operator==(const PlainPagesKey& o) const {
            return pcmActive == o.pcmActive && pcmSource == o.pcmSource && pcmStart == o.pcmStart &&
                   pcmLength == o.pcmLength && control[0] == o.control[0] && control[1] == o.control[1] &&
                   bytes[0] == o.bytes[0] && bytes[1] == o.bytes[1] && modeSet[0] == o.modeSet[0] &&
                   modeSet[1] == o.modeSet[1];
        }
    };
    PlainPagesKey plainPagesKey() const {
        PlainPagesKey k;
        k.pcmActive = dmaPcmActive;
        if (dmaPcmActive) {
            k.pcmSource = dmaPcmSource;
            k.pcmStart = dmaChannels[pcmDma()][0];
            k.pcmLength = dmaChannels[pcmDma()][2];
        }
        for (unsigned bank = 0; bank < 2; ++bank) {
            k.control[bank] = sdram[bank].control;
            k.bytes[bank] = sdram[bank].bytes;
            k.modeSet[bank] = sdram[bank].modeSet;
        }
        return k;
    }
    static bool isRamAddress(uint32_t address) {
        return (address >= 0x00300000 && address < 0x00400000) ||
               (address >= 0x08000000 && address < 0x10000000);
    }
    // Registers, clocks and every model, without the memories below.
    static constexpr uint32_t stateVersion = 5;
    template <class A> void state(A& a) {
        SourceChange change(*this);
        runCache.driveSettled = false;
        syncReference();
        a.Do64(elapsedReference.ticks).Do64(elapsedReference.numerator).Do64(elapsedReference.denominator);
        a.Require(elapsedReference.valid(), "reference time");
        a.DoBool(referenceOverflow).FixedBool(cpuInterruptsConnected);
        rtc.state(a); i2c.state(a); asp.state(a); pwm.state(a); watchdog.state(a);
        a.Do32(bclkPhase);
        aitc.state(a); cgm.state(a); gpio.state(a); eim.state(a); timer1.state(a); timer2.state(a);
        sysctrl.state(a); mmcsd.state(a);
        a.Do32(perclk1Phase).Do64(systemPllPhase).DoBool(asynchronousUsed).FixedBool(mcuRetuneScenario);
        a.Do32(rmcr).Do32(pwmr).FixedBool(lcdcContrastOnly).Do32(contrastPhase).Do32(perclk2Phase);
        uart1.state(a); uart2.state(a);
        a.DoBuffer32(ssi1Words, 7).DoBuffer16(ssi1TxFifo, 8).Do32(ssi1TxCount).Do32(ssi1Phase).Do32(ssi1Slot);
        a.Do16(ssi1ShiftWord).Do16(ssi1LastTransmitted).Do64(ssi1Transmitted);
        a.DoBool(ssi1Shifting).DoBool(ssi1Underrun).DoBool(ssi1StatusRead);
        a.Require(ssi1TxCount <= 8, "ssi fifo");
        a.Do32(dmaControl).Do32(dmaMask).Do32(dmaBurstTimeout).Do32(dmaResetClocks);
        for (auto& channel : dmaChannels) a.DoBuffer32(channel, 7);
        a.Do32(dmaStatus).Do32(dmaPcmCount).Do32(dmaPcmSource).Do32(dmaPcmBurst).Do32(dmaPcmPhase).Do32(dmaPcmPacked);
        a.DoBool(dmaPcmActive);
        for (auto& s : sdram)
            a.Do32(s.control).Fixed32(s.bytes).DoBool(s.controlKnown).DoBool(s.precharged).DoBool(s.modeSet).Do32(s.refreshes);
        updateCacheWindows();
        reset.state(a); bta.state(a);
        a.Do32(systemStop).Do32(systemStopHclk).Do64(systemStopTick);
        a.Require(systemStop <= stopWaking, "stop mode");
    }
    // A hash of SRAM and both SDRAM banks, carried on from h, for tests.
    uint64_t memoryHash(uint64_t h) const {
        const auto add = [&](const GuestMemory::Bytes& bytes) {
            for (uint8_t b : bytes) h = (h ^ b) * 0x100000001b3ull;
            h = (h ^ bytes.size()) * 0x100000001b3ull;
        };
        add(sram);
        for (const auto& s : sdram) add(s.ram);
        return h;
    }
    template <class A> void stateSram(A& a) {
        const size_t bytes = sram.size();
        a.DoVector(sram, bytes).Require(sram.size() == bytes, "sram size");
    }
    // An SDRAM bank is empty until its first write.
    template <class A> void stateSdram(A& a, unsigned bank) {
        auto& s = sdram[bank];
        a.DoVector(s.ram, s.bytes).Require(s.ram.empty() || s.ram.size() == s.bytes, "sdram size");
    }
    // What the last hardware reset was, as RSR reports it. A machine is made by power-on.
    void setResetSource(Imx1ResetSource source) { reset.set(source); }
    // Makes this board, in its power-on state, the other one after a reset through RESET_IN. That
    // reset leaves the clock controller's registers alone (MC9328MX1RM table 6-1), the SDRAM controller and
    // the memory it holds in self-refresh (24.6.3.1) and the RTC's time (23.2.1 to 23.2.3), and RSR
    // reads EXR after it (table 6-3).
    // ASSUMPTION "SDRAM kept in powerdown": with refresh never enabled (SREFR 0) the controller uses
    // powerdown instead (24.6.3.3), which keeps the power on and promises nothing for the data. The
    // memory is kept in that case too.
    // The clock registers stay but both PLLs come back on and locked (Imx1Cgm::externalReset), whether the CPU
    // was running, waiting with the MCU PLL off, or in any part of stop mode.
    void takeExternalReset(Imx1Bootstrap& other) {
        SourceChange change(*this);
        takeMemory(other);
        // The Zodiac's boot code expects its PLLs as they were. The CLIÉ's sets both up again, so they start at reset.
        if (!clieBoard()) {
            cgm = other.cgm;
            cgm.externalReset();
        }
        for (unsigned bank = 0; bank < 2; ++bank) {
            auto& to = sdram[bank];
            const auto& from = other.sdram[bank];
            if (to.bytes != from.bytes) continue;
            to.control = from.control; to.controlKnown = from.controlKnown;
            to.precharged = from.precharged; to.modeSet = from.modeSet; to.refreshes = from.refreshes;
        }
        updateCacheWindows();
        other.syncReference();
        syncReference();
        rtc.keepTime(other.rtc);
        reset.set(Imx1ResetSource::external);
    }
    Imx1ResetSource resetSource() const { return reset.last(); }
    // Takes the SRAM and SDRAM bytes of another board of the same geometry, leaving it with these.
    void takeMemory(Imx1Bootstrap& other) {
        sram.swap(other.sram);
        for (unsigned bank = 0; bank < 2; ++bank)
            if (sdram[bank].bytes == other.sdram[bank].bytes) sdram[bank].ram.swap(other.sdram[bank].ram);
    }

   private:
    bool referenceRatioSupported(uint64_t denominator) const {
        return elapsedReference.supports(denominator) && cgm.mcuReferenceSupported(denominator) && rtc.referenceRatioSupported(denominator) && watchdog.referenceRatioSupported(denominator) &&
               pwm.referenceRatioSupported(denominator);
    }
    Imx1ReferenceTime elapsedReference;
    // The RTC, the watchdog and the PWM on CLK32 are charged lazily. Charges add up in lazyReference, over a
    // common denominator, until they would reach the first event of the three (a status bit, the timeout bound,
    // the end of a PWM period), one of their registers is accessed or the state is saved. Up to there one charge
    // of the sum gives the state the single charges would, and nothing they show (status, interrupt lines,
    // possibleTimeout, the duty) changes. units is the sum in 1/denominator periods, denominator 0 is off.
    // limit is the units that reach the first event, UINT64_MAX with none; event/eventScale is the time to it
    // in CLK32 periods from the models as they are, with eventScale a multiple of denominator.
    struct LazyReference { uint64_t units = 0, limit = 0, denominator = 0, event = 0, eventScale = 0; } lazyReference;
    bool referenceOverflow = false;
    bool advanceReference(uint64_t numerator, uint64_t denominator) {
        if (!elapsedReference.add(numerator, denominator)) { referenceOverflow = true; return false; }
        cgm.advanceMcuReference(numerator, denominator);
        if (lazyReference.denominator && chargeLazyReference(numerator, denominator)) return true;
        syncReference();
        rtc.advanceReference(numerator, denominator);
        watchdog.advanceReference(numerator, denominator);
        pwm.advanceReference(numerator, denominator);
        if (!numerator || !referenceLimit(denominator, lazyReference)) lazyReference = {};
        return true;
    }
    bool chargeLazyReference(uint64_t numerator, uint64_t denominator);
    // The limit, event and eventScale for sums over denominator, from the models as they are. False when they
    // can't be worked out in 64 bits.
    bool referenceLimit(uint64_t denominator, LazyReference& lazy) const;
    void syncReference() {
        if (lazyReference.units) {
            rtc.advanceReference(lazyReference.units, lazyReference.denominator);
            watchdog.advanceReference(lazyReference.units, lazyReference.denominator);
            pwm.advanceReference(lazyReference.units, lazyReference.denominator);
        }
        lazyReference = {};
    }
    // Steps of numerator/denominator until the first event of the RTC, the watchdog or the PWM on CLK32, as
    // their idleQuietSteps would give it with the sum charged.
    uint64_t referenceQuietSteps(uint64_t numerator, uint64_t denominator) const;
    // AITC sources of modules that have no model and stay in reset: UART3, SSI2, SPI2, SPI1 and USBD.
    static constexpr uint64_t resetStateSourcesLow = 0x1f | (uint64_t(7) << 36) | (uint64_t(3) << 40) | (uint64_t(0xff) << 47);
    void setInterruptInputs(Imx1Aitc& controller, const Imx1I2c& state, const Imx1Rtc& clock,
                            const Imx1Timer& first, const Imx1Timer& second, const Imx1Asp& analog, const Imx1Pwm& wave, const Imx1Gpio& pins) const;
    // The asserted and known AITC inputs of every source but the GPIO ports.
    void sourceInputs(const Imx1I2c& state, const Imx1Rtc& clock, const Imx1Timer& first, const Imx1Timer& second,
                      const Imx1Asp& analog, const Imx1Pwm& wave, uint64_t& asserted, uint64_t& known) const;
    Imx1BootstrapAccess interruptGate(const Imx1I2c& state, const Imx1Rtc& clock,
                            const Imx1Timer& first, const Imx1Timer& second) const;
    Imx1BootstrapAccess interruptGate(const Imx1Aitc& controller) const;
    bool cpuInterruptsConnected = false;
    // Stop mode: running, SPEN cleared with the shutdown count going, stopped, and locking again.
    static constexpr uint32_t stopRunning = 0, stopArmed = 1, stopStopped = 2, stopWaking = 3;
    uint32_t systemStop = stopRunning, systemStopHclk = 0;
    // The CLK32 edge the shutdown waits for, as a whole reference tick.
    uint64_t systemStopTick = 0;
    void settleSystemStop(uint64_t hclk) {
        if (systemStop != stopArmed) return;
        systemStopHclk -= uint32_t(std::min<uint64_t>(hclk, systemStopHclk));
        if (!systemStopHclk && elapsedReference.ticks >= systemStopTick) systemStop = stopStopped;
    }
    Imx1Rtc rtc;
    Imx1I2c i2c;
    Imx1Asp asp;
    Imx1Pwm pwm;
    Imx1Watchdog watchdog;
    uint32_t bclkPhase = 0;
    Imx1Aitc aitc;
    Imx1Cgm cgm;
    Imx1Gpio gpio;
    Imx1Eim eim;
    Imx1Timer timer1, timer2;
    Imx1Sysctrl sysctrl;
    Imx1Bta bta;
    Imx1Mmcsd mmcsd;
    uint32_t perclk1Phase = 0;
    uint64_t systemPllPhase = 0;
    uint32_t cpuClockNum = 1, cpuClockDen = 1;
    void advanceSystemOutput(uint64_t clocks, bool wholeWritePeriods = true);
    bool asynchronousUsed = false, mcuRetuneScenario = false;
    GuestMemory::Bytes sram;
    uint32_t rmcr = 0, pwmr = 0;
    bool lcdcContrastOnly = false;
    uint32_t contrastPhase = 0, perclk2Phase = 0;
    bool mmcsdLookahead = false;
    Imx1Uart uart1{false}, uart2{true};
    // ymfSeen: the clocks of this charge the YMF768 has been moved on by, brought up to each word's end.
    void advancePcm(uint64_t systemClocks, uint64_t& ymfSeen);
    void ymfCatchUp(uint64_t& seen, uint64_t upTo);
    // The MMCSD card's data DMA: a channel other than 10 on request 13 (SDHC) between BUFFER_ACCESS and RAM.
    bool cardDmaConfigurationValid(unsigned number, const uint32_t* channel) const;
    void cardDmaService();
    void stickDmaService();
    void cameraDmaService();
    void usbDmaService();
    void clieUsbPins();
    bool pcmDmaSourceValid(uint32_t address, uint32_t bytes) const;
    bool pcmDmaConfigurationValid(const uint32_t* channel) const;
    void pcmDmaBeat();
    uint64_t pcmIdleQuietHclk() const;
    // The DMA channel that feeds SSI1.
    unsigned pcmDma() const { return clieBoard() ? clie.soundChannel : 10; }
    // Channel 10 is always the Zodiac's sound. A CLIÉ's DAL gives it to anything, so there its request number tells.
    bool pcmChannel(unsigned n) const { return n == pcmDma() && (n != 10 || !clieBoard() || dmaChannels[10][4] == 16); }
    unsigned otherDmaChannels() const { return clieBoard() ? 11 : 10; }
    uint32_t otherDmaMask() const { return (1u << otherDmaChannels()) - 1; }
    bool ssi1Clocked() const;
    uint32_t ssi1WordPeriod() const;
    Imx1BootstrapAccess clieSsiAccess(uint32_t offset, uint32_t size, bool write, uint32_t& value);
    // Memory-to-memory transfers (REN clear): linear SRAM, SDRAM or graphics memory at both ends. Starting one
    // plans it (every beat checked, the HCLK periods until its DISR bit sets), then moves the data.
    Imx1BootstrapAccess memoryDmaPlan(unsigned number, const uint32_t* channel, uint32_t& clocks) const;
    void memoryDmaMove(unsigned number);
    bool memoryDmaBulk(unsigned number);
    bool memoryDmaCounting() const { return memoryDma.active && sysctrl.dmaClockEnabled() && !dmaResetClocks && (dmaControl & 1); }
    void advanceMemoryDma(uint64_t hclk);
    // A counting memory-to-memory transfer whose DISR bit will raise the DMA interrupt (source 61).
    // The card DMA's end raises no interrupt: DMA is off or DIMR masks every card channel under way.
    bool cardDmaQuietEnd() const { return !dmaControl || !(cardDma.active & ~dmaMask & otherDmaMask()); }
    bool memoryDmaEndPossible() const { return memoryDmaCounting() && (memoryDma.active & ~dmaMask & otherDmaMask()); }
    // Channel 10 is taking beats and the end of its buffer raises the DMA interrupt (source 61).
    bool pcmDmaEndPossible() const {
        return pcmIdleQuietHclk() != UINT64_MAX && ((dmaChannels[pcmDma()][3] & 4) || !(dmaMask & (1u << pcmDma())));
    }
    void pcmWordBoundary();
    // Qualified synchronous network transport, without an attached DAC.
    uint32_t ssi1Words[7] = {0, 0, 0, 0, 0, 0x81, 0};
    uint16_t ssi1TxFifo[8] = {};
    uint32_t ssi1TxCount = 0;
    uint32_t ssi1Phase = 0, ssi1Slot = 0;
    uint16_t ssi1ShiftWord = 0, ssi1LastTransmitted = 0;
    uint64_t ssi1Transmitted = 0;
    bool ssi1Shifting = false, ssi1Underrun = false, ssi1StatusRead = false;
    uint32_t dmaControl = 0, dmaMask = 0x7ff, dmaBurstTimeout = 0;
    uint32_t dmaResetClocks = 0;
    uint32_t dmaChannels[11][7] = {};
    // Bit 2n is set while channel n's SAR was last written with low bits set, bit 2n+1 for its DAR. Saved in its own section while set (stateUnalignedDma).
    uint32_t dmaUnaligned = 0;
    uint32_t dmaStatus = 0, dmaPcmCount = 0, dmaPcmSource = 0;
    uint32_t dmaPcmBurst = 0, dmaPcmPhase = 0, dmaPcmPacked = 0;
    bool dmaPcmActive = false;
    struct Sdram {
        uint32_t control = 0x01000300, bytes = 0;
        bool controlKnown = false;
        bool precharged = false, modeSet = false;
        uint32_t refreshes = 0;
        explicit Sdram(GuestMemory::Allocator<uint8_t> allocator) : ram(allocator) {}
        GuestMemory::Bytes ram;
    } sdram[2];
    uint32_t cacheWindows[4] = {};
    void updateCacheWindows() {
        for (unsigned bank = 0; bank < 2; ++bank) {
            const auto& s = sdram[bank];
            const bool plain = s.bytes && (s.control & 0xf0000000) == 0x80000000 && s.modeSet;
            cacheWindows[2 * bank] = plain ? 0x08000000 + bank * 0x04000000 : 0;
            cacheWindows[2 * bank + 1] = plain ? cacheWindows[2 * bank] + s.bytes : 0;
        }
    }
    Imx1Reset reset;
    Imx1BootstrapAccess sdramControl(unsigned bank, bool write, uint32_t& value);
    Imx1BootstrapAccess sdramAccess(unsigned bank, uint32_t offset, uint32_t size, bool write, uint32_t& value);

    // Not saved and not part of the state layout. sourceInputs of the board's own models, kept from one
    // call to the next until a model can have changed, and the last GPIO drive that left the pins as a
    // second one with the same levels would (driveGpioInput gives the same pins when run twice).
    struct RunCache {
        uint64_t asserted = 0, known = 0;
        uint32_t driveValue = 0, driveKnown = 0;
        // Above zero while a method that can change a source runs; nothing is kept then.
        uint32_t changing = 0;
        uint8_t drivePort = 0;
        bool sourcesValid = false, driveSettled = false, uartShared = false;
        // Whether the other level of the settled drive keeps the GPIO outputs known. Worked out from the GPIO
        // alone, so it holds until the next committed drive.
        bool otherValid = false, otherAccepted = false;
        uint64_t changes = nextChange();
        static uint64_t nextChange() {
            static uint64_t count = 0;
            return ++count;
        }
        RunCache() = default;
        RunCache(const RunCache& other)
            : asserted(other.asserted), known(other.known), driveValue(other.driveValue), driveKnown(other.driveKnown),
              changing(other.changing), drivePort(other.drivePort), sourcesValid(other.sourcesValid),
              driveSettled(other.driveSettled), uartShared(other.uartShared), otherValid(other.otherValid),
              otherAccepted(other.otherAccepted) {}
        // Once uart() has handed out a reference the flag stays, whatever is assigned onto the board.
        RunCache& operator=(const RunCache& other) {
            asserted = other.asserted; known = other.known;
            driveValue = other.driveValue; driveKnown = other.driveKnown;
            changing = other.changing; drivePort = other.drivePort;
            sourcesValid = other.sourcesValid; driveSettled = other.driveSettled;
            otherValid = other.otherValid; otherAccepted = other.otherAccepted;
            uartShared = uartShared || other.uartShared;
            changes = nextChange();
            return *this;
        }
    };
    mutable RunCache runCache;
    // In the card section (stateCard): the card DMA channels taking requests and the bytes each has moved.
    // Not saved: the store hook and the PCM output.
    struct CardDma {
        uint32_t active = 0;
        uint32_t moved[11] = {};
    } cardDma;
    void (*pcmHook)(void*, uint16_t, unsigned) = nullptr;
    void* pcmContext = nullptr;
    void (*toneHook)(void*) = nullptr;
    void* toneContext = nullptr;
    // In the YMF768 section (stateYmf768). ymfEnabled is set by the machine, not saved. ymfLineRefused is set
    // when B15 can't follow the chip's line; clockStatus then stops the run, so it isn't saved either.
    Imx1Ymf768 ymf;
    bool ymfEnabled = false, ymfLineRefused = false;
    // setFmOutputMuted, with the PCM output. Not saved.
    bool fmOutputMuted = false;
    // GPIO B15 follows the chip's interrupt line, low while asserted. The board options fix port B before the
    // run, so a change is a transition; a board without fixed port B inputs gets B15 fixed here before its
    // first access. Anything else (an interrupt on a port B output, say) refuses the change.
    bool ymfDriveLine() {
        const uint32_t level = ymf.interrupt() ? 0 : 0x8000;
        if ((gpio.fixedInputs(1) & 0x8000) && (gpio.inputSample(1) & 0x8000) == level) return true;
        runCache.driveSettled = false;
        if (gpio.transitionInput(1, level, 0x8000) == Imx1GpioAccess::ok || gpio.setInputMasked(1, level, 0x8000))
            return true;
        ymfLineRefused = true;
        return false;
    }
    // The board is set by the machine, not saved. The CLIÉ's parts go in stateClie.
    Imx1ClieBoard clie;
    Imx1Board board = Imx1Board::zodiac;
    Imx1BootstrapAccess clieAccess(uint32_t address, uint32_t size, bool write, uint32_t& value);
    void advanceClieCard(uint64_t systemClocks);
    // Puts the card's interrupt on PB15.
    bool clieCardLine();
    // The key matrix's columns on these pins, which follow the rows the guest drives.
    bool clieColumns(Imx1Gpio& pins) const;
    void (*dmaStoreHook)(void*, uint32_t) = nullptr;
    void* dmaStoreContext = nullptr;
    // In the memory DMA section (stateMemoryDma): the memory-to-memory channels under way and the HCLK periods
    // each has left (10 unused: channel 10 is the PCM). Not saved: the external memory.
    struct MemoryDma {
        uint32_t active = 0;
        uint32_t remaining[11] = {};
    } memoryDma;
    Imx1DmaExternal* dmaExternal = nullptr;
    // Every method that can change a source other than the GPIO ports holds one of these while it runs.
    struct SourceChange {
        const Imx1Bootstrap& board;
        explicit SourceChange(const Imx1Bootstrap& board) : board(board) {
            board.runCache.changes = RunCache::nextChange();
            board.runCache.sourcesValid = false;
            ++board.runCache.changing;
        }
        ~SourceChange() {
            --board.runCache.changing;
            board.runCache.sourcesValid = false;
        }
        SourceChange(const SourceChange&) = delete;
        SourceChange& operator=(const SourceChange&) = delete;
    };

   public:
    struct ClieLayout { uint64_t before; Imx1ClieBoard clie; Imx1Board board; };
    static constexpr size_t unsavedBytes = sizeof(RunCache) + sizeof(CardDma) + sizeof(MemoryDma) + 7 * sizeof(void*) +
                                           Imx1Mmcsd::unsavedBytes + sizeof(Imx1Ymf768) + sizeof(uint64_t) +
                                           sizeof(LazyReference) + 2 * sizeof(uint32_t) + Imx1Cgm::unsavedBytes +
                                           2 * Imx1Uart::unsavedBytes + sizeof(cacheWindows) +
                                           sizeof(ClieLayout) - alignof(ClieLayout);
};

#if defined(__GLIBCXX__) && defined(__x86_64__)
static_assert(sizeof(Imx1Bootstrap) - Imx1Bootstrap::unsavedBytes == 2344, "update state() and stateVersion");
#endif

const char* imx1BootstrapAccessName(Imx1BootstrapAccess access);

#endif
