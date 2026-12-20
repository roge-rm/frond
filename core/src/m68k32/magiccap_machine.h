#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "HostUartPort.h"
#include "audio_input.h"
#include "magiccap_asic.h"
#include "magiccap_envoy_eeprom.h"
#include "magiccap_envoy_raven.h"
#include "magiccap_card.h"
#include "magiccap_ir.h"
#include "magiccap_magicbus.h"
#include "mc68349_sim.h"

namespace MagicCap {

enum class SonyBoard { pic1000, pic2000, envoy };

class SonyMachine {
   public:
    static constexpr unsigned pic1000RamBytes = 1u << 20;
    static constexpr unsigned pic2000RamBytes = 2u << 20;
    static constexpr unsigned romBytes = 4u << 20;
    static constexpr uint32_t romBase = 0x0e000000;
    static constexpr uint32_t resetRecord = 0x000fff80;

    struct Trace {
        void* context{};
        void (*transfer)(void*, uint32_t pc, const M68k32::Access&, const M68k32::BusResult&){};
    };

    explicit SonyMachine(std::vector<uint8_t> rom, SonyBoard model = SonyBoard::pic1000);
    SonyMachine(const SonyMachine&) = delete;
    SonyMachine& operator=(const SonyMachine&) = delete;

    bool reset(bool cold);
    const std::string& syncIdentity();
    const std::string& syncCheckpoint() const { return pimCheckpoint; }
    void setSyncCheckpoint(std::string value) { pimCheckpoint = std::move(value); }
    M68k32::Step step(unsigned idleGrant = 4);
    uint32_t clockHz() const { return sim.clockHz(); }
    uint64_t elapsedNanoseconds() const { return sim.elapsedNanoseconds(); }
    const std::vector<uint8_t>& romImage() const { return rom; }
    bool saveState(std::vector<uint8_t>& out, std::string& why) const;
    bool loadState(const uint8_t* data, size_t size, std::string& why);
    const M68k32::Registers& registers() const { return cpu.registers(); }
    const auto& memory() const { return ram; }
    uint16_t latch() const { return powerLatch; }
    const auto& unsupportedAccess() const { return unsupported; }
    static constexpr unsigned screenWidth = 480;
    static constexpr unsigned screenHeight = 320;
    using Frame = std::array<uint8_t, screenWidth * screenHeight>;
    bool readFrame(Frame& frame) const;
    Asic::EnvoyDisplay envoyDisplay() const { return asic.envoyDisplay(); }
    void setPowerButton(bool down);
    void setLockSwitch(bool locked);
    void setBatteryReadings(Asic::BatteryReadings readings);
    void setContrast(unsigned percent);
    bool isSleeping() const { return sleeping; }
    void setPen(unsigned x, unsigned y, bool down);
    HostUartPort& serialPort() { return uartPort; }
    HostUartPort& magicBusSerialPort() { return magicBusUartPort; }
    HostInfraredPort* infraredPort() { return model == SonyBoard::pic2000 ? &irPort : nullptr; }
    void setRemoteIrLogger(void* context, void (*logger)(void*, uint16_t)) {
        infrared.setRemoteLogger(context, logger);
    }
    void setDebugSerial(void* context, void (*output)(void*, uint8_t));
    bool insertCard(unsigned slot, std::shared_ptr<CardBacking> media, MemoryCard::Kind kind,
                    bool writeProtected = false);
    bool removeCard(unsigned slot);
    bool copyCard(unsigned slot, std::vector<uint8_t>& bytes) const;
    void setKeyboardAttached(bool attached);
    bool keyboardKey(uint8_t hidUsage, bool down);
    void setBackgroundDebug(bool enabled) { cpu.setBackgroundDebug(enabled); }
    void setTrace(Trace value) { trace = value; }
    // Signed mono PCM at the guest's sample rate, on the emulator thread.
    using AudioOutput = void (*)(void*, const int16_t*, unsigned frames, unsigned rate);
    void setAudioOutput(void* context, AudioOutput output) {
        audioContext = context;
        audioOutput = output;
    }
    void setMicrophoneSource(const AudioInputSource* source);
    AudioInputDemand microphoneDemand() const;

