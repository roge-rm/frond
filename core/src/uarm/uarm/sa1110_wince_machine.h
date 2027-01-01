#ifndef FROND_SA1110_WINCE_MACHINE_H
#define FROND_SA1110_WINCE_MACHINE_H

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "audio_input.h"
#include "jornada_audio.h"
#include "soc_SA11x0.h"
#include "win_machine_stop.h"
#include "UsbHostHooks.h"

struct ArmCpu;
struct ArmMem;
struct ArmRom;
struct PacePatch;
struct PatchDispatch;
struct SystemState;
class HostInfraredPort;
class HostUartPort;
class JornadaLink;
class Sa1110UsbPort;
class UsbDevicePort;
class StateReader;
class StateWriter;

class Sa1110WinCeMachine {
   public:
    static constexpr uint32_t dramBase = 0xc0000000, bankSpan = 0x08000000;
    struct Bank {
        uint32_t bytes = 0;
        uint8_t columns = 10;
    };
    struct Config {
        std::array<Bank, 4> banks{};
        uint32_t cpuid = 0x6901b118;
        uint32_t rtcStart = 0;
        uint32_t boardId = 0;
        bool sa1110 = true;
        bool fast = false;
        bool jornadaSerial = false;
        bool jornadaUsb = false;
        bool collieSerial = false;
    };
    class Board {
       public:
        virtual ~Board() = default;
        virtual void reset(Sa11x0&, Sa11x0::Reset) {}
        // Static bus ranges with zero reads and ignored writes can run to the next event.
        virtual bool staticZero(unsigned, uint32_t, unsigned) const { return false; }
        virtual bool staticAccess(unsigned, uint32_t, uint16_t, unsigned, bool, uint32_t&) { return false; }
        virtual bool cardAccess(unsigned, Sa11x0::CardSpace, uint32_t, unsigned, bool, uint32_t&) { return false; }
        virtual bool flashReadOverride() const { return false; }
        virtual void readFlash(const uint8_t*, uint32_t, unsigned, uint8_t*) const {}
        virtual bool writeFlash(const uint8_t*, uint32_t, unsigned, uint32_t) { return false; }
        virtual bool socAccess(uint32_t, unsigned, bool, uint32_t&) { return false; }
        virtual void gpioChanged(Sa11x0&, uint32_t) {}
        virtual uint16_t sspTransfer(uint16_t, uint64_t) { return 0xffff; }
        virtual void serialTx(unsigned, uint8_t, uint64_t) {}
        virtual void advance(uint64_t, Sa11x0&) {}
        virtual uint64_t nsToEvent() const { return UINT64_MAX; }
        virtual bool lcdPowered() const { return true; }
        // Opt in once all board state can be saved and restored.
        virtual bool supportsState() const { return false; }
        virtual void save(StateWriter&) const {}
        // A refused board section leaves its state unchanged.
        virtual bool load(StateReader&);
        virtual void bindMachine(Sa1110WinCeMachine&) {}
        virtual void stateReplaced() {}
        void setAudioOutput(jornadaAudio::Output::Sink sink) { audioOutput.setSink(std::move(sink)); }
        void setAudioInput(const AudioInputSource* source) { audioSource = source; }
        virtual AudioInputDemand audioInputDemand() const { return {}; }

       protected:
        int16_t microphoneSample() const;
        jornadaAudio::Output audioOutput;
        const AudioInputSource* audioSource = nullptr;
    };

    static std::unique_ptr<Sa1110WinCeMachine> create(const Config&, std::vector<uint8_t> flash,
                                                     std::unique_ptr<Board>, std::string& error);
    ~Sa1110WinCeMachine();

