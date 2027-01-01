#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include "audio_input.h"
#include "cf_ata.h"
#include "pxa_MMC.h"
#include "sdcard.h"
#include "BatteryPower.h"
#include "i2s_resampler.h"
#include "pxa_I2C.h"
#include "pxa_I2S.h"
#include "uda1380.h"
#include "ROM.h"
#include "keys.h"
#include "rom_read_hook.h"
#include "pxa_SSP.h"
#include "sspdev_AD7873.h"

#include "mem.h"
#include "savestate/ChunkHelper.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"

class A300Board {
   public:
    ~A300Board() {
        SetMicrophoneSource(nullptr);
        if (audioLink) pxaI2sAttach(audioLink, nullptr, nullptr, nullptr);
        if (audioControl) {
            pxaI2cDeviceRemove(audioControl, this);
            pxaI2cDeviceRemove(audioControl, this);
        }
        if (gpio) pxaGpioSetNotif(gpio, 27, nullptr, nullptr);
        if (adc) {
            pxaSspRemoveClient(adcBus, adc);
            ad7873Destroy(adc);
        }
    }

    void AttachAdc(PxaSsp* bus, PxaGpio* gpio) {
        this->gpio = gpio;
        // The stock loader waits for the reset input to be released on a warm boot.
        pxaGpioSetState(gpio, powerWakePin, true);
        adcBus = bus;
        adc = ad7873Init(bus, gpio, 51);
        ad7873setVbatt(adc, 4100);
        ad7873setVaux(adc, 750);
        pxaGpioSetNotif(gpio, 27, [](void* context, uint32_t, bool, bool reset) {
            auto& board = *static_cast<A300Board*>(context);
            if (reset) {
                board.cfAta = {};
                board.cfConfig = {};
            }
            board.RefreshCfIrq();
        }, this);
        RefreshIrq();
        RefreshCfIrq();
    }

    bool AttachAudio(PxaI2c* control, PxaI2s* link) {
        if (!pxaI2cDeviceAdd(control, AudioControl, this)) return false;
        if (!pxaI2cDeviceAdd(control, BackpackI2c, this)) {
            pxaI2cDeviceRemove(control, this);
            return false;
        }
        // The stock single-byte read polls R/W mode and unit busy before reading IDBR.
        pxaI2cSetSlowStop(control, true);
        audioControl = control;
        audioLink = link;
        pxaI2sAttach(link, this, [](void* context, uint32_t sample, bool playing, bool msb,
                                    uint32_t numerator, uint32_t denominator) {
            return static_cast<A300Board*>(context)->AudioFrame(sample, playing, msb, numerator, denominator);
        }, [](void* context) { static_cast<A300Board*>(context)->resampler = {}; });
        return true;
    }

    void SetAudioQueue(AudioQueue* queue) { audioQueue = queue; }
    bool LegacyAudioState() const { return legacyAudioState; }
    void SetHeadphones(bool inserted) { SetInput(3, 2, inserted); }

    AudioInputDemand MicrophoneDemand() const {
        AudioInputDemand demand{};
        demand.active = codec.adcOn() && pxaI2sReceiveEnabled(audioLink);
        demand.fenced = microphoneFences != 0;
        pxaI2sGetRate(audioLink, demand.rateNumerator, demand.rateDenominator);
        return demand;
    }

    void SetMicrophoneSource(const AudioInputSource* source) {
        if (microphone.disarm) microphone.disarm(microphone.context);
        microphone = source ? *source : AudioInputSource{};
        if (microphone.fence && microphoneFences) microphone.fence(microphone.context, true);
    }

    void FenceMicrophone(bool on) {
        const bool fenced = microphoneFences != 0;
        if (on) ++microphoneFences;
        else if (fenced) --microphoneFences;
        if (microphone.fence && fenced != (microphoneFences != 0))
            microphone.fence(microphone.context, microphoneFences != 0);
    }

    void Touch(int x, int y) {
        const bool down = x >= 0 && y >= 0;
        // Use the panel's ADC range and orientation so the stock touch driver accepts the sample.
        const int rawX = 3815 - 3647 * std::clamp(x, 0, 239) / 239;
        const int rawY = 190 + 3600 * std::clamp(y, 0, 319) / 319;
        ad7873PenInput(adc, down ? rawX : -1, down ? rawY : -1);
        ad7873Periodic(adc);
    }

