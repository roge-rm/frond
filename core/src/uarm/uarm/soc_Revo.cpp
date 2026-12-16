#include "soc_Revo.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

#include "audio_queue.h"

#include "device_configuration.h"
#include "psion_5mx_board.h"
#include "psion5_board.h"
#include "psion7_board.h"
#include "psion7_keys.h"
#include "netpad_board.h"
#include "osaris_board.h"
#include "geofox_board.h"

namespace {
// Each machine run covers up to sliceNs of guest time, so input lands within a millisecond of it.
constexpr uint64_t sliceNs = 1000000;
// Run stops after this much host time even short of the guest time asked for, so the app keeps up.
constexpr auto runHostLimit = std::chrono::milliseconds(12);

constexpr unsigned netPadPowerColumn = 8;

uint32_t abgr(uint8_t grey) { return 0xff000000u | uint32_t(grey) << 16 | uint32_t(grey) << 8 | grey; }
uint32_t litLcd(uint8_t grey) {
    return 0xff000000u | uint32_t(grey * 199 / 255) << 16 | uint32_t(grey) << 8 | uint32_t(grey * 168 / 255);
}

uint32_t abgr565(uint16_t rgb) {
    return 0xff000000u | (rgb >> 11) * 255 / 31 |
           (((rgb >> 5) & 63) * 255 / 63 << 8) | ((rgb & 31) * 255 / 31 << 16);
}
}  // namespace

