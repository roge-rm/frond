#ifndef EM_REGS_SZ_CLIE_H
#define EM_REGS_SZ_CLIE_H

#include "EmRegsSZ.h"

class EmRegsSzClie : public EmRegsSZNoScreen {
   public:
    void Reset(Bool hardwareReset) override;
    void DispatchButtonEvent(ButtonEvent event) override;
    uint16 GetLEDState() override;
    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override;
    bool Hold() const;
    void SetHold(bool on);
    void SetPa1Irq(bool asserted, bool restoring);

   protected:
    static constexpr uint16 kJogPush = 0x0400;
    static constexpr uint16 kJogBack = 0x0800;
    uint16 ButtonToBits(ButtonEvent::Button button) override;
    uint8 PortPInputs() const;

   private:
    static constexpr uint16 kJogUp = 0x1000;
    static constexpr uint16 kHold = 0x8000;
};

#endif
