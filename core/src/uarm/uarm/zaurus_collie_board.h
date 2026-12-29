#ifndef FROND_ZAURUS_COLLIE_BOARD_H
#define FROND_ZAURUS_COLLIE_BOARD_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

#include "BatteryPower.h"
#include "HostUartPort.h"
#include "machine_state_archive.h"
#include "sa1110_wince_machine.h"
#include "zaurus_locomo.h"
#include "zaurus_collie_image.h"
#include "zaurus_collie_headphones.h"
#include "zaurus_collie_keys.h"
#include "zaurus_collie_power.h"
#include "zaurus_collie_storage.h"
#include "zaurus_tc35143f.h"

namespace zaurus {

class CollieNor {
   public:
    static constexpr uint32_t size = zaurusCollieImage::flashBytes;

    bool overridesRom() const { return mode != Mode::array || !contents.empty(); }
    void reset() {
        mode = Mode::array;
        status = ready;
        target = 0;
    }

    void read(const uint8_t* original, uint32_t offset, unsigned width, uint8_t* out) const {
        if (mode == Mode::array) {
            std::memcpy(out, (contents.empty() ? original : contents.data()) + offset, width);
            return;
        }
        for (unsigned i = 0; i < width; ++i) {
            const uint32_t byte = offset + i;
            out[i] = readWord(byte >> 2) >> (8 * (byte & 1));
        }
    }

    bool write(const uint8_t* original, uint32_t offset, unsigned width, uint32_t data) {
        if (width != 4 || offset & 3) return false;
        const uint8_t command = data;
        const bool paired = uint8_t(data >> 16) == command;
        if (mode == Mode::program) {
            if (target != offset) return fail(0x10);
            allocate(original);
            for (unsigned i = 0; i < 4; ++i) {
                const uint8_t byte = data >> (8 * i);
                if (byte & ~contents[offset + i]) status |= 0x10;
                contents[offset + i] &= byte;
            }
            mode = Mode::status;
            return true;
        }
        if (mode == Mode::erase) {
            if (!paired || command != 0xd0 || block(offset) != target) return fail(0x20);
            allocate(original);
            std::fill_n(contents.data() + target, blockLength(target), 0xff);
            mode = Mode::status;
            return true;
        }
        if (!paired) return false;
        switch (command) {
            case 0xff: mode = Mode::array; break;
            case 0x90: mode = Mode::identifier; break;
            case 0x98: mode = Mode::query; break;
            case 0x70: mode = Mode::status; break;
            case 0x50: status = ready; mode = Mode::status; break;
            case 0x20: target = block(offset); mode = Mode::erase; break;
            case 0x10:
            case 0x40: target = offset; mode = Mode::program; break;
            default: return false;
        }
        return true;
    }

    template <class A> void state(A& a) {
        bool programmed = !contents.empty();
        a.DoEnum(mode, 6).Do8(status).Do32(target).DoBool(programmed);
        a.Require(target < size && !(target & 3) && (status & ready), "Collie NOR command");
        if constexpr (A::loading) {
            if (!a.ok()) return;
            contents.resize(programmed ? size : 0);
        }
        if (programmed) a.DoBuffer(contents.data(), size);
    }

   private:
    enum class Mode : uint8_t { array, identifier, query, status, program, erase };
    static constexpr uint8_t ready = 0x80;
    static constexpr uint32_t smallBlock = 16u << 10, mainBlock = 128u << 10;
    Mode mode = Mode::array;
    uint8_t status = ready;
    uint32_t target = 0;
    std::vector<uint8_t> contents;

    static uint32_t blockLength(uint32_t offset) {
        return offset < mainBlock || offset >= size - mainBlock ? smallBlock : mainBlock;
    }
    static uint32_t block(uint32_t offset) { return offset & ~(blockLength(offset) - 1); }

    uint16_t readWord(uint32_t word) const {
        if (mode == Mode::identifier) {
            if ((word & 0x7fff) == 0) return 0xb0;
            if ((word & 0x7fff) == 1) return 0xb0;
            return 0;
        }
        if (mode == Mode::query) {
            // One 8 MiB x16 device per halfword on the bus.
            constexpr uint8_t query[] = {
                'Q', 'R', 'Y', 1, 0, 0, 0, 0, 0, 0, 0,
                0x27, 0x36, 0, 0, 7, 0, 10, 0, 4, 0, 4, 0,
                23, 1, 0, 0, 0, 3, 7, 0, 32, 0, 125, 0, 0, 1, 7, 0, 32, 0,
            };
            return word >= 0x10 && word - 0x10 < sizeof(query) ? query[word - 0x10] : 0;
        }
        return status;
    }