SocRevo* SocRevo::Create(const uint8_t* data, size_t size, DeviceType5 device, uint32_t rtcStart, bool fast,
                         std::string& error, uint32_t ram, bool anyRom, WindermereMachine::NetPadDisplay netPadDisplay) {
    const auto epoc = deviceProfileEpocRom5(data, size);
    if ((!anyRom || deviceTypeIsPsionStrongArm5(device)) && !deviceProfileTakesEpocRom5(device, epoc)) {
        error = "firmware does not match the selected Psion";
        return nullptr;
    }
    const auto model = device == deviceTypePsionRevo618c ? revoBoard::RevoModel::r618c
                       : device == deviceTypePsionRevoPlus ? revoBoard::RevoModel::revoPlus
                                                           : revoBoard::RevoModel::revo;
    std::unique_ptr<SocRevo> soc(new SocRevo());
    soc->device = device;
    const bool netPad247 = device == deviceTypePsionNetPad && epoc == DeviceEpocRom5::netPad247;
    // NpRepro writes the updater payload from offset 0xc0000 to flash zero.
    const size_t romOffset = netPad247 && size == psionNetPad247Updater5.bytes ? psionNetPad247RomOffset5 : 0;
    soc->rom.assign(data + romOffset, data + size);
    if (romOffset) soc->rom.resize(netpadBoard::flashBytes, 0xff);
    const auto seriesModel = device == deviceTypePsionMc218 ? psion5mxBoard::Model::mc218
                             : device == deviceTypePsion5mxPro ? psion5mxBoard::Model::series5mxPro
                                                               : psion5mxBoard::Model::series5mx;
    auto options = deviceTypeIsPsion5mxFamily5(device) ? psion5mxBoard::options(rtcStart, seriesModel)
                                                          : revoBoard::options(model, rtcStart);
    if (device == deviceTypePsionNetPad) {
        if (!ram) ram = netpadBoard::ramBytes;
        if (!deviceProfileSupportsRam5(device, ram)) {
            error = "unsupported netPad RAM size";
            return nullptr;
        }
        options = netpadBoard::options(ram, netPadDisplay.transflective, netPadDisplay.portrait);
        options.netPad247 = netPad247;
        options.rtcStart = rtcStart;
    }
    if (deviceTypeIsPsionThera5(device)) {
        const bool netBook = device == deviceTypePsionNetBook;
        if (!ram) ram = netBook ? psion7Board::netBookRamBytes : psion7Board::ramBytes;
        if (!deviceProfileSupportsRam5(device, ram)) {
            error = netBook ? "unsupported netBook RAM size" : "unsupported Series 7 RAM size";
            return nullptr;
        }
        options = netBook ? psion7Board::netBookOptions(ram) : psion7Board::options(ram);
        options.rtcStart = rtcStart;
    }
    if (device == deviceTypePsionSeries5) {
        if (!ram) ram = psion5Board::defaultRam;
        if (!deviceProfileSupportsRam5(device, ram)) {
            error = "unsupported Series 5 RAM size";
            return nullptr;
        }
        options = psion5Board::options(0, 0, ram);
        options.keepClockOnColdStart = true;
        options.rtcStart = rtcStart;
    }
    if (device == deviceTypeOregonOsaris) {
        if (!ram) ram = osarisBoard::defaultRam;
        if (!deviceProfileSupportsRam5(device, ram)) {
            error = "unsupported Osaris RAM size";
            return nullptr;
        }
        options = osarisBoard::options(ram);
        options.keepClockOnColdStart = true;
        options.rtcStart = rtcStart;
    }
    if (device == deviceTypeGeofoxOne) {
        if (!ram) ram = geofoxBoard::defaultRam;
        if (!deviceProfileSupportsRam5(device, ram)) {
            error = "unsupported Geofox One RAM size";
            return nullptr;
        }
        options = geofoxBoard::options(false, ram);
        options.keepClockOnColdStart = true;
        options.rtcStart = rtcStart;
    }
    auto mappedRom = soc->rom;
    if (epoc == DeviceEpocRom5::series5EarlyRepaired) {
        if (!psion5Board::repairBuild113(mappedRom)) {
            error = "the Series 5 build 113 firmware patches do not match";
            return nullptr;
        }
        std::cerr << "Series 5 build 113 RAM overlays reconstructed" << std::endl;
    }
    soc->machine = WindermereMachine::create(options, std::move(mappedRom), fast, error);
    if (!soc->machine) return nullptr;
    soc->displayConfiguration = deviceConfigurationDisplayConfigForDevice(device, soc->GetDisplayMode());
    if (soc->machine->netPadPortrait())
        std::swap(soc->displayConfiguration.width, soc->displayConfiguration.height);
    soc->ramSize = soc->machine->dramBytes();
    soc->SetBattery(soc->battery);
    if (soc->isStrongArm()) {
        soc->machine->setStrongArmAudioOutput([s = soc.get()](uint32_t frame) { s->PushFrame(frame); });
    } else {
        soc->speaker.out = [s = soc.get()](uint32_t frame) { s->PushFrame(frame); };
        std::function<bool()> fixedBuzzer;
        if (device == deviceTypeOregonOsaris) fixedBuzzer = [s = soc.get()] { return s->machine->fixedBuzzer(); };
        soc->speaker.attach(soc->machine->soc, [s = soc.get()] { return s->machine->codecGain(); },
                            [s = soc.get()] {
                                return (s->device != deviceTypePsionSeries5 && s->device != deviceTypeOregonOsaris &&
                                        !s->isGeofox()) || !s->PowerSleeping();
                            }, std::move(fixedBuzzer));
    }
    if (soc->isNetPad()) {
        soc->machine->setNetPadMicrophone([s = soc.get()]() -> int16_t {
            const auto demand = s->MicrophoneDemand();
            if (!demand.active || demand.fenced || !s->microphone || !s->microphone->pull) return 0;
            return s->microphone->pull(s->microphone->context, demand.route, demand.rateNumerator,
                                       demand.rateDenominator);
        });
    } else if (soc->HasMicrophone()) {
        soc->machine->microphoneSample = [s = soc.get()] { return s->ReadMicrophone(); };
    }
    soc->StateChanged();
    // The owner keeps it for the life of the process, like the machine inside.
    return soc.release();
}

void SocRevo::TakeResetLocale() {
    if (!resetLocale) return;
    booted = false;
    if (*resetLocale != Locale()) std::cerr << "Psion Revo: locale " << int(*resetLocale) << " from this reset" << std::endl;
    SetLocale(*resetLocale);
    resetLocale.reset();
}

uint8_t SocRevo::Locale() const {
    if (isGeofox()) return machine->geofoxUsKeyboard() ? 2 : 0;
    return revoEeprom::locale(machine->eeprom.contents());
}

