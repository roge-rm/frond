#pragma once

#include <cstring>
#include <optional>
#include <utility>

#include "AttentionState.h"
#include "CdmaUsb.h"
#include "cputil.h"
#include "device_type5.h"
#include "get_emu_time.h"
#include "mem.h"
#include "mmiodev_DiskOnChip.h"
#include "mmiodev_DiskOnChipG4.h"
#include "mmiodev_MdocH3.h"
#include "pxa_GPIO.h"
#include "pxa_UART.h"
#include "radio/CdmaModem.h"
#include "radio/GsmModem.h"
#include "treo650_asic6.h"
#include "uartdev_bcm2035.h"

#include "savestate/savestateAll.h"

// The GPIO lines that differ between the Treos. The names follow the HAL I/O descriptors in the stock DALs.
struct TreoPins {
    static constexpr uint8_t none = 0xff;
    uint8_t radioIrq = 11;       // radio wakes the CPU
    uint8_t ringerSwitch = 33;   // high while the switch is in its sound position
    bool hotSyncStrap = true;    // SPL reads a diagnostic strap on GPIO93
    bool asic = true;            // the HTC ASIC6 with its battery, LEDs and Bluetooth UART
    uint8_t bluetoothWake = 14;  // HAL descriptor 0xad arms the controller's wake signal
    uint8_t bluetoothIrq = 21;
    uint8_t cpldIrq = 15;
    uint8_t vibrator = 26;
    uint8_t batteryWire = none;  // the battery's 1-Wire line where there's no ASIC6
    uint8_t sdLock = 22;
    uint8_t headset = 38;        // low while a plug is in
};
inline constexpr TreoPins treo650Pins{};
// The 700p drives its speaker amplifier with GPIO93.
inline constexpr TreoPins treo700pPins{.radioIrq = 94, .ringerSwitch = 4, .hotSyncStrap = false};
// The 680's Bluetooth chip is on the USB host.
inline constexpr TreoPins treo680Pins{.radioIrq = 14, .ringerSwitch = 15, .asic = false,
                                      .bluetoothWake = TreoPins::none, .bluetoothIrq = TreoPins::none,
                                      .cpldIrq = TreoPins::none, .vibrator = 44, .batteryWire = 94, .sdLock = 33,
                                      .headset = 116};
// The Centro starts with the 680's loader, then keeps its data on an mDOC H3 in the same window.
inline constexpr TreoPins centroPins{.radioIrq = 14, .ringerSwitch = 15, .asic = false,
                                     .bluetoothWake = TreoPins::none, .bluetoothIrq = TreoPins::none,
                                     .cpldIrq = TreoPins::none, .vibrator = 22, .batteryWire = 23,
                                     .sdLock = TreoPins::none, .headset = 116};
inline const TreoPins& treoPins(int deviceType) {
    return deviceTypeIsTreo700p5(deviceType)           ? treo700pPins
           : deviceType == deviceTypePalmTreo680 ? treo680Pins
           : deviceType == deviceTypePalmCentro  ? centroPins
                                                 : treo650Pins;
}

class Treo650BootBoard {
public:
    // storage is the DiskOnChip, a G4 on the 680 and Centro, nullptr on the Treos that boot from NOR.
    Treo650BootBoard(NAND* storage, const TreoPins& pins) : pins(pins) {
        if (!storage) return;
        if (pins.asic) flash.emplace(storage);
        else flashG4.emplace(storage);
        if (&pins == &centroPins) {
            disk.emplace(storage, 256u * DiskOnChipG4::rowsPerBlock, 256u * DiskOnChipG4::rowsPerBlock);
            gpioBattery = Ds2761(1150, Ds2761::Model::ds2784);
        }
    }

