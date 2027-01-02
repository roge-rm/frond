#pragma once

#include "BatteryPower.h"
#include "hplx_pc_uart.h"
#include "nokia_geos_mmc.h"
#include "nokia_geos_rbus.h"
#include "radio/PhoneLine.h"
#include "radio/CallVoice.h"
#include "audio_input.h"
#include "modem/FaxModem.h"
#include "modem/LineSwitch.h"
#include "modem/PppServer.h"
#include "x86_cpu.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct AudioQueue;

namespace frond::nokiaGeos {

enum class BoardModel { sc450, e3g };

class Board : public x86::Bus, public HostInfraredPort {
public:
    explicit Board(std::vector<uint8_t> osFlash, std::vector<uint8_t> userFlash,
                   x86::Engine engine = x86::Engine::exact, BoardModel model = BoardModel::sc450);
    Board(const Board&) = delete;
    Board& operator=(const Board&) = delete;
    std::vector<uint8_t> saveState();
    bool loadState(const std::vector<uint8_t>& bytes);
    void powerCycle();
    void setSpeakerQueue(AudioQueue* queue);
    AudioInputDemand microphoneDemand() const;
    void setMicrophoneSource(const AudioInputSource* source);
    void setBattery(const BatteryPower& battery);
    void flushSpeaker();
    bool mountMmc(std::shared_ptr<CardBacking> backing, std::string identity = {}) {
        return mmc.mount(std::move(backing), std::move(identity));
    }
    uint32_t mmcReadBlocks() const { return mmc.readBlocks(); }
    uint32_t mmcWrittenBlocks() const { return mmc.writtenBlocks(); }
    bool phoneBusy() const {
        return smsOffered || smsSubmitReply || voiceLine.ReceiptBusy() || guestVoiceSlot ||
               voiceLine.State() != frondRadio::PhoneLine::Call::Idle;
    }
    void pausePhoneLink(bool paused) { phoneLinkPaused = paused; }
    bool suspended() const { return isE3g() ? (e3gPorts[0xcae] & 0x80) && cpu.state().halted : scSuspended(); }
    uint64_t cycles() const { return timerCycles; }
    uint64_t Time() override { return timerCycles * 1000 / (cpuClock() / 1000000); }
    bool SetHooks(const SerialHostHooks* hooks) override;
    HostUartPort* serialPort() { return &cablePort; }
    bool setCableHooks(const SerialHostHooks* hooks, bool initialDsr = true);
    HostUartMode cableMode() const;
    bool cableAvailable() const { return !cableHooks.context; }
    bool cableReceiveEmpty() const { return externalUart.ReceiveEmpty(); }
    void setCableDsr(bool active);
    bool PowerEnabled() override { return infraredPowered(3); }
    bool ReceiveEnabled() override { return Mode().receive; }
    HostUartMode Mode() override;
    bool PreserveStreamOnModeChange() const override { return true; }
    void Kick() override { if (infraredPowered(2)) externalUart.Poll(); }
    bool HostIoPaused() override { return false; }
    bool Sleeping() override { return false; }
    bool KeyboardAttached() override { return false; }
    uint32_t read(uint32_t address, unsigned bytes) override;
    x86::CodeView codeBytes(uint32_t address) override;
    void write(uint32_t address, unsigned bytes, uint32_t value) override;
    uint32_t in(uint16_t port, unsigned bytes) override;
    void out(uint16_t port, unsigned bytes, uint32_t value) override;
    x86::StepResult step(bool* shutdownReset = nullptr);
    void setKey(unsigned column, unsigned row, bool pressed);
    void setLidOpen(bool open);
    bool lidOpen() const { return lidOpened; }
    // Digits, star, hash and backspace.
    void setCoverKey(char key, bool pressed);
    enum class CoverButton : uint8_t { left, right, up, down, help };
    void setCoverButton(CoverButton button, bool pressed);
    void coverCall(bool end);
    static constexpr unsigned coverWidth = 84, coverHeight = 48;
    unsigned coverScreenWidth() const { return isE3g() ? 50 : coverWidth; }
    unsigned coverScreenHeight() const { return isE3g() ? 38 : coverHeight; }
    std::array<uint8_t, coverWidth * coverHeight> coverFrame() const;
    const x86::Cpu& processor() const { return cpu; }
    const std::vector<uint8_t>& postCodes() const { return post; }
    unsigned interruptVector() const { return deliveredVector; }
    bool userFlashProgrammed() const { return programmedUserFlash; }
    std::array<std::string, 3> memoryDigests() const;
    const RbusPeer& phoneLink() const { return phone; }
    bool enableCircuitData(std::unique_ptr<frondNet::IpNetwork> network,
                           std::shared_ptr<frondModem::ModemLine> terminal = {},
                           std::string terminalNumber = {}, frondModem::FaxModem::SavePage saveFax = {},
                           bool class1Fax = false);
    bool queueIncomingFax(std::vector<uint8_t> page);
    void disableCircuitData();
    bool circuitDataEnabled() const { return bool(circuitData); }
    bool setMessaging(std::shared_ptr<frondRadio::MessagingRouter> router, std::string_view number);
    void setPhonePeer(std::unique_ptr<frondRadio::CellularLink> peer);
    bool reportOutgoingCallStarted(uint8_t slot, uint8_t kind, std::string_view number) {
        return phonePowered && phone.sendOutgoingCallStarted(slot, kind, number);
    }
    bool reportVoiceCallConnected(uint8_t slot) {
        return phonePowered && phone.sendVoiceCallConnected(slot);
    }
    bool reportVoiceCallEnded(uint8_t slot) {
        return phonePowered && phone.sendVoiceCallEnded(slot);
    }
    std::vector<uint8_t> innerFrame() const;
    std::array<uint8_t, 5> displayRegisters() const;
    uint64_t ioCount() const { return ioOperations; }
    uint32_t memoryTarget(uint32_t address) const { return decodeAddress(address); }
    uint16_t lastPort() const { return port; }
    uint32_t lastPortValue() const { return portValue; }
    bool lastPortWrite() const { return portWrite; }

private:
    class CablePort final : public HostUartPort {
    public:
        explicit CablePort(Board& board) : board(board) {}
        bool Attach(Read read, Write write, Active active, Detached detached, void* context) override;
        void Detach() override;
        bool SetInputs(uint8_t asserted) override;
        bool WantsInput() const override;
        bool ReceiverEnabled() const override { return Mode().receive; }
        uint32_t DisableCount() const override { return board.externalUart.DisableCount(); }
        void Kick() override;
        HostUartMode Mode() const override { return board.cableMode(); }
        bool Rts() const override { return board.externalUart.ModemControl() & 2; }
        bool Dtr() const override { return board.externalUart.ModemControl() & 1; }