void SocRevo::SetLocale(uint8_t locale) {
    if (booted) {
        if (locale != Locale()) std::cerr << "Psion Revo: locale " << int(locale) << " at the next reset" << std::endl;
        resetLocale = locale;
        return;
    }
    if (isGeofox()) {
        machine->setGeofoxKeyboard(locale == 2);
        return;
    }
    RevoEepromContents c = machine->eeprom.contents();
    revoEeprom::setLocale(c, locale);
    machine->eeprom.load(c);
}

const char* SocRevo::KeyboardLayout() const {
    if (isGeofox()) return Locale() == 2 ? "us" : "uk";
    if (device == deviceTypePsionSeries5) {
        switch (machine->romChecksum()) {
            case psionSeries5Firmware5[1].crc32:
            case psionSeries5Firmware5[4].crc32: return "german";
            case psionSeries5Firmware5[2].crc32: return "italian";
            case psionSeries5Firmware5[3].crc32: return "dutch";
            default: return "uk";
        }
    }
    if (device == deviceTypeOregonOsaris)
        return machine->romChecksum() == osarisFirmware5[1].crc32 ? "french" : "uk";
    return EnglishProKeyboard() ? "uk" : "german";
}

// The clock PWRCNT picks; Run applies the speed setting on top of it.
uint64_t SocRevo::CoreHz() const {
    if (isStrongArm()) return machine->strongArmSoc()->cpuHz();
    if (device == deviceTypePsionSeries5 || device == deviceTypeOregonOsaris || isGeofox()) return deviceProfileOriginalHz5(device);
    return machine->soc.cpuHz();
}

bool SocRevo::KeySpot(KeyId key, unsigned& column, unsigned& row) {
    if (isNetPad()) {
        column = 0;
        switch (key) {
            case keyIdDown: row = 0; return true;
            case keyIdRight: row = 1; return true;
            case keyIdLeft: row = 2; return true;
            case keyIdUp: row = 3; return true;
            case keyIdFunction: row = 4; return true;
            case keyIdBack: row = 5; return true;
            case keyIdSelect: row = 6; return true;
            case keyIdPower: column = netPadPowerColumn; row = 0; return true;
            default: return false;
        }
    }
    if (isThera()) {
        switch (key) {
            case keyIdPower: column = psion7Keys::powerColumn; row = psion7Keys::powerRow; return true;
            case keyIdUp: column = 7; row = 5; return true;
            case keyIdDown: column = 0; row = 5; return true;
            case keyIdLeft: column = 0; row = 4; return true;
            case keyIdRight: column = 0; row = 1; return true;
            default: break;
        }
        const int index = int(key) - keyIdSeries7Keyboard;
        if (index < 0 || index >= 64) return false;
        column = index / 8;
        row = index % 8;
        return psion7Keys::valid(column, row);
    }
    if (isGeofox()) {
        if (key == keyIdPower) {
            column = geofoxKeys::columns;
            row = 0;
            return true;
        }
        const int index = int(key) - keyIdGeofoxKeyboard;
        if (index < 0 || unsigned(index) >= geofoxKeys::columns * geofoxKeys::rows) return false;
        column = index / geofoxKeys::rows;
        row = index % geofoxKeys::rows;
        return true;
    }
    const bool osaris = device == deviceTypeOregonOsaris;
    auto spot = [&](const char* name) {
        if (osaris) {
            int c, r;
            if (!osarisBoard::findKey(name, c, r)) return false;
            column = unsigned(c);
            row = unsigned(r);
            return true;
        }
        const auto* k = revoBoard::findKey(name);
        column = k->column;
        row = k->row;
        return true;
    };
    switch (key) {
        case keyIdPower: return spot("esc");
        case keyIdUp: return spot("up");
        case keyIdDown: return spot("down");
        case keyIdLeft: return spot("left");
        case keyIdRight: return spot("right");
        default: break;
    }
    const int n = int(key) - int(keyIdKeyboard);
    if (n < 0 || n >= 8 * 7) return false;
    column = unsigned(n / 7);
    row = unsigned(n % 7);
    // The art uses column 7 for the GPIO modifiers.
    if (osaris && column == 7) {
        if (row >= 4) return false;
        column = osarisBoard::modifierColumn;
    }
    return true;
}

