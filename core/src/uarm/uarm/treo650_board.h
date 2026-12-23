#pragma once

#include <optional>
#include <utility>

#include "AttentionState.h"
#include "cputil.h"
#include "device_type5.h"
#include "get_emu_time.h"
#include "mem.h"
#include "mmiodev_DiskOnChip.h"
#include "pxa_GPIO.h"
#include "pxa_UART.h"
#include "radio/CdmaModem.h"
#include "radio/GsmModem.h"
#include "treo650_asic6.h"
#include "uartdev_bcm2035.h"

#include "savestate/savestateAll.h"

// The GPIO lines that differ between the Treos. The names follow the HAL I/O descriptors in the stock DALs.
struct TreoPins {
    uint8_t radioIrq;       // radio wakes the CPU
    uint8_t ringerSwitch;   // high while the switch is in its sound position
    bool hotSyncStrap;      // SPL reads a diagnostic strap on GPIO93
};
inline constexpr TreoPins treo650Pins{11, 33, true};
// The 700p drives its speaker amplifier with GPIO93.
inline constexpr TreoPins treo700pPins{94, 4, false};
inline constexpr const TreoPins& treoPins(int deviceType) {
    return deviceTypeIsTreo700p5(deviceType) ? treo700pPins : treo650Pins;
}

class Treo650BootBoard {
public:
    // storage is the 650's DiskOnChip, nullptr on the Treos that boot from NOR.
    Treo650BootBoard(NAND* storage, const TreoPins& pins) : pins(pins) {
        if (storage) flash.emplace(storage);
    }

    bool Attach(ArmMem* mem, PxaGpio* gpioPins, GetEmuTime guestTime, Reschedule schedule) {
        gpio = gpioPins;
        clock = guestTime;
        reschedule = schedule;
        // SPL reads an unasserted diagnostic strap on GPIO93. AF1 uses the same pad for the
        // HotSync direct key, whose wake level comes from the keypad instead.
        if (pins.hotSyncStrap) pxaGpioSetPolledInput(gpio, 93, [](void* context) {
            return pxaGpioAlternateFunction(static_cast<PxaGpio*>(context), 93) != 1;
        }, gpio);
        // The NOR fetch region at zero holds the DiskOnChip's IPL window.
        return (!flash || (memRegionAdd(mem, 0x00000800, 0x1800, FlashAccess, this) &&
                           memRegionAdd(mem, 0x00200000, 0x2000, FlashAccess, this))) &&
               memRegionAdd(mem, 0x08000000, 0x1000, AsicAccess, this);
    }

    void SetBattery(const BatteryPower& value) {
        battery = value;
        asic.SetBattery(value);
        pxaGpioSetState(gpio, externalPowerPin, !battery.ExternalPower());
    }

    void ConnectBluetooth(Bcm2035* controller) {
        asic.ConnectBluetooth(controller);
        if (controller) {
            bcm2035ConnectAsicUart(controller, [](const void* context) {
                return static_cast<const Treo650BootBoard*>(context)->BluetoothPowered();
            }, this);
        }
    }

    void SetUsbAttached(bool connected) {
        asic.SetUsbAttached(connected);
        RefreshCpldIrq();
    }
    bool UsbAttached() const { return asic.UsbAttached(); }

    bool BluetoothPowered() const { return asic.BluetoothPowered(); }
    bool BluetoothPending() const {
        return asic.UartPending() || pxaGpioGetState(gpio, bluetoothWakePin) == PxaGpioStateHigh;
    }
    void TickBluetooth() {
        const bool wake = asic.TickUart();
        RefreshBluetoothIrq();
        pxaGpioSetState(gpio, bluetoothWakePin, wake && BluetoothPowered());
    }

    void ConnectRadio(PxaUart* uart, std::unique_ptr<frondRadio::GsmModem> modem, bool trace) {
        radio = std::move(modem);
        ConnectRadioUart(uart, trace);
    }

