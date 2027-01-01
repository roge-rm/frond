#ifndef FROND_S3C2442_MACHINE_H
#define FROND_S3C2442_MACHINE_H

// An S3C2442 machine on the ARM920T CPU path the Zodiac's i.MX1 uses, run on the interpreter (Exact). It
// has the SoC blocks in s3c2442_blocks.h and s3c2442_nand.h, SDRAM in bank 6 and the steppingstone, and
// stops with a refusal that names the address and pc at the first access to anything it doesn't model.
// The board (the HP iPAQ rx1950) only sets options: pin levels, crystal, RAM size and the chip ID.

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "acx100.h"
#include "audio_input.h"
#include "memory_buffer.h"
#include "s3c2442_blocks.h"
#include "s3c2442_nand.h"
#include "uda1380.h"
#include "UsbDevicePort.h"
#include "wifi_access_point.h"

struct ArmCpu;
struct ArmMem;
struct PacePatch;
struct PatchDispatch;
struct SystemState;
struct ArmRam;
struct VSD;

class S3c2410BoardBus {
   public:
    virtual ~S3c2410BoardBus() = default;
    virtual bool flashAccess(uint32_t address, unsigned size, bool write, void* data) = 0;
    virtual uint8_t* flashReadPage(uint32_t address) = 0;
    virtual S3cAccess ioAccess(uint32_t address, unsigned size, bool write, uint32_t& value) = 0;
    // Whether guest accesses to bank 0 through cacheable mappings run. Off, they stop the machine.
    virtual bool flashCacheable() const { return true; }
    // Whether this flashAccess changes nothing but the chip's own state, with no time and no interrupt: Fast then takes
    // it without ending its run.
    virtual bool flashLean(uint32_t, unsigned, bool) const { return false; }
    // The refusal when flashAccess is false and when ioAccess gives unsupported.
    virtual const char* flashRefusal() const { return "NOR flash access outside the mapped chip"; }
    virtual const char* ioRefusal() const { return "Device Emulator board register access"; }
    // The board's own work, called while guest time moves on once it reaches S3c2442Machine::boardNextNs. It sets that again.
    virtual void boardTick(uint64_t) {}
};

struct S3c2442Options {
    // The Z22's S3C2410 and Palm boot stages.
    bool s3c2410 = false;
    bool deviceEmulator = false;
    bool deviceEmulatorRecord = false;
    static S3c2442Options forDeviceEmulator();
    // The rx1950's parts and their pins: the Wi-Fi chip on nGCS4, the UDA1380 codec and the SD card's supply.
    // Off, their pins do nothing and the codec isn't on the IIC bus.
    bool rx1950Board = true;
    // The GPJ bit that powers the SD card, -1 for a card that always has power.
    int sdPowerBit = 1;
    uint32_t crystal = 16934400;
    uint32_t ramBytes = 32u << 20;
    // CPU clocks an instruction takes on average, in hundredths, in both engines.
    uint32_t instructionClocks = 100;
    // HCLK clocks a register access waits for the bus beyond its instruction, on the AHB (0x48000000 on) and the APB
    // (0x50000000 on). The NAND controller, the timers and the watchdog take none, as Fast reads them without ending its
    // run, and nor does the ADC, as skipDelay counts only a wait's instructions.
    uint32_t ahbClocks = 0, apbClocks = 0;
    // ASSUMPTION "rx1950 chip ID": GSTATUS1 reads the S3C2442's 0x32440aaa.
    uint32_t chipId = 0x32440aaa;
    // GSTATUS2 after a power-on reset.
    uint32_t resetCause = 1;
    S3cRtc::Time rtcStart{6, 1, 1, 7, 12, 0, 0};
    // The year byte counts binary years from 1950 (WM5) and not two BCD digits.
    bool rtcBinaryYear = false;
    // The year a BCD year byte counts from, for reading the date (S3cRtc::bcdBaseYear).
    unsigned rtcBcdBaseYear = 0;
    // IISCON's FIFO ready flags read as the manual has them (S3cIis).
    bool iisManualFlags = false;
    // The headphone jack's switch.
    S3cGpio::Port headphonePort = S3cGpio::g;
    unsigned headphoneBit = 12;
    bool headphonesActiveHigh = false;
    // Board pin levels per port, A to J. Every pin reads high unless set.
    uint32_t pinLevels[S3cGpio::ports] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
    S3cGpio::Port usbSensePort = S3cGpio::g, usbPullupPort = S3cGpio::j;
    unsigned usbSenseBit = 5, usbPullupBit = 5;
    // EINT4-15 pins that end sleep even with their EINTMASK bit set.
    uint32_t maskedWakeEints = 0;
    bool usbSenseActiveHigh = false;
    // nGCS5 (0x28000000, the debug board on a development unit) is an empty bus: writes are dropped and
    // reads give all ones. Off, any access there is refused.
    bool debugBoardEmpty = true;
    // nGCS4 (the ACX100 Wi-Fi MAC) while the chip is unpowered or held in reset: writes are dropped and reads
    // give all ones. Off stops the run at the first such access.
    bool wifiBusEmpty = true;
    // Fast skips Windows CE programs' idle loops (spin_skip.h), unless FROND_SPIN_SKIP=0.
    bool spinSkip = false;
};

