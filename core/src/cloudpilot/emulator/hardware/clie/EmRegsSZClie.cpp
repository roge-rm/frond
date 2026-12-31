#include "EmRegsSZClie.h"
#include "HardwareLab.h"
#include "SonyRemote.h"

#include "EmRegsSonyDSP.h"

#include "EmBattery.h"
#include "EmRegsSZPrv.h"

void EmRegsSzClie::Reset(Bool hardwareReset) {
    const bool hold = Hold();
    EmRegsSZNoScreen::Reset(hardwareReset);
    SetHold(hold);
}

void EmRegsSzClie::DispatchButtonEvent(ButtonEvent event) {
    const auto button = event.GetButton();
    if (button != ButtonEvent::Button::wheelUp && button != ButtonEvent::Button::wheelDown)
        return EmRegsSZ::DispatchButtonEvent(event);
    if (event.GetType() != ButtonEvent::Type::press) return;

    // JogSys handles a detent on IRQ2 and samples direction on PP5.
    if (button == ButtonEvent::Button::wheelUp) fKeyBits |= kJogUp;
    else fKeyBits &= ~kJogUp;
    WRITE_REGISTER(intPendingHi, READ_REGISTER(intPendingHi) | hwrSZ328IntHiIRQ2);
    UpdateInterrupts();
}

uint16 EmRegsSzClie::ButtonToBits(ButtonEvent::Button button) {
    switch (button) {
        case ButtonEvent::Button::wheelPush: return kJogPush;
        case ButtonEvent::Button::back: return kJogBack;
        default: return EmRegsSZ::ButtonToBits(button);
    }
}

bool EmRegsSzClie::Hold() const { return fKeyBits & kHold; }

void EmRegsSzClie::SetHold(bool on) {
    if (on) fKeyBits |= kHold;
    else fKeyBits &= ~kHold;
}

uint8 EmRegsSzClie::PortPInputs() const {
    // Remote disconnected (PP3), Hold released (PP1) and DC power absent (PP7) read high.
    uint8 value = frondRemote::Detect(frondLab::Current().remoteOnline);
    if (!Hold()) value |= 0x02;
    if (!gBattery.charging) value |= 0x80;
    if (fKeyBits & kJogUp) value |= 0x20;
    return value;
}

uint16 EmRegsSzClie::GetLEDState() {
    constexpr uint8 alertLed = 0x20;
    const bool on = (READ_REGISTER(portNDir) & alertLed) && !(READ_REGISTER(portNData) & alertLed);
    return on ? kLEDRed | kLEDGreen : kLEDOff;
}

void EmRegsSzClie::SetPa1Irq(bool asserted, bool restoring) {
    if (restoring) return;
    auto pending = READ_REGISTER(intPendingHi);
    if (asserted) pending |= hwrSZ328IntHiIRQ3;
    else if (!(READ_REGISTER(intControl) & hwrSZ328IntCtlEdge3)) pending &= ~hwrSZ328IntHiIRQ3;
    WRITE_REGISTER(intPendingHi, pending);
    UpdateInterrupts();
}

void EmRegsSzClie::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    EmRegsSZNoScreen::PortDataChanged(port, oldValue, newValue);
    if (port == 'N' && ((oldValue ^ newValue) & 0x07)) {
        if (auto* dsp = EmRegsSonyDSP::Active()) dsp->WriteDacPins(oldValue, newValue);
    }
}
