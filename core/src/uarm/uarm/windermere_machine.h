#ifndef FROND_WINDERMERE_MACHINE_H
#define FROND_WINDERMERE_MACHINE_H

// The Psion ARM710 machine. On Windermere (Revo and 5mx), guest time is the CPU's clocks at the rate PWRCNT
// picks. Exact runs the interpreter with the ARM710T cost model. Fast runs Dynarmic blocks and the lean path
// over DRAM and ROM, with the interpreter for register accesses, CP15 writes, aborts and interrupts, and
// charges a flat 3.5 clocks an instruction. Eiger Fast uses bounded Dynarmic blocks with the Exact clocks.
// CS0 and CS1 ROM repeat through their 256 MiB windows.
// The 5mx Pro has only 128 KiB boot flash at 0. Windermere registers start at 0x80000000. DRAM starts at
// 0xc0000000 and repeats through its bank, with the other three banks empty for the bootstrap's sizing. Any other
// access, and any Windermere register not modelled, stops the run with the address and pc.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "HostUartPort.h"
#include "geofox_keys.h"
#include "geofox_pointer.h"
#include "memory_buffer.h"
#include "psion_etna.h"
#include "revo_board.h"
#include "revo_eeprom.h"
#include "revo_gauge.h"
#include "revo_power.h"
#include "soc_Eiger.h"
#include "soc_Windermere.h"

struct ArmCpu;
struct ArmMem;
class ClPs6700;
class GeofoxPcCard;
class GeofoxModem;

enum class WinStop : uint8_t {
    running,
    budget,      // the clock budget ran out
    refused,     // an access the machine doesn't model
    idleNoWake,  // halted with no interrupt that can come
    undefined,   // the CPU took the undefined instruction exception
};

struct WinStopInfo {
    WinStop stop = WinStop::running;
    uint32_t pc = 0, address = 0, value = 0;
    uint8_t size = 0;
    bool write = false;
    std::string text;
};

class WindermereMachine {
   public:
    static constexpr uint32_t dramBase = 0xc0000000, bankSize = 0x10000000;

    // nullptr with the reason in error when the machine can't be made. fast picks the Fast engine
    // (setFastEngine); a build without Dynarmic runs Exact.
    static std::unique_ptr<WindermereMachine> create(const WindermereOptions& options, std::vector<uint8_t> rom,
                                                     bool fast, std::string& error);
    static std::unique_ptr<WindermereMachine> create(const WindermereOptions& options, std::vector<uint8_t> rom,
                                                     std::string& error);
    ~WindermereMachine();

    // Power on: every block to its reset state, the CPU at 0 in SVC with the MMU off, PWRSR's cold start
    // flag set. With options.keepClockOnColdStart EPOC's first clock setting is dropped (WinRtc::keepNextSet).
    void start() { boot(true); }
    // The reset button keeps DRAM and the RTC so EPOC warm boots and keeps C:.
    void softReset();
    // A cold start, as for all power taken away: DRAM cleared (C: goes with it), the RTC at rtcSeconds, then
    // start().
    void hardReset(uint32_t rtcSeconds);

    // The whole machine between two run calls: CPU, its cost model, DRAM, the blocks, the EEPROM, the inputs
    // and the clocks. loadState checks all of it before taking any, so a refused state leaves this machine
    // as it was. The ROM and options aren't in it; a state only loads into a machine made with the same ones.
    static constexpr uint32_t stateVersion = 8;
    bool saveState(std::vector<uint8_t>& out, std::string& why);
    bool loadState(const uint8_t* data, size_t size, std::string& why);
    // Moves the RTC on by seconds, as for a machine closed that long.
    void forwardClock(uint64_t seconds);
    // Runs until the machine stops or about clocks more CPU clocks have passed, halted time included.
    WinStop run(uint64_t clocks);
    // Fast (translated blocks, the lean path, the interpreter where both refuse) or Exact (the interpreter).
    // False when Fast isn't in this build. Switching drops translated code.
    bool setFastEngine(bool fast);
    bool fastEngine() const { return fastOn; }
    // Fast instruction counts. The lean and interpreter counts are for Windermere.
    uint64_t jitRetired() const { return jitRetiredCount; }
    uint64_t leanRetired() const { return leanRetiredCount; }
    uint64_t stepRetired() const { return stepRetiredCount; }

