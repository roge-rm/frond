#include "EmRegsVZPegModena.h"

#include <algorithm>
#include <cstdio>
#include "HardwareLab.h"
#include <utility>

#include "EmBankRegs.h"  // EmBankRegs::InvalidAccess
#include "EmBattery.h"
#include "EmCommon.h"
#include "EmCPU68K.h"
#include "EmSession.h"
#include "EmMemory.h"
#include "EmRegsVZPrv.h"
#include "EmSPISlaveADS784x.h"  // EmSPISlaveADS784x
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

#include "PalmPack.h"

#define NON_PORTABLE
#include "EZAustin/IncsPrv/HardwareAustin.h"  // hwrEZPortCKbdRow0, hwrEZPortBRS232Enable, etc.
#undef NON_PORTABLE
#include "PalmPackPop.h"

using VZ = EmSonyVzClie<EmRegsVZNoScreen>;

////////////////////////////////////////////////////////////////////////////
//
////////////////////////////////////////////////////////////////////////////

// Port B Bit settings for Modena
#define hwrVZModenaPortBDC_IN 0x40  // PB6:DC_IN

// Port C Bit settings for Modena
#define hwrVZModenaPortCBacklightOn 0x10  // (H) Backlight ON Enable

// Port D Bit settings for Modena
#define hwrVZModenaPortDKbdCol0 0x01
#define hwrVZModenaPortDKbdCol1 0x02
#define hwrVZModenaPortDKbdCol2 0x04
#define hwrVZModenaPortDMS_INS 0x40

#define hwrVZModenaPortDDockButton 0x10
#define hwrVZModenaPortDPowerFail 0x80  // (L) Power Fail Interrupt	(aka IRQ6) (level, low)

// Port E Bit settings for Modena
#define hwrVZModenaPortEAlermLED 0x08  // PE3: AlermLED

// Port G Bit settings for Modena
#define hwrVZModenaPortGADC_CS 0x08       // ADC chip select

// Port K Bit settings for Modena
#define hwrVZModenaPortKVibrate 0x04  // PK2: �U�����[�^�[
#define hwrVZModenaPortKKbdRow0 0x20  // PK5:
#define hwrVZModenaPortKKbdRow1 0x40  // PK6:
#define hwrVZModenaPortKKbdRow2 0x80  // PK7:

// Port J Bit settings for Modena
#define hwrVZModenaPortJDC_IN 0x04        // PJ2 : DC_IN
#define hwrVZModenaPortJLCDEnableOn 0x08  // (H) LCD Enable

#define keyBitJogBack (0x0800)  // JogDial: Back key

const int kNumButtonRows = 3;
const int kNumButtonCols = 3;

const uint16 kButtonMap[kNumButtonRows][kNumButtonCols] = {{keyBitHard1, keyBitHard2, keyBitHard3},
                                                           {keyBitPageUp, keyBitPageDown, 0x0400},
                                                           {keyBitPower, keyBitHard4, (0x0800)}};

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::EmRegsVzPegModena
// ---------------------------------------------------------------------------

EmRegsVzPegModena::EmRegsVzPegModena(EmRegsMB86189& mb86189, bool sj22)
    : VZ(mb86189), sj22(sj22), fSPISlaveADC(new EmSPISlaveADS784x(kChannelSet2)) {
    if (!sj22) mb86189.SetGpioReadHandler([this]() { return usbCradle ? 0x01 : 0x00; });
}

// ---------------------------------------------------------------------------
//		� EmRegsEZPalmIIIc::~EmRegsEZPalmIIIc
// ---------------------------------------------------------------------------

EmRegsVzPegModena::~EmRegsVzPegModena(void) { delete fSPISlaveADC; }

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::GetLCDScreenOn
// ---------------------------------------------------------------------------