    bool Attach(ArmMem* mem, PxaGpio* gpioPins, GetEmuTime guestTime, GetEmuTime batteryTime, Reschedule schedule) {
        gpio = gpioPins;
        if (!pins.asic) RefreshCableInput();
        clock = guestTime;
        wireClock = batteryTime;
        reschedule = schedule;
        // SPL reads an unasserted diagnostic strap on GPIO93. AF1 uses the same pad for the
        // HotSync direct key, whose wake level comes from the keypad instead.
        // The 680's battery wire takes the polled input, so its strap is a driven pin.
        const auto setStrap = pins.batteryWire == TreoPins::none ? pxaGpioSetPolledInput : pxaGpioSetDrivenPin;
        if (pins.hotSyncStrap) setStrap(gpio, 93, [](void* context) {
            return pxaGpioAlternateFunction(static_cast<PxaGpio*>(context), 93) != 1;
        }, gpio);
        if (pins.batteryWire != TreoPins::none) {
            pxaGpioSetPolledInput(gpio, pins.batteryWire, [](void* context) {
                const auto& board = *static_cast<Treo650BootBoard*>(context);
                return board.wire.Level(board.WireTime());
            }, this);
            pxaGpioSetPeripheralObserver(gpio, [](void* context) {
                static_cast<Treo650BootBoard*>(context)->RefreshBatteryWire();
            }, this);
        }
        // The NOR fetch region at zero holds the DiskOnChip's IPL window.
        // Its 8 KB window repeats through chip select 0. The 680's SPL looks for it from 0xc8000.
        const uint32_t repeat = flashG4 ? 0x2000 : 0x00200000, repeatSize = flashG4 ? 0x03ffe000 : 0x2000;
        return ((!flash && !flashG4) || (memRegionAdd(mem, 0x00000800, 0x1800, FlashAccess, this) &&
                                         memRegionAdd(mem, repeat, repeatSize, FlashAccess, this))) &&
               memRegionAdd(mem, 0x08000000, 0x1000, pins.asic ? AsicAccess : EmptyAccess, this);
    }

    void SetBootBlock(const uint8_t* value) {
        if (!flashG4) return;
        flashG4->SetBootBlock(value);
    }

    void SetBattery(const BatteryPower& value) {
        battery = value;
        Battery().SetBattery(value);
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
        RefreshCableInput();
    }
    bool UsbAttached() const { return asic.UsbAttached(); }