    void SetBattery(const BatteryPower& battery) {
        // Nominal single-cell range. The guest applies its own voltage thresholds.
        ad7873setVbatt(adc, 3600 + 5 * battery.Percent());
        SetInput(3, 1, !battery.ExternalPower());
    }

    void Key(KeyId key, bool down) {
        if (key == keyIdPower && gpio) pxaGpioSetState(gpio, powerWakePin, !down);
        if (key == keyIdHotSync) {
            SetInput(3, 3, !down);
            return;
        }
        constexpr KeyId keys[] = {
            keyIdHard1, keyIdHard2, keyIdHard3, keyIdHard4,
            keyIdDown, keyIdUp, keyIdLeft, keyIdRight, keyIdSelect, keyIdPower,
        };
        const auto selected = std::find(std::begin(keys), std::end(keys), key);
        if (selected != std::end(keys)) SetInput(0, selected - keys, !down);
    }

    void SetSdCard(PxaMmc* controller, VSD* card, bool restore) {
        mmc = controller;
        sd = card;
        SetInput(3, 4, !card);
        if (restore) pxaMmcRestoreMemoryCard(mmc, SdPowered() ? sd : nullptr);
        else pxaMmcInsert(mmc, SdPowered() ? sd : nullptr);
    }

    void SetSdWriteProtected(bool locked) {
        pxaGpioSetState(gpio, 48, locked);
    }

    void SetBackpackAttached() {
        SetInput(3, 5, false);
        RefreshCfIrq();
    }

    bool CompactFlashInserted() const {
        return cfSectors && cfEpoch == sdCardStore(1).epoch();
    }

    bool InsertCompactFlash(bool locked) {
        const auto& card = sdCardStore(1);
        if (CompactFlashInserted() || !card.sectorCount() ||
            card.sectorCount() > CfAta::maxSectors || !*card.getId())
            return false;
        cfEpoch = card.epoch();
        cfSectors = card.sectorCount();
        cfWritable = !locked;
        cfAta = {};
        cfConfig = {};
        SetBackpackAttached();
        SetInput(3, 8, false);
        return true;
    }

    void EjectCompactFlash() {
        cfSectors = 0;
        cfAta = {};
        cfConfig = {};
        SetInput(3, 8, true);
        RefreshCfIrq();
    }

    void SetCompactFlashWriteProtect(bool locked) {
        cfWritable = !locked;
        if (locked && CompactFlashInserted()) cfAta.AbortWrite(CfBus());
    }

    void SetCompactFlashSwapOnLoad(bool allow) { cfSwapOnLoad = allow; }

    bool Attach(ArmMem* mem) {
        return memRegionAdd(mem, base, 0x100000, Access, this) &&
               memRegionAdd(mem, 0x14000000, 4, AccessBackpack, this) &&
               memRegionAdd(mem, 0x16000fe0, 4, AccessDebugPort, nullptr) &&
               memRegionAdd(mem, cfAttrBase, 0x00800000, AccessCf, this) &&
               memRegionAdd(mem, cfMemBase, 0x00800000, AccessCf, this) &&
               memRegionAdd(mem, cfIoBase, 0x01000000, AccessCf, this);
    }

    void AttachNor(ArmRom* rom) {
        nor = static_cast<const uint8_t*>(romGetData(rom));
        romSetWriteHook(rom, WriteNor, this);
        romSetReadHook(rom, 0, romGetSize(rom), ReadNor, this);
    }

    template <typename T> void Save(T& savestate) {
        auto* chunk = savestate.GetChunk(ChunkType::a300Asic3, 5);
        if (!chunk) {
            savestate.NotifyError();
            return;
        }
        SaveChunkHelper helper(*chunk);
        for (auto& value : registers) helper.Do16(value);
        helper.Do8(static_cast<uint8_t>(norMode)).Do8(norStatus).Do32(backpack);
        codec.state(helper);
        helper.DoBool(codecAddressPending).DoBool(codecSelected);
        resampler.Serialize(helper);
        const bool attached = !(inputs[3] & 0x20);
        auto identity = CfIdentity();
        helper.DoBool(attached).DoBuffer(identity.data(), identity.size());
        cfConfig.SaveLoad(helper);
        cfAta.SaveLoad(helper);
        helper.Do8(cfSupply).Do8(backpackRegister).Do8(backpackTransaction);
        if (adc) ad7873Save(adc, savestate, ChunkType::a300Adc);
    }