class StateContainerWriter;

enum class S3c2442Stop : uint8_t {
    running,
    budget,         // the instruction budget ran out
    refused,        // an access the machine doesn't model
    watchdogReset,  // unused: the watchdog's reset restarts the machine (watchdogResets())
    powerOff,       // unused: CLKCON POWER_OFF puts the machine to sleep (asleep())
    idleNoWake,     // idle with no interrupt that can come
    dataCache,      // a cacheable access to something that isn't memory
    undefined,      // an undefined instruction, with stopOnUndefined
    pcStop,         // a host call stopped before this instruction
};

struct S3c2442StopInfo {
    S3c2442Stop stop = S3c2442Stop::running;
    uint32_t pc = 0, address = 0, value = 0;
    uint8_t size = 0;
    bool write = false;
    std::string text;
};

class S3c2442Machine {
   public:
    // nullptr with the reason in error when the machine can't be made.
    static std::unique_ptr<S3c2442Machine> create(const S3c2442Options& options, std::string& error);
    ~S3c2442Machine();

    // Copies bytes into SDRAM at a physical address. False outside it.
    bool loadRam(uint32_t physical, const uint8_t* data, size_t size);
    // A CPU reset at pc: SVC mode, interrupts off, MMU and caches off.
    void start(uint32_t pc);
    // Runs until the machine stops or about instructions more have run, idle CPU cycles counted as
    // instructions. Returns why it stopped, budget when it can go on.
    S3c2442Stop run(uint64_t instructions);
    // Host call stops are outside the saved machine state.
    bool setPcStops(const uint32_t* pcs, unsigned count);
    void leavePcStop() { leaveStop = true; }
    const S3c2442StopInfo& stopInfo() const { return stopped; }
    // One line on why the machine stopped.
    std::string stopText() const;