Bool EmRegsVzPegModena::GetLCDScreenOn(void) {
    UInt8 portCData = READ_REGISTER(portCData);
    return (portCData & 0x01) != 0;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::GetBacklightOn
// ---------------------------------------------------------------------------

Bool EmRegsVzPegModena::GetLCDBacklightOn(void) {
    if (sj22) return (READ_REGISTER(portKData) & 0x10) != 0;
    return (READ_REGISTER(portCData) & hwrVZModenaPortCBacklightOn) != 0;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::GetPortInputValue
// ---------------------------------------------------------------------------

uint8 EmRegsVzPegModena::GetPortInputValue(int port) {
    uint8 result = VZ::GetPortInputValue(port);

    const bool externalPower = usbCradle || gBattery.ExternalPower();
    if (port == 'J' && !sj22 && !externalPower) result |= hwrVZModenaPortJDC_IN;
    if (port == 'B' && sj22 && !externalPower) result |= hwrVZModenaPortBDC_IN;
    if (port == 'K' && sj22 && !usbCradle) result |= 0x08;

    return result;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::GetPortInternalValue
// ---------------------------------------------------------------------------

uint8 EmRegsVzPegModena::GetPortInternalValue(int port) {
    uint8 result = VZ::GetPortInternalValue(port);

    if (port == 'D') {
        // Ensure that bit hwrEZPortDDockButton is set.  If it's clear, HotSync
        // will sync via the modem instead of the serial port.
        //
        // Also make sure that hwrEZPortDPowerFail is set.  If it's clear,
        // the battery code will make the device go to sleep immediately.

        result |= hwrVZModenaPortDDockButton | hwrVZModenaPortDPowerFail;
    }

    return result;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::GetKeyInfo
// ---------------------------------------------------------------------------

void EmRegsVzPegModena::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = kNumButtonRows;
    *numCols = kNumButtonCols;

    memcpy(keyMap, kButtonMap, sizeof(kButtonMap));

    // Determine what row is being asked for.
    UInt8 portKDir = READ_REGISTER(portKDir);
    UInt8 portKData = READ_REGISTER(portKData);

    rows[0] =
        (portKDir & hwrVZModenaPortKKbdRow0) != 0 && (portKData & hwrVZModenaPortKKbdRow0) == 0;
    rows[1] =
        (portKDir & hwrVZModenaPortKKbdRow1) != 0 && (portKData & hwrVZModenaPortKKbdRow1) == 0;
    rows[2] =
        (portKDir & hwrVZModenaPortKKbdRow2) != 0 && (portKData & hwrVZModenaPortKKbdRow2) == 0;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::GetSPI2Slave
// ---------------------------------------------------------------------------

EmSPISlave* EmRegsVzPegModena::GetSPI2Slave(void) {
    if ((READ_REGISTER(portGData) & hwrVZModenaPortGADC_CS) == 0) {
        return fSPISlaveADC;
    }

    return NULL;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::GetLEDState
// ---------------------------------------------------------------------------

uint16 EmRegsVzPegModena::GetLEDState(void) {
    const uint8 outputs = READ_REGISTER(portEDir) & READ_REGISTER(portESelect);
    const uint8 low = outputs & ~READ_REGISTER(portEData);
    return low & hwrVZModenaPortEAlermLED ? kLEDRed | kLEDGreen : kLEDOff;
}

// ---------------------------------------------------------------------------
//		� EmRegsVzPegModena::GetVibrateOn
// ---------------------------------------------------------------------------

Bool EmRegsVzPegModena::GetVibrateOn(void) {
    if (sj22) return false;
    const uint8 high = READ_REGISTER(portKDir) & READ_REGISTER(portKSelect) & READ_REGISTER(portKData);
    return (high & hwrVZModenaPortKVibrate) != 0;
}

void EmRegsVzPegModena::UpdateDockLevel() {
    const int level = usbCradle ? 208 : serialCable ? 78 : 0;
    static_cast<EmSPISlaveADS784x*>(fSPISlaveADC)->SetDockLevel(level << 4);
}

void EmRegsVzPegModena::Reset(Bool hardwareReset) {
    receiver = {};
    VZ::Reset(hardwareReset);
    eeprom.Reset();
    if (hardwareReset) lcdVcom = 20;
    Pwm2Changed();
}

template <typename T>
void EmRegsVzPegModena::SaveBoard(T& state) {
    if (!sj22) return;
    if (auto* chunk = state.GetChunk(ChunkType::sonyEeprom)) eeprom.Save(*chunk);
    if (auto* chunk = state.GetChunk(ChunkType::sonyLcdVcom)) {
        chunk->Put32(1);
        chunk->Put8(lcdVcom);
    }
}

void EmRegsVzPegModena::Save(Savestate<ChunkType>& state) {
    VZ::Save(state);
    SaveBoard(state);
}

void EmRegsVzPegModena::Save(SavestateProbe<ChunkType>& state) {
    VZ::Save(state);
    SaveBoard(state);
}

void EmRegsVzPegModena::Load(SavestateLoader<ChunkType>& state) {
    receiver = {};
    VZ::Load(state);
    Pwm2Changed();
    if (!sj22) return;
    auto* chunk = state.GetChunk(ChunkType::sonyEeprom);
    // Earlier SJ22 sessions had an erased EEPROM.
    if (!chunk) eeprom = EmSonyEeprom{};
    else if (!eeprom.Load(*chunk)) state.NotifyError();

    lcdVcom = 20;
    if (auto* vcom = state.GetChunk(ChunkType::sonyLcdVcom)) {
        const auto version = vcom->Get32();
        lcdVcom = vcom->Get8();
        if (version != 1 || lcdVcom > 31 || !vcom->IsAtEnd()) state.NotifyError();
    }
}

void EmRegsVzPegModena::SetSubBankHandlers() {
    VZ::SetSubBankHandlers();
    if (!sj22) {
        // Selecting the pin can start or end a burst without a PWM register write.
        SetHandler((ReadFunction)&EmRegsVzPegModena::StdRead,
                   (WriteFunction)&EmRegsVzPegModena::WriteCarrierPin, db_addressof(portKDir), 1);
        SetHandler((ReadFunction)&EmRegsVzPegModena::StdRead,
                   (WriteFunction)&EmRegsVzPegModena::WriteCarrierPin, db_addressof(portKSelect), 1);
    }
    if (sj22)
        SetHandler((ReadFunction)&EmRegsVzPegModena::ReadSj22PortK,
                   (WriteFunction)&EmRegsVzPegModena::portXDataWrite, db_addressof(portKData), 1);
}

void EmRegsVzPegModena::WriteCarrierPin(emuptr address, int size, uint32 value) {
    StdWrite(address, size, value);
    Pwm2Changed();
}

uint32 EmRegsVzPegModena::ReadSj22PortK(emuptr address, int size) {
    return eeprom.ReadPortK(portXDataRead(address, size), READ_REGISTER(portKDir));
}

void EmRegsVzPegModena::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    VZ::PortDataChanged(port, oldValue, newValue);
    if (!sj22) return;
    if (port == 'K') eeprom.PortKChanged(oldValue, newValue);
    // With PC1 low, a falling edge on PC3 steps the VCOM trim in the direction on PC2.
    if (port == 'C' && !(newValue & 0x02) && (oldValue & 0x08) && !(newValue & 0x08)) {
        const int direction = newValue & 0x04 ? 1 : -1;
        lcdVcom = std::clamp(int(lcdVcom) + direction, 0, 31);
    }
}

void EmRegsVzPegModena::TraceInfraredCarrier(std::function<void(uint64, double, double)> trace) {
    infraredTrace = std::move(trace);
    if (!infraredTrace) return;
    infraredCarrierClocks = 0;
    infraredDuty = 0;
    Pwm2Changed();
}

void EmRegsVzPegModena::Pwm2Changed() {
    const bool listen = frondLab::Current().remoteReceiver;
    if (!listen) receiver = {};
    if (sj22 || (!listen && !infraredTrace)) return;

    const uint16 control = READ_REGISTER(pwm2Control);
    const uint16 period = READ_REGISTER(pwm2Period);
    const uint16 width = READ_REGISTER(pwm2Width);
    const bool routed = !(READ_REGISTER(portKSelect) & 1) && (READ_REGISTER(portKDir) & 1);
    const bool enabled = (control & 0x10) && routed && period;
    const uint32 clocks = enabled ? (uint32(period) + 1) << (2 + (control & 7)) : 0;
    double duty = enabled ? std::min(double(width) / period, 1.0) : 0;
    if (enabled && (control & 0x20)) duty = 1 - duty;
    if (listen && gSession) {
        const uint64 tick = gCPU68K ? gCPU68K->CycleNow() : gSession->GetSystemCycles();
        receiver.Observe(tick, clocks, duty, [](uint64_t duration, uint32_t period) {
            std::fprintf(stderr, "IR burst %llu cycles, period %u cycles\n",
                         static_cast<unsigned long long>(duration), unsigned(period));
        });
    }
    if (!infraredTrace || (clocks == infraredCarrierClocks && duty == infraredDuty)) return;

    infraredCarrierClocks = clocks;
    infraredDuty = duty;
    const uint64 now = gCPU68K ? gCPU68K->CycleNow() : gSession->GetSystemCycles();
    infraredTrace(now, clocks ? double(GetSystemClockFrequency()) / clocks : 0, duty);
}