    void hardReset(uint32_t rtcSeconds);
    void softReset();
    WinStop run(uint64_t clocks);
    uint32_t pc() const;
    uint64_t cycles() const { return cycleCount; }
    uint64_t nanoseconds() const { return elapsedNs; }
    uint64_t idleCycles() const { return idleCount; }
    uint64_t jitInstructions() const { return jitRetired; }
    uint64_t ostPollIterations() const { return ostPollSkipped; }
    uint64_t bootKeyPollIterations() const { return bootKeyPollSkipped; }
    uint64_t modemPollIterations() const { return modemPollSkipped; }
    uint32_t clockHz() const { return soc.cpuHz(); }
    const WinStopInfo& stopInfo() const { return stopped; }
    std::string stopText() const;
    ArmCpu* cpu() { return cpuCore; }
    Sa11x0& peripherals() { return soc; }
    const Sa11x0& peripherals() const { return soc; }
    Board& board() { return *hardware; }
    HostUartPort* serialPort();
    HostInfraredPort* infraredPort();
    void serialPinsChanged();
    UsbDevicePort usbDevicePort();
    void setUsbCable(bool attached);
    bool usbCableAttached() const;
    void setUsbHostHooks(const UsbHostHooks* hooks);
    void kickPeripheral() { finishInstruction(); }
    // Companion bus masters and the boot probe use the same physical bus as the CPU.
    bool physicalAccess(uint32_t address, unsigned width, bool write, void* data);
    bool dmaAccess(uint32_t address, unsigned width, bool write, uint32_t& value);
    bool dmaRamRange(uint32_t address, unsigned size);
    bool dmaRamAccess(uint32_t address, void* data, unsigned size, bool write);
    bool lcdFrame(Sa11x0::Frame& out);
    bool saveState(std::vector<uint8_t>& out, std::string& error);
    bool loadState(const uint8_t* data, size_t size, std::string& error);
    // Called on accepted MMIO accesses, including static chip selects. The PC is virtual.
    std::function<void(uint32_t pc, uint32_t address, unsigned width, bool write, uint32_t value)> trace;

   private:
    Sa1110WinCeMachine(const Config&, std::vector<uint8_t>, std::unique_ptr<Board>);
    static bool busAccess(void*, uint32_t, uint_fast8_t, bool, void*);
    static void flashRead(void*, uint32_t, uint_fast8_t, uint8_t*);
    static bool flashWrite(void*, uint32_t, uint_fast8_t, const void*);
    static void undefined(void*, uint32_t, uint32_t);
    bool access(uint32_t, unsigned, bool, void*);
    bool refuse(uint32_t, unsigned, bool, const void*);
    void reset(Sa11x0::Reset, uint32_t);
    void updateInterrupts();
    void advance(uint64_t clocks);
    void catchUp();
    unsigned stepCpu(uint32_t budget);
    void finishInstruction();
    void observeOstRead(uint32_t address, unsigned width, bool write, uint32_t value);
    void foldOstPoll(uint64_t clocks);
    uint32_t bootKeyPollIssue();
    unsigned stepWithModemPoll(uint32_t budget, uint64_t clocks);
    void clearModemPollWatch();
    uint64_t clocksToEvent() const;
    uint32_t accessPc() const;
    uint32_t ramOffset(uint32_t, size_t);
    uint8_t* ramAddress(uint32_t, size_t);
    static uint8_t* fastPage(void*, uint32_t, bool, bool*);
    uint64_t jitRetired = 0;
    void refreshFlashDecode();
    void refreshRamDecode(uint32_t control);

    Config config;
    std::vector<uint8_t> flash;
    uint32_t flashCrc = 0;
    bool flashOverride = false;
    std::unique_ptr<Board> hardware;
    Sa11x0 soc;
    std::unique_ptr<JornadaLink> link;
    std::unique_ptr<Sa1110UsbPort> usbDevice;
    UsbHostHooks usbHost;
    std::array<std::vector<uint8_t>, 4> ram;
    uint64_t ramControl = UINT64_MAX;
    std::array<uint32_t, 4> ramBytes{};
    ArmMem* bus = nullptr;
    ArmRom* rom = nullptr;
    ArmCpu* cpuCore = nullptr;
    PacePatch* pace = nullptr;
    PatchDispatch* patches = nullptr;
    SystemState* systemState = nullptr;
    uint64_t cycleCount = 0, elapsedNs = 0, idleCount = 0, nsRest = 0;
    unsigned interruptPins = 0, batchAdvanced = 0;
    bool cpuStepping = false;
    struct OstSample {
        uint64_t at = 0, end = 0;
        uint32_t pc = 0, start = 0, limit = 0, value = 0, va = 0, hz = 0;
    };
    OstSample ostSample, ostPrevious;
    uint64_t ostPeriod = 0, ostPollSkipped = 0, bootKeyPollSkipped = 0;
    unsigned bootKeyPollPhase = 0;
    uint64_t modemPollUntil = 0, modemPollPeriod = 0, modemPollSkipped = 0;
    uint32_t modemPollHead = 0;
    WinStopInfo stopped;
};

#endif