    uint64_t retired() const { return retiredCount; }
    // The Fast engine (Dynarmic blocks, the lean path and the interpreter where they refuse) instead of the
    // interpreter alone. Both run the same instructions with the same timing. False if it can't be had (no
    // Dynarmic in this build).
    bool setFastEngine(bool fast);
    bool fastEngine() const { return fastOn; }
    // Fast: instructions run in translated blocks, on the lean path and in the interpreter.
    uint64_t jitRetired() const { return jitRetiredCount; }
    // The cycles run() and cycles() count in a second of guest time, as the clocks are now.
    uint64_t cyclesHz() const { return cpuHz(); }
    uint64_t leanRetired() const { return leanRetiredCount; }
    uint64_t stepRetired() const { return stepRetiredCount; }
    // Fast: busy-wait skips and the instructions they would have run. FROND_DELAY_SKIP=0 at create turns them off.
    uint64_t delaySkips() const { return delaySkipCount; }
    uint64_t delaySkipRetired() const { return delaySkipRetiredCount; }
    bool delaySkip = true;
    // VFP instructions and Windows CE breakpoints the guest ran, which take the undefined instruction
    // exception without a stop.
    uint64_t vfpProbeCount() const { return vfpProbes; }
    uint64_t breakpointCount() const { return breakpoints; }
    // Any other undefined instruction stops the run, for boot probes and tests. Off, the guest's handler
    // takes it like those two.
    bool stopOnUndefined = true;
    // The others since the machine was made, not saved with it.
    uint64_t undefinedInstructions() const { return undefineds; }
    // Accesses on nGCS4, the Wi-Fi chip's bus, powered or not.
    uint64_t wifiAccesses = 0;
    // Guest time in CPU clock cycles, idle time included, and in nanoseconds.
    uint64_t cycles() const { return cycleCount; }
    uint64_t idleCycles() const { return idleCount; }
    uint64_t nanoseconds() const { return elapsedNs; }
    // For a board access that depends on the time or takes some (not from flashLean ones): boardSync brings the time up
    // to the running instruction, boardAdvance adds bus time to it, and boardWait goes on to ns or to the next event
    // before it, so an interrupt still comes on time.
    void boardSync();
    void boardAdvance(uint64_t ns);
    void boardWait(uint64_t ns);
    uint32_t pc() const;
    ArmCpu* cpu() { return cpuCore; }
    // Keeps the pc of the last n instructions, for a look at how a run stopped. Runs one instruction at a
    // time while on, so it's slow.
    void keepHistory(size_t n) { history.assign(n, 0); historyNext = 0; }
    // Oldest first.
    std::vector<uint32_t> recentPcs() const;

    // Called after each instruction while history is kept: pc of that instruction. For tools that watch
    // memory.
    std::function<void(uint32_t)> stepHook;
    const uint8_t* sdram() const { return ramBuffer; }

    // Sleep mode: CLKCON POWER_OFF stops the CPU and every clock but the RTC's. A wake source (EINT0-3, EINT4-15
    // that EINTMASK lets through, the RTC alarm) ends it with the wake-up reset: the blocks outside the
    // alive part go back to their reset values, GSTATUS2 reads OFFRST, the CPU resets and resetLoader runs.
    // run() goes on while asleep, the budget counting sleep time as idle cycles at the clock it slept at.
    bool asleep() const { return sleeping; }
    uint64_t sleepCount() const { return sleeps; }
    uint64_t wakeCount() const { return wakes; }
    // What ended the last sleep: SRCPND bits (EINT0-3, RTC alarm) with EINTPEND's EINT4-15.
    uint32_t lastWakeSources() const { return lastWake; }
    // The board's stand-in for the steppingstone loader at a wake from sleep: puts the boot code in SDRAM
    // and calls start(). Unset, the CPU starts at 0 (the steppingstone).
    std::function<void()> resetLoader;
    S3c2410BoardBus* boardBus = nullptr;
    // Guest time of the board bus's next boardTick, UINT64_MAX for none. Not saved: the board sets it after a load.
    uint64_t boardNextNs = UINT64_MAX;
    // The CPU's interrupt lines after the board changes intc outside a boardTick or a register access.
    void boardInterruptsChanged() { updateLines(); }
    // The backlight, PWM timer 0 on TOUT0 (GPB0): its duty, 0 to 1000, from TCMPB0 against TCNTB0 and the
    // inverter bit; with GPB0 a plain output, 0 or 1000 from its level. -1 while asleep.
    // The Device Emulator has an on/off backlight in LCDCON3 and reports 0 while asleep.
    int backlightLevel() const;
    // The Palm Z22's LCD contrast uses TOUT2 (GPB2), on the same scale as the backlight.
    int contrastLevel() const { return pwmPinLevel(2); }
    // Starts at pc with the MMU set up, as a loader that wakes a slept OS leaves it. False if the CPU can't take it.
    bool startMapped(uint32_t pc, uint32_t control, uint32_t ttb, uint32_t domains);
    // A timer output pin of port B in thousandths high, -1 when it isn't driven or asleep.
    int pwmPinLevel(unsigned pin) const;