    // Host work on guest time (bytes from a serial or infrared host): run calls hostService once elapsedNs
    // reaches hostNextNs, between instructions, so the work lands at the same guest time whatever the run
    // slices are. UINT64_MAX for none; hostService sets the next one.
    uint64_t hostNextNs = UINT64_MAX;
    std::function<void()> hostService;
    const WinStopInfo& stopInfo() const { return stopped; }
    std::string stopText() const;

    uint64_t cycles() const { return cycleCount; }
    uint64_t idleCycles() const { return idleCount; }
    uint64_t nanoseconds() const { return elapsedNs; }
    uint32_t pc() const;
    ArmCpu* cpu() { return cpuCore; }
    bool halted() const { return halt; }
    // In standby after a STBY write: the CPU waits like HALT for an interrupt INTENS lets through.
    bool inStandby() const { return standby; }

    // Inputs. A key at its matrix spot (revoKeys); Esc also drives the wake-up pin (the On key).
    void setKey(unsigned column, unsigned row, bool down);
    bool keyDown(unsigned column, unsigned row) const {
        if (!validKey(column, row)) return false;
        const uint16_t keys = geofox() ? geofoxMatrix[column] : column < 8 ? matrix[column] : osarisModifiers;
        return keys & (1u << row);
    }
    void setCaseOpen(bool open);
    bool caseOpen() const { return lidOpen; }
    // The pen on the panel at LCD pixel x, y (outside the LCD for the panel around it): EINT3 follows it
    // and the touch channels read the point (revoBoard::touchReading).
    void setPen(bool down, int x = 0, int y = 0);
    bool penDown() const { return pen; }
    bool geofoxUsKeyboard() const { return options.series5Eeprom.words[2] != 0; }
    void setGeofoxKeyboard(bool us) { options.series5Eeprom.words[2] = options.series5Eeprom.words[3] = us; }
    void setPointerPosition(int x, int y);
    void setPointerMenu(bool down);
    // The Geofox touchpad: moves the pointer by screen pixels, and Touch without moving it.
    void movePointerBy(int dx, int dy);
    void setPointerTouch(bool down);
    bool pointerMenuDown() const { return geofoxPointer.menuDown(); }
    void setPowerKey(bool down);
    bool powerKeyDown() const { return geofoxPowerKey; }
    bool insertCompactFlash(bool writeProtected);
    void ejectCompactFlash();
    bool compactFlashInserted() const;
    bool setGeofoxModem(bool inserted, std::string& error);
    bool geofoxModemInserted() const { return bool(geofoxModem); }
    std::string geofoxModemState() const;
    void setCompactFlashWriteProtect(bool locked);
    void setCompactFlashSwapOnLoad(bool allow) { cfSwapOnLoad = allow; }
    // The battery and mains inputs (revo_power.h): the battery and reference channels, PWRSR's mains bit, PB7
    // (charger running), the battery low FIQ on the line's rise and again after a reset while it's up, and the
    // gauge's charge. They stay through resets; a state load keeps the ones set here but takes the battery low
    // line's saved level, so the caller sets them again after one to move the gauge and raise battery low if
    // the setting has it up and the saved machine didn't.
    void setPower(const revoPower::Inputs& in);
    const revoPower::Inputs& power() const { return powerIn; }
    // Screen contrast, 0 to 31: the guest's setting plus the user's offset, clamped.
    unsigned contrast() const;
    bool backlightOn() const;
    bool fixedBuzzer() const { return eiger && eiger->fixedBuzzer(); }
    bool recorderLightOn() const;
    uint32_t codecGain() const;
    bool codecPowered() const;
    std::function<uint8_t()> microphoneSample;
    int userContrast = 0;
    // Accesses to the empty DRAM banks (the bootstrap's sizing makes some).
    uint64_t emptyBankAccesses = 0;