    void allocate(const uint8_t* original) {
        if (contents.empty()) contents.assign(original, original + size);
    }
    bool fail(uint8_t error) {
        status |= error;
        mode = Mode::status;
        return true;
    }
};

class CollieBoard : public Sa1110WinCeMachine::Board {
   public:
    static constexpr uint32_t flashBytes = CollieNor::size;
    static constexpr uint32_t clockHz = 206438400;

    static bool accepts(const uint8_t* data, size_t size) {
        return zaurusCollieImage::Matches(data, size);
    }

    static std::unique_ptr<Sa1110WinCeMachine> create(std::vector<uint8_t> image, std::string& error, bool fast = false) {
        if (!accepts(image.data(), image.size())) {
            error = "Select a complete 16 MiB Sharp SL-5500 NOR image";
            return nullptr;
        }
        Sa1110WinCeMachine::Config config;
        config.banks[0] = {64u << 20, 10};
        config.jornadaUsb = true;
        config.collieSerial = true;
        config.boardId = 0x4c4c4f43;
        config.fast = fast;
        return Sa1110WinCeMachine::create(config, std::move(image), std::make_unique<CollieBoard>(), error);
    }

    bool serialDtr() const { return !locomo.gpioOutput(3); }
    bool serialRts() const { return !locomo.gpioOutput(0); }
    void setSerialInputs(uint8_t asserted) {
        locomo.setGpioInput(1, !(asserted & hostUartCts));
        locomo.setGpioInput(2, !(asserted & hostUartDsr));
        machine->peripherals().setGpio(25, !locomo.irq());
    }
    bool infraredPowered() const { return codec.gpioDrivingLow(3); }

    void bindMachine(Sa1110WinCeMachine& next) override {
        machine = &next;
        storage.bind(locomo, next);
        next.peripherals().sspExternalWordRate = [this] { return headphoneRate() * 2; };
        next.peripherals().sspStopped = [this] {
            headphoneDac.stop();
            audioOutput.reset();
        };
        next.peripherals().mcpExternalClock = 9'216'000;
        machine->peripherals().mcpCodec = [this](unsigned reg, bool write, uint16_t value) {
            const bool irPowered = infraredPowered();
            const uint16_t result = codec.access(reg, write, value);
            machine->peripherals().setGpio(23, codec.irq());
            if (infraredPowered() != irPowered) machine->serialPinsChanged();
            return result;
        };
        machine->peripherals().mcpAudioDirections = [this] {
            return Sa11x0::CodecAudioDirections{codec.playbackEnabled(), codec.recordingEnabled()};
        };
        machine->peripherals().mcpAudioTransfer = [this](uint16_t sample, bool play, bool record,
                                                         uint32_t clock, uint32_t divisor) {
            const bool headphoneOn = headphones && !(scoop[9] & headphoneMute) && codec.headphoneEnabled();
            const bool buzzerOn = codec.gpioOutput(6) && codec.buzzerEnabled();
            if (play && !headphoneRate() && (headphoneOn || buzzerOn)) {
                const auto pcm = codec.playback(sample);
                audioOutput.sample(jornadaAudio::stereo(pcm, pcm), clock, divisor);
            }
            return record ? codec.record(microphoneSample()) : uint16_t(0);
        };
    }

    uint16_t sspTransfer(uint16_t value, uint64_t) override {
        const auto rate = headphoneRate();
        if (rate) {
            uint32_t frame = 0;
            if (headphoneDac.sample(value, frame) && headphones && (scoop[9] & headphonePower))
                audioOutput.sample(frame, rate, 1);
        }
        return 0xffff;
    }

    void setHeadphones(bool inserted) {
        if (headphones != inserted) audioOutput.reset();
        headphones = inserted;
    }

    AudioInputDemand audioInputDemand() const override {
        const auto& soc = machine->peripherals();
        const auto& audio = soc.mcpAudioPort();
        const bool active = !soc.sleeping() && audio.recording() && codec.microphoneEnabled() &&
                            soc.gpioDrivingLow(17) && !(scoop[9] & headphoneMute);
        return {active, false, AudioInputRoute::externalMic, audio.rateNumerator(), audio.rateDenominator()};
    }

    void stateReplaced() override {
        audioOutput.reset();
        updateCfPins();
    }

