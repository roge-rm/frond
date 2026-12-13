#include "EmRegsVZAcerS1x.h"

#include "EmBankRegs.h"
#include "EmRegsAcerDSP.h"

#include "EmRegsVZPrv.h"
#include "EmSPISlaveADS784x.h"
#include "ExternalStorage.h"
#include "EmBattery.h"

namespace {
    constexpr uint8 hwrVZPortDPowerFail = 0x80;
    constexpr int kNumButtonRows = 3;
    constexpr int kNumButtonCols = 4;

    const uint16 kGenericMonoMap[kNumButtonRows][kNumButtonCols] = {
        {keyBitHard1, keyBitHard2, keyBitHard3, keyBitHard4},
        {keyBitPageUp, keyBitPageDown, 0, 0},
        {keyBitPower, 0, 0, 0}};

    constexpr uint8 hwrVZPortKKbdRow0 = 0x01;
    constexpr uint8 hwrVZPortKKbdRow1 = 0x02;
    constexpr uint8 hwrVZPortKKbdRow2 = 0x04;

}  // namespace

EmRegsVZAcerS1x::EmRegsVZAcerS1x(EmRegsMB86189& mb86189) : mb86189(mb86189) {
    fSPISlaveADC = new EmSPISlaveADS784x(kChannelSet1);
    SetUsbCradle(false);

    mb86189.SetGpioReadHandler(
        []() { return gExternalStorage.IsMounted(EmHAL::Slot::memorystick) ? 0x01 : 0x00; });
    mb86189.irqChange.AddHandler([this](bool asserted) {
        UpdateIRQ3(asserted && !dspInterrupt ? 0x40 : 0x00);
    });
}

EmRegsVZAcerS1x::~EmRegsVZAcerS1x() { delete fSPISlaveADC; }

Bool EmRegsVZAcerS1x::GetLCDScreenOn() { return true; }

Bool EmRegsVZAcerS1x::GetLCDBacklightOn() { return (READ_REGISTER(portGData) & 0x10) != 0; }

uint16 EmRegsVZAcerS1x::GetLEDState() {
    return (READ_REGISTER(portKDir) & READ_REGISTER(portKData) & 1) ? kLEDGreen : kLEDOff;
}

EmUARTDeviceType EmRegsVZAcerS1x::GetUARTDevice(int uart) {
    if (uart != 1) return kUARTNone;
    return (READ_REGISTER(u2Misc) & hwrVZ328UMiscIRDAEn) ? kUARTIR : kUARTSerial;
}

Bool EmRegsVZAcerS1x::GetLineDriverState(EmUARTDeviceType type) {
    return type != kUARTNone && GetUARTDevice(1) == type;
}

void EmRegsVZAcerS1x::SetUsbCradle(bool attached) {
    // The lowest ADC range marks USB in the stock dock table.
    static_cast<EmSPISlaveADS784x*>(fSPISlaveADC)->SetTwisterDocked(attached, 64);
}

void EmRegsVZAcerS1x::SetUsbIrq2(bool asserted) {
    const uint8 oldPins = GetPortInputValue('D');
    usbInterrupt = asserted;
    UpdateIRQ2(oldPins);
}

void EmRegsVZAcerS1x::SetDspIrq3(bool asserted) {
    const uint8 oldPins = GetPortInputValue('D');
    dspInterrupt = asserted;
    UpdateIRQ3(oldPins);
}

bool EmRegsVZAcerS1x::DspSelected() {
    // PB6 selects the host port, PB5 releases DSP reset and PK6 enables power.
    return (READ_REGISTER(portBData) & 0x60) == 0x20 && (READ_REGISTER(portKData) & 0x40);
}

void EmRegsVZAcerS1x::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    EmRegsVZ::PortDataChanged(port, oldValue, newValue);
    if ((port == 'B' && (oldValue & 0x20) && !(newValue & 0x20)) ||
        (port == 'K' && (oldValue & 0x40) && !(newValue & 0x40))) {
        if (auto* dsp = dynamic_cast<EmRegsAcerDSP*>(EmBankRegs::GetSubBank(EmRegsAcerDSP::Base, 2)))
            dsp->Reset(false);
    }
}

void EmRegsVZAcerS1x::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = kNumButtonRows;
    *numCols = kNumButtonCols;

    memcpy(keyMap, kGenericMonoMap, sizeof(kGenericMonoMap));

    // Determine what row is being asked for.

    UInt8 portJDir = READ_REGISTER(portJDir);
    UInt8 portJData = READ_REGISTER(portJData);

    rows[0] = (portJDir & hwrVZPortKKbdRow0) != 0 && (portJData & hwrVZPortKKbdRow0) == 0;
    rows[1] = (portJDir & hwrVZPortKKbdRow1) != 0 && (portJData & hwrVZPortKKbdRow1) == 0;
    rows[2] = (portJDir & hwrVZPortKKbdRow2) != 0 && (portJData & hwrVZPortKKbdRow2) == 0;
}

uint8 EmRegsVZAcerS1x::GetPortInputValue(int port) {
    const uint8 pins = EmRegsVZ::GetPortInputValue(port);
    // PJ3 reports external power separately from the dock ID.
    if (port == 'J') return (pins & ~0x08) | (gBattery.ExternalPower() ? 0 : 0x08);
    return pins;
}

uint8 EmRegsVZAcerS1x::GetPortInternalValue(int port) {
    uint8 result = EmRegsVZ::GetPortInternalValue(port);

    if (port == 'D') {
        result |= hwrVZPortDPowerFail;
        result = (result & ~0x20) | (usbInterrupt ? 0 : 0x20);

        if (mb86189.GetIrq() || dspInterrupt) {
            result &= ~0x40;
        } else
            result |= 0x40;
    }

    return result;
}

void EmRegsVZAcerS1x::Mount(EmHAL::Slot slot, CardImage& cardImage) {
    if (this->GetNextHandler()) this->GetNextHandler()->Mount(slot, cardImage);
    if (slot != EmHAL::Slot::memorystick) return;

    mb86189.NotifyGpioChanged();
}

void EmRegsVZAcerS1x::Unmount(EmHAL::Slot slot) {
    if (this->GetNextHandler()) this->GetNextHandler()->Unmount(slot);
    if (slot != EmHAL::Slot::memorystick) return;

    mb86189.NotifyGpioChanged();
}

EmSPISlave* EmRegsVZAcerS1x::GetSPI2Slave() { return fSPISlaveADC; }