    void ConnectRadio(PxaUart* control, PxaUart* data, std::unique_ptr<frondRadio::CdmaModem> modem,
                      bool trace) {
        cdma = std::move(modem);
        cdmaDataUart = data;
        pxaUartSetFuncs(data,
            [](void* context) -> uint_fast16_t {
                auto& board = *static_cast<Treo650BootBoard*>(context);
                const auto byte = board.cdma->ReadData();
                return byte < 0 ? UART_CHAR_NONE : byte;
            },
            [](uint_fast16_t value, void* context) {
                auto& board = *static_cast<Treo650BootBoard*>(context);
                const bool connected = board.cdma->DataConnected();
                if (value <= 0xff) board.cdma->ReceiveData(value, board.RadioTime());
                if (connected != board.cdma->DataConnected()) board.RefreshCdmaDataInputs();
            },
            [](void* context) { return static_cast<Treo650BootBoard*>(context)->cdma->Powered(); },
            [](void* context) {
                auto& board = *static_cast<Treo650BootBoard*>(context);
                const bool connected = board.cdma->DataConnected();
                board.cdma->Service(board.RadioTime());
                if (connected != board.cdma->DataConnected()) board.RefreshCdmaDataInputs();
            }, this);
        ConnectRadioUart(control, trace);
    }

    bool SetMessagingRouter(std::shared_ptr<frondRadio::MessagingRouter> router, std::string_view number,
                            frondRadio::MessagingCapabilities capabilities) {
        return radio && radio->SetMessagingRouter(std::move(router), number, capabilities);
    }

    void PollRadioPeer() {
        if (radio && radio->PollPeer(clock.getTimeF(clock.userdata))) {
            SetRadioIrq(false);
            SetRadioIrq(true);
        }
    }

    void BeginRadioCheckpoint() {
        if (HasRadio()) WithRadio([](auto& baseband) { baseband.BeginIoCheckpoint(); });
    }

    void EndRadioCheckpoint() {
        if (!HasRadio()) return;
        WithRadio([](auto& baseband) { baseband.EndIoCheckpoint(); });
        if (RadioIoPaused()) return;
        const bool powered = pxaGpioGetState(gpio, radioPowerPin) == PxaGpioStateHigh;
        if (powered != RadioPowered()) SetRadioPower(powered);
    }

    void CommitRadioLoad() {
        if (!HasRadio()) return;
        WithRadio([](auto& baseband) { baseband.RestoreLinks(); });
        if (!loadedRadioState) {
            SetRadioPower(false);
            SetRadioPower(pxaGpioGetState(gpio, radioPowerPin) == PxaGpioStateHigh);
        } else {
            RefreshRadioModemInputs();
        }
    }

    void SetRadioIrq(bool asserted) { pxaGpioSetState(gpio, pins.radioIrq, asserted); }

    AttentionState Attention() const {
        const auto now = clock.getTimeF(clock.userdata);
        const uint8_t colour = (asic.LedOn(0, now) ? AttentionState::red : 0) |
                               (asic.LedOn(1, now) ? AttentionState::green : 0);
        return {colour, pxaGpioGetState(gpio, 26) == PxaGpioStateHigh};
    }

    void SetTrace(bool value) {
        if (flash) flash->SetTrace(value);
        asic.SetTrace(value);
    }

    void BeforeReset() {
        if (HasRadio()) WithRadio([](auto& baseband) { baseband.BeforeReset(); });
    }

    void Reset() {
        if (HasRadio() && !RadioIoPaused()) SetRadioPower(false);
        if (flash) flash->Reset();
        asic.Reset();
        pxaGpioSetState(gpio, bluetoothWakePin, false);
        RefreshBluetoothIrq();
        RefreshCpldIrq();
        failedAddress = 0;
        if (pins.hotSyncStrap) pxaGpioSetState(gpio, 93, false);
    }

    template <typename T>
    void Save(T& state) {
        auto chunk = state.GetChunk(ChunkType::treo650Board, 7);
        if (!chunk) ERR("cannot allocate Treo 650 board state");
        SaveChunkHelper helper(*chunk);
        if (flash) flash->State(helper);
        asic.State(helper);
        asic.LedState(helper);
        asic.UartState(helper);
        asic.UartTransmitState(helper);
        helper.Do8(RadioKind());
        if (HasRadio() && !WithRadio([&](auto& baseband) { return baseband.State(helper); }))
            ERR("invalid Treo 650 radio state");
        if (HasRadio() && !WithRadio([&](auto& baseband) { return baseband.SettingsState(helper, true); }))
            ERR("invalid Treo 650 radio settings");
    }