    void Load(SavestateLoader<ChunkType>& loader, bool resettingCards) {
        uint32_t version;
        auto* chunk = loader.GetChunkOrFail(ChunkType::a300Asic3, 5, "SL-A300 ASIC3", version);
        if (!chunk) return;
        LoadChunkHelper helper(*chunk);
        for (auto& value : registers) helper.Do16(value);
        norMode = NorMode::array;
        norStatus = 0x80;
        backpack = 0;
        if (version >= 1) {
            uint8_t mode;
            helper.Do8(mode).Do8(norStatus).Do32(backpack);
            if (mode > static_cast<uint8_t>(NorMode::erase)) loader.NotifyError();
            else norMode = static_cast<NorMode>(mode);
        }
        legacyAudioState = version < 3;
        if (legacyAudioState) {
            codec.reset();
            codec.writes = 0;
            codecAddressPending = codecSelected = false;
            resampler = {};
        } else {
            codec.state(helper);
            helper.DoBool(codecAddressPending).DoBool(codecSelected);
            resampler.Serialize(helper);
            if (!codec.stateValid() || !resampler.Valid() || (codecAddressPending && codecSelected))
                loader.NotifyError();
        }
        if (version >= 4) {
            bool attached;
            CfId identity{};
            CfConfig config;
            CfAta ata;
            helper.DoBool(attached).DoBuffer(identity.data(), identity.size());
            config.SaveLoad(helper);
            ata.SaveLoad(helper);
            const auto expected = CfIdentity();
            if (resettingCards) {
                cfConfig = {};
                cfAta = {};
            } else if (identity == expected && ata.ValidTransfer(CompactFlashInserted() ? cfSectors : 0)) {
                cfConfig = config;
                cfAta = ata;
                if (cfAta.Writing() && !cfWritable) cfAta.AbortWrite(CfBus());
            } else if (cfSwapOnLoad && (identity == CfId{} || expected == CfId{})) {
                cfConfig = {};
                cfAta = {};
            } else {
                loader.NotifyError();
            }
            if (!resettingCards)
                inputs[3] = (inputs[3] & ~0x20u) | ((attached || CompactFlashInserted()) ? 0 : 0x20u);
        } else {
            cfConfig = {};
            cfAta = {};
        }
        cfSupply = backpackRegister = backpackTransaction = 0;
        if (version >= 5)
            helper.Do8(cfSupply).Do8(backpackRegister).Do8(backpackTransaction);
        if (cfSupply > 1 || backpackTransaction > 3) loader.NotifyError();
        if (mmc) pxaMmcRestoreMemoryCard(mmc, SdPowered() ? sd : nullptr);
        RefreshCfIrq();
        if (adc && version >= 2) ad7873Load(adc, loader, Ad7873LoadInput::restore, ChunkType::a300Adc);
    }

   private:
    static constexpr uint8_t audioAddress = 0x18;
    Uda1380 codec{audioAddress};
    PxaI2c* audioControl = nullptr;
    PxaI2s* audioLink = nullptr;
    AudioQueue* audioQueue = nullptr;
    I2sResampler resampler;
    AudioInputSource microphone{};
    unsigned microphoneFences = 0;
    bool codecAddressPending = false;
    bool codecSelected = false;
    bool legacyAudioState = false;

    static uint_fast8_t AudioControl(void* context, ActionI2C action, uint_fast8_t byte) {
        auto& board = *static_cast<A300Board*>(context);
        switch (action) {
            case i2cStart:
            case i2cRestart:
                board.codecAddressPending = true;
                board.codecSelected = false;
                break;
            case i2cStop:
                board.codecAddressPending = board.codecSelected = false;
                board.codec.stop();
                break;
            case i2cTx:
                if (board.codecAddressPending) {
                    board.codecAddressPending = false;
                    board.codecSelected = (byte >> 1) == audioAddress;
                    if (board.codecSelected) board.codec.start(byte);
                } else if (board.codecSelected) board.codec.write(byte);
                return board.codecSelected;
            case i2cRx:
                return board.codecSelected ? board.codec.read() : 0;
        }
        return 0;
    }