    // Repeated passes of known EPOC register polls can run at once up to the next event. Windermere uses
    // the skip in both engines and Eiger uses it in Fast. Set pollSkip=false or FROND_POLL_SKIP=0 to disable it.
    // The Pro bootloader's sector copy from the CompactFlash data port (copyPass) goes the same way; pollSkip
    // turns it off too, FROND_COPY_SKIP=0 at create turns off only the copy.
    bool pollSkip = true;
    uint64_t pollSkips() const { return pollSkipCount; }
    uint64_t pollSkipClocks() const { return pollSkipClockCount; }
    uint64_t copySkips() const { return copySkipCount; }
    uint64_t copySkipClocks() const { return copySkipClockCount; }

    // Faster and Uncapped: the CPU runs num / den times the clock PWRCNT picks, with guest time, the timers
    // and the RTC as at that clock. 1 / 1 is Original. Not saved; the runner sets it.
    void setClockMultiplier(uint64_t num, uint64_t den);
    // Uncapped: the CPU runs hz clocks a guest second, or PWRCNT's clock when that's more, read at every use
    // so a PWRCNT change inside a run takes effect at once. Ends a multiplier; setClockMultiplier ends it.
    void setClockRate(uint64_t hz);
    // CPU clocks a guest second at the board clock, with the selected speed applied.
    uint64_t runHz() const;

    // Keeps the pc of the last n instructions, one instruction per step while on.
    void keepHistory(size_t n) { history.assign(n, 0); historyNext = 0; }
    std::vector<uint32_t> recentPcs() const;
    // Called after each instruction while history is kept, with its pc.
    std::function<void(uint32_t)> stepHook;

    const uint8_t* dram() const { return ramBuffer; }
    // Reads physical DRAM in a populated bank and its copies.
    bool readDram(uint32_t address, void* data, size_t n) const;
    bool writeDram(uint32_t address, const void* data, size_t n);
    bool englishProKeyboard() const;
    // The frame the LCD shows now (winLcdDecode); false if DBAR1 isn't in DRAM or the depth isn't known.
    bool lcdOn() const { return !standby && (eiger ? eiger->lcdOn() : soc.lcd.on()); }
    bool screen(WinFrame& out) const;
    // The frame as greys at contrast() (revoBoard::shade), width x height bytes.
    bool screenGrey(std::vector<uint8_t>& grey, unsigned& width, unsigned& height) const;
    uint32_t romChecksum() const { return romCrc; }
    uint32_t dramBytes() const { return options.ramBytes; }

    // Every register access: pc, physical address, size, write, value.
    std::function<void(uint32_t, uint32_t, unsigned, bool, uint32_t)> mmioTrace;
    // Bytes the UARTs send: 0 UART1, 1 UART2.
    std::function<void(unsigned, uint8_t)> uartSink;
    // The infrared port for HostInfrared: UART1, whose bytes reach the peer while the transceiver is on
    // (infraredOn). A reset or a state load tells the peer (SerialHostHooks::replaced).
    HostInfraredPort* infraredPort();
    // The serial port for HostSerial: UART2 (UART1 on Series 5), RTS and DTR on PC0 and PC1 (low), the RS-232
    // driver on PC3 and CTS, DSR and DCD in on FLG. A reset or a state load detaches the host, which attaches
    // again; the host's modem inputs stay.
    HostUartPort* serialPort();
    bool serialPowered() const;
    bool serialRts() const;
    bool serialDtr() const;
    // The host's modem inputs (hostUart* bits).
    void setSerialInputs(uint8_t asserted);
    // Guest time for a UART's far end: a byte slot's own time while one is handled, else now.
    uint64_t uartTimeNs() const;
    // UART1 enabled in SIR mode with the transceiver powered (PC5, which Euart1 sets at power up).
    bool infraredOn() const;
    // The IR transceiver is powered (PC5 driven high).
    bool infraredPowered() const;