bool SocRevo::keyDown(unsigned column, unsigned row) const {
    if ((isGeofox() && column == geofoxKeys::columns) || (isNetPad() && column == netPadPowerColumn))
        return row == 0 && machine->powerKeyDown();
    return machine->keyDown(column, row);
}

void SocRevo::setKey(unsigned column, unsigned row, bool down) {
    if ((isGeofox() && column == geofoxKeys::columns) || (isNetPad() && column == netPadPowerColumn)) {
        machine->setPowerKey(down);
    } else {
        machine->setKey(column, row, down);
    }
}

void SocRevo::StateChanged() {
    const auto stop = machine->stopInfo().stop;
    halted = stop != WinStop::running && stop != WinStop::budget;
    jams.clear();
    // The host's keys and pen are up now.
    for (unsigned c = 0; c < std::size(keyDownAt); ++c)
        for (unsigned r = 0; r < (isGeofox() ? 12u : isThera() ? 8u : 7u); ++r)
            if ((c < geofoxKeys::columns || !isGeofox() || r == 0) && keyDown(c, r)) setKey(c, r, false);
    if (machine->penDown()) machine->setPen(false);
    if (isGeofox() && machine->pointerMenuDown()) machine->setPointerMenu(false);
    penDownAt = 0;
    for (auto& column : keyDownAt) std::fill(std::begin(column), std::end(column), 0);
    for (auto& column : keyMayRepeatAt) std::fill(std::begin(column), std::end(column), 0);
    redraw = true;
    pending = false;
    // The sound starts again from the new state.
    if (!isStrongArm()) speaker.restart(machine->soc);
    if (audioQueue) audioQueueClear(audioQueue);
}

void SocRevo::PushFrame(uint32_t frame) {
    if (audioQueue && pcmEnabled && !pcmSuspended && !audioFenced) audioQueuePush(audioQueue, frame);
    if (!capture) return;
    std::fwrite(&frame, 4, 1, capture);
    ++captureFrames;
    const unsigned peak = unsigned(std::abs(int(int16_t(frame))));
    if (peak) ++captureLoud;
    capturePeak = std::max(capturePeak, peak);
}

SocRevo::~SocRevo() {
    if (capture) std::fclose(capture);
}

bool SocRevo::SetPcmCapture(const std::string& path) {
    if (capture) std::fclose(capture);
    capture = path.empty() ? nullptr : std::fopen(path.c_str(), "wb");
    captureFrames = captureLoud = 0;
    capturePeak = 0;
    return path.empty() || capture;
}

std::string SocRevo::PcmCaptureSummary() const {
    return std::to_string(captureFrames) + " frames, " + std::to_string(captureLoud) + " not silent, peak " +
           std::to_string(capturePeak);
}

void SocRevo::Reset() {
    SoC::Reset();
    DisarmMicrophone();
    TakeResetLocale();
    machine->softReset();
    StateChanged();
}

void SocRevo::HardReset() {
    SoC::Reset();
    DisarmMicrophone();
    TakeResetLocale();
    // The RTC runs on through it, as its own battery would keep it.
    machine->hardReset(isStrongArm() ? machine->strongArmSoc()->rtcSeconds() : machine->soc.rtc.seconds);
    StateChanged();
}

bool SocRevo::Save() {
    std::string why;
    if (halted || !machine->saveState(saved, why)) {
        std::cerr << deviceProfile5(device)->displayName << ": not saved, " << (halted ? std::string("the machine has stopped") : why) << std::endl;
        return false;
    }
    return true;
}

bool SocRevo::Load(size_t savestateSize, void* savestateData) {
    // A machine started from the ROM has no state to load.
    if (!savestateSize || !savestateData) return true;
    std::string why;
    if (!machine->loadState(static_cast<const uint8_t*>(savestateData), savestateSize, why)) {
        std::cerr << deviceProfile5(device)->displayName << ": saved state refused: " << why << std::endl;
        return false;
    }
    booted = true;
    if (isStrongArm()) {
        cardInserted = isNetPad() ? machine->netPadMmcInserted()
                                  : machine->series7CardInserted(WindermereMachine::series7PcCard);
        std::strncpy(cardId, cardInserted ? sdCardGetId() : "", sizeof(cardId) - 1);
        cardId[sizeof(cardId) - 1] = '\0';
    }
    // The gauge's counts take the change from the saved charge to the setting's.
    SetBattery(battery);
    if (!RestoringCheckpoint()) DisarmMicrophone();
    StateChanged();
    return true;
}