    void advance(uint64_t ns, Sa11x0& soc) override {
        if (storage.advance(ns)) updateCfPins();
        codec.advance(ns);
        if (codec.adcWaitingForSync()) {
            const auto sinceLine = soc.nsSinceLcdLine();
            if (sinceLine < ns) {
                codec.adcSyncPulse();
                codec.advance(sinceLine);
            }
        }
        soc.setGpio(23, codec.irq());
    }
    uint64_t nsToEvent() const override {
        const auto adcEvent = codec.adcWaitingForSync() ? machine->peripherals().nsToLcdLine() : codec.nsToEvent();
        return std::min(adcEvent, storage.nsToEvent());
    }

    void reset(Sa11x0& soc, Sa11x0::Reset cause) override {
        const bool waking = cause == Sa11x0::Reset::sleep;
        const bool onHeld = waking && !soc.gpioLevel(0);
        const bool syncHeld = waking && !soc.gpioLevel(24);
        audioOutput.reset();
        nor.reset();
        // The companion stays powered while the SA-1110 sleeps.
        if (!waking) {
            locomo.reset();
            headphoneDac = {};
        } else {
            headphoneDac.stop();
        }
        codec.reset();
        scoop.fill(0);
        locomo.setKey(0, 0, onHeld);
        soc.setGpio(0, !onHeld, false);
        soc.setGpio(23, false, false);
        soc.setGpio(24, !syncHeld, false);
        applyBattery(soc, false);
        storage.reset(locomo, soc);
        soc.setGpio(25, !locomo.irq(), false);
    }

    bool staticAccess(unsigned chip, uint32_t offset, uint16_t, unsigned width, bool write, uint32_t& value) override {
        if (chip != 4) return false;
        const bool sdPowered = storage.sdPowered(locomo);
        const bool sdSelected = locomo.spiSelected();
        if (offset < LoCoMo::windowSize) {
            const auto& regs = locomo.state().registers;
            const uint16_t oldPins = regs[0x9c / 4];
            const auto oldRate = write && ((offset & ~3u) == 0x54 || (offset & ~3u) == 0xd0) ? headphoneRate() : 0;
            if (!locomo.access(0x40000000 + offset, width, write, &value)) return false;
            if (write) {
                if ((offset & ~3u) == 0x9c) headphoneDac.controlPins(oldPins, regs[0x9c / 4]);
                if (oldRate && !headphoneRate()) headphoneDac.stop();
                storage.spiPinsChanged(locomo, sdPowered, sdSelected);
            }
            machine->peripherals().setGpio(25, !locomo.irq());
            return true;
        }
        if (offset < 0x800000 || offset >= 0x80002c) return false;
        const unsigned reg = (offset - 0x800000) / 4, shift = 8 * (offset & 3);
        if ((offset & 3) + width > 4) return false;
        const uint32_t mask = UINT32_MAX >> (32 - width * 8);
        if (write) {
            const auto previous = scoop[reg];
            if (reg != 2 && reg != 10)
                scoop[reg] = (scoop[reg] & ~(mask << shift)) | ((value & mask) << shift);
            if (reg == 0 || reg == 3 || reg == 4) updateCfPins();
            if (reg == 9) {
                if ((previous ^ scoop[reg]) & (headphoneMute | headphonePower)) audioOutput.reset();
                applyChargeDone(machine->peripherals(), true);
            }
        } else {
            const uint32_t regValue = reg == 2 ? storage.cfStatus(scoop[3], scoop[4]) :
                                      reg == 3 ? storage.cfPower(scoop[3]) :
                                      reg == 10 ? scoop[8] & scoop[9] : scoop[reg];
            value = (regValue >> shift) & mask;
        }
        return true;
    }

    bool cardAccess(unsigned slot, Sa11x0::CardSpace space, uint32_t offset,
                    unsigned width, bool write, uint32_t& value) override {
        const auto handled = storage.access(slot, space, offset, width, write, value);
        if (storage.cfInserted()) updateCfPins();
        return handled;
    }

    void setSd(bool inserted) {
        storage.setSd(inserted, locomo);
        machine->peripherals().setGpio(25, !locomo.irq());
    }
    void setSdWriteProtect(bool locked) {
        storage.setSdWriteProtect(locked, locomo);
        machine->peripherals().setGpio(25, !locomo.irq());
    }
    bool sdInserted() const { return storage.sdInserted(); }
    const char* sdIdentity() const { return storage.sdIdentity(); }

    bool insertCf(bool locked) {
        if (!storage.insertCf(locked)) return false;
        updateCfPins();
        return true;
    }
    void ejectCf() {
        storage.ejectCf();
        updateCfPins();
    }
    bool cfInserted() const { return storage.cfInserted(); }
    void allowCfSwap(bool allowed) { storage.allowCfSwap(allowed); }