    bool BluetoothPowered() const { return asic.BluetoothPowered(); }
    bool BluetoothPending() const {
        return asic.UartPending() || pxaGpioGetState(gpio, pins.bluetoothWake) == PxaGpioStateHigh;
    }
    void TickBluetooth() {
        const bool wake = asic.TickUart();
        RefreshBluetoothIrq();
        pxaGpioSetState(gpio, pins.bluetoothWake, wake && BluetoothPowered());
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

    void ConnectUsbRadio(PxaUart* control, std::unique_ptr<frondRadio::CdmaModem> modem, bool trace,
                         std::function<void()> changed) {
        cdma = std::move(modem);
        usbRadio = std::make_unique<CdmaUsb>(*cdma, [this] { return RadioTime(); });
        usbChanged = std::move(changed);
        if (control) {
            ConnectRadioUart(control, trace);
        } else {
            cdma->SetTrace(trace);
            WatchRadioPower();
        }
    }

    CdmaUsb* UsbRadio() { return usbRadio.get(); }
    void ServiceUsbRadio() {
        if (usbRadio && cdma->Powered() && !cdma->IoPaused()) cdma->Service(RadioTime());
    }

    void BeginRadioCheckpoint() {
        if (HasRadio()) WithRadio([](auto& baseband) { baseband.BeginIoCheckpoint(); });
    }

    void EndRadioCheckpoint() {
        if (!HasRadio()) return;
        WithRadio([](auto& baseband) { baseband.EndIoCheckpoint(); });
        if (RadioIoPaused()) return;
        const bool powered = pxaGpioGetState(gpio, radioPowerPin) == PxaGpioStateHigh;
        // Older sessions can have the power pin high with no saved radio. Only
        // a guest power edge can start that radio, never a host checkpoint.
        if (powered != RadioPowered() && (!powered || (pins.asic && !usbRadio))) SetRadioPower(powered);
    }

    void CommitRadioLoad() {
        if (!HasRadio()) return;
        WithRadio([](auto& baseband) { baseband.RestoreLinks(); });
        if (!loadedRadioState) {
            SetRadioPower(false);
            if (pins.asic && !usbRadio) SetRadioPower(pxaGpioGetState(gpio, radioPowerPin) == PxaGpioStateHigh);
        } else {
            RefreshRadioModemInputs();
        }
    }

    void SetRadioIrq(bool asserted) { pxaGpioSetState(gpio, pins.radioIrq, asserted); }

    AttentionState Attention() const {
        const auto now = clock.getTimeF(clock.userdata);
        const uint8_t colour = (asic.LedOn(0, now) ? AttentionState::red : 0) |
                               (asic.LedOn(1, now) ? AttentionState::green : 0);
        return {colour, pxaGpioGetState(gpio, pins.vibrator) == PxaGpioStateHigh};
    }

    void SetTrace(bool value) {
        if (flash) flash->SetTrace(value);
        if (flashG4) flashG4->SetTrace(value);
        if (disk) disk->SetTrace(value);
        asic.SetTrace(value);
    }

    void BeforeReset() {
        if (HasRadio()) WithRadio([](auto& baseband) { baseband.BeforeReset(); });
    }

    void Reset() {
        if (HasRadio() && !RadioIoPaused()) SetRadioPower(false);
        if (flash) flash->Reset();
        if (flashG4) flashG4->Reset();
        if (disk) disk->Reset();
        diskShown = false;
        wire = {};
        gpioBattery.BusReset();
        asic.Reset();
        pxaGpioSetState(gpio, pins.bluetoothWake, false);
        RefreshBluetoothIrq();
        RefreshCableInput();
        failedAddress = 0;
        if (pins.hotSyncStrap) pxaGpioSetState(gpio, 93, false);
    }

    // A guest restart goes through sleep, and needs the Centro's loader chip back in the window.
    void SleepReset() {
        if (!disk) return;
        flashG4->Reset();
        diskShown = false;
    }

    template <typename T>
    void Save(T& state) {
        auto chunk = state.GetChunk(ChunkType::treo650Board, usbRadio ? 9 : 7);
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
        if (flashG4) G4State(helper);
        if (usbRadio && (!usbRadio->State(helper) || !cdma->UsbCallState(helper, true))) ERR("invalid USB radio state");
    }

    void Load(SavestateLoader<ChunkType>& loader) {
        uint32_t version = 0;
        auto chunk = loader.GetChunkOrFail(ChunkType::treo650Board, 9, "Treo 650 board", version);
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
        const bool settingsPresent = savedRadio && (cdma ? version >= 7 : version >= 6);
        if (HasRadio() && (!WithRadio([&](auto& baseband) { return baseband.SettingsState(helper, settingsPresent); }) ||
            chunk->HasError())) {
            loader.NotifyError();
            return;
        }
        if (flashG4) {
            G4State(helper);
            if (chunk->HasError() || !flashG4->StateValid() || !gpioBattery.StateValid() || !wire.StateValid() ||
                (disk && !disk->StateValid())) {
                loader.NotifyError();
                return;
            }
            flashG4->InvalidateReads();
        }
        if (version >= 8 && (!usbRadio || !usbRadio->State(helper) || chunk->HasError())) {
            loader.NotifyError();
            return;
        }
        if (usbRadio && (!cdma->UsbCallState(helper, version >= 9) || chunk->HasError())) {
            loader.NotifyError();
            return;
        }
        if (version < 8 && usbRadio) usbRadio->Reset();
        loadedRadioState = savedRadio;
        RefreshBluetoothIrq();
        RefreshCableInput();
        if (flash) flash->InvalidateReads();
        if (pins.hotSyncStrap) pxaGpioSetState(gpio, 93, false);
        failedAddress = 0;
    }

    bool PhonePowered() const { return RadioPowered(); }
    // The Centro keeps the modem powered when the user turns off the radio.
    bool PhoneRadioOn() const { return usbRadio && cdma ? cdma->Online() : RadioPowered(); }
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

    Ds2761& Battery() { return pins.asic ? asic.Battery() : gpioBattery; }
    uint64_t WireTime() const { return wireClock.getTimeF(wireClock.userdata); }
    void RefreshBatteryWire() {
        const bool low = pxaGpioGetState(gpio, pins.batteryWire) == PxaGpioStateLow &&
                         !pxaGpioIsInput(gpio, pins.batteryWire);
        wire.SetHost(gpioBattery, low, WireTime());
    }

    template <typename T>
    void G4State(T& helper) {
        uint8_t phase = static_cast<uint8_t>(gpioBattery.phase);
        flashG4->State(helper);
        wire.State(helper);
        helper.DoBuffer(gpioBattery.memory.data(), gpioBattery.memory.size()).Do32(gpioBattery.index).Do8(phase);
        gpioBattery.phase = static_cast<Ds2761::Phase>(phase);
        if (disk) {
            disk->State(helper);
            helper.DoBool(diskShown).DoBuffer(gpioBattery.challenge.data(), gpioBattery.challenge.size());
        }
    }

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
        WatchRadioPower();
    }