void SocRevo::OnSdInsert() {
    if (!isStrongArm()) return;
    cardInserted = isNetPad() ? machine->setNetPadMmc(true, pcCardProtected)
                              : machine->setSeries7Card(WindermereMachine::series7PcCard, true, pcCardProtected);
    if (cardInserted) {
        std::strncpy(cardId, sdCardGetId(), sizeof(cardId) - 1);
        cardId[sizeof(cardId) - 1] = '\0';
    }
}

void SocRevo::OnSdEject() {
    if (isNetPad()) machine->setNetPadMmc(false);
    else if (isThera()) machine->setSeries7Card(WindermereMachine::series7PcCard, false);
}

void SocRevo::SetSdWriteProtect(bool locked) {
    if (!isStrongArm()) return;
    pcCardProtected = locked;
    if (isNetPad()) {
        if (cardInserted) machine->setNetPadMmc(true, locked);
    } else {
        machine->setSeries7CardWriteProtect(WindermereMachine::series7PcCard, locked);
    }
}

bool SocRevo::SetBattery(const BatteryPower& value) {
    battery = value;
    if (isNetPad()) {
        auto power = *machine->netPadPower();
        const unsigned capacity = power.pack == NetPadPic::Pack::liIon ? 850 : 1600;
        power.remainingMah = capacity * battery.Percent() / 100;
        power.mains = battery.ExternalPower();
        power.charging = battery.ChargeInProgress();
        machine->setNetPadPower(power);
        return true;
    }
    machine->setPower(isThera() ? psion7Board::powerInputs(battery) :
                      device == deviceTypePsionSeries5 ? psion5Board::powerInputs(battery) :
                      device == deviceTypeOregonOsaris ? osarisBoard::powerInputs(battery) :
                      isGeofox() ? geofoxBoard::powerInputs(battery) :
                      deviceTypeIsPsion5mxFamily5(device) ? psion5mxBoard::powerInputs(battery) : revoPower::inputs(battery));
    return true;
}

bool SocRevo::HasMicrophone() const {
    return deviceProfile5(device)->capabilities.microphone;
}

AudioInputDemand SocRevo::MicrophoneDemand() {
    if (!HasMicrophone()) return {};
    if (isNetPad()) {
        const auto rate = machine->netPadRecordingRate();
        return {!halted && !PowerSleeping() && rate != 0, microphoneFences != 0,
                AudioInputRoute::internalMic, rate, 1};
    }
    if (isThera())
        return {!halted && !PowerSleeping() && machine->strongArmSoc()->sspReceiveEnabled() && machine->codecPowered(),
                microphoneFences != 0, AudioInputRoute::internalMic, 57600, 7};
    return {!halted && !PowerSleeping() && machine->soc.codec.recording() && machine->codecPowered(),
            microphoneFences != 0, AudioInputRoute::internalMic, 8000, 1};
}

uint8_t SocRevo::ReadMicrophone() {
    const auto demand = MicrophoneDemand();
    if (!demand.active || demand.fenced || !microphone || !microphone->pull) return WinCodec::silence;
    return revoSound::encodeAlaw(microphone->pull(microphone->context, demand.route, demand.rateNumerator,
                                                 demand.rateDenominator));
}

void SocRevo::SetMicrophoneSource(const AudioInputSource* source) {
    if (!HasMicrophone() || source == microphone) return;
    if (microphone && microphone->disarm) microphone->disarm(microphone->context);
    microphone = source;
    if (source && microphoneFences && source->fence) source->fence(source->context, true);
}

void SocRevo::DisarmMicrophone() {
    microphoneDisarmPending = microphoneFences != 0;
    if (!microphoneDisarmPending) SetMicrophoneSource(nullptr);
}

void SocRevo::FenceMicrophone(bool on) {
    const bool was = microphoneFences != 0;
    if (on) ++microphoneFences;
    else --microphoneFences;
    const bool fenced = microphoneFences != 0;
    if (was != fenced && microphone && microphone->fence) microphone->fence(microphone->context, fenced);
    if (!fenced && microphoneDisarmPending) DisarmMicrophone();
}