    void Load(SavestateLoader<ChunkType>& loader) {
        uint32_t version = 0;
        auto chunk = loader.GetChunkOrFail(ChunkType::treo650Board, 7, "Treo 650 board", version);
        if (!chunk) return;
        LoadChunkHelper helper(*chunk);
        if (flash) flash->State(helper);
        asic.State(helper);
        if (version >= 1) asic.LedState(helper);
        else asic.ClearLedTimers();
        if (version >= 2) asic.UartState(helper);
        else asic.ResetUartState();
        if (version >= 3) asic.UartTransmitState(helper);
        else asic.ResetUartTransmit();
        uint8_t savedRadio = 0;
        if (version >= 5) {
            helper.Do8(savedRadio);
        } else if (version == 4) {
            bool savedGsm = false;
            helper.DoBool(savedGsm);
            if (savedGsm && !cdma) savedRadio = 1;
        }
        if ((flash && !flash->StateValid()) || !asic.StateValid() ||
            (savedRadio && (savedRadio != RadioKind() ||
                !WithRadio([&](auto& baseband) { return baseband.State(helper); }))) || chunk->HasError()) {
            loader.NotifyError();
            return;
        }
        const bool settingsPresent = cdma ? version >= 7 : version >= 6;
        if (HasRadio() && (!WithRadio([&](auto& baseband) { return baseband.SettingsState(helper, settingsPresent); }) ||
            chunk->HasError())) {
            loader.NotifyError();
            return;
        }
        loadedRadioState = savedRadio;
        RefreshBluetoothIrq();
        RefreshCpldIrq();
        if (flash) flash->InvalidateReads();
        if (pins.hotSyncStrap) pxaGpioSetState(gpio, 93, false);
        failedAddress = 0;
    }

    bool PhonePowered() const { return RadioPowered(); }
    bool PhoneHasSim() const { return radio != nullptr; }
    bool PhoneSimInserted() const { return radio && radio->SimInserted(); }
    bool PhoneSetSim(bool in) { return radio && radio->SetSim(in); }
    unsigned PhoneSignal() const { return cdma ? cdma->Signal() : radio ? radio->Signal() : 0; }
    bool PhoneSetSignal(unsigned signal) {
        if (!HasRadio() || signal > 31) return false;
        WithRadio([signal](auto& baseband) { baseband.SetSignal(signal); });
        if (cdma && RadioPowered()) reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_UART);
        return true;
    }

    uint32_t FailedAddress() const { return failedAddress; }

