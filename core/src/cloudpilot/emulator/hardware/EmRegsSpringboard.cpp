#include "EmRegsSpringboard.h"

#include <algorithm>
#include <utility>

namespace {
constexpr char flashName[] = "HsFlashModule";
constexpr char innoPakName[] = "IG_Barbie_1";
constexpr unsigned innoPakFlashSize = 2u << 20;
constexpr unsigned innoPakMotorOff = 4;
constexpr unsigned innoPakMotorOn = 6;
constexpr char modemName[] = "SpringPort Modem GlobalACCESS";
constexpr char cameraName[] = "IDEOEyemodule2Card";
constexpr char miniJamName[] = "IG_MiniJam_1";
constexpr char phoneName[] = "Frond VisorPhone";
constexpr char wirelessName[] = "Frond SpringPort Wireless";
constexpr unsigned networkCardSize = 128u << 10;
constexpr unsigned networkRegister = 0x200;
constexpr unsigned networkRegisterSize = 8;
constexpr char gpsName[] = "MglnGPSCompMod";
constexpr unsigned gpsUart = 0x2007f0;
constexpr emuptr gpsIrqAck = 0x29c00000;
constexpr unsigned uartStart = 0x200;
constexpr unsigned uartEnd = uartStart + 16;
constexpr unsigned modemWake = 0x280;
constexpr unsigned modemControl = 0x800;
}

#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

bool EmRegsSpringboard::AttachImage(const std::vector<uint8>& image, bool replace) {
    if (inserted || HasCard() != replace || image.size() < 0x74 || image.size() > FlashSize ||
        (image.size() & 1) || image[8] != 0xfe || image[9] != 0xed ||
        image[10] != 0xbe || image[11] != 0xef ||
        (!std::equal(std::begin(miniJamName), std::end(miniJamName), image.begin() + 0x10) &&
         !std::equal(std::begin(cameraName), std::end(cameraName), image.begin() + 0x10) &&
         !std::equal(std::begin(innoPakName), std::end(innoPakName), image.begin() + 0x10) &&
         !std::equal(std::begin(flashName), std::end(flashName), image.begin() + 0x10) &&
         !std::equal(std::begin(modemName), std::end(modemName), image.begin() + 0x10) &&
         !std::equal(std::begin(phoneName), std::end(phoneName), image.begin() + 0x10) &&
         !std::equal(std::begin(wirelessName), std::end(wirelessName), image.begin() + 0x10) &&
         !std::equal(std::begin(gpsName), std::end(gpsName), image.begin() + 0x10))) return false;
    const auto named = [&image](const char* name, unsigned size) {
        return std::equal(name, name + size, image.begin() + 0x10);
    };
    if ((named(innoPakName, sizeof innoPakName) && image.size() > innoPakFlashSize) ||
        ((named(phoneName, sizeof phoneName) || named(wirelessName, sizeof wirelessName)) &&
         image.size() != networkCardSize)) return false;
    words.assign(FlashSize / 2, 0xffff);
    for (unsigned i = 0; i < image.size(); i += 2)
        words[i / 2] = (uint16(image[i]) << 8) | image[i + 1];
    IdentifyCard();
    SetInserted(true);
    return true;
}

std::vector<uint8> EmRegsSpringboard::ExportFlash() const {
    std::vector<uint8> image(CardCapacity());
    for (unsigned i = 0; i < image.size() / 2; ++i) {
        image[2 * i] = words[i] >> 8;
        image[2 * i + 1] = words[i];
    }
    return image;
}

void EmRegsSpringboard::SetInserted(bool value) {
    if (value == inserted || (value && !HasCard())) return;
    if (onPinsChanging) onPinsChanging();
    inserted = value;
    if (!inserted && gps) gps->SetHostFix({});
    irq = false;
    ResetCard();
    if (onPinsChanged) onPinsChanged();
}