    Windermere soc;
    RevoEeprom eeprom;
    // The BQ2018 on PD7, on the battery: resets leave it alone; it's saved with the machine.
    RevoGauge gauge;

   private:
    explicit WindermereMachine(const WindermereOptions& options);
    bool wakeKeyDown() const;
    void driveWakePin(bool level);
    void pulseWakePin();
    void setStandby(bool sleeping);
    void applyCase();
    bool lidOpen = true;
    void boot(bool cold);
    static bool access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data);
    struct Asic {
        uint32_t base, size;
        bool (WindermereMachine::*access)(uint32_t offset, unsigned size, bool write, uint32_t& value);
    };
    bool windermereMmio(uint32_t offset, unsigned size, bool write, uint32_t& value);
    bool eigerMmio(uint32_t offset, unsigned size, bool write, uint32_t& value);
    const Asic asic;
    std::optional<Eiger> eiger;
    Microwire16x16 series5Eeprom;
    bool geofox() const { return options.asic == WindermereOptions::Asic::eigerGeofox; }
    bool osaris() const { return options.asic == WindermereOptions::Asic::eiger7111; }
    bool validKey(unsigned column, unsigned row) const;
    bool hasEtna() const { return options.series5mx || series5Etna(); }
    bool series5Etna() const { return options.asic == WindermereOptions::Asic::eiger7110; }
    uint32_t ramBankBytes() const { return options.ramBankBytes ? options.ramBankBytes : options.ramBytes; }
    // Physical DRAM bank number, or -1 outside a populated bank.
    int dramBank(uint32_t address) const;
    bool refuse(uint32_t address, unsigned size, bool write, uint32_t value, const std::string& text);
    static void undefinedTaken(void* context, uint32_t pc, uint32_t instr);
    void pins();
    void updateLines();
    void catchUp();
    void advance(uint64_t clocks);
    uint64_t cyclesToEvent() const;
    void step(uint64_t clocks);
    void runFast(uint64_t clocks);
    void chargeFast(uint64_t instructions);
    void settle(uint64_t ran);
    bool flatFastTiming() const { return fastOn && !eiger; }
    void notePollRead();
    void pollPass(unsigned loop, uint64_t target);
    bool pollCodeHere(unsigned loop) const;
    void copyPass(uint64_t target);
    static uint8_t* leanPage(void* context, uint32_t pa, bool write, bool* counted);
    static bool leanGuard(uint32_t instruction, const uint32_t* registers, uint32_t cpsr, uint32_t spsr);

    WindermereOptions options;
    WinStopInfo stopped;
    PsionEtna etna;
    std::unique_ptr<ClPs6700> osarisCard;
    std::unique_ptr<GeofoxPcCard> geofoxCard;
    std::unique_ptr<GeofoxModem> geofoxModem;
    uint64_t cardStoreEpoch = 0;
    void updateGeofoxCardLines();
    bool geofoxCardAccess(uint32_t address, unsigned size, bool write, void* data);
    PsionEtna::CardId cardStoreId{};
    bool cfSwapOnLoad = false;
    void updateEtnaLines();
    void updateOsarisCardLines();
    bool osarisCardAccess(uint32_t address, unsigned size, bool write, void* data);
    bool etnaAccess(uint32_t offset, unsigned size, bool write, uint32_t& value);
    std::vector<uint8_t> romImage;
    uint32_t romCrc = 0;
    ArmCpu* cpuCore = nullptr;
    ArmMem* mem = nullptr;
    uint8_t* ramBuffer = nullptr;
    MemoryBuffer ramMemory{};
    bool irqLine = false, fiqLine = false, halt = false, standby = false, pen = false;
    revoPower::Inputs powerIn;
    void applyPower(bool edges);
    uint8_t matrix[8]{}, osarisModifiers = 0;
    std::array<uint16_t, geofoxKeys::columns> geofoxMatrix{};
    GeofoxPointer geofoxPointer;
    bool geofoxPowerKey = false;
    void updateGeofoxPointerLine();
    // The touch panel's X and Y readings for the pen's last point; a reset puts them back on the ADC while
    // the pen is down, the --adc levels otherwise.
    uint16_t touchRaw[2]{};
    uint8_t keyboardRows(uint8_t kscan) const;
    bool undefinedPending = false;
    bool fastOn = false;
    // A register access since the Fast span started: the span ends after it, as it may have moved the next event.
    bool mmioSeen = false;
    uint64_t jitRetiredCount = 0, leanRetiredCount = 0, stepRetiredCount = 0;
    // Fast's charge remainder, in 1 / fastClocksDen clocks (chargeFast).
    uint64_t fastRest = 0;
    uint32_t undefinedPc = 0, undefinedInstr = 0;
    uint64_t cycleCount = 0, idleCount = 0, elapsedNs = 0, batchAdvanced = 0;
    // Remainders of each clock domain in CPU clocks times the domain's rate.
    uint64_t nsRest = 0, rest512k = 0, rest2k = 0, rest32k = 0;
    std::vector<uint32_t> history;
    size_t historyNext = 0;
    uint64_t multiplierNum = 1, multiplierDen = 1, fixedHz = 0;
    // Poll skip: the loops this ROM has (a bit each), the loop whose read ended the last batch (index + 1),
    // and the pass start kept to compare the next one with.
    uint32_t pollLoopsFound = 0;
    unsigned pollHit = 0;
    struct PollMark;
    std::unique_ptr<PollMark> pollMark;
    // Copy skip: the Pro bootloader's sector copy is in the flash, its read just ran, the pass start kept.
    bool copyLoopFound = false, copyHit = false;
    std::unique_ptr<PollMark> copyMark;
    uint64_t copyQuietUntil = 0, copySkipCount = 0, copySkipClockCount = 0;
    struct InfraredPort;
    std::unique_ptr<InfraredPort> irPort;
    struct SerialPort;
    std::unique_ptr<SerialPort> dockPort;
    uint8_t serialInputs = 0;
    // DTR at the dock cable as pins() last saw it and its edges, for the host's job boundaries. Not saved.
    bool cableDtr = false;
    uint32_t dtrDrops = 0, dtrRises = 0;
    bool sharedUart() const { return series5Etna() || osaris() || geofox(); }
    unsigned serialUartIndex() const { return sharedUart() ? 0 : 1; }
    void bindSharedUart();
    void serialDtrChanged();
    void serialSend(uint8_t byte);
    void serialReplaced();
    bool irWasOn = false;
    // Guest time for a UART peer while a byte slot or a byte going out is handled (InfraredPort::Time).
    bool peerTimeSet = false;
    uint64_t peerTimeNs = 0;
    struct PeerTime {
        WindermereMachine& m;
        bool was;
        uint64_t before;
        PeerTime(WindermereMachine& m, uint64_t at) : m(m), was(m.peerTimeSet), before(m.peerTimeNs) {
            m.peerTimeSet = true;
            m.peerTimeNs = at;
        }
        ~PeerTime() { m.peerTimeSet = was; m.peerTimeNs = before; }
    };
    void infraredReplaced();
    void infraredSend(uint8_t byte);
    void infraredChanged();
    uint64_t pollQuietUntil = 0, runSerial = 0, pollSkipCount = 0, pollSkipClockCount = 0;
};

#endif
