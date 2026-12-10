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

#ifndef EmRegsVZVisor_h
#define EmRegsVZVisor_h

#include <array>

#include "EmRegsVZ.h"

class EmRegsSpringboard;

class EmRegsVZVisor : public EmRegsVZ {
   public:
    enum class Board { platinum, edge, prism, duplo2 };

    explicit EmRegsVZVisor(Board board);
    ~EmRegsVZVisor() override;

    Bool GetLineDriverState(EmUARTDeviceType type) override;
    void Initialize() override;
    void BindSpringboard(EmRegsSpringboard& slot);
    void SetUsbCradle(bool attached);
    void SetSerialCradle(bool attached) { serialAttached = attached; }
    EmUARTDeviceType GetUARTDevice(int uartNum) override;
    void Reset(Bool hardwareReset) override;
    void Save(Savestate<ChunkType>&) override;
    void Save(SavestateProbe<ChunkType>&) override;
    void Load(SavestateLoader<ChunkType>&) override;

    Bool GetLCDScreenOn() override;
    Bool GetLCDBacklightOn() override;
    Bool GetVibrateOn() override;
    Bool GetLCDHasFrame() override;
    bool CopyLCDFrame(Frame& frame, bool fullRefresh) override;
    uint16 GetLCD2bitMapping() override;
    uint16 GetLEDState() override;

    uint8 GetPortInputValue(int port) override;
    uint8 GetPortInternalValue(int port) override;
    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override;
    void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) override;

   protected:
    EmSPISlave* GetSPI2Slave() override;
    bool HandspringBoard() const override { return true; }

   private:
    void SetExpansionBusWait(EmBusWait wait) override;
    EmRegsSpringboard* springboard{nullptr};
    uint8 oldSpringboardPins{0};
    void UpdateSpringboardPins();
    bool usbAttached{false}, serialAttached{false};
    void ResetEepromBus();
    void ClockEeprom(bool bit);
    template <typename T> void SaveEeprom(T& state);

    const Board board;
    std::array<uint16, 64> eeprom;
    uint16 eepromCommand{0}, eepromWord{0};
    unsigned eepromBits{0}, eepromAddress{0};
    bool eepromOutput{true}, eepromWritable{false};
};

#endif