void EmRegsSpringboard::SetIrq(bool asserted) {
    if (irq == asserted) return;
    if (onPinsChanging) onPinsChanging();
    irq = asserted;
    if (onPinsChanged) onPinsChanged();
}

void EmRegsSpringboard::SetReset(bool asserted) {
    if (reset == asserted) return;
    if (onPinsChanging) onPinsChanging();
    reset = asserted;
    if (reset) {
        irq = false;
        ResetCard();
    }
    if (onPinsChanged) onPinsChanged();
}

void EmRegsSpringboard::SetLowBattery(bool asserted) {
    if (lowBattery == asserted) return;
    if (onPinsChanging) onPinsChanging();
    lowBattery = asserted;
    if (asserted) {
        irq = false;
        ResetCard();
    }
    if (onPinsChanged) onPinsChanged();
}

void EmRegsSpringboard::SetBankHandlers(EmAddressBank& handlers) {
    bank = handlers;
    bank.busTag = 1;
    SetBusWait(busWait);
    EmRegs::SetBankHandlers(bank);
}

void EmRegsSpringboard::SetBusWait(EmBusWait wait) {
    busWait = wait;
    bank.waitByte = wait.byte;
    bank.waitWord = wait.word;
}

void EmRegsSpringboard::ResetCard() {
    innoPakMotor = false;
    if (modem) modem->Reset();
    if (network) network->Reset();
    if (gps) gps->Reset();
    if (camera) camera->Reset();
    if (miniJam) miniJam->Reset();
    for (auto& chip : chips) chip.state = Am29Lv160::State::array;
}

void EmRegsSpringboard::Reset(Bool hardwareReset) {
    if (hardwareReset) {
        irq = reset = false;
        ResetCard();
    }
}

EmRegsSpringboard::CardParts EmRegsSpringboard::IdentifyWords(const std::vector<uint16>& image) const {
    CardParts parts;
    const auto matches = [&image](const char* name, unsigned size) {
        if (image.size() * 2 < 0x10 + size) return false;
        for (unsigned i = 0; i < size; ++i) {
            const unsigned offset = i + 0x10;
            const uint8 byte = image[offset / 2] >> ((offset & 1) ? 0 : 8);
            if (byte != name[i]) return false;
        }
        return true;
    };
    parts.innoPak = matches(innoPakName, sizeof innoPakName);
    if (matches(miniJamName, sizeof miniJamName)) parts.miniJam = std::make_unique<SpringboardMiniJam>();
    if (matches(phoneName, sizeof phoneName))
        parts.network = std::make_unique<SpringboardNetwork>(SpringboardNetwork::Kind::phone);
    if (matches(wirelessName, sizeof wirelessName))
        parts.network = std::make_unique<SpringboardNetwork>(SpringboardNetwork::Kind::wireless);
    if (matches(modemName, sizeof modemName)) parts.modem = std::make_unique<SpringPortModem>();
    if (matches(gpsName, sizeof gpsName)) parts.gps = std::make_unique<SpringboardGps>();
    if (matches(cameraName, sizeof cameraName)) {
        parts.camera = std::make_unique<SpringboardCamera>();
        parts.camera->SetSource(capture, encode);
    }
    return parts;
}

void EmRegsSpringboard::ApplyParts(CardParts parts) {
    modem = std::move(parts.modem);
    network = std::move(parts.network);
    gps = std::move(parts.gps);
    camera = std::move(parts.camera);
    miniJam = std::move(parts.miniJam);
    innoPak = parts.innoPak;
    innoPakMotor = false;
}

void EmRegsSpringboard::IdentifyCard() { ApplyParts(IdentifyWords(words)); }

void EmRegsSpringboard::SetCameraSource(SpringboardCamera::Capture source, SpringboardCamera::Encode jpeg) {
    capture = std::move(source);
    encode = std::move(jpeg);
    if (camera) camera->SetSource(capture, encode);
}