    bool flashReadOverride() const override { return nor.overridesRom(); }
    void readFlash(const uint8_t* original, uint32_t offset, unsigned width, uint8_t* data) const override {
        nor.read(original, offset, width, data);
    }
    bool writeFlash(const uint8_t* original, uint32_t offset, unsigned width, uint32_t value) override {
        return nor.write(original, offset, width, value);
    }

    bool setKey(unsigned scan, bool down) {
        if (scan == collieCradleSyncScan) {
            machine->peripherals().setGpio(24, !down);
        } else if (scan && scan <= 128) {
            locomo.setKey((scan - 1) % 16, (scan - 1) / 16, down);
            machine->peripherals().setGpio(25, !locomo.irq());
            if (scan == 1) machine->peripherals().setGpio(0, !down);
        }
        return true;
    }

    void setBattery(const BatteryPower& value) {
        battery = value;
        applyBattery(machine->peripherals(), true);
    }

    bool lcdPowered() const override {
        return locomo.gpioOutput(4) && locomo.gpioOutput(5) && locomo.gpioOutput(6) && locomo.gpioOutput(7);
    }

    unsigned frontlight() const {
        const auto& registers = locomo.state().registers;
        return collieFrontlight(registers[0xc8 / 4], registers[0xcc / 4]);
    }

    bool setPen(unsigned x, unsigned y, bool down) {
        // The resistive panel axes follow the rotated LCD scan.
        const unsigned rawX = 80 + std::min(y, 319u) * 860 / 319;
        const unsigned rawY = 80 + (239 - std::min(x, 239u)) * 860 / 239;
        codec.setTouch(down, rawX, rawY);
        machine->peripherals().setGpio(23, codec.irq());
        return true;
    }

    void serialTx(unsigned port, uint8_t byte, uint64_t) override {
        if (serialOutput) serialOutput(port, byte);
    }
    std::function<void(unsigned, uint8_t)> serialOutput;

    bool supportsState() const override { return true; }
    void save(StateWriter& a) const override {
        auto saved = *this;
        saved.state(a);
        if (headphoneDac.hasState()) {
            uint32_t tag = headphoneStateTag;
            a.Fixed32(tag);
            saved.headphoneDac.state(a);
        }
        saved.storage.save(a);
    }
    bool load(StateReader& a) override {
        auto next = *this;
        next.state(a);
        next.headphoneDac = {};
        if (!a.complete()) {
            auto section = a;
            uint32_t tag = 0;
            section.Do32(tag);
            if (section.ok() && tag == headphoneStateTag) {
                a = section;
                next.headphoneDac.state(a);
            }
        }
        if (!next.storage.load(a) || !a.complete()) return false;
        *this = std::move(next);
        return true;
    }

   private:
    static constexpr uint16_t headphoneMute = 1u << 4, headphonePower = 1u << 5;
    static constexpr uint32_t headphoneStateTag = 0x31504843;
    bool headphones = false;
    CollieHeadphoneDac headphoneDac;
    CollieNor nor;
    LoCoMo locomo{0x40000000};
    Tc35143f codec;
    CollieStorage storage;
    std::array<uint16_t, 11> scoop{};
    Sa1110WinCeMachine* machine = nullptr;
    BatteryPower battery{BatteryPower::Mode::maximum, 100, false};

    uint32_t headphoneRate() const {
        const auto& regs = locomo.state().registers;
        return collieHeadphoneRate(regs[0x54 / 4], regs[0xd0 / 4], locomo.gpioOutput(8));
    }

    void updateCfPins() {
        storage.cfPins(machine->peripherals(), scoop[0], scoop[3], scoop[4]);
    }

    void applyChargeDone(Sa11x0& soc, bool edges) {
        const bool enabled = scoop[9] & 2;
        soc.setGpio(20, enabled && battery.ExternalPower() && !battery.ChargeInProgress(), edges);
    }

    void applyBattery(Sa11x0& soc, bool edges) {
        soc.setGpio(1, !battery.ExternalPower(), edges);
        soc.setGpio(26, battery.ExternalPower() || battery.Percent() != 0, edges);
        codec.setBatteryAdc(collieMainBatteryAdc(battery.Percent()), 465, 250);
        applyChargeDone(soc, edges);
    }

    template <class A> void state(A& a) {
        a.DoBuffer16(scoop.data(), scoop.size());
        nor.state(a);
        codec.state(a);
        auto companion = locomo.state();
        a.DoBuffer16(companion.registers.data(), companion.registers.size())
            .DoBuffer16(companion.keys.data(), companion.keys.size()).Do16(companion.gpioInputs);
        if constexpr (A::loading) locomo.restore(companion);
    }
};

}

#endif
