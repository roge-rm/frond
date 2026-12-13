#include "EmRegsSZLP168.h"

#include "CardImage.h"
#include "EmRegsSZPrv.h"
#include "ExternalStorage.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

#include "EmSPISlaveADS784x.h"

namespace {
    constexpr const int kNumButtonRows = 2;
    constexpr const int kNumButtonCols = 4;

    const uint16 kKeyMap[kNumButtonRows][kNumButtonCols] = {
        {keyBitPageUp, keyBitHard1, keyBitHard2, keyBitPower},
        {keyBitPageDown, keyBitHard3, keyBitHard4, 0}};

    constexpr uint16 kJogUp = 0x1000, kJogDown = 0x2000, kJogPush = 0x4000, kHold = 0x8000;
    constexpr uint8 kJogUpPin = 0x20, kJogDownPin = 0x10, kJogPushPin = 0x04, kHoldPin = 0x80, kCardPin = 0x08;

    constexpr uint8_t hwrPortCKbdRow0 = 0x01;
    constexpr uint8_t hwrPortCKbdRow1 = 0x02;
}  // namespace

EmRegsSZLP168::EmRegsSZLP168() {
    revision = Revision::rev12;
    EnableMmc();
}

EmRegsSZLP168::~EmRegsSZLP168(void) { delete fSPISlaveADC; }

void EmRegsSZLP168::Reset(Bool hardwareReset) {
    const bool hold = Hold();
    EmRegsSZ::Reset(hardwareReset);
    if (hold) fKeyBits |= kHold;
    audioRequestSize = audioResponseNibble = 0;
    audioNibble = 0;
    audioHalf = audioAck = audioNotified = false;
    audio.Reset();
    SetMmcBusConnected(true);
}

bool EmRegsSZLP168::Hold() const { return fKeyBits & kHold; }

void EmRegsSZLP168::SetHold(bool on) {
    if (on == Hold()) return;
    fKeyBits ^= kHold;
    LatchPortGEdge(kHoldPin, on);
}

uint8 EmRegsSZLP168::BidirectionalEdgePins(char port) const {
    return port == 'G' ? kHoldPin | kCardPin : 0;
}

void EmRegsSZLP168::LatchPortGEdge(uint8 pin, bool high) {
    if (high != bool(READ_REGISTER(portGIntPolarity) & pin))
        fPortXEdge['G' - 'D'] |= pin;
    UpdatePortXInterrupts('G');
}

Bool EmRegsSZLP168::GetLineDriverState(EmUARTDeviceType type) {
    return type == kUARTSerial && (READ_REGISTER(uControl) & 0x8000);
}

EmUARTDeviceType EmRegsSZLP168::GetUARTDevice(int uart) {
    return uart == 0 ? kUARTSerial : kUARTNone;
}

uint16 EmRegsSZLP168::ButtonToBits(ButtonEvent::Button button) {
    switch (button) {
        case ButtonEvent::Button::wheelUp: return kJogUp;
        case ButtonEvent::Button::wheelDown: return kJogDown;
        case ButtonEvent::Button::wheelPush: return kJogPush;
        default: return EmRegsSZ::ButtonToBits(button);
    }
}

void EmRegsSZLP168::DispatchButtonEvent(ButtonEvent event) {
    const uint8 old = GetPortInputValue('G');
    EmRegsSZ::DispatchButtonEvent(event);
    fPortXEdge['G' - 'D'] |= old & ~GetPortInputValue('G');
    UpdatePortXInterrupts('G');
}

Bool EmRegsSZLP168::GetLCDScreenOn(void) { return true; }

Bool EmRegsSZLP168::GetLCDBacklightOn(void) { return true; }

uint8 EmRegsSZLP168::GetPortInputValue(int port) {
    switch (port) {
        case 'B': return audioNibble;
        case 'J': return audio.MessagePending() && !audioNotified ? 0 : 0x08;
        case 'F': {
            const auto* image = gExternalStorage.GetImageInSlot(EmHAL::Slot::sdcard);
            return (audioAck ? 0 : 0x80) | (image && !image->IsReadOnly() ? 0x02 : 0);
        }
        case 'G': {
            uint8 value = kJogUpPin | kJogDownPin | kJogPushPin;
            if (!gExternalStorage.IsMounted(EmHAL::Slot::sdcard)) value |= kCardPin;
            if (fKeyBits & kJogUp) value &= ~kJogUpPin;
            if (fKeyBits & kJogDown) value &= ~kJogDownPin;
            if (fKeyBits & kJogPush) value &= ~kJogPushPin;
            if (Hold()) value |= kHoldPin;
            return value;
        }

        default:
            return EmRegsSZ::GetPortInputValue(port);
    }
}

void EmRegsSZLP168::GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) {
    *numRows = kNumButtonRows;
    *numCols = kNumButtonCols;

    memcpy(keyMap, kKeyMap, sizeof(kKeyMap));

    // Determine what row is being asked for.

    UInt8 portJDir = READ_REGISTER(portJDir);
    UInt8 portJData = READ_REGISTER(portJData);

    rows[0] = (portJDir & hwrPortCKbdRow0) != 0 && (portJData & hwrPortCKbdRow0) == 0;
    rows[1] = (portJDir & hwrPortCKbdRow1) != 0 && (portJData & hwrPortCKbdRow1) == 0;
}

