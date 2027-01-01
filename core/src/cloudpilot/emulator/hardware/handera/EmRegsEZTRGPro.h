#pragma once

#include "HardwareLab.h"
#include "EmTRGModemSocket.h"
#include "CardImage.h"
#include "EmHandEraCFBus.h"
#include "EmRegsEZPalmV.h"
#include "EmSPISlave.h"
#include "EmTRGCF.h"
#include "savestate/ChunkType.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"
#include "ExternalStorage.h"

class EmRegsEZTRGPro : public EmRegsEZPalmV {
   public:
    void Reset(Bool hardwareReset) override {
        EmRegsEZPalmV::Reset(hardwareReset);
        shifted = 0;
        SetLatch(0);
    }

    void Save(Savestate<ChunkType>& state) override {
        EmRegsEZPalmV::Save(state);
        SaveLatch(state);
    }

    void Save(SavestateProbe<ChunkType>& state) override {
        EmRegsEZPalmV::Save(state);
        SaveLatch(state);
    }

    void Load(SavestateLoader<ChunkType>& state) override {
        EmRegsEZPalmV::Load(state);
        if (auto* chunk = state.GetChunk(ChunkType::regsTrgLatch)) {
            if (chunk->Get32() != 1) {
                state.NotifyError();
                return;
            }
            SetLatch(chunk->Get8());
            shifted = chunk->Get8();
        }
    }

    Bool GetLCDBacklightOn() override { return (latch & 0x10) != 0; }

    void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) override {
        EmRegsEZPalmV::GetKeyInfo(numRows, numCols, keyMap, rows);
        keyMap[9] = keyBitHard1;
        for (int row = 0; row < *numRows; ++row) rows[row] = !(latch & (1 << row));
    }

    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override {
        EmRegsEZPalmV::PortDataChanged(port, oldValue, newValue);
        // The stock driver clocks eight bits into the output latch, then strobes PG3.
        if (port == 'G' && !(oldValue & 8) && (newValue & 8)) SetLatch(shifted);
    }

    CFBusManager* CardBus() { return &cfBus; }
    void SetCardController(EmRegsCFMemCard* controller) { cfController = controller; }

    void Initialize() override {
        EmRegsEZPalmV::Initialize();
        frondCF::Socket::lineChanged = [this](bool low) { UpdateIRQ3(low ? 0x40 : 0); };
    }

    void Dispose() override {
        frondCF::Socket::lineChanged = {};
        EmRegsEZPalmV::Dispose();
    }

    uint8 GetPortInputValue(int port) override {
        const uint8 pins = EmRegsEZPalmV::GetPortInputValue(port);
        auto* modem = frondCF::Socket::active;
        if (port == 'D' && modem) return modem->Interrupt() ? pins & ~0x40 : pins | 0x40;
        const bool present = (cfBus.bEnabled || modem) && frondLab::Current().cardOnline;
        if (port == 'D' && present && frondLab::Current().cardPower) return pins | 0x40;
        // PB3 is active low when the card is present.
        return port == 'B' ? (pins & ~0x08) | (present ? 0 : 0x08) : pins;
    }

    bool SupportsImageInSlot(EmHAL::Slot slot, uint32 blocks) override {
        return !frondCF::Socket::active && slot == EmHAL::Slot::sdcard && blocks >= 65536 && blocks <= 1048576;
    }

    void Mount(EmHAL::Slot slot, CardImage& image) override {
        if (slot == EmHAL::Slot::sdcard) {
            cfController->Reset(false);
            cfBus.bEnabled = image.GetProtocol() == CardImage::Protocol::pcCard;
        } else if (GetNextHandler()) {
            GetNextHandler()->Mount(slot, image);
        }
    }

    void Remount(EmHAL::Slot slot, CardImage& image) override {
        if (slot == EmHAL::Slot::sdcard)
            cfBus.bEnabled = image.GetProtocol() == CardImage::Protocol::pcCard;
        else if (GetNextHandler())
            GetNextHandler()->Remount(slot, image);
    }

    void Unmount(EmHAL::Slot slot) override {
        if (slot == EmHAL::Slot::sdcard) {
            cfBus.bEnabled = false;
            cfController->Reset(false);
        } else if (GetNextHandler()) {
            GetNextHandler()->Unmount(slot);
        }
    }

   protected:
    EmSPISlave* GetSPISlave() override { return &spi; }

   private:
    void SetLatch(uint8 value) {
        latch = value;
        cfBus.Width = (latch & 0x80) ? kCFBusWidth8 : kCFBusWidth16;
        cfBus.bSwapped = !(latch & 0x08);
    }

    template<typename State>
    void SaveLatch(State& state) {
        auto* chunk = state.GetChunk(ChunkType::regsTrgLatch);
        chunk->Put32(1);
        chunk->Put8(latch);
        chunk->Put8(shifted);
    }

    class Spi : public EmSPISlave {
       public:
        explicit Spi(EmRegsEZTRGPro& board) : board(board) {}

        uint16 DoExchange(uint16 control, uint16 data) override {
            if ((control & 0x0f) == 7) board.shifted = uint8(data);
            auto* adc = board.EmRegsEZPalmV::GetSPISlave();
            return adc ? adc->DoExchange(control, data) : 0;
        }

       private:
        EmRegsEZTRGPro& board;
    };

    uint8 latch{}, shifted{};
    Spi spi{*this};
    CFBusManager cfBus{false, kCFBusWidth16, false};
    EmRegsCFMemCard* cfController{};
};