unsigned EmRegsSpringboard::InnoPakOffset(emuptr address) const {
    if (!innoPak || !CardDetected() || reset) return MaxSelectSize;
    const unsigned size = selectSize ? selectSize() : MaxSelectSize;
    return address - Base - size;
}

unsigned EmRegsSpringboard::MiniJamOffset(emuptr address) const {
    if (!MiniJam()) return MaxSelectSize;
    const unsigned size = selectSize ? selectSize() : MaxSelectSize;
    return address - Base - size;
}

unsigned EmRegsSpringboard::CameraOffset(emuptr address) const {
    if (!Camera()) return MaxSelectSize;
    const unsigned size = selectSize ? selectSize() : MaxSelectSize;
    return address - Base - size;
}

unsigned EmRegsSpringboard::GpsOffset(emuptr address) const {
    if (!gps || !CardDetected() || reset) return MaxSelectSize;
    const unsigned size = selectSize ? selectSize() : MaxSelectSize;
    return address - Base - size - gpsUart;
}

unsigned EmRegsSpringboard::ModemOffset(emuptr address) const {
    if (!modem || !CardDetected() || reset) return MaxSelectSize;
    const unsigned size = selectSize ? selectSize() : MaxSelectSize;
    return address - Base - size;
}

unsigned EmRegsSpringboard::NetworkOffset(emuptr address) const {
    if (!network || !CardDetected() || reset) return MaxSelectSize;
    const unsigned size = selectSize ? selectSize() : MaxSelectSize;
    return address - Base - size - networkRegister;
}

void EmRegsSpringboard::UpdateModemIrq() {
    SetIrq(modem->Irq());
}

void EmRegsSpringboard::Service(uint64_t now) {
    if (!CardDetected() || reset) return;
    if (modem) {
        modem->Service(now);
        UpdateModemIrq();
    } else if (network) {
        network->Service(now);
    } else if (gps) {
        gps->Service(now);
        SetIrq(gps->Irq());
    }
}

unsigned EmRegsSpringboard::CardCapacity() const {
    return network ? networkCardSize : innoPak ? innoPakFlashSize : 2 * words.size();
}

int EmRegsSpringboard::ValidAddress(emuptr address, uint32 size) {
    // Only CS0 is directly mapped. Card registers are accessed separately.
    const unsigned capacity = CardCapacity();
    const unsigned limit = selectSize ? std::min(selectSize(), capacity) : capacity;
    const unsigned offset = address - Base;
    return CardDetected() && !reset && size && offset < limit && size <= limit - offset;
}

uint8* EmRegsSpringboard::GetRealAddress(emuptr address) {
    return ValidAddress(address, 1) ? reinterpret_cast<uint8*>(words.data()) + (address - Base) : nullptr;
}

uint32 EmRegsSpringboard::GetByte(emuptr address) {
    const auto miniJamOffset = MiniJamOffset(address);
    if (SpringboardMiniJam::IsRegister(miniJamOffset)) return miniJam->Read(miniJamOffset);
    const unsigned gpsOffset = GpsOffset(address);
    if (gpsOffset < 16) {
        if (gpsOffset & 1) return 0xff;
        const auto byte = gps->Read(gpsOffset / 2);
        SetIrq(gps->Irq());
        return byte;
    }
    const unsigned offset = ModemOffset(address);
    if (offset >= uartStart && offset < uartEnd) {
        if (offset & 1) return 0xff;
        const auto value = modem->Read((offset - uartStart) / 2);
        UpdateModemIrq();
        return value;
    }
    if (offset == modemControl) return 0;
    if (offset == modemControl + 1) return 1;  // Battery good.
    if (offset == modemWake) {
        modem->Power(true);
        return 0;
    }
    return (GetWord(address & ~1u) >> ((address & 1) ? 0 : 8)) & 0xff;
}