uint8 EmRegsSZLP168::GetKeyBits() { return EmRegsSZ::GetKeyBits() << 4; }

bool EmRegsSZLP168::SupportsImageInSlot(EmHAL::Slot slot, uint32 blocks) {
    return slot == EmHAL::Slot::sdcard && blocks >= 65536 && blocks <= 4194304;
}

void EmRegsSZLP168::Mount(EmHAL::Slot slot, CardImage& image) {
    if (slot != EmHAL::Slot::sdcard) return;
    AttachMmc(&image, false);
    LatchPortGEdge(kCardPin, false);
}

void EmRegsSZLP168::Remount(EmHAL::Slot slot, CardImage& image) {
    if (slot == EmHAL::Slot::sdcard) AttachMmc(&image, true);
}

void EmRegsSZLP168::Unmount(EmHAL::Slot slot) {
    if (slot != EmHAL::Slot::sdcard) return;
    audio.CardRemoved();
    AttachMmc(nullptr, false);
    LatchPortGEdge(kCardPin, true);
}

uint16 EmRegsSZLP168::GetADCValueU() {
    if (READ_REGISTER(portGData) & 0x02) {
        return 1024 << 3;
    }

    if (READ_REGISTER(portBData) & 0x20) {
        return 0;
    }

    if (READ_REGISTER(portKData) & 0x02) {
        // setting this to 1024 seems to make the battery reading to "overshoot" the stored
        // value in hwrBatteryLevel, causing delays in PrvAverageBattery
        return 1020 << 3;
    }

    return 0;
}

void EmRegsSZLP168::SetSubBankHandlers() {
    EmRegsSZ::SetSubBankHandlers();
    SetHandler(static_cast<ReadFunction>(&EmRegsSZLP168::StdRead),
               static_cast<WriteFunction>(&EmRegsSZLP168::AudioDirectionWrite), db_addressof(portFDir), 1);
    SetHandler(static_cast<ReadFunction>(&EmRegsSZLP168::StdRead),
               static_cast<WriteFunction>(&EmRegsSZLP168::AudioIrqMaskWrite), db_addressof(portFIntMask), 1);
    SetHandler(static_cast<ReadFunction>(&EmRegsSZLP168::StdRead),
               static_cast<WriteFunction>(&EmRegsSZLP168::AudioIrqStatusWrite), db_addressof(portFIntStatus), 1);
    SetHandler(static_cast<ReadFunction>(&EmRegsSZLP168::StdRead),
               static_cast<WriteFunction>(&EmRegsSZLP168::AudioMessageMaskWrite), db_addressof(portJIntMask), 1);
    SetHandler(static_cast<ReadFunction>(&EmRegsSZLP168::StdRead),
               static_cast<WriteFunction>(&EmRegsSZLP168::AudioMessageStatusWrite), db_addressof(portJIntStatus), 1);
}

void EmRegsSZLP168::AudioDirectionWrite(emuptr address, int size, uint32 value) {
    const uint8 oldValue = READ_REGISTER(portFDir);
    StdWrite(address, size, value);
    const uint8 newValue = READ_REGISTER(portFDir);
    if ((oldValue & ~newValue & READ_REGISTER(portFData) & READ_REGISTER(portFIntMask) & 0x80) &&
        (READ_REGISTER(portGData) & 1)) {
        AudioStrobe();
        audioAck = true;
        fPortXEdge['F' - 'D'] |= 0x80;
    }
    UpdatePortXInterrupts('F');
}

void EmRegsSZLP168::AudioIrqMaskWrite(emuptr address, int size, uint32 value) {
    StdWrite(address, size, value);
    UpdatePortXInterrupts('F');
}

void EmRegsSZLP168::AudioMessageMaskWrite(emuptr address, int size, uint32 value) {
    StdWrite(address, size, value);
    AudioNotify();
}

void EmRegsSZLP168::AudioMessageStatusWrite(emuptr, int, uint32 value) {
    fPortXEdge['J' - 'D'] &= ~value;
    if (value & 0x08) audioNotified = true;
    AudioNotify();
}

void EmRegsSZLP168::AudioIrqStatusWrite(emuptr, int, uint32 value) {
    fPortXEdge['F' - 'D'] &= ~value;
    if (value & 0x80) audioAck = false;
    UpdatePortXInterrupts('F');
}

void EmRegsSZLP168::PortDataChanged(int port, uint8 oldValue, uint8 newValue) {
    EmRegsSZ::PortDataChanged(port, oldValue, newValue);
    if (port == 'B' && ((oldValue ^ newValue) & 0x40))
        SetMmcBusConnected(!AudioOwnsCard());
    if (port == 'N' && (~oldValue & newValue & 1) && (READ_REGISTER(portGData) & 1)) {
        audio.Ready();
        audioNotified = false;
        AudioNotify();
    }
    if (port == 'G' && (oldValue & ~newValue & 1)) {
        audioRequestSize = audioResponseNibble = 0;
        audioHalf = audioAck = audioNotified = false;
        audio.Reset();
        AudioNotify();
    }
}