    uint32_t AudioFrame(uint32_t sample, bool playing, bool msb, uint32_t numerator, uint32_t denominator) {
        if (playing) {
            int16_t left = 0, right = 0;
            // Stock selects headphone power from D2 and drives the speaker amplifier with B9.
            const bool headphones = inputs[3] & 4;
            const bool speaker = registers[(bankSize + direction) / 2] &
                                 registers[(bankSize + output) / 2] & (1u << 9);
            if (!msb && codec.dacOn() && (headphones ? codec.headphoneDriverOn() : speaker)) {
                left = int16_t(sample);
                right = int16_t(sample >> 16);
                codec.play(left, right);
            }
            if (!resampler.RateIs(numerator, denominator)) resampler.SetRate(numerator, denominator);
            if (audioQueue) resampler.Push(audioQueue, left, right);
        }
        if (msb || !codec.adcOn() || !pxaI2sReceiveEnabled(audioLink) || !microphone.pull || microphoneFences)
            return 0;
        int16_t samples[2];
        codec.record(microphone.pull(microphone.context, AudioInputRoute::internalMic, numerator, denominator), samples);
        return uint16_t(samples[0]) | (uint32_t(uint16_t(samples[1])) << 16);
    }

    static constexpr uint32_t base = 0x08000000;
    static constexpr unsigned bankSize = 0x80;
    static constexpr unsigned direction = 0x02;
    static constexpr unsigned output = 0x04;
    static constexpr unsigned trigger = 0x06;
    static constexpr unsigned edge = 0x08;
    static constexpr unsigned pending = 0x12;
    static constexpr unsigned status = 0x18;
    std::array<uint16_t, 0x900 / 2> registers{};
    std::array<uint16_t, 4> inputs{0x03ff, 0, 0, 0x0138};
    PxaGpio* gpio = nullptr;

    void SetInput(unsigned bank, unsigned pin, bool high) {
        const uint16_t bit = 1u << pin;
        const unsigned offset = bank * bankSize;
        const bool changed = bool(inputs[bank] & bit) != high;
        inputs[bank] = (inputs[bank] & ~bit) | (high ? bit : 0);
        if (changed && !(registers[(offset + direction) / 2] & bit) &&
            (registers[(offset + trigger) / 2] & bit) && bool(registers[(offset + edge) / 2] & bit) == high)
            registers[(offset + pending) / 2] |= bit;
        RefreshIrq();
    }

    void RefreshIrq() {
        if (!gpio) return;
        // The stock IRQ 8 action demultiplexes bank A and D through PXA GPIO0.
        bool irq = false;
        for (const unsigned bank : {0u, 3u * bankSize})
            irq |= bool(registers[(bank + pending) / 2] & ~registers[bank / 2]);
        pxaGpioSetState(gpio, 0, irq);
    }

    PxaMmc* mmc = nullptr;
    VSD* sd = nullptr;
    bool SdPowered() const { return registers[0x84 / 2] & 0x0800; }

    static constexpr uint32_t cfAttrBase = 0x10000000;
    static constexpr uint32_t cfMemBase = 0x10800000;
    static constexpr uint32_t cfIoBase = 0x11000000;
    using CfId = std::array<char, SD_CARD_ID_MAX_LEN>;
    CfConfig cfConfig;
    CfAta cfAta;
    uint64_t cfEpoch = 0;
    uint32_t cfSectors = 0;
    bool cfWritable = false;
    bool cfSwapOnLoad = false;

    CfId CfIdentity() const {
        CfId id{};
        if (CompactFlashInserted()) {
            const std::string_view value(sdCardStore(1).getId());
            std::copy(value.begin(), value.end(), id.begin());
        }
        return id;
    }

    uint8_t cfSupply = 0;
    uint8_t backpackRegister = 0;
    uint8_t backpackTransaction = 0;
    bool BackpackAttached() const { return !(inputs[3] & 0x20); }