std::function<void()> SocRevo::CapturePeripheralInput() {
    if (!HasMicrophone()) return SoC::CapturePeripheralInput();
    const bool previous = microphoneDisarmPending;
    const std::weak_ptr<int> lifetime = checkpointLifetime;
    FenceMicrophone(true);
    std::shared_ptr<SocRevo> fence(this, [lifetime](SocRevo* soc) {
        if (!lifetime.expired()) soc->FenceMicrophone(false);
    });
    return [fence, lifetime, previous] {
        if (!lifetime.expired()) fence->microphoneDisarmPending = previous;
    };
}

SoC::Attention SocRevo::GuestAttention() {
    Attention attention;
    if (isThera() && machine->notifyLightOn()) attention.ledColour = ledRed;
    else if (isStrongArm() && machine->mainsLightOn()) attention.ledColour = machine->chargeLightOn() ? ledRed | ledGreen : ledGreen;
    else if (machine->power().chargeLight || machine->recorderLightOn()) attention.ledColour = ledRed;
    else if ((device == deviceTypePsionSeries5 || deviceTypeIsPsion5mxFamily5(device)) && machine->power().mains)
        attention.ledColour = ledGreen;
    return attention;
}

void SocRevo::ForwardClock(uint64_t seconds) {
    if (!seconds || halted) return;
    machine->forwardClock(seconds);
}

void SocRevo::PanelBounds(DeviceType5 device, int& left, int& top, int& right, int& bottom, bool portrait) {
    if (device == deviceTypePsionNetPad) {
        left = netpadBoard::touchMinX;
        top = -20;
        right = netpadBoard::touchMaxX;
        bottom = netpadBoard::height - 1;
        if (portrait) {
            const int first = netpadBoard::width - 1 - right;
            const int last = netpadBoard::width - 1 - left;
            left = top;
            right = bottom;
            top = first;
            bottom = last;
        }
        return;
    }
    if (deviceTypeIsPsionThera5(device)) {
        left = psion7Board::panelLeft;
        top = 0;
        right = left + psion7Board::panelWidth - 1;
        bottom = psion7Board::height - 1;
        return;
    }
    if (device == deviceTypeGeofoxOne) {
        left = top = 0;
        right = geofoxBoard::width - 1;
        bottom = geofoxBoard::height - 1;
        return;
    }
    if (device == deviceTypePsionSeries5) {
        left = psion5Board::penLeft;
        top = psion5Board::penTop;
        right = left + psion5Board::panelWidth - 1;
        bottom = top + psion5Board::panelHeight - 1;
        return;
    }
    if (device == deviceTypeOregonOsaris) {
        left = osarisBoard::penLeft;
        top = 0;
        right = left + osarisBoard::panelWidth - 1;
        bottom = osarisBoard::panelHeight - 1;
        return;
    }
    if (deviceTypeIsPsion5mxFamily5(device)) {
        left = psion5mxBoard::penLeft;
        top = psion5mxBoard::penTop;
        right = psion5mxBoard::penRight;
        bottom = psion5mxBoard::penBottom;
        return;
    }
    left = penLeft;
    top = penTop;
    right = penRight;
    bottom = penBottom;
}

bool SocRevo::PenPanel(int& left, int& top, int& right, int& bottom) const {
    PanelBounds(device, left, top, right, bottom, machine->netPadPortrait());
    return true;
}

void SocRevo::JamKey(enum KeyId key, uint32_t durationMsec) {
    unsigned column, row;
    if (halted || !KeySpot(key, column, row)) return;
    setKey(column, row, true);
    if (isGeofox() && key == keyIdPower) durationMsec = std::max(durationMsec, 450u);
    jams.push_back({key, machine->nanoseconds() + uint64_t(durationMsec) * 1000000});
}