    // The reset button (nRESET): every block but the RTC to its reset state, then resetLoader as at power on.
    void reset();
    // Power lost and back (a clean boot after the host wiped the user store): SDRAM cleared, every block but
    // the RTC to its reset state, GSTATUS2 PWRST, then resetLoader. The RTC and the board's pin inputs are kept.
    void powerOnReset();
    // Watchdog resets so far: as nRESET with GSTATUS2 WDTRST, between instructions in run(). Not saved.
    uint64_t watchdogResets() const { return watchdogResetCount; }

    // Faster speed: the CPU runs num / den times its clock, with the timers, RTC and guest time as at 1 / 1.
    void setClockMultiplier(uint32_t num, uint32_t den) {
        multiplierNum = num ? num : 1;
        multiplierDen = den ? den : 1;
    }

    // The machine between runs, for sessions: the CPU with its MMU, TLB, caches and FCSE PID, SDRAM, the
    // steppingstone, every block's registers, the sleep state, the board's pin levels and the time counts.
    // The NAND's pages aren't in it, as their owner keeps them. A stopped machine isn't saved. loadState takes
    // a state made by a machine with the same crystal, SDRAM size and chip ID; false, with why, leaves this
    // machine as it was.
    bool saveState(std::vector<uint8_t>& out, std::string& why);
    bool loadState(const uint8_t* data, size_t size, std::string& why);
    static constexpr uint32_t stateVersion = 1;
    // The owner's own sections, written last by saveState when set. The owner reads them back from the same
    // container itself (machine_state_archive.h); loadState skips sections it doesn't know.
    std::function<void(StateContainerWriter&)> saveOwnerSections;

    // Host input between runs: a board pin's level (keys, card detect, AC), and the stylus on the touch
    // panel in raw ADC units. Either can raise an interrupt for the next run.
    void setPin(S3cGpio::Port port, unsigned bit, bool level);
    void pressPowerButton();
    void setDeviceEmulatorDmaInterrupt(bool active, bool sfrWrite = false);
    void deviceEmulatorCardChanged();
    void setDeviceEmulatorNetworkInterrupts(uint32_t active, uint32_t previous, bool sfrWrite);
    void setEmulServInterrupt(bool active, bool sfrWrite = false);
    bool queueSpiKey(uint8_t scanByte) { return queueSpiKeys(&scanByte, 1); }
    bool queueSpiKeys(const uint8_t* bytes, size_t size);
    void setStylus(bool down, uint16_t x, uint16_t y);
    // The screen as the LCD controller scans it out of SDRAM (S3cLcd::frame).
    bool screen(std::vector<uint32_t>& pixels, unsigned& width, unsigned& height, std::string& why) const;
    // n bytes of SDRAM at physical address pa, null where they aren't all in SDRAM.
    const uint8_t* sdramSpan(uint32_t pa, size_t n) const;
    bool writeDmaSdram(uint32_t pa, const uint8_t* data, size_t size);

