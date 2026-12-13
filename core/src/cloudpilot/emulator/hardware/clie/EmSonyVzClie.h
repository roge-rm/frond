#ifndef _EM_SONY_VZ_CLIE_H_
#define _EM_SONY_VZ_CLIE_H_

#include "EmRegsPrv.h"
#include "EmSonyXZWithSlot.h"

template <class VZ>
class EmSonyVzClie : public EmSonyXzWithSlot<VZ> {
    using Base = EmSonyXzWithSlot<VZ>;

   public:
    explicit EmSonyVzClie(EmRegsMB86189& stick) : Base(stick) {}

    void SetUsbCradle(bool attached) {
        usbCradle = attached;
        UpdateDockLevel();
    }

    void SetSerialCable(bool attached, bool modemAttached) {
        serialCable = attached;
        modemCable = modemAttached;
        UpdateDockLevel();
    }

    void SetPa1Irq(bool asserted, bool restoring) {
        const auto oldPins = this->GetPortInternalValue('D');
        pa1Irq = asserted;
        if (!restoring && ((oldPins ^ this->GetPortInternalValue('D')) & 0x40))
            this->UpdateIRQ3(oldPins);
    }

    EmUARTDeviceType GetUARTDevice(int uart) override {
        if (uart != 0) return kUARTNone;
        return (_get_reg(&this->f68VZ328Regs.portGData) & 0x10) ? kUARTSerial : kUARTIR;
    }

    Bool GetLineDriverState(EmUARTDeviceType type) override {
        return type != kUARTNone && type == GetUARTDevice(0);
    }

    uint8 GetPortInputValue(int port) override {
        const auto value = Base::GetPortInputValue(port);
        if (port != 'G') return value;
        // JogSys reads PG1 to decide which way the wheel turned.
        return jogUp ? value | 0x02 : value & ~0x02;
    }

    void DispatchButtonEvent(ButtonEvent event) override {
        const auto button = event.GetButton();
        if (button != ButtonEvent::Button::wheelUp && button != ButtonEvent::Button::wheelDown) {
            Base::DispatchButtonEvent(event);
            return;
        }
        if (event.GetType() != ButtonEvent::Type::press) return;

        jogUp = button == ButtonEvent::Button::wheelUp;
        auto* pending = &this->f68VZ328Regs.intPendingHi;
        _put_reg(pending, uint16(_get_reg(pending) | hwrVZ328IntHiIRQ2));
        this->UpdateInterrupts();
    }

   protected:
    static constexpr uint16 jogPush = 0x0400;
    static constexpr uint16 jogBack = 0x0800;

    uint16 ButtonToBits(ButtonEvent::Button button) override {
        switch (button) {
            case ButtonEvent::Button::wheelPush: return jogPush;
            case ButtonEvent::Button::back: return jogBack;
            default: return Base::ButtonToBits(button);
        }
    }

    bool OtherIrq3Asserted() const override { return pa1Irq; }
    virtual void UpdateDockLevel() {}

    bool usbCradle{false};
    bool serialCable{false};
    bool modemCable{false};

   private:
    bool pa1Irq{false};
    bool jogUp{false};
};

#endif  // _EM_SONY_VZ_CLIE_H_