// Leave enough guest time between key transitions for EKeyb to scan them.
void SocRevo::PumpInput() {
    const uint64_t now = machine->nanoseconds();
    for (auto it = jams.begin(); it != jams.end();) {
        unsigned column, row;
        if (it->untilNs > now) { ++it; continue; }
        if (KeySpot(it->key, column, row)) setKey(column, row, false);
        it = jams.erase(it);
    }
    while (keyEventQueue->GetSize()) {
        const KeyEvent event = keyEventQueue->Peek();
        unsigned column, row;
        if (KeySpot(event.key, column, row)) {
            if (event.keyDown != keyDown(column, row)) {
                if (event.keyDown) {
                    if (now < keyMayRepeatAt[column][row]) break;
                    keyDownAt[column][row] = now;
                } else {
                    const auto hold = isGeofox() && event.key == keyIdPower ? 450000000ull : minHoldNs;
                    if (now < keyDownAt[column][row] + hold) break;
                    keyMayRepeatAt[column][row] = now + minHoldNs;
                }
                setKey(column, row, event.keyDown);
            }
        }
        keyEventQueue->Pop();
    }
    while (penEventQueue->GetSize()) {
        const PenEvent event = penEventQueue->Peek();
        if (event.pointer == PenEvent::Pointer::touch) {
            // Touch holds like the pen: an up waits until it has been down minHoldNs.
            if (!event.penDown && machine->penDown() && now < penDownAt + minHoldNs) break;
            if (event.penDown && !machine->penDown()) penDownAt = now;
            machine->setPointerTouch(event.penDown);
            penEventQueue->Pop();
            continue;
        }
        if (event.pointer != PenEvent::Pointer::none) {
            if (event.pointer == PenEvent::Pointer::move) machine->setPointerPosition(event.x, event.y);
            else if (event.pointer == PenEvent::Pointer::moveBy) machine->movePointerBy(event.x, event.y);
            else machine->setPointerMenu(event.penDown);
            penEventQueue->Pop();
            continue;
        }
        if (!event.penDown && machine->penDown() && now < penDownAt + minHoldNs) break;
        if (event.penDown && !machine->penDown()) penDownAt = now;
        if (event.penDown) {
            int left, top, right, bottom;
            PenPanel(left, top, right, bottom);
            machine->setPen(true, std::clamp(event.x, left, right), std::clamp(event.y, top, bottom));
        } else {
            machine->setPen(false);
        }
        penEventQueue->Pop();
    }
}

// Runs the guest for at least maxCycles / cyclesPerSecond of its own time, or for a short stretch of host
// time when it can't keep up, and returns the guest time that passed in the same cycle units.
uint64_t SocRevo::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (halted || !cyclesPerSecond) {
        keyEventQueue->Clear();
        penEventQueue->Clear();
        return maxCycles;
    }
    booted = true;
    const uint64_t before = machine->nanoseconds();
    const uint64_t wanted = std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * 1000000000 / cyclesPerSecond));
    // Original and Faster run the CPU at PWRCNT's clock times the multiplier. Uncapped (and --mips) give it
    // cyclesPerSecond clocks a guest second, never fewer than PWRCNT's clock; guest time stays on real time.
    if (FollowsCoreClock()) machine->setClockMultiplier(ClockMultiplierNum(), ClockMultiplierDen());
    else machine->setClockRate(cyclesPerSecond);
    const auto started = std::chrono::steady_clock::now();
    for (;;) {
        PumpInput();
        const bool wasAsleep = PowerSleeping();
        const uint64_t hz = machine->runHz();
        const uint64_t left = before + wanted - std::min(before + wanted, machine->nanoseconds());
        const uint64_t ns = std::min(sliceNs, std::max<uint64_t>(left, 1));
        const WinStop stop = machine->run(std::max<uint64_t>(1, uint64_t(__uint128_t(ns) * hz / 1000000000)));
        if (!wasAsleep && PowerSleeping()) DisarmMicrophone();
        if (!isStrongArm()) speaker.advanceTo(machine->nanoseconds());
        if (stop != WinStop::budget) {
            halted = true;
            std::cerr << deviceProfile5(device)->displayName << ": the machine stopped: " << machine->stopText() << std::endl;
            break;
        }
        if (machine->nanoseconds() >= before + wanted) break;
        if (hostTimeLimit && std::chrono::steady_clock::now() - started >= runHostLimit) break;
        if (hostTimeLimit && HostInputPending()) break;
    }
    if (halted) return maxCycles;
    const uint64_t elapsed = machine->nanoseconds() - before;
    const __uint128_t credit = __uint128_t(elapsed) * cyclesPerSecond + creditRemainder;
    creditRemainder = uint64_t(credit % 1000000000);
    return uint64_t(std::min<__uint128_t>(credit / 1000000000, UINT64_MAX));
}