uint32 EmRegsSpringboard::GetWord(emuptr address) {
    const auto networkOffset = NetworkOffset(address);
    if (networkOffset < networkRegisterSize) return network->ReadRegister(networkOffset);
    const auto miniJamOffset = MiniJamOffset(address);
    if (SpringboardMiniJam::IsRegister(miniJamOffset)) {
        const auto high = miniJam->Read(miniJamOffset);
        return (high << 8) | miniJam->Read(miniJamOffset + 1);
    }
    const unsigned cameraOffset = CameraOffset(address);
    if (cameraOffset < 16) return camera->Read(cameraOffset);
    const unsigned control = ModemOffset(address);
    if (GpsOffset(address) < 16 || (control >= uartStart && control < uartEnd) || control == modemWake || control == modemControl) {
        const auto high = GetByte(address);
        return (high << 8) | GetByte(address + 1);
    }
    if (!ValidAddress(address, 2)) return 0xffff;
    const unsigned offset = address - Base;
    const auto& chip = chips[offset / Am29Lv160::kSize];
    uint16 value;
    if (chip.ReadSpecial(offset % Am29Lv160::kSize, value)) return value;
    return words[offset / 2];
}

uint32 EmRegsSpringboard::GetLong(emuptr address) {
    const auto high = GetWord(address);
    return (high << 16) | GetWord(address + 2);
}

void EmRegsSpringboard::SetByte(emuptr address, uint32 value) {
    if (NetworkOffset(address) < networkRegisterSize) return;
    const auto motorRegister = InnoPakOffset(address & ~1u);
    if (motorRegister == innoPakMotorOn || motorRegister == innoPakMotorOff) return;
    const auto miniJamOffset = MiniJamOffset(address);
    if (SpringboardMiniJam::IsRegister(miniJamOffset)) { miniJam->Write(miniJamOffset, value); return; }
    const unsigned gpsOffset = GpsOffset(address);
    if (gpsOffset < 16) {
        if (!(gpsOffset & 1)) gps->Write(gpsOffset / 2, value);
        SetIrq(gps->Irq());
        return;
    }
    if (gps && address == gpsIrqAck && value == 2) {
        SetIrq(false);
        return;
    }
    const unsigned offset = ModemOffset(address);
    if (offset >= uartStart && offset < uartEnd) {
        if (!(offset & 1)) modem->Write((offset - uartStart) / 2, value);
        UpdateModemIrq();
        return;
    }
    SetWord(address & ~1u, (address & 1) ? 0xff00 | (value & 0xff) : (value << 8) | 0xff);
}

void EmRegsSpringboard::SetWord(emuptr address, uint32 value) {
    const auto networkOffset = NetworkOffset(address);
    if (networkOffset < networkRegisterSize) {
        network->WriteRegister(networkOffset, value);
        return;
    }
    const auto motorRegister = InnoPakOffset(address);
    // Stock IP Library writes a word to one of two motor strobes on CS1.
    if (motorRegister == innoPakMotorOn || motorRegister == innoPakMotorOff) {
        innoPakMotor = motorRegister == innoPakMotorOn;
        return;
    }
    const auto miniJamOffset = MiniJamOffset(address);
    if (SpringboardMiniJam::IsRegister(miniJamOffset)) { miniJam->Write(miniJamOffset, value >> 8); return; }
    const unsigned cameraOffset = CameraOffset(address);
    if (cameraOffset < 16) { camera->Write(cameraOffset, value); return; }
    const unsigned control = ModemOffset(address);
    if (GpsOffset(address) < 16 || (control >= uartStart && control < uartEnd)) {
        SetByte(address, value >> 8);
        return;
    }
    if (control == modemControl) {
        modem->Power(!(value & 0x8000));
        UpdateModemIrq();
        return;
    }
    if (!ValidAddress(address, 2)) return;
    const unsigned offset = address - Base;
    const unsigned chip = offset / Am29Lv160::kSize;
    chips[chip].Write(offset % Am29Lv160::kSize, value, words.data() + chip * (Am29Lv160::kSize / 2));
}