    static uint_fast8_t BackpackI2c(void* context, ActionI2C action, uint_fast8_t byte) {
        auto& board = *static_cast<A300Board*>(context);
        switch (action) {
            case i2cStart:
            case i2cRestart:
                board.backpackTransaction = 1;
                return 0;
            case i2cStop:
                board.backpackTransaction = 0;
                return 0;
            case i2cRx:
                return board.backpackTransaction >= 2 && board.backpackRegister == 1 ? board.cfSupply : 0;
            case i2cTx:
                if (board.backpackTransaction == 1) {
                    board.backpackTransaction = (byte >> 1) == 0x25 && board.BackpackAttached() ? 2 : 0;
                } else if (board.backpackTransaction == 2) {
                    board.backpackRegister = byte;
                    board.backpackTransaction = 3;
                } else if (board.backpackTransaction == 3 && board.backpackRegister == 1) {
                    board.cfSupply = byte == 1;
                    if (!board.cfSupply) {
                        board.cfAta = {};
                        board.cfConfig = {};
                    }
                    board.RefreshCfIrq();
                }
                return board.backpackTransaction >= 2;
        }
        return 0;
    }

    bool CfPowered() const {
        return CompactFlashInserted() && cfSupply;
    }

    bool CfReady() const {
        return CfPowered() && (registers[0x84 / 2] & 0x0400) &&
               (!gpio || pxaGpioGetState(gpio, 27) != PxaGpioStateHigh) && !cfConfig.ResetAsserted();
    }

    void RefreshCfIrq() {
        if (gpio) pxaGpioSetState(gpio, 16, CfReady() && !(cfConfig.IoMode() && cfAta.Irq()));
    }

    CfAta::Bus CfBus() {
        return {cfSectors, cfWritable, true, this,
                [](void*, uint32_t sector, uint8_t* data) { return sdCardStore1Read(sector, data); },
                [](void*, uint32_t sector, const uint8_t* data) { return sdCardStore1Write(sector, data); },
                [](void*) { return sdCardStore(1).commit(); },
                [](void* context) { static_cast<A300Board*>(context)->RefreshCfIrq(); }};
    }

    static bool AccessCf(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& board = *static_cast<A300Board*>(context);
        auto* bytes = static_cast<uint8_t*>(data);
        if (address < cfMemBase) {
            for (unsigned i = 0; i < size; ++i) {
                const auto reg = address - cfAttrBase + i;
                const auto value = board.cfConfig.Attribute(reg, write, write ? bytes[i] : 0,
                    board.CfPowered(), board.CfReady(), board.cfAta.PendingIrq());
                if (!write) bytes[i] = value;
                else if (reg == CfConfig::base) {
                    if (board.cfConfig.ResetAsserted()) board.cfAta = {};
                    board.RefreshCfIrq();
                }
            }
            return true;
        }
        const auto mode = board.cfConfig.IoMode();
        auto reg = address - (address >= cfIoBase ? cfIoBase : cfMemBase);
        if (address >= cfIoBase && mode == 1) reg &= 0xf;
        if (board.CfReady() && reg <= 0xf && (address >= cfIoBase ? mode == 1 : !mode))
            board.cfAta.Access(board.CfBus(), reg, size, write, bytes);
        else if (!write) std::memset(bytes, 0xff, size);
        return true;
    }

    enum class NorMode { array, query, id, status, program, erase };
    NorMode norMode = NorMode::array;
    uint8_t norStatus = 0x80;
    const uint8_t* nor = nullptr;
    uint32_t backpack = 0;
    PxaSsp* adcBus = nullptr;
    Ad7873* adc = nullptr;

    static constexpr unsigned powerWakePin = 1;

    // Stock PM writes progress characters here before entering sleep.
    static bool AccessDebugPort(void*, uint32_t address, uint_fast8_t size, bool write, void*) {
        return write && address == 0x16000fe0 && (size == 1 || size == 4);
    }

    static bool AccessBackpack(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        auto& board = *static_cast<A300Board*>(context);
        auto* bytes = static_cast<uint8_t*>(data);
        for (unsigned i = 0; i < size; ++i) {
            const unsigned shift = (address - 0x14000000 + i) * 8;
            if (write)
                board.backpack = (board.backpack & ~(0xffu << shift)) | (uint32_t(bytes[i]) << shift);
            else
                bytes[i] = board.backpack >> shift;
        }
        return true;
    }