void EmRegsSZLP168::AudioStrobe() {
    if ((READ_REGISTER(portBDir) & 0xf) != 0xf) {
        audioNibble = audio.ResponseNibble(audioResponseNibble);
        if (audioResponseNibble < audio.ResponseSize() * 2) ++audioResponseNibble;
        return;
    }

    const uint8 nibble = READ_REGISTER(portBData) & 0xf;
    if (audioRequestSize >= audioRequest.size()) {
        audioRequestSize = 0;
        audioHalf = false;
    }
    if (audioHalf) {
        audioRequest[audioRequestSize++] |= nibble << 4;
        if (audioRequestSize >= 3 && audioRequestSize == audioRequest[1]) {
            if (uint8(audioRequest[1] ^ audioRequest[2]) == 0xff) AudioCommand();
            audioRequestSize = 0;
        }
    } else {
        audioRequest[audioRequestSize] = nibble;
    }
    audioHalf = !audioHalf;
}

void EmRegsSZLP168::AudioCommand() {
    if (audioRequest[0] == 0x21 || !audio.MessagePending()) audioNotified = false;
    audioResponseNibble = 0;
    audio.Command(audioRequest.data(), audioRequestSize, AudioCard());
    AudioNotify();
}

// PB6 selects the MMC bus. Stock also switches PR0–PR5 to GPIO before lowering PB6.
bool EmRegsSZLP168::AudioOwnsCard() {
    return !(READ_REGISTER(portBData) & 0x40) && (READ_REGISTER(portBDir) & 0x40);
}

CardImage* EmRegsSZLP168::AudioCard() {
    if (!AudioOwnsCard()) return nullptr;
    return gExternalStorage.IsMounted(EmHAL::Slot::sdcard)
               ? gExternalStorage.GetImageInSlot(EmHAL::Slot::sdcard)
               : nullptr;
}

void EmRegsSZLP168::AudioNotify() { UpdatePortXInterrupts('J'); }

void EmRegsSZLP168::Capture(uint32 cycles, uint32 clock, const std::function<int16_t(unsigned)>& pull) {
    const bool pending = audio.MessagePending();
    audio.Capture(cycles, clock, pull);
    if (!pending && audio.MessagePending()) {
        audioNotified = false;
        AudioNotify();
    }
}

void EmRegsSZLP168::Mix(std::vector<int16_t>& samples, unsigned outputRate) {
    const bool pending = audio.MessagePending();
    audio.Mix(samples, outputRate, AudioCard());
    if (!pending && audio.MessagePending()) {
        audioNotified = false;
        AudioNotify();
    }
}

template <typename State>
void EmRegsSZLP168::SaveAudio(State& state) {
    auto* chunk = state.GetChunk(ChunkType::p168AudioBus);
    if (!chunk) return;
    chunk->Put32(1);
    chunk->Put32(audioRequestSize);
    chunk->Put32(audioResponseNibble);
    chunk->Put8(audioNibble);
    chunk->PutBool(audioHalf);
    chunk->PutBool(audioAck);
    chunk->PutBool(audioNotified);
    chunk->PutBuffer(audioRequest.data(), audioRequest.size());
    audio.Save(state);
}

void EmRegsSZLP168::Save(Savestate<ChunkType>& state) {
    EmRegsSZ::Save(state);
    SaveAudio(state);
}

void EmRegsSZLP168::Save(SavestateProbe<ChunkType>& state) {
    EmRegsSZ::Save(state);
    SaveAudio(state);
}

void EmRegsSZLP168::Load(SavestateLoader<ChunkType>& state) {
    EmRegsSZ::Load(state);
    SetMmcBusConnected(!AudioOwnsCard());
    audio.Load(state);
    if (state.HasChunk(ChunkType::p168AudioBus) != state.HasChunk(ChunkType::p168Audio)) state.NotifyError();
    if (!state.HasChunk(ChunkType::p168AudioBus)) {
        audioRequestSize = audioResponseNibble = audioNibble = 0;
        audioHalf = audioAck = audioNotified = false;
        return;
    }
    auto* chunk = state.GetChunk(ChunkType::p168AudioBus, 1, "P168 audio GPIO");
    if (!chunk) return;
    audioRequestSize = chunk->Get32();
    audioResponseNibble = chunk->Get32();
    audioNibble = chunk->Get8();
    audioHalf = chunk->GetBool();
    audioAck = chunk->GetBool();
    audioNotified = chunk->GetBool();
    chunk->GetBuffer(audioRequest.data(), audioRequest.size());
    if (!chunk->IsAtEnd() || audioRequestSize >= audioRequest.size() ||
        audioResponseNibble > audio.ResponseSize() * 2 || audioNibble > 15) state.NotifyError();
}