void EmRegsSpringboard::SetLong(emuptr address, uint32 value) {
    SetWord(address, value >> 16);
    SetWord(address + 2, value);
}

template <typename T>
void EmRegsSpringboard::SaveCard(T& state) {
    if (!HasCard()) return;
    auto* chunk = state.GetChunk(ChunkType::springboard);
    if (!chunk) return;
    chunk->Put32(network ? 7 : innoPak ? 6 : miniJam ? 5 : camera ? 4 : gps ? 3 : modem ? 2 : 1);
    chunk->Put32(inserted | (irq << 1) | (reset << 2));
    for (auto& chip : chips) {
        chunk->Put32(static_cast<unsigned>(chip.state));
        chunk->Put32(chip.errorData);
    }
    chunk->PutBuffer16(words.data(), words.size());
    if (modem) modem->Save(*chunk);
    if (network) network->Save(*chunk);
    if (gps) gps->Save(*chunk);
    if (camera) camera->Save(*chunk);
    if (miniJam) miniJam->Save(*chunk);
    if (innoPak) chunk->Put32(innoPakMotor);
}

void EmRegsSpringboard::Save(Savestate<ChunkType>& state) { SaveCard(state); }
void EmRegsSpringboard::Save(SavestateProbe<ChunkType>& state) { SaveCard(state); }

void EmRegsSpringboard::Load(SavestateLoader<ChunkType>& state) {
    if (!state.HasChunk(ChunkType::springboard)) {
        words.clear();
        modem.reset();
        network.reset();
        gps.reset();
        camera.reset();
        miniJam.reset();
        innoPak = innoPakMotor = false;
        chips = {};
        inserted = irq = reset = false;
        return;
    }
    auto* chunk = state.GetChunk(ChunkType::springboard);
    const auto version = chunk->Get32();
    const auto flags = chunk->Get32();
    if ((version < 1 || version > 7) || flags > 7) {
        state.NotifyError();
        return;
    }
    auto loadedChips = chips;
    for (auto& chip : loadedChips) {
        const auto mode = chunk->Get32();
        const auto data = chunk->Get32();
        if (mode > static_cast<unsigned>(Am29Lv160::State::bypassError) || data > 0xffff) {
            state.NotifyError();
            return;
        }
        chip.state = static_cast<Am29Lv160::State>(mode);
        chip.errorData = data;
    }
    std::vector<uint16> loaded(FlashSize / 2);
    chunk->GetBuffer16(loaded.data(), loaded.size());
    // Load into a new card and keep the current one if anything in the chunk is wrong.
    auto parts = IdentifyWords(loaded);
    if (parts.modem && version == 2) parts.modem->Load(*chunk);
    if ((version == 5 && (!parts.miniJam || !parts.miniJam->Load(*chunk))) ||
        (version != 5 && parts.miniJam)) {
        state.NotifyError();
        return;
    }
    if ((version == 4 && (!parts.camera || !parts.camera->Load(*chunk))) ||
        (version != 4 && parts.camera)) {
        state.NotifyError();
        return;
    }
    const auto savedMotor = version == 6 ? chunk->Get32() : 0;
    if ((version == 7) != bool(parts.network) ||
        (parts.network && !parts.network->Load(*chunk, (flags & 1) && !(flags & 4))) ||
        (version == 6) != parts.innoPak || savedMotor > 1 ||
        (savedMotor && (!(flags & 1) || (flags & 4))) ||
        (version == 3 && (!parts.gps || !parts.gps->Load(*chunk))) ||
        !chunk->IsAtEnd() || (!parts.modem && version == 2)) {
        state.NotifyError();
        return;
    }
    words.swap(loaded);
    ApplyParts(std::move(parts));
    chips = loadedChips;
    inserted = flags & 1;
    irq = modem ? modem->Irq() : bool(flags & 2);
    reset = flags & 4;
    innoPakMotor = savedMotor;
}