    static uint8_t CfiByte(uint32_t word) {
        // Intel extended command set, 16 MiB on a 16-bit bus with 128 KiB erase blocks.
        switch (word) {
            case 0x10: return 'Q';
            case 0x11: return 'R';
            case 0x12: return 'Y';
            case 0x13: return 1;
            case 0x15: return 0x31;
            case 0x1b: return 0x27;
            case 0x1c: return 0x36;
            case 0x1f: return 4;
            case 0x21: return 10;
            case 0x27: return 24;
            case 0x28: return 1;
            case 0x2c: return 1;
            case 0x2d: return 127;
            case 0x30: return 2;
            case 0x31: return 'P';
            case 0x32: return 'R';
            case 0x33: return 'I';
            case 0x34: return '1';
            case 0x35: return '1';
            default: return 0;
        }
    }

    static void ReadNor(void* context, uint32_t address, uint_fast8_t size, uint8_t* bytes) {
        auto& board = *static_cast<A300Board*>(context);
        if (board.norMode == NorMode::array) {
            std::memcpy(bytes, board.nor + address, size);
            return;
        }
        for (unsigned i = 0; i < size; ++i) {
            const uint32_t offset = address + i;
            const uint32_t word = offset >> 1;
            bytes[i] = 0;
            if (offset & 1) continue;
            if (board.norMode == NorMode::query)
                bytes[i] = CfiByte(word);
            else if (board.norMode == NorMode::id)
                bytes[i] = word == 0 ? 0x89 : word == 1 ? 0x18 : 0;
            else
                bytes[i] = board.norStatus;
        }
    }

    static bool WriteNor(void* context, uint32_t address, uint_fast8_t size, const void* data) {
        auto& board = *static_cast<A300Board*>(context);
        if ((address & 1) || size != 2) return true;
        const auto value = *static_cast<const uint8_t*>(data);
        if (board.norMode == NorMode::program || board.norMode == NorMode::erase) {
            board.norStatus = board.norMode == NorMode::program ? 0x92 : 0xa2;
            board.norMode = NorMode::status;
            return true;
        }
        switch (value) {
            case 0xf0:
            case 0xff: board.norMode = NorMode::array; break;
            case 0x98: board.norMode = NorMode::query; break;
            case 0x90: board.norMode = NorMode::id; break;
            case 0x70: board.norMode = NorMode::status; break;
            case 0x50: board.norStatus = 0x80; break;
            case 0x10:
            case 0x40: board.norMode = NorMode::program; break;
            case 0x20: board.norMode = NorMode::erase; break;
        }
        return true;
    }

    uint16_t Read(unsigned offset) const {
        if (offset >= registers.size() * 2) return 0;
        if (offset < 4 * bankSize && offset % bankSize == status) {
            const unsigned bank = offset - status;
            const uint16_t out = registers[(bank + output) / 2];
            const uint16_t dir = registers[(bank + direction) / 2];
            return (out & dir) | (inputs[bank / bankSize] & ~dir);
        }
        return registers[offset / 2];
    }

    void Write(unsigned offset, uint16_t value, uint16_t mask) {
        if (offset >= registers.size() * 2) return;
        auto& reg = registers[offset / 2];
        if (offset < 4 * bankSize) {
            if (offset % bankSize == status) return;
            if (offset % bankSize == pending) {
                reg &= value | ~mask;
                RefreshIrq();
                return;
            }
        }
        const auto changes = reg ^ ((reg & ~mask) | value);
        reg = (reg & ~mask) | value;
        // B11 supplies SD power. B10 releases the CF interface.
        if (offset == 0x84 && (changes & 0x0800) && mmc)
            pxaMmcInsert(mmc, SdPowered() ? sd : nullptr);
        if (offset == 0x84 && (changes & 0x0400)) RefreshCfIrq();
        if (offset < 4 * bankSize && offset % bankSize == 0) RefreshIrq();
    }

    static bool Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
        if (!size || size > 4) return false;
        auto& board = *static_cast<A300Board*>(context);
        auto* bytes = static_cast<uint8_t*>(data);
        for (unsigned i = 0; i < size; ++i) {
            const unsigned offset = address - base + i;
            const unsigned shift = (offset & 1u) * 8;
            if (write)
                board.Write(offset & ~1u, uint16_t(bytes[i]) << shift, uint16_t(0xffu << shift));
            else
                bytes[i] = board.Read(offset & ~1u) >> shift;
        }
        return true;
    }
};