private:
    // HAL I/O descriptors 0x9b, 0xbd and 0x9f in the stock DAL.
    static constexpr unsigned radioPowerPin = 87;
    static constexpr unsigned externalPowerPin = 0, chargerEnablePin = 27;
    // BtTransport uses HAL descriptor 0xad to arm the controller's wake signal.
    static constexpr unsigned bluetoothWakePin = 14, bluetoothIrqPin = 21, cpldIrqPin = 15;

    template <typename F>
    auto WithRadio(F fn) -> decltype(fn(std::declval<frondRadio::GsmModem&>())) {
        if (cdma) return fn(*cdma);
        return fn(*radio);
    }

    bool HasRadio() const { return radio || cdma; }
    uint8_t RadioKind() const { return cdma ? 2 : radio ? 1 : 0; }
    bool RadioPowered() const { return cdma ? cdma->Powered() : radio && radio->Powered(); }
    bool RadioIoPaused() { return WithRadio([](auto& baseband) { return baseband.IoPaused(); }); }
    uint64_t RadioTime() const { return clock.getTimeF(clock.userdata); }

    void ConnectRadioUart(PxaUart* uart, bool trace) {
        radioUart = uart;
        WithRadio([trace](auto& baseband) { baseband.SetTrace(trace); });
        pxaUartSetFuncs(uart,
            [](void* context) -> uint_fast16_t {
                auto& board = *static_cast<Treo650BootBoard*>(context);
                const auto byte = board.WithRadio([](auto& baseband) { return baseband.Read(); });
                return byte < 0 ? UART_CHAR_NONE : byte;
            },
            [](uint_fast16_t value, void* context) {
                auto& board = *static_cast<Treo650BootBoard*>(context);
                if (value > 0xff) return;
                const bool connected = board.cdma && board.cdma->DataConnected();
                board.WithRadio([&](auto& baseband) { baseband.Receive(value, board.RadioTime()); });
                if (board.cdma && connected != board.cdma->DataConnected()) board.RefreshCdmaDataInputs();
            },
            [](void* context) { return static_cast<Treo650BootBoard*>(context)->RadioPowered(); },
            [](void* context) {
                auto& board = *static_cast<Treo650BootBoard*>(context);
                if (board.radio) board.radio->Service(board.RadioTime());
            }, this);
        pxaGpioSetNotif(gpio, radioPowerPin, [](void* context, uint32_t, bool, bool enabled) {
            auto& board = *static_cast<Treo650BootBoard*>(context);
            if (!board.RadioIoPaused()) board.SetRadioPower(enabled);
        }, this);
        SetRadioPower(pxaGpioGetState(gpio, radioPowerPin) == PxaGpioStateHigh);
    }

    void SetRadioPower(bool enabled) {
        const bool changed = RadioPowered() != enabled;
        WithRadio([&](auto& baseband) { baseband.SetPower(enabled, RadioTime()); });
        RefreshRadioModemInputs();
        if (changed) SetRadioIrq(enabled);
    }

    void RefreshRadioModemInputs() {
        // Sprint uses BTUART for control and FFUART for data.
        const uint8_t pins = cdma ? PXA_UART_CTS : PXA_UART_CTS | PXA_UART_DSR | PXA_UART_DCD;
        pxaUartSetModemInputs(radioUart, RadioPowered() ? pins : 0);
        if (cdma) RefreshCdmaDataInputs();
    }

    void RefreshCdmaDataInputs() {
        uint8_t pins = cdma->Powered() ? PXA_UART_CTS | PXA_UART_DSR : 0;
        if (cdma->DataConnected()) pins |= PXA_UART_DCD;
        pxaUartSetModemInputs(cdmaDataUart, pins);
    }

    void RefreshCpldIrq() { pxaGpioSetState(gpio, cpldIrqPin, asic.CpldInterrupt()); }

    void RefreshBluetoothIrq() {
        pxaGpioSetState(gpio, bluetoothIrqPin, BluetoothPowered() && asic.UartInterrupt());
    }

    static bool FlashAccess(void* context, uint32_t address, uint_fast8_t size, bool write,
                            void* data) {
        auto& board = *static_cast<Treo650BootBoard*>(context);
        if (board.flash->Access(address & 0x1fff, size, write, data)) return true;
        if (!board.failedAddress) board.failedAddress = address;
        return false;
    }

    static bool AsicAccess(void* context, uint32_t address, uint_fast8_t size, bool write,
                           void* data) {
        auto& board = *static_cast<Treo650BootBoard*>(context);
        const auto offset = address - 0x08000000;
        if (write && offset == 0xb2) {
            const bool charger = pxaGpioGetState(board.gpio, chargerEnablePin) == PxaGpioStateLow;
            board.asic.SetBatteryCurrent(board.battery, charger);
        }
        const bool bluetoothPower = write && board.BluetoothPowered();
        if (board.asic.Access(offset, size, write, data, board.clock.getTimeF(board.clock.userdata))) {
            if (write && (offset & ~1u) == 0x30) board.RefreshCpldIrq();
            if (offset < 0x10 || (write && bluetoothPower != board.BluetoothPowered())) {
                board.RefreshBluetoothIrq();
                if (write && board.BluetoothPending())
                    board.reschedule.rescheduleCb(board.reschedule.ctx, RESCHEDULE_TASK_UART);
            }
            return true;
        }
        if (!board.failedAddress) board.failedAddress = address;
        return false;
    }

    const TreoPins& pins;
    std::optional<DiskOnChip> flash;
    Treo650Asic6 asic;
    PxaGpio* gpio = nullptr;
    PxaUart* radioUart = nullptr;
    PxaUart* cdmaDataUart = nullptr;
    std::unique_ptr<frondRadio::GsmModem> radio;
    std::unique_ptr<frondRadio::CdmaModem> cdma;
    bool loadedRadioState = false;
    GetEmuTime clock{};
    Reschedule reschedule{};
    BatteryPower battery;
    uint32_t failedAddress = 0;
};