// The LCD as greys at the contrast (revoBoard::shade), black while it's off or before EPOC has
// set it up.
uint32_t* SocRevo::GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) {
    const unsigned width = displayConfiguration.width, height = displayConfiguration.height;
    if (pixels.size() != size_t(width) * height) {
        pixels.assign(size_t(width) * height, abgr(0));
        colourPixels.clear();
        redraw = true;
    }
    const auto markDirty = [this](unsigned y, bool changed) {
        if (changed || redraw) {
            dirtyFirst = std::min(dirtyFirst, y);
            dirtyLast = std::max(dirtyLast, y);
            pending = true;
        }
    };
    if (isStrongArm()) {
        Sa11x0::Frame frame;
        const bool on = LcdEnabled() && machine->strongArmFrame(frame) &&
                        frame.width == width && frame.height == height;
        const auto lit = [](uint16_t pixel) { return pixel != 0; };
        for (unsigned y = 0; y < height; ++y) {
            const size_t offset = size_t(y) * width;
            const auto* old = colourPixels.empty() ? nullptr : colourPixels.data() + offset;
            bool changed;
            if (on) {
                const auto* line = frame.rgb565.data() + offset;
                changed = old ? std::memcmp(old, line, width * sizeof(*line)) != 0
                              : std::any_of(line, line + width, lit);
                if (changed) std::transform(line, line + width, pixels.data() + offset, abgr565);
            } else {
                changed = old && std::any_of(old, old + width, lit);
                if (changed) std::fill_n(pixels.data() + offset, width, abgr(0));
            }
            markDirty(y, changed);
        }
        if (on) colourPixels.swap(frame.rgb565);
        else colourPixels.clear();
    } else {
        WinFrame frame;
        const bool on = LcdEnabled() && machine->screen(frame) && frame.width == width && frame.height == height &&
                        frame.level.size() == size_t(width) * height;
        const unsigned contrast = on ? machine->contrast() : 0;
        const bool lit = machine->backlightOn();
        // The same levels at the same contrast and backlight give the same pixels: nothing changes.
        const bool same = !redraw && on == shownOn &&
                          (!on || (contrast == shownContrast && lit == shownLit && frame.level == shownLevels));
        if (!same) {
            if (on && (!levelPixelSet || contrast != levelContrast || lit != levelLit)) {
                const auto colour = lit ? litLcd : abgr;
                for (unsigned level = 0; level < 256; ++level)
                    levelPixel[level] = colour(revoBoard::shade(uint8_t(level), contrast));
                levelContrast = contrast;
                levelLit = lit;
                levelPixelSet = true;
            }
            const uint32_t off = abgr(0);
            uint32_t* const out = pixels.data();
            const uint8_t* const levels = frame.level.data();
            for (unsigned y = 0; y < height; ++y) {
                const size_t offset = size_t(y) * width;
                uint32_t* line = out + offset;
                bool changed = false;
                for (unsigned x = 0; x < width; ++x) {
                    const uint32_t p = on ? levelPixel[levels[offset + x]] : off;
                    if (line[x] != p) {
                        line[x] = p;
                        changed = true;
                    }
                }
                markDirty(y, changed);
            }
            shownOn = on;
            shownContrast = contrast;
            shownLit = lit;
            if (on) shownLevels.swap(frame.level);
            else shownLevels.clear();
        }
    }
    if (redraw) {
        redraw = false;
        ClearFramebufferDirty();
    }
    if (!pending) return nullptr;
    firstDirtyLine = dirtyFirst <= dirtyLast ? dirtyFirst : 0;
    lastDirtyLine = dirtyFirst <= dirtyLast ? dirtyLast : 0;
    return pixels.data();
}

void SocRevo::ResetPendingFrame() {
    pending = false;
    dirtyFirst = UINT32_MAX;
    dirtyLast = 0;
}