    void WatchRadioPower() {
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
        if (changed) {
            SetRadioIrq(enabled);
            if (usbRadio) {
                if (!enabled) usbRadio->Reset();
                usbChanged();
            }
        }
    }

    void RefreshRadioModemInputs() {
        if (!radioUart) return;
        // Sprint uses BTUART for control and FFUART for data.
        const uint8_t pins = cdma ? PXA_UART_CTS : PXA_UART_CTS | PXA_UART_DSR | PXA_UART_DCD;
        pxaUartSetModemInputs(radioUart, RadioPowered() ? pins : 0);
        if (cdma) RefreshCdmaDataInputs();
    }

    void RefreshCdmaDataInputs() {
        if (!cdmaDataUart) return;
        uint8_t pins = cdma->Powered() ? PXA_UART_CTS | PXA_UART_DSR : 0;
        if (cdma->DataConnected()) pins |= PXA_UART_DCD;
        pxaUartSetModemInputs(cdmaDataUart, pins);
    }

    void RefreshCableInput() {
        if (pins.asic) pxaGpioSetState(gpio, pins.cpldIrq, asic.CpldInterrupt());
        // The 680 and Centro wire the active-low cable input straight to GPIO1.
        else pxaGpioSetState(gpio, 1, !UsbAttached());
    }

    void RefreshBluetoothIrq() {
        pxaGpioSetState(gpio, pins.bluetoothIrq, BluetoothPowered() && asic.UartInterrupt());
    }

    static bool FlashAccess(void* context, uint32_t address, uint_fast8_t size, bool write,
                            void* data) {
        auto& board = *static_cast<Treo650BootBoard*>(context);
        const uint32_t offset = address & 0x1fff;
        // The Centro's driver starts by writing here, past the G4's registers.
        if (board.disk && write && offset == MdocH3::idComplement) board.diskShown = true;
        if (board.diskShown && offset >= DiskOnChipG4::bootBytes) return board.disk->Access(offset, size, write, data);
        if (board.flash ? board.flash->Access(address & 0x1fff, size, write, data)
                        : board.flashG4->Access(address & 0x1fff, size, write, data)) return true;
        if (!board.failedAddress) board.failedAddress = address;
        return false;
    }

    // The 680 still writes the ASIC6 sleep settings to chip select 2, with no chip there.
    static bool EmptyAccess(void*, uint32_t, uint_fast8_t size, bool write, void* data) {
        if (!write) std::memset(data, 0xff, size);
        return true;
    }

    static bool AsicAccess(void* context, uint32_t address, uint_fast8_t size, bool write,
                           void* data) {
        auto& board = *static_cast<Treo650BootBoard*>(context);
        const auto offset = address - 0x08000000;
        if (write && offset == 0xb2) {
            const bool charger = pxaGpioGetState(board.gpio, chargerEnablePin) == PxaGpioStateLow;
            board.asic.Battery().SetCurrent(board.battery, charger);
        }
        const bool bluetoothPower = write && board.BluetoothPowered();
        if (board.asic.Access(offset, size, write, data, board.clock.getTimeF(board.clock.userdata))) {
            // The 700p and 755p poll ASIC6 input R2 after pulsing GPIO57 to wake the modem.
            if (!write && board.usbRadio && offset <= 0x6a && offset + size > 0x6a) {
                auto& input = static_cast<uint8_t*>(data)[0x6a - offset];
                input = (input & ~4u) | (board.RadioPowered() ? 4u : 0u);
            }
            if (write && (offset & ~1u) == 0x30) board.RefreshCableInput();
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
    std::optional<DiskOnChipG4> flashG4;
    std::optional<MdocH3> disk;  // the Centro's
    bool diskShown = false;  // the window shows the H3 in place of the G4
    // The 680's 1200 mAh pack.
    Ds2761 gpioBattery{1200};
    Ds2761Wire wire;
    Treo650Asic6 asic;
    PxaGpio* gpio = nullptr;
    PxaUart* radioUart = nullptr;
    PxaUart* cdmaDataUart = nullptr;
    std::unique_ptr<frondRadio::GsmModem> radio;
    std::unique_ptr<frondRadio::CdmaModem> cdma;
    std::unique_ptr<CdmaUsb> usbRadio;
    std::function<void()> usbChanged;
    bool loadedRadioState = false;
    GetEmuTime clock{};
    GetEmuTime wireClock{};  // with the cycles already run in this batch
    Reschedule reschedule{};
    BatteryPower battery;
    uint32_t failedAddress = 0;
};