    // Sound. The IIS runs at the sample rate audioRate() gives (frames a second, numerator / denominator, 0 / 1
    // while it's off), moving its FIFOs through DMA and the codec. Each frame it sends goes to pcmSink after
    // the codec's volume, with the board's gain on it as 16.16 (audioGain()), in guest time order.
    static constexpr uint32_t deviceEmulatorAudioRate = 44100;
    std::function<void(int16_t left, int16_t right, uint32_t gain16)> pcmSink;
    // On boards with a speaker on TOUT1, mono samples at 44100 Hz while the timer makes a tone.
    std::function<void(int16_t)> pwmToneSink;
    void audioRate(uint64_t& numerator, uint64_t& denominator) const;
    // The codec's output reaching the speaker or the headphones: 65536 or 0. The speaker needs its amplifier
    // (GPA1 driven high), the headphones (in, GPG12 low) need the codec's headphone driver; either needs the
    // codec powered (GPJ0) and its DAC playing.
    uint32_t audioGain() const;
    // The host's microphone for the codec's ADC, pulled one sample a received frame; silence without one.
    const AudioInputSource* microphone = nullptr;
    bool boardVoiceAudio = false;
    // Fences nest; while any is held the microphone isn't pulled and the demand reads fenced.
    void fenceMicrophone(bool on);
    // Closes the host source and lets go of it; a load or reset, a sleep or a new source starts disarmed.
    void disarmMicrophone();
    unsigned microphoneFences = 0;
    // What the guest asks of the microphone now: on while the IIS receives and the codec's ADC is on.
    AudioInputDemand microphoneDemand() const;
    // Headphones in the jack, by the board's switch (the rx1950's GPG12, EINT20, low while they're in).
    void setHeadphones(bool in) { setPin(options.headphonePort, options.headphoneBit, in == options.headphonesActiveHigh); }
    bool headphonesIn() const { return gpio.pin(options.headphonePort, options.headphoneBit) == options.headphonesActiveHigh; }

    // The SD card in the slot (the uARM card on the card store), or nullptr for none. The board's card detect
    // and write protect pins are the owner's (setPin). The card is powered unless S3c2442Options::sdPowerBit is
    // an output driven low (the SD drivers set it when a card goes in and clear it when it comes out); the change
    // to off resets the card. ASSUMPTION "rx1950 SD power on GPJ1".
    void setSdCard(VSD* card);
    VSD* sdCard() const { return sdVsd; }
    bool sdPowered() const;
    // The card section of the last loadState: whether the state had one, whether a card was in, its id and
    // its saved state (vsdMachineLoad). The owner puts the card back, or takes it out, after the load.
    struct SavedCard {
        bool section = false, in = false;
        std::string id;
        std::vector<uint8_t> card;
    } loadedCard;
    // The id saveState keeps with the card, for the owner to tell the same card at a load.
    std::string sdCardId;

    // Wi-Fi: the ACX100 on nGCS4 (acx100.h) and the access point its radio reaches (wifi_access_point.h).
    // ASSUMPTION "rx1950 Wi-Fi power": the chip is powered while GPC8 and GPC9 are outputs driven high, and held
    // in reset while GPA14 is an output driven low; losing either resets it. Its interrupt pulls GPG8 (EINT16) low:
    // the OAL sets EINT16 to low level. The access point's Ethernet frames go to
    // wifiEthernetOut; the owner feeds frames from the network to wifiEthernetIn.
    Acx100 wifi;
    WifiAccessPoint accessPoint;
    std::function<void(const uint8_t*, size_t)> wifiEthernetOut;
    void wifiEthernetIn(const uint8_t* frame, size_t size);
    // After the owner changes the GPIO registers directly.
    void wifiPinsChanged() { wifiPins(); }
    // Whether the access point is on the air (the desktop's Virtual Wi-Fi network mode). Turning it off
    // forgets the station.
    void setAccessPointOn(bool on);
    bool accessPointOn = true;
    bool wifiPowered() const;
    bool wifiLive() const;
    // False after loading a state saved before the machine kept the Wi-Fi chip (no "ACXW" section).
    bool stateHadWifi = true;

