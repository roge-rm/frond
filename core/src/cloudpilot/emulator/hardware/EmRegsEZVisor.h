/* -*- mode: C++; tab-width: 4 -*- */
/* ===================================================================== *\
        Copyright (c) 2000-2001 Palm, Inc. or its subsidiaries.
        All rights reserved.

        This file is part of the Palm OS Emulator.

        This program is free software; you can redistribute it and/or modify
        it under the terms of the GNU General Public License as published by
        the Free Software Foundation; either version 2 of the License, or
        (at your option) any later version.
\* ===================================================================== */

#ifndef EmRegsEZVisor_h
#define EmRegsEZVisor_h

#include "EmRegsEZ.h"

class EmRegsSpringboard;

class EmRegsEZVisor : public EmRegsEZ {
   public:
    EmRegsEZVisor();
    ~EmRegsEZVisor() override;

    Bool GetLineDriverState(EmUARTDeviceType type) override;
    void Initialize() override;
    void BindSpringboard(EmRegsSpringboard& slot);
    void SetUsbCradle(bool attached);
    void SetSerialCradle(bool attached) { serialAttached = attached; }
    void SetUsbIrq3Line(bool asserted);
    Bool GetLCDScreenOn() override;
    Bool GetLCDBacklightOn() override;
    Bool GetVibrateOn() override;
    uint8 GetPortInputValue(int port) override;
    uint8 GetPortInternalValue(int port) override;
    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override;
    void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) override;

   protected:
    EmSPISlave* GetSPISlave() override;
   private:
    void SetExpansionBusWait(EmBusWait wait) override;
    EmRegsSpringboard* springboard{nullptr};
    uint8 oldSpringboardPins{0};
    void UpdateSpringboardPins();
    bool usbAttached{false}, serialAttached{false}, usbIrqAsserted{false};
};

#endif