   private:
    class UartPort final : public HostUartPort {
       public:
        UartPort(SonyMachine& owner, unsigned channel)
            : owner(owner), serial(owner.sim.serial()), channel(channel) {}
        bool Attach(Read read, Write write, Active active, Detached detached, void* context) override;
        void Detach() override;
        void Reset();
        bool SetInputs(uint8_t asserted) override;
        bool WantsInput() const override { return serial.receiveRoom(channel); }
        bool ReceiverEnabled() const override { return serial.receiver(channel); }
        uint32_t DisableCount() const override { return serial.receiverDisables(channel); }
        void Kick() override {}
        HostUartMode Mode() const override;
        bool ModemSide(uint64_t& nowNs, bool& dtr) const override;
        void Transmit(uint8_t byte) const;

       private:
        SonyMachine& owner;
        Mc68349::Serial& serial;
        const unsigned channel;
        void* context{};
        Write write{};
        Detached detached{};
        bool attached{};
    };

    class IrPort final : public HostInfraredPort {
       public:
        explicit IrPort(SonyMachine& owner) : owner(owner) {}
        uint64_t Time() override { return owner.sim.elapsedNanoseconds(); }
        bool SetHooks(const SerialHostHooks* hooks) override {
            owner.infrared.attach(hooks);
            return true;
        }
        bool PowerEnabled() override { return owner.infrared.powered() && !owner.sleeping; }
        bool ReceiveEnabled() override { return owner.infrared.receiving(); }
        HostUartMode Mode() override {
            return {Infrared::baud, 0x4d43, ReceiveEnabled(), owner.infrared.transmitting()};
        }
        void Kick() override {}
        bool HostIoPaused() override { return false; }
        bool Sleeping() override { return owner.sleeping; }
        bool KeyboardAttached() override { return false; }
       private:
        SonyMachine& owner;
    };

    bool audioDmaActive() const;
    void outputAudio(Asic::AudioEvents audio);
    M68k32::BusResult audioAccess(const M68k32::Access& request, M68k32::BusResult result);
    M68k32::BusResult irAccess(const M68k32::Access& request, M68k32::BusResult result);
    static M68k32::BusResult transfer(void* context, const M68k32::Access& request);
    static void resetInstruction(void* context);
    M68k32::BusResult access(const M68k32::Access& request);
    void signalMagicBusEdge(bool wasAsserted);
    M68k32::BusResult magicBusAccess(const M68k32::Access& request, M68k32::BusResult result);
    M68k32::BusResult unexpected(const M68k32::Access& request);
    M68k32::BusResult traced(const M68k32::Access& request, M68k32::BusResult result);

    uint16_t cardStatus() const;
    std::array<MemoryCard, 2> cards;

    const SonyBoard model;
    std::vector<uint8_t> rom;
    const std::string romHash;
    std::vector<uint8_t> ram;
    Mc68349::Sim sim;
    UartPort uartPort{*this, 0};
    UartPort magicBusUartPort{*this, 1};
    void* debugSerialContext{};
    void (*debugSerialOutput)(void*, uint8_t){};
    Asic asic;
    EnvoyEeprom envoyEeprom;
    EnvoyRaven envoyRaven;
    AudioInputSource microphone;
    AudioOutput audioOutput{};
    void* audioContext{};
    MagicBusKeyboard magicBus;
    Infrared infrared;
    IrPort irPort{*this};
    M68k32::Cpu cpu;
    std::optional<M68k32::Access> unsupported;
    Trace trace;
    uint32_t pc{};
    uint16_t powerLatch{};
    uint16_t slotLatch{};
    bool sleeping{};
    uint8_t contrast{50};
    bool guestResetPending{};
    std::string communicatorId, pimCheckpoint;
};

}  // namespace MagicCap