    // USB device. ASSUMPTION "rx1950 VBUS on GPG5": the cable's VBUS reaches GPG5 (EINT13) inverted, low while a
    // cable is in (Linux's rx1950 board file has vbus_pin_inverted). ASSUMPTION "rx1950 D+ pull-up on GPJ5": the
    // device shows itself to the host while GPJDAT bit 5 is set. sc2440usbfn.dll sets it when it starts the
    // controller (Linux's pullup_pin is GPJ5 too), but GPJCON reads 0 in Frond's sessions (the loader's GPJCON isn't
    // known), so the latch decides whatever GPJCON says. The host sees it (usbListening) while
    // VBUS is on, the pull-up is on and CLKCON gives the controller its clock. usbHostChanged after each host
    // packet updates INT_USBD; usbNotify runs after a guest access that can change what the host sees: writes, and
    // FIFO accesses that leave a packet for the host or take the last byte of one (host side, not saved).
    // An AC charger can assert the sense pin without attaching a USB data host.
    void setUsbVbus(bool on, bool powerOnly = false);
    UsbDevicePort usbPort();
    bool usbVbus() const { return usbVbusOn; }
    // The guest time VBUS last went away (a cable out, or a load of a state that had it in), UINT64_MAX if it hasn't
    // since the machine was made. Host side, not saved.
    uint64_t usbVbusOffAt() const { return usbVbusOffNs; }
    bool usbListening() const;
    // Times usbListening went on since the machine was made, for the host to see a reconnect.
    uint32_t usbEnableCount() const { return usbEnables; }
    void usbHostChanged();
    std::function<void()> usbNotify;
    // Host work on guest time (bytes from a serial or infrared host, the USB host's ticks): run calls hostService
    // between instructions once nanoseconds() reaches hostNextNs, and busy batches and idle skips both end there, so
    // the work lands at the same instruction whatever the run slices are. UINT64_MAX for none. hostService sets it
    // again. hostUartNextNs is the owner's per-UART schedule (guest ns of the next look for a host byte) and
    // hostNetNextNs its next network poll. All are saved in their own state section while any is set, so a
    // checkpoint restore goes on at the same points; a state without it loads them as UINT64_MAX. Host work goes on
    // while asleep too.
    std::function<void()> hostService;
    uint64_t hostNextNs = UINT64_MAX;
    uint64_t hostUartNextNs[3]{UINT64_MAX, UINT64_MAX, UINT64_MAX};
    uint64_t hostNetNextNs = UINT64_MAX;
    // Runs right after a watchdog reset, at the instruction where it happens, for the board's inputs and host peers
    // (host side, not saved).
    std::function<void()> watchdogResetHook;

    // A byte from a UART's far end (host serial or infrared), and the UART's bit rate from UBRDIV and its clock.
    void uartReceive(unsigned channel, uint8_t byte);
    uint32_t uartBaud(unsigned channel) const;

    // Bytes each UART sends: channel, byte.
    std::function<void(unsigned, uint8_t)> uartSink;
    std::function<void(unsigned, uint8_t)> boardUartSink;
    std::function<void(unsigned)> boardUartConfigured;
    // Every SFR access, for traces: pc, physical address, size, write, value.
    std::function<void(uint32_t, uint32_t, unsigned, bool, uint32_t)> mmioTrace;

    S3cIntc intc;
    S3cClock clock;
    S3cMemoryController memory;
    S3cPwm pwm;
    S3cWatchdog watchdog;
    S3cRtc rtc;
    S3cSdi sdi;
    S3cUsbDevice usbDevice;
    S3cAdc adc;
    S3cDma dma;
    S3cIis iis;
    S3cIic iic;
    Uda1380 codec;
    // A board's codec in the UDA1380's place (iic.device too). Its owner keeps and saves its registers.
    S3cAudioCodec* boardCodec = nullptr;
    // False after loading a state saved before the machine kept its sound (no "AUDI" section).
    bool stateHadSound = true;
    S3cGpio gpio;
    S3cUart uarts[3];
    S3cSpiKeyboard spiKeyboard;
    S3cLcd lcd;
    S3cNand nand;
    uint8_t steppingstone[4096];