    private:
        void replaced();
        Board& board;
        Read read = nullptr;
        Write write = nullptr;
        Active active = nullptr;
        Detached detached = nullptr;
        void* context = nullptr;
    };
    CablePort cablePort{*this};

    struct Timer {
        uint16_t reload = 0, countLatch = 0;
        uint8_t mode = 0, access = 3, low = 0, statusLatch = 0;
        bool readHigh = false, writeHigh = false, statusLatched = false;
        bool countLatched = false, loaded = false, bcd = false, gate = true;
        uint64_t started = 0;
        unsigned period() const;
        uint16_t count(uint64_t ticks) const;
        bool output(uint64_t ticks) const;
        void configure(uint8_t value);
        void latchCount(uint64_t ticks);
        void latchStatus(uint64_t ticks);
        uint8_t read(uint64_t ticks);
        void write(uint8_t value, uint64_t ticks);
    };
    struct Pic {
        uint8_t mask = 0, service = 0, pending = 0, base = 8;
        uint8_t sequence = 0, icw1 = 0, icw3 = 0;
        bool automaticEoi = false, readService = false;
        uint8_t read(bool data) const;
        void write(bool data, uint8_t value);
        int next() const;
        void acknowledge(unsigned irq);
    };

    const BoardModel model;
    bool isE3g() const { return model == BoardModel::e3g; }
    uint64_t cpuClock() const { return isE3g() ? 24000000 : 33000000; }
    uint64_t pitClock() const { return isE3g() ? 1198000 : 1189200; }
    std::array<uint8_t, 0xcb4> e3gPorts{};
    void e3gPowerEvent(unsigned source);
    uint8_t readE3gPort(uint16_t port);
    void writeE3gPort(uint16_t port, uint8_t value);
    uint32_t decodeE3gAddress(uint32_t address) const;
    std::vector<uint8_t> e3gInnerFrame() const;
    std::string firmwareIdentity;
    std::vector<uint8_t> osFlash, userFlash, ram;
    template <class Archive> void stateFields(Archive& archive, uint32_t version);
    std::vector<uint8_t> post;
    x86::Cpu cpu;
    HpLx::PcUart phoneUart, externalUart;
    SerialHostHooks infraredHooks{}, cableHooks{};
    bool cableDsr = true;
    // The latch powers the infrared transceiver. Wired COM1 only needs the cable selector.
    bool cableSelected() const { return isE3g() ? !(e3gPorts[0x3f8] & 7) : !(csc[0xea] & 1); }
    bool infraredPowered(uint8_t directions) const {
        return isE3g() ? (e3gPorts[0x3f8] & directions) != 0 : (csc[0xea] & 3) == 1 && (latch & 4);
    }
    const SerialHostHooks& externalHooks() const;
    void updateCableInputs();
    bool externalIrq = false;
    void replaceExternalPeers();
    void writeExternal(uint16_t address, uint8_t value);
    void receivePhoneByte(uint8_t byte);
    void pollVoice();
    void pollBattery();
    void clearVoiceConnection();
    struct CircuitData {
        CircuitData(std::unique_ptr<frondNet::IpNetwork> backend,
                    std::shared_ptr<frondModem::ModemLine> terminal, std::string terminalNumber,
                    std::unique_ptr<frondModem::FaxModem> faxDevice);
        std::unique_ptr<frondNet::IpNetwork> network;
        class OfflineLine final : public frondModem::ModemLine {
            bool Route(const std::string&) override { return false; }
            void Answer(uint64_t) override {}
            void HangUp() override {}
            void FromModem(const uint8_t*, size_t, uint64_t) override {}
            size_t ToModem(uint8_t*, size_t, uint64_t) override { return 0; }
            bool Carrier(uint64_t) const override { return false; }
        } offline;
        std::unique_ptr<frondModem::PppServer> ppp;
        std::shared_ptr<frondModem::ModemLine> terminal;
        frondModem::LineSwitch line;
        std::unique_ptr<frondModem::FaxModem> fax;
        frondModem::HayesModem modem;
        std::array<uint8_t, 64> output{};
        std::vector<uint8_t> incomingFax;
        size_t pending = 0;
        unsigned status = 0;
    };
    void pollCircuitData();
    void resetCircuitData();
    RbusPeer phone;
    Sim sim;
    // The cover prompt closes on load. Never save partly entered codes.
    std::string coverCode, coverPuk;
    void clearCoverCodes() { coverCode.clear(); coverPuk.clear(); }
    BatteryPower hostBattery;
    bool batteryEnabled = false, batteryReady = false, batteryPending = false;
    bool batteryReported = false;
    std::unique_ptr<CircuitData> circuitData;
    uint64_t circuitDeadline = UINT64_MAX;
    std::string droppedCircuitCall;
    frondRadio::PhoneLine voiceLine;
    uint8_t smsSubmitReply = 0;
    uint8_t smsReady = 0;
    bool phoneLinkPaused = false;
    bool smsOffered = false;
    // While waiting for ECI 8011 this is the reply deadline.
    uint64_t smsRetryAt = 0;
    static constexpr unsigned smsReplySeconds = 30;
    void pollSms();
    void resetSmsTransfer();
    void retrySms();
    uint64_t voiceDeadline = UINT64_MAX;
    std::string pendingDialNumber;
    uint8_t pendingDialKind = 0;
    uint8_t guestVoiceSlot = 0;
    bool guestVoiceConnected = false;
    uint64_t phoneDeadline = 0;
    bool phonePowered = false, phoneIrq = false;
    std::array<uint8_t, 256> csc{};
    std::array<uint16_t, 8> keys{};
    std::array<std::array<uint8_t, 6>, 4> windows{};
    std::array<uint8_t, 128> cmos{};
    uint32_t rtcPhase = 0;
    uint64_t rtcSecond = 0, rtcPeriodic = 0, rtcDeadline = 0;
    uint64_t nextRtcEdge(unsigned ticks) const;
    void scheduleRtc();
    void advanceRtc();
    void setRtcIrq();
    void tickRtcCalendar();
    uint8_t readRtc();
    void writeRtc(uint8_t value);
    std::array<uint8_t, 256> crtc{};
    std::array<Timer, 3> timers{};
    Pic master, slave;
    Mmc mmc;
    uint8_t cscIndex = 0, cmosIndex = 0, crtcIndex = 0;
    uint8_t systemControl = 0, keyboardOutput = 3, keyboardCommand = 0;
    uint8_t keyboardData = 0, keyboardConfig = 0, ppi = 0;
    uint8_t latch = 0, displayMode = 0, colour = 0, contrast = 0;
    bool forcedA20 = false, keyboardReady = false, resetPending = false;
    struct FlashState {
        struct Word { uint32_t offset; unsigned size; uint32_t data; };
        std::array<Word, 16> buffer{};
        uint8_t status = 0x80, command = 0xff, pending = 0;
        unsigned expected = 0, buffered = 0;
    };
    std::array<FlashState, 3> flash{};
    uint64_t timerCycles = 0, keyboardDeadline = 0, terminationDeadline = 0;
    uint64_t lastPitTick = 0, nextPitTickCycle = 0;
    bool keyboardNmi = false, programmedUserFlash = false;
    bool lidOpened = true, lidNmi = false;
    uint16_t coverKeys = 0;
    uint8_t coverLength = 0;
    std::array<uint8_t, 12> coverDigits{};
    enum class CoverPage : uint8_t { dial, menu, number, calls, help, book, messages, sim, ring, erase };
    static constexpr size_t coverOptions = 8;
    std::vector<std::string> coverBook, coverMessages;
    std::string offeredText;
    size_t coverOffset = 0;
    bool silent = false;
    enum class CoverCallKind : uint8_t { dialled, received, missed };
    static constexpr size_t coverHistoryLength = 20, coverNumberLength = 24;
    std::array<std::vector<std::string>, 3> coverHistory;
    CoverPage coverPage = CoverPage::dial, coverHelpFrom = CoverPage::dial;
    uint8_t coverButtons = 0, coverSelection = 0;
    size_t coverCallIndex = 0;
    void closeCoverMenu();
    void rememberCoverCall(CoverCallKind kind, std::string_view number);
    const std::vector<std::string>& coverCallList() const;
    unsigned deliveredVector = 256;
    uint64_t ioOperations = 0;
    uint16_t port = 0;
    uint32_t portValue = 0;
    bool portWrite = false;

    struct ReadPage { uint32_t source = 1, target = 0; };
    std::array<ReadPage, 8> readPages{};

    void invalidateReadPages() { readPages = {}; }
    uint32_t decodeReadAddress(uint32_t address);
    AudioQueue* speakerQueue = nullptr;
    uint64_t speakerFrame = 0, speakerFlushDeadline = 0;
    frondRadio::CallVoice callVoice{44100};
    const AudioInputSource* microphone = nullptr;
    bool deskAudio = false;
    bool callAudio = false;
    uint64_t ringStartFrame = UINT64_MAX;
    void syncCallAudio();
    uint64_t clockAlertAt = UINT64_MAX;
    void resetSpeakerOutput();
    uint64_t ticks() const;
    bool scSuspended() const { return !isE3g() && (csc[0x41] & 7) == 5; }
    void resumeSc();
    void keyboardEvent(uint8_t cause);
    uint32_t decodeAddress(uint32_t address) const;
    uint8_t readByte(uint32_t address) const;
    void writeByte(uint32_t address, uint8_t value);
    uint8_t readPort(uint16_t port);
    void writePort(uint16_t port, uint8_t value);
    uint8_t readCsc() const;
    void writeCsc(uint8_t value);
};

}