   private:
    explicit S3c2442Machine(const S3c2442Options& options);
    static bool access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data);
    static bool cacheCheck(void* context, uint32_t address, uint32_t size, bool write);
    bool mmio(uint32_t address, unsigned size, bool write, uint32_t& value);
    bool refuse(uint32_t address, unsigned size, bool write, uint32_t value, const std::string& text);
    void advance(uint64_t cpuCycles);
    // The CPU's clock over the clocks an instruction takes, times the Faster multiplier: the CPU cycles counted (one an
    // instruction) in a second of guest time.
    uint64_t cpuHz() const {
        return (options.deviceEmulator ? 203000000 : clock.cpuClock() * 100 / options.instructionClocks) * multiplierNum /
               multiplierDen;
    }
    uint64_t peripheralHz() const { return options.deviceEmulator ? 50750000 : clock.pclk(); }
    uint32_t multiplierNum = 1, multiplierDen = 1;
    // Applies the time of the instructions the running interpreter call has finished (batchAdvanced of them
    // already), so an SFR access sees the time at its instruction.
    void catchUp();
    uint32_t step(uint64_t n, bool defer = false);
    void runFast(uint64_t n);
    uint64_t skipDelay(uint64_t left, bool exact = false, uint32_t probeHead = 0);
    uint64_t skipCountLoop(uint64_t left);
    void findDeviceEmulatorIdleLoops();
    uint64_t skipDeviceEmulatorIdle(uint64_t left, bool exact = false);
    uint64_t skipExact(uint64_t n);
    // Exact: the head of the delay loop whose pass skipExact just finished, UINT32_MAX for none.
    uint32_t exactDelayHead = UINT32_MAX;
    bool peekCode(bool exact, uint32_t va, uint32_t& word, uint32_t& pa);
    bool peekData(bool exact, uint32_t va, uint32_t* word, uint32_t& pa);
    std::array<uint32_t, 2> idleLoopHeads{};
    std::array<uint8_t, 2> idleLoopLayouts{};
    unsigned idleLoopCount = 0;
    bool idleLoopsFound = false;
    static uint8_t* leanPage(void* context, uint32_t pa, bool write, bool* counted);
    static bool leanRead(void* context, uint32_t pa, uint32_t size, uint32_t pc, uint32_t ran, uint32_t left, bool single,
                         uint32_t* value, uint32_t* cost);
    static bool leanWrite(void* context, uint32_t pa, uint32_t size, uint32_t value, uint32_t ran, uint32_t left,
                          uint32_t* cost);
    static bool leanGuard(uint32_t instruction, const uint32_t* registers, uint32_t cpsr, uint32_t spsr);
    // CPU cycles to the next event; with wakeOnly, only events that can wake an idle CPU: interrupts
    // INTMSK (and INTSUBMSK, LCDINTMSK) let through, and a watchdog reset. With openTimers, a PWM timer
    // whose interrupt INTMSK holds back isn't an event (Fast spans): advance() applies its underflows
    // later just the same, and every guest look at it (SFR access, lean PWM read) settles time first.
    uint64_t cyclesToEvent(bool wakeOnly = false, bool fast = false) const;
    // Sleep: the sources that wake it, pending now; time asleep, which moves only the RTC.
    uint32_t wakeSources() const;
    void sleepAdvance(uint64_t cpuCycles);
    void wake();
    void watchdogReset();
    // IIS frames: each sends, receives and keeps the FIFOs topped up through DMA.
    void audioFrames(uint64_t frames);
    void emitPwmTone(uint64_t fromNs);
    void pumpAudioDma();
    // CPU cycles until a DMA interrupt the IIS's frames bring, UINT64_MAX with none; wakeOnly as cyclesToEvent.
    uint64_t audioCyclesToEvent(bool wakeOnly, bool frameBoundary = false) const;
    uint64_t iisMasterHz() const;
    bool codecPowered() const;
    bool adcOn() const { return boardCodec ? boardCodec->adcOn() : codecPowered() && codec.adcOn(); }
    // After a GPIO write: the codec's reset pin (GPD0, high resets it).
    void codecPins();
    bool codecResetHigh = false;
    uint64_t iisRest = 0;
    // After an SDI or DMA access: SDI DMA requests served, INT_SDI's level.
    void sdClock();
    void sdiService();
    // After a GPIO write: the card's supply.
    void sdPowerPins();
    // After a GPIO or clock write: whether the host sees the USB device, counting each time it shows up.
    void usbPins();
    bool usbVbusOn = false, usbListeningWas = false;
    void (*usbPortNotify)(void*) = nullptr;
    void* usbPortNotifyContext = nullptr;
    uint64_t usbVbusOffNs = UINT64_MAX;
    uint32_t usbEnables = 0;
    // The Wi-Fi chip's power and reset pins after a GPIO change; its events and interrupt pin.
    void wifiPins();
    void wifiService();
    bool wifiLiveWas = false, wifiBusTrace = false;
    uint64_t wifiNext = UINT64_MAX;
    VSD* sdVsd = nullptr;
    std::unique_ptr<S3cSdCard> sdAdapter;
    bool sdPowerWas = true;
    void hardReset(uint32_t gstatus2);
    void startAfterReset();
    std::array<uint8_t, 2048> bootSram{};
    void resetBlocks();
    // sfrWrite: the change comes from an SFR write, so a new IRQ waits irqWriteLatency instructions.
    void updateLines(bool sfrWrite = false);

    S3c2442Options options;
    S3c2442StopInfo stopped;
    bool pcStopsArmed{}, leaveStop{};
    ArmCpu* cpuCore = nullptr;
    ArmMem* mem = nullptr;
    PatchDispatch* patches = nullptr;
    std::unique_ptr<PacePatch> pacePatch;
    SystemState* systemState = nullptr;
    ArmRam* ram[4] = {};
    uint8_t* ramBuffer = nullptr;
    MemoryBuffer ramMemory{};
    static void undefinedTaken(void* context, uint32_t pc, uint32_t instr);
    // The first undefined instruction since the last check that isn't the guest's own, to stop on.
    bool undefinedPending = false;
    uint32_t undefinedStopPc = 0, undefinedStopInstr = 0;
    uint64_t vfpProbes = 0, breakpoints = 0, undefineds = 0;
    bool irqLine = false, fiqLine = false;
    // An IRQ an SFR write raised, held from the CPU until retiredCount reaches irqHeldUntil.
    bool irqHeld = false;
    uint64_t irqHeldUntil = 0;
    uint64_t retiredCount = 0, cycleCount = 0, idleCount = 0, elapsedNs = 0;
    // Remainders of each clock domain in CPU cycles times the domain's rate.
    uint64_t pclkRest = 0, hclkRest = 0, rtcRest = 0, nsRest = 0;
    bool debugWriteSeen = false;
    bool sleeping = false;
    uint64_t sleeps = 0, wakes = 0, watchdogResetCount = 0;
    uint32_t lastWake = 0;
    uint64_t batchAdvanced = 0;
    uint32_t leanAdvanced = 0;  // of the running lean call, by leanRead
    // Cycles runFast's translated, lean and recorded runs have retired but not yet applied with advance(). With no event
    // due in the span, applying them in one go gives the same state, so it waits for anything that reads the
    // blocks' time: board I/O, a delay skip, a WTCNT read and the end of the span.
    uint64_t fastOwed = 0;
    void settleFast() {
        if (!fastOwed) return;
        const uint64_t n = fastOwed;
        fastOwed = 0;
        advance(n);
    }
    bool sfrAccessed = false;  // since the Fast span started
    // The Z22: an NFADDR write, after which the NAND driver may wait in a count loop (skipCountLoop).
    bool nandAddressed = false;
    bool fastOn = false, spinOn = false;
    uint64_t jitRetiredCount = 0, leanRetiredCount = 0, stepRetiredCount = 0;
    uint64_t delaySkipCount = 0, delaySkipRetiredCount = 0;
    std::vector<uint32_t> history;
    size_t historyNext = 0;
};

#endif
