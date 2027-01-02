#include "MachineControl.h"
#include "SymbianConnections.h"
#include "sibo_accessories.h"
#include <stdexcept>
#pragma GCC diagnostic ignored "-Wmultichar"

#include <SDL.h>
#include <SDL_image.h>
#include <pthread.h>
#include <csignal>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <fstream>
#include <iterator>

#include "Cli.h"
#include "HostNotifications.h"
#include "HardwareControls.h"
#include "Commands.h"
#include "WifiSecurity.h"
#include "DesktopControl.h"
#include "JornadaSoc.h"
#include "Be300Soc.h"
#include "RitaSoc.h"
#include "HelenSoc.h"
#include "LindaSoc.h"
#include "NokiaE90Soc.h"
#include "WindowId.h"
#include "CardSwap.h"
#include "CardTool.h"
#include "CPCrc.h"
#include "PsionProBootCard.h"
#include "PsionNetBookBootCard.h"
#include "storage/ZaurusCf.h"
#include "FileUtil.h"
#include "FrondPerformance.h"
#include "HostSerial.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "SerialModem.h"
#include "SerialPrinter.h"
#pragma GCC diagnostic pop
#include "HostInfrared.h"
#include "UsbHostBridge.h"
#include "../../common/build_flags.h"
#include "../../common/sync/SyncManager.h"
#include "Logging.h"
#include "MainLoop.h"
#include "InputReplay.h"
#include "RapiListener.h"
#include "RenderThread.h"
#include "Rotation.h"
#include "ZodiacSpeed.h"
#define TSF_IMPLEMENTATION
#include "ZodiacMusicSynth.h"
#include "ZodiacMidiOut.h"
#ifndef __ANDROID__
#include "ZodiacRtMidi.h"
#else
// In the app (ZodiacMidiJni.cpp): the MIDI output the app's MidiManager side sends from.
std::unique_ptr<ZodiacMidiOut::Port> zodiacAndroidMidiPort();
#endif
#ifdef __ANDROID__
#include "device_emulator_folder_doc.h"
// In the app (ShareDocumentsJni.cpp): a content:// tree URI's documents through the Storage Access Framework, or null
// with why set. SDL's thread.
std::unique_ptr<deviceEmulator::DocumentTree> androidShareTree(const std::string& uri, std::string& why);
#endif

#ifdef __ANDROID__
// In the app (android_main.cpp): the guest OS turned its screen, in SysGetOrientation's numbers. Guest thread.
void frondGuestOrientationChanged(int orientation);
// In the app: the guest's alarm LED or vibrate motor changed. Guest thread.
void frondGuestAttentionChanged(int ledColour, bool vibrate, bool lamp);
#endif
#include "SdlAudioDriver.h"
#include "SdlMicrophone.h"
#include "SdlEventHandler.h"
#include "DeviceControls.h"
#include "DisplayChange.h"
#include "SdlRenderer.h"
#include "WindowLayout.h"
#include "ZaurusSwivel.h"
#include "WindowScale.h"
#include "argparse.h"
#include "audio_queue.h"
#include "buffer.h"
#include "cputil.h"
#include "device.h"
#include "deviceSonyTG50.h"
#include "device_configuration.h"
#include "device_type5.h"
#include "x51v_doc_image.h"
#include "x51v_image.h"
#include "nokia_s80_image.h"
#include "p900_image.h"
#include "jornada720_image.h"
#include "jornada820_image.h"
#include "jornada_usb_backend.h"
#include "magiccap_image.h"
#include "MagicCapSoc.h"
#include "NokiaGeosSoc.h"
#include "gles_hle.h"
#include "lifedrive_import.h"
#include "treo600_import.h"
#include "treo650_firmware.h"
#include "radio/MessagingCentre.h"
#include "md5.h"
#include "rom_info5.h"
#include "sdcard.h"
#include "session/session_file5.h"
#include "soc_PXA.h"
#include "TxClipboard.h"
#include "CeClipboardBridge.h"
#include "soc_pv.h"
#include "soc_ClieTj.h"
#include "soc_IMX1.h"
#include "soc_TungstenT.h"
#include "Nokia770Soc.h"
#include "NokiaN8x0Soc.h"
#include "NokiaN900Soc.h"
#include "newton_image.h"
#include "newton_machine.h"
#include "newton_voyager.h"
#include "EmateKeys.h"
#include "NewtonDockJob.h"
#include "newton_localtalk_udp.h"
#include "storage/NoReplace.h"
#include "timeutil.h"
#include "soc_PalmZ22.h"
#include "soc_S3C2442.h"
#include "soc_Ipaq210.h"
#include "soc_ClieHhe.h"
#include "DeviceEmulatorSoc.h"
#include "soc_Revo.h"
#include "soc_HpLx.h"
#include "hplx_firmware.h"
#include "sibo_firmware.h"
#include "soc_Sibo.h"
#include "h4350_doc.h"
#include "a300_firmware.h"
#include "sync/Sha256.h"
#include "rx1950_nand_image.h"
#include "rx5915_board.h"
#include "rx5915_boot.h"
#include "rx5915_image.h"
#include "ipaq210_nand_image.h"
#include "spitz_nand.h"
#include "spitz_font_rom.h"
#include "CPU.h"
#include "MachineSession.h"
#include "MsProCards.h"
#include "MemoryStickImage.h"

#include <filesystem>

using namespace std;

struct Options {
    string norOrSession;
    optional<string> p900Rolf, p900CDrive;
    optional<string> nokiaLanguage, nokiaUser;
    optional<string> nand;
    optional<string> sd;
    bool pcCard = false;
    optional<unsigned int> gdbPort;
    optional<string> faultHistory, faultHistoryFile;
    optional<unsigned int> mips; // MHz of the core clock; unset follows the device's own clock (Original).
    optional<string> speed;      // --speed: original, a Faster multiplier (2x) or uncapped
    bool disableAudio;
    bool clipboard;
    bool ceClipboard;
    unsigned int audioPeriod;
    optional<string> script;
    optional<unsigned int> ramSize;
    optional<unsigned int> ramKib;
    optional<string> netPadPanel;
    optional<string> netPadOrientation;
    bool smallWindow;
    optional<float> windowScale;
    bool smoothLcd;
    bool hideKeyboard;
    optional<bool> sliderOpen;
    optional<bool> foldOpen;
    // The button bar art and its keys start left out (a host using a controller).
    bool hideButtons;
    // The CLIÉ game controller at start (the machine setting); unset keeps the session's.
    optional<bool> gamepad;
    bool hideJogControls;
    optional<JogPlacement> jogPlacement;
    // Where the jog controls go in landscape with the game controller; unset is beside.
    optional<JogLandscape> jogLandscape;
    WindowFit windowFit;
    float windowFixedScale;
    // --window-hidden: the desktop embeds the window and maps it, or asks for window-show.
    bool windowHidden;
    uint32_t windowBackground;
    optional<DisplayMode> displayMode;
    optional<string> device;
    bool experimentalFastAudio;
    bool lowLatencyQueue;
    optional<unsigned int> runFor;
    optional<string> framebufferOutput;
    optional<string> inputReplay;
    optional<string> newtonSave, newtonReset, newtonDockAction, newtonDockFile, newtonDockPackage;
    optional<string> newtonCard, newtonCardExport;
    std::optional<unsigned> newtonCardSlot;
    optional<unsigned> newtonBackupBattery;
    bool newtonCardProtected, newtonCardEject, newtonCardReinsert;
    bool emulatedTime;  // --emulated-time
    bool noHostWait;
    bool guestChannel;
    optional<string> profile, profileStart;
    optional<string> desktopSocket;
    bool pcLinkCable;
    bool testPalmWifi;
    optional<string> saveOnDisconnect;
    optional<string> workFolder;
    optional<string> prepareN900;
    optional<string> serial, ipaqUart;
    optional<string> acornSpell, threeLinkRom, threeFaxRom;
    optional<string> workaboutSerial;
    bool workaboutNicd;
    optional<string> sienaLanguage;
    optional<string> infrared;
    optional<string> usb;
    bool zaurusUsbProbe, zaurusUsbStorageProbe, zaurusUsbNetworkProbe;
    optional<vector<string>> zaurusUsbWriteCheck;
    optional<unsigned> zaurusPcLinkFiles;
    optional<vector<string>> pcComFiles;
    bool pcComInfrared = false;
    optional<string> pcComBackup;
    optional<string> pcComRestore;
    optional<string> pcComContacts;
    bool pcComListDrives = false;
    optional<string> pcComList;
    optional<vector<string>> pcComGet;
    bool nokiaCsd;
    optional<string> nokiaFaxOutput, nokiaFaxInput;
    optional<vector<string>> nokiaTerminal;
    optional<string> nokiaMmcChange, nokiaMmcKeep;
    optional<string> nokiaPhonePeer;
    bool syncNetwork{false};
    optional<string> syncFolder, syncProfile, syncMachine, syncUser;  // --sync-*
    optional<string> bluetooth;
    optional<string> messagingFolder, messagingMachine;
    optional<string> rapiListen, wifiSecurity;
    optional<string> mdeNetwork, mdeFolder, mdeCom1, mdeCom2, mdeCom3, mdeInfrared, mdeSync, mdeCellular;
    optional<unsigned> mdeAudioRoute, mdeStorage;
    optional<string> mdeScreen, mdeEdition;  // a new machine's profile for an image Frond doesn't recognise
    optional<string> mdeBar;  // --mde-bar: phone, numbered or numbered-below
    bool musicHooks{false};  // --music-hooks
    std::optional<std::string> musicSoundFont;  // --music-soundfont
    std::optional<std::string> musicMidiOut;    // --music-midi-out
    bool cardSwap;                  // the frontend changed the card files while the machine was off
    optional<string> cardIdentity;  // the card put in: 64 hex digits
    bool cardProtected;
    optional<string> sd2CardIdentity;
    bool sd2CardProtected;
    optional<string> engine;
    optional<string> geofoxKeyboard;
    optional<string> psionModel;  // --psion-model: revo-plus or mako
    optional<string> romLanguage;  // --rom-language: original or english
    optional<string> gpsPosition;  // --gps-position: latitude,longitude or off
    optional<string> spitzProm;
    optional<string> microdrive;
    bool microdriveWritable;
    optional<string> compactFlash;
    optional<string> psionOs;
    bool compactFlashProtected;
    optional<string> tosaJacketCf;
    bool tosaJacketCfProtected;
    bool a300Backpack;
    bool spitzMmc;
    bool spitzFactoryReset;
    bool spitzUpdateMode;
    bool viewFollowsWindow;  // --view-turn window
    bool disableRumble;      // --no-rumble
    bool directStick;        // --direct-stick
    bool noHostGpu3d;        // --no-host-gpu-3d
    optional<string> controllerMap;  // --controller-map
    bool headphonesIn;       // --headphones-in
    BatteryPower battery{};  // --battery
    bool anyFirmware;        // --any-firmware: with --device, skip the ROM identity checks; an rx1950 takes any CEBL (recorded in the session)
};

namespace {
// --any-firmware takes another device's EPOC ROM for a named Psion; not the bootloader, the early dump or a non-EPOC file.
bool deviceProfileAnyEpocRom(DeviceEpocRom5 kind) {
    return kind != DeviceEpocRom5::none && kind != DeviceEpocRom5::series5Early && kind != DeviceEpocRom5::series5mxPro && kind != DeviceEpocRom5::series7Patch;
}

// The art for a Revo: the Revo Plus shows the Mako's legends while EPOC runs with the US locale.
RevoVariant revoVariant(DeviceType5 device, const SocRevo& soc) {
    if (device == deviceTypeGeofoxOne)
        return soc.Locale() == 2 ? RevoVariant::geofoxUs : RevoVariant::geofox;
    if (device == deviceTypeOregonOsaris)
        return string_view(soc.KeyboardLayout()) == "french" ? RevoVariant::osarisFrench : RevoVariant::osaris;
    if (device == deviceTypePsionSeries5) {
        const string_view keyboard = soc.KeyboardLayout();
        if (keyboard == "german") return RevoVariant::series5German;
        if (keyboard == "italian") return RevoVariant::series5Italian;
        if (keyboard == "dutch") return RevoVariant::series5Dutch;
        return RevoVariant::series5;
    }
    if (device == deviceTypePsion5mx) return RevoVariant::series5mx;
    if (device == deviceTypePsionMc218) return RevoVariant::mc218;
    if (device == deviceTypePsion5mxPro)
        return soc.EnglishProKeyboard() ? RevoVariant::series5mxProEnglish : RevoVariant::series5mxPro;
    if (device == deviceTypePsionRevo618c) return RevoVariant::psion618c;
    if (device == deviceTypePsionSeries7) return RevoVariant::series7;
    if (device == deviceTypePsionNetBook) return RevoVariant::netBook;
    if (device == deviceTypePsionNetPad)
        return soc.Machine().netPadPortrait() ? RevoVariant::netPadPortrait : RevoVariant::netPad;
    if (device != deviceTypePsionRevoPlus) return RevoVariant::revo;
    return soc.Locale() == 2 ? RevoVariant::mako : RevoVariant::revoPlus;
}


    // The session has a Memory Stick Pro, opened into the SD card store by applySession.
    bool msProCard = false;
    // Under --card-swap, a slot that holds another card than the one saved, the same card changed
    // elsewhere, or none. It resumes ejected and the card it holds now goes in once the guest has
    // run swapInsertDelay awake, as a hot swap would. The stick's write protection is set from
    // `msProtect`.
    bool sdSwapped = false, sd2Swapped = false, msSwapped = false, msProtect = false;
    bool sdInsertOnSwap = true;
    // The session's second SD card (the Zodiac's slot 2) was saved in its slot.
    bool secondCardIn = false;
    bool cfIn = false, cfSwapped = false, jacketCfIn = false;
    // The drive of a new LifeDrive, between reading its updater and mounting it.
    std::vector<lifeDriveFirmware::DrivePiece> lifeDriveDisk;
    // A v9 session's NAND, attached from nand.frondnand once the SoC is made. A NAND in RAM came
    // from malloc (a session) or new[] (--nand or a blank one), freed that way once a save moves
    // it onto a file.
    std::optional<frondMachine::Media> nandMedia;
    bool nandFromMalloc = false;
    // The session was made with --any-firmware (its metadata says so).
    bool sessionAnyFirmware = false;
    // The custom Device Emulator profile a session recorded (MachineSession.h), empty for a known image.
    string sessionMdeProfile;
    uint16_t sessionLoaderLanguage = 0;
    bool sessionEnglish = false;
    // The host's time when the session was saved, in Unix seconds, if its metadata has it.
    std::optional<int64_t> sessionSavedAt;
    // Guest time awake between the eject and the insert, so the card driver handles the removal
    // first, and for an SD card until SoC::SdRemovalHandled says it has where the board can tell. A
    // guest the eject doesn't wake, or that never handles it, gets the card after swapInsertLimit.
    constexpr uint64_t swapInsertDelay = 500000000, swapInsertLimit = 5000000000;  // ns
    constexpr size_t AUDIO_QUEUE_SIZE = 44100 / MAIN_LOOP_FPS * 10;

    uint32_t ramSizeFromMemorySize(uint32_t memorySize) {
        return memorySize ? (1u << (31 - __builtin_clz(memorySize))) : 0;
    }

    constexpr int tungstenT3CoveredRows = 126;

    SDL_Point deviceWindowSize(const DisplayConfiguration& display, Rotation rotation,
                               const DeviceControlProfile& controls, const DeviceControlView& view) {
        const int height = deviceScreenShownHeight(controls, view, display.height) +
                           (view.sliderClosed ? 0 : display.graffitiHeight);
        const bool landscape = rotation == Rotation::landscape_90 || rotation == Rotation::landscape_270;
        return deviceControlSize(controls, landscape ? height : display.width, landscape ? display.width : height,
                                 deviceControlViewTurned(controls, view, int(rotation)));
    }

    SDL_Window* initSdl(const char* title, DisplayConfiguration displayConfiguration, float& scale, Rotation rotation,
                        const DeviceControlProfile& controls, const DeviceControlView& controlView, bool resizable,
                        bool hidden) {
        // The window is often not the focused one (embedded in the desktop app, or beside it), and SDL
        // drops controller events then; SdlEventHandler decides when they count.
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifdef _WIN32
        // A child of the desktop's window has to work in the same pixels as it.
        if (hidden) SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO) < 0) {
            cerr << "could not initialize SDL: " << SDL_GetError() << endl;
            return nullptr;
        }
        // Game controllers are for the desktop, and it runs without them if SDL can't start them.
        // On Android the app maps them to keys itself.
#ifndef __ANDROID__
        if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) < 0) cerr << "no game controllers: " << SDL_GetError() << endl;
#endif

        IMG_Init(IMG_INIT_PNG);

        atexit(SDL_Quit);

        const auto size = deviceWindowSize(displayConfiguration, rotation, controls, controlView);
        SDL_Rect usable{};
        if (scale == 0) {
            scale = SDL_GetDisplayUsableBounds(0, &usable) == 0
                ? fittingWindowScale(size.x, size.y, usable.w, usable.h)
                : 1.f;
        }
        auto window = SDL_CreateWindow(title, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                       scale * size.x, scale * size.y,
                                       SDL_WINDOW_ALLOW_HIGHDPI | (resizable ? SDL_WINDOW_RESIZABLE : 0) |
                                       (hidden ? SDL_WINDOW_HIDDEN : 0));

        return window;
    }

    void sdlResizeWindow(SDL_Window* window, DisplayConfiguration displayConfiguration, float scale,
                         Rotation rotation, const DeviceControlProfile& controls, const DeviceControlView& controlView) {
        const auto size = deviceWindowSize(displayConfiguration, rotation, controls, controlView);
        SDL_SetWindowSize(window, scale * size.x, scale * size.y);
    }

    void copy(Buffer& buffer, size_t size, const void* data) {
        if (size == 0 || data == nullptr) {
            buffer.data = nullptr;
            buffer.size = 0;

            return;
        }

        buffer.data = malloc(size);
        buffer.size = size;

        memcpy(buffer.data, data, size);
    }

    bool z22Image(const uint8_t* data, size_t size) {
        return data && palmZ22NandImage5(size, [&](size_t at, uint8_t* bytes, size_t count) {
            memcpy(bytes, data + at, count);
            return true;
        });
    }

    bool z22Image(NAND* chip) {
        const size_t pageBytes = nandPageBytes(chip);
        if (pageBytes != S3cNand::pageSize) return false;
        return palmZ22NandImage5(nandRawBytes(chip), [&](size_t at, uint8_t* bytes, size_t count) {
            uint8_t page[S3cNand::pageSize];
            const auto offset = at % pageBytes;
            if (count > pageBytes - offset || !nandReadRawPage(chip, at / pageBytes, page)) return false;
            memcpy(bytes, page + offset, count);
            return true;
        });
    }

    // The model Sharp's parameter block names.
    SpitzNandModel zaurusNandModel(NAND* chip) {
        const size_t size = nandRawBytes(chip);
        const size_t pageBytes = nandPageBytes(chip);
        const size_t prefix = spitzNandBootPrefixSize(size);
        if (!prefix || !pageBytes) return SpitzNandModel::unknown;
        vector<uint8_t> bytes((prefix + pageBytes - 1) / pageBytes * pageBytes);
        for (size_t i = 0; i < bytes.size(); i += pageBytes)
            if (!nandReadRawPage(chip, i / pageBytes, bytes.data() + i)) return SpitzNandModel::unknown;
        SpitzNandInfo info;
        return spitzReadNandInfoFromPrefix(bytes.data(), prefix, size, info) ? info.model : SpitzNandModel::unknown;
    }

    DeviceType5 clieDevice(clieHheFirmware::Model model) {
        switch (model) {
            case clieHheFirmware::Model::ux50: return deviceTypeClieUX50;
            case clieHheFirmware::Model::ux40: return deviceTypeClieUX40;
            case clieHheFirmware::Model::th55: return deviceTypeClieTH55;
            case clieHheFirmware::Model::vz90: return deviceTypeClieVZ90;
            case clieHheFirmware::Model::tj25: return deviceTypeClieTJ25;
            case clieHheFirmware::Model::tj27: return deviceTypeClieTJ27;
            case clieHheFirmware::Model::tj35: return deviceTypeClieTJ35;
            case clieHheFirmware::Model::tj37: return deviceTypeClieTJ37;
            case clieHheFirmware::Model::nx60: return deviceTypeClieNX60;
            case clieHheFirmware::Model::nx70v: return deviceTypeClieNX70V;
            case clieHheFirmware::Model::nx73v: return deviceTypeClieNX73V;
            case clieHheFirmware::Model::nx80v: return deviceTypeClieNX80V;
            case clieHheFirmware::Model::nz90: return deviceTypeClieNZ90;
        }
        return deviceTypeInvalid;
    }

    bool applySession(const frondSession::Contents& contents, const std::filesystem::path& folder,
                      Buffer& nor, Buffer& nand, Buffer& ram, Buffer& savestate, uint32_t& ramSize,
                      RomInfo5& romInfo, optional<DisplayMode>& displayMode, DeviceType5 requestedDevice,
                      DeviceType5& sessionDevice, bool& embeddedCard, const Options& options,
                      std::optional<clieHheFirmware::RomImage>& clieRom) {
        const auto* profile = deviceProfileNamed5(contents.deviceName.c_str());
        if (!profile || profile->deviceType == deviceTypeInvalid) {
            cerr << "this session is for " << contents.deviceName << ", which Frond can't run" << endl;
            return false;
        }
        if (deviceTypeIsNewton5(profile->deviceType)) {
            cerr << newtonImage::Error(newtonImage::Status::accepted) << endl;
            return false;
        }
        if (profile->cohort == DeviceCohort5::magiccapRom &&
            !profile->frontend.available) {
            cerr << "The " << profile->displayName << " isn't available yet." << endl;
            return false;
        }
        if (deviceProfileRuns68k5(profile->deviceType)) {
            cerr << "this session is for " << contents.deviceName << ", which runs in frond-68k" << endl;
            return false;
        }
        sessionDevice = profile->deviceType;
        if (requestedDevice != deviceTypeInvalid && sessionDevice != requestedDevice) {
            cerr << "--device " << deviceName5(requestedDevice) << " doesn't match the session's device "
                 << profile->name << endl;
            return false;
        }
        if (options.nand) {
            cerr << "separate NAND image cannot be used with session file" << endl;
            return false;
        }
        if (options.psionOs) {
            cerr << "--psion-os requires a new Series 5mx Pro or netBook machine" << endl;
            return false;
        }
        const auto records = frondNative::parseSessionMetadata(contents.metadata);
        // A session made with --any-firmware, or opened with it, keeps only the size and layout checks.
        const bool anySession = options.anyFirmware || records.anyFirmware;
        const bool rita = profile->board == DeviceBoard5::rita;
        const bool ritaOtherMedia = rita && std::any_of(contents.media.begin(), contents.media.end(),
            [](const auto& media) { return media.kind != frondMachine::kindMs && media.kind != frondMachine::kindMsPro; });
        if (rita && (!RitaSoc::MatchesFirmwareSize(sessionDevice, contents.nor.size()) ||
                     !contents.nand.empty() || !contents.memory.empty() || ritaOtherMedia ||
                     contents.savestate.empty() || contents.ramSize != profile->minRam ||
                     contents.displayMode != int(profile->defaultDisplay))) {
            cerr << "Sony Ericsson session requires its firmware and saved machine state" << endl;
            return false;
        }
        if (sessionDevice == deviceTypeCasioBe300 &&
            (contents.nor.size() != 16384 || !contents.nand.empty() || !contents.memory.empty() ||
             contents.savestate.empty() || contents.ramSize != (16u << 20))) {
            cerr << "Invalid BE-300 session." << endl;
            return false;
        }
        const bool linda = deviceTypeIsLinda5(sessionDevice);
        const bool helen = profile->board == DeviceBoard5::omap1510Helen;
        const bool helenOtherMedia = std::any_of(contents.media.begin(), contents.media.end(),
            [](const auto& media) { return media.kind != frondMachine::kindSd; });
        if ((helen || linda) && ((helen ? !HelenSoc::MatchesFirmware(contents.nor)
                                      : !LindaSoc::Matches(sessionDevice, contents.nor.data(), contents.nor.size())) || !contents.nand.empty() || !contents.memory.empty() ||
                      helenOtherMedia || contents.savestate.empty() || contents.ramSize != profile->minRam ||
                      contents.displayMode != int(profile->defaultDisplay))) {
            cerr << "Nokia session requires its firmware and saved machine state" << endl;
            return false;
        }
        const bool collie = sessionDevice == deviceTypeZaurusCollie;
        const bool sa1110 = collie || deviceTypeIsJornada5(sessionDevice);
        if (sa1110) {
            const uint8_t* flash = contents.nor.data();
            const size_t size = contents.nor.size();
            const bool validRom = size == profile->norSize && (collie ? zaurusCollieImage::Matches(flash, size)
                : sessionDevice == deviceTypeHpJornada820
                ? jornada820Image::Inspect(flash, size) == jornada820Image::Status::accepted
                : jornada720Image::Inspect(flash, size, anySession) == jornada720Image::Status::accepted);
            const bool otherMedia = std::any_of(contents.media.begin(), contents.media.end(),
                [collie](const auto& media) {
                    return media.kind != frondMachine::kindCf && !(collie && media.kind == frondMachine::kindSd);
                });
            if (!validRom || contents.ramSize != profile->minRam || contents.displayMode != int(profile->defaultDisplay) ||
                contents.savestate.empty() || !contents.memory.empty() || !contents.nand.empty() || otherMedia) {
                cerr << profile->displayName << " session requires matching firmware, RAM size and saved state" << endl;
                return false;
            }
        }
        if (profile->detect == DeviceDetect5::clieHheSplit) {
            string why;
            clieHheFirmware::RomImage image;
            if (!clieHheFirmware::Build(contents.nor.data(), contents.nor.size(), image, why, anySession)) {
                cerr << "CLIÉ split ROM: " << why << endl;
                return false;
            }
            // A TJ's state holds its RAM, as a Zodiac's does.
            const bool tj = profile->board == DeviceBoard5::imx1ClieTj;
            const auto size = tj ? 0 : SocHhe::NandBytes(sessionDevice);
            const auto nandFile = std::find_if(contents.media.begin(), contents.media.end(),
                [](const auto& media) { return media.kind == frondMachine::kindNand; });
            const bool validNand = size ? nandFile != contents.media.end() && nandFile->physicalSize == size
                                        : nandFile == contents.media.end();
            if (clieDevice(image.info.model) != sessionDevice ||
                contents.memory.size() != (tj ? 0 : SocHhe::RamBytes(sessionDevice)) ||
                contents.ramSize != (tj ? profile->minRam : contents.memory.size()) || contents.savestate.empty() ||
                contents.displayMode != int(deviceConfigurationDefaultDisplayMode(sessionDevice)) ||
                !contents.nand.empty() || !validNand) {
                cerr << "CLIÉ session requires matching split ROM, RAM, saved state and Internal Media" << endl;
                return false;
            }
            clieRom = std::move(image);
        }
        const bool x51v = sessionDevice == deviceTypeAximX51v;
        if (x51v && (contents.nor.size() != x51vImage::diskBytes ||
                     x51vImage::Inspect(contents.nor.data(), contents.nor.size(), anySession) !=
                         x51vImage::Status::accepted ||
                     contents.memory.empty() || contents.ramSize != profile->minRam ||
                     contents.displayMode != int(DisplayMode::mode_480x640) || contents.savestate.empty() ||
                     !contents.nand.empty() ||
                     std::count_if(contents.media.begin(), contents.media.end(), [](const auto& media) {
                         return media.kind == frondMachine::kindNand &&
                                media.physicalSize == X51vDoc::imageSize;
                     }) != 1)) {
            cerr << "Dell Axim X51v session requires its firmware, DiskOnChip, RAM and saved machine state" << endl;
            return false;
        }
        if (profile->cohort == DeviceCohort5::magiccapRom) {
            const auto image = magiccapImage::Inspect(contents.nor.data(), contents.nor.size());
            if ((image.status != magiccapImage::Status::accepted &&
                 image.status != magiccapImage::Status::otherFirmware) || image.device != sessionDevice ||
                !contents.nand.empty() || !contents.media.empty() || !contents.memory.empty() ||
                contents.savestate.empty() || contents.ramSize != profile->minRam ||
                contents.displayMode != int(profile->defaultDisplay)) {
                cerr << "Magic Cap session requires the matching ROM and board state" << endl;
                return false;
            }
        }
        const bool geos = isNokiaGeosRunner(sessionDevice);
        const auto geosMediaValid = [&] {
            if (options.sd || options.cardSwap || contents.sdSwapped || contents.sd2Swapped || contents.msSwapped ||
                contents.cfSwapped || contents.media.size() > 1) return false;
            if (contents.media.empty()) return true;
            const auto& card = contents.media.front();
            return card.kind == frondMachine::kindSd && card.inserted && !card.writeProtected &&
                   frondNokiaGeosMmcImage::fits(card.physicalSize);
        };
        if (geos && (communicatorImage::inspect(contents.nor.data(), contents.nor.size()).device != sessionDevice ||
                     !contents.nand.empty() || !geosMediaValid() || !contents.memory.empty() ||
                     contents.savestate.empty() || contents.ramSize != profile->minRam ||
                     contents.displayMode != int(profile->defaultDisplay))) {
            cerr << "Nokia 9110 session requires its matching PDA flash, board state and original MMC" << endl;
            return false;
        }
        const bool hplx = profile->detect == DeviceDetect5::hplxRom;
        if (hplx && (contents.nor.size() != HpLx::romBytes ||
                     (!anySession && !HpLx::firmwareSize(contents.nor.data(), contents.nor.size())) ||
                     !contents.nand.empty() || std::any_of(contents.media.begin(), contents.media.end(),
                         [](const auto& media) { return media.kind != frondMachine::kindCf; }) ||
                     !contents.memory.empty() || contents.savestate.empty())) {
            cerr << "HP 360LX session requires its ROM and saved machine state" << endl;
            return false;
        }
        if (sessionDevice == deviceTypeMicrosoftDeviceEmulator &&
            (!contents.nand.empty() || !contents.media.empty() || !contents.memory.empty() ||
             contents.savestate.empty() || !deviceProfileSupportsRam5(sessionDevice, contents.ramSize))) {
            cerr << "Device Emulator session requires its image and saved board state" << endl;
            return false;
        }
        if (sessionDevice == deviceTypeNokiaN900) {
            const auto got = [&](uint32_t kind, uint64_t bytes) {
                return std::count_if(contents.media.begin(), contents.media.end(), [&](const auto& media) {
                    return media.kind == kind && media.physicalSize == bytes && media.inserted && !media.writeProtected;
                }) == 1;
            };
            if (!NokiaN900Soc::KernelSize(contents.nor.data(), contents.nor.size()) ||
                !contents.nand.empty() || !contents.memory.empty() || contents.ramSize != profile->minRam ||
                contents.displayMode != int(profile->defaultDisplay) ||
                !got(frondMachine::kindNand, nokiaN900OneNandBytes5) ||
                !got(frondMachine::kindSd2, nokiaN900EmmcBytes5)) {
                cerr << "Nokia N900 session requires its kernel, OneNAND and internal eMMC" << endl;
                return false;
            }
        }
        if (sessionDevice == deviceTypeNokiaE90 &&
            (!NokiaE90Soc::MatchesFirmware(contents.nor.data(), contents.nor.size()) || !contents.nand.empty() ||
             !contents.memory.empty() || contents.ramSize != profile->minRam ||
             contents.displayMode != int(profile->defaultDisplay) ||
             std::count_if(contents.media.begin(), contents.media.end(), [](const auto& media) {
                 return media.kind == frondMachine::kindNand && media.physicalSize == nokiaE90OneNandBytes5;
             }) != 1)) {
            cerr << "Nokia E90 session requires its firmware and OneNAND file" << endl;
            return false;
        }
        if (deviceTypeIsN8x05(sessionDevice)) {
            const auto kernelSize = nokiaN8x0Firmware::kernelLength(contents.nor.data(), contents.nor.size());
            if (!kernelSize || kernelSize != contents.nor.size() || !contents.nand.empty() ||
                !contents.memory.empty() || contents.ramSize != profile->minRam ||
                contents.displayMode != int(profile->defaultDisplay) ||
                std::count_if(contents.media.begin(), contents.media.end(), [](const auto& media) {
                    return media.kind == frondMachine::kindNand && media.physicalSize == nokiaN8x0OneNandBytes5;
                }) != 1) {
                cerr << "Nokia N800 or N810 session requires its kernel and OneNAND file" << endl;
                return false;
            }
        }
        if (sessionDevice == deviceTypeNokia770) {
            const auto kernelSize = nokia770Firmware::kernelLength(contents.nor.data(), contents.nor.size());
            if (!kernelSize || kernelSize != contents.nor.size() || !contents.nand.empty() ||
                !contents.memory.empty() ||
                contents.ramSize != profile->minRam ||
                contents.displayMode != int(profile->defaultDisplay) ||
                std::count_if(contents.media.begin(), contents.media.end(), [](const auto& media) {
                    return media.kind == frondMachine::kindNand && media.physicalSize == nokia770NandBytes5;
                }) != 1) {
                cerr << "Nokia 770 session requires its kernel and NAND file" << endl;
                return false;
            }
        }
        const bool ipaq210 = sessionDevice == deviceTypeIpaq210;
        if (ipaq210 && (!contents.nor.empty() || !contents.nand.empty() ||
                        contents.memory.size() != ipaq210Boot::ddrSize || contents.ramSize != ipaq210Boot::ddrSize ||
                        contents.displayMode != int(DisplayMode::mode_480x640) || contents.savestate.empty() ||
                        std::count_if(contents.media.begin(), contents.media.end(), [](const auto& media) {
                            return media.kind == frondMachine::kindNand && media.physicalSize == ipaq210Nand::flashBytes;
                        }) != 1)) {
            cerr << "HP iPAQ 210 session requires its NAND file, 128 MiB RAM and complete machine state" << endl;
            return false;
        }
        const bool siboSession = deviceTypeIsSibo5(sessionDevice);
        if (siboSession) {
            const auto* firmware = sibo::detectFirmware(contents.nor.data(), contents.nor.size());
            const bool romOk = (firmware && firmware->type == sessionDevice) ||
                (anySession && sibo::romLayout(sessionDevice, contents.nor.data(), contents.nor.size()));
            if (!romOk || !deviceProfileSupportsRam5(sessionDevice, contents.ramSize) ||
                contents.memory.size() != contents.ramSize || !contents.savestate.empty() ||
                !contents.nand.empty() || !contents.media.empty()) {
                cerr << "SIBO session requires matching firmware and a complete RAM image" << endl;
                return false;
            }
        }
        sessionAnyFirmware = records.anyFirmware;
        sessionMdeProfile = records.mdeProfile;
        sessionSavedAt = records.savedAt;
        sessionLoaderLanguage = records.loaderLanguage;
        sessionEnglish = records.english;
        if (!records.microdrive.empty() && (deviceTypeIsZaurus5(sessionDevice) || deviceTypeHasMicrodrive5(sessionDevice))) {
            if (!deviceTypeHasMicrodrive5(sessionDevice)) return false;
            if (!frondNative::validMicrodriveToken(records.microdrive)) return false;
            frondNative::microdriveGeneration() = records.microdrive;
        }
        ramSize = contents.ramSize;
        if (ramSize == 0) ramSize = ramSizeFromMemorySize(contents.memory.size());
        displayMode = static_cast<DisplayMode>(contents.displayMode);
        copy(nor, contents.nor.size(), contents.nor.data());
        copy(nand, contents.nand.size(), contents.nand.data());
        nandFromMalloc = true;
        for (const auto& media : contents.media) {
            if (media.kind != frondMachine::kindNand) continue;
            if (sessionDevice == deviceTypeCasioBe300 || nandMedia || nand.data) {
                cerr << "session NAND is described twice" << endl;
                return false;
            }
            nandMedia = media;
            nand.size = media.physicalSize;
        }
        copy(ram, contents.memory.size(), contents.memory.data());
        copy(savestate, contents.savestate.size(), contents.savestate.data());
        bool hasSd = false;
        for (const auto& media : contents.media)
            if (media.kind == frondMachine::kindSd) hasSd = true;
        if (hasSd) {
            if (profile->sdMax == 0 && !geos && !deviceTypeIsPsionThera5(profile->deviceType)) {
                cerr << "session SD card is not supported by device profile" << endl;
                return false;
            }
            if (options.sd) {
                cerr << "session already contains an SD card" << endl;
                return false;
            }
            for (const auto& media : contents.media)
                if (media.kind == frondMachine::kindSd &&
                    !frondNative::sdImageFits(profile->deviceType, media.physicalSize)) {
                    cerr << "session SD card is not supported by device profile" << endl;
                    return false;
                }
            if (!frondNative::attachFolderMedia(contents, folder, frondMachine::kindSd)) {
                cerr << "session SD sidecar is missing or unreadable" << endl;
                return false;
            }
            embeddedCard = true;
        }
        // A classic stick's size must be one the device takes.
        for (const auto& media : contents.media) {
            if (media.kind != frondMachine::kindMs) continue;
            if (media.logicalSize & 0xfffff || !deviceProfileMsSizeValid5(profile->deviceType, media.logicalSize >> 20)) {
                cerr << "session Memory Stick is not supported by device profile" << endl;
                return false;
            }
        }
        // A Memory Stick Pro opens into the SD card store; the controller takes it after the SoC is made.
        for (const auto& media : contents.media) {
            if (media.kind != frondMachine::kindMsPro) continue;
            if (hasSd || !deviceProfileMsProSizeValid5(profile->deviceType, media.physicalSize >> 20)) {
                cerr << "session Memory Stick Pro is not supported by device profile" << endl;
                return false;
            }
            if (!frondNative::attachFolderMedia(contents, folder, frondMachine::kindMsPro)) {
                cerr << "session Memory Stick Pro sidecar is missing or unreadable" << endl;
                return false;
            }
            embeddedCard = true;
            msProCard = true;
        }
        // The Zodiac's second SD slot opens into its own card store, and goes in before the state loads.
        for (const auto& media : contents.media) {
            if (media.kind != frondMachine::kindSd2) continue;
            const bool n900 = profile->deviceType == deviceTypeNokiaN900;
            const bool internal = profile->deviceType == deviceTypeNokiaN810;
            const bool valid = n900 ? media.inserted && !media.writeProtected && media.physicalSize == nokiaN900EmmcBytes5
                : internal ? media.physicalSize == (2ull << 30)
                : deviceProfileSdSizeValid5(profile->deviceType, media.physicalSize);
            if (deviceProfileCardSlotCount5(*profile) < 2 || !valid) {
                cerr << "session second SD card is not supported by device profile" << endl;
                return false;
            }
            if (!frondNative::attachFolderMedia(contents, folder, frondMachine::kindSd2)) {
                cerr << "session second SD sidecar is missing or unreadable" << endl;
                return false;
            }
            secondCardIn = media.inserted;
            frondNative::slotCards().sd2Protected = media.writeProtected;
        }
        for (const auto& media : contents.media) {
            if (media.kind != frondMachine::kindCf) continue;
            if (!deviceTypeHasCompactFlash5(profile->deviceType) || options.compactFlash ||
                !frondSdFile::validClassicSize(media.physicalSize) ||
                !frondNative::attachFolderMedia(contents, folder, frondMachine::kindCf)) {
                cerr << "session CF card is unsupported, missing or unreadable" << endl;
                return false;
            }
            cfIn = media.inserted;
            frondNative::slotCards().cfProtected = media.writeProtected;
        }
        for (const auto& media : contents.media) {
            if (media.kind != frondMachine::kindJacketCf) continue;
            if (profile->deviceType != deviceTypeTosa || options.tosaJacketCf ||
                !frondNative::attachFolderMedia(contents, folder, frondMachine::kindJacketCf)) {
                cerr << "session jacket CF card is unsupported, missing or unreadable" << endl;
                return false;
            }
            jacketCfIn = media.inserted;
            frondNative::slotCards().jacketCfProtected = media.writeProtected;
        }
        cfSwapped = contents.cfSwapped;
        if (cfSwapped && std::filesystem::exists(folder / frondMachine::cfSibling))
            frondNative::noteTakenOut(frondMachine::cfSibling, true);
        // What the slots carry outside the card store, kept to the next save.
        for (const auto& media : contents.media) {
            if (media.kind == frondMachine::kindSd) {
                frondNative::slotCards().sdProtected = media.writeProtected;
                sdInsertOnSwap = media.inserted;
            }
            if (media.kind == frondMachine::kindMs) frondNative::msOpened(media.identity, media.contentGeneration);
            if (media.kind == frondMachine::kindMs || media.kind == frondMachine::kindMsPro) msProtect = media.writeProtected;
        }
        sdSwapped = contents.sdSwapped;
        sd2Swapped = contents.sd2Swapped;
        msSwapped = contents.msSwapped;
        if (sessionDevice == deviceTypeCasioBe300 || geos || rita || helen || linda || x51v || hplx || sa1110 || siboSession || ipaq210 || clieRom || sessionDevice == deviceTypeMicrosoftDeviceEmulator ||
            sessionDevice == deviceTypeNokia770 || profile->cohort == DeviceCohort5::magiccapRom) return true;
        if (profile->board == DeviceBoard5::s3c2442Rx5915) {
            // The kernel region, the flash and, once saved, the machine state, which holds SDRAM.
            if (!nor.size || !nandMedia || nandMedia->physicalSize != MdocH1::imageBytes || contents.nand.size() ||
                ram.size) {
                cerr << "HP iPAQ rx5915 session requires its kernel and flash" << endl;
                return false;
            }
            // Its flash is checked whole, so a damaged one is refused before the machine starts.
            if (frondMachine::checkSdSibling(folder / frondMachine::nandSibling, *nandMedia, true) !=
                frondMachine::SiblingStatus::ok) {
                cerr << "HP iPAQ rx5915: the flash in nand.frondnand is damaged" << endl;
                return false;
            }
            return true;
        }
        if (profile->detect == DeviceDetect5::h4350Updater) {
            if (nor.size || nand.size != H4350Doc::rawBytes || !ram.size || !savestate.size) {
                cerr << "HP iPAQ h4350 session requires its DiskOnChip, RAM and saved machine state" << endl;
                return false;
            }
            return true;
        }
        if (profile->detect == DeviceDetect5::treoUpdater) {
            if (!(treo650Firmware::isIpl(static_cast<const uint8_t*>(nor.data), nor.size) ||
                  (anySession && treo650Firmware::iplLayout(nor.size))) ||
                nand.size != treo650DiskOnChipBytes5 || !ram.size || !savestate.size) {
                cerr << "Palm Treo 650 session requires its IPL, DiskOnChip and saved machine state" << endl;
                return false;
            }
            return true;
        }
        if (profile->detect == DeviceDetect5::tungstenT5Updater) {
            if (!tungstenT5Firmware::IsIplSize(nor.size) || nand.size != tungstenT5Firmware::flashBytes || !ram.size ||
                !savestate.size) {
                cerr << "Palm Tungsten T5 session requires its boot block, DiskOnChip and saved machine state" << endl;
                return false;
            }
            return true;
        }
        if (profile->detect == DeviceDetect5::lifeDriveUpdater) {
            if (!lifeDriveFirmware::IsNor(static_cast<const uint8_t*>(nor.data), nor.size) || nand.size || !ram.size ||
                !savestate.size) {
                cerr << "Palm LifeDrive session requires its boot flash and saved machine state" << endl;
                return false;
            }
            return true;
        }
        if (profile->detect == DeviceDetect5::treo700pUpdater) {
            if (treo700pFirmware::IdentifyNor(static_cast<const uint8_t*>(nor.data), nor.size) != sessionDevice ||
                nand.size != treo700pFirmware::nandBytes || !ram.size || !savestate.size) {
                cerr << profile->displayName << " session requires its NOR, NAND and saved machine state" << endl;
                return false;
            }
            return true;
        }
        if (profile->detect == DeviceDetect5::treo680Updater || profile->detect == DeviceDetect5::centroArchive) {
            const auto ownIpl = profile->detect == DeviceDetect5::centroArchive ? treo680Firmware::IsCentroIpl : treo680Firmware::IsIpl;
            if (!(ownIpl(static_cast<const uint8_t*>(nor.data), nor.size) || (anySession && nor.size == treo680Firmware::iplBytes)) ||
                nand.size != treo680Firmware::flashBytes || !ram.size || !savestate.size) {
                cerr << profile->displayName << " session requires its boot block, DiskOnChip and saved machine state" << endl;
                return false;
            }
            return true;
        }
        if (profile->detect == DeviceDetect5::epocRom) {
            const auto epocKind = deviceProfileEpocRom5(static_cast<const uint8_t*>(nor.data), nor.size);
            if (!deviceProfileTakesEpocRom5(sessionDevice, epocKind) &&
                !((options.anyFirmware || sessionAnyFirmware) && deviceProfileAnyEpocRom(epocKind))) {
                cerr << "session device profile does not match ROM" << endl;
                return false;
            }
            return true;
        }
        if (profile->detect == DeviceDetect5::nandBoot) {
            if (nor.size || ram.size || !savestate.size) {
                cerr << "Palm Z22 session requires NAND and complete machine state" << endl;
                return false;
            }
            return true;
        }
        if (sessionDevice == deviceTypeA300) {
            if (nand.size || nor.size != a300Firmware::norBytes ||
                !a300Firmware::IsStock(static_cast<const uint8_t*>(nor.data), nor.size)) {
                cerr << "Sharp Zaurus SL-A300 session requires its stock NOR" << endl;
                return false;
            }
            return true;
        }
        if (deviceTypeIsN8x05(sessionDevice) || sessionDevice == deviceTypeNokiaN900 || sessionDevice == deviceTypeNokiaE90) return true;
        romInfo = RomInfo5(nor.data, nor.size);
        if (!options.anyFirmware && !sessionAnyFirmware && !deviceTypeIsZaurusNand5(sessionDevice) && profile->detect != DeviceDetect5::norSize &&
            !deviceProfileTakesArmRom5(sessionDevice, romInfo.GetDeviceType())) {
            cerr << "session device profile does not match ROM" << endl;
            return false;
        }
        return true;
    }

    bool readSession(const Options& options, Buffer& nor, Buffer& nand, Buffer& ram,
                     Buffer& savestate, uint32_t& ramSize, RomInfo5& romInfo,
                     optional<DisplayMode>& displayMode, DeviceType5& requestedDevice,
                     DeviceType5& sessionDevice, bool& embeddedCard, std::string& sessionFolder,
                     std::optional<clieHheFirmware::RomImage>& clieRom, std::vector<uint8_t>& newtonRom,
                     std::vector<uint8_t>& newtonState, bool& newtonOtherFirmware) {
        const std::filesystem::path path(options.norOrSession);
        frondSession::Contents contents;
        std::filesystem::path folder;
        const std::filesystem::path work = options.workFolder ? *options.workFolder : std::string();
        frondSession::CardSwap swap;
        const auto readCardIdentity = [](const optional<string>& text, bool protect, const char* flag,
                                         frondSession::CardSwapSlot& slot) {
            if (text && !frondNative::parseIdentityHex(*text, slot.identity)) {
                cerr << flag << " takes the card's identity as 64 hex digits" << endl;
                return false;
            }
            slot.identityGiven = text.has_value();
            slot.writeProtected = protect;
            return true;
        };
        if (!readCardIdentity(options.cardIdentity, options.cardProtected, "--card-identity", swap.first) ||
            !readCardIdentity(options.sd2CardIdentity, options.sd2CardProtected, "--sd2-card-identity", swap.second))
            return false;
        if (frondSession::loadPath(path, contents, folder, frondSession::msPhysicalBytes, work,
                                   options.cardSwap ? &swap : nullptr)) {
            sessionFolder = folder.string();
            for (const auto device : {deviceTypeNewtonJ1, deviceTypeNewtonOmp, deviceTypeSharpPi7000, deviceTypeSiemensNotePhone,
                                      deviceTypeNewtonMp110, deviceTypeNewtonMp120, deviceTypeMotorolaMarco,
                                      deviceTypeNewtonMp130, deviceTypeEmate300, deviceTypeNewtonMp2000,
                                      deviceTypeNewtonMp2100}) {
                if (contents.deviceName != deviceName5(device)) continue;
                if (requestedDevice != deviceTypeInvalid && requestedDevice != device) {
                    cerr << "--device doesn't match the MessagePad session" << endl;
                    return false;
                }
                const auto image = newtonImage::Inspect(contents.nor.data(), contents.nor.size());
                const bool allowOther = options.anyFirmware || frondNative::parseSessionMetadata(contents.metadata).anyFirmware;
                if (!image.bootable(allowOther) || image.device != device ||
                    contents.savestate.empty() || !contents.memory.empty() || !contents.nand.empty() ||
                    !contents.media.empty()) {
                    cerr << "invalid MessagePad session" << endl;
                    return false;
                }
                if (!deviceProfileSupportsRam5(device, contents.ramSize)) {
                    cerr << "invalid MessagePad memory size" << endl;
                    return false;
                }
                sessionDevice = device;
                ramSize = contents.ramSize;
                newtonRom = std::move(contents.nor);
                newtonState = std::move(contents.savestate);
                newtonOtherFirmware = image.otherFirmware();
                return true;
            }
            return applySession(contents, folder, nor, nand, ram, savestate, ramSize, romInfo,
                                displayMode, requestedDevice, sessionDevice, embeddedCard, options, clieRom);
        }

        // A folder that didn't load is not read as a file. When it holds a card file, that is the
        // likely cause: a card the session doesn't describe.
        std::error_code folderEc;
        if (std::filesystem::is_directory(path, folderEc)) {
            bool cardFile = false;
            for (const auto& entry : std::filesystem::directory_iterator(path, folderEc)) {
                const auto extension = entry.path().extension().string();
                if (extension == ".frondsd" || extension == ".frondms" || extension == ".frondmsp") cardFile = true;
            }
            const bool flash = std::filesystem::exists(path / "nand.frondnand", folderEc);
            cerr << "session folder " << path.string() << " did not load"
                 << (cardFile ? "; a card file in it must be one the session has"
                              : flash ? "; a file in it is damaged, or the flash isn't this session's" : "") << endl;
            return false;
        }

        size_t norOrSessionLen{0};
        unique_ptr<uint8_t[]> norOrSessionData;
        if (!util::ReadFile(options.norOrSession, norOrSessionData, norOrSessionLen)) return false;

        if (path.extension() == ".001" && norOrSessionLen == communicatorImage::pieceBytes[0]) {
            std::array<communicatorImage::Bytes, 3> pieces;
            pieces.front().assign(norOrSessionData.get(), norOrSessionData.get() + norOrSessionLen);
            for (size_t i = 1; i < pieces.size(); ++i) {
                auto sibling = path;
                sibling.replace_extension(i == 1 ? ".002" : ".003");
                ifstream part(sibling, ios::binary | ios::ate);
                if (part.tellg() != std::streamoff(communicatorImage::pieceBytes[i])) {
                    cerr << communicatorImage::error(communicatorImage::Status::invalidPieces) << endl;
                    return false;
                }
                pieces[i].resize(communicatorImage::pieceBytes[i]);
                if (!part.seekg(0).read(reinterpret_cast<char*>(pieces[i].data()), pieces[i].size())) {
                    cerr << "Could not read " << sibling << endl;
                    return false;
                }
            }
            auto image = communicatorImage::importPieces(pieces);
            if (const auto* message = communicatorImage::error(image.detection.status)) {
                cerr << message << endl;
                return false;
            }
            norOrSessionLen = image.osFlash.size();
            norOrSessionData = std::make_unique<uint8_t[]>(norOrSessionLen);
            std::copy(image.osFlash.begin(), image.osFlash.end(), norOrSessionData.get());
        }

        if (SessionFile5::IsSessionFile(norOrSessionLen, norOrSessionData.get())) {
            const auto* bytes = norOrSessionData.get();
            const uint32_t version =
                uint32_t(bytes[4]) | (uint32_t(bytes[5]) << 8) | (uint32_t(bytes[6]) << 16) |
                (uint32_t(bytes[7]) << 24);
            if (version < SessionFile5::kVersionV6) {
                SessionFile5 sessionFile;
                sessionFile.Deserialize(norOrSessionLen, bytes);
                return false;
            }
            cerr << "invalid session image" << endl;
            return false;
        }
        if (requestedDevice == deviceTypeInvalid || deviceTypeIsNewton5(requestedDevice)) {
            const auto newton = newtonImage::Inspect(norOrSessionData.get(), norOrSessionLen, &newtonRom);
            const bool runsNewton = newtonImage::RunsRunt(newton.device) || newtonImage::RunsVoyager(newton.device);
            if (newton.bootable(options.anyFirmware) && runsNewton &&
                (requestedDevice == deviceTypeInvalid || requestedDevice == newton.device)) {
                sessionDevice = newton.device;
                newtonOtherFirmware = newton.otherFirmware();
                return true;
            }
            if (newton.bootable(options.anyFirmware) && runsNewton) {
                cerr << "--device doesn't match the Newton firmware" << endl;
                return false;
            }
            if (newton.status != newtonImage::Status::unrelated || deviceTypeIsNewton5(requestedDevice)) {
                cerr << newtonImage::Error(newton.status) << endl;
                return false;
            }
        }
        if (requestedDevice == deviceTypeCasioBe300) {
            unique_ptr<uint8_t[]> flash;
            size_t size{};
            if (norOrSessionLen != 16384 || !options.nand || !util::ReadFile(options.nand, flash, size)) {
                cerr << "The BE-300 needs its boot ROM and NAND image." << endl;
                return false;
            }
            nor = {norOrSessionLen, norOrSessionData.release()};
            nand = {size, flash.release()};
            return true;
        }
        if (requestedDevice == deviceTypeInvalid || requestedDevice == deviceTypePsionNetBook) {
            if (auto flash = frondNative::psionNetBookZipMember(norOrSessionData.get(), norOrSessionLen, psionNetBookBootFlash5)) {
                norOrSessionLen = psionNetBookBootFlash5.bytes;
                norOrSessionData = std::move(flash);
            } else if (frondNative::psionNetBookPayload(norOrSessionData.get(), norOrSessionLen, psionNetBookOs5) ||
                       frondNative::psionNetBookZipMember(norOrSessionData.get(), norOrSessionLen, psionNetBookOs5)) {
                cerr << "The netBook starts from nb_bl_v011.bin or netbook.zip. Pass the OS image with --psion-os." << endl;
                return false;
            }
        }
        const auto* image = norOrSessionData.get();
        const auto* requestedProfile = deviceProfile5(requestedDevice);
        const std::string_view coreFile(reinterpret_cast<const char*>(image), norOrSessionLen);
        if (requestedDevice == deviceTypeNokiaE90 ||
            (requestedDevice == deviceTypeInvalid && norOrSessionLen && image[0] == 0xb2 &&
             nokiaE90Image::LooksLikeCore(coreFile))) {
            if (options.nand) {
                cerr << "Nokia E90 firmware needs its core, language pack and user disk." << endl;
                return false;
            }
            unique_ptr<uint8_t[]> language, user;
            size_t languageSize{}, userSize{};
            if (options.nokiaLanguage && !util::ReadFile(options.nokiaLanguage, language, languageSize)) return false;
            if (options.nokiaUser && !util::ReadFile(options.nokiaUser, user, userSize)) return false;
            try {
                nokiaE90Image::Firmware firmware;
                const auto status = nokiaE90Image::Import(
                    coreFile, std::string_view(reinterpret_cast<const char*>(language.get()), languageSize),
                    std::string_view(reinterpret_cast<const char*>(user.get()), userSize), firmware);
                if (status != nokiaE90Image::Status::accepted) {
                    cerr << nokiaE90Image::Error(status) << endl;
                    return false;
                }
                const auto packed = NokiaE90Soc::PackFirmware(firmware);
                auto firmwareBytes = std::make_unique<uint8_t[]>(packed.size());
                std::copy(packed.begin(), packed.end(), firmwareBytes.get());
                auto disk = std::make_unique<uint8_t[]>(firmware.oneNand.size());
                std::copy(firmware.oneNand.begin(), firmware.oneNand.end(), disk.get());
                nor = {packed.size(), firmwareBytes.release()};
                nand = {firmware.oneNand.size(), disk.release()};
            } catch (const std::bad_alloc&) {
                cerr << "There isn't enough memory to read the Nokia E90 firmware." << endl;
                return false;
            }
            requestedDevice = deviceTypeNokiaE90;
            return true;
        }
        const auto lindaModel = nokia9210Firmware::identify(image, norOrSessionLen);
        if (deviceTypeIsLinda5(requestedDevice) ||
            (requestedDevice == deviceTypeInvalid && lindaModel != nokia9210Firmware::Model::unknown)) {
            if (requestedDevice == deviceTypeInvalid)
                requestedDevice = lindaModel == nokia9210Firmware::Model::nokia9210 ? deviceTypeNokia9210 : deviceTypeNokia9210i;
            if (options.nand || options.nokiaLanguage || options.nokiaUser ||
                !LindaSoc::Matches(requestedDevice, image, norOrSessionLen)) {
                cerr << "This communicator needs one packed NOR image for the selected model." << endl;
                return false;
            }
            nor = {norOrSessionLen, norOrSessionData.release()};
            return true;
        }
        const bool namedNokiaS80 = deviceTypeIsNokiaS80v25(requestedDevice);
        if (namedNokiaS80 || options.nokiaLanguage || options.nokiaUser ||
            (norOrSessionLen && image[0] == 0xa2 && nokiaS80Image::LooksLikeCore(coreFile))) {
            if (options.nand || (requestedDevice != deviceTypeInvalid && !namedNokiaS80)) {
                cerr << "Nokia Communicator firmware needs its core, language pack and user disk." << endl;
                return false;
            }
            unique_ptr<uint8_t[]> language, user;
            size_t languageSize{}, userSize{};
            if (options.nokiaLanguage && !util::ReadFile(options.nokiaLanguage, language, languageSize)) return false;
            if (options.nokiaUser && !util::ReadFile(options.nokiaUser, user, userSize)) return false;
            nokiaS80Image::Firmware firmware;
            auto wanted = nokiaS80Image::Model::unknown;
            if (requestedDevice == deviceTypeNokia9300) wanted = nokiaS80Image::Model::nokia9300;
            if (requestedDevice == deviceTypeNokia9500) wanted = nokiaS80Image::Model::nokia9500;
            if (requestedDevice == deviceTypeNokia9300i) wanted = nokiaS80Image::Model::nokia9300i;
            const auto status = nokiaS80Image::Import(
                coreFile, std::string_view(reinterpret_cast<const char*>(language.get()), languageSize),
                std::string_view(reinterpret_cast<const char*>(user.get()), userSize),
                wanted, firmware);
            if (status != nokiaS80Image::Status::accepted) {
                cerr << nokiaS80Image::Error(status) << endl;
                return false;
            }
            const auto packed = HelenSoc::PackFirmware(firmware);
            if (packed.empty()) {
                cerr << "The Nokia firmware doesn't fit its disk." << endl;
                return false;
            }
            switch (firmware.model) {
                case nokiaS80Image::Model::nokia9500: requestedDevice = deviceTypeNokia9500; break;
                case nokiaS80Image::Model::nokia9300i: requestedDevice = deviceTypeNokia9300i; break;
                default: requestedDevice = deviceTypeNokia9300; break;
            }
            auto firmwareBytes = std::make_unique<uint8_t[]>(packed.size());
            std::copy(packed.begin(), packed.end(), firmwareBytes.get());
            nor = {packed.size(), firmwareBytes.release()};
            return true;
        }
        // The rx5915 starts from its OS disk. Its root store is named and refused.
        rx5915Image::Info rx5915;
        const auto rx5915Status = rx5915Image::Inspect(image, norOrSessionLen, &rx5915);
        if (rx5915Status == rx5915Image::Status::accepted &&
            (requestedDevice == deviceTypeInvalid || requestedDevice == deviceTypeRx5915)) {
            if (options.nand) {
                cerr << "The HP iPAQ rx5915 takes one firmware image." << endl;
                return false;
            }
            requestedDevice = deviceTypeRx5915;
            nor = {norOrSessionLen, norOrSessionData.release()};
            return true;
        }
        if (requestedDevice == deviceTypeRx5915 || rx5915Status == rx5915Image::Status::accepted ||
            (rx5915Status == rx5915Image::Status::userStore && requestedDevice == deviceTypeInvalid)) {
            cerr << rx5915Image::Message(rx5915Status, rx5915) << endl;
            return false;
        }
        const bool namedP900 = requestedDevice == deviceTypeSonyEricssonP900;
        const bool namedP800 = requestedDevice == deviceTypeSonyEricssonP800;
        const bool namedP910 = requestedDevice == deviceTypeSonyEricssonP910;
        const bool p900Parts = options.p900Rolf || options.p900CDrive;
        const std::string_view p900Core(reinterpret_cast<const char*>(image), norOrSessionLen);
        if (namedP900 || namedP800 || namedP910 || p900Parts) {
            if (options.nand || (requestedDevice != deviceTypeInvalid && !namedP900 && !namedP800 && !namedP910)) {
                cerr << "Sony Ericsson firmware requires its matching core, language pack and C: drive image." << endl;
                return false;
            }
            unique_ptr<uint8_t[]> rolf, cDrive;
            size_t rolfSize{}, cDriveSize{};
            if (options.p900Rolf && !util::ReadFile(options.p900Rolf, rolf, rolfSize)) return false;
            if (options.p900CDrive && !util::ReadFile(options.p900CDrive, cDrive, cDriveSize)) return false;
            const auto bytes = [](const unique_ptr<uint8_t[]>& data, size_t size) {
                return data ? std::string_view(reinterpret_cast<const char*>(data.get()), size)
                            : std::string_view{};
            };
            p900Image::Firmware firmware;
            const auto language = bytes(rolf, rolfSize);
            const auto disk = bytes(cDrive, cDriveSize);
            const auto status = namedP910 ? p900Image::ImportP910(p900Core, language, disk, firmware)
                               : namedP800 ? p900Image::ImportP800(p900Core, language, disk, firmware)
                                           : p900Image::Import(p900Core, language, disk, options.anyFirmware, firmware);
            if (status != p900Image::Status::accepted) {
                cerr << (namedP910 ? p900Image::ErrorP910(status)
                         : namedP800 ? p900Image::ErrorP800(status) : p900Image::Error(status)) << endl;
                return false;
            }
            requestedDevice = namedP910 ? deviceTypeSonyEricssonP910
                             : namedP800 ? deviceTypeSonyEricssonP800 : deviceTypeSonyEricssonP900;
            const auto packed = RitaSoc::PackFirmware(requestedDevice, std::move(firmware));
            auto firmwareBytes = std::make_unique<uint8_t[]>(packed.size());
            std::copy(packed.begin(), packed.end(), firmwareBytes.get());
            nor = {packed.size(), firmwareBytes.release()};
            return true;
        }
        const auto p900Status = p900Image::InspectCore(p900Core, options.anyFirmware);
        if (p900Status == p900Image::Status::accepted) {
            cerr << "Sony Ericsson P900 requires --p900-rolf (.pd2) and --p900-cdrive (.pd3)." << endl;
            return false;
        }
        if (p900Status == p900Image::Status::otherFirmware || p900Status == p900Image::Status::wrongModel ||
            p900Status == p900Image::Status::accessoryFirmware) {
            cerr << p900Image::Error(p900Status) << endl;
            return false;
        }
        const auto geos = communicatorImage::inspect(image, norOrSessionLen);
        if (isNokiaGeosRunner(geos.device)) {
            if (options.nand || (requestedDevice != deviceTypeInvalid && requestedDevice != geos.device)) {
                cerr << "Nokia GEOS Communicators require one matching PDA flash image" << endl;
                return false;
            }
            nor = {norOrSessionLen, norOrSessionData.release()};
            requestedDevice = geos.device;
            return true;
        }
        if (isNokiaGeosRunner(requestedDevice)) {
            cerr << "Choose qualified PDA flash for the selected Nokia Communicator" << endl;
            return false;
        }
        const auto magiccap = magiccapImage::Inspect(image, norOrSessionLen);
        using MagicCapStatus = magiccapImage::Status;
        if (magiccap.status == MagicCapStatus::accepted ||
            (magiccap.status == MagicCapStatus::otherFirmware && options.anyFirmware)) {
            if (options.nand || (requestedDevice != deviceTypeInvalid && requestedDevice != magiccap.device)) {
                cerr << "Magic Cap requires one matching ROM image" << endl;
                return false;
            }
            nor = {norOrSessionLen, norOrSessionData.release()};
            requestedDevice = magiccap.device;
            return true;
        }
        if (magiccap.status != MagicCapStatus::unrelated) {
            cerr << (magiccap.status == MagicCapStatus::otherFirmware
                         ? "This Magic Cap ROM needs --any-firmware."
                         : magiccapImage::Error(magiccap.status)) << endl;
            return false;
        }
        if (requestedProfile && requestedProfile->cohort == DeviceCohort5::magiccapRom) {
            cerr << "Choose a known Magic Cap ROM." << endl;
            return false;
        }
        if (requestedDevice == deviceTypeInvalid || requestedDevice == deviceTypeAximX51v) {
            std::vector<uint8_t> disk;
            const auto status = x51vImage::Inspect(image, norOrSessionLen, options.anyFirmware, &disk);
            if (status == x51vImage::Status::accepted) {
                if (options.nand) {
                    cerr << "The Dell Axim X51v takes one firmware image." << endl;
                    return false;
                }
                if (!disk.empty()) {
                    norOrSessionData = std::make_unique<uint8_t[]>(disk.size());
                    std::copy(disk.begin(), disk.end(), norOrSessionData.get());
                    norOrSessionLen = disk.size();
                }
                requestedDevice = deviceTypeAximX51v;
                nor = {norOrSessionLen, norOrSessionData.release()};
                return true;
            }
            if (requestedDevice == deviceTypeAximX51v ||
                status == x51vImage::Status::updater || status == x51vImage::Status::otherFirmware) {
                cerr << x51vImage::Error(status) << endl;
                return false;
            }
        }
        const bool namedCollie = requestedDevice == deviceTypeZaurusCollie;
        if (namedCollie || requestedDevice == deviceTypeInvalid) {
            if (zaurusCollieImage::Matches(image, norOrSessionLen) && !options.nand) {
                requestedDevice = deviceTypeZaurusCollie;
                nor = {norOrSessionLen, norOrSessionData.release()};
                return true;
            }
            if (namedCollie) {
                cerr << "Select one complete 16 MiB Sharp Zaurus SL-5500 NOR image." << endl;
                return false;
            }
        }
        const bool namedJornada820 = requestedDevice == deviceTypeHpJornada820;
        if (namedJornada820 || requestedDevice == deviceTypeInvalid) {
            const auto status = jornada820Image::Inspect(image, norOrSessionLen);
            if (status == jornada820Image::Status::accepted) {
                if (options.nand) {
                    cerr << "The HP Jornada 820 takes one firmware image." << endl;
                    return false;
                }
                requestedDevice = deviceTypeHpJornada820;
                nor = {norOrSessionLen, norOrSessionData.release()};
                return true;
            }
            if (namedJornada820 || status != jornada820Image::Status::unrelated) {
                const bool zip = status == jornada820Image::Status::unrelated &&
                                 jornada720Image::Inspect(image, norOrSessionLen) == jornada720Image::Status::jornada820Zip;
                cerr << (zip ? jornada820Image::zipError : jornada820Image::Error(status)) << endl;
                return false;
            }
        }
        const bool namedJornada = requestedProfile && requestedProfile->detect == DeviceDetect5::jornada720Rom;
        if (requestedDevice == deviceTypeInvalid || namedJornada) {
            const auto status = jornada720Image::Inspect(image, norOrSessionLen, options.anyFirmware);
            if (status == jornada720Image::Status::accepted) {
                if (options.nand) {
                    cerr << "The HP Jornada 720/728 takes one firmware image." << endl;
                    return false;
                }
                if (requestedDevice == deviceTypeInvalid) requestedDevice = deviceTypeHpJornada720;
                nor = {norOrSessionLen, norOrSessionData.release()};
                return true;
            }
            if (namedJornada || status != jornada720Image::Status::unrelated) {
                cerr << jornada720Image::Error(status) << endl;
                return false;
            }
        }
        // The Treo 600 takes its updater, or the flash image made from one.
        const bool treo600Updater = treo600Firmware::IsUpdater(image, norOrSessionLen);
        if (treo600Updater || (requestedDevice == deviceTypePalmTreo600 && norOrSessionLen != treo600Firmware::flashBytes &&
                               !options.anyFirmware)) {
            if (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypePalmTreo600) {
                cerr << "This updater is for the Palm Treo 600" << endl;
                return false;
            }
            if (options.nand) {
                cerr << "Palm Treo 600 has no NAND" << endl;
                return false;
            }
            vector<uint8_t> flash;
            const auto why = treo600Firmware::MakeFlash(image, norOrSessionLen, flash);
            if (!why.empty()) {
                cerr << "Palm Treo 600: " << why << endl;
                return false;
            }
            // From here it's read as the flash image.
            requestedDevice = deviceTypePalmTreo600;
            norOrSessionLen = flash.size();
            norOrSessionData = std::make_unique<uint8_t[]>(norOrSessionLen);
            std::copy(flash.begin(), flash.end(), norOrSessionData.get());
            image = norOrSessionData.get();
        }
        const bool namedClie = requestedProfile && requestedProfile->detect == DeviceDetect5::clieHheSplit;
        const bool archive = norOrSessionLen >= 4 && std::memcmp(image, "PK\x03\x04", 4) == 0;
        const bool namedNx = archive && deviceTypeIsClieNx5(requestedDevice);
        if (namedClie || namedNx || (requestedDevice == deviceTypeInvalid && archive)) {
            clieHheFirmware::RomImage firmware;
            string why;
            if (!clieHheFirmware::Build(image, norOrSessionLen, firmware, why, (namedClie || namedNx) && options.anyFirmware)) {
                if (namedClie || namedNx) cerr << "CLIÉ split ROM: " << why << endl;
                else cerr << "This ZIP isn't a Sony CLIÉ split ROM archive (" << why << "). Name the device with --device if it's firmware for another one." << endl;
                return false;
            }
            if (((namedClie || namedNx) && clieDevice(firmware.info.model) != requestedDevice) || options.nand) {
                cerr << "Give the matching CLIÉ split ROM archive as the only firmware file" << endl;
                return false;
            }
            requestedDevice = clieDevice(firmware.info.model);
            // Not offered yet; --any-firmware runs it for development.
            const auto* clieProfile = deviceProfile5(requestedDevice);
            if (clieProfile && (clieProfile->board == DeviceBoard5::imx1ClieTj || deviceTypeIsClieNx5(requestedDevice)) &&
                !clieProfile->frontend.available && !options.anyFirmware) {
                cerr << "The " << clieProfile->displayName << " isn't available yet." << endl;
                return false;
            }
            if (!clieHheFirmware::RunsFromFlash(firmware.info.model)) {
                nor = {norOrSessionLen, norOrSessionData.release()};
                clieRom = std::move(firmware);
                return true;
            }
            // From here the built NOR is read as a flat ROM, and sessions keep it that way.
            norOrSessionLen = firmware.bytes.size();
            norOrSessionData = std::make_unique<uint8_t[]>(norOrSessionLen);
            std::copy(firmware.bytes.begin(), firmware.bytes.end(), norOrSessionData.get());
            image = norOrSessionData.get();
        }
        const bool ipaqUpdate = norOrSessionLen == ipaq210Nand::imageBytes &&
            std::memcmp(image, "\x01\x01\x03\x00", 4) == 0 &&
            std::memcmp(image + 4, "HMIT", 4) == 0;
        if (requestedDevice == deviceTypeIpaq210 || ipaqUpdate) {
            if (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypeIpaq210) {
                cerr << "The iPAQ 210 update does not match the selected device" << endl;
                return false;
            }
            if (options.nand) {
                cerr << "Give HPImage.bin as the main input file for the iPAQ 210" << endl;
                return false;
            }
            const bool allowOther = options.anyFirmware && requestedDevice == deviceTypeIpaq210;
            vector<uint8_t> flash;
            string why;
            if (!ipaq210NandImage(image, norOrSessionLen, flash, why)) {
                cerr << "HP iPAQ 210: " << why << endl;
                return false;
            }
            if (!allowOther && frondSync::Sha256Hex(image, norOrSessionLen) != ipaq210Nand::firmwareSha256) {
                cerr << "HPImage.bin does not match the tested HP update" << endl;
                return false;
            }
            requestedDevice = deviceTypeIpaq210;
            auto data = make_unique<uint8_t[]>(flash.size());
            memcpy(data.get(), flash.data(), flash.size());
            nand = {flash.size(), data.release()};
            return true;
        }
        const bool mdeCandidate = deviceEmulator::IsImageCandidate(norOrSessionData.get(), norOrSessionLen, norOrSessionLen);
        if (requestedDevice == deviceTypeMicrosoftDeviceEmulator ||
            (requestedDevice == deviceTypeInvalid && mdeCandidate)) {
            string why;
            // --any-firmware takes an image built for the Device Emulator board that has no profile.
            string customWhy;
            if (deviceEmulator::Identify(norOrSessionData.get(), norOrSessionLen, why) ||
                (options.anyFirmware && deviceEmulator::IsCustomImage(norOrSessionData.get(), norOrSessionLen, customWhy))) {
                if (options.nand) {
                    cerr << "Microsoft Device Emulator uses a single image" << endl;
                    return false;
                }
                nor = {norOrSessionLen, norOrSessionData.release()};
                requestedDevice = deviceTypeMicrosoftDeviceEmulator;
                return true;
            }
            if (requestedDevice == deviceTypeMicrosoftDeviceEmulator) {
                cerr << why << endl;
                return false;
            }
        }
        const auto* siboFirmware = sibo::detectFirmware(norOrSessionData.get(), norOrSessionLen);
        if (siboFirmware || deviceTypeIsSibo5(requestedDevice)) {
            const bool matches = siboFirmware && (requestedDevice == deviceTypeInvalid || requestedDevice == siboFirmware->type);
            // --any-firmware takes another or an unknown ROM for the named model when its size and reset vector fit.
            const bool anySibo = !matches && options.anyFirmware && deviceTypeIsSibo5(requestedDevice) &&
                                 sibo::romLayout(requestedDevice, norOrSessionData.get(), norOrSessionLen);
            if (!matches && !anySibo) {
                cerr << "SIBO firmware does not match the selected device profile" << endl;
                return false;
            }
            if (options.nand) {
                cerr << "SIBO uses a single ROM image" << endl;
                return false;
            }
            if (!anySibo) requestedDevice = siboFirmware->type;
            cerr << "SIBO ROM SHA-256 " << frondSync::Sha256Hex(norOrSessionData.get(), norOrSessionLen) << endl;
            nor = {norOrSessionLen, norOrSessionData.release()};
            return true;
        }
        H4350Doc::ImageLayout h4350Layout;
        const bool h4350Image = !H4350Doc::InspectImage(norOrSessionData.get(), norOrSessionLen, h4350Layout);
        if (requestedDevice == deviceTypeH4350 || h4350Image) {
            if (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypeH4350) {
                cerr << "This DiskOnChip image is for the HP iPAQ h4350" << endl;
                return false;
            }
            if (options.nand) {
                cerr << "HP iPAQ h4350 takes a single raw DiskOnChip image" << endl;
                return false;
            }
            requestedDevice = deviceTypeH4350;
            nand = {norOrSessionLen, norOrSessionData.release()};
            return true;
        }
        // The LifeDrive takes its updater, or a boot flash made from one with --microdrive for the drive.
        const bool stockLifeDrive = lifeDriveFirmware::IsStockUpdater(image, norOrSessionLen);
        if (stockLifeDrive || requestedDevice == deviceTypePalmLifeDrive) {
            if (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypePalmLifeDrive) {
                cerr << "This updater is for the Palm LifeDrive" << endl;
                return false;
            }
            if (options.nand) {
                cerr << "Palm LifeDrive has no NAND" << endl;
                return false;
            }
            if (lifeDriveFirmware::IsNor(image, norOrSessionLen)) {
                if (!options.microdrive) {
                    cerr << "Palm LifeDrive: a boot flash image needs its drive with --microdrive" << endl;
                    return false;
                }
                nor = {norOrSessionLen, norOrSessionData.release()};
                return true;
            }
            if (!stockLifeDrive && !(options.anyFirmware && lifeDriveFirmware::IsUpdater(image, norOrSessionLen))) {
                cerr << "Palm LifeDrive requires its 2.0 updater" << endl;
                return false;
            }
            vector<uint8_t> flash;
            const auto why = lifeDriveFirmware::MakeMachine(image, norOrSessionLen, flash, lifeDriveDisk);
            if (!why.empty()) {
                cerr << "Palm LifeDrive: " << why << endl;
                return false;
            }
            auto copy = make_unique<uint8_t[]>(flash.size());
            memcpy(copy.get(), flash.data(), flash.size());
            nor = {flash.size(), copy.release()};
            requestedDevice = deviceTypePalmLifeDrive;
            return true;
        }
        // The T5 takes its updater, or a boot block with a DiskOnChip image made from one. --any-firmware takes
        // another version of the updater.
        const bool stockT5 = tungstenT5Firmware::IsStockUpdater(image, norOrSessionLen);
        if (stockT5 || requestedDevice == deviceTypePalmTungstenT5) {
            if (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypePalmTungstenT5) {
                cerr << "This updater is for the Palm Tungsten T5" << endl;
                return false;
            }
            if (options.nand) {
                size_t flashSize{};
                std::unique_ptr<uint8_t[]> flash;
                if (!tungstenT5Firmware::IsIplSize(norOrSessionLen) || !util::ReadFile(options.nand, flash, flashSize) ||
                    !tungstenT5Firmware::IsBootImage(flash.get(), flashSize)) {
                    cerr << "Palm Tungsten T5: invalid boot block or DiskOnChip image" << endl;
                    return false;
                }
                nor = {norOrSessionLen, norOrSessionData.release()};
                nand = {flashSize, flash.release()};
                requestedDevice = deviceTypePalmTungstenT5;
                return true;
            }
            if (!stockT5 && !(options.anyFirmware && tungstenT5Firmware::IsUpdater(image, norOrSessionLen))) {
                cerr << "Palm Tungsten T5 requires its 1.1 updater" << endl;
                return false;
            }
            vector<uint8_t> ipl, flash;
            const auto why = tungstenT5Firmware::MakeMachine(image, norOrSessionLen, ipl, flash);
            if (!why.empty()) {
                cerr << "Palm Tungsten T5: " << why << endl;
                return false;
            }
            const auto own = [](const vector<uint8_t>& bytes) {
                auto copy = make_unique<uint8_t[]>(bytes.size());
                memcpy(copy.get(), bytes.data(), bytes.size());
                return copy.release();
            };
            nor = {ipl.size(), own(ipl)};
            nand = {flash.size(), own(flash)};
            requestedDevice = deviceTypePalmTungstenT5;
            return true;
        }
        const auto give = [](const vector<uint8_t>& from) {
            auto made = make_unique<uint8_t[]>(from.size());
            memcpy(made.get(), from.data(), from.size());
            return made.release();
        };
        // The Treo 680 and Centro take a boot block, with the DiskOnChip image as --nand.
        const bool ipl680 = treo680Firmware::IsIpl(image, norOrSessionLen);
        if (options.nand && (ipl680 || treo680Firmware::IsCentroIpl(image, norOrSessionLen))) {
            const auto device = ipl680 ? deviceTypePalmTreo680 : deviceTypePalmCentro;
            size_t flashSize{};
            std::unique_ptr<uint8_t[]> flash;
            if (requestedDevice != deviceTypeInvalid && requestedDevice != device) {
                cerr << "This firmware is for the " << deviceProfile5(device)->displayName << endl;
                return false;
            }
            if (!util::ReadFile(options.nand, flash, flashSize) || !treo680Firmware::IsFlash(flash.get(), flashSize)) {
                cerr << deviceProfile5(device)->displayName << ": invalid DiskOnChip image" << endl;
                return false;
            }
            nor = {norOrSessionLen, norOrSessionData.release()};
            nand = {flashSize, flash.release()};
            requestedDevice = device;
            return true;
        }
        // The Centro takes its ROM, and as --nand the Treo 680's updater for the loaders.
        if (requestedDevice == deviceTypePalmCentro) {
            size_t updaterSize{};
            std::unique_ptr<uint8_t[]> updater;
            if (options.nand && !util::ReadFile(options.nand, updater, updaterSize)) {
                cerr << "Palm Centro: could not read the Treo 680 updater" << endl;
                return false;
            }
            vector<uint8_t> ipl, flash;
            bool stock = false;
            const auto why = treo680Firmware::MakeCentroFlash(image, norOrSessionLen, updater.get(), updaterSize, ipl, flash, stock);
            if (!why.empty()) {
                cerr << "Palm Centro: " << why << (options.nand ? "" : " (--nand)") << endl;
                return false;
            }
            if (!stock && !options.anyFirmware) {
                cerr << "This isn't a Centro ROM or a Treo 680 updater Frond was tested with, add --any-firmware to use it" << endl;
                return false;
            }
            nor = {ipl.size(), give(ipl)};
            nand = {flash.size(), give(flash)};
            requestedDevice = deviceTypePalmCentro;
            return true;
        }
        // The Treo 680 also takes its updater.
        if (requestedDevice == deviceTypePalmTreo680 || requestedDevice == deviceTypeInvalid) {
            vector<uint8_t> ipl, flash;
            bool stock = false, notOne = false;
            const auto why = treo680Firmware::MakeFlash(image, norOrSessionLen, ipl, flash, stock, notOne);
            if (!notOne || requestedDevice == deviceTypePalmTreo680) {
                if (!why.empty()) {
                    cerr << "Palm Treo 680: " << why << endl;
                    return false;
                }
                if (!stock && !options.anyFirmware) {
                    cerr << "This isn't an updater Frond was tested with, add --any-firmware to use it" << endl;
                    return false;
                }
                nor = {ipl.size(), give(ipl)};
                nand = {flash.size(), give(flash)};
                requestedDevice = deviceTypePalmTreo680;
                return true;
            }
        }
        // The Treo 700p and 755p take their updater, or a NOR image made from one. Their NAND starts erased
        // unless --nand gives one. --any-firmware takes another version of the updater.
        DeviceType5 cdmaTreo = treo700pFirmware::IdentifyNor(image, norOrSessionLen);
        if (cdmaTreo != deviceTypeInvalid || deviceTypeIsTreo700p5(requestedDevice)) {
            vector<uint8_t> flash;
            if (cdmaTreo == deviceTypeInvalid) {
                bool stock = false;
                const auto why = treo700pFirmware::MakeNor(image, norOrSessionLen, flash, cdmaTreo, stock);
                if (!why.empty()) {
                    cerr << "Palm Treo: " << why << endl;
                    return false;
                }
                if (!stock && !options.anyFirmware) {
                    cerr << "This isn't an updater Frond was tested with, add --any-firmware to use it" << endl;
                    return false;
                }
            }
            if (requestedDevice != deviceTypeInvalid && requestedDevice != cdmaTreo) {
                cerr << "This firmware is for the " << deviceProfile5(cdmaTreo)->displayName << endl;
                return false;
            }
            size_t userSize = treo700pFirmware::nandBytes;
            auto user = make_unique<uint8_t[]>(userSize);
            memset(user.get(), 0xff, userSize);
            if (options.nand && (!util::ReadFile(options.nand, user, userSize) || userSize != treo700pFirmware::nandBytes)) {
                cerr << "The Treo NAND image must be " << treo700pFirmware::nandBytes << " bytes, with spare bytes" << endl;
                return false;
            }
            if (flash.empty()) {
                nor = {norOrSessionLen, norOrSessionData.release()};
            } else {
                auto made = make_unique<uint8_t[]>(flash.size());
                memcpy(made.get(), flash.data(), flash.size());
                nor = {flash.size(), made.release()};
            }
            nand = {userSize, user.release()};
            requestedDevice = cdmaTreo;
            return true;
        }
        // --any-firmware takes an IPL of the right size for a named Treo; the DiskOnChip image is still checked.
        const bool treo = treo650Firmware::isIpl(norOrSessionData.get(), norOrSessionLen) ||
                          (options.anyFirmware && requestedDevice == deviceTypeTreo650 && treo650Firmware::iplLayout(norOrSessionLen));
        if (treo || requestedDevice == deviceTypeTreo650) {
            if (!treo || (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypeTreo650) ||
                !options.nand) {
                cerr << "Palm Treo 650 requires an IPL and DiskOnChip image" << endl;
                return false;
            }
            size_t flashSize{};
            std::unique_ptr<uint8_t[]> flash;
            if (!util::ReadFile(options.nand, flash, flashSize) || !treo650Firmware::isBootImage(flash.get(), flashSize)) {
                cerr << "Palm Treo 650: invalid DiskOnChip boot image" << endl;
                return false;
            }
            nor = {norOrSessionLen, norOrSessionData.release()};
            nand = {flashSize, flash.release()};
            requestedDevice = deviceTypeTreo650;
            return true;
        }
        // --any-firmware takes a named HP 360LX image of the ROM's or the flash dump's size.
        auto hpSize = HpLx::firmwareSize(norOrSessionData.get(), norOrSessionLen);
        if (!hpSize && options.anyFirmware && requestedDevice == deviceTypeHp360lx) hpSize = HpLx::layoutSize(norOrSessionLen);
        if (hpSize || requestedDevice == deviceTypeHp360lx) {
            if (!hpSize || (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypeHp360lx)) {
                cerr << "firmware does not match the selected device profile" << endl;
                return false;
            }
            if (options.nand) {
                cerr << "HP 360LX uses a single flash image" << endl;
                return false;
            }
            const auto* input = norOrSessionData.get();
            cerr << "HP 360LX input SHA-256 " << frondSync::Sha256Hex(input, norOrSessionLen) << endl;
            if (norOrSessionLen != hpSize)
                cerr << "HP 360LX ROM SHA-256 " << frondSync::Sha256Hex(input, hpSize) << endl;
            nor = {hpSize, norOrSessionData.release()};
            requestedDevice = deviceTypeHp360lx;
            return true;
        }
        const auto* input = norOrSessionData.get();
        const auto readRx51 = [&](size_t at, uint8_t* bytes, size_t count) {
            if (at > norOrSessionLen || count > norOrSessionLen - at) return false;
            std::memcpy(bytes, input + at, count);
            return true;
        };
        const bool rx51 = nokiaN900Firmware::matches(norOrSessionLen, readRx51);
        if (rx51 || requestedDevice == deviceTypeNokiaN900 || options.prepareN900) {
            if (!rx51 || options.nand || (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypeNokiaN900)) {
                cerr << "Choose Nokia N900 onenand.bin made by tools/nokia-n900-import.py" << endl;
                return false;
            }
            const auto folder = path.parent_path();
            std::vector<uint8_t> otp(nokiaN900Firmware::otpBytes);
            std::ifstream otpFile(folder / "onenand-otp.bin", std::ios::binary);
            if (!otpFile.read(reinterpret_cast<char*>(otp.data()), otp.size()) || otpFile.get() != EOF) {
                cerr << "Nokia N900 requires onenand-otp.bin beside onenand.bin" << endl;
                return false;
            }
            std::vector<uint8_t> kernel(nokiaN900Firmware::kernelSize(readRx51));
            for (size_t at = 0; at < kernel.size(); at += nokia770Firmware::pageData)
                readRx51(nokia770Firmware::rawOffset(nokiaN900Firmware::kernelOffset + at),
                         kernel.data() + at, std::min(nokia770Firmware::pageData, kernel.size() - at));
            const auto boot = NokiaN900Soc::BootImage(nokiaN900Firmware::hardwareBuild(readRx51), kernel.data(), kernel.size(), otp);
            if (boot.empty()) {
                cerr << "Nokia N900: invalid kernel or CAL hardware revision" << endl;
                return false;
            }
            auto rom = std::make_unique<uint8_t[]>(boot.size());
            std::copy(boot.begin(), boot.end(), rom.get());
            nor = {boot.size(), rom.release()};
            nand = {norOrSessionLen, norOrSessionData.release()};
            requestedDevice = deviceTypeNokiaN900;
            return true;
        }
        const auto n8x0Flash = nokiaN8x0Firmware::model(norOrSessionLen,
            [input](size_t at, uint8_t* bytes, size_t count) {
                memcpy(bytes, input + at, count);
                return true;
            });
        if (n8x0Flash != deviceTypeInvalid || deviceTypeIsN8x05(requestedDevice)) {
            if (n8x0Flash == deviceTypeInvalid || options.nand ||
                (requestedDevice != deviceTypeInvalid && requestedDevice != n8x0Flash)) {
                cerr << "Choose the matching N800 or N810 onenand.bin made by tools/nokia-n8x0-import.py" << endl;
                return false;
            }
            using namespace nokia770Firmware;
            const auto size = kernelLength(input + rawOffset(kernelOffset), 48);
            auto kernel = std::make_unique<uint8_t[]>(size);
            for (size_t offset = 0; offset < size; offset += pageData)
                memcpy(kernel.get() + offset, input + rawOffset(kernelOffset + offset),
                       std::min(pageData, size - offset));
            nor = {size, kernel.release()};
            nand = {norOrSessionLen, norOrSessionData.release()};
            requestedDevice = n8x0Flash;
            return true;
        }
        const bool nokiaFlash = nokia770Firmware::isNand(norOrSessionLen,
            [input](size_t at, uint8_t* bytes, size_t count) {
                memcpy(bytes, input + at, count);
                return true;
            });
        if (requestedDevice == deviceTypeNokia770 || nokiaFlash) {
            if (!nokiaFlash || options.nand) {
                cerr << "Choose the Nokia 770 nand.bin made by tools/nokia-770-import.py as the firmware image" << endl;
                return false;
            }
            if (requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypeNokia770) {
                cerr << "selected device profile does not match Nokia 770 NAND" << endl;
                return false;
            }
            using namespace nokia770Firmware;
            const auto kernelBytes = kernelLength(input + rawOffset(kernelOffset), 48);
            auto kernel = std::make_unique<uint8_t[]>(kernelBytes);
            for (size_t offset = 0; offset < kernelBytes; offset += pageData)
                memcpy(kernel.get() + offset, input + rawOffset(kernelOffset + offset),
                       std::min(pageData, kernelBytes - offset));
            nor = {kernelBytes, kernel.release()};
            nand = {norOrSessionLen, norOrSessionData.release()};
            requestedDevice = deviceTypeNokia770;
            return true;
        }
        const auto* a300Image = norOrSessionData.get();
        const bool a300Stock = (requestedDevice == deviceTypeA300 || requestedDevice == deviceTypeInvalid) &&
                               a300Firmware::IsStock(a300Image, norOrSessionLen);
        if (requestedDevice == deviceTypeA300 || a300Stock) {
            if (options.nand || !a300Stock) {
                cerr << "Sharp Zaurus SL-A300 requires a stock NOR image without NAND" << endl;
                return false;
            }
            if (norOrSessionLen < a300Firmware::norBytes) {
                auto padded = make_unique<uint8_t[]>(a300Firmware::norBytes);
                memcpy(padded.get(), a300Image, norOrSessionLen);
                memset(padded.get() + norOrSessionLen, 0xff, a300Firmware::norBytes - norOrSessionLen);
                norOrSessionData = std::move(padded);
            }
            nor = {a300Firmware::norBytes, norOrSessionData.release()};
            requestedDevice = deviceTypeA300;
            return true;
        }
        SpitzNandInfo zaurusInfo;
        const auto zaurusDevice = spitzReadNandInfo(norOrSessionData.get(), norOrSessionLen, zaurusInfo)
            ? spitzNandDevice(zaurusInfo.model) : deviceTypeInvalid;
        // --any-firmware takes a Z22 NAND with the boot headers at another size: short ones are padded with erased
        // bytes, long ones cut to the chip size.
        if (options.anyFirmware && requestedDevice == deviceTypePalmZ22 && norOrSessionLen != palmZ22NandBytes5) {
            if (norOrSessionLen < palmZ22NandHeaderBytes5) {
                cerr << "the Palm Z22 NAND image is too short to hold the boot headers" << endl;
                return false;
            }
            const auto* old = norOrSessionData.get();
            if (palmZ22NandHeader5([&](size_t at, uint8_t* bytes, size_t count) { memcpy(bytes, old + at, count); return true; })) {
                unique_ptr<uint8_t[]> resized(new uint8_t[palmZ22NandBytes5]);
                memset(resized.get(), 0xff, palmZ22NandBytes5);
                memcpy(resized.get(), old, min(norOrSessionLen, palmZ22NandBytes5));
                norOrSessionData = std::move(resized);
                norOrSessionLen = palmZ22NandBytes5;
            }
        }
        // --any-firmware takes a named Z22 NAND of the right size without its boot headers.
        const bool z22 = z22Image(norOrSessionData.get(), norOrSessionLen) ||
                         (options.anyFirmware && requestedDevice == deviceTypePalmZ22 && norOrSessionLen == palmZ22NandBytes5);
        if (z22 || requestedDevice == deviceTypePalmZ22) {
            if (z22 && requestedDevice != deviceTypeInvalid && requestedDevice != deviceTypePalmZ22) {
                cerr << "selected device profile does not match Palm Z22 NAND" << endl;
                return false;
            }
            if (!z22) {
                cerr << "expected a raw Palm Z22 NAND image with spare bytes and valid boot headers" << endl;
                return false;
            }
            if (options.nand) {
                cerr << "give the Palm Z22 NAND image as the main input file" << endl;
                return false;
            }
            requestedDevice = deviceTypePalmZ22;
            nand = {norOrSessionLen, norOrSessionData.release()};
            return true;
        } else if (deviceTypeIsZaurusNand5(requestedDevice) || deviceTypeIsZaurusNand5(zaurusDevice)) {
            if (requestedDevice == deviceTypeInvalid) requestedDevice = zaurusDevice;
            if ((zaurusDevice != deviceTypeInvalid && requestedDevice != zaurusDevice) ||
                (requestedDevice != deviceTypeSpitz && zaurusDevice == deviceTypeInvalid)) {
                cerr << "Zaurus NAND does not match the selected device" << endl;
                return false;
            }
            if (options.nand) {
                cerr << "Give the Zaurus NAND backup as the main input file" << endl;
                return false;
            }
            const auto& profile = *deviceProfile5(requestedDevice);
            vector<uint8_t> flash;
            const bool rawNand = norOrSessionLen == profile.nandSize;
            if (!rawNand && (!spitzImportDbk(norOrSessionData.get(), norOrSessionLen, flash) ||
                             flash.size() != profile.nandSize)) {
                cerr << profile.displayName << " needs a Sharp DBK backup or raw NAND image with spare bytes" << endl;
                return false;
            }

            unique_ptr<uint8_t[]> prom;
            size_t promSize = profile.norSize;
            if (options.spitzProm) {
                if (!util::ReadFile(*options.spitzProm, prom, promSize)) return false;
                if (promSize != profile.norSize || memcmp(prom.get(), "\xff\xff\xff\xff", 4) == 0) {
                    cerr << "Expected a " << profile.norSize / (1u << 20) << " MiB Zaurus CS0 boot PROM" << endl;
                    return false;
                }
            } else {
                prom = make_unique<uint8_t[]>(promSize);
                memset(prom.get(), 0xff, promSize);
                if (requestedDevice != deviceTypeSpitz &&
                    !frondZaurusFontRom::fillFallback(prom.get(), std::min<size_t>(promSize, 8u << 20))) {
                    cerr << "Could not prepare the Zaurus CS0 font resources" << endl;
                    return false;
                }
            }
            if (requestedDevice != deviceTypeSpitz || !options.spitzProm) {
                vector<uint8_t> kernel;
                const auto* data = rawNand ? norOrSessionData.get() : flash.data();
                if (!spitzExtractKernel(data, profile.nandSize, kernel)) {
                    cerr << "The NAND image does not contain a stock Sharp zImage" << endl;
                    return false;
                }
            }
            nor = {promSize, prom.release()};
            if (rawNand) nand = {norOrSessionLen, norOrSessionData.release()};
            else {
                nand = {flash.size(), new uint8_t[flash.size()]};
                memcpy(nand.data, flash.data(), flash.size());
            }
            return true;
        } else if (const auto epoc = deviceProfileEpocRom5(norOrSessionData.get(), norOrSessionLen);
                   deviceTypeIsPsionEpoc5(requestedDevice) ||
                   (requestedDevice == deviceTypeInvalid && epoc != DeviceEpocRom5::none)) {
            if (epoc == DeviceEpocRom5::series7Patch) {
                cerr << "Rom_4mb.img is a Psion Series 7 firmware patch. Use a complete build 754 or 756 ROM image." << endl;
                return false;
            }
            if (requestedDevice == deviceTypeInvalid) requestedDevice = deviceProfileEpocDevice5(epoc);
            // --any-firmware takes another or an unknown EPOC ROM for the named Psion; not the bootloader or the early dump.
            const bool anyEpoc = options.anyFirmware && requestedDevice != deviceTypePsion5mxPro && !deviceTypeIsPsionStrongArm5(requestedDevice) && deviceProfileAnyEpocRom(epoc);
            if (!anyEpoc && !deviceProfileTakesEpocRom5(requestedDevice, epoc)) {
                if (epoc == DeviceEpocRom5::none && requestedDevice == deviceTypePsion5mxPro)
                    cerr << "Expected the Series 5mx Pro v1.09 bootloader image" << endl;
                else if (requestedDevice == deviceTypePsionNetBook)
                    cerr << "Expected the netBook v011 boot flash (nb_bl_v011.bin or netbook.zip)" << endl;
                else if (requestedDevice == deviceTypePsionNetPad)
                    cerr << "Expected the German netPad 1.40(174) ROM or English 1.75(247) updater" << endl;
                else if (epoc == DeviceEpocRom5::series5Early)
                    cerr << "This Series 5 build 113 dump does not match the supported image" << endl;
                else if (epoc == DeviceEpocRom5::none) cerr << "Expected a supported EPOC ROM image" << endl;
                else if (epoc == DeviceEpocRom5::revo)
                    cerr << "This is a Psion Revo ROM image. Choose Psion Revo or Revo Plus." << endl;
                else cerr << "This ROM requires " << deviceProfile5(deviceProfileEpocDevice5(epoc))->displayName << endl;
                return false;
            }
            if (options.nand) {
                if (requestedDevice == deviceTypePsion5mxPro)
                    cerr << "The Series 5mx Pro takes its OS image on CompactFlash. Use --psion-os or --cf." << endl;
                else if (requestedDevice == deviceTypePsionNetBook)
                    cerr << "The netBook takes OS.IMG on CompactFlash. Use --psion-os or --cf." << endl;
                else cerr << "Psion EPOC machines use a single ROM image" << endl;
                return false;
            }
            ramSize = 0;
            const size_t romOffset = epoc == DeviceEpocRom5::netPad247 && norOrSessionLen == psionNetPad247Updater5.bytes
                ? psionNetPad247RomOffset5 : 0;
            if (romOffset || (epoc == DeviceEpocRom5::series5mx && norOrSessionLen == psion5mxBuild254RomBytes5) ||
                (epoc == DeviceEpocRom5::series7 && norOrSessionLen == (12u << 20))) {
                auto padded = make_unique<uint8_t[]>(16u << 20);
                const size_t romBytes = norOrSessionLen - romOffset;
                memcpy(padded.get(), norOrSessionData.get() + romOffset, romBytes);
                memset(padded.get() + romBytes, 0xff, (16u << 20) - romBytes);
                norOrSessionData = std::move(padded);
                norOrSessionLen = 16u << 20;
            }
            nor = {norOrSessionLen, norOrSessionData.release()};
            nand = {0, nullptr};
            ram.size = savestate.size = 0;
            ram.data = savestate.data = nullptr;
            return true;
        } else {
            romInfo = RomInfo5(norOrSessionData.get(), norOrSessionLen);
            // Devices without a card header are only started by name.
            const bool named = options.anyFirmware && requestedDevice != deviceTypeInvalid && deviceProfile5(requestedDevice);
            if (!romInfo.IsValid() && !named && (requestedDevice == deviceTypeInvalid ||
                                                 deviceProfile5(requestedDevice)->detect != DeviceDetect5::norSize)) {
                cerr << "provided file is neither a supported ROM nor a session image" << endl;
                return false;
            }

            size_t nandLen{0};
            unique_ptr<uint8_t[]> nandData;

            if (options.nand) {
                if (!util::ReadFile(options.nand, nandData, nandLen)) return false;
                if (z22Image(nandData.get(), nandLen)) {
                    cerr << "this NAND is for Palm Z22; give it as the main input file" << endl;
                    return false;
                }
                if (!H4350Doc::InspectImage(nandData.get(), nandLen, h4350Layout)) {
                    cerr << "This DiskOnChip image is for the HP iPAQ h4350. Use it as the main input file." << endl;
                    return false;
                }
            } else {
                nandLen = deviceConfigurationGetNandSize(options.anyFirmware && requestedDevice != deviceTypeInvalid ? requestedDevice : romInfo.GetDeviceType());
                nandData = nandLen > 0 ? make_unique<uint8_t[]>(nandLen) : nullptr;
                memset(nandData.get(), 0xff, nandLen);
            }

            ramSize = 0;

            nor.size = norOrSessionLen;
            nor.data = norOrSessionData.release();

            nand.size = nandLen;
            nand.data = nandData.release();

            ram.size = savestate.size = 0;
            ram.data = savestate.data = nullptr;
        }

        return true;
    }

    static bool OpenN900Emmc(const std::filesystem::path& input, const std::filesystem::path& folder) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const auto image = input.parent_path() / "emmc.img";
        if (folder.empty() || fs::file_size(image, ec) != nokiaN900EmmcBytes5 || ec) {
            cerr << "Nokia N900 requires emmc.img beside onenand.bin and a machine folder" << endl;
            return false;
        }
        const auto sidecar = folder / frondMachine::fileCardSibling(frondMachine::kindSd2);
        if (fs::exists(sidecar, ec) || ec) {
            cerr << "Nokia N900: the machine folder already has internal eMMC" << endl;
            return false;
        }
        std::ifstream raw(image, std::ios::binary);
        frondNative::StoreIdentity identity{};
        const auto id = frondSdCandidate::randomIdentity();
        std::copy(id.begin(), id.end(), identity.begin());
        const auto read = [&](uint64_t offset, uint64_t size, void* output) {
            raw.seekg(offset);
            return bool(raw.read(static_cast<char*>(output), size));
        };
        if (!raw || !frondSession::writeSdFromReader(sidecar, nokiaN900EmmcBytes5, read, identity, 1, {}, true) ||
            !sdCardStore(1).initializeFromFile(sidecar.c_str(), nokiaN900EmmcBytes5, frondSdFile::headerBytes,
                                               id.c_str())) {
            cerr << "Nokia N900: could not prepare internal eMMC" << endl;
            return false;
        }
        return true;
    }

    static bool isLocalTalkRoute(const std::optional<std::string>& serial) {
        return serial && (*serial == "localtalk" || serial->rfind("localtalk:", 0) == 0);
    }

    template <class Machine>
    bool startNewtonDock(frondNative::NewtonDockJob<Machine>& dock, const Options& options, bool serialBusy) {
        if (!options.newtonDockAction) {
            if (!options.newtonDockFile && !options.newtonDockPackage) return true;
            cerr << "Newton Dock paths and package names need --newton-dock-action." << endl;
            return false;
        }
        const auto action = frondNative::NewtonAction(*options.newtonDockAction);
        const bool named = action && *action == frondNewton::DockAction::remove;
        const bool noArgument = action && (*action == frondNewton::DockAction::applications ||
                                           *action == frondNewton::DockAction::sync);
        if (!action || (named ? !options.newtonDockPackage : !noArgument && !options.newtonDockFile)) {
            cerr << "Newton Dock needs a supported action and file path." << endl;
            return false;
        }
        if (serialBusy) {
            cerr << "Newton Dock needs the serial port. Turn off serial forwarding before starting." << endl;
            return false;
        }
        std::string why;
        if (!dock.Start({*action, options.newtonDockFile.value_or(""), options.newtonDockPackage.value_or("")}, why)) {
            cerr << why << endl;
            return false;
        }
        cout << "Tap Connect in Connection on the Newton." << endl;
        return true;
    }

    static bool readNewtonCardImage(NewtonPcCard::Type media, const std::filesystem::path& path,
                                    std::vector<uint8_t>& bytes) {
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error || !NewtonPcCard::validSize(media, size)) return false;
        bytes.resize(static_cast<size_t>(size));
        std::ifstream input(path, std::ios::binary);
        return bool(input.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) &&
               input.peek() == std::char_traits<char>::eof();
    }

    static std::string newtonCardState(const NewtonPcCard& card, unsigned slot) {
        const auto position = card.present() ? " inserted " :
                              card.media() != newtonCard::Media::none ? " ejected " : " empty ";
        return std::to_string(slot) + " " + std::string(newtonCard::key(card.media())) +
               position + (card.locked() ? "locked" : "unlocked");
    }

    template <class Machine, class Reply>
    bool newtonCardControl(Machine& machine, DeviceType5 device, bool otherFirmware, bool dockBusy,
                           const std::string& command, const std::string& arg, Reply reply) {
        using newtonCard::Media;
        if (command.compare(0, 12, "newton-card-") != 0) return false;
        const auto action = std::string_view(command).substr(12);
        if (action == "state" && arg.empty()) {
            std::string states;
            for (unsigned slot = 1; slot <= newtonCard::slotCount(device); ++slot) {
                if (!states.empty()) states += '\n';
                states += newtonCardState(machine.pcCard(slot), slot);
            }
            reply(true, "card", states);
            return true;
        }
        const bool legacy = arg.empty() && (action == "eject" || action == "reinsert");
        unsigned slot = 0;
        std::istringstream args(arg);
        if (!legacy && (!(args >> slot) || slot < 1 || slot > newtonCard::slotCount(device))) {
            reply(false, "argument", "Choose a Newton PC Card slot.");
            return true;
        }
        const auto state = [&] { return newtonCardState(machine.pcCard(slot), slot); };
        const auto available = [&](Media media) {
            return !otherFirmware && newtonCard::supported(device, slot, media);
        };
        if (action == "state") {
            reply(true, "card", state());
        } else if (dockBusy) {
            reply(false, "busy", "Finish the Newton Dock operation first.");
        } else if (action == "export") {
            std::string path;
            std::getline(args >> std::ws, path);
            const auto& image = machine.pcCard(slot).image();
            if (image.empty() || !frondPosix::IsAbsolutePath(path) ||
                !frondSession::writeAtomicFrond(path, image.data(), image.size()))
                reply(false, "card", "Could not export the Newton card.");
            else reply(true, "card", state());
        } else if (action == "eject") {
            if (!machine.ejectCard(slot)) reply(false, "card", "There is no PC Card to eject.");
            else if (legacy) reply(true, "ejected");
            else reply(true, "card", state());
        } else if (action == "reinsert") {
            const auto media = machine.pcCard(slot).media();
            if (!legacy && media != Media::none && !available(media))
                reply(false, "unsupported", "This PC Card is unavailable in this slot.");
            else if (!machine.reinsertCard(slot)) reply(false, "card", "There is no saved PC Card to reinsert.");
            else if (legacy) reply(true, "inserted");
            else reply(true, "card", state());
        } else if (action == "protect") {
            std::string mode;
            args >> mode;
            if ((mode != "locked" && mode != "unlocked") || !machine.protectCard(mode == "locked", slot))
                reply(false, "card", "Eject the storage card before changing write protection.");
            else reply(true, "card", state());
        } else if (action == "insert" || action == "create") {
            std::string type, mode, path;
            args >> type >> mode;
            const auto media = newtonCard::fromKey(type);
            if (!available(media)) {
                reply(false, "unsupported", "This PC Card is unavailable in this slot.");
                return true;
            }
            const auto& card = machine.pcCard(slot);
            if (card.present()) {
                reply(false, "card", "Eject the inserted PC Card first.");
                return true;
            }
            const bool replace = mode.compare(0, 8, "replace-") == 0;
            if (replace) mode.erase(0, 8);
            if (newtonCard::storage(card.media()) && !replace) {
                reply(false, "card", "Confirm replacing the saved PC Card first.");
                return true;
            }
            std::vector<uint8_t> bytes;
            const bool storage = newtonCard::storage(media);
            if (action == "create") {
                unsigned size;
                if (!storage || !(args >> size) || size > NewtonPcCard::maxBytes ||
                    !NewtonPcCard::validSize(media, size)) {
                    reply(false, "card", "Choose a supported blank PC Card size.");
                    return true;
                }
                bytes.assign(size, media == Media::sram ? 0 : 0xff);
            } else if (storage) {
                std::getline(args >> std::ws, path);
                if (!frondPosix::IsAbsolutePath(path) || !readNewtonCardImage(media, path, bytes)) {
                    reply(false, "card", "Choose a raw PC Card image of the correct size.");
                    return true;
                }
            }
            if ((mode != "unlocked" && (mode != "locked" || !storage)) ||
                !machine.insertCard(media, std::move(bytes), mode == "locked", slot))
                reply(false, "card", "Could not insert the Newton card.");
            else reply(true, "card", state());
        } else {
            reply(false, "argument", "Choose a Newton PC Card action.");
        }
        return true;
    }

    template <class Machine>
    bool setupNewtonCard(Machine& machine, const Options& options, bool flash5v = false, bool ethernet = false) {
        if (options.newtonCard && machine.pcCard().media() != NewtonPcCard::Type::none &&
            !machine.pcCard().present()) {
            cerr << "The saved session has an ejected Newton card. Reinsert or export it first." << endl;
            return false;
        }
        if (options.newtonCardEject && (options.newtonCard || options.newtonCardReinsert || !machine.ejectCard())) {
            cerr << "--newton-card-eject needs an inserted card in the saved session." << endl;
            return false;
        }
        if (options.newtonCardReinsert && (options.newtonCard || !machine.reinsertCard())) {
            cerr << "--newton-card-reinsert needs an ejected card saved in the session." << endl;
            return false;
        }
        if (options.newtonCard == "ethernet") {
            if (!ethernet || options.newtonCardProtected || options.newtonCardExport ||
                !machine.insertCard(NewtonPcCard::Type::ethernet, {}, false)) {
                cerr << "Could not insert the Newton Ethernet card." << endl;
                return false;
            }
        } else if (options.newtonCard == "modem") {
            if (options.newtonCardProtected || !machine.insertCard(NewtonPcCard::Type::modem, {}, false)) {
                cerr << "Could not insert the Newton modem." << endl;
                return false;
            }
        } else if (options.newtonCard) {
            const auto& spec = *options.newtonCard;
            const auto colon = spec.find(':');
            const auto kind = spec.substr(0, colon);
            const auto type = kind == "sram" ? NewtonPcCard::Type::sram :
                              kind == "flash" ? NewtonPcCard::Type::flash :
                              kind == "flash5v" && flash5v ? NewtonPcCard::Type::flash5v : NewtonPcCard::Type::none;
            if (type == NewtonPcCard::Type::none || colon == std::string::npos || colon + 1 == spec.size()) {
                cerr << "Use --newton-card sram:PATH, flash:PATH, "
                     << (flash5v ? "flash5v:PATH or modem." : "or modem.") << endl;
                return false;
            }
            const std::filesystem::path path(spec.substr(colon + 1));
            std::vector<uint8_t> bytes;
            if (!readNewtonCardImage(type, path, bytes) ||
                !machine.insertCard(type, std::move(bytes), options.newtonCardProtected)) {
                cerr << "Could not insert the Newton card image." << endl;
                return false;
            }
        } else if (options.newtonCardProtected) {
            cerr << "--newton-card-protected needs --newton-card." << endl;
            return false;
        }

        return true;
    }

    class NewtonControlTexture {
       public:
        void draw(SDL_Renderer* renderer, const DeviceControlProfile& controls,
                  int width, int height, DeviceKeyMask pressed) {
            if (!controls.count && !controls.sideTabWidth) return;
            const auto size = deviceControlSize(controls, width, height, {});
            if (!texture) texture.reset(SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888,
                                                          SDL_TEXTUREACCESS_TARGET, size.x, size.y));
            const auto paint = [&] {
                drawDeviceControls(renderer, controls, width, height, 1.f, pressed);
                drawDeviceSidebar(renderer, controls, width, height, 1.f, pressed, {}, {});
            };
            if (texture && (!painted || *painted != pressed) &&
                SDL_SetRenderTarget(renderer, texture.get()) == 0) {
                SDL_RenderClear(renderer);
                paint();
                SDL_SetRenderTarget(renderer, nullptr);
                painted = pressed;
            }
            if (painted && *painted == pressed) {
                const SDL_Rect dst{0, 0, size.x, size.y};
                SDL_RenderCopy(renderer, texture.get(), nullptr, &dst);
            } else paint();
        }
        void invalidate() { painted.reset(); }

       private:
        std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)> texture{nullptr, SDL_DestroyTexture};
        std::optional<DeviceKeyMask> painted;
    };

    class NewtonDisplay {
       public:
        NewtonDisplay(DeviceType5 device, int width, int height, const Options& options)
            : device(device), width(width), height(height), background(options.windowBackground),
              scale(options.windowScale.value_or(options.smallWindow ? 1.f : 0.f)) {
            settings.fit = options.windowFit == WindowFit::none ? WindowFit::fit : options.windowFit;
            settings.smooth = options.smoothLcd;
            settings.buttons = !options.hideButtons;
            fixedWindowScale() = options.windowFixedScale;
            panel.width = width;
            panel.height = height;
        }

        bool open(bool hidden) {
            displayWindow.reset(initSdl(deviceProfile5(device)->displayName, panel, scale, Rotation::portrait_0,
                                        controls(), {}, settings.fit != WindowFit::none, hidden));
            if (displayWindow) renderer.reset(SDL_CreateRenderer(displayWindow.get(), -1, 0));
            if (!renderer) return false;
            texture.reset(SDL_CreateTexture(renderer.get(), SDL_PIXELFORMAT_ARGB8888,
                                            SDL_TEXTUREACCESS_STREAMING, width, height));
            applySmoothing();
            return bool(texture);
        }

        SDL_Window* window() const { return displayWindow.get(); }
        const DeviceControlProfile& controls() const {
            return settings.buttons ? deviceControls(device) : deviceControls(DeviceArt::none, false);
        }
        int screenLeft() const { return deviceScreenLeft(controls()); }
        void invalidate() { art.invalidate(); }

        void apply(const DisplayChange& change) {
            settings.Apply(change);
            art.invalidate();
            SDL_SetWindowResizable(window(), settings.fit == WindowFit::none ? SDL_FALSE : SDL_TRUE);
            if (settings.fit == WindowFit::none)
                sdlResizeWindow(window(), panel, scale, Rotation::portrait_0, controls(), {});
            applySmoothing();
        }

        SDL_Point point(int x, int y) const {
            const auto place = placement();
            return {int(std::floor((x * place.inputX - place.rect.x) / place.scaleX)),
                    int(std::floor((y * place.inputY - place.rect.y) / place.scaleY))};
        }

        void draw(const uint32_t* pixels, DeviceKeyMask pressed) {
            if (!texture) return;
            const auto place = placement();
            SDL_RenderSetScale(renderer.get(), 1.f, 1.f);
            SDL_RenderSetViewport(renderer.get(), nullptr);
            SDL_SetRenderDrawColor(renderer.get(), (background >> 16) & 0xff, (background >> 8) & 0xff,
                                   background & 0xff, 0xff);
            SDL_RenderClear(renderer.get());
            SDL_RenderSetViewport(renderer.get(), &place.rect);
            SDL_RenderSetScale(renderer.get(), place.scaleX, place.scaleY);
            SDL_UpdateTexture(texture.get(), nullptr, pixels, width * sizeof(*pixels));
            art.draw(renderer.get(), controls(), width, height, pressed);
            const SDL_Rect lcd{screenLeft(), 0, width, height};
            SDL_RenderCopy(renderer.get(), texture.get(), nullptr, &lcd);
            SDL_RenderPresent(renderer.get());
        }

       private:
        struct Placement {
            SDL_Rect rect;
            float scaleX, scaleY;
            float inputX, inputY;
        };

        Placement placement() const {
            int windowWidth = 0, windowHeight = 0;
            SDL_GetWindowSize(window(), &windowWidth, &windowHeight);
            int outputWidth = windowWidth, outputHeight = windowHeight;
            SDL_GetRendererOutputSize(renderer.get(), &outputWidth, &outputHeight);
            const auto metrics = consistentWindowMetrics(windowWidth, windowHeight, outputWidth, outputHeight);
            const auto size = deviceControlSize(controls(), width, height, {});
            const auto layout = settings.fit == WindowFit::none
                ? WindowLayout{scale, scale, 0, 0, int(std::lround(size.x * scale)), int(std::lround(size.y * scale))}
                : fitWindowLayout(settings.fit, size.x, size.y, metrics.width, metrics.height);
            return {{int(std::lround(layout.x * metrics.pixelsX)), int(std::lround(layout.y * metrics.pixelsY)),
                     int(std::lround(layout.width * metrics.pixelsX)), int(std::lround(layout.height * metrics.pixelsY))},
                    layout.scaleX * metrics.pixelsX, layout.scaleY * metrics.pixelsY,
                    windowWidth > 0 ? float(outputWidth) / windowWidth : 1.f,
                    windowHeight > 0 ? float(outputHeight) / windowHeight : 1.f};
        }

        void applySmoothing() {
            if (texture) SDL_SetTextureScaleMode(texture.get(), settings.smooth ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
        }

        DeviceType5 device;
        int width, height;
        uint32_t background;
        float scale;
        DisplaySettings settings;
        DisplayConfiguration panel{};
        std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> displayWindow{nullptr, SDL_DestroyWindow};
        std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer{nullptr, SDL_DestroyRenderer};
        std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)> texture{nullptr, SDL_DestroyTexture};
        NewtonControlTexture art;
    };

    class NewtonAudio {
       public:
        NewtonAudio(unsigned rate, unsigned period) : rate(rate), period(period) {}
        ~NewtonAudio() { setEnabled(false); }

        bool setEnabled(bool enabled) {
            if (enabled == bool(id)) return true;
            if (!enabled) {
                SDL_CloseAudioDevice(id);
                id = 0;
                queue.reset();
                phase = 0;
                return true;
            }
            SDL_AudioSpec wanted{};
            wanted.freq = rate;
            wanted.format = AUDIO_S16SYS;
            wanted.channels = 2;
            wanted.samples = period;
            id = SDL_OpenAudioDevice(nullptr, 0, &wanted, nullptr, 0);
            if (!id) return false;
            queue.reset(audioQueueCreate(rate / 10));
            SDL_PauseAudioDevice(id, 0);
            return true;
        }

        bool enabled() const { return id != 0; }

        void push(uint32_t sample, unsigned sourceRate) {
            if (!queue) return;
            phase += rate;
            while (phase >= sourceRate) {
                audioQueuePush(queue.get(), sample);
                phase -= sourceRate;
            }
        }

        void service() {
            if (!queue) return;
            std::array<uint32_t, 512> samples;
            const auto count = audioQueuePopChunk(queue.get(), samples.data(), samples.size());
            if (count && SDL_GetQueuedAudioSize(id) < (rate / 10) * sizeof(samples[0]))
                SDL_QueueAudio(id, samples.data(), count * sizeof(samples[0]));
        }

       private:
        unsigned rate, period;
        SDL_AudioDeviceID id = 0;
        unsigned phase = 0;
        std::unique_ptr<AudioQueue, decltype(&audioQueueDestroy)> queue{nullptr, audioQueueDestroy};
    };

    struct NewtonPacing {
        SpeedSetting5 speed;
        uint64_t startClock;
        std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();

        void setSpeed(SpeedSetting5 setting, uint64_t currentClock) {
            speed = setting;
            startClock = currentClock;
            started = std::chrono::steady_clock::now();
        }

        uint64_t due(uint64_t clockHz) const {
            if (speed.kind == SpeedSetting5::Kind::uncapped) return UINT64_MAX;
            const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
            return startClock + uint64_t(elapsed.count() * clockHz * speed.Multiplier());
        }
    };

    template <class Release, class Reply>
    bool newtonHostControl(const std::string& command, const std::string& arg, NewtonDisplay& display, NewtonAudio& audio,
                           NewtonPacing& pacing, uint64_t clocks, uint64_t& drawAt, Release releasePointer, Reply reply) {
        if (command == "display") {
            DisplayChange change;
            std::string error;
            if (!display.window()) reply(false, "unsupported", "There is no window to change.");
            else if (!parseDisplayChange(arg, false, false, change, error)) reply(false, "argument", error);
            else {
                releasePointer();
                display.apply(change);
                drawAt = 0;
                reply(true, "display", "applied");
            }
        } else if (command == "speed") {
            SpeedSetting5 setting;
            if (!arg.empty() && !SpeedSetting5::Parse(arg, setting))
                reply(false, "argument", "Use original, 1.5x, 2x, 3x, 4x, 8x or uncapped.");
            else {
                if (!arg.empty()) pacing.setSpeed(setting, clocks);
                reply(true, "speed", pacing.speed.Name());
            }
        } else if (command == "sound-state") {
            reply(true, "sound", audio.enabled() ? "on" : "off");
        } else if (command == "sound-mode" || command == "audio-on" || command == "audio-off") {
            const bool enabled = command == "audio-on" || (command == "sound-mode" && arg == "on");
            if (command == "sound-mode" && arg != "on" && arg != "off")
                reply(false, "argument", "Use on or off.");
            else if (command != "sound-mode" && !arg.empty())
                reply(false, "argument", "This command takes no argument.");
            else if (enabled && !display.window()) reply(false, "unsupported", "There is no window for audio playback.");
            else if (!audio.setEnabled(enabled)) reply(false, "sound", SDL_GetError());
            else reply(true, "sound", audio.enabled() ? "on" : "off");
        } else return false;
        return true;
    }

    bool runVoyager(DeviceType5 device, std::vector<uint8_t> rom, const std::vector<uint8_t>& saved, const Options& options,
                  const SpeedSetting5& speed, bool otherFirmware) {
        if (otherFirmware && options.newtonDockAction) {
            cerr << "Newton Dock is unavailable in eMate factory diagnostics." << endl;
            return false;
        }
        if (options.script ||
            options.newtonBackupBattery ||
            (options.engine && *options.engine == "fast")) {
            cerr << "This Newton currently requires the standalone Exact runner." << endl;
            return false;
        }
        auto machine = NewtonVoyagerMachine::create(std::move(rom), device);
        if (!machine) return false;
        const int width = machine->width(), height = machine->height();
        const uint64_t clocksPerMs = machine->clockHz() / 1000;
        std::string why;
        if (!saved.empty() && !machine->loadState(saved.data(), saved.size(), why)) {
            cerr << why << endl;
            return false;
        }
        if (options.newtonReset) {
            if (*options.newtonReset != "soft" && *options.newtonReset != "hard") {
                cerr << "--newton-reset takes soft or hard" << endl;
                return false;
            }
            machine->reset(*options.newtonReset == "hard", otherFirmware);
        }
        auto battery = options.battery;
        machine->setBattery(battery);
        machine->setHeadphones(options.headphonesIn);
        if (options.newtonCardSlot && !machine->selectCardSlot(*options.newtonCardSlot)) {
            cerr << "Invalid card slot for this Newton." << endl;
            return false;
        }
        if (!setupNewtonCard(*machine, options, true, true)) return false;
        HostSerial serial;
        HostSerial::Config serialConfig;
        if (options.serial && (!HostSerial::Parse(*options.serial, serialConfig, true) ||
                               serialConfig.kind == HostSerial::Kind::syncManager)) {
            cerr << "Voyager serial takes off, pty, tcp:PORT, unix:PATH or host:PATH" << endl;
            return false;
        }
        if (!serial.Start(&machine->serialPort(), serialConfig, why)) {
            cerr << "serial: " << why << endl;
            return false;
        }
        if (serialConfig.kind != HostSerial::Kind::off) cout << "serial: " << serial.Describe() << endl;
        HostInfrared infrared;
        HostSerial::Config infraredConfig;
        const bool infraredPrinter = options.infrared && *options.infrared == "printer";
        const bool infraredPrinterAvailable = deviceProfileInfraredPrinter5(*deviceProfile5(device));
        const auto startPrinter = [&] {
            // Hermes is qualified for IrLPT at 9600 baud.
            return infrared.StartPrinter(&machine->infraredPort(), why, 1);
        };
        if (options.infrared && !infraredPrinter &&
            (!HostSerial::Parse(*options.infrared, infraredConfig) ||
             infraredConfig.kind == HostSerial::Kind::syncManager)) {
            cerr << "Voyager infrared takes off, pty, tcp:PORT or unix:PATH" << endl;
            return false;
        }
        const bool infraredStarted = infraredPrinter && infraredPrinterAvailable ? startPrinter() :
            infrared.Start(&machine->infraredPort(), infraredConfig, why);
        if (!infraredStarted) {
            cerr << "infrared: " << why << endl;
            return false;
        }
        if (infraredConfig.kind != HostSerial::Kind::off)
            cout << "infrared: " << infrared.Describe() << endl;

        frondNative::NewtonDockJob dock(*machine);
        std::optional<frondNewton::DockJobResult> dockResult;
        if (!startNewtonDock(dock, options, serialConfig.kind != HostSerial::Kind::off)) return false;
        InputReplay replay;
        if (options.inputReplay &&
            (!replay.Load(*options.inputReplay, width, height, why, 0, 0, false, true) || !replay.IsEmateReplay())) {
            cerr << (why.empty() ? "Voyager replay accepts pen, supported controls, contrast and snapshot events" : why) << endl;
            return false;
        }
        if (options.runFor && !replay.Finished() && replay.LastEventMs() >= uint64_t(*options.runFor) * 1000) {
            cerr << "Input replay extends beyond --run-for duration." << endl;
            return false;
        }

        const bool headless = options.runFor && options.windowHidden;
        NewtonDisplay display(device, width, height, options);
        if (!headless && !display.open(options.windowHidden)) {
            cerr << "Could not open the Newton display: " << SDL_GetError() << endl;
            return false;
        }
        NewtonAudio audio(21600, options.audioPeriod);
        if (!headless) {
            if (!options.disableAudio && !audio.setEnabled(true))
                cerr << "Could not open Newton audio: " << SDL_GetError() << endl;
            machine->setPcmOutput([](void* context, uint32_t sample, uint32_t rate) {
                static_cast<NewtonAudio*>(context)->push(sample, rate);
            }, &audio);
        }
        std::vector<uint32_t> frame(width * height);
        const auto capture = [&](const char* path) {
            machine->render(frame.data());
            std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)> screenshot(
                SDL_CreateRGBSurfaceWithFormatFrom(frame.data(), width, height, 32, width * sizeof(uint32_t),
                                                  SDL_PIXELFORMAT_ARGB8888), SDL_FreeSurface);
            return screenshot && IMG_SavePNG(screenshot.get(), path) == 0;
        };
        const auto save = [&](const std::string& path) {
            frondSession::Contents contents;
            contents.deviceName = deviceName5(device);
            contents.displayMode = int32_t(deviceProfile5(device)->defaultDisplay);
            contents.ramSize = machine->ramBytes();
            contents.nor = machine->firmware();
            if (otherFirmware) {
                frondNative::SessionRecords records;
                records.anyFirmware = true;
                contents.metadata = frondNative::sessionMetadata(records);
            }
            if (!machine->saveState(contents.savestate, why)) return false;
            std::error_code ec;
            const std::filesystem::path dest(path);
            const bool folder = std::filesystem::is_directory(dest, ec);
            if (folder ? frondSession::saveFolder(dest, contents) : frondSession::saveV7(dest, contents)) return true;
            why = "Could not save the MessagePad session.";
            return false;
        };
        std::unique_ptr<DesktopChannel> desktop;
        if (options.desktopSocket) {
            desktop = std::make_unique<DesktopChannel>(*options.desktopSocket);
            EnableDesktopMatches(*desktop);
        }
        std::string desktopDock;
        uint64_t lastDockProgress = 0;
        bool closedByLauncher = false;
        uint64_t replayStart = machine->clocks();
        const auto startClock = machine->clocks();
        const uint64_t end = options.runFor ? startClock + uint64_t(*options.runFor) * machine->clockHz() : UINT64_MAX;
        NewtonPacing pacing{speed, startClock};
        const auto sliceClocks = [&] { return machine->clockHz() / (infrared.Active() ? 1'000 : 120); };
        uint64_t drawAt = 0;
        uint64_t releasePowerAt = 0;
        bool running = true, pressed = false;
        bool reportedLidClosed = machine->isLidClosed();
        std::array<bool, 128> keysHeld{};
        KeyId pointerKey = keyInvalid;
        int pointerCode = -1;
        auto setKey = [&](int code, bool down) {
            if (code >= 0 && keysHeld[code] != down) {
                keysHeld[code] = down;
                if (code != pointerCode) machine->setKey(uint8_t(code), down);
            }
        };
        const auto releasePointer = [&] {
            if (pointerCode >= 0 && !keysHeld[pointerCode]) machine->setKey(uint8_t(pointerCode), false);
            pointerKey = keyInvalid;
            pointerCode = -1;
            if (pressed) machine->setPen(0, 0, false);
            pressed = false;
        };
        const auto movePen = [&](int x, int y) {
            const int penX = x - display.screenLeft();
            machine->setPen(penX, y, penX >= 0 && penX < width && y >= 0 && y < height);
        };
        const auto control = [&] {
            if (!desktop) return;
            if (!desktopDock.empty()) {
                const auto cancel = desktop->CheckCancel(desktopDock);
                if (cancel != DesktopChannel::Cancel::none) dock.Cancel();
                if (cancel == DesktopChannel::Cancel::gone) {
                    closedByLauncher = true;
                    if (!dock.Busy()) running = false;
                }
                return;
            }
            DesktopChannel::Request request;
            const auto poll = desktop->Receive(request);
            if (poll == DesktopChannel::Poll::closed) {
                closedByLauncher = true;
                running = false;
                return;
            }
            if (poll != DesktopChannel::Poll::request) return;
            const auto& command = request.command;
            const auto& arg = request.argument;
            const auto reply = [&](bool ok, const std::string& code, const std::string& detail = {}) {
                desktop->Reply(request.id, ok, code, detail);
            };
            if (newtonHostControl(command, arg, display, audio, pacing, machine->clocks(), drawAt, releasePointer, reply)) {
                desktop->Flush();
                return;
            }
            if (command.rfind("newton-dock-", 0) == 0) {
                if (otherFirmware) {
                    reply(false, "unsupported", "Newton Dock is unavailable with this firmware.");
                    return;
                }
                const auto action = frondNative::NewtonAction(std::string_view(command).substr(12));
                const bool named = action && *action == frondNewton::DockAction::remove;
                const bool noArgument = action && (*action == frondNewton::DockAction::applications ||
                                                   *action == frondNewton::DockAction::sync);
                const bool valid = named ? !arg.empty() : noArgument ? arg.empty() : frondPosix::IsAbsolutePath(arg);
                if (!action || !valid) {
                    reply(false, "argument", "Choose a Newton Dock action and file.");
                } else if (serialConfig.kind != HostSerial::Kind::off) {
                    reply(false, "serial", "Turn off serial forwarding before starting Newton Dock.");
                } else if (dock.Start({*action, named ? "" : arg, named ? arg : ""}, why)) {
                    desktopDock = request.id;
                    lastDockProgress = 0;
                } else {
                    reply(false, "dock", why);
                }
            } else if (newtonCardControl(*machine, device, otherFirmware, dock.Busy(), command, arg, reply)) {
            } else if (command == "serial-state") {
                reply(true, "serial", serial.Describe());
            } else if (command == "irda-state") {
                reply(true, "irda", infrared.Describe());
            } else if (command == "serial-mode") {
                HostSerial::Config next;
                if (dock.Busy() || !HostSerial::Parse(arg, next, true) ||
                    next.kind == HostSerial::Kind::syncManager) {
                    reply(false, "serial", "Choose an available Newton serial route.");
                } else if (serial.Start(&machine->serialPort(), next, why)) {
                    serialConfig = next;
                    reply(true, "serial", serial.Describe());
                } else {
                    serialConfig = {};
                    reply(false, "serial", why);
                }
            } else if (command == "irprinter") {
                const auto split = arg.find(' ');
                std::string result;
                const bool ok = infrared.PrinterCommand(arg.substr(0, split),
                    split == std::string::npos ? "" : arg.substr(split + 1), result);
                reply(ok, "irprinter", result);
            } else if (command == "irda-mode") {
                HostSerial::Config next;
                if (arg == "printer") {
                    if (!infraredPrinterAvailable) {
                        reply(false, "unsupported", "Infrared printing is unavailable on this Newton.");
                    } else {
                        const bool ok = startPrinter();
                        reply(ok, "irda", ok ? infrared.Describe() : why);
                    }
                } else if (!HostSerial::Parse(arg, next) || next.kind == HostSerial::Kind::syncManager) {
                    reply(false, "irda", "Choose an available Newton infrared route.");
                } else {
                    const bool ok = infrared.Start(&machine->infraredPort(), next, why);
                    reply(ok, "irda", ok ? infrared.Describe() : why);
                }
            } else if (command == "treo-lid") {
                if (!machine->hasKeyboard()) {
                    reply(false, "unsupported", "This Newton has no lid switch.");
                } else if (!arg.empty() && arg != "open" && arg != "closed") {
                    reply(false, "argument", "Use open or closed.");
                } else {
                    if (!arg.empty()) machine->setLid(arg == "closed");
                    reply(true, "treo-lid", machine->isLidClosed() ? "closed" : "open");
                }
            } else if (command == "modem-state") {
                reply(true, "modem", machine->pcCard().modemStatus());
            } else if (command == "save") {
                if (!frondPosix::IsAbsolutePath(arg)) reply(false, "argument", "Choose a session file.");
                else if (save(arg)) reply(true, "saved");
                else reply(false, "save", why);
            } else if (command == "input-replay") {
                if (replay.Load(arg, width, height, why, 0, 0, false, true) && replay.IsEmateReplay()) {
                    replayStart = machine->clocks();
                    reply(true, "replaying");
                } else {
                    reply(false, "input", why.empty() ? "Unsupported MessagePad replay." : why);
                }
            } else if (command == "reset" || command == "hard-reset") {
                machine->reset(command == "hard-reset", otherFirmware);
                releasePointer();
                reply(true, "reset");
            } else if (command == "battery-state") {
                reply(true, "battery", battery.Describe() + " no-charging");
            } else if (command == "battery") {
                BatteryPower setting;
                if (!BatteryPower::Parse(arg, setting)) reply(false, "argument", "Use max, level N or host N (0–100).");
                else {
                    battery = setting;
                    machine->setBattery(battery);
                    reply(true, "battery", battery.Describe() + " no-charging");
                }
            } else if (command == "power") {
                if (machine->hasKeyboard()) {
                    machine->setKey(0x7f, true);
                    releasePowerAt = machine->clocks() + machine->clockHz() / 8;
                    reply(true, "power");
                } else reply(false, "unsupported", "This Newton does not support sleep and wake yet.");
            } else if (command == "sync-state") {
                reply(true, "sync", frondSync::SyncManager::Get().Status().Describe());
            } else if (command == "headphones") {
                if (!machine->hasKeyboard() || (arg != "in" && arg != "out"))
                    reply(false, "unsupported", "Choose in or out for the eMate headphones.");
                else {
                    machine->setHeadphones(arg == "in");
                    reply(true, "headphones", arg);
                }
            } else if (command == "hardware-lab") {
                if (arg.find("serial-overrun=") != 0 && frondLab::Set(device, arg)) reply(true, "hardware-lab", arg);
                else reply(false, "argument", "Invalid or unavailable hardware test.");
            } else if (command == "network-state" || command == "keyboard-state") {
                reply(true, command, "off");
            } else if (command == "device-state") {
                reply(true, "device", deviceName5(device));
            } else if (command == "window-id") {
                const auto id = nativeWindowId(display.window());
                if (!id.empty()) reply(true, "window", id);
                else reply(false, "unsupported", "The window is not an X11 window.");
            } else if (command == "window-show") {
                SDL_ShowWindow(display.window());
                reply(true, "window", "shown");
            } else if (command == "quit") {
                reply(true, "quit");
                running = false;
            } else {
                reply(false, "unsupported", "This command is unavailable on the MessagePad.");
            }
            desktop->Flush();
        };
        while (running && !machine->stopped() && machine->clocks() < end) {
            if (frondLab::Current().serialDelayMs) frondLab::Current().nowNs = uint64_t(__uint128_t(machine->clocks()) * 1000000000 / machine->clockHz());
            serial.Service();
            infrared.Service();
            if (dock.Busy()) {
                const auto progress = dock.Progress();
                if (desktop && !desktopDock.empty() && progress != lastDockProgress) {
                    lastDockProgress = progress;
                    desktop->Event("sd-progress", std::to_string(progress >> 32) + " " +
                                                  std::to_string(uint32_t(progress)));
                    desktop->Flush();
                }
                if (auto result = dock.Service()) {
                    if (desktop && !desktopDock.empty()) {
                        if (!closedByLauncher) desktop->Reply(desktopDock, result->ok, result->ok ? "done" : "dock", result->message);
                        desktopDock.clear();
                    } else {
                        dockResult = std::move(result);
                        if (!dockResult->message.empty()) (dockResult->ok ? cout : cerr) << dockResult->message << endl;
                    }
                }
            }
            control();
            if (closedByLauncher && !dock.Busy()) break;
            if (!headless) {
                SDL_Event event;
                while (SDL_PollEvent(&event)) {
                    switch (event.type) {
                        case SDL_QUIT:
                            if (desktop) desktop->Event("close");
                            else running = false;
                            break;
                        case SDL_RENDER_TARGETS_RESET: display.invalidate(); break;
                        case SDL_WINDOWEVENT:
                            if (event.window.event == SDL_WINDOWEVENT_CLOSE) {
                                if (desktop) desktop->Event("close");
                                else running = false;
                            }
                            if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                                releasePointer();
                                for (unsigned i = 0; i < keysHeld.size(); ++i) setKey(i, false);
                            }
                            break;
                        case SDL_KEYDOWN:
                        case SDL_KEYUP: {
                            const bool down = event.type == SDL_KEYDOWN;
                            const auto scan = event.key.keysym.scancode;
                            if (machine->hasKeyboard() && down && !event.key.repeat && scan == SDL_SCANCODE_PAUSE) {
                                machine->setLid(!machine->isLidClosed());
                            } else if (down && (scan == SDL_SCANCODE_KP_PLUS || scan == SDL_SCANCODE_KP_MINUS)) {
                                const int direction = scan == SDL_SCANCODE_KP_PLUS ? 1 : -1;
                                if (event.key.keysym.mod & KMOD_SHIFT) machine->adjustVolume(direction * 10);
                                else machine->adjustContrast(direction * 10);
                            } else if (machine->hasKeyboard()) setKey(emateKeyCode(scan), down);
                            break;
                        }
                        case SDL_MOUSEBUTTONDOWN:
                        case SDL_MOUSEBUTTONUP:
                            if (event.button.button == SDL_BUTTON_LEFT) {
                                releasePointer();
                                if (event.type == SDL_MOUSEBUTTONDOWN) {
                                    if (desktop) focusEmbeddedWindow(display.window());
                                    const auto [x, y] = display.point(event.button.x, event.button.y);
                                    pointerKey = deviceControlAt(display.controls(), width, height, x, y);
                                    if (pointerKey != keyInvalid) {
                                        pointerCode = pointerKey == keyIdPower ? 0x7f :
                                                      emateArtKeyCode(int(pointerKey) - int(emateKey(0)));
                                        if (pointerCode >= 0 && !keysHeld[pointerCode])
                                            machine->setKey(uint8_t(pointerCode), true);
                                    } else if (x >= display.screenLeft() && x < display.screenLeft() + width && y >= 0 && y < height) {
                                        pressed = true;
                                        movePen(x, y);
                                    }
                                }
                            }
                            break;
                        case SDL_MOUSEMOTION:
                            if (pressed) {
                                const auto [x, y] = display.point(event.motion.x, event.motion.y);
                                movePen(x, y);
                            }
                            break;
                    }
                }
            }
            if (releasePowerAt && releasePowerAt <= machine->clocks()) {
                machine->setKey(0x7f, false);
                releasePowerAt = 0;
            }
            replay.DispatchEmate((machine->clocks() - replayStart) / clocksPerMs, *machine, capture);
            if (desktop && machine->isLidClosed() != reportedLidClosed) {
                reportedLidClosed = machine->isLidClosed();
                desktop->Event("treo-lid", reportedLidClosed ? "closed" : "open");
            }
            auto until = std::min(end, machine->clocks() + sliceClocks());
            if (releasePowerAt) until = std::min(until, releasePowerAt);
            if (replay.NextEventMs() < UINT64_MAX / clocksPerMs)
                until = std::min(until, replayStart + replay.NextEventMs() * clocksPerMs);
            if (!headless || dock.Busy() || infrared.Active() ||
                serialConfig.kind != HostSerial::Kind::off)
                until = std::min(until, pacing.due(machine->clockHz()));
            if (machine->clocks() >= until) SDL_Delay(1);
            if (!machine->runTo(until) && !machine->stopped()) {
                cerr << "Newton stopped advancing before the next event." << endl;
                return false;
            }
            audio.service();
            if (display.window() && machine->clocks() >= drawAt) {
                drawAt = machine->clocks() + machine->clockHz() / 30;
                machine->render(frame.data());
                DeviceKeyMask shown = deviceKeyBit(pointerKey);
                if (machine->hasKeyboard()) {
                    const auto& controls = display.controls();
                    for (size_t i = 0; i < controls.count; ++i)
                        if (keysHeld[emateArtKeyCode(int(i))]) shown |= deviceKeyBit(controls.buttons[i].key);
                }
                display.draw(frame.data(), shown);
            }
        }
        if (dock.Busy()) {
            dock.Cancel();
            while (dock.Busy()) {
                if (auto result = dock.Service()) dockResult = std::move(result);
                else SDL_Delay(1);
            }
        }
        if (options.newtonDockAction && (!dockResult || !dockResult->ok)) {
            if (dockResult && !dockResult->message.empty()) cerr << dockResult->message << endl;
            return false;
        }
        if (machine->stopped()) {
            const auto access = machine->stopAccess();
            cerr << "Unmodelled Voyager bus " << (access.write ? "write" : "read") << " at 0x" << std::hex
                 << access.address << " (PC 0x" << access.pc << ')' << std::dec << endl;
            return false;
        }
        for (const auto& result : replay.SnapshotResults())
            if (result == "failed") {
                cerr << "Could not save a Newton replay snapshot." << endl;
                return false;
            }
        if (closedByLauncher && options.saveOnDisconnect && !save(*options.saveOnDisconnect)) {
            cerr << why << endl;
            return false;
        }
        if (options.newtonSave && !save(*options.newtonSave)) {
            cerr << why << endl;
            return false;
        }
        if (options.newtonCardExport) {
            const auto& image = machine->pcCard().image();
            if (image.empty() || !frondSession::writeAtomicFrond(*options.newtonCardExport, image.data(), image.size())) {
                cerr << "Could not export the Newton card." << endl;
                return false;
            }
        }
        return !options.framebufferOutput || capture(options.framebufferOutput->c_str());
    }

    bool runNewton(DeviceType5 device, std::vector<uint8_t> rom, const std::vector<uint8_t>& saved, const Options& options,
                   const SpeedSetting5& speed, uint32_t memorySize, bool otherFirmware) {
        if (otherFirmware && options.newtonDockAction) {
            cerr << "Newton Dock is unavailable with this debug firmware." << endl;
            return false;
        }
        if (options.script) {
            cerr << "This MessagePad build uses --input-replay for recorded input." << endl;
            return false;
        }
        if (options.engine == "fast") {
            cerr << "This Newton currently uses Exact." << endl;
            return false;
        }
        const auto* profile = deviceProfile5(device);
        if (!memorySize) memorySize = profile->maxRam;
        if (device == deviceTypeNewtonMp120 && options.ramSize) {
            const auto mib = *options.ramSize;
            if (mib != 1 && mib != 2) {
                cerr << "MessagePad 120 takes --ram-size 1 or 2." << endl;
                return false;
            }
            if (!saved.empty() && (mib << 20) != memorySize) {
                cerr << "--ram-size doesn't match the saved MessagePad 120 memory size." << endl;
                return false;
            }
            memorySize = mib << 20;
        }
        auto machine = NewtonMachine::create(std::move(rom), device, memorySize);
        if (!machine) {
            cerr << "Could not start the Newton." << endl;
            return false;
        }

        std::string why;
        if (!saved.empty() && !machine->loadState(saved.data(), saved.size(), why)) {
            cerr << why << endl;
            return false;
        }
        machine->setBattery(options.battery);
        if (options.newtonBackupBattery) {
            if (frondControl::MachineControl(device).backupBattery(*options.newtonBackupBattery) != frondControl::Result::Ready) {
                cerr << "--newton-backup-battery takes a level from 0 to 100." << endl;
                return false;
            }
            machine->setBackupBattery(*options.newtonBackupBattery);
        }
        if (options.newtonReset) {
            if (*options.newtonReset != "soft" && *options.newtonReset != "hard") {
                cerr << "--newton-reset takes soft or hard" << endl;
                return false;
            }
            machine->reset(*options.newtonReset == "hard");
        }
        if (options.newtonCardSlot && *options.newtonCardSlot != 1) {
            cerr << "This Newton has one card slot." << endl;
            return false;
        }
        if (!setupNewtonCard(*machine, options)) return false;

        auto serial = std::make_unique<HostSerial>();
        HostSerial::Config serialConfig;
        NewtonLocalTalkUdp localTalk;
        const auto serialState = [&] { return localTalk.active() ? "localtalk" : serial->Describe(); };
        const auto setSerial = [&](const std::string& route, bool legacyLaunch) {
            if (isLocalTalkRoute(route)) {
                if (!legacyLaunch && !deviceProfileRuns5(*deviceProfile5(device), DeviceHardware5::localTalk)) {
                    why = "LocalTalk over UDP is unavailable on this Newton.";
                    return false;
                }
                const auto separator = route.find(':');
                const auto address = separator == std::string::npos ? std::string{} : route.substr(separator + 1);
                if (separator != std::string::npos && address.empty()) {
                    why = "LocalTalk: missing interface address";
                    return false;
                }
                if (!localTalk.start(machine->localTalk(), machine->clocks(), address, why)) return false;
                serial->Stop();
                serialConfig = {};
                return true;
            }
            HostSerial::Config next;
            if (!HostSerial::Parse(route, next, true) || next.kind == HostSerial::Kind::syncManager) {
                why = "Choose an available Newton serial route.";
                return false;
            }
            if (!localTalk.active() && HostSerial::Format(next) == HostSerial::Format(serialConfig)) return true;
            // Open the new endpoint before dropping the one the Newton is using.
            auto replacement = std::make_unique<HostSerial>();
            if (!replacement->Start(&machine->serialPort(), next, why)) return false;
            localTalk.stop();
            serial = std::move(replacement);
            serialConfig = next;
            return true;
        };
        if (options.serial && !setSerial(*options.serial, true)) {
            cerr << "serial: " << why << endl;
            return false;
        }
        if (localTalk.active() || serialConfig.kind != HostSerial::Kind::off) cout << "serial: " << serialState() << endl;
        HostSerial infrared;
        HostSerial::Config infraredConfig;
        if (options.infrared && *options.infrared != "printer" &&
            (!HostSerial::Parse(*options.infrared, infraredConfig) ||
             infraredConfig.kind == HostSerial::Kind::syncManager)) {
            cerr << "MessagePad infrared takes off, pty, tcp:PORT or unix:PATH" << endl;
            return false;
        }
        if (!infrared.Start(&machine->infraredPort(), infraredConfig, why)) {
            cerr << "infrared: " << why << endl;
            return false;
        }
        if (infraredConfig.kind != HostSerial::Kind::off)
            cout << "infrared: Sharp ASK bytes, " << infrared.Describe() << endl;

        frondNative::NewtonDockJob dock(*machine);
        std::optional<frondNewton::DockJobResult> dockResult;
        if (!startNewtonDock(dock, options, localTalk.active() || serialConfig.kind != HostSerial::Kind::off)) return false;
        constexpr int width = NewtonLcdA::width;
        const int height = machine->display().screenHeight();
        const int touchHeight = machine->display().touchHeight();
        InputReplay replay;
        if (options.inputReplay &&
            (!replay.Load(*options.inputReplay, width, touchHeight, why) || !replay.IsNewtonReplay())) {
            cerr << (why.empty() ? "MessagePad replay accepts pen, power and snapshot events" : why) << endl;
            return false;
        }
        if (options.runFor && !replay.Finished() && replay.LastEventMs() >= uint64_t(*options.runFor) * 1000) {
            cerr << "input replay extends beyond --run-for duration" << endl;
            return false;
        }
        const bool headless = options.runFor && options.windowHidden;
        NewtonDisplay display(device, width, height, options);
        if (!headless && !display.open(options.windowHidden)) {
            cerr << "Could not open the Newton display: " << SDL_GetError() << endl;
            return false;
        }
        NewtonAudio audio(44100, options.audioPeriod);
        if (!headless) {
            if (!options.disableAudio && !audio.setEnabled(true))
                cerr << "Could not open Newton audio: " << SDL_GetError() << endl;
            machine->setPcmOutput([](void* context, uint32_t sample) {
                static_cast<NewtonAudio*>(context)->push(sample, 44100);
            }, &audio);
        }
        std::vector<uint32_t> frame(width * height);
        const auto readPixels = [&] {
            const auto& display = machine->display();
            if (!machine->displayPowered()) {
                std::fill(frame.begin(), frame.end(), 0xff000000);
                return;
            }
            // The ROM's working contrast range is centred at 0x8a.
            const auto ink = uint32_t(std::clamp(0x8a - int(display.contrast()), 0, 0x80));
            const uint32_t paper = machine->backlightOn() ? 0xffc3e7d3 : 0xffffffff;
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    frame[y * width + x] = display.pixel(x, y) ? 0xff000000u | (ink * 0x010101u) : paper;
        };
        const auto capture = [&](const char* path) {
            readPixels();
            std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)> screenshot(
                SDL_CreateRGBSurfaceWithFormatFrom(frame.data(), width, height, 32, width * sizeof(uint32_t),
                                                  SDL_PIXELFORMAT_ARGB8888), SDL_FreeSurface);
            return screenshot && IMG_SavePNG(screenshot.get(), path) == 0;
        };
        const auto save = [&](const std::string& path) {
            frondSession::Contents contents;
            contents.deviceName = deviceName5(device);
            contents.displayMode = int32_t(profile->defaultDisplay);
            contents.ramSize = memorySize;
            contents.nor = machine->firmware();
            if (otherFirmware) {
                frondNative::SessionRecords records;
                records.anyFirmware = true;
                contents.metadata = frondNative::sessionMetadata(records);
            }
            if (!machine->saveState(contents.savestate, why)) return false;
            std::error_code ec;
            const std::filesystem::path dest(path);
            const bool folder = std::filesystem::is_directory(dest, ec);
            if (folder ? frondSession::saveFolder(dest, contents) : frondSession::saveV7(dest, contents)) return true;
            why = "Could not save the MessagePad session.";
            return false;
        };
        std::unique_ptr<DesktopChannel> desktop;
        if (options.desktopSocket) {
            desktop = std::make_unique<DesktopChannel>(*options.desktopSocket);
            EnableDesktopMatches(*desktop);
        }
        std::string desktopDock;
        uint64_t lastDockProgress = 0;
        bool closedByLauncher = false;
        uint64_t replayStart = machine->clocks();
        const uint64_t startClock = machine->clocks();
        const uint64_t end = options.runFor ? startClock + uint64_t(*options.runFor) * NewtonRunt::cpuHz : UINT64_MAX;
        const auto sliceClocks = [&] { return NewtonRunt::cpuHz / (localTalk.active() ? 40'000 : infraredConfig.kind != HostSerial::Kind::off ? 1'000 : 120); };
        NewtonPacing pacing{speed, startClock};
        uint64_t drawAt = 0;
        bool running = true, penDown = false;
        int penX = 0, penY = 0;
        const auto movePen = [&](int x, int y, bool down) {
            penX = x;
            penY = y;
            const bool onGlass = x >= 0 && x < width && y >= 0 && y < int(touchHeight);
            penDown = down && onGlass;
            machine->setPen(x, y, penDown);
        };
        const auto control = [&] {
            if (!desktop) return;
            if (!desktopDock.empty()) {
                const auto cancel = desktop->CheckCancel(desktopDock);
                if (cancel != DesktopChannel::Cancel::none) dock.Cancel();
                if (cancel == DesktopChannel::Cancel::gone) {
                    closedByLauncher = true;
                    if (!dock.Busy()) running = false;
                }
                return;
            }
            DesktopChannel::Request request;
            const auto poll = desktop->Receive(request);
            if (poll == DesktopChannel::Poll::closed) {
                closedByLauncher = true;
                running = false;
                return;
            }
            if (poll != DesktopChannel::Poll::request) return;
            const auto& command = request.command;
            const auto& arg = request.argument;
            const auto reply = [&](bool ok, const std::string& code, const std::string& detail = {}) {
                desktop->Reply(request.id, ok, code, detail);
            };
            if (newtonHostControl(command, arg, display, audio, pacing, machine->clocks(), drawAt, [&] { movePen(0, 0, false); }, reply)) {
                desktop->Flush();
                return;
            }
            if (command.rfind("newton-dock-", 0) == 0) {
                if (otherFirmware) {
                    reply(false, "unsupported", "Newton Dock is unavailable with this firmware.");
                    return;
                }
                const auto action = frondNative::NewtonAction(std::string_view(command).substr(12));
                const bool named = action && *action == frondNewton::DockAction::remove;
                const bool noArgument = action && (*action == frondNewton::DockAction::applications ||
                                                   *action == frondNewton::DockAction::sync);
                const bool valid = named ? !arg.empty() : noArgument ? arg.empty() : frondPosix::IsAbsolutePath(arg);
                if (!action || !valid) {
                    reply(false, "argument", "Choose a Newton Dock action and file.");
                } else if (localTalk.active() || serialConfig.kind != HostSerial::Kind::off) {
                    reply(false, "serial", "Turn off serial forwarding before starting Newton Dock.");
                } else if (dock.Start({*action, named ? "" : arg, named ? arg : ""}, why)) {
                    desktopDock = request.id;
                    lastDockProgress = 0;
                } else {
                    reply(false, "dock", why);
                }
            } else if (newtonCardControl(*machine, device, otherFirmware, dock.Busy(), command, arg, reply)) {
            } else if (command == "serial-state") {
                reply(true, "serial", serialState());
            } else if (command == "irda-state") {
                reply(true, "irda", infrared.Describe());
            } else if (command == "serial-mode") {
                if (dock.Busy()) {
                    reply(false, "serial", "Finish the Newton Dock operation first.");
                } else if (setSerial(arg, false)) {
                    reply(true, "serial", serialState());
                } else {
                    reply(false, "serial", why);
                }
            } else if (command == "irda-mode") {
                HostSerial::Config next;
                if (arg == "printer") {
                    reply(false, "unsupported", "Infrared printing is unavailable on this Newton.");
                } else if (!HostSerial::Parse(arg, next) || next.kind == HostSerial::Kind::syncManager) {
                    reply(false, "irda", "Choose an available Newton infrared route.");
                } else if (infrared.Start(&machine->infraredPort(), next, why)) {
                    infraredConfig = next;
                    reply(true, "irda", infrared.Describe());
                } else {
                    infraredConfig = {};
                    reply(false, "irda", why);
                }
            } else if (command == "modem-state") {
                reply(true, "modem", machine->pcCard().modemStatus());
            } else if (command == "save") {
                if (!frondPosix::IsAbsolutePath(arg)) reply(false, "argument", "Choose a session file.");
                else if (save(arg)) reply(true, "saved");
                else reply(false, "save", why);
            } else if (command == "input-replay") {
                if (replay.Load(arg, width, touchHeight, why) && replay.IsNewtonReplay()) {
                    replayStart = machine->clocks();
                    reply(true, "replaying");
                } else {
                    reply(false, "input", why.empty() ? "Unsupported MessagePad replay." : why);
                }
            } else if (command == "reset" || command == "hard-reset") {
                machine->reset(command == "hard-reset");
                penDown = false;
                reply(true, "reset");
            } else if (command == "battery-state") {
                reply(true, "battery", machine->batterySetting().Describe() + " no-charging");
            } else if (command == "battery") {
                BatteryPower setting;
                if (!BatteryPower::Parse(arg, setting)) reply(false, "argument", "Use max, level N or host N (0–100).");
                else {
                    machine->setBattery(setting);
                    reply(true, "battery", machine->batterySetting().Describe() + " no-charging");
                }
            } else if (command == "power") {
                machine->pressPower();
                reply(true, "power");
            } else if (command == "sync-state") {
                reply(true, "sync", frondSync::SyncManager::Get().Status().Describe());
            } else if (command == "hardware-lab") {
                if (arg.find("serial-overrun=") != 0 && frondLab::Set(device, arg)) reply(true, "hardware-lab", arg);
                else reply(false, "argument", "Invalid or unavailable hardware test.");
            } else if (command == "network-state" || command == "keyboard-state") {
                reply(true, command, "off");
            } else if (command == "device-state") {
                reply(true, "device", deviceName5(device));
            } else if (command == "window-id") {
                const auto id = nativeWindowId(display.window());
                if (!id.empty()) reply(true, "window", id);
                else reply(false, "unsupported", "The window is not an X11 window.");
            } else if (command == "window-show") {
                SDL_ShowWindow(display.window());
                reply(true, "window", "shown");
            } else if (command == "quit") {
                reply(true, "quit");
                running = false;
            } else {
                reply(false, "unsupported", "This command is unavailable on the MessagePad.");
            }
            desktop->Flush();
        };
        while (running && machine->clocks() < end && !machine->stopped()) {
            if (frondLab::Current().serialDelayMs) frondLab::Current().nowNs = uint64_t(__uint128_t(machine->clocks()) * 1000000000 / NewtonRunt::cpuHz);
            serial->Service();
            localTalk.service(machine->clocks());
            infrared.Service();
            if (dock.Busy()) {
                const auto progress = dock.Progress();
                if (desktop && !desktopDock.empty() && progress != lastDockProgress) {
                    lastDockProgress = progress;
                    desktop->Event("sd-progress", std::to_string(progress >> 32) + " " +
                                                  std::to_string(uint32_t(progress)));
                    desktop->Flush();
                }
                if (auto result = dock.Service()) {
                    if (desktop && !desktopDock.empty()) {
                        if (!closedByLauncher) desktop->Reply(desktopDock, result->ok, result->ok ? "done" : "dock", result->message);
                        desktopDock.clear();
                    } else {
                        dockResult = std::move(result);
                        if (!dockResult->message.empty()) (dockResult->ok ? cout : cerr) << dockResult->message << endl;
                    }
                }
            }
            control();
            if (closedByLauncher && !dock.Busy()) break;
            if (!headless) {
                SDL_Event event;
                while (SDL_PollEvent(&event)) {
                    switch (event.type) {
                        case SDL_RENDER_TARGETS_RESET: display.invalidate(); break;
                        case SDL_QUIT:
                            if (desktop) desktop->Event("close");
                            else running = false;
                            break;
                        case SDL_WINDOWEVENT:
                            if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) movePen(0, 0, false);
                            if (event.window.event == SDL_WINDOWEVENT_CLOSE) {
                                if (desktop) desktop->Event("close");
                                else running = false;
                            }
                            break;
                        case SDL_KEYDOWN:
                            if (!event.key.repeat && event.key.keysym.sym == SDLK_F10) machine->pressPower();
                            if (!dock.Busy() && !event.key.repeat && event.key.keysym.sym == SDLK_F8) {
                                if (machine->pcCard().present()) machine->ejectCard();
                                else if (!desktop || (!otherFirmware &&
                                             newtonCard::supported(device, 1, machine->pcCard().media())))
                                    machine->reinsertCard();
                                if (desktop) desktop->Event("newton-card", newtonCardState(machine->pcCard(), 1));
                            }
                            if (!dock.Busy() && !event.key.repeat && event.key.keysym.sym == SDLK_F11) {
                                machine->reset(false);
                                penDown = false;
                            }
                            break;
                        case SDL_MOUSEBUTTONDOWN:
                        case SDL_MOUSEBUTTONUP:
                            if (event.button.button == SDL_BUTTON_LEFT) {
                                if (desktop && event.type == SDL_MOUSEBUTTONDOWN) focusEmbeddedWindow(display.window());
                                const auto [x, y] = display.point(event.button.x, event.button.y);
                                movePen(x, y, event.type == SDL_MOUSEBUTTONDOWN);
                            }
                            break;
                        case SDL_MOUSEMOTION:
                            if (penDown) {
                                const auto [x, y] = display.point(event.motion.x, event.motion.y);
                                movePen(x, y, true);
                            }
                            break;
                    }
                }
            }
            if (!running) break;
            constexpr auto clocksPerMs = NewtonRunt::cpuHz / 1000;
            if (machine->clocks() >= replayStart)
                replay.DispatchNewton((machine->clocks() - replayStart) / clocksPerMs, *machine, capture);
            uint64_t until = std::min(end, machine->clocks() + sliceClocks());
            if (replay.NextEventMs() <= (UINT64_MAX - replayStart) / clocksPerMs)
                until = std::min(until, replayStart + replay.NextEventMs() * clocksPerMs);
            if (!options.runFor) until = std::min(until, pacing.due(NewtonRunt::cpuHz));
            if (until <= machine->clocks()) SDL_Delay(1);
            if (!machine->runTo(until)) {
                if (machine->stopped()) break;
                cerr << "MessagePad stopped advancing before the next event" << endl;
                return false;
            }
            audio.service();
            if (display.window() && machine->clocks() >= drawAt) {
                drawAt = machine->clocks() + NewtonRunt::cpuHz / 30;
                readPixels();
                const auto held = penDown ? deviceControlAt(display.controls(), width, height, penX, penY) : keyInvalid;
                display.draw(frame.data(), deviceKeyBit(held));
            }
        }
        if (machine->stopped()) {
            const auto access = machine->stopAccess();
            cerr << "Unmodelled MessagePad bus " << (access.write ? "write" : "read")
                 << " at 0x" << std::hex << access.address << " (PC 0x" << access.pc << ')' << std::dec << endl;
            return false;
        }
        for (const auto& result : replay.SnapshotResults()) {
            if (result == "failed") {
                cerr << "could not save a MessagePad replay snapshot" << endl;
                return false;
            }
        }
        if (options.newtonDockAction && (!dockResult || !dockResult->ok)) {
            if (!dockResult) cerr << "Newton Dock did not complete before exit." << endl;
            return false;
        }
        if (closedByLauncher && options.saveOnDisconnect && !save(*options.saveOnDisconnect)) {
            cerr << why << endl;
            return false;
        }
        if (options.newtonSave && !save(*options.newtonSave)) {
            cerr << why << endl;
            return false;
        }
        if (options.newtonCardExport) {
            const auto& image = machine->pcCard().image();
            if (image.empty() || !frondSession::writeAtomicFrond(*options.newtonCardExport, image.data(), image.size())) {
                cerr << "Could not export the MessagePad card." << endl;
                return false;
            }
        }
        return !options.framebufferOutput || capture(options.framebufferOutput->c_str());
    }

    std::string changeNokiaMmc(const std::filesystem::path& path, const std::string& image,
                              const std::optional<std::string>& keep,
                              const std::function<bool(const std::string&)>& exportOld = {}) {
        namespace fs = std::filesystem;
        std::error_code error;
        fs::path session;
        if (!fs::is_directory(path, error) || !frondMachine::sessionFile(path, session))
            return "Choose a stopped Nokia 9110 machine folder.";
        const auto coreLock = session.string() + ".core";
        const frondStorage::Fd lock(open(coreLock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644));
        if (lock.fd < 0 || flock(lock.fd, LOCK_EX | LOCK_NB) != 0)
            return "Stop the Nokia 9110 before changing its MMC.";
        const bool removing = image == "empty";
        if (!removing && (!fs::is_regular_file(image, error) ||
            !frondNokiaGeosMmcImage::fits(fs::file_size(image, error)) || error))
            return "Choose a raw MMC image with a supported size, or empty.";

        std::array<uint8_t, SessionFile5::kHeaderBytes> header{};
        uint32_t version = 0;
        std::string device;
        {
            std::ifstream file(session, std::ios::binary);
            if (!file.read(reinterpret_cast<char*>(header.data()), header.size()) ||
                !frondSession::peekHeader(header.data(), header.size(), version, device) ||
                version < SessionFile5::kVersionV7 ||
                (device != deviceName5(deviceTypeNokia9110) && device != deviceName5(deviceTypeNokia9110i)))
                return "Choose a saved Nokia 9110 or 9110i machine.";
        }
        frondSession::Contents contents;
        fs::path folder;
        if (!frondSession::loadPath(path, contents, folder))
            return "Couldn't open the Nokia 9110 machine.";
        const auto type = communicatorImage::inspect(contents.nor.data(), contents.nor.size()).device;
        if (!isNokiaGeosRunner(type) || contents.deviceName != deviceName5(type) ||
            contents.ramSize != deviceProfile5(type)->minRam ||
            contents.displayMode != int(DisplayMode::mode_640x200) ||
            !contents.nand.empty() || !contents.memory.empty() || contents.savestate.empty() ||
            contents.media.size() > 1 ||
            (!contents.media.empty() && (contents.media.front().kind != frondMachine::kindSd ||
                !contents.media.front().inserted || contents.media.front().writeProtected ||
                !frondNokiaGeosMmcImage::fits(contents.media.front().physicalSize))))
            return "The Nokia machine needs its matching PDA flash, saved state and original MMC.";

        struct ReleaseCard {
            ~ReleaseCard() {
                sdCardReset();
                frondSdCandidate::releaseUnused();
            }
        } releaseCard;
        frondNative::slotCards().sdProtected = false;
        NokiaGeosSoc machine(type, std::move(contents.nor), false);
        if (!frondNative::attachFolderMedia(contents, folder, frondMachine::kindSd) ||
            (!contents.media.empty() && !machine.MountColdMmc()) ||
            !machine.Load(contents.savestate.size(), contents.savestate.data()))
            return "Couldn't restore the original Nokia 9110 state and MMC.";

        if (sdCardInitialized()) {
            if (!keep || !fs::create_directory(*keep, error))
                return "Choose a new folder for the outgoing card.";
            const fs::path dest(*keep);
            const auto old = frondNative::exportSd(dest / "mmc.img");
            if (!old.ok) {
                fs::remove(dest, error);
                return "Couldn't export the outgoing MMC.";
            }
            if (exportOld && !exportOld((dest / "mmc.img").string()))
                return "Couldn't write the outgoing MMC image. The machine still has its original card.";
        } else if (removing || keep) {
            return "This Nokia 9110 has no MMC to remove or export.";
        }
        if (removing) sdCardReset();
        else if (!frondNative::loadSdImage(folder, type, image).ok)
            return "Couldn't load the new MMC image.";
        if (!machine.ReplaceColdMmc() || !frondNative::saveMachine(folder, machine, path, folder))
            return "Couldn't save the Nokia machine with the MMC change.";
        return {};
    }

    bool run(const Options& requested) {
        frondLab::Current() = {};
        frondNative::managedMicrodriveFolder().clear();
        frondNative::microdriveGeneration().clear();
        cfIn = cfSwapped = false;
        lifeDriveDisk.clear();
        sdInsertOnSwap = true;
        frondNative::slotCards().cfProtected = false;
        frondNative::slotCards().jacketCfProtected = false;
        Options options = requested;
        auto& lab = frondNet::WifiLab::Current();
        lab.Reset();
        if (options.wifiSecurity) lab.mode = *options.wifiSecurity;
        if (!options.cardSwap && (options.cardIdentity || options.cardProtected)) {
            cerr << "--card-identity and --card-protected go with --card-swap" << endl;
            return false;
        }
        if (!options.cardSwap && (options.sd2CardIdentity || options.sd2CardProtected)) {
            cerr << "--sd2-card-identity and --sd2-card-protected go with --card-swap" << endl;
            return false;
        }
        if (options.sd2CardProtected && !options.sd2CardIdentity) {
            cerr << "--sd2-card-protected requires --sd2-card-identity" << endl;
            return false;
        }
        if (options.gdbPort && (*options.gdbPort == 0 || *options.gdbPort > 65535)) {
            cerr << "GDB port must be 1..65535" << endl;
            return false;
        }

        if (options.framebufferOutput && !options.runFor) {
            cerr << "--framebuffer-output requires --run-for" << endl;
            return false;
        }
        if (options.runFor && (options.script || *options.runFor == 0)) {
            cerr << "--run-for requires a positive duration and cannot be combined with --script" << endl;
            return false;
        }
        if (options.desktopSocket && (options.runFor || options.script)) {
            cerr << "--desktop-socket cannot be combined with --run-for or --script" << endl;
            return false;
        }
        if (options.testPalmWifi && (!options.desktopSocket || options.saveOnDisconnect)) {
            cerr << "--test-palm-wifi needs --desktop-socket and disables session saves" << endl;
            return false;
        }
        if (options.saveOnDisconnect && (!options.desktopSocket || !frondPosix::IsAbsolutePath(*options.saveOnDisconnect))) {
            cerr << "--save-on-disconnect takes an absolute path and needs --desktop-socket" << endl;
            return false;
        }
        if (options.saveOnDisconnect) {
            string error;
            if (!LockSessionForCore(*options.saveOnDisconnect, error)) {
                cerr << error << endl;
                return false;
            }
        }
        if (options.nokiaMmcKeep && !options.nokiaMmcChange) {
            cerr << "--nokia-mmc-keep requires --nokia-mmc-change" << endl;
            return false;
        }
        if (options.nokiaMmcChange) {
            if (options.desktopSocket || options.workFolder || options.sd || options.cardSwap ||
                options.runFor || options.script || options.pcComListDrives || options.pcComList || options.pcComGet ||
                options.pcComFiles || options.pcComInfrared || options.pcComBackup || options.pcComRestore || options.pcComContacts) {
                cerr << "--nokia-mmc-change is a standalone operation" << endl;
                return false;
            }
            const auto error = changeNokiaMmc(options.norOrSession, *options.nokiaMmcChange, options.nokiaMmcKeep);
            if (!error.empty()) cerr << error << endl;
            return error.empty();
        }
        HostSerial::Config serialConfig;
        // modem: the core's Hayes modem on the serial port, on devices with capabilities.modem.
        const bool serialModem = options.serial && *options.serial == "modem";
        // printer: Frond Printer on the serial port, on boards whose port gives guest time (HostUartPort::ModemSide).
        const bool wprtPrinter = options.serial && *options.serial == "plp-printer";
        const bool serialPrinter = options.serial && (*options.serial == "printer" || wprtPrinter);
        const bool localTalkRoute = isLocalTalkRoute(options.serial);
        if (options.serial && !serialModem && !serialPrinter && !localTalkRoute &&
            !HostSerial::Parse(*options.serial, serialConfig, true)) {
            cerr << "--serial must be off, pty, tcp:PORT (PORT 0..65535), unix:PATH, host:PATH, sync, modem, printer or plp-printer" << endl;
            return false;
        }
        HostSerial::Config infraredConfig;
        const bool infraredPhone = options.infrared && *options.infrared == "phone";
        const bool infraredPrinter = options.infrared && *options.infrared == "printer";
        const bool infraredSync = options.infrared && *options.infrared == "sync";
        if (options.infrared && !infraredPhone && !infraredPrinter && !infraredSync && !HostSerial::Parse(*options.infrared,infraredConfig)) {
            cerr << "--irda must be off, pty, tcp:PORT, unix:PATH, phone, printer or sync" << endl; return false;
        }
        const unsigned zaurusUsbProbe = options.zaurusUsbProbe + options.zaurusUsbStorageProbe +
                                        options.zaurusUsbNetworkProbe + options.zaurusUsbWriteCheck.has_value() +
                                        options.zaurusPcLinkFiles.has_value();
        if (options.zaurusPcLinkFiles && (!*options.zaurusPcLinkFiles || *options.zaurusPcLinkFiles > UINT16_MAX)) {
            cerr << "--zaurus-pc-link-files needs a TCP port from 1 to 65535" << endl;
            return false;
        }
        if (zaurusUsbProbe > 1 || (zaurusUsbProbe && options.usb)) {
            cerr << "Choose only one USB connection or Zaurus USB probe" << endl;
            return false;
        }
        optional<UsbBusHost::StorageWriteCheck> storageWriteCheck;
        if (options.zaurusUsbWriteCheck) {
            const auto& args = *options.zaurusUsbWriteCheck;
            UsbBusHost::StorageWriteCheck check{};
            const auto& lba = args[0];
            const auto parsed = std::from_chars(lba.data(), lba.data() + lba.size(), check.lba);
            const auto readSector = [](const string& path, auto& sector) {
                std::ifstream input(path, std::ios::binary);
                return input.read(reinterpret_cast<char*>(sector.data()), sector.size()) &&
                       input.peek() == std::char_traits<char>::eof();
            };
            if (parsed.ec != std::errc{} || parsed.ptr != lba.data() + lba.size() || !check.lba ||
                !readSector(args[1], check.expected) || !readSector(args[2], check.replacement) ||
                check.expected == check.replacement) {
                cerr << "The Zaurus Drive write check needs a nonzero decimal LBA and two different 512-byte files." << endl;
                return false;
            }
            storageWriteCheck = std::move(check);
        }
        HostSerial::Config usbConfig;
        // on plugs in the cable for a device with a USB network link.
        const bool usbCable = options.usb && *options.usb == "on";
        const bool usbDrive = options.usb && options.usb->rfind("drive:", 0) == 0;
        if (options.usb && !usbCable && !HostSerial::Parse(usbDrive ? options.usb->substr(6) : *options.usb, usbConfig)) {
            cerr << "--usb must be off, on, pty, tcp:PORT (PORT 0..65535), unix:PATH, sync, drive:tcp:PORT or drive:unix:PATH" << endl;
            return false;
        }
        {
            frondSync::SyncOptions sync;
            sync.network = options.syncNetwork;
            sync.root = options.syncFolder.value_or("");
            sync.profile = options.syncProfile.value_or("");
            sync.machineKey = options.syncMachine.value_or("");
            sync.userName = options.syncUser.value_or("");
            sync.network = sync.network || frondSync::ConfiguredHotSyncUsesNetwork(sync);
            frondSync::SyncManager::Get().Configure(sync);
            frondSync::SyncManager::Get().SetListener([](const std::string& line) { cout << "sync: " << line << endl; });
        }
        if (options.audioPeriod < 64 || options.audioPeriod > 8192) {
            cerr << "--audio-period must be 64..8192 frames" << endl;
            return false;
        }
        if (options.mips && *options.mips == 0) {
            cerr << "MHz must be finite" << endl;
            return false;
        }
        SpeedSetting5 speed;
        if (options.speed && !SpeedSetting5::Parse(*options.speed, speed)) {
            cerr << "--speed must be " << SpeedSetting5::Choices() << endl;
            return false;
        }
        if (options.speed && options.mips) {
            cerr << "--speed and --mips can't be used together" << endl;
            return false;
        }

        DeviceType5 requestedDevice = deviceTypeInvalid;
        if (options.device) {
            const auto* profile = deviceProfileNamed5(options.device->c_str());
            if (!profile) {
                cerr << "unknown device profile " << *options.device << endl;
                return false;
            }
            if (profile->deviceType == deviceTypeInvalid) {
                cerr << profile->name << " isn't supported yet" << endl;
                return false;
            }
            requestedDevice = profile->deviceType;
        }

        Buffer nor{}, nand{}, memory{}, savestate{};
        RomInfo5 romInfo;
        optional<DisplayMode> displayMode = nullopt;
        uint32_t ramSize{0};

        bool embeddedCard = false;
        DeviceType5 sessionDevice = DeviceType5::deviceTypeInvalid;
        string sessionFolder;
        std::optional<clieHheFirmware::RomImage> clieRom;
        std::vector<uint8_t> newtonRom, newtonState;
        bool newtonOtherFirmware = false;
        if (!readSession(options, nor, nand, memory, savestate, ramSize, romInfo, displayMode,
                         requestedDevice, sessionDevice, embeddedCard, sessionFolder, clieRom, newtonRom,
                         newtonState, newtonOtherFirmware))
            return false;
        if (!newtonRom.empty()) {
            if (newtonImage::RunsVoyager(sessionDevice))
                return runVoyager(sessionDevice, std::move(newtonRom), newtonState, options, speed, newtonOtherFirmware);
            return runNewton(sessionDevice, std::move(newtonRom), newtonState, options, speed, ramSize, newtonOtherFirmware);
        }
        if (localTalkRoute) {
            cerr << "--serial " << *options.serial << " currently requires an Original MessagePad" << endl;
            return false;
        }
        if (options.newtonSave || options.newtonReset || options.newtonDockAction || options.newtonDockFile ||
            options.newtonDockPackage || options.newtonCard || options.newtonCardExport || options.newtonCardSlot ||
            options.newtonCardProtected || options.newtonCardEject || options.newtonCardReinsert || options.newtonBackupBattery) {
            cerr << "Newton options require an Original MessagePad" << endl;
            return false;
        }
        const string sessionPath = sessionFolder.empty() ? string() : string(options.norOrSession);
        const DeviceType5 deviceType = sessionDevice != DeviceType5::deviceTypeInvalid
            ? sessionDevice : requestedDevice != deviceTypeInvalid ? requestedDevice
                                                                   : romInfo.GetDeviceType();
        const bool a300 = deviceType == deviceTypeA300;
        const bool nokia770 = deviceType == deviceTypeNokia770;
        const bool n8x0 = deviceTypeIsN8x05(deviceType);
        const bool n900 = deviceType == deviceTypeNokiaN900;
        const bool e90 = deviceType == deviceTypeNokiaE90;
        const bool maemo = deviceTypeIsMaemo5(deviceType);
        const bool spitz = deviceTypeIsZaurus5(deviceType);
        const bool zaurus = deviceTypeIsZaurusNand5(deviceType);
        const bool hasMicrodrive = deviceTypeHasMicrodrive5(deviceType);
        const bool z22 = deviceType == deviceTypePalmZ22;
        const bool treo = deviceType == deviceTypeTreo650;
        const bool t5 = deviceType == deviceTypePalmTungstenT5;
        const bool lifeDrive = deviceType == deviceTypePalmLifeDrive;
        const bool treo680 = deviceTypeIsTreo6805(deviceType);
        const bool treoStaged = treo680 || deviceTypeIsTreo700p5(deviceType);
        const bool h4350 = deviceType == deviceTypeH4350;
        const bool x51v = deviceType == deviceTypeAximX51v;
        const bool be300 = deviceType == deviceTypeCasioBe300;
        const bool jornada = deviceTypeIsJornada5(deviceType);
        const bool collie = deviceType == deviceTypeZaurusCollie;
        const bool sa1110 = jornada || collie;
        const bool rita = deviceProfile5(deviceType) && deviceProfile5(deviceType)->board == DeviceBoard5::rita;
        const bool linda = deviceTypeIsLinda5(deviceType);
        const bool helen = deviceProfile5(deviceType) && deviceProfile5(deviceType)->board == DeviceBoard5::omap1510Helen;
        if (rita || helen || linda) {
            using Port = DeviceHardware5;
            if ((linda && options.serial && !frond::symbian::routed(deviceType, Port::serial, *options.serial)) ||
                (options.infrared && !frond::symbian::routed(deviceType, Port::infrared, *options.infrared)) ||
                (options.bluetooth && !frond::symbian::routed(deviceType, Port::bluetooth, *options.bluetooth)) ||
                (options.usb && *options.usb != "off" && !frond::symbian::routed(deviceType, Port::usb, *options.usb))) {
                cerr << "This connection is unavailable on this phone." << endl;
                return false;
            }
        }
        if (options.pcLinkCable && !rita && !helen) {
            cerr << "--pc-link-cable requires a Sony Ericsson P-series phone or Nokia Communicator." << endl;
            return false;
        }
        const auto releaseX51vDisk = [fromSession = sessionDevice != deviceTypeInvalid](uint8_t* bytes) {
            if (fromSession) free(bytes);
            else delete[] bytes;
        };
        const bool rx5915 = deviceType == deviceTypeRx5915;
        std::unique_ptr<uint8_t[], decltype(releaseX51vDisk)> rx5915Dump(
            rx5915 ? static_cast<uint8_t*>(nor.data) : nullptr, releaseX51vDisk);
        std::unique_ptr<uint8_t[], decltype(releaseX51vDisk)> x51vDisk(
            x51v ? static_cast<uint8_t*>(nor.data) : nullptr, releaseX51vDisk);
        std::unique_ptr<uint8_t[], decltype(releaseX51vDisk)> sa1110Rom(
            sa1110 || be300 ? static_cast<uint8_t*>(nor.data) : nullptr, releaseX51vDisk);
        std::unique_ptr<uint8_t[], decltype(releaseX51vDisk)> be300Nand(
            be300 ? static_cast<uint8_t*>(nand.data) : nullptr, releaseX51vDisk);
        const auto treoVariant = treo ? treo650Firmware::identifyIpl(static_cast<const uint8_t*>(nor.data), nor.size)
                                      : treo650Firmware::Variant::Unknown;
        const bool revo = deviceTypeIsPsionEpoc5(deviceType);
        const bool magicCap = deviceType == deviceTypeMagicLinkPic2000 || deviceType == deviceTypeMotorolaEnvoy;
        const bool geos = isNokiaGeosRunner(deviceType);
        if (serialConfig.kind == HostSerial::Kind::hostTty && !geos) {
            cerr << "--serial host:PATH requires a Nokia GEOS Communicator or Original MessagePad" << endl;
            return false;
        }
        if (geos && infraredPrinter && !deviceProfileInfraredPrinter5(*deviceProfile5(deviceType))) {
            cerr << "infrared: Infrared printing is unavailable on this device." << endl;
            return false;
        }
        if ((options.nokiaCsd || options.nokiaTerminal || options.nokiaFaxOutput || options.nokiaFaxInput) && !geos) {
            cerr << "Nokia circuit data options require a Nokia 9110 or 9110i" << endl;
            return false;
        }
        if (options.nokiaPhonePeer && !geos) {
            cerr << "--nokia-phone-peer requires a Nokia GEOS Communicator" << endl;
            return false;
        }
        if ((options.pcComFiles || options.pcComBackup || options.pcComRestore || options.pcComListDrives || options.pcComList || options.pcComGet) && !geos) {
            const char* option = options.pcComFiles ? "--pccom-file" :
                                 options.pcComBackup ? "--pccom-backup" :
                                 options.pcComRestore ? "--pccom-restore" :
                                 options.pcComList ? "--pccom-list" :
                                 options.pcComGet ? "--pccom-get" : "--pccom-list-drives";
            cerr << option << " requires a Nokia GEOS Communicator" << endl;
            return false;
        }
        if (options.pcComContacts && !geos) {
            cerr << "--pccom-contacts requires a Nokia GEOS Communicator" << endl;
            return false;
        }
        if (options.pcComInfrared && (!isNokiaE3g(deviceType) || !options.pcComFiles ||
            (options.infrared && *options.infrared != "off"))) {
            cerr << "--pccom-ir requires Nokia 9000 or 9000i --pccom-file staging and its own infrared port" << endl;
            return false;
        }
        const auto pccomOperations = int(bool(options.pcComFiles)) + int(bool(options.pcComBackup)) +
            int(bool(options.pcComContacts)) +
            int(bool(options.pcComRestore)) + int(options.pcComListDrives) + int(bool(options.pcComList)) + int(bool(options.pcComGet));
        if (geos && options.serial && frond::nokiaGeos::route(deviceType, DeviceHardware5::serial,
                *options.serial, pccomOperations && !options.pcComInfrared, true) != frondConnection::Result::Ready) {
            cerr << "The Nokia cable is busy or this serial connection is unavailable." << endl;
            return false;
        }
        if (geos && options.infrared && frond::nokiaGeos::route(deviceType, DeviceHardware5::infrared,
                *options.infrared, options.pcComInfrared) != frondConnection::Result::Ready) {
            cerr << "The Nokia infrared port is busy or this connection is unavailable." << endl;
            return false;
        }
        if (pccomOperations > 1 || (options.pcComBackup && options.pcComBackup->empty()) ||
            (options.pcComRestore && options.pcComRestore->empty()) ||
            (options.pcComContacts && options.pcComContacts->empty())) {
            cerr << "Use one PCCom operation at a time" << endl;
            return false;
        }
        if (options.pcComList && !frond::nokiaGeos::PcComQuery::validPattern(*options.pcComList)) {
            cerr << "--pccom-list needs a Nokia DOS path or file pattern" << endl;
            return false;
        }
        if (options.pcComGet && (options.pcComGet->size() != 2 || options.pcComGet->back().empty() ||
            !frond::nokiaGeos::PcComQuery::validFile(options.pcComGet->front()))) {
            cerr << "--pccom-get needs a Nokia DOS file path and an output file" << endl;
            return false;
        }
        if (options.pcComBackup || options.pcComContacts) {
            const auto& output = options.pcComBackup ? *options.pcComBackup : *options.pcComContacts;
            std::error_code error;
            const auto status = std::filesystem::symlink_status(output, error);
            if (status.type() != std::filesystem::file_type::not_found ||
                (error && error != std::errc::no_such_file_or_directory)) {
                cerr << (options.pcComBackup ? "PCCom backup" : "PCCom Contacts") <<
                    " output must be a new file: " << output << endl;
                return false;
            }
        }
        const bool hplx = deviceType == deviceTypeHp360lx;
        const bool ipaq210 = deviceType == deviceTypeIpaq210;
        const bool clieHhe = clieRom.has_value();
        const bool clieUnsupported = clieHhe && !clieRom->info.supported;
        if (options.ipaqUart && (!ipaq210 ||
            (*options.ipaqUart != "btuart" && *options.ipaqUart != "stuart") ||
            serialConfig.kind == HostSerial::Kind::off || serialConfig.kind == HostSerial::Kind::syncManager)) {
            cerr << "--ipaq-uart selects btuart or stuart on the iPAQ 210 with --serial pty, tcp:PORT or unix:PATH" << endl;
            return false;
        }
        const bool siboDevice = deviceTypeIsSibo5(deviceType);
        const bool mde = deviceType == deviceTypeMicrosoftDeviceEmulator;
        const deviceEmulator::ImageProfile* mdeImage = nullptr;
        if (mde) {
            string why;
            mdeImage = deviceEmulator::Identify(static_cast<const uint8_t*>(nor.data), nor.size, why);
            const bool newMachine = sessionDevice == deviceTypeInvalid;
            if ((options.mdeScreen || options.mdeEdition) && (mdeImage || !newMachine)) {
                cerr << "--mde-screen and --mde-edition are for a new machine with an image Frond doesn't recognize" << endl;
                return false;
            }
            string customWhy;
            if (!mdeImage && (newMachine ? options.anyFirmware : sessionAnyFirmware) &&
                deviceEmulator::IsCustomImage(static_cast<const uint8_t*>(nor.data), nor.size, customWhy)) {
                if (newMachine) {
                    unsigned width = 240, height = 320;
                    char tail = 0;
                    if (options.mdeScreen && sscanf(options.mdeScreen->c_str(), "%ux%u%c", &width, &height, &tail) != 2) width = 0;
                    const string edition = options.mdeEdition.value_or("pocketpc");
                    mdeImage = edition == "pocketpc" || edition == "smartphone"
                        ? deviceEmulator::CustomImage(edition == "smartphone" ? deviceEmulator::Edition::standard
                                                                              : deviceEmulator::Edition::pocketPc, width, height)
                        : nullptr;
                    if (!mdeImage) {
                        cerr << "--mde-screen takes a Device Emulator screen size such as 240x320, --mde-edition pocketpc or smartphone" << endl;
                        return false;
                    }
                } else {
                    mdeImage = deviceEmulator::FindImage(sessionMdeProfile);
                    if (!mdeImage || mdeImage->os != deviceEmulator::Os::custom) {
                        cerr << "This Device Emulator session has no profile for its image" << endl;
                        return false;
                    }
                }
                cerr << deviceEmulator::CustomImageName(static_cast<const uint8_t*>(nor.data), nor.size) << ": Frond doesn't recognize this image" << endl;
            }
            if (!mdeImage) {
                cerr << why << endl;
                return false;
            }
            cerr << deviceEmulator::ImageLabel(*mdeImage) << endl;
            if (!ramSize && !options.ramSize) ramSize = mdeImage->ramMib << 20;
            displayMode = deviceEmulator::ImageDisplayMode(*mdeImage);
        }
        if ((options.mdeStorage || options.mdeScreen || options.mdeEdition) && !mde) {
            cerr << "--mde-storage, --mde-screen and --mde-edition require a Device Emulator machine" << endl;
            return false;
        }
        DeviceEmulatorBar mdeBar = DeviceEmulatorBar::phone;
        if (options.mdeBar && (!mde || !parseDeviceEmulatorBar(*options.mdeBar, mdeBar))) {
            cerr << "--mde-bar takes phone, numbered or numbered-below on a Device Emulator machine" << endl;
            return false;
        }
        if (options.threeLinkRom && !sibo::supportsThreeLinkRom(deviceType)) {
            cerr << "--3link-rom requires a Series 3, Series 3a or Pocket Book" << endl;
            return false;
        }
        if (options.threeFaxRom && !sibo::supportsThreeFax(deviceType)) {
            cerr << "--3fax-rom requires a Psion Series 3a" << endl;
            return false;
        }
        if (options.acornSpell && deviceType != deviceTypeAcornPocketBook) {
            cerr << "--acorn-spell requires an original Acorn Pocket Book" << endl;
            return false;
        }
        if ((options.workaboutSerial || options.workaboutNicd) && !deviceTypeIsWorkabout5(deviceType)) {
            cerr << "--workabout-serial and --workabout-nicd require a Workabout" << endl;
            return false;
        }
        if (options.sienaLanguage) {
            const auto& l = *options.sienaLanguage;
            if (deviceType != deviceTypePsionSiena) {
                cerr << "--siena-language requires a Siena" << endl;
                return false;
            }
            if (l != "uk" && l != "us" && l != "swedish" && l != "spanish") {
                cerr << "--siena-language must be uk, us, swedish or spanish" << endl;
                return false;
            }
        }
        if (siboDevice && serialConfig.kind == HostSerial::Kind::syncManager) {
            cerr << "--serial sync is for HotSync. Use --serial pty with frond-plp for SIBO Remote Link." << endl;
            return false;
        }
        const bool psionPro = deviceType == deviceTypePsion5mxPro;
        const bool netBook = deviceType == deviceTypePsionNetBook;
        const bool startWithCf = options.compactFlash || options.psionOs;
        if (psionPro && crc::CRC32(static_cast<const uint8_t*>(nor.data), nor.size) != psion5mxProBootFlash5.crc32) {
            cerr << "Expected the Series 5mx Pro v1.09 bootloader image" << endl;
            return false;
        }
        if (options.psionOs && !netBook && (!psionPro || options.compactFlash)) {
            cerr << "--psion-os requires Series 5mx Pro or netBook bootloader firmware. Only netBook also takes --cf." << endl;
            return false;
        }
        const bool psionLink = revo && deviceProfile5(deviceType)->capabilities.serial;
        if (wprtPrinter && !psionLink) {
            cerr << "--serial plp-printer needs a Psion with a serial port" << endl;
            return false;
        }
        if (options.foldOpen && deviceClosedArt(deviceArt(deviceType)) == DeviceArt::none)
            throw runtime_error("--fold is for a machine that folds shut");
        const bool tungstenT = deviceTypeIsPalmOmap15xx5(deviceType);
        const bool hasSlider = deviceTypeHasSlider5(deviceType);
        if (options.sliderOpen && !hasSlider) throw runtime_error("--slider requires a Tungsten T, T2, T3 or Zire 71");
        const bool pxaTungsten = deviceTypeIsPxaTungsten5(deviceType);
        const bool fastByDefault = be300 || collie || a300 || geos || rita || helen || e90 || pxaTungsten || tungstenT || zaurus || revo || deviceType == deviceTypeZire31 || z22 || treo || treoStaged || t5 || lifeDrive || mde || h4350 || x51v || rx5915 || ipaq210 || clieHhe || n8x0;
        const bool fastEngine = options.engine.value_or(fastByDefault ? "fast" : "exact") == "fast";
        if ((options.faultHistory || options.faultHistoryFile) && deviceType != deviceTypeHp360lx) {
            cerr << "--fault-history is for the HP 360LX" << endl;
            return false;
        }
        if (be300 && (options.gdbPort || options.mips)) {
            cerr << "The BE-300 uses its own clock and has no GDB server." << endl;
            return false;
        }
        if (rx5915 && (options.gdbPort || options.experimentalFastAudio)) {
            cerr << "--gdb and --fast-audio are not available on the rx5915" << endl;
            return false;
        }
        if (jornada && (fastEngine || options.gdbPort)) {
            cerr << "The HP Jornada 720, 728 and 820 run Exact and have no GDB server." << endl;
            return false;
        }
        if (collie && options.gdbPort) {
            cerr << "The Sharp Zaurus SL-5500 has no GDB server." << endl;
            return false;
        }
        if (jornada && (options.mips || speed.kind != SpeedSetting5::Kind::original)) {
            cerr << "The HP Jornada 720, 728 and 820 use Original speed." << endl;
            return false;
        }
        if (tungstenT && (options.nand || options.gdbPort || options.lowLatencyQueue ||
                          romInfo.GetDeviceType() != deviceType ||
                          (deviceProfile5(deviceType)->norLayout == DeviceNorLayout5::smallAndBigCards && !romInfo.HasSmallAndBigCards()))) {
            cerr << deviceProfile5(deviceType)->displayName << " requires its own NOR, with no NAND or debugger" << endl;
            return false;
        }
        if ((!zaurus && options.spitzProm) ||
            (startWithCf && !deviceTypeHasCompactFlash5(deviceType)) ||
            (options.compactFlashProtected && !startWithCf) ||
            (options.a300Backpack && (!a300 || sessionDevice != deviceTypeInvalid)) ||
            (startWithCf && cfSwapped) ||
            (options.spitzMmc && (!spitz || !options.sd || sessionDevice != deviceTypeInvalid)) ||
            (options.spitzFactoryReset && (!zaurus || deviceType == deviceTypeSpitz || sessionDevice != deviceTypeInvalid)) ||
            (options.spitzUpdateMode && (!spitz || sessionDevice != deviceTypeInvalid)) ||
            (options.microdrive && !hasMicrodrive) ||
            (options.microdriveWritable && !options.microdrive) ||
            (options.spitzProm && sessionDevice != deviceTypeInvalid)) {
            cerr << "Boot and storage options require the matching device and input files" << endl;
            return false;
        }
        // --any-firmware with --device skips the ROM identity checks and uses the named profile.
        const bool anyRom = (options.anyFirmware || sessionAnyFirmware) && (requestedDevice != deviceTypeInvalid || sessionDevice != deviceTypeInvalid);
        // Whether the identity checks below would have refused this ROM; only then does the session record --any-firmware.
        const bool unknownIdentity = romInfo.IsValid() && romInfo.GetDeviceType() == deviceTypeInvalid &&
            (romInfo.GetCompanyId() == 0x736f6e79 /* sony */ || !deviceProfile5(deviceType) ||
             (!treoStaged && deviceProfile5(deviceType)->detect != DeviceDetect5::norSize));
        const bool identityFailed = !be300 && !a300 && !geos && !rita && !helen && !linda && !e90 && !magicCap && !maemo && !zaurus && !ipaq210 && !clieHhe && !sa1110 && (
            (romInfo.IsValid() && deviceProfile5(romInfo.GetDeviceType()) && !deviceProfileTakesArmRom5(deviceType, romInfo.GetDeviceType())) ||
            unknownIdentity ||
            (!revo && !z22 && !treo && !treoStaged && !t5 && !lifeDrive && !hplx && !siboDevice && !(deviceProfile5(deviceType) && deviceProfile5(deviceType)->detect == DeviceDetect5::norSize) && (!romInfo.IsValid() || deviceType == DeviceType5::deviceTypeInvalid)) ||
            (revo && !deviceProfileTakesEpocRom5(deviceType, deviceProfileEpocRom5(static_cast<const uint8_t*>(nor.data), nor.size))) ||
            (treo && treoVariant == treo650Firmware::Variant::Unknown) ||
            (hplx && !HpLx::firmwareSize(static_cast<const uint8_t*>(nor.data), nor.size)) ||
            (z22 && sessionDevice == deviceTypeInvalid && !z22Image(static_cast<const uint8_t*>(nand.data), nand.size)) ||
            (siboDevice && [&] {
                const auto* firmware = sibo::detectFirmware(static_cast<const uint8_t*>(nor.data), nor.size);
                return !firmware || firmware->type != deviceType;
            }()));
        if (!anyRom && !zaurus && romInfo.IsValid() && deviceProfile5(romInfo.GetDeviceType()) &&
            !deviceProfileTakesArmRom5(deviceType, romInfo.GetDeviceType())) {
            cerr << "selected device profile does not match ROM" << endl;
            return false;
        }
        if (!anyRom && !zaurus && romInfo.IsValid() && romInfo.GetDeviceType() == deviceTypeInvalid &&
            (romInfo.GetCompanyId() == 0x736f6e79 /* sony */ || !deviceProfile5(deviceType) ||
             (!treoStaged && deviceProfile5(deviceType)->detect != DeviceDetect5::norSize))) {
            cerr << romInfo << "unknown ROM device identity" << endl;
            return false;
        }
        const bool isTx = deviceType == DeviceType5::deviceTypeTX;
        const bool shareText = options.clipboard && isTx &&
            md5(static_cast<uint8_t*>(nor.data), nor.size) == "85b048a692aa317763a7077ea72da6cb";
        if (options.clipboard && !shareText) cerr << "Clipboard sharing unavailable for this firmware" << endl;
        // Devices told by NOR size alone have no card header for RomInfo5.
        const bool sizeDetected = deviceProfile5(deviceType) && deviceProfile5(deviceType)->detect == DeviceDetect5::norSize;
        const bool rx1950 = deviceProfile5(deviceType) && deviceProfile5(deviceType)->board == DeviceBoard5::s3c2442Rx1950;
        // The desktop passes saved serial settings; unsupported devices skip them.
        if (options.desktopSocket && !options.ipaqUart && !magicCap && !geos &&
            !(deviceProfile5(deviceType) && deviceProfile5(deviceType)->capabilities.serial))
            serialConfig = HostSerial::Config{};
        if (options.experimentalFastAudio) {
            const auto digest=md5(static_cast<uint8_t*>(nor.data),nor.size);
            const auto* audioProfile = deviceProfile5(deviceType);
            const bool qualified = audioProfile && deviceProfileFastAudioQualified5(
                *audioProfile,digest.c_str(),romInfo.GetFirmwareVariant());
            if (!qualified) {
                cerr << "low-latency audio requires a qualified device NOR image" << endl;
                return false;
            }
        }
        if (isTx) {
            cerr << "EXPERIMENTAL Palm TX: reset and session testing" << endl;
            if (nor.size != deviceProfile5(deviceType)->norSize ||
                (sessionDevice == DeviceType5::deviceTypeInvalid && !options.nand)) {
                cerr << "TX requires a 16 MiB NOR image and an explicit --nand image" << endl;
                return false;
            }
        } else if (revo) {
            cerr << "device: " << deviceName5(deviceType) << (psionPro ? " (boot flash, " : " (EPOC ROM, ")
                 << nor.size << " bytes)" << endl;
        } else if (z22) {
            cerr << "device: palm-z22 (raw NAND, " << nand.size << " bytes)" << endl;
        } else if (siboDevice) {
            cerr << "device: " << deviceName5(deviceType) << " (SIBO ROM, " << nor.size << " bytes)" << endl;
        } else if (treo || treo680 || t5 || h4350) {
            cerr << "device: " << deviceName5(deviceType) << " (DiskOnChip, " << nand.size << " bytes)" << endl;
        } else if (lifeDrive) {
            cerr << "device: palm-lifedrive (NOR, " << nor.size << " bytes, and Microdrive)" << endl;
        } else if (treoStaged || a300) {
            cerr << "device: " << deviceName5(deviceType) << " (NOR, " << nor.size << " bytes)" << endl;
        } else if (x51v) {
            cerr << "device: dell-axim-x51v (OS disk, " << nor.size << " bytes)" << endl;
        } else if (rx5915) {
            cerr << "device: hp-ipaq-rx5915 (OS disk, " << nor.size << " bytes)" << endl;
        } else if (geos) {
            cerr << "device: " << deviceName5(deviceType) << " (GEOS PDA flash, " << nor.size << " bytes)" << endl;
        } else if (magicCap) {
            cerr << "device: " << deviceName5(deviceType) << " (Magic Cap ROM, " << nor.size << " bytes)" << endl;
        } else if (hplx) {
            cerr << "device: hp-360lx (Windows CE ROM, " << nor.size << " bytes)" << endl;
        } else if (rita) {
            cerr << "device: " << deviceName5(deviceType) << " (Sony Ericsson flash set)" << endl;
        } else if (helen || linda || e90) {
            cerr << "device: " << deviceName5(deviceType) << " (Nokia flash set)" << endl;
        } else if (sa1110 || be300) {
            cerr << "device: " << deviceName5(deviceType) << " ("
                 << (collie ? "NOR" : "Windows CE ROM") << ", " << nor.size << " bytes)" << endl;
        } else if (ipaq210 || maemo) {
            cerr << "device: " << deviceName5(deviceType) << " (raw NAND, " << nand.size << " bytes)" << endl;
        } else if (clieHhe) {
            cerr << "device: " << deviceName5(deviceType) << " (split ROM archive)" << endl;
        } else if (!rx1950 && !zaurus && !mde) {
            romInfo.Print(cerr, deviceType);
        }

        if (!be300 && !geos && !rita && !helen && !linda && !e90 && !magicCap && !anyRom && !zaurus && !a300 && !revo && !z22 && !treo && !treoStaged && !t5 && !lifeDrive && !h4350 && !x51v && !rx5915 && !hplx && !sa1110 && !siboDevice && !mde && !ipaq210 && !clieHhe && !maemo && !sizeDetected && (!romInfo.IsValid() || deviceType == DeviceType5::deviceTypeInvalid))
            return false;

        // A new rx1950 takes HP's CEBL.nbf as its NOR and an OS .nbf (HP's CEOS.nbf, or one that lays out the same) as --nand, made into the 64 MB flash here.
        if (rx1950 && sessionDevice == deviceTypeInvalid) {
            if (options.anyFirmware) {
                if (nor.size != 0xa5a + 256 * 1024) {
                    cerr << "HP iPAQ rx1950: the NOR must be a CEBL.nbf (0xa5a byte header, 256 KiB eboot)" << endl;
                    return false;
                }
            } else if (!rx1950IsCebl(static_cast<const uint8_t*>(nor.data), nor.size)) {
                cerr << "HP iPAQ rx1950: the NOR must be HP's CEBL.nbf from the WM5 ROM 1.01.00 ENG" << endl;
                return false;
            }
            if (!options.nand) {
                cerr << "HP iPAQ rx1950: --nand must be the OS image (CEOS.nbf)" << endl;
                return false;
            }
            vector<uint8_t> flash;
            string why;
            if (!rx1950NandImage(static_cast<const uint8_t*>(nor.data) + 0xa5a, 256 * 1024,
                                 static_cast<const uint8_t*>(nand.data), nand.size, flash, why)) {
                cerr << "HP iPAQ rx1950: the OS image (--nand) isn't a usable .nbf: " << why << endl;
                return false;
            }
            if (!options.anyFirmware && !rx1950IsCeos(static_cast<const uint8_t*>(nand.data), nand.size))
                cerr << "HP iPAQ rx1950: this OS image isn't HP's tested CEOS.nbf" << endl;
            delete[] static_cast<uint8_t*>(nand.data);
            nand.data = new uint8_t[flash.size()];
            nand.size = flash.size();
            memcpy(nand.data, flash.data(), flash.size());
        }

        if (options.ramKib) {
            if (!siboDevice || options.ramSize || sessionDevice != deviceTypeInvalid ||
                *options.ramKib > UINT32_MAX >> 10) {
                cerr << "--ram-kib requires a new SIBO machine and replaces --ram-size" << endl;
                return false;
            }
            ramSize = *options.ramKib << 10;
        }
        if (options.ramSize) {
            if (ramSize == 0) {
                if (*options.ramSize == 0) {
                    cerr << "unsupported RAM size: zero MiB" << endl;
                    return false;
                }
                if (*options.ramSize > (UINT32_MAX >> 20)) {
                    cerr << "unsupported RAM size: MiB value overflows" << endl;
                    return false;
                }
                ramSize = *options.ramSize << 20;
            } else {
                cerr << "cannot specify RAM size for an existing session" << endl;
                return false;
            }
        }

        if (siboDevice && sessionDevice == deviceTypeInvalid && !options.ramSize && !options.ramKib)
            ramSize = deviceProfile5(deviceType)->maxRam;
        if (!siboDevice && ramSize == 0)
            ramSize = isTx ? (32ul << 20) : anyRom && romInfo.GetDeviceType() != deviceType ? deviceProfile5(deviceType)->minRam
                                                                                           : romInfo.GetRecommendedRamSize();
        // The ROM header doesn't distinguish the Zodiac models or report their RAM sizes.
        if (!options.ramSize && sessionDevice == deviceTypeInvalid &&
            (deviceProfile5(deviceType)->board == DeviceBoard5::imx1Zodiac || rx1950 || ipaq210 || zaurus || a300 || revo || z22 || treo || treoStaged || t5 || lifeDrive || h4350 || x51v || rx5915 || hplx || sa1110 || be300 || clieHhe || maemo || magicCap || geos || rita || helen || linda || e90))
            ramSize = deviceType == deviceTypeGeofoxOne ? 16u << 20 :
                      deviceType == deviceTypePsionSeries5 || deviceType == deviceTypeOregonOsaris ? 8u << 20 :
                      deviceProfile5(deviceType)->minRam;

        if (!deviceConfigurationSupportsRamSize(deviceType, ramSize)) {
            cerr << "unsupported RAM size: " << ramSize << " bytes" << endl;
            return false;
        }

        cerr << "using RAM size: " << ramSize << " bytes" << endl << endl;

        if (!displayMode.has_value())
            displayMode = options.displayMode.value_or(
                deviceConfigurationDefaultDisplayMode(deviceType));

        if (!deviceConfigurationDeviceSupportsDisplayMode(deviceType, *displayMode)) {
            cerr << "unsupported display mode for device" << endl;
            return false;
        }

        auto firmwareError = be300 || clieHhe || x51v || rx5915 || sa1110 || geos || rita || helen || linda ? DeviceFirmwareError5::none : deviceProfileValidateFirmware5(deviceType, nor.size, nand.size,
            sessionDevice != deviceTypeInvalid, options.nand.has_value() || zaurus || z22 || treoStaged || t5 || ipaq210 || maemo || e90, romInfo.GetFirmwareVariant());
        if (firmwareError == DeviceFirmwareError5::none && romInfo.IsValid())
            firmwareError = deviceProfileValidateNorLayout5(deviceType, romInfo.GetHeaderOffset(),
                                                            sessionDevice != deviceTypeInvalid,
                                                            romInfo.HasSmallAndBigCards());
        if (firmwareError != DeviceFirmwareError5::none) {
            cerr << "invalid firmware geometry for device profile";
            if (firmwareError == DeviceFirmwareError5::norSize && deviceProfile5(deviceType)->norSize)
                cerr << ": invalid NOR size; expected " << deviceProfile5(deviceType)->norSize << " bytes";
            if (firmwareError == DeviceFirmwareError5::norLayout) {
                if (deviceProfile5(deviceType)->norLayout == DeviceNorLayout5::smallAndBigCards)
                    cerr << ": invalid NOR layout; expected a small card at 0x0 and a big card at 0x" << hex
                         << deviceProfile5(deviceType)->bigCardOffset << dec;
                else
                    cerr << ": invalid NOR layout; expected the card header at 0x" << hex
                         << e2NorHeaderOffset5 << dec;
            }
            if (firmwareError == DeviceFirmwareError5::nandSize)
                cerr << ": invalid NAND size; expected " << (h4350 ? H4350Doc::rawBytes : deviceConfigurationGetNandSize(deviceType)) << " bytes";
            cerr << endl;
            return false;
        }

        // Windows CE, EPOC and Linux boards also run here.
        if (!geos && !rita && !helen && !linda && !e90 && !treoStaged && !pxaTungsten && !t5 && !lifeDrive && !deviceProfileRunnerEligible5(deviceType) && !magicCap && !rx1950 && !zaurus && !a300 && !revo && !h4350 && !x51v && !rx5915 && !hplx &&
            !be300 && !sa1110 && !siboDevice && !mde && !ipaq210 && !clieHhe && !maemo && !deviceTypeIsClieNx5(deviceType)) {
            cerr << deviceName5(deviceType) << ": native board is not implemented" << endl;
            return false;
        }

        struct N900Preparation {
            std::filesystem::path stage, target;
            ~N900Preparation() {
                if (stage.empty()) return;
                std::error_code ec;
                std::filesystem::remove_all(stage, ec);
            }
            bool Publish(SoC& soc) {
                namespace fs = std::filesystem;
                if (!frondNative::saveMachine(stage, soc)) return false;
                fs::path file;
                if (!frondMachine::sessionFile(stage, file)) return false;
                std::error_code ec;
                fs::rename(file, stage / (target.filename().string() + ".frond"), ec);
                if (ec) return false;
#ifdef __linux__
                bool moved = false;
                if (frondStorage::renameNoReplaceAt(AT_FDCWD, stage.c_str(), AT_FDCWD, target.c_str(),
                                                   false, ENOTSUP, moved) || !moved) return false;
                stage.clear();
                return true;
#else
                return false;
#endif
            }
        } n900Preparation;
        // A ROM start has a machine folder only through --work-folder. Candidate cards a stopped
        // process left there are removed before anything else runs.
        if (sessionFolder.empty() && options.workFolder) {
            std::error_code ec;
            if (std::filesystem::is_directory(*options.workFolder, ec)) sessionFolder = *options.workFolder;
        }
        if (options.prepareN900) {
            if (!n900 || sessionDevice != deviceTypeInvalid || !frondPosix::IsAbsolutePath(*options.prepareN900)) {
                cerr << "--prepare-n900 takes a new absolute machine folder and a Nokia N900 OneNAND image" << endl;
                return false;
            }
            namespace fs = std::filesystem;
            const auto target = fs::path(*options.prepareN900);
            std::error_code ec;
            if (target.filename().empty() || fs::exists(target, ec) || ec) {
                cerr << "Choose a new Nokia N900 machine folder" << endl;
                return false;
            }
            const auto stage = target.parent_path() / (".frond-n900-" + frondSdCandidate::randomIdentity());
            if (!fs::create_directory(stage, ec)) {
                cerr << "Could not create a temporary Nokia N900 machine folder" << endl;
                return false;
            }
            n900Preparation.stage = stage;
            n900Preparation.target = target;
            fs::permissions(stage, fs::perms::owner_all, fs::perm_options::replace, ec);
            if (ec) {
                cerr << "Could not make the Nokia N900 machine folder private" << endl;
                return false;
            }
            sessionFolder = stage.string();
        }
        if (!sessionFolder.empty()) frondSdCandidate::cleanup(sessionFolder);
        if (n900 && sessionDevice == deviceTypeInvalid && !OpenN900Emmc(options.norOrSession, sessionFolder)) return false;

        if (options.pcCard && !deviceTypeIsPsionThera5(deviceType)) {
            cerr << "--pc-card requires a Series 7 or netBook" << endl;
            return false;
        }
        if (options.sd) {
            const auto loaded = frondNative::loadSdImage(sessionFolder, deviceType, *options.sd);
            if (!loaded.ok) {
                if (loaded.code == "size") cout << "sd card image has bad size" << endl;
                else cerr << loaded.message << endl;
                return false;
            }
        }

        if (startWithCf) {
            const auto loaded = !options.psionOs
                ? frondNative::loadSdImage(sessionFolder, deviceType, *options.compactFlash, {}, 1, true)
                : netBook
                    ? frondNative::createPsionNetBookBootCard(sessionFolder, *options.psionOs, options.compactFlash.value_or(""))
                    : frondNative::createPsionProBootCard(sessionFolder, *options.psionOs);
            if (!loaded.ok) {
                cerr << "CF: " << loaded.message << endl;
                return false;
            }
            frondNative::slotCards().cfProtected = options.compactFlashProtected;
        }
        if (options.tosaJacketCfProtected && !options.tosaJacketCf) {
            cerr << "--tosa-jacket-cf-protected requires --tosa-jacket-cf" << endl;
            return false;
        }
        if (options.tosaJacketCf) {
            if (deviceType != deviceTypeTosa) {
                cerr << "--tosa-jacket-cf requires an SL-6000L" << endl;
                return false;
            }
            const auto loaded = frondNative::loadSdImage(sessionFolder, deviceType, *options.tosaJacketCf, {}, 2, true);
            if (!loaded.ok) {
                cerr << "Jacket CF: " << loaded.message << endl;
                return false;
            }
            frondNative::slotCards().jacketCfProtected = options.tosaJacketCfProtected;
        }
        const int gdbPort = options.gdbPort ? static_cast<int>(*options.gdbPort) : -1;

        if (options.desktopSocket && !be300 && !geos && !rita && !helen && !linda && !magicCap && !revo && !x51v && !sa1110 && !rx5915 && !deviceTypeIsClieNx5(deviceType) && !deviceProfileSupportsDesktop5(deviceType)) {
            cerr << deviceProfile5(deviceType)->displayName << " doesn't run in the desktop app yet" << endl;
            return false;
        }
        WindermereMachine::NetPadDisplay netPadDisplay;
        if (deviceType == deviceTypePsionNetPad) {
            if (savestate.size) {
                const auto saved = WindermereMachine::savedNetPadDisplay(
                    static_cast<const uint8_t*>(savestate.data), savestate.size);
                if (!saved) {
                    cerr << "The saved netPad display settings are damaged." << endl;
                    return false;
                }
                netPadDisplay = *saved;
            } else {
                netPadDisplay = {options.netPadPanel == "transflective", options.netPadOrientation == "portrait"};
            }
        } else if (options.netPadPanel || options.netPadOrientation) {
            cerr << "NetPad display settings require a netPad machine." << endl;
            return false;
        }
        DisplayConfiguration displayConfiguration =
            deviceConfigurationDisplayConfigForDevice(deviceType, *displayMode);
        if (netPadDisplay.portrait) std::swap(displayConfiguration.width, displayConfiguration.height);
        if (mde) {
            displayConfiguration.density = mdeImage->dpi;
            displayConfiguration.graffitiHeight = 0;
        }

        InputReplay replay;
        string replayError;
        // The Psion pen also reaches the printed controls around the LCD.
        int penLeft, penTop, penRight, penBottom;
        SocRevo::PanelBounds(deviceType, penLeft, penTop, penRight, penBottom, netPadDisplay.portrait);
        if (options.inputReplay &&
            !(revo ? replay.Load(*options.inputReplay, penRight + 1, penBottom + 1, replayError, penLeft, penTop, true)
                   : replay.Load(*options.inputReplay, displayConfiguration.width,
                                 displayConfiguration.height + displayConfiguration.graffitiHeight, replayError))) {
            cerr << replayError << endl;
            return false;
        }
        if (options.runFor && !replay.Finished() &&
            replay.LastEventMs() >= uint64_t(*options.runFor) * 1000) {
            cerr << "input replay extends beyond --run-for duration" << endl;
            return false;
        }

        const auto board = deviceProfile5(deviceType)->board;
        const bool pxa270 = board == DeviceBoard5::pxa270Tx || board == DeviceBoard5::pxa270Zire72 || t5 || lifeDrive || deviceTypeIsSpitz5(deviceType);
        if (deviceTypeIsClieTg5(sessionDevice) &&
            (memory.size != tg50RamBackingSize(sessionDevice) + 2 * MEMORY_BUFFER_GRANULARITY || !savestate.size)) {
            cerr << deviceProfile5(sessionDevice)->displayName << " session requires complete RAM and CPU/peripheral state" << endl;
            return false;
        }
        SoC* soc = nullptr;
        std::unique_ptr<Be300Soc> casioMachine;
        std::unique_ptr<JornadaSoc> sa1110Machine;
        std::unique_ptr<SocHhe> clieMachine;
        SocClieTj* tjSoc = nullptr;  // kept for the life of the process, as the Zodiac's
        std::unique_ptr<Nokia770Soc> nokiaMachine;
        std::unique_ptr<NokiaN8x0Soc> n8x0Machine;
        std::unique_ptr<NokiaN900Soc> n900Machine;
        std::unique_ptr<NokiaE90Soc> e90Machine;
        unique_ptr<SocSibo> sibo;
        unique_ptr<SocTungstenT> tungstenSoc;
        unique_ptr<frondSync::RapiListener> rapiListener;
        if (options.rapiListen) {
            if (!mde) {
                cerr << "--rapi-listen is for the Microsoft Device Emulator" << endl;
                return false;
            }
            try {
                rapiListener = make_unique<frondSync::RapiListener>(*options.rapiListen);
            } catch (const std::exception& error) {
                cerr << "--rapi-listen: " << error.what() << endl;
                return false;
            }
        }
        unique_ptr<deviceEmulator::Soc> mdeSoc;
        std::unique_ptr<RitaSoc> ritaSoc;
        std::unique_ptr<HelenSoc> helenSoc;
        std::unique_ptr<LindaSoc> lindaSoc;
        if (rita) {
            if (options.gdbPort || options.lowLatencyQueue) {
                cerr << "GDB and low-latency audio are unavailable on Sony Ericsson phones" << endl;
                return false;
            }
            const auto* bytes = static_cast<const uint8_t*>(nor.data);
            const bool restoring = sessionDevice != deviceTypeInvalid;
            ritaSoc = RitaSoc::Create(deviceType, {bytes, bytes + nor.size},
                                     fastEngine ? P900Machine::Engine::fast : P900Machine::Engine::exact);
            if (restoring) free(nor.data);
            else delete[] bytes;
            nor = {};
            if (!ritaSoc) {
                cerr << "Could not initialise the Sony Ericsson phone" << endl;
                return false;
            }
            soc = ritaSoc.get();
        } else if (be300) {
            const auto* bytes = static_cast<const uint8_t*>(nor.data);
            const Be300Soc::Bytes rom(bytes, bytes + nor.size);
            if (sessionDevice != deviceTypeInvalid)
                casioMachine = Be300Soc::ForRestore(rom, fastEngine);
            else if (be300Nand && nand.size)
                casioMachine = Be300Soc::Create(rom, {be300Nand.get(), be300Nand.get() + nand.size}, fastEngine);
            if (!casioMachine) {
                cerr << "Invalid BE-300 boot ROM or CE 3.0 NAND image." << endl;
                return false;
            }
            soc = casioMachine.get();
        } else if (linda) {
            if (options.gdbPort || options.lowLatencyQueue) {
                cerr << "GDB and low-latency audio are unavailable on the 9210 and 9210i" << endl;
                return false;
            }
            const auto* bytes = static_cast<const uint8_t*>(nor.data);
            lindaSoc = LindaSoc::Create(deviceType, {bytes, bytes + nor.size}, fastEngine);
            if (sessionDevice != deviceTypeInvalid) free(nor.data);
            else delete[] bytes;
            nor = {};
            if (!lindaSoc) {
                cerr << "Could not initialise the Nokia communicator" << endl;
                return false;
            }
            soc = lindaSoc.get();
        } else if (helen) {
            if (options.gdbPort || options.lowLatencyQueue) {
                cerr << "GDB and low-latency audio are unavailable on Nokia Series 80 phones" << endl;
                return false;
            }
            const auto* bytes = static_cast<const uint8_t*>(nor.data);
            helenSoc = HelenSoc::Create(deviceType, {bytes, bytes + nor.size},
                                        fastEngine ? HelenMachine::Engine::fast : HelenMachine::Engine::exact);
            if (sessionDevice != deviceTypeInvalid) free(nor.data);
            else delete[] bytes;
            nor = {};
            if (!helenSoc) {
                cerr << "Could not initialise the Nokia phone" << endl;
                return false;
            }
            soc = helenSoc.get();
        } else if (sa1110) {
            string why;
            const auto* bytes = static_cast<const uint8_t*>(nor.data);
            sa1110Machine = JornadaSoc::Create(deviceType, vector<uint8_t>(bytes, bytes + nor.size), 0, anyRom, why, collie && fastEngine);
            if (!sa1110Machine) {
                cerr << deviceProfile5(deviceType)->displayName << ": " << why << endl;
                return false;
            }
            sa1110Rom.reset();
            sa1110Machine->SetHostTimeLimit(!options.emulatedTime);
            cpuSetAbortLogLimit(sa1110Machine->Machine().cpu(), true);
            soc = sa1110Machine.get();
        } else if (mde) {
            if (options.gdbPort || options.experimentalFastAudio || options.lowLatencyQueue) {
                cerr << "GDB and low-latency audio are unavailable on Microsoft Device Emulator" << endl;
                return false;
            }
            deviceEmulator::BootImage boot;
            string why;
            if (!deviceEmulator::PlanBoot(static_cast<const uint8_t*>(nor.data), nor.size, boot, why)) {
                cerr << why << endl;
                return false;
            }
            using Board = deviceEmulator::Board;
            const auto engine = fastEngine ? Board::Engine::automatic : Board::Engine::exact;
            if (options.mdeStorage && sessionDevice != deviceTypeInvalid) {
                cerr << "cannot specify the Storage size for an existing session" << endl;
                return false;
            }
            auto hardware = Board::create(boot, {ramSize >> 20, uint16_t(mdeImage->width),
                uint16_t(mdeImage->height), engine, mdeImage->edition,
                options.mdeStorage.value_or(deviceEmulator::defaultStorageMib),
                deviceEmulator::StorageReserveMib(*mdeImage),
                deviceEmulator::KeyboardOs(*mdeImage, static_cast<const uint8_t*>(nor.data), nor.size)}, why);
            if (!hardware) {
                cerr << why << endl;
                return false;
            }
            if (options.mdeCellular && *options.mdeCellular != "off" &&
                (!deviceEmulator::HasCellular(*mdeImage) ||
                 !hardware->setCellularRadio(*options.mdeCellular, false, why))) {
                cerr << (why.empty() ? "This image has no cellular radio driver" : why) << endl;
                return false;
            }
            mdeSoc = make_unique<deviceEmulator::Soc>(move(hardware), *mdeImage, nor, ramSize);
            mdeSoc->SetBar(mdeBar);
#ifdef __ANDROID__
            // A tree share that can't be reached only costs the storage card; a plain path still has to mount.
            if (options.mdeFolder && options.mdeFolder->rfind("content://", 0) == 0) {
                if (auto tree = androidShareTree(*options.mdeFolder, why))
                    mdeSoc->SetFolderStore(make_unique<deviceEmulator::DocumentFolderFs>(
                        shared_ptr<deviceEmulator::DocumentTree>(move(tree))), *options.mdeFolder);
                else
                    cerr << "Folder share isn't available (" << why << "), starting without it" << endl;
            } else
#endif
            if (options.mdeFolder && !mdeSoc->SetFolderShare(*options.mdeFolder, why)) {
                cerr << why << endl;
                return false;
            }
            soc = mdeSoc.get();
        } else if (board == DeviceBoard5::sonyHhe) {
            if (!clieRom || options.gdbPort || options.experimentalFastAudio) {
                cerr << "CLIÉ requires its split ROM. GDB and fast audio are unavailable." << endl;
                return false;
            }
            const bool repeatable = options.emulatedTime || options.runFor || options.script;
            string why;
            clieMachine.reset(SocHhe::Create(deviceType, static_cast<const uint8_t*>(nor.data), nor.size,
                                            std::move(*clieRom), sessionDevice != deviceTypeInvalid, repeatable, why));
            clieRom.reset();
            if (sessionDevice == deviceTypeInvalid) delete[] static_cast<uint8_t*>(nor.data);
            else free(nor.data);
            if (!clieMachine) {
                cerr << deviceProfile5(deviceType)->displayName << ": " << why << endl;
                return false;
            }
            soc = clieMachine.get();
            if (!clieMachine->SetFastEngine(fastEngine)) cerr << "the Fast engine isn't built in here, running Exact" << endl;
        } else if (board == DeviceBoard5::imx1ClieTj) {
            if (!clieRom || options.gdbPort || options.experimentalFastAudio || options.lowLatencyQueue) {
                cerr << "A CLIÉ TJ requires its split ROM. GDB and the low-latency audio options are unavailable." << endl;
                return false;
            }
            cpuSetFastEngine(false);  // its machine has an engine of its own
            string why;
            tjSoc = SocClieTj::Create(deviceType, static_cast<const uint8_t*>(nor.data), nor.size, std::move(clieRom->bytes), why);
            clieRom.reset();
            if (sessionDevice == deviceTypeInvalid) delete[] static_cast<uint8_t*>(nor.data);
            else free(nor.data);
            if (!tjSoc) {
                cerr << deviceProfile5(deviceType)->displayName << ": " << why << endl;
                return false;
            }
            soc = tjSoc;
            if (fastEngine && !tjSoc->SetFastEngine(true))
                cerr << deviceProfile5(deviceType)->displayName << ": the Fast engine is not available here, running Exact" << endl;
        } else if (tungstenT) {
            tungstenSoc = make_unique<SocTungstenT>(static_cast<const uint8_t*>(nor.data), deviceType);
            soc = tungstenSoc.get();
            if (sessionDevice == deviceTypeInvalid) delete[] static_cast<uint8_t*>(nor.data);
            else free(nor.data);
            if (fastEngine && !tungstenSoc->EnableFast())
                cerr << deviceProfile5(deviceType)->displayName << ": Fast is unavailable, running Exact" << endl;
        } else if (n900) {
            if (options.gdbPort || options.experimentalFastAudio) {
                cerr << "--gdb and --fast-audio are not available on Nokia N900" << endl;
                return false;
            }
            try {
                n900Machine = make_unique<NokiaN900Soc>(nor, static_cast<const uint8_t*>(nand.data));
            } catch (const std::exception& e) {
                cerr << "Nokia N900: " << e.what() << endl;
                return false;
            }
            if (sessionDevice == deviceTypeInvalid) {
                delete[] static_cast<uint8_t*>(nor.data);
                delete[] static_cast<uint8_t*>(nand.data);
            } else free(nor.data);
            soc = n900Machine.get();
            if (!n900Machine->SetFastEngine(fastEngine))
                cerr << "Nokia N900: Fast is unavailable, running Exact" << endl;
            if (options.prepareN900) {
                if (n900Preparation.Publish(*soc)) return true;
                cerr << "Could not publish the prepared Nokia N900 machine folder" << endl;
                return false;
            }
        } else if (n8x0) {
            if (options.gdbPort || options.experimentalFastAudio) {
                cerr << "--gdb and --fast-audio are not available on Nokia N800 or N810" << endl;
                return false;
            }
            try {
                n8x0Machine = make_unique<NokiaN8x0Soc>(deviceType, nor, static_cast<uint8_t*>(nand.data));
            } catch (const std::exception& e) {
                cerr << deviceProfile5(deviceType)->displayName << ": " << e.what() << endl;
                return false;
            }
            if (sessionDevice == deviceTypeInvalid) delete[] static_cast<uint8_t*>(nor.data);
            else free(nor.data);
            soc = n8x0Machine.get();
            if (!n8x0Machine->SetFastEngine(fastEngine))
                cerr << "Fast is unavailable, running Exact" << endl;
        } else if (e90) {
            if (options.gdbPort || options.experimentalFastAudio) {
                cerr << "--gdb and --fast-audio are not available on the Nokia E90" << endl;
                return false;
            }
            try {
                const auto* packed = static_cast<const uint8_t*>(nor.data);
                e90Machine = make_unique<NokiaE90Soc>(std::vector<uint8_t>(packed, packed + nor.size),
                                                      static_cast<uint8_t*>(nand.data));
            } catch (const std::exception& e) {
                cerr << "Nokia E90: " << e.what() << endl;
                return false;
            }
            if (sessionDevice == deviceTypeInvalid) delete[] static_cast<uint8_t*>(nor.data);
            else free(nor.data);
            soc = e90Machine.get();
            if (!e90Machine->SetFastEngine(fastEngine))
                cerr << "Nokia E90: Fast is unavailable, running Exact" << endl;
            // The host's local time, or the phone's own start date where runs must repeat.
            if (!options.emulatedTime && !options.runFor && !options.script) {
                constexpr uint32_t from1904To2000 = 3029529600;
                e90Machine->SetClock(palmEpochSeconds() - from1904To2000);
            }
        } else if (nokia770) {
            if (options.gdbPort || options.experimentalFastAudio) {
                cerr << "--gdb and --fast-audio are not available on Nokia 770" << endl;
                return false;
            }
            try {
                nokiaMachine = make_unique<Nokia770Soc>(nor, static_cast<uint8_t*>(nand.data));
            } catch (const std::exception& e) {
                cerr << "Nokia 770: " << e.what() << endl;
                return false;
            }
            if (sessionDevice == deviceTypeInvalid) delete[] static_cast<uint8_t*>(nor.data);
            else free(nor.data);
            soc = nokiaMachine.get();
            if (fastEngine && !nokiaMachine->SetFastEngine(true))
                cerr << "Nokia 770: Fast is unavailable, running Exact" << endl;
        } else if (board == DeviceBoard5::imx1Zodiac) {
            // The Zodiac's machine has its own options and no GDB stub, fast audio or replay yet.
            if (options.gdbPort || options.experimentalFastAudio || options.lowLatencyQueue) {
                cerr << "--gdb and the low-latency audio options are not available on the Zodiac" << endl;
                return false;
            }
            // Its machine has an engine of its own, set below; the JIT isn't used.
            cpuSetFastEngine(false);
            // A new Zodiac's clock is the host's local time, or the ROM's own 2004-01-01 where runs must repeat.
            const bool repeatable = options.emulatedTime || options.runFor || options.script;
            string why;
            soc = SocIMX1::Create(static_cast<const uint8_t*>(nor.data), nor.size, why, deviceType,
                                  repeatable ? 0 : palmEpochSeconds());
            if (!soc) {
                cerr << deviceProfile5(deviceType)->displayName << ": " << why << endl;
                return false;
            }
#ifdef FROND_ZODIAC_DEVELOPER
            // The developer build's way in while a cold boot takes this long: a bring-up state file to
            // start a ROM run from.
            if (const char* path = getenv("FROND_ZODIAC_STATE"); path && *path && !savestate.size) {
                ifstream file(path, ios::binary);
                vector<char> bytes((istreambuf_iterator<char>(file)), istreambuf_iterator<char>());
                if (!file || bytes.empty() ||
                    !static_cast<SocIMX1*>(soc)->LoadBringUpState(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size())) {
                    cerr << "FROND_ZODIAC_STATE: " << path << " could not be loaded" << endl;
                    return false;
                }
            }
#endif
            if (fastEngine && !static_cast<SocIMX1*>(soc)->SetFastEngine(true))
                cerr << deviceProfile5(deviceType)->displayName << ": the Fast engine is not available here, running Exact" << endl;
            if (options.directStick) static_cast<SocIMX1*>(soc)->SetDirectStick(true);
            // With a SoundFont or a MIDI out taking the events, the hooks don't print them.
            if (options.musicHooks || options.musicSoundFont || options.musicMidiOut)
                static_cast<SocIMX1*>(soc)->SetMusicHooks(true, !options.musicSoundFont && !options.musicMidiOut);
        } else if (board == DeviceBoard5::pxa310Ipaq210) {
            if (options.gdbPort || options.experimentalFastAudio) {
                cerr << "--gdb and --fast-audio are not available on the iPAQ 210" << endl;
                return false;
            }
            if (!cpuSetFastEngine(fastEngine)) cerr << "the Fast engine isn't built in here, running Exact" << endl;
            string why;
            soc = SocIpaq210::Create(static_cast<uint8_t*>(nand.data), nand.size, why);
            if (!soc) {
                cerr << "HP iPAQ 210: " << why << endl;
                return false;
            }
        } else if (board == DeviceBoard5::s3c2442Rx1950) {
            // Low-latency audio is --low-latency-queue only: the --fast-audio preview is for Palm OS firmware.
            if (options.gdbPort || options.experimentalFastAudio) {
                cerr << "--gdb and --fast-audio are not available on the rx1950" << endl;
                return false;
            }
            // Its machine sets the engine itself, below.
            cpuSetFastEngine(false);
            string why;
            soc = SocS3C2442::Create(static_cast<const uint8_t*>(nor.data), nor.size,
                                     static_cast<uint8_t*>(nand.data), nand.size, why, options.battery,
                                     sessionDevice == deviceTypeInvalid ? options.anyFirmware : sessionAnyFirmware);
            if (!soc) {
                cerr << "HP iPAQ rx1950: " << why << endl;
                return false;
            }
            static_cast<SocS3C2442*>(soc)->SetInputGuestTime(options.emulatedTime);
            if (fastEngine && !static_cast<SocS3C2442*>(soc)->SetFastEngine(true))
                cerr << "HP iPAQ rx1950: the Fast engine is not available here, running Exact" << endl;
        } else if (board == DeviceBoard5::s3c2442Rx5915) {
            cpuSetFastEngine(false);
            string why;
            Rx5915Loader loader;
            const auto* dump = static_cast<const uint8_t*>(nor.data);
            if (sessionDevice != deviceTypeInvalid) {
                // A session keeps the kernel region; its flash is attached below.
                loader.xip.assign(dump, dump + nor.size);
                loader.language = sessionLoaderLanguage;
                loader.english = sessionEnglish;
                soc = SocS3C2442::CreateRx5915(std::move(loader), nullptr, 0, nullptr, why);
            } else if (rx5915ReadLoader(dump, nor.size, loader, why)) {
                loader.english = options.romLanguage == "english";
                soc = SocS3C2442::CreateRx5915(std::move(loader), dump, nor.size, nullptr, why);
            }
            if (!soc) {
                cerr << "HP iPAQ rx5915: " << why << endl;
                return false;
            }
            static_cast<SocS3C2442*>(soc)->SetInputGuestTime(options.emulatedTime);
            if (fastEngine && !static_cast<SocS3C2442*>(soc)->SetFastEngine(true))
                cerr << "HP iPAQ rx5915: the Fast engine is not available here, running Exact" << endl;
        } else if (board == DeviceBoard5::s3c2410Z22) {
            if (options.gdbPort || options.lowLatencyQueue) {
                cerr << "--gdb and --low-latency-queue are not available on the Palm Z22" << endl;
                return false;
            }
            cpuSetFastEngine(false);
            string why;
            auto* palm = SocPalmZ22::Create(static_cast<uint8_t*>(nand.data), nand.size, why);
            if (!palm) {
                cerr << "Palm Z22: " << why << endl;
                return false;
            }
            soc = palm;
            palm->UseGuestInputTime(options.emulatedTime);
            if (fastEngine && !palm->SetFastEngine(true))
                cerr << "Palm Z22: the Fast engine is not available here, running Exact" << endl;
        } else if (board == DeviceBoard5::siboAsic9) {
            if (options.gdbPort || options.lowLatencyQueue) {
                cerr << "--gdb and --low-latency-queue are unavailable on SIBO" << endl;
                return false;
            }
            cpuSetFastEngine(false);
            const auto* image = static_cast<const uint8_t*>(nor.data);
            const bool fromSession = sessionDevice != deviceTypeInvalid;
            auto connector = SocSibo::SerialConnector::automatic;
            if (options.workaboutSerial) {
                const auto& selected = *options.workaboutSerial;
                if (selected == "dock") connector = SocSibo::SerialConnector::dock;
                else if (selected == "a") connector = SocSibo::SerialConnector::expansionA;
                else if (selected == "b") connector = SocSibo::SerialConnector::expansionB;
                else if (selected == "laser") {
                    if (deviceType != deviceTypePsionWorkabout) {
                        cerr << "--workabout-serial laser requires the original Workabout" << endl;
                        return false;
                    }
                    connector = SocSibo::SerialConnector::laser;
                } else {
                    cerr << "--workabout-serial must be dock, a, b or laser" << endl;
                    return false;
                }
            }
            sibo = make_unique<SocSibo>(deviceType, vector<uint8_t>(image, image + nor.size), ramSize, fromSession, fastEngine, connector, options.workaboutNicd,
                                     !options.sienaLanguage || *options.sienaLanguage == "uk" ? 0 :
                                     *options.sienaLanguage == "us" ? 1 : *options.sienaLanguage == "swedish" ? 2 : 3);
            const auto accessory = [&](const optional<string>& input, bool supported, const char* name) {
                if (input) return std::filesystem::path(*input);
                if (sessionFolder.empty() || !supported) return std::filesystem::path{};
                const auto candidate = std::filesystem::path(sessionFolder) / "cards" / name;
                std::error_code ec;
                return std::filesystem::exists(std::filesystem::symlink_status(candidate, ec))
                    ? candidate : std::filesystem::path{};
            };
            const auto linkRom = accessory(options.threeLinkRom, sibo::supportsThreeLinkRom(deviceType), sibo::threeLinkRomFile);
            const auto faxRom = accessory(options.threeFaxRom, sibo::supportsThreeFax(deviceType), sibo::threeFaxRomFile);
            if (!linkRom.empty() && !faxRom.empty()) {
                cerr << "3-Link and 3Fax use the same connector" << endl;
                return false;
            }
            const auto readRaw = [](const std::filesystem::path& path, vector<uint8_t>& bytes, bool picked) {
                std::error_code ec;
                const auto status = picked ? std::filesystem::status(path, ec) : std::filesystem::symlink_status(path, ec);
                if (!std::filesystem::is_regular_file(status)) return false;
                ifstream file(path, ios::binary);
                return file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) && file.peek() == EOF;
            };
            if (!linkRom.empty()) {
                static_assert(sibo::ThreeLink::romBytes == sibo::threeLinkRomBytes);
                vector<uint8_t> bytes(sibo::threeLinkRomBytes);
                if (!readRaw(linkRom, bytes, options.threeLinkRom.has_value())) {
                    cerr << "The 3-Link ROM must be a 128 KiB image" << endl;
                    return false;
                }
                sibo->SetThreeLinkRom(std::move(bytes));
            }
            if (!faxRom.empty()) {
                if (ramSize < 512 * 1024) {
                    cerr << "The 3Fax requires at least 512 KiB of RAM" << endl;
                    return false;
                }
                static_assert(sibo::ThreeFax::romBytes == sibo::threeFaxRomBytes);
                vector<uint8_t> bytes(sibo::ThreeFax::romBytes);
                if (!readRaw(faxRom, bytes, options.threeFaxRom.has_value())) {
                    cerr << "The 3Fax ROM must be a 1 MiB image" << endl;
                    return false;
                }
                const auto folder = sessionFolder.empty() ? std::filesystem::current_path() / "faxes" :
                                    std::filesystem::path(sessionFolder) / "cards";
                sibo->SetThreeFaxRom(std::move(bytes), folder);
            }
            soc = sibo.get();
            if (fromSession) free(nor.data);
            else delete[] image;
            nor = {};
            string error;
            if (!sibo->RestoreSsdSlots(sessionFolder, error)) {
                cerr << "SSD mount failed: " << error << endl;
                return false;
            }
            if (options.acornSpell && !sibo->MountAcornSpell(*options.acornSpell, error)) {
                cerr << "Acorn Spell mount failed: " << error << endl;
                return false;
            }
        } else if (magicCap) {
            if (fastEngine) {
                cerr << "Magic Cap runs in Exact mode" << endl;
                return false;
            }
            if (options.gdbPort || options.lowLatencyQueue) {
                cerr << "--gdb and --low-latency-queue are unavailable on Magic Cap" << endl;
                return false;
            }
            cpuSetFastEngine(false);
            const auto* image = static_cast<const uint8_t*>(nor.data);
            soc = new MagicCapSoc(deviceType, vector<uint8_t>(image, image + nor.size));
            if (sessionDevice == deviceTypeInvalid) delete[] image;
            else free(nor.data);
            nor = {};
        } else if (geos) {
            if (options.gdbPort || options.lowLatencyQueue) {
                cerr << "--gdb and --low-latency-queue are unavailable on Nokia GEOS Communicators" << endl;
                return false;
            }
            cpuSetFastEngine(false);
            const auto* image = static_cast<const uint8_t*>(nor.data);
            auto* machine = new NokiaGeosSoc(deviceType, vector<uint8_t>(image, image + nor.size), fastEngine);
            soc = machine;
            if (sdCardInitialized()) {
                if (isNokiaE3g(deviceType)) {
                    cerr << "The Nokia 9000 and 9000i do not have an MMC slot" << endl;
                    return false;
                }
                if (!machine->MountColdMmc()) {
                    cerr << "Could not attach the Nokia 9110 MMC" << endl;
                    return false;
                }
            }
            if (options.nokiaTerminal) {
                const auto& terminal = *options.nokiaTerminal;
                string error;
                if (!machine->SetTerminalLine(terminal[0], terminal[1], error)) {
                    cerr << "Could not start the Nokia Terminal listener: " << error << endl;
                    return false;
                }
            }
            if (options.nokiaFaxOutput) {
                const auto folder = filesystem::u8path(*options.nokiaFaxOutput);
                if (!folder.is_absolute()) {
                    cerr << "--nokia-fax-output requires an absolute folder path" << endl;
                    return false;
                }
                machine->SetFaxFolder(folder);
            } else if (!sessionFolder.empty()) {
                machine->SetFaxFolder(filesystem::u8path(sessionFolder) / "cards");
            }
            const bool nokiaNetwork = options.nokiaCsd || options.nokiaTerminal;
            if (!(nokiaNetwork ? machine->EnableCircuitData() : machine->EnableLocalFax())) {
                cerr << "Could not start the Nokia modem" << endl;
                return false;
            }
            if (options.nokiaFaxInput) {
                std::ifstream file(filesystem::u8path(*options.nokiaFaxInput), std::ios::binary | std::ios::ate);
                const auto size = file.tellg();
                if (size <= 0 || uintmax_t(size) > frondModem::FaxModem::maxPageBytes) {
                    cerr << "--nokia-fax-input requires a raw Group 3 fax page up to 2 MiB" << endl;
                    return false;
                }
                vector<uint8_t> page(static_cast<size_t>(size));
                if (!file.seekg(0).read(reinterpret_cast<char*>(page.data()), page.size()) ||
                    !machine->QueueFaxPage(std::move(page))) {
                    cerr << "Could not queue the Nokia fax input page. Use a saved machine or --nokia-fax-output." << endl;
                    return false;
                }
            }
            if (options.nokiaPhonePeer) {
                using frondRadio::CellularLink;
                const auto& route = *options.nokiaPhonePeer;
                auto peer = route == "test" ? CellularLink::TestLine() : CellularLink::Local(route);
                if (!peer) {
                    cerr << "Could not open the Nokia phone peer. Use test or local-port:peer-port." << endl;
                    return false;
                }
                machine->SetPhonePeer(std::move(peer));
            }
            if (options.messagingFolder && options.messagingMachine) {
                constexpr frondRadio::MessagingCapabilities smsOnly{true, false};
                auto radio = frondRadio::MessagingCentre::Attach(*options.messagingFolder, *options.messagingMachine, smsOnly);
                if (!radio || !machine->SetMessaging(radio->router, radio->number))
                    cerr << "Messaging Centre is unavailable for this session" << endl;
            }
            if (options.pcComFiles) {
                const auto error = machine->StagePcComFiles(*options.pcComFiles, options.pcComInfrared);
                if (!error.empty()) {
                    cerr << error << endl;
                    return false;
                }
            }
            if (options.pcComBackup && !machine->AttachPcCom(
                    std::make_unique<frond::nokiaGeos::PcComHost>(true), *options.pcComBackup)) {
                cerr << "Could not attach the Nokia 9110 PCCom backup" << endl;
                return false;
            }
            if (options.pcComContacts && isNokiaE3g(deviceType) && !machine->AttachPcComContacts(*options.pcComContacts)) {
                cerr << "Could not attach the Nokia Contacts export" << endl;
                return false;
            }
            if (options.pcComRestore && !machine->AttachPcComRestore(*options.pcComRestore)) {
                cerr << "Invalid Nokia PCCom restore ZIP: " << *options.pcComRestore << endl;
                return false;
            }
            if (sessionDevice == deviceTypeInvalid) delete[] image;
            else free(nor.data);
            nor = {};
        } else if (board == DeviceBoard5::sh7707HpLx) {
            if (options.lowLatencyQueue) {
                cerr << "--low-latency-queue is unavailable on the HP 360LX" << endl;
                return false;
            }
            cpuSetFastEngine(false);
            const auto* image = static_cast<const uint8_t*>(nor.data);
            auto* hp = new SocHpLx(vector<uint8_t>(image, image + nor.size), options.emulatedTime, fastEngine);
            soc = hp;
            if (sessionDevice == deviceTypeInvalid) delete[] image;
            else free(nor.data);
            nor = {};
            if (options.gdbPort || options.faultHistory) {
                std::string error;
                if (!hp->StartDebugger({options.gdbPort, options.faultHistory.value_or(""),
                                        options.faultHistoryFile.value_or("")}, error)) {
                    cerr << "HP 360LX debugger: " << error << endl;
                    return false;
                }
            }
            if (fastEngine && !hp->FastEngine()) cerr << "HP 360LX: the Fast engine is unavailable, running Exact" << endl;
        } else if (deviceTypeIsPsionEpoc5(deviceType)) {
            if (options.gdbPort || options.experimentalFastAudio || options.lowLatencyQueue) {
                cerr << "--gdb and the low-latency audio options are unavailable on " << deviceProfile5(deviceType)->displayName << endl;
                return false;
            }
            // Its machine sets the engine itself.
            cpuSetFastEngine(false);
            // A new machine's RTC is the host's local time, in seconds from 2000-01-01, as EPOC's default
            // locale adds no offset; 2000-01-01 00:00 where runs must repeat. The machine keeps it through
            // EPOC's cold start (WindermereOptions::keepClockOnColdStart).
            const bool repeatable = options.emulatedTime || options.runFor || options.script;
            int64_t now = 0;
            if (!repeatable) {
                const time_t host = std::time(nullptr);
                tm local{};
                if (localtime_r(&host, &local))
                    now = revoBoard::secondsFrom2000(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                                                     local.tm_hour, local.tm_min, local.tm_sec);
            }
            string why;
            soc = SocRevo::Create(static_cast<const uint8_t*>(nor.data), nor.size, deviceType,
                                  now <= 0 || now > int64_t(UINT32_MAX) ? 0 : uint32_t(now), fastEngine, why, ramSize, anyRom, netPadDisplay);
            if (!soc) {
                cerr << deviceProfile5(deviceType)->displayName << ": " << why << endl;
                return false;
            }
            if (fastEngine && !static_cast<SocRevo*>(soc)->FastEngine())
                cerr << deviceProfile5(deviceType)->displayName << ": the Fast engine is not available here, running Exact" << endl;
            // On emulated time each Run ends on guest time only, so replayed input lands at the same guest times.
            static_cast<SocRevo*>(soc)->SetHostTimeLimit(!options.emulatedTime);
        } else {
            std::unique_ptr<CardBacking> h4350Backing;
            if (h4350) {
                static_assert(H4350Doc::rawBytes == h4350DiskOnChipBytes5);
                static_assert(frondSdFile::sideOffset(H4350Doc::dataBytes) == H4350Doc::dataBytes);
                if (nandMedia) {
                    h4350Backing = frondNand::openFile(std::filesystem::path(sessionFolder) / frondMachine::nandSibling, nand.size);
                    if (!h4350Backing) {
                        cerr << "session DiskOnChip file is missing or unreadable" << endl;
                        return false;
                    }
                }
                H4350Doc::ImageLayout layout;
                const auto* error = h4350Backing ? H4350Doc::InspectStoredImage(*h4350Backing, layout)
                    : H4350Doc::InspectImage(static_cast<const uint8_t*>(nand.data), nand.size, layout);
                if (error) {
                    cerr << error << endl;
                    return false;
                }
            }
            const bool fastRuns = cpuSetFastEngine(fastEngine) && fastEngine;
            if (fastEngine && !fastRuns) cerr << "the Fast engine isn't built in here, running Exact" << endl;
            // The X51v's OpenGL ES on the host GPU (gles_hle.h): Fast only, on unless turned off.
            if (x51v) gleshle::SetMachineSetting(fastRuns && !options.noHostGpu3d);
            soc = (board == DeviceBoard5::paravirtual)
                ? static_cast<SoC*>(new SocPV(ramSize, nor.data, nor.size, *displayMode, gdbPort))
                : static_cast<SoC*>(new SocPXA(deviceType, ramSize, nor.data, nor.size,
                                               reinterpret_cast<uint8_t*>(nand.data), nand.size,
                                               gdbPort, pxa270 ? 2 : deviceGetSocRev(),
                                               sessionDevice != deviceTypeInvalid, options.spitzFactoryReset,
                                               options.spitzUpdateMode, std::move(h4350Backing)));
            if (h4350 || x51v) cpuSetAbortLogLimit(soc->GetCpu(), true);
            x51vDisk.reset();
            if (options.spitzUpdateMode && !static_cast<SocPXA*>(soc)->SpitzUpdateModeAvailable()) {
                cerr << "This NAND has no update mode (MAINTE.BIN, the maintenance zImage and INITRD.GZ). "
                        "Copy it from a DBK of the same model with frond --zaurus-maintenance." << endl;
                return false;
            }
        }

        // The later Palms' RTC follows the host's clock as the other PXA Palms do, and guest time where runs must repeat.
        if ((treo || treoStaged || t5 || lifeDrive) && !(options.emulatedTime || options.runFor || options.script))
            static_cast<SocPXA*>(soc)->SetRtcHostTimed(true);

        // A Treo made with --any-firmware (the apps' "Other" firmware) records the flag even with a stock IPL, and has
        // no messaging; the apps read the same record from the session.
        const bool anyFirmwareRecorded = (anyRom && (identityFailed || sessionAnyFirmware || ((treo || treoStaged || ipaq210) && sessionDevice == deviceTypeInvalid))) ||
                                         (mdeImage && mdeImage->os == deviceEmulator::Os::custom) || clieUnsupported;
        if (treo && anyFirmwareRecorded && options.messagingFolder)
            cerr << "Palm Treo 650: messaging is off on other firmware" << endl;
        if (treoVariant == treo650Firmware::Variant::Gsm120 && !(treo && anyFirmwareRecorded) &&
            options.messagingFolder && options.messagingMachine) {
            auto line = frondRadio::MessagingCentre::Attach(
                *options.messagingFolder, *options.messagingMachine, {true, true});
            if (!line || !static_cast<SocPXA*>(soc)->SetTreoMessaging(
                    line->router, line->mms, line->number, line->capabilities))
                cerr << "Messaging Centre is unavailable for this session" << endl;
        }

        if ((helen || rita) && options.messagingFolder && options.messagingMachine) {
            const auto line = frondRadio::MessagingCentre::Attach(*options.messagingFolder,
                                                                 *options.messagingMachine, {true, true});
            if (!line || !(helen ? helenSoc->SetMessaging(line->router, line->mms, line->number)
                                 : ritaSoc->SetMessaging(line->router, line->mms, line->number, line->capabilities)))
                cerr << "Messaging Centre is unavailable for this session" << endl;
        }
        if (board != DeviceBoard5::imx1Zodiac && (options.musicHooks || options.musicSoundFont || options.musicMidiOut))
            cerr << "--music-hooks, --music-soundfont and --music-midi-out are for the Tapwave Zodiac only; ignored" << endl;

        if (anyFirmwareRecorded) soc->SetAnyFirmware(true);
        const auto armEngineHint = [&] { return soc->GuestToolsNeedExact() ? ", use the Exact engine without --gdb" : ""; };
        if (options.guestChannel && !soc->EnableGuestChannel()) {
            cerr << "--guest-channel is unavailable for this device" << armEngineHint() << endl;
            return false;
        }
        if (options.profile || options.profileStart) {
            auto* profiler = soc->GuestProfiler();
            if (!profiler) {
                cerr << "the guest profiler is unavailable for this device" << armEngineHint() << endl;
                return false;
            }
            if (options.profile) profiler->setOutput(*options.profile);
        }
        // Before the load, which applies it again over the session's saved inputs.
        if (soc->BatterySupported()) soc->SetBattery(options.battery);
        else if (options.battery != BatteryPower{}) cerr << "this device's battery can't be set yet, it stays full" << endl;
        if (options.headphonesIn && soc->HeadphonesSupported()) soc->SetHeadphones(true);
        // A Zodiac starts in its cradle, where it normally syncs; the cradle option takes it out.
        if (soc->CradleSupported()) soc->SetCradle(true);

        if (auto* chip = soc->GetNand()) {
            if (!clieHhe && !x51v && !rx5915 && !n900) {
                if (nandFromMalloc) nandSetDataRelease(chip, [](void* p) { free(p); });
                else nandSetDataRelease(chip, [](void* p) { delete[] static_cast<uint8_t*>(p); });
            }
            if (nandMedia && !h4350 && !frondNand::attachFile(chip, sessionFolder, *nandMedia)) {
                cerr << "session NAND file is missing or unreadable" << endl;
                return false;
            }
            if (n900Machine && nandMedia && !nokiaN900Firmware::matches(nandRawBytes(chip),
                [chip](size_t at, uint8_t* output, size_t count) {
                    std::array<uint8_t, nokia770Firmware::pageRaw> page;
                    if (at % page.size() + count > page.size() ||
                        !nandReadRawPage(chip, at / page.size(), page.data())) return false;
                    std::memcpy(output, page.data() + at % page.size(), count);
                    return true;
                })) {
                cerr << "session OneNAND does not match Nokia N900" << endl;
                return false;
            }
            if (n8x0Machine && nandMedia) {
                const auto model = nokiaN8x0Firmware::model(nandRawBytes(chip),
                    [chip](size_t at, uint8_t* output, size_t count) {
                        std::array<uint8_t, nokia770Firmware::pageRaw> page;
                        if (at % page.size() + count > page.size() ||
                            !nandReadRawPage(chip, at / page.size(), page.data())) return false;
                        std::memcpy(output, page.data() + at % page.size(), count);
                        return true;
                    });
                if (model != deviceType) {
                    cerr << "session OneNAND does not match its Nokia device profile" << endl;
                    return false;
                }
            }
            if (clieMachine && nandMedia && !clieMachine->UpgradeNand()) {
                cerr << "could not upgrade CLIÉ Internal Media" << endl;
                return false;
            }
            if (sessionDevice != deviceTypeInvalid && !h4350 && nandRawBytes(chip) == palmZ22NandBytes5 &&
                z22Image(chip) != z22 && !(z22 && anyRom)) {
                cerr << "session NAND does not match its device profile" << endl;
                return false;
            }
            if (sessionDevice != deviceTypeInvalid && zaurus && deviceType != deviceTypeSpitz) {
                const auto nandDevice = spitzNandDevice(zaurusNandModel(chip));
                if (nandDevice != deviceTypeInvalid && nandDevice != deviceType) {
                    cerr << "session NAND does not match its Zaurus device profile" << endl;
                    return false;
                }
            }
        } else if (nandMedia) {
            cerr << "session NAND is not supported by device profile" << endl;
            return false;
        }

        if (memory.data && memory.size > soc->GetMemoryData().size) {
            cerr << "RAM size mismatch" << endl;
            return false;
        }
        if ((deviceTypeIsPalmTxBoard5(sessionDevice) || sessionDevice == deviceTypeH4350 ||
             sessionDevice == deviceTypeAximX51v || deviceTypeIsPalmOmap15xx5(sessionDevice) || sessionDevice == deviceTypePalmTungstenT3 ||
             deviceTypeIsZaurusNand5(sessionDevice)) &&
            (memory.size != soc->GetMemoryData().size || !savestate.size)) {
            cerr << deviceProfile5(sessionDevice)->displayName
                 << " session requires complete RAM and CPU/peripheral state" << endl;
            return false;
        }
        // The Revo's DRAM, C: with it, is only in the saved state: without one the next save would replace
        // C: with a fresh ROM boot's.
        if (deviceTypeIsPsionEpoc5(sessionDevice) && !savestate.size) {
            cerr << deviceProfile5(sessionDevice)->displayName << " session has no saved machine state" << endl;
            return false;
        }

        if (memory.data) {
            memcpy(soc->GetMemoryData().data, memory.data, memory.size);
            free(memory.data);
        }

        auto* socPxa = dynamic_cast<SocPXA*>(soc);
        if (hasMicrodrive) {
            const std::filesystem::path folder(sessionFolder);
            const auto ownDisk = folder / frondMachine::microdriveSibling;
            std::filesystem::path disk;
            std::error_code ec;
            bool writable = options.microdriveWritable;
            frondNative::TemporaryDisk temporaryDisk;
            if (!lifeDriveDisk.empty()) {
                if (options.microdrive) {
                    cerr << "The updater makes its own drive; --microdrive goes with a boot flash image" << endl;
                    return false;
                }
                string why;
                if (!frondNative::prepareLifeDriveDisk(folder, lifeDriveDisk, temporaryDisk.path, why)) {
                    cerr << why << endl;
                    return false;
                }
                lifeDriveDisk = {};
                if (!temporaryDisk.path.empty()) {
                    cerr << "The drive is temporary. Start with --work-folder to save this machine." << endl;
                    disk = temporaryDisk.path;
                    writable = true;
                }
            }
            if (options.microdrive) disk = *options.microdrive;
            else if (disk.empty() && !folder.empty() && std::filesystem::is_regular_file(ownDisk, ec)) {
                disk = ownDisk;
                writable = true;
            }
            string identity;
            const bool managed = !disk.empty() && !folder.empty() && std::filesystem::equivalent(disk, ownDisk, ec);
            std::filesystem::path previous;
            if (managed && sessionDevice == deviceTypeInvalid && frondMachine::sessionFile(folder, previous)) {
                cerr << "Reopen the saved session to use its Microdrive" << endl;
                return false;
            }
            if (managed && !frondNative::microdriveIdFor(folder, identity)) {
                cerr << "Could not read or establish the Microdrive identity" << endl;
                return false;
            }
            if (!disk.empty() && !socPxa->MountMicrodrive(disk.string().c_str(), writable,
                                                         managed ? identity.c_str() : nullptr)) {
                cerr << "Could not open the Microdrive image" << endl;
                return false;
            }
            if (managed) frondNative::managedMicrodriveFolder() = folder;
            if (lifeDrive && disk.empty()) {
                cerr << "Palm LifeDrive session has no " << frondMachine::microdriveSibling << endl;
                return false;
            }
        }
        if (options.spitzMmc && !socPxa->SetSpitzMmcCard(true)) return false;
        if (options.a300Backpack) socPxa->AttachA300Backpack();
        auto* memoryStick = soc->GetMemoryStick();
        if (msProCard) {
            if (!frondNative::attachMsPro(memoryStick, false) ||
                ((msSwapped || clieHhe) && !msCtrlrProtect(memoryStick, msProtect))) {
                cerr << "session Memory Stick Pro could not be attached" << endl;
                return false;
            }
        }
        if (!sessionFolder.empty() && !msProCard) {
            const auto msPath = std::filesystem::path(sessionFolder) / frondMachine::msSibling;
            std::error_code ec;
            if (std::filesystem::is_regular_file(msPath, ec)) {
                const bool attached = frondNative::attachClassicFile(memoryStick, msPath, frondNative::slotCards().msIdentity,
                                                                     !msSwapped, (msSwapped || clieHhe) && msProtect);
                if (!attached) {
                    cerr << "session Memory Stick sidecar is missing or unreadable" << endl;
                    return false;
                }
            }
        }

        // A changed stick resumes ejected, then goes in below.
        if (msSwapped) {
            if (!memoryStick) {
                cerr << "this device has no Memory Stick slot" << endl;
                return false;
            }
            msCtrlrSwapOnLoad(memoryStick, true);
        }
        soc->SetSd2WriteProtect(frondNative::slotCards().sd2Protected);
        // Only the saved card carries on from the state's SD2 section.
        if (deviceType == deviceTypeNokiaN810 && sessionDevice == deviceTypeInvalid &&
            !sessionFolder.empty() && !sdCardStore(1).initialized()) {
            const auto internal = frondNative::createNokiaN810InternalStorage(sessionFolder);
            if (!internal.ok) {
                cerr << "Nokia N810 Internal Storage: " << internal.message << endl;
                return false;
            }
            secondCardIn = true;
        }
        if (secondCardIn && !sd2Swapped && !soc->Sd2Insert()) {
            cerr << "session second SD card could not be put in" << endl;
            return false;
        }
        if (soc->HasCompactFlashSlot()) {
            soc->SetCompactFlashSwapOnLoad(cfSwapped);
            if (cfIn && !soc->InsertCompactFlash(frondNative::slotCards().cfProtected)) {
                cerr << "session CF card could not be inserted" << endl;
                return false;
            }
        }
        if (jacketCfIn && (!socPxa || !socPxa->SetTosaJacketAttached(true) ||
                           !socPxa->InsertTosaJacketCf(frondNative::slotCards().jacketCfProtected))) {
            cerr << "session jacket CF card could not be inserted" << endl;
            return false;
        }
        const bool thera = deviceTypeIsPsionThera5(deviceType);
        if (thera) static_cast<SocRevo*>(soc)->Machine().setSeries7PcCardSwapOnLoad(sdSwapped);
        if (deviceType == deviceTypePsionNetPad) {
            static_cast<SocRevo*>(soc)->Machine().setNetPadMmcSwapOnLoad(sdSwapped);
        }
        if (lindaSoc) lindaSoc->SetCardSwapOnLoad(sdSwapped);
        if (deviceType == deviceTypePsionNetPad || linda) {
            if (embeddedCard && sdInsertOnSwap && !sdSwapped) {
                soc->SetSdWriteProtect(frondNative::slotCards().sdProtected);
                soc->SdInsert();
                if (!soc->SdInserted()) {
                    cerr << "session MMC card could not be inserted" << endl;
                    return false;
                }
            }
        }
        if (e90Machine) e90Machine->SetSdSwapOnLoad(sdSwapped);
        // A replacement MMC cannot resume the saved controller's view of the old card.
        if (n900 && sd2Swapped) {
            cerr << "Nokia N900 internal eMMC is part of the machine" << endl;
            return false;
        }
        const size_t resumeSize = (maemo && sdSwapped) || (n8x0 && sd2Swapped) ? 0 : savestate.size;
        if ((!be300 || resumeSize) && !soc->Load(resumeSize, savestate.data)) {
            cerr << "failed to restore savestate" << endl;
            return false;
        }
        if (supportsWifiSecurity(soc->GetDeviceType())) {
            if (!setWifiSecurity(*soc, options.wifiSecurity.value_or("open"))) {
                cerr << "Unknown Wi-Fi security mode." << endl;
                return false;
            }
        } else if (options.wifiSecurity && *options.wifiSecurity != "open") {
            cerr << "Wi-Fi security unavailable on this machine." << endl;
            return false;
        }
        // A saved machine takes the setting from its next hard reset. It's checked against the flash attached above.
        if (sessionDevice != deviceTypeInvalid && options.romLanguage && deviceType == deviceTypeRx5915) {
            string why;
            if (!static_cast<SocS3C2442*>(soc)->Rx5915()->setEnglish(*options.romLanguage == "english", why)) {
                cerr << "HP iPAQ rx5915: English isn't available for this ROM: " << why << endl;
                return false;
            }
        }
        if (thera) static_cast<SocRevo*>(soc)->Machine().setSeries7PcCardSwapOnLoad(false);
        if (deviceType == deviceTypePsionNetPad)
            static_cast<SocRevo*>(soc)->Machine().setNetPadMmcSwapOnLoad(false);
        if (mde) {
            using Board = deviceEmulator::Board;
            auto& hardware = mdeSoc->Hardware();
            if (rapiListener) hardware.setRapiAccess(rapiListener->Access());
            string why;
            const auto settings = [&]() {
                if (options.mdeCellular == "off" && !hardware.setCellularRadio("off", false, why)) return false;
                if (options.mdeNetwork) {
                    const auto& network = *options.mdeNetwork;
                    if (network != "off" && network != "ne2000" && network != "cs8900") {
                        why = "Choose Off, NE2000 or CS8900";
                        return false;
                    }
                    if (!hardware.setNetworkAdapter(network == "ne2000" ? Board::NetworkAdapter::ne2000 :
                        network == "cs8900" ? Board::NetworkAdapter::cs8900 : Board::NetworkAdapter::off, why)) return false;
                }
                if (options.mdeAudioRoute) {
                    if (*options.mdeAudioRoute > 7) {
                        why = "Invalid audio route";
                        return false;
                    }
                    hardware.setAudioRoute(uint8_t(*options.mdeAudioRoute));
                }
                if (options.mdeSync) {
                    const auto& sync = *options.mdeSync;
                    if (sync != "off" && sync != "dma" && sync != "serial") {
                        why = "Choose Off, DMA or COM1 for ActiveSync";
                        return false;
                    }
                    if (!hardware.setActiveSync(sync == "dma" ? Board::SyncPort::dma :
                        sync == "serial" ? Board::SyncPort::serial : Board::SyncPort::off, why)) return false;
                }
                const optional<string>* endpoints[] = {&options.mdeCom1, &options.mdeCom2, &options.mdeCom3, &options.mdeInfrared};
                for (unsigned i = 0; i < std::size(endpoints); ++i) {
                    if (!*endpoints[i]) continue;
                    HostSerial::Config config;
                    if (!HostSerial::Parse(**endpoints[i], config)) {
                        why = "Choose off, pty, tcp:PORT or unix:PATH for a port";
                        return false;
                    }
                    if (!(i == 3 ? hardware.setInfraredLink(config, why) : hardware.setSerialLink(i, config, why)))
                        return false;
                }
                if (options.mdeCellular && *options.mdeCellular != "off" &&
                    options.messagingFolder && options.messagingMachine) {
                    auto line = frondRadio::MessagingCentre::Attach(
                        *options.messagingFolder, *options.messagingMachine, {true, false});
                    if (!line || !hardware.setCellularMessaging(line->router, line->number))
                        cerr << "Messaging Centre is unavailable for this session" << endl;
                }
                return true;
            };
            if (!settings()) {
                cerr << "Microsoft Device Emulator: " << why << endl;
                return false;
            }
        }
        if (options.gpsPosition) {
            if (deviceType != deviceTypeRx5915) {
                cerr << "--gps-position is for the HP iPAQ rx5915" << endl;
                return false;
            }
            auto* board = static_cast<SocS3C2442*>(soc)->Rx5915();
            if (*options.gpsPosition == "off") board->disableGps();
            else if (!board->setGpsPosition(*options.gpsPosition)) {
                cerr << "--gps-position is LATITUDE,LONGITUDE in degrees, or off" << endl;
                return false;
            }
        }
        if (options.romLanguage && deviceType != deviceTypeRx5915) {
            cerr << "--rom-language is for the HP iPAQ rx5915" << endl;
            return false;
        }
        // The Revo Plus's model setting: the Diamond Mako is a Revo Plus with the US locale in its EEPROM.
        if (options.psionModel) {
            if (deviceType != deviceTypePsionRevoPlus) {
                cerr << "--psion-model is for the Psion Revo Plus" << endl;
                return false;
            }
            static_cast<SocRevo*>(soc)->SetLocale(*options.psionModel == "mako" ? 2 : 0);
        }
        if (options.geofoxKeyboard) {
            if (deviceType != deviceTypeGeofoxOne) {
                cerr << "--geofox-keyboard is for the Geofox One" << endl;
                return false;
            }
            static_cast<SocRevo*>(soc)->SetLocale(*options.geofoxKeyboard == "us" ? 2 : 0);
        }
        if (hasMicrodrive || spitz) {
            const auto& managed = frondNative::managedMicrodriveFolder();
            const auto& generation = frondNative::microdriveGeneration();
            if ((!managed.empty() && !frondNative::settleMicrodrive(managed, *socPxa, generation, true)) ||
                (managed.empty() && !generation.empty())) {
                cerr << "Could not recover the matching Microdrive generation" << endl;
                return false;
            }
            // A stop between a first save and its ID leaves the ID pending. A Zaurus save with no generation can be
            // older than the ID, so that one still needs a save.
            if (!managed.empty() && sessionDevice != deviceTypeInvalid && (lifeDrive || !generation.empty()) &&
                !frondNative::publishMicrodriveId(managed))
                cerr << "The Microdrive identity couldn't be recorded; the next save tries again" << endl;
        }
        if (soc->HasCompactFlashSlot()) {
            soc->SetCompactFlashSwapOnLoad(false);
            if (startWithCf && !soc->InsertCompactFlash(options.compactFlashProtected)) {
                cerr << "CF card could not be inserted" << endl;
                return false;
            }
        }
        if (options.tosaJacketCf && (!socPxa || !socPxa->SetTosaJacketAttached(true) ||
                                    !socPxa->InsertTosaJacketCf(options.tosaJacketCfProtected))) {
            cerr << "Jacket CF card could not be inserted" << endl;
            return false;
        }
        if (savestate.size && savestate.data) {
            // A saved machine opened again: its clock moves on by the time it was closed, as a device asleep that
            // long. The Zodiac's is set to the host's local time, as the other devices read it. Runs on guest time,
            // timed runs (--run-for) and scripts keep the saved one so they repeat, as do sessions saved without the
            // time.
            const int64_t now = int64_t(std::time(nullptr));
            if (!options.emulatedTime && !options.runFor && !options.script) {
                auto* const zodiac = dynamic_cast<SocIMX1*>(soc);
                if (!(zodiac && zodiac->SetClock(palmEpochSeconds())) && sessionSavedAt && now > *sessionSavedAt)
                    soc->ForwardClock(uint64_t(now - *sessionSavedAt));
            }
        }
        // A swapped slot is ejected now and its card goes in later, in the guest loop below. The
        // stick's detect line drops here, after the restore, so a guest asleep at the save wakes
        // on it as on a hot eject.
        bool sdInsertPending = false, msInsertPending = false;
        std::optional<uint64_t> sd2InsertEpoch;
        if (sd2Swapped && secondCardIn) sd2InsertEpoch = sdCardStore(1).epoch();
        soc->SetSdWriteProtect(frondNative::slotCards().sdProtected);
        soc->SetSd2WriteProtect(frondNative::slotCards().sd2Protected);
        if (msSwapped) {
            msCtrlrSwapEject(memoryStick);
            msInsertPending = msCtrlrPresent(memoryStick);
        }

        // Physical host keys are up when a session starts. Complete any saved
        // make packets and send break codes, without altering export rollback.
        soc->ReleaseKeyboard();
        if (savestate.data) free(savestate.data);

        if (memoryStick) {
            // A Memory Stick device has no SD slot; its stick only shares the card store. An SD
            // flag an older save kept from that store is dropped instead of checked against it.
            soc->SdEject();
        } else if (sdSwapped) {
            if (socPxa && sdCardInitialized()) socPxa->EjectPalmWifi();
            // The saved card is gone: eject it as a hot eject would; the one there now goes in later.
            soc->SdEject();
            sdInsertPending = sdCardInitialized() && sdInsertOnSwap;
        } else if (auto* zodiac = dynamic_cast<SocIMX1*>(soc); zodiac && zodiac->CardSwappedOnLoad()) {
            // The Zodiac found another card than the saved one: in later, as a new card, so the guest
            // sees the slot empty first.
            sdInsertPending = sdCardInitialized();
        } else if (auto* rx = dynamic_cast<SocS3C2442*>(soc); rx && rx->CardSwappedOnLoad()) {
            sdInsertPending = sdCardInitialized();
        } else if (auto* device = dynamic_cast<SocIpaq210*>(soc); device && device->CardSwappedOnLoad()) {
            sdInsertPending = sdCardInitialized();
        } else if (soc->SdInserted()) {
            if (!soc->SdRemount()) {
                cerr << "failed to remount SD card: session and card image do not match" << endl;
                return false;
            }
        } else if (sdCardInitialized() && (!embeddedCard || (nokia770 && sdInsertOnSwap)) &&
                   !(socPxa && socPxa->PalmWifiInserted())) {
            soc->SdInsert();
            if (nokia770 && !soc->SdInserted()) {
                cerr << "Nokia 770 MMC card could not be inserted" << endl;
                return false;
            }
        }
        const uint64_t ejectedAt = soc->GetTime();
        std::optional<uint64_t> awakeAt;
        uint64_t sd2AwakeTime = 0, sd2LastTime = ejectedAt;

        AudioQueue* audioQueue = audioQueueCreate(AUDIO_QUEUE_SIZE);
        soc->SetAudioQueue(audioQueue);
        if (options.experimentalFastAudio && !static_cast<SocPXA*>(soc)->EnableFastAudio()) {
            cerr << "unable to enable low-latency audio" << endl;
            return false;
        }

        MainLoop mainLoop(soc);
        if (options.experimentalFastAudio) mainLoop.SetTimesliceUsec(1000000 / 120);
        // Original follows the clock the guest sets, Faster that clock times its multiplier; --mips is a fixed
        // rate, as is Uncapped.
        if (options.mips) {
            mainLoop.SetFixedMips(*options.mips);
        } else {
            mainLoop.SetSpeed(speed, deviceProfileOriginalHz5(deviceType));
        }
        mainLoop.SetEmulatedTime(options.emulatedTime);
        mainLoop.SetHostWait(!options.noHostWait);
        if (options.profileStart) {
            const auto reply = soc->GuestProfiler()->command("profile-start", *options.profileStart);
            if (!reply.ok) {
                cerr << "--profile-start: " << reply.text << endl;
                return false;
            }
        }
        // The rx1950 idles between UI bursts that can run past real time; up to a second of lag is made up then.
        if (dynamic_cast<SocS3C2442*>(soc)) mainLoop.SetCatchUpUsec(1000000);

        Rotation rotation = Rotation::portrait_0;
        // The view turns with the guest OS's orientation (the Zodiac and the rx5915, unless --view-turn window). The
        // chosen rotation (Rotate) goes on top. Until the guest's is known, landscape, which it starts in.
        const auto* turningProfile = deviceProfile5(soc->GetDeviceType());
        const int portraitTurns = soc->FrameQuarterTurn() ? 1 : turningProfile ? turningProfile->portraitTurns : 0;
        const bool followGuest = portraitTurns && !options.viewFollowsWindow;
        unsigned guestOrientation = 0;
        frondNotifications::Output attention;
        // The button bar draws the LED only where the device has one.
        const frondNotifications::HostNotifications notifications(soc->GetDeviceType());
        const uint8_t ledColours = notifications.colours;
        const bool zaurusClamshell = deviceTypeIsZaurusClamshell5(deviceType);
        const bool spitzSwivelled = zaurusClamshell && soc->SpitzSwivelled();
        bool spitzPortrait = spitzSwivelled;
        int guestTurns = 0;

        fixedWindowScale() = options.windowFixedScale;
        float scale = options.windowScale.value_or(options.smallWindow ? 1.f : 0.f);

        const JogPlacement jog = options.hideJogControls ? JogPlacement::hidden
                                                         : options.jogPlacement.value_or(JogPlacement::screen);
        // The display settings, controlView and fitted belong to the SDL thread once the
        // guest thread starts; the display command changes them through it.
        // The game controller drawn at start: the one the start option asks for, else the session's.
        // The guest thread follows what the SoC really has from then on (an attach can be refused).
        // Host serial, infrared or USB set for the machine hold the connector, so they win over
        // the game controller (the session's or --gamepad): it stays detached and shows as in use.
        const bool hostHoldsConnector = serialConfig.kind != HostSerial::Kind::off || serialModem || serialPrinter || infraredPhone || infraredPrinter ||
                                        infraredConfig.kind != HostSerial::Kind::off || usbConfig.kind != HostSerial::Kind::off;
        if (hostHoldsConnector && soc->GamepadSupported() && (soc->GamepadAttached() || options.gamepad.value_or(false))) {
            soc->AttachGamepad(false);
            cerr << "game controller: detached, host serial, infrared or USB has the connector" << endl;
        }
        const bool gamepadAtStart = soc->GamepadSupported() && !hostHoldsConnector &&
                                    options.gamepad.value_or(soc->GamepadAttached());
        DisplaySettings display{options.windowFit, options.smoothLcd, !options.hideKeyboard, jog, gamepadAtStart,
                                options.jogLandscape.value_or(JogLandscape::beside)};
        DeviceControlView controlView = deviceTypeIsClieTg5(deviceType)
            ? deviceControlView(display.keyboard, display.jog) : DeviceControlView{};
        controlView.treoSprint = treoVariant == treo650Firmware::Variant::Sprint112;
        controlView.zaurus5600 = deviceType == deviceTypeZaurusB500 && soc->GetNand() &&
                                 zaurusNandModel(soc->GetNand()) == SpitzNandModel::sl5600;
        if (zaurusClamshell) controlView.zaurus = spitzSwivelled ? ZaurusStyle::view : ZaurusStyle::clamshell;
        if (revo) controlView.revo = revoVariant(deviceType, *static_cast<SocRevo*>(soc));
        if (deviceArt(deviceType) == DeviceArt::sibo)
            controlView.sibo = options.workaboutSerial == "laser" ?
                SiboVariant::workaboutLaser : siboVariant(deviceType);
        if (mde) controlView.deviceEmulator = mdeSoc->Skin();
        auto* const geosSoc = geos ? static_cast<NokiaGeosSoc*>(soc) : nullptr;
        if (options.pcComContacts && !isNokiaE3g(deviceType) &&
            !geosSoc->OpenPcComQuery({}, *options.pcComContacts, true)) {
            cerr << "Could not start the Nokia Contacts export" << endl;
            return false;
        }
        if ((options.pcComListDrives || options.pcComList || options.pcComGet) &&
            !geosSoc->OpenPcComQuery(options.pcComGet ? options.pcComGet->front() : options.pcComList.value_or(""),
                                    options.pcComGet ? options.pcComGet->back() : "")) {
            cerr << "Could not start the Nokia PCCom operation" << endl;
            return false;
        }
        if (geos && options.foldOpen) geosSoc->SetLidOpen(*options.foldOpen);
        if (geos && !geosSoc->LidOpen()) {
            controlView.nokiaGeosClosed = true;
            displayConfiguration.width = geosSoc->CoverWidth();
            displayConfiguration.height = geosSoc->CoverHeight();
        }
        // A machine that folds shut shows the screen it was left at, or the one asked for.
        const bool folds = soc->Fold().has_value();
        auto applyFold = [&](const FoldView& fold) {
            controlView.fold = fold;
            displayConfiguration.width = fold.width;
            displayConfiguration.height = fold.height;
        };
        if (folds) {
            if (options.foldOpen) soc->SetFoldOpen(*options.foldOpen);
            applyFold(*soc->Fold());
        }
        auto applyFlip = [&](RitaBoard::Flip flip) {
            controlView.p910FlipOpen = deviceType == deviceTypeSonyEricssonP910 && flip == RitaBoard::Flip::open;
            controlView.keyboard = flip == RitaBoard::Flip::closed || controlView.p910FlipOpen;
            controlView.flipCoveredRows = flip != RitaBoard::Flip::closed ? 0
                                        : deviceType == deviceTypeSonyEricssonP800 ? p800CoveredRows : p900CoveredRows;
        };
        auto drawnFlip = rita ? ritaSoc->Flip() : RitaBoard::Flip::open;
        std::atomic<RitaBoard::Flip> publishedFlip{drawnFlip};
        if (rita) applyFlip(drawnFlip);
        if (revo || treo || treoStaged || deviceType == deviceTypePalmTreo600 || h4350 || sa1110 || siboDevice || mde || folds || deviceType == deviceTypeHp360lx)
            controlView.keyboard = display.keyboard;
        if (deviceType == deviceTypeNokiaN810 && n8x0Machine) {
            controlView.keyboard = display.keyboard;
            n8x0Machine->SetSlideOpen(display.keyboard);
        }
        // The Tungstens' sliders cover the writing area, the Zire 71's shows the base under its face.
        const bool cameraSlider = deviceType == deviceTypePalmZire71;
        const auto setSliderView = [&] {
            controlView.sliderClosed = !cameraSlider && !display.keyboard;
            controlView.sliderOpen = cameraSlider && display.keyboard;
            // The Tungsten T3 has no silkscreen: its slider covers the bottom of the LCD.
            if (pxaTungsten) controlView.flipCoveredRows = display.keyboard ? 0 : tungstenT3CoveredRows;
        };
        if (hasSlider) {
            const bool open = options.sliderOpen.value_or(
                (cameraSlider || !options.hideKeyboard) && soc->SliderOpen());
            soc->SetSliderOpen(open);
            display.keyboard = cameraSlider ? soc->SliderOpen() : open;
            setSliderView();
        }
        controlView.gamepad = display.gamepad;
        display.buttons = !options.hideButtons;
        controlView.bare = !display.buttons;
        if (deviceType == deviceTypeTG50) controlView.jogLandscape = display.jogLandscape;
        // A device with two arrangements starts with its controls around the screen; a fitted
        // window then puts them around when landscape and below when portrait, again after each resize.
        controlView = deviceControlViewForWindow(deviceControls(deviceType, controlView), controlView, 0, 0);
        // The TG50 with the game controller attached splits it either side of the screen when
        // rotated to landscape and puts it below in portrait, whatever the window's shape.
        auto tg50Pad = [&] { return deviceType == deviceTypeTG50 && controlView.gamepad; };
        auto arrangeForRotation = [&](Rotation shown) {
            if (deviceType != deviceTypeTG50) return;
            const bool landscape = shown == Rotation::landscape_90 || shown == Rotation::landscape_270;
            controlView.arrangement = tg50Pad() && landscape ? DeviceControlArrangement::around : DeviceControlArrangement::below;
        };
        // The Zaurus panel is wired in portrait. The clamshell view turns it a quarter.
        // The TG50 can't turn its screen, and it's square: with the game controller, landscape puts
        // the grips either side of the upright LCD instead of turning the frame.
        auto frameRotation = [&](Rotation shown) {
            if (controlView.sibo && !controlView.bare) return Rotation::portrait_0;
            if (zaurusClamshell && !spitzPortrait && !options.viewFollowsWindow)
                return Rotation((int(shown) + 1) % 4);
            const bool landscape = shown == Rotation::landscape_90 || shown == Rotation::landscape_270;
            return tg50Pad() && landscape ? Rotation::portrait_0 : shown;
        };
        arrangeForRotation(rotation);
        bool fitted = options.windowFit != WindowFit::none;
        // The window is named after the machine: its session file's name, or the device without one.
        const string windowTitle = !sessionFolder.empty()
            ? std::filesystem::path(options.norOrSession).stem().string()
            : string(deviceProfile5(deviceType)->displayName);
#if defined(__linux__) && !defined(__ANDROID__)
        struct sigaction terminate{};
        const bool savedTerminate = sigaction(SIGTERM, nullptr, &terminate) == 0;
#endif
        auto initialWindowView = controlView;
        // A fitted Series 5 or 5mx window keeps its size when the case is hidden.
        if (fitted && controlView.revo && revoHasRecorder(*controlView.revo)) initialWindowView.bare = false;
        SDL_Window* window = initSdl(windowTitle.c_str(), displayConfiguration, scale, frameRotation(rotation),
                                     deviceControls(deviceType, initialWindowView), initialWindowView, fitted,
                                     options.windowHidden);
#if defined(__linux__) && !defined(__ANDROID__)
        // Keep SDL's SIGINT cleanup and restore the process's SIGTERM disposition.
        if (savedTerminate) sigaction(SIGTERM, &terminate, nullptr);
#endif
        if (!window) {
            cerr << "failed to init SDL" << endl;
            return false;
        }
        auto arrangeForWindow = [&] {
            if (!fitted || tg50Pad()) return;
            int w = 0, h = 0;
            SDL_GetWindowSize(window, &w, &h);
            controlView = deviceControlViewForWindow(deviceControls(deviceType, controlView), controlView, w, h);
        };
        arrangeForWindow();
        // The rotation drawn and mapped for a chosen one: the Zodiac's panel stands upright in a
        // portrait window. Belongs to the SDL thread; input gets it with each layout.
        auto rotationForWindow = [&](Rotation chosen) {
            int w = 0, h = 0;
            SDL_GetWindowSize(window, &w, &h);
            return windowRotation(frameRotation(chosen), followGuest ? 0 : portraitTurns, fitted, w, h);
        };
        Rotation drawnRotation = rotationForWindow(rotation);

        auto sdlRenderer =
            make_unique<SdlRenderer>(window, soc, scale, displayConfiguration, drawnRotation, options.smoothLcd,
                                         options.windowFit, options.windowBackground, controlView);
        SdlEventHandler sdlEventHandler(soc, scale, displayConfiguration, drawnRotation, controlView);
        // The replay whose Power holds the handler has; a new one lets go of them.
        uint64_t replaySeen = replay.Id();
        sdlEventHandler.SetLayout(sdlRenderer->Layout(), fitted);
        // The guest thread's copy of fitted, for the layouts the SDL thread sends it.
        bool inputFitted = fitted;

        // --low-latency-queue gives any device the --fast-audio queue limits without the preview.
        const bool queueOnly = options.lowLatencyQueue && !options.experimentalFastAudio;
        const bool lowLatencyQueue = options.experimentalFastAudio || queueOnly;
        // Low-latency limits are counted in host periods: 512 frames on the desktop, more where
        // the host takes frames in bursts, as Android's mixer does. The preview may hold 12.
        const uint32_t audioPeriod = options.audioPeriod;
        if (lowLatencyQueue) audioQueueEnsureCapacity(audioQueue, size_t(audioPeriod) * 12 + 1024);
        if (options.experimentalFastAudio) static_cast<SocPXA*>(soc)->SetFastAudioPeriod(audioPeriod);
        // The Zodiac's MIDI music through a SoundFont, mixed on the audio callback's thread, and to a MIDI output
        // on its own thread. Declared before the driver, and the mixer cleared at the end of the scope, so the
        // callback never runs into a freed synth; the MIDI out before the synth, whose helper may feed it.
        auto* const zodiacMusic = dynamic_cast<SocIMX1*>(soc);
        // The music's clock on the guest audio playing, for both; it outlives them and the mixer.
        GuestAudioClock musicClock;
        std::unique_ptr<ZodiacMidiOut> midiOut;
        if (zodiacMusic && zodiacMusic->MusicHooksOn() && options.musicMidiOut) {
            std::string opened = "the app's MIDI output", error;
#ifndef __ANDROID__
            auto port = zodiacOpenMidiPort(*options.musicMidiOut, opened, error);
            constexpr uint64_t lookaheadNs = 0;
#else
            // MidiInputPort.send schedules by timestamp, so messages go a little ahead.
            auto port = zodiacAndroidMidiPort();
            constexpr uint64_t lookaheadNs = 20000000;
#endif
            if (port) {
                midiOut = std::make_unique<ZodiacMidiOut>(std::move(port), lookaheadNs);
                cerr << "--music-midi-out: music to " << opened << endl;
            } else {
                cerr << "--music-midi-out: " << error << endl;
            }
        }
        std::unique_ptr<ZodiacMusicSynth> musicSynth;
        SdlAudioDriver audioDriver(soc, audioQueue, lowLatencyQueue, audioPeriod);
        struct ClearMixerAtEnd {
            SdlAudioDriver& driver;
            ~ClearMixerAtEnd() { driver.ClearMixer(); }
        } clearMixerAtEnd{audioDriver};
        const auto noSynth = [](const std::string& why) { cerr << "--music-soundfont: " << why << endl; };
        if (zodiacMusic && options.musicSoundFont && zodiacMusic->MusicHooksOn()) {
            if (options.disableAudio) {
                noSynth("no audio");
            } else if (musicSynth = std::make_unique<ZodiacMusicSynth>(); !musicSynth->loadFile(*options.musicSoundFont)) {
                musicSynth.reset();
                noSynth("can't read " + *options.musicSoundFont + " as a SoundFont");
            } else {
                musicSynth->attach(&zodiacMusic->MusicHooks());
                if (midiOut) musicSynth->tap([out = midiOut.get()](const zodiac_music::Event& e) { out->offer(e); });
                musicSynth->setClock(&musicClock);
                musicSynth->setSongDelay(zodiac_music::dalTickNs);
                musicSynth->start();
                audioDriver.SetMixer([synth = musicSynth.get(), sink = &zodiacMusic->PcmSink()](
                                         int16_t* frames, size_t count, const AudioQueueSpan& span) {
                    synth->setDeviceGain(sink->gain.load(std::memory_order_relaxed));
                    synth->mix(frames, count, span, GuestAudioClock::steadyNs());
                });
            }
        }
        // MIDI out alone: the callback only runs the clock.
        if (midiOut && !musicSynth && !options.disableAudio)
            audioDriver.SetMixer([clock = &musicClock](int16_t*, size_t count, const AudioQueueSpan& span) {
                clock->run(span, count, GuestAudioClock::steadyNs());
            });
        if (!options.disableAudio) audioDriver.Start();
        if (musicSynth && !audioDriver.Running()) {
            audioDriver.ClearMixer();
            musicSynth.reset();
            noSynth("no audio device");
        }
        const bool synthTakes = musicSynth != nullptr;
        if (midiOut) {
            // Straight from the hooks when no synth's helper hands it the events.
            if (!synthTakes) midiOut->attach(&zodiacMusic->MusicHooks());
            // Timed by the guest audio playing; with no audio device, by the host clock alone.
            // The synth lag stays 0: a hardware synth's own lag is a few ms. A setting would go here.
            if (audioDriver.Running()) midiOut->setReference(&musicClock);
            midiOut->setSongDelay(zodiac_music::dalTickNs);
            midiOut->start();
        }
        // Nobody takes the music events: print them with --music-hooks, else the hooks go off.
        if (zodiacMusic && zodiacMusic->MusicHooksOn() && !synthTakes && !midiOut &&
            (options.musicSoundFont || options.musicMidiOut)) {
            zodiacMusic->SetMusicHooks(options.musicHooks, true);
            cerr << "Zodiac music: " << (options.musicHooks ? "printing the music calls" : "music hooks off") << endl;
        }
        // The SoundFont or the MIDI output plays the music, so the guest's FM is left out of the sound.
        if (zodiacMusic && (synthTakes || midiOut)) zodiacMusic->SetFmMuted(true);
        // Only the MIDI output plays the music: when its port fails, the FM comes back.
        bool fmBackOnPortFail = zodiacMusic && midiOut && !synthTakes;

        commands::Register();
        if (!options.runFor && !options.desktopSocket) cli::Start(options.script);
        const uint64_t startedAt = timestampUsec();
        auto* const zodiac = dynamic_cast<SocIMX1*>(soc);
        auto* const rx1950Soc = dynamic_cast<SocS3C2442*>(soc);
        auto* const z22Soc = dynamic_cast<SocPalmZ22*>(soc);
        auto* const hplxSoc = dynamic_cast<SocHpLx*>(soc);
        auto* const magicCapSoc = dynamic_cast<MagicCapSoc*>(soc);
        const Imx1MachineCheapStatus zodiacStart = zodiac ? zodiac->Status() : Imx1MachineCheapStatus{};
        // The Zodiac's and the rx1950's speed figures over 5 s windows, made here on the SDL thread.
        std::unique_ptr<ZodiacSpeed> zodiacSpeed = zodiac ? std::make_unique<ZodiacSpeed>(5000000)
            : rx1950Soc ? std::make_unique<ZodiacSpeed>(5000000, rx1950Soc->Rx5915() ? "rx5915 speed" : "rx1950 speed") : nullptr;
        uint64_t replayStartedAt = options.emulatedTime ? soc->GetTime() / 1000 : startedAt;
        commands::Context commandContext{
            .soc = soc, .mainLoop = mainLoop, .audioDriver = audioDriver, .rotation = Rotation::portrait_0,
            .replay = replay, .replayStartedAt = replayStartedAt, .emulatedTime = options.emulatedTime,
            .screenWidth = displayConfiguration.width,
            .screenHeight = displayConfiguration.height + displayConfiguration.graffitiHeight};
        commandContext.testPalmWifi = options.testPalmWifi;
        commandContext.replayClockLast = replayStartedAt;
        if (rx1950Soc) commandContext.speedLimitHz = soc->FollowHz();
        commandContext.speedPending = zodiac != nullptr;
        commandContext.sessionFolder = sessionFolder;
        commandContext.sessionPath = sessionPath;

        // The endpoint opens after the session loads, so a restore starts detached.
        SdlMicrophone microphone;
        commandContext.microphone = &microphone;
        const bool hasMicrophone = deviceProfile5(deviceType) && deviceProfile5(deviceType)->capabilities.microphone;
        microphone.detach = [&] { if (hasMicrophone) soc->SetMicrophoneSource(nullptr); };
        const auto microphoneSource = microphone.Source();
        microphone.prepare = [&] {
            if (!hasMicrophone || soc->PowerSleeping()) return false;
            soc->SetMicrophoneSource(&microphoneSource);
            return !soc->PowerSleeping();
        };
        microphone.awake = [&] { return hasMicrophone && !soc->PowerSleeping(); };
        // The camera's source starts as the test pattern; the frontend picks another.
        HostCamera camera;
        const bool hasCamera = deviceProfile5(deviceType) && deviceProfile5(deviceType)->frontend.camera;
        if (hasCamera) {
            commandContext.camera = &camera;
            camera.attach = [&](const CameraSource* source) {
                if (soc->PowerSleeping()) return false;
                if (casioMachine) return casioMachine->CameraInput(source);
                if (n8x0Machine) n8x0Machine->SetCameraSource(source);
                else if (n900Machine) n900Machine->SetCameraSource(source);
                else if (helenSoc) helenSoc->SetCameraSource(source);
                else if (clieMachine) clieMachine->SetCameraSource(source);
                else if (tjSoc) tjSoc->SetCameraSource(source);
                else if (tungstenSoc) tungstenSoc->SetCameraSource(source);
                else socPxa->SetCameraSource(source);
                return true;
            };
            camera.detach = [&] {
                if (casioMachine) { casioMachine->CameraInput(nullptr); return; }
                if (n8x0Machine) n8x0Machine->SetCameraSource(nullptr);
                else if (n900Machine) n900Machine->SetCameraSource(nullptr);
                else if (helenSoc) helenSoc->SetCameraSource(nullptr);
                else if (clieMachine) clieMachine->SetCameraSource(nullptr);
                else if (tjSoc) tjSoc->SetCameraSource(nullptr);
                else if (tungstenSoc) tungstenSoc->SetCameraSource(nullptr);
                else socPxa->SetCameraSource(nullptr);
            };
        }
        HostSerial serial;
        commandContext.serial = &serial;
        // The MX resends its IPCP request when the peer asks for an address.
        // Let the guest process the address offer before prompting that resend.
        frondModem::PppServer::Options modemPpp;
        if (deviceType == deviceTypePsionWorkaboutMx) modemPpp.ipcpStartDelayNs = 1500000000;
        SerialModem modem(modemPpp);
        commandContext.modem = &modem;
        SerialPrinter printer;
        auto* psion = psionLink ? static_cast<SocRevo*>(soc) : nullptr;
        std::function<uint32_t()> pcClock;
        if (psion) pcClock = [psion] { return frondNative::psionUnixTime(psion->Machine()); };
        SerialPrinter pcPrinter(std::move(pcClock));
        commandContext.serialPrinter = &printer;
        if (psion) commandContext.wprtPrinter = &pcPrinter;
        const auto& capabilities = deviceProfile5(deviceType)->capabilities;
        if (deviceTypeIsPalmTxBoard5(soc->GetDeviceType()) || deviceProfileIsE2Board5(soc->GetDeviceType()) ||
            deviceTypeIsPxaTreo5(soc->GetDeviceType()) || deviceTypeIsClieTg5(soc->GetDeviceType()) ||
            deviceTypeIsPxaTungsten5(soc->GetDeviceType()) || deviceTypeIsCorgi5(soc->GetDeviceType()) ||
            deviceTypeIsPoodle5(soc->GetDeviceType()) ||
            soc->GetDeviceType() == DeviceType5::deviceTypeH4350 || deviceType == deviceTypeTosa || x51v) {
            commandContext.serialUart = static_cast<SocPXA*>(soc)->GetSerialUart();
            commandContext.serialRoute = static_cast<SocPXA*>(soc)->GetSerialRoute();
        }
        commandContext.serialPort = soc->SerialHostPort();
        if (options.ipaqUart)
            commandContext.serialUart = static_cast<SocIpaq210*>(soc)->DebugUart(*options.ipaqUart == "stuart");
        const bool serialFree = !sibo || !sibo->HasThreeFax();
        if (serialFree && serialConfig.kind != HostSerial::Kind::off) {
            if ((h4350 || x51v || deviceTypeIsCorgi5(deviceType) || deviceTypeIsPoodle5(deviceType)) &&
                serialConfig.kind == HostSerial::Kind::syncManager) {
                cerr << "This serial connection takes off, pty, tcp:PORT or unix:PATH" << endl;
                return false;
            }
            if (!capabilities.serial && !options.ipaqUart && !magicCap) {
                cerr << "--serial is not available on this device" << endl;
                return false;
            }
            if (!(commandContext.serialPort
                      ? serial.Start(commandContext.serialPort, serialConfig, commandContext.serialError)
                      : serial.Start(commandContext.serialUart, serialConfig, commandContext.serialError, commandContext.serialRoute)))
                cerr << "serial: " << commandContext.serialError << endl;
            cout << "serial: " << serial.Describe() << endl;
        }
        if (serialFree && serialModem) {
            if (!capabilities.modem) {
                cerr << "--serial modem: this device has no modem" << endl;
                return false;
            }
            if (!modem.Start(commandContext.serialPort, commandContext.serialError)) {
                cerr << "--serial modem: " << commandContext.serialError << endl;
                return false;
            }
            cout << "serial: " << modem.Describe() << endl;
        }
        if (serialFree && serialPrinter) {
            auto& selected = wprtPrinter ? pcPrinter : printer;
            if (!selected.Start(commandContext.serialPort, commandContext.serialError)) {
                cerr << "--serial printer: " << commandContext.serialError << endl;
                return false;
            }
            cout << "serial: " << (wprtPrinter ? "plp-printer " : "") << selected.Describe() << endl;
        }
        // --gamepad (the machine setting) wins over the session's at start unless host serial,
        // infrared or USB is set (handled above). It plugs in without the plug-in pulse and
        // identifies on its first press, as one plugged in while the CLIÉ was off.
        if (options.gamepad && !hostHoldsConnector && soc->GamepadSupported() && *options.gamepad != soc->GamepadAttached() &&
            !soc->AttachGamepad(*options.gamepad, false))
            cerr << "game controller: the connector is in use" << endl;
        HostInfrared infrared;
        commandContext.infrared = &infrared;
        // The board's infrared port where it gives one, else the PXA's IR UART.
        auto* const infraredPort = soc->InfraredHostPort();
        auto* const infraredPxa = infraredPort ? nullptr : socPxa;
        if (infraredPhone) {
            if (!capabilities.irPhone) commandContext.infraredError = "This device has no infrared phone.";
            if (!capabilities.irPhone || !(infraredPort ? infrared.StartPhone(infraredPort,commandContext.infraredError)
                                                    : infrared.StartPhone(infraredPxa,commandContext.infraredError))) {
                cerr << "infrared: " << commandContext.infraredError << endl; return false;
            }
            cout << "infrared: " << infrared.Describe() << endl;
        } else if (infraredPrinter) {
            const bool supported = capabilities.infrared && !rita;
            if (!supported) commandContext.infraredError = "Infrared printing is unavailable on this device.";
            if (!supported || !(infraredPort ? infrared.StartPrinter(infraredPort,commandContext.infraredError,0x3f,geos)
                                                       : infrared.StartPrinter(infraredPxa,commandContext.infraredError))) {
                cerr << "infrared: " << commandContext.infraredError << endl; return false;
            }
            cout << "infrared: " << infrared.Describe() << endl;
        } else if (infraredSync) {
            if (!capabilities.infrared || deviceProfileOs5(*deviceProfile5(deviceType)) != DeviceOs5::palmOs)
                commandContext.infraredError = "This device has no IR HotSync.";
            else if (infraredPort ? infrared.StartSync(infraredPort,commandContext.infraredError)
                                  : infrared.StartSync(infraredPxa,commandContext.infraredError))
                commandContext.infraredError.clear();
            if (!infrared.SyncMode()) { cerr << "infrared: " << commandContext.infraredError << endl; return false; }
            cout << "infrared: " << infrared.Describe() << endl;
        } else if (infraredConfig.kind != HostSerial::Kind::off) {
            if ((!capabilities.infrared && !rita && !geos) ||
                !(infraredPort ? infrared.Start(infraredPort,infraredConfig,commandContext.infraredError)
                               : infrared.Start(infraredPxa,infraredConfig,commandContext.infraredError))) {
                cerr << "infrared: " << commandContext.infraredError << endl; return false;
            }
            cout << "infrared: " << infrared.Describe() << endl;
        }
        if (options.bluetooth) {
            const auto& path=*options.bluetooth;
            if (clieMachine && !clieMachine->HasBluetooth()) {
                cout << "bluetooth: unavailable" << endl;
            } else {
                if ((!capabilities.bluetooth && !rita) ||
                    (path!="off" && (!frondPosix::IsAbsolutePath(path) || path.find(char(0))!=string::npos))) {
                    cerr << "--bluetooth needs off or an absolute virtual controller Unix socket path on a device with Bluetooth" << endl;return false;
                }
                if (!soc->SetBluetooth(path=="off"?string():path,commandContext.bluetoothError)) {
                    cerr << "bluetooth: " << commandContext.bluetoothError << endl;return false;
                }
                cout << "bluetooth: " << soc->BluetoothState() << endl;
            }
        }
        UsbHostBridge usb;
        commandContext.usb = &usb;
        if (zaurusUsbProbe) {
            auto* pxa = dynamic_cast<SocPXA*>(soc);
            if (collie && options.zaurusPcLinkFiles) {
                if (const char* error = sa1110Machine->PcLinkFirmwareError()) {
                    cerr << "usb: " << error << endl;
                    return false;
                }
            }
            const bool pcLink = options.zaurusUsbNetworkProbe || options.zaurusPcLinkFiles;
            const auto filesPort = uint16_t(options.zaurusPcLinkFiles.value_or(0));
            const bool started = pcLink && collie
                ? usb.StartZaurusNetworkProbe(jornadaUsbBackend(sa1110Machine->Machine()), commandContext.usbError, filesPort)
                : pcLink ? usb.StartZaurusNetworkProbe(pxa, commandContext.usbError, filesPort)
                         : usb.StartZaurusProbe(pxa, options.zaurusUsbStorageProbe || storageWriteCheck.has_value(),
                                                commandContext.usbError);
            if (!started) {
                cerr << "usb: " << commandContext.usbError << endl;
                return false;
            }
            if (storageWriteCheck && !usb.ArmStorageWriteCheck(std::move(*storageWriteCheck))) {
                cerr << "Could not arm the Zaurus Drive write check." << endl;
                return false;
            }
        } else if (usbCable || usbConfig.kind != HostSerial::Kind::off) {
            if (!capabilities.usb) {
                cerr << "--usb is not available on this device" << endl;
                return false;
            }
            const bool network = UsbHostBridge::NetworkLink(soc);
            if (jornada && usbConfig.kind == HostSerial::Kind::syncManager) {
                cerr << "The HP Jornada's USB serial link takes pty, tcp:PORT, unix:PATH or off" << endl;
                return false;
            }
            if ((ipaq210 || x51v) && usbConfig.kind == HostSerial::Kind::syncManager) {
                cerr << "This USB connection takes --usb on, off, pty, tcp:PORT or unix:PATH" << endl;
                return false;
            }
            if (maemo && !usbCable) {
                cerr << "Maemo USB takes --usb on or off" << endl;
                return false;
            }
            if (!maemo && network != usbCable && !ipaq210 && !x51v) {
                cerr << (network ? "This USB network link takes --usb on or off"
                                 : "This USB link takes --usb off, pty, tcp:PORT, unix:PATH or sync") << endl;
                return false;
            }
            const bool started = usbDrive ? usb.StartDrive(soc, usbConfig, commandContext.usbError)
                               : n900 ? n900Machine->AttachUsbStorage(usb, commandContext.usbError)
                               : n8x0 ? n8x0Machine->AttachUsbStorage(usb, commandContext.usbError)
                               : nokia770 ? nokiaMachine->AttachUsbStorage(usb, commandContext.usbError)
                               : sa1110Machine ? usb.Start(jornadaUsbBackend(sa1110Machine->Machine()), usbConfig, commandContext.usbError)
                               : usbCable ? usb.StartCable(soc, commandContext.usbError)
                                          : usb.Start(soc, usbConfig, commandContext.usbError);
            if (!started)
                cerr << "usb: " << commandContext.usbError << endl;
            cout << "usb: " << usb.Describe() << endl;
        } else if (capabilities.usb) {
            usb.Start(soc, usbConfig, commandContext.usbError);  // off: cable as without USB
        }

        unique_ptr<DesktopControl> desktop;
        if (options.pcLinkCable) {
            std::string why;
            const bool attached = helenSoc ? (usbCable || usb.StartCable(soc, why)) : ritaSoc->SetPcLink(true, why);
            if (!attached) {
                cerr << "PC link: " << why << endl;
                return false;
            }
        }
        if (options.desktopSocket) {
            desktop = make_unique<DesktopControl>(*options.desktopSocket, !options.disableAudio,
                                                  options.saveOnDisconnect.value_or(string()));
            SDL_SetWindowTitle(window, windowTitle.c_str());
        }

        uint64_t lastSpeedDump = startedAt;
        bool waitForPreviewAudio = false;
        // Queue-only mode counts as playing while changing frames were pushed in the last
        // 100 ms (host time, usec). Silence or a constant level keeps the normal limits.
        uint64_t queueOnlySounding = audioQueueAccounting(audioQueue).nonSilent, queueOnlySoundAt = 0;
        bool queueOnlyHadSound = false;
        uint64_t lastAudioUnderruns = audioDriver.GetUnderrunCount();
        auto reportAudioUnderruns = [&]() {
            const auto underruns = audioDriver.GetUnderrunCount();
            if (underruns != lastAudioUnderruns && options.experimentalFastAudio)
                static_cast<SocPXA*>(soc)->NotifyFastAudioUnderrun();
            // Console output can block; keep it out of the audio callback.
            for (; lastAudioUnderruns < underruns; ++lastAudioUnderruns)
                cout << "audio underrun" << endl;
        };

        // Two threads from here on. This one, which made the window, owns SDL: events, the
        // renderer, the window and audio device calls. The guest thread owns the SoC and
        // runs the loop below; everything that reaches the guest, input included, happens
        // on it in the same order and at the same points as with one thread. RenderLink
        // carries SDL events to it in order and its LCD frames back.
        RenderLink link(soc->FrameQuarterTurn() ? displayConfiguration.height : displayConfiguration.width,
                        soc->FrameQuarterTurn() ? displayConfiguration.width : displayConfiguration.height,
                        geosSoc ? geosSoc->CoverWidth() : 0, geosSoc ? geosSoc->CoverHeight() : 0);
        // Clipboard access belongs on the SDL thread. Check focus again inside each call.
        auto focused = [&] {
            return SDL_GetKeyboardFocus() == window &&
                   !(SDL_GetWindowFlags(window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));
        };
        optional<frondDevice::TxClipboard> clipboard;
        const bool ceShare = options.ceClipboard && (h4350 || x51v || ipaq210);
        const size_t clipboardLimit = ceShare ? 3 * frondDevice::CeClipboard::maxUnits : 3000;
        frondDevice::HostClipboard hostClipboard;
        if ((shareText && socPxa) || ceShare) {
            hostClipboard = {
                [&] {
                    if (sdlEventHandler.InBackground()) return false;
                    bool active = false;
                    link.Call([&] { active = focused(); });
                    return active;
                },
                [&]() -> optional<string> {
                    optional<string> result;
                    link.Call([&] {
                        if (!focused()) return;
                        unique_ptr<char, decltype(&SDL_free)> text(SDL_GetClipboardText(), SDL_free);
                        if (!text || !*text || !focused()) return;
                        size_t n = 0;
                        while (n <= clipboardLimit && text.get()[n]) ++n;
                        if (n <= clipboardLimit) result.emplace(text.get(), n);
                    });
                    return result;
                },
                [&](const string& text) {
                    bool copied = false;
                    link.Call([&] { copied = focused() && SDL_SetClipboardText(text.c_str()) == 0; });
                    return copied;
                }
            };
            if (shareText) clipboard.emplace(*soc, socPxa->PalmPatches(), hostClipboard);
        }
        // Rows in a handed-over frame, for uploading a whole one again: the Zodiac's panel has 480.
        uint32_t frameRows = soc->FrameQuarterTurn() ? displayConfiguration.width : displayConfiguration.height;
        // Game controllers are opened, closed and rumbled on this thread; the guest thread asks for it.
        HostControllers hostControllers;
        sdlEventHandler.SetHostControllers(&hostControllers);
        link.beforeEvent = [&](const SDL_Event& event) {
            hostControllers.Notice(event);
            microphone.AppEventOnDeviceThread(event.type);
            camera.AppEvent(event.type);
#ifndef __ANDROID__
            if (event.type == SDL_WINDOWEVENT) {
                if (event.window.event == SDL_WINDOWEVENT_MINIMIZED || event.window.event == SDL_WINDOWEVENT_HIDDEN)
                    { microphone.AppEventOnDeviceThread(SDL_APP_WILLENTERBACKGROUND); camera.AppEvent(SDL_APP_WILLENTERBACKGROUND); }
                if (event.window.event == SDL_WINDOWEVENT_RESTORED || event.window.event == SDL_WINDOWEVENT_SHOWN)
                    microphone.AppEventOnDeviceThread(SDL_APP_DIDENTERFOREGROUND);
            }
#ifdef _WIN32
            if (event.type == SDL_MOUSEBUTTONDOWN && options.windowHidden) focusEmbeddedWindow(window);
#endif
#endif
        };
        sdlEventHandler.SetDirectCapture(false);
#ifdef __ANDROID__
        // Android uses the control socket but has no desktop shortcuts for the Zaurus.
        if (!spitz)
#endif
        if (desktop) sdlEventHandler.SetShortcutSink([&](const string& name) { desktop->event("shortcut", name); });
        // The controller map from --controller-map and the desktop's controller-map, on the guest thread like the events.
        if (const auto* profile = deviceProfile5(soc->GetDeviceType())) {
            if (options.controllerMap) sdlEventHandler.SetControllerMap(decodeControllerMap(*options.controllerMap, *profile));
            commandContext.setControllerMap = [&sdlEventHandler, profile](const string& text) {
                sdlEventHandler.SetControllerMap(decodeControllerMap(text, *profile));
                return sdlEventHandler.GetControllerMap().encode();
            };
        }
        commandContext.setAppActive = [&sdlEventHandler](bool active) { sdlEventHandler.SetAppActive(active); };
        commandContext.windowId = [&]() {
            string id;
            link.Call([&] { id = nativeWindowId(window); });
            return id;
        };
        commandContext.showWindow = [&]() { link.Call([&] { SDL_ShowWindow(window); }); };
        commandContext.windowLayout = [&]() {
            string text;
            link.Call([&] {
                int windowWidth = 0, windowHeight = 0;
                SDL_GetWindowSize(window, &windowWidth, &windowHeight);
                const auto& layout = sdlRenderer->Layout();
                if (windowWidth > 0 && windowHeight > 0)
                    text = to_string(layout.x) + " " + to_string(layout.y) + " " + to_string(layout.width) + " " +
                           to_string(layout.height) + " " + to_string(windowWidth) + " " + to_string(windowHeight);
            });
            return text;
        };
        // The rumble setting from the desktop, set on the guest thread and read by the loop that drives the controllers.
        std::atomic<bool> rumbleOff{options.disableRumble};
        commandContext.setRumble = [&rumbleOff](bool on) { rumbleOff.store(!on); };
        commandContext.stopMotor = [&] {
            if (!attention.stopMotor()) return;
            const auto& quiet = attention.Shown();
#ifdef __ANDROID__
            frondGuestAttentionChanged(quiet.ledColour, false, quiet.led);
#else
            hostControllers.StopRumble();
            link.Wake();
            if (desktop) {
                desktop->rumbleChanged(false);
                desktop->attentionChanged(quiet);
            }
#endif
        };
        // Display changes from the guest thread wait here for the SDL thread.
        mutex displayMutex;
        optional<DisplayChange> displayRequest;
        commandContext.changeDisplay = [&](const DisplayChange& change) {
            auto applied = change;
            if (hasSlider && applied.keyboard) {
                soc->SetSliderOpen(*applied.keyboard);
                if (cameraSlider) applied.keyboard = soc->SliderOpen();
            }
            if (n8x0Machine && change.keyboard) n8x0Machine->SetSlideOpen(*change.keyboard);
            if (n900Machine && change.keyboard) n900Machine->SetSlideOpen(*change.keyboard);
            {
                lock_guard<mutex> lock(displayMutex);
                if (displayRequest) displayRequest->Merge(applied);
                else displayRequest = applied;
            }
            link.Wake();
        };
        if (hasSlider) sdlEventHandler.SetSliderSink([&](bool open) {
            if (open == soc->SliderOpen()) return;
            DisplayChange change;
            change.keyboard = open;
            commandContext.changeDisplay(change);
            if (desktop) desktop->event("slider", open ? "open" : "closed");
        });
        audioDriver.SetDeviceThread([&](const function<void()>& work) { link.Call(work); });


        // SDL thread state: what it drew last, whether the app is hidden, and whether the
        // window needs drawing again (redraw) or the whole frame uploaded again (redrawAll).
        bool appBackground = false;
        DeviceKeyMask shownButtons = 0;
        DeviceStick shownStick{};
        bool shownLcd = true;
        bool redraw = false, redrawAll = false;
        Rotation shownRotation = rotation;
        // A new renderer or rotation waits while the app is in the background, as Android
        // may have no surface to draw on until it is back.
        bool rebuild = !sdlRenderer->Valid(), rendererFailed = false;
        optional<Rotation> rotationPending;
        // A new renderer starts blank; draw the last frame into it at once. Returns false
        // when SDL couldn't make one, to try again on the next wake. Its layout carries the
        // shown controls and fit, so input on the guest thread matches what it draws.
        auto newRenderer = [&](optional<Rotation> rotated) {
            sdlRenderer.reset();
            arrangeForWindow();
            // A window that turned between portrait and landscape can turn the Zodiac's panel.
            const Rotation drawn = rotationForWindow(shownRotation);
            sdlRenderer = make_unique<SdlRenderer>(window, soc, scale, displayConfiguration, drawn,
                                                   display.smooth, display.fit, options.windowBackground, controlView);
            if (!sdlRenderer->Valid()) {
                if (!rendererFailed) cerr << "failed to create renderer: " << SDL_GetError() << endl;
                rendererFailed = true;
                return false;
            }
            rendererFailed = false;
            if (rotated || drawn != drawnRotation) rotated = drawn;
            drawnRotation = drawn;
            link.PushLayout(sdlRenderer->Layout(), rotated,
                            [&sdlEventHandler, &inputFitted, view = controlView, scale, fitted] {
                                sdlEventHandler.SetView(view, scale);
                                inputFitted = fitted;
                            });
            redrawAll = true;
            return true;
        };

        // Draws what the guest thread published since the last draw. In the background the
        // draw stays pending, so the newest frame is drawn on return. A draw with no new
        // frame and nothing changed is skipped.
        auto drawPending = [&]() {
            if (appBackground || !sdlRenderer->Valid()) return;
            RenderDrawState draw;
            const bool taken = link.TakeDraw(draw);
            const auto flip = publishedFlip.load();
            if (rita && flip != drawnFlip) {
                drawnFlip = flip;
                applyFlip(flip);
                if (!fitted)
                    sdlResizeWindow(window, displayConfiguration, scale, frameRotation(shownRotation),
                                    deviceControls(deviceType, controlView), controlView);
                rebuild = !newRenderer(shownRotation);
            }
            if (draw.zaurus) {
                const auto style = draw.zaurus->folded ? ZaurusStyle::view : ZaurusStyle::clamshell;
                if (controlView.zaurus != style || spitzPortrait != draw.zaurus->portrait) {
                    controlView.zaurus = style;
                    spitzPortrait = draw.zaurus->portrait;
                    if (!fitted)
                        sdlResizeWindow(window, displayConfiguration, scale, frameRotation(shownRotation),
                                        deviceControls(deviceType, controlView), controlView);
                    rebuild = !newRenderer(shownRotation);
#ifdef __ANDROID__
                    frondGuestOrientationChanged(spitzPortrait ? 1 : 2);
#endif
                }
            }
            if (draw.deviceEmulator && controlView.deviceEmulator &&
                (draw.deviceEmulator->screenWidth != controlView.deviceEmulator->screenWidth ||
                 draw.deviceEmulator->screenHeight != controlView.deviceEmulator->screenHeight)) {
                controlView.deviceEmulator = draw.deviceEmulator;
                displayConfiguration.width = draw.deviceEmulator->screenWidth;
                displayConfiguration.height = draw.deviceEmulator->screenHeight;
                frameRows = displayConfiguration.height;
                if (!fitted)
                    sdlResizeWindow(window, displayConfiguration, scale, frameRotation(shownRotation),
                                    deviceControls(deviceType, controlView), controlView);
                rebuild = !newRenderer(shownRotation);
            }
            if (draw.nokiaGeosClosed && controlView.nokiaGeosClosed != *draw.nokiaGeosClosed) {
                controlView.nokiaGeosClosed = *draw.nokiaGeosClosed;
                displayConfiguration.width = controlView.nokiaGeosClosed ? geosSoc->CoverWidth() : 640;
                displayConfiguration.height = controlView.nokiaGeosClosed ? geosSoc->CoverHeight() : 200;
                frameRows = displayConfiguration.height;
                if (!fitted)
                    sdlResizeWindow(window, displayConfiguration, scale, frameRotation(shownRotation),
                                    deviceControls(deviceType, controlView), controlView);
                rebuild = !newRenderer(shownRotation);
            } else if (draw.fold && controlView.fold != draw.fold) {
                applyFold(*draw.fold);
                frameRows = displayConfiguration.height;
                // Each position has its own size, so a scale picked for the display is picked again.
                SDL_Rect usable{};
                if (!fitted && !options.windowScale && !options.smallWindow &&
                    SDL_GetDisplayUsableBounds(0, &usable) == 0) {
                    const auto size = deviceWindowSize(displayConfiguration, frameRotation(shownRotation),
                                                       deviceControls(deviceType, controlView), controlView);
                    scale = fittingWindowScale(size.x, size.y, usable.w, usable.h);
                }
                if (!fitted)
                    sdlResizeWindow(window, displayConfiguration, scale, frameRotation(shownRotation),
                                    deviceControls(deviceType, controlView), controlView);
                rebuild = !newRenderer(shownRotation);
#ifdef __ANDROID__
                frondGuestOrientationChanged(draw.fold->open ? 2 : 1);
#endif
            }
            if (draw.revo && controlView.revo != *draw.revo) {
                controlView.revo = *draw.revo;
                rebuild = !newRenderer(shownRotation);
            }
            if (!taken && !redraw && !redrawAll) return;
            if (!taken) {
                draw.buttons = shownButtons;
                draw.stick = shownStick;
                draw.lcdEnabled = shownLcd;
            }
            if (!draw.pixels && !draw.redraw && !redraw && !redrawAll && draw.buttons == shownButtons && draw.stick == shownStick &&
                draw.lcdEnabled == shownLcd)
                return;
            shownButtons = draw.buttons;
            shownStick = draw.stick;
            shownLcd = draw.lcdEnabled;
            if (!sdlRenderer->Valid()) return;
            if (redrawAll) {
                sdlRenderer->RepaintControls();
                draw.pixels = link.FrontFrame();
                draw.firstDirtyLine = 0;
                draw.lastDirtyLine = frameRows - 1;
            }
            redraw = redrawAll = false;
            const uint64_t renderStart = zodiacSpeed ? timestampUsec() : 0;
            sdlRenderer->Render(draw.pixels, draw.firstDirtyLine, draw.lastDirtyLine, draw.lcdEnabled,
                                draw.buttons, draw.stick);
            if (draw.pixels) inputTrace::presented();
            if (zodiacSpeed) zodiacSpeed->Drawn(draw.pixels != nullptr, timestampUsec() - renderStart);
        };

        auto guestLoop = [&]() {
            DrawGate gate;
            vector<RenderLink::Input> inputs;
            bool gamepadShown = gamepadAtStart;
            bool wasHeadless = false;
            FrondPerformance performance(mainLoop.GetTimesliceSizeUsec());
#ifdef __ANDROID__
            cout << "FrondCore scheduling: " << performance.Description() << endl;
#endif
            // Snapshots are taken on the SDL thread once it has drawn the newest frame.
            auto snapshot = [&](const char* path, bool& blank) {
                bool saved = false;
                link.Call([&] {
                    drawPending();
                    saved = sdlRenderer->SaveFramebuffer(path, blank);
                });
                return saved;
            };
            commandContext.saveScreen = [&, snapshot](const std::string& path) {
                bool blank = false;
                return snapshot(path.c_str(), blank);
            };

            // FROND_FRAME_TRACE=FILE: a line per frame handed over: host time, guest time and the host time the
            // guest's time stands for (the end of the last slice in real time), in microseconds.
            FILE* frameTrace = getenv("FROND_FRAME_TRACE") ? fopen(getenv("FROND_FRAME_TRACE"), "w") : nullptr;
            if (frameTrace) setvbuf(frameTrace, nullptr, _IOLBF, 0);
            // Hands the frame to the SDL thread; it uploads and presents it.
            ZaurusSwivel swivel(spitzSwivelled, displayConfiguration.width, displayConfiguration.height);
            const uint32_t* lastSpitzFrame = nullptr;
            optional<RevoVariant> revoShown = controlView.revo;
            bool geosLidWasOpen = geos ? geosSoc->LidOpen() : true;
            StickPacing stickPacing;
            bool foldShown = folds && soc->Fold()->open;
            auto handOff = [&](bool headless) {
                if (geos && geosSoc->LidOpen() != geosLidWasOpen) {
                    geosLidWasOpen = geosSoc->LidOpen();
                    if (desktop) desktop->event("geos-lid", geosLidWasOpen ? "open" : "closed");
                }
                if (rita) {
                    const auto flip = ritaSoc->Flip();
                    if (publishedFlip.exchange(flip) != flip && desktop)
                        desktop->event("rita-flip", flip == RitaBoard::Flip::closed ? "closed" : "open");
                }
                const auto fold = soc->Fold();
                if (fold && fold->open != foldShown) {
                    foldShown = fold->open;
                    if (desktop) desktop->event("fold", foldShown ? "open" : "closed");
                }
                if (headless) return;
                const uint64_t handoffStart = zodiacSpeed ? timestampUsec() : 0;
                const bool lcdEnabled = soc->LcdEnabled();
                uint32_t firstDirtyLine = 0, lastDirtyLine = 0;
                const uint32_t* frame = soc->GetPendingFrame(firstDirtyLine, lastDirtyLine);
                optional<ZaurusViewState> zaurus;
                // The Revo Plus can change locale on reset, and the Pro uses the OS's legends.
                optional<RevoVariant> revoArt;
                if (revo) {
                    const auto variant = revoVariant(deviceType, *static_cast<SocRevo*>(soc));
                    if (variant != revoShown) revoArt = variant;
                }
                if (zaurusClamshell) {
                    if (frame) lastSpitzFrame = frame;
                    const bool wasHolding = swivel.HoldFrame();
                    const bool wasPortrait = swivel.Portrait();
                    zaurus = swivel.Update(soc->GetTime(), frame, lcdEnabled);
                    if (swivel.HoldFrame() && swivel.Portrait() == wasPortrait) {
                        frame = nullptr;
                        soc->ResetPendingFrame();
                    } else if (wasHolding) {
                        frame = lastSpitzFrame;
                    }
                }
                DeviceKeyMask buttons = sdlEventHandler.PressedButtons();
                // The pad's Hold slide stays over while it's on.
                if (soc->GamepadHold()) buttons |= deviceKeyBit(keyIdPadHold);
                DeviceStick stick = stickPacing.Next(sdlEventHandler.Stick(), frame != nullptr, timestampUsec());
                stick.lamp = attention.Shown().ledColour;
                if ((h4350 || deviceType == deviceTypeRx5915) && attention.Shown().led) stick.lamp |= 4;
                stick.lampShown = ledColours != 0;
                if (deviceTypeIsPxaTreo5(deviceType))
                    stick.keyboardLit = static_cast<SocPXA*>(soc)->TreoKeyboardLight();
                if (deviceType == deviceTypePalmTreo600)
                    stick.keyboardLit = static_cast<SocTungstenT*>(soc)->TreoKeyboardLight();
                if (spitz) {
                    SpitzPowerState power{};
                    static_cast<SocPXA*>(soc)->GetSpitzPower(power);
                    stick.lamp = uint8_t(power.chargeLed) | (uint8_t(power.diskLed) << 1);
                }
                const bool redrawRequested = sdlEventHandler.RedrawRequested() || zaurus.has_value() || revoArt.has_value();
                if (gate.Pass(frame != nullptr, redrawRequested, buttons, lcdEnabled, stick)) {
                    link.Publish(frame, firstDirtyLine, lastDirtyLine, lcdEnabled, buttons, redrawRequested, stick, zaurus, revoArt,
                                 mde && frame ? optional(mdeSoc->Skin()) : nullopt, fold,
                                 geos && frame ? optional(!geosSoc->LidOpen()) : nullopt);
                    if (revoArt) revoShown = revoArt;
                    if (frame) inputTrace::published();
                    if (frame && frameTrace)
                        fprintf(frameTrace, "%llu %llu %llu\n", (unsigned long long)timestampUsec(),
                                (unsigned long long)(soc->GetTime() / 1000), (unsigned long long)mainLoop.VirtualTimeUsec());
                    soc->ResetPendingFrame();
                }
                if (zodiacSpeed && frame) zodiacSpeed->HandedOver(timestampUsec() - handoffStart);
            };
            // The Zodiac hands each slice's frame over when the next slice is due, a fixed time after the guest
            // drew it, so frames reach the window at the guest's pace. Handed over as soon as the emulation ends,
            // a frame comes early by however long the host had left of the slice, which changes from slice to
            // slice and makes even motion judder (Firehammer's scrolling).
            const bool handOffAtSliceEnd = zodiac != nullptr;
#ifdef __ANDROID__
            if (zaurusClamshell) frondGuestOrientationChanged(spitzSwivelled ? 1 : 2);
            if (folds) frondGuestOrientationChanged(foldShown ? 2 : 1);
            if (deviceType == deviceTypePsionNetPad) frondGuestOrientationChanged(netPadDisplay.portrait ? 1 : 2);
#endif
            while (!link.Stopped()) {
                uint64_t now = timestampUsec();
                performance.BeginWork();
                if (options.runFor && now - startedAt >= uint64_t(*options.runFor) * 1000000) {
                    auto* revoSoc = dynamic_cast<SocRevo*>(soc);
                    cout << "bounded run complete; PC=0x" << hex
                         << (soc->GetCpu() ? cpuGetRegExternal(soc->GetCpu(), 15)
                             : lindaSoc ? lindaSoc->Pc()
                             : revoSoc ? revoSoc->Machine().pc() : sa1110Machine ? sa1110Machine->Machine().pc()
                             : z22Soc ? z22Soc->Pc() : hplxSoc ? hplxSoc->Pc() : magicCapSoc ? magicCapSoc->Pc() : geosSoc ? geosSoc->Pc() : 0) << dec
                         << ", LCD=" << soc->LcdEnabled() << endl;
                    if (spitz) {
                        cout << "Spitz: " << soc->GetTime() / 1000000 << " ms guest time at "
                             << soc->CoreHz() << " Hz";
                        uint64_t blocks = 0, clocks = 0;
                        if (cpuJitExecutionCounts(soc->GetCpu(), &blocks, &clocks) && clocks)
                            cout << ", Dynarmic ran";
                        cout << endl;
                    }
                    if (revoSoc) {
                        const WindermereMachine& m = revoSoc->Machine();
                        cout << deviceProfile5(deviceType)->displayName << ": " << m.nanoseconds() / 1000000 << " ms guest time in " << (now - startedAt) / 1000
                             << " ms, " << m.cycles() << " clocks (" << m.idleCycles() << " idle), CPU at " << m.runHz()
                             << " Hz, " << m.pollSkips() << " poll skips, " << m.copySkips() << " copy skips" << endl;
                    }
                    if (tjSoc) {
                        const auto status = tjSoc->Status();
                        cout << "clie-tj: " << status.retired << " instructions, " << tjSoc->JitRetired() << " in the JIT, and "
                             << status.time.ticks * 1000 / 32768 << " ms of guest time" << endl;
                    }
                    if (zodiac) {
                        const auto status = zodiac->Status();
                        cout << "zodiac: " << status.retired - zodiacStart.retired << " instructions and "
                             << (status.time.ticks - zodiacStart.time.ticks) * 1000 / 32768 << " ms of guest time in "
                             << (now - startedAt) / 1000 << " ms" << (zodiac->Halted() ? ", stopped" : "") << endl;
                    }
                    break;
                }

                // A stopped machine ends the run like any other fatal error,
                // and nothing is saved over the session.
                if (zodiac && zodiac->Halted())
                    throw runtime_error(string(deviceProfile5(deviceType)->displayName) + ": the machine stopped: " + zodiac->StopText());
                if (tjSoc && tjSoc->Halted())
                    throw runtime_error(string(deviceProfile5(deviceType)->displayName) + ": the machine stopped: " + tjSoc->StopText());
                if (rx1950Soc && rx1950Soc->Halted())
                    throw runtime_error(string(deviceProfile5(soc->GetDeviceType())->displayName) + ": the machine stopped: " + rx1950Soc->StopText());
                if (tungstenSoc && tungstenSoc->Halted())
                    throw runtime_error(string(deviceProfile5(deviceType)->displayName) + ": the machine stopped: " + tungstenSoc->StopText());
                if (z22Soc && z22Soc->Halted())
                    throw runtime_error("Palm Z22: the machine stopped: " + z22Soc->StopText());
                if (rita && ritaSoc->Machine().hardware().fault())
                    throw runtime_error("Sony Ericsson phone stopped at an unmapped access");
                if (helenSoc && helenSoc->Halted())
                    throw runtime_error("The Nokia phone stopped at an unmapped access");
                if (magicCapSoc && magicCapSoc->Halted())
                    throw runtime_error("Magic Cap stopped at " + magicCapSoc->StopText());
                if (hplxSoc && hplxSoc->Halted())
                    throw runtime_error("HP 360LX: the machine stopped: " + hplxSoc->StopText());
                if (sa1110Machine && sa1110Machine->Halted())
                    throw runtime_error(string(deviceProfile5(deviceType)->displayName) + ": the machine stopped: " + sa1110Machine->StopText());
                // A Pro can stop after handing off to an invalid card image. Keep its card and reset controls.
                if (auto* revoSoc = dynamic_cast<SocRevo*>(soc); revoSoc && revoSoc->Halted() && !psionPro)
                    throw runtime_error(string(deviceProfile5(deviceType)->displayName) + ": the machine stopped: " + revoSoc->StopText());

                link.TakeInputs(inputs);
                for (const auto& input : inputs) {
                    if (!input.layout) {
                        if (input.event.type == SDL_AUDIODEVICEREMOVED && input.event.adevice.iscapture)
                            microphone.Removed(input.event.adevice.which);
                        traceInputEvent("take", true, input.event);
                        if (input.pointerTime) {
                            desktop->event("pointer-press", std::to_string(*input.pointerTime));
                            continue;
                        }
                        sdlEventHandler.HandleEvent(input.event);
                        continue;
                    }
                    // The SDL thread laid the window out again after a resize or rotation. A
                    // rotation applies here, with the layout made for it.
                    if (input.rotation) sdlEventHandler.SetRotation(*input.rotation);
                    sdlEventHandler.TakeResized();
                    if (input.before) input.before();
                    sdlEventHandler.SetLayout(input.windowLayout, inputFitted);
                    soc->SetFramebufferDirty();
                }
                sdlEventHandler.FollowGamepadAttach();
                sdlEventHandler.ServiceHolds();
                if (sdlEventHandler.QuitRequested()) {
                    if (!desktop) break;
                    desktop->event("close");
                    sdlEventHandler.ClearQuitRequested();
                }

                if (desktop) desktop->microphoneChanged(commandContext);
                // With a background panel, the device menu lets Palm OS finish card notifications
                // without drawing. Leaving that menu for another app still pauses every guest clock,
                // unless the IR printer has a job coming in or a link up: only the guest ends those,
                // so it runs without drawing or sound until they end.
                const bool printing = infrared.PrinterNeedsGuest();
                const bool headless = sdlEventHandler.InBackground() &&
                                      ((capabilities.backgroundPanel && desktop && desktop->PanelVisible()) || printing);
                audioDriver.SetHeadless((capabilities.backgroundPanel || printing) && sdlEventHandler.InBackground());
                // The music's clock stands with the guest's.
                {
                    const bool musicHeld = (sdlEventHandler.InBackground() && !headless) || replay.Paused();
                    musicClock.hold(musicHeld);
                    if (musicSynth) musicSynth->hold(musicHeld);
                    if (midiOut) {
                        midiOut->hold(musicHeld);
                        // Audio off stops the callback: the host clock times the music meanwhile.
                        midiOut->setReference(audioDriver.Playing() ? &musicClock : nullptr);
                        midiOut->poke();
                        if (fmBackOnPortFail && midiOut->portFailed()) {
                            zodiacMusic->SetFmMuted(false);
                            fmBackOnPortFail = false;
                        }
                    }
                }
                if (sdlEventHandler.InBackground() && !headless) {
                    commandContext.stopMotor();
                    wasHeadless = false;
                    mainLoop.PauseAt(now);
                    if (desktop && desktop->poll(commandContext)) break;
                    usleep(50000);
                    continue;
                }
                if (headless != wasHeadless) mainLoop.PauseAt(now);
                wasHeadless = headless;

                // RPC and CLI controls can enable sound after --no-sound startup.
                // Backpressure must stop all guest clocks together. Suspending just
                // the codec lets DMA and the guest stream deadlines run ahead.
                const bool waitForAudio = !headless && soc->PcmOutputEnabled() && audioDriver.GetAudioBackpressure();
                // A paused input replay holds every guest clock until replay-continue.
                const bool replayPaused = replay.Paused() || commandContext.guestHeld;

                reportAudioUnderruns();
                // SIR peers need character-sized handoffs. A full display slice can
                // consume the original stack's entire discovery receive window.
                bool lowLatencyActive = options.experimentalFastAudio && static_cast<SocPXA*>(soc)->FastAudioActive();
                if (queueOnly) {
                    const auto sounding = audioQueueAccounting(audioQueue).nonSilent;
                    if (sounding != queueOnlySounding) {
                        queueOnlySounding = sounding; queueOnlySoundAt = now; queueOnlyHadSound = true;
                    }
                    lowLatencyActive = queueOnlyHadSound && soc->PcmOutputEnabled() &&
                                       audioQueuePendingSamples(audioQueue) > 0 && now - queueOnlySoundAt < 100000;
                }
                mainLoop.SetTimesliceUsec(infrared.Active() ? 1000 :
                    lowLatencyActive ? 1000000 / 120 : 1000000 / MAIN_LOOP_FPS);

                if (!headless && lowLatencyActive) {
                    const auto pending = audioQueuePendingSamples(audioQueue);
                    if (!waitForPreviewAudio && pending > 6 * audioPeriod) waitForPreviewAudio = true;
                    if (waitForPreviewAudio && pending < 4 * audioPeriod) waitForPreviewAudio = false;
                } else waitForPreviewAudio = false;
                if (hasMicrophone && microphone.Service(soc->MicrophoneDemand())) link.Wake();
                if (hasCamera) camera.Service();
                if (frondLab::Current().serialDelayMs) frondLab::Current().nowNs = soc->GetTime();
                serial.Service();
                if (h4350 || x51v) {
                    auto* pxa = static_cast<SocPXA*>(soc);
                    const bool online = frondLab::Current().serialOnline;
                    if (h4350) pxa->SetH4350SerialCableAttached(online && serial.Connected());
                    if (x51v) {
                        auto* board = pxa->AximX51vBoard();
                        board->SetSerialCradle(online && (serial.Connected() || board->SerialActiveSyncAttached()));
                    }
                }
                modem.Service();
                printer.Service();
                pcPrinter.Service();
                usb.Service();
                infrared.Service();
                if (zaurusClamshell) swivel.Observe(soc->SpitzSwivelled(), soc->GetTime());
                inputTrace::note("cycle", true, "start");
                if (handOffAtSliceEnd) handOff(headless);
                if (zodiacSpeed) {
                    const uint64_t cycleStart = timestampUsec();
                    mainLoop.Cycle(now, waitForAudio || waitForPreviewAudio || replayPaused);
                    zodiacSpeed->Emulated(timestampUsec() - cycleStart);
                } else {
                    mainLoop.Cycle(now, waitForAudio || waitForPreviewAudio || replayPaused);
                }
                // The music's clock follows the guest audio playing: the queue notes the guest time its frames
                // reached.
                if (musicSynth || midiOut) {
                    audioQueueMark(audioQueue, soc->GetTime());
                    musicClock.noteNewest(soc->GetTime());
                }
                inputTrace::note("cycle", true, "end");
                // The insert half of a swapped slot. A card taken out meanwhile isn't there to insert.
                if (sdInsertPending || msInsertPending || sd2InsertEpoch) {
                    const uint64_t time = soc->GetTime();
                    const bool timedOut = time >= ejectedAt && time - ejectedAt >= swapInsertLimit;
                    if (sdInsertPending || msInsertPending) {
                        const bool sleeping = (socPxa || clieMachine) && soc->PowerSleeping();
                        if (!awakeAt && !sleeping) awakeAt = time;
                        const bool handled = !sdInsertPending || soc->SdRemovalHandled().value_or(true);
                        if ((awakeAt && time - *awakeAt >= swapInsertDelay && handled) || timedOut) {
                            bool inserted = false;
                            if (sdInsertPending) soc->SdInsert(), inserted = soc->SdInserted();
                            if (msInsertPending) inserted = msCtrlrInsert(memoryStick, true) || inserted;
                            sdInsertPending = msInsertPending = false;
                            if (inserted && desktop) desktop->event("card", "inserted");
                        }
                    }
                    if (sd2InsertEpoch) {
                        // A card taken out, replaced or already put in while waiting supersedes the insert.
                        if (sdCardStore(1).epoch() != *sd2InsertEpoch || soc->Sd2Inserted()) {
                            sd2InsertEpoch.reset();
                        } else {
                            if (!soc->PowerSleeping() && time >= sd2LastTime) sd2AwakeTime += time - sd2LastTime;
                            sd2LastTime = time;
                            if (sd2AwakeTime >= swapInsertDelay || timedOut) {
                                sd2InsertEpoch.reset();
                                if (soc->Sd2Insert() && desktop) desktop->event("card", "sd2-inserted");
                            }
                        }
                    }
                }
                if (frondLab::Current().serialDelayMs) frondLab::Current().nowNs = soc->GetTime();
                serial.Service();
                modem.Service();
                printer.Service();
                pcPrinter.Service();
                usb.Service();
                infrared.Service();
                for (const auto& message : usb.TakeMessages()) cout << message << endl;


                // The game controller plugged in or out (a command, a session load, a refused start):
                // the window shows it or the keyboard again.
                if (const bool attached = soc->GamepadAttached(); attached != gamepadShown) {
                    gamepadShown = attached;
                    DisplayChange change;
                    change.gamepad = attached;
                    commandContext.changeDisplay(change);
                }
                if (!handOffAtSliceEnd) handOff(headless);
                // A word from the display state, so once a slice. An unknown one (display off) keeps the last.
                if (followGuest) {
                    const unsigned orientation = soc->GuestOrientation();
                    if (orientation && orientation != guestOrientation) {
                        guestOrientation = orientation;
                        guestTurns = guestQuarterTurns(orientation, portraitTurns);
                        cout << "guest orientation: " << guestOrientationName(orientation) << endl;
#ifdef __ANDROID__
                        frondGuestOrientationChanged(int(orientation));
#endif
                    }
                }
                // The stick turns with what the player sees: the guest's turn (in the SoC) plus the host's own.
                // Every stick source arrives in window axes, so one offset covers them all.
                soc->SetStickHostTurns(followGuest ? int(commandContext.rotation) : int(sdlEventHandler.DrawnRotation()));
                // The LED and vibrate motor: the app on Android, game controllers on the desktop.
                {
                    const auto current = notifications.guest(soc->GuestAttention(), replayPaused);
                    bool changed = false;
                    const SoC::Attention& shown = attention.Update(current, timestampUsec(), changed);
#ifdef __ANDROID__
                    if (changed) frondGuestAttentionChanged(shown.ledColour, shown.vibrate, shown.led);
#else
                    const bool on = notifications.active(current.vibrate, !rumbleOff.load(), !sdlEventHandler.InBackground());
                    const bool controller = sdlEventHandler.Rumble(on, timestampUsec());
                    if (desktop) {
                        desktop->rumbleChanged(on && !controller);
                        if (changed) desktop->attentionChanged(shown);
                    }
#endif
                }
                // The Zodiac's and the rx1950's speed line goes to the log on Android, and its figures to
                // speed-state. The rx1950 reports the clock its guest got (its own clock times guest time
                // against real time) against the clock it runs at, as MainLoop's figures don't fit its Run.
                if (zodiacSpeed && zodiacSpeed->Due(now)) {
                    bool sampled = false;
                    if (zodiac) {
                        const auto status = zodiac->Status();
                        uint64_t fmSamples = 0, fmSounding = 0;
                        zodiac->FmSamples(fmSamples, fmSounding);
                        zodiacSpeed->Fm(fmSamples, fmSounding);
                        sampled = zodiacSpeed->Sample(now, status.retired, status.time.ticks, mainLoop.DroppedUsec());
                    } else {
                        auto& machine = rx1950Soc->Machine();
                        sampled = zodiacSpeed->Sample(now, machine.retired(),
                                                      uint64_t(__uint128_t(machine.nanoseconds()) * 32768 / 1000000000),
                                                      mainLoop.DroppedUsec());
                    }
                    if (sampled) {
                        commandContext.speedIps = zodiacSpeed->Ips();
                        if (rx1950Soc) {
                            commandContext.speedLimitHz = soc->FollowHz();
                            commandContext.speedIps = uint64_t(double(commandContext.speedLimitHz) * zodiacSpeed->RealTime());
                        }
                        commandContext.speedDetail = zodiacSpeed->Line();
                        commandContext.speedPending = false;
#ifdef __ANDROID__
                        cout << zodiacSpeed->Line() << endl;
#endif
                    }
                }
                if (!headless) {
                    sdlEventHandler.ClearRedrawRequested();
                    if (replay.Id() != replaySeen) {
                        replaySeen = replay.Id();
                        sdlEventHandler.ReleaseReplayKeys();
                    }
                    const uint64_t replayNow = commands::replayClockUsec(commandContext);
                    replay.Dispatch((replayNow - replayStartedAt) / 1000, *soc, snapshot,
                                    [&](KeyId key, bool down) { return sdlEventHandler.ReplayKey(key, down); });
                }

                if (now - lastSpeedDump > 1000000) {
                    const uint64_t currentIps = mainLoop.GetCurrentIps();
                    const uint64_t currentIpsMax = mainLoop.GetCurrentIpsMax();
                    lastSpeedDump = now;

                    ostringstream s;
                    s << "cp-uarm @ " << fixed << setprecision(2)
                      << static_cast<float>(currentIps) / 1000000 << " MHz, limit "
                      << static_cast<float>(currentIpsMax) / 1000000 << " MHz -> "
                      << (100 * currentIps) / currentIpsMax << "%" << endl
                      << flush;

                    if (!desktop) link.SetTitle(s.str());
                    if (options.runFor) cout << s.str();
                    if (options.runFor && zodiac) {
                        const auto status = zodiac->Status();
                        cout << "zodiac: at " << status.retired << " instructions, "
                             << status.time.ticks * 1000 / 32768 << " ms of guest time" << endl;
                    }
                }

                if (desktop) { desktop->microphoneChanged(commandContext); desktop->cameraChanged(commandContext); desktop->serialChanged(commandContext); desktop->syncChanged(commandContext); }
                if (desktop) desktop->usbChanged(commandContext);
                if (desktop) desktop->infraredChanged(commandContext);
                if (desktop) {
                    desktop->bluetoothChanged(commandContext);
                    desktop->pcLinkChanged(commandContext);
                }
                if (desktop) desktop->controllerChanged(hostControllers.Connected());
                if (desktop && (psionPro || deviceType == deviceTypePsionSeries5 ||
                                deviceType == deviceTypeOregonOsaris || deviceType == deviceTypeGeofoxOne))
                    desktop->psionKeyboardChanged(*static_cast<SocRevo*>(soc));
                if (desktop && desktop->poll(commandContext)) break;
                if (!options.runFor && !desktop && cli::Execute(&commandContext)) break;

                // The SDL thread resizes the window and sends the new layout back with the
                // rotation; input uses the old rotation until then.
                // The Revo's window is the device, which doesn't turn.
                if (revo) commandContext.rotation = Rotation::portrait_0;
                const Rotation wanted = revo ? Rotation::portrait_0 : Rotation((int(commandContext.rotation) + guestTurns) % 4);
                if (wanted != rotation) {
                    rotation = wanted;
                    link.RequestRotation(rotation);
                }

                performance.ReportWork(mainLoop.GetTimesliceSizeUsec());
                const auto delay = mainLoop.GetSuggestedDelayUsec(timestampUsec());
                if (delay > 10) link.WaitForInput(delay);
            }
            if (frameTrace) fclose(frameTrace);
        };

        // Events go straight from SDL to the guest thread through the filter.
        link.InstallFilter();
        if (desktop) link.pointerWindow = watchX11Pointer(window);

        exception_ptr guestError;
        thread guest([&] {
#ifdef __linux__
            pthread_setname_np(pthread_self(), "FrondCore");
#endif
            frondDevice::CeClipboardBridge bridge{soc->GetCpu(), hostClipboard};
            frondDevice::CeClipboardCall call{bridge.cpu, &bridge, frondDevice::CeClipboardBridge::Transfer};
            if (ceShare) frondDevice::CeClipboardCall::current = &call;
            soc->SetHostInputPending(&link.inputPending);
            try {
                guestLoop();
            } catch (...) {
                guestError = current_exception();
            }
            commandContext.stopMotor();
            frondDevice::CeClipboardCall::current = nullptr;
            soc->SetHostInputPending(nullptr);
            if (auto* machine = dynamic_cast<NokiaGeosSoc*>(soc)) machine->CancelManagedRestore();
            // A save still writing finishes here, on this thread, before the core stops.
            if (desktop) desktop->finishPendingSave(commandContext);
            link.Finish();
        });

        // The SDL thread: pumps SDL events, draws handed-over frames and serves the guest
        // thread's requests until the guest thread leaves its loop.
        exception_ptr renderError;
        try {
            bool captured = false;
            optional<DisplayChange> displayPending;
            // SDL's event pump runs the filter for desktop events and, on Android, notices
            // pause and resume (which come as semaphores, not events) and checks AAudio.
            // On Android the filter gets touches and window events without a pump, so the
            // pump runs only after a window or app event and every 100 ms. X11 events only
            // come in while SDL pumps, so the desktop pumps every 2 ms (about 1% of a core).
#ifdef __ANDROID__
            constexpr uint64_t pumpUsec = 100000;
#else
            constexpr uint64_t pumpUsec = 2000;
#endif
            uint64_t lastPump = 0;
            while (!link.Finished()) {
                const uint64_t waitUsec = appBackground ? 50000 : pumpUsec;
                const uint64_t sincePump = timestampUsec() - lastPump;
                link.Wait(sincePump >= waitUsec ? 0 : int((waitUsec - sincePump + 999) / 1000));

                bool inBackground = appBackground;
                RenderNotices notices = link.TakeNotices(inBackground);
                if (notices.pump || timestampUsec() - lastPump >= waitUsec) {
                    SDL_PumpEvents();
                    lastPump = timestampUsec();
                    // Anything SDL queued without the filter (none expected) goes over too.
                    link.DrainQueue();
                    notices |= link.TakeNotices(inBackground);
                }
                if (hasMicrophone) microphone.PumpCapture();
                hostControllers.Service(timestampUsec());
                appBackground = inBackground;
                redraw = redraw || notices.redraw;
                // Back from the background or textures lost: upload the whole newest frame.
                if (notices.foreground || notices.redrawAll) redrawAll = true;
                // A fitted window lays the device out again once per wake, after the resize
                // events so far, and a lost renderer is made again.
                if ((notices.resized && fitted) || notices.lost) rebuild = true;
                if (const auto requested = link.TakeRotation()) rotationPending = requested;
                {
                    lock_guard<mutex> lock(displayMutex);
                    if (displayRequest && displayPending) displayPending->Merge(*displayRequest);
                    else if (displayRequest) displayPending = displayRequest;
                    displayRequest.reset();
                }

                // A display change resizes a window that isn't fitted, like a rotation, and the
                // new renderer below lays the device out with the new controls.
                if (!appBackground && displayPending) {
                    display.Apply(*displayPending);
                    displayPending.reset();
                    if (deviceTypeIsClieTg5(deviceType)) {
                        controlView = deviceControlView(display.keyboard, display.jog);
                        controlView.gamepad = display.gamepad;
                        controlView.jogLandscape = display.jogLandscape;
                    }
                    if (revo || treo || treoStaged || deviceType == deviceTypePalmTreo600 || h4350 || siboDevice || mde || folds || deviceType == deviceTypeHp360lx)
                        controlView.keyboard = display.keyboard;
                    if (deviceType == deviceTypeNokiaN810 || n900) controlView.keyboard = display.keyboard;
                    if (hasSlider) setSliderView();
                    controlView.bare = !display.buttons;
                    arrangeForRotation(shownRotation);
                    const bool wasFitted = fitted;
                    fitted = display.fit != WindowFit::none;
                    sdlRenderer.reset();
                    if (fitted != wasFitted) SDL_SetWindowResizable(window, fitted ? SDL_TRUE : SDL_FALSE);
                    if (!fitted)
                        sdlResizeWindow(window, displayConfiguration, scale, frameRotation(shownRotation),
                                        deviceControls(deviceType, controlView), controlView);
                    rebuild = true;
                }

                if (!appBackground && (rotationPending || rebuild)) {
                    if (rotationPending) {
                        shownRotation = *rotationPending;
                        arrangeForRotation(shownRotation);
                        sdlRenderer.reset();
                        // A fitted window keeps its size and lays the rotated device out inside it.
                        if (!fitted)
                            sdlResizeWindow(window, displayConfiguration, scale, frameRotation(shownRotation),
                                        deviceControls(deviceType, controlView), controlView);
                    }
                    if (newRenderer(rotationPending)) {
                        rotationPending.reset();
                        rebuild = false;
                    }
                }
                if (const auto title = link.TakeTitle()) SDL_SetWindowTitle(window, title->c_str());

                const bool capture = sdlEventHandler.WantsCapture();
                if (capture != captured) {
                    SDL_CaptureMouse(capture ? SDL_TRUE : SDL_FALSE);
                    captured = capture;
                }

                drawPending();
                link.RunCall();
            }
        } catch (...) {
            renderError = current_exception();
        }
        link.Stop();
        guest.join();
        const bool ssdSaved = !sibo || sibo->Save();
        SDL_SetEventFilter(nullptr, nullptr);
        microphone.Shutdown();
        if (hasMicrophone) soc->SetMicrophoneSource(nullptr);
        if (hasCamera) camera.detach();
        soc->SetPcmCapture(string());  // closes a pcm-capture file left open
        infrared.Stop();
        modem.Stop();
        printer.Stop();
        pcPrinter.Stop();
        serial.Stop();
        if (const auto* host = usb.Host()) {
            const auto& c = host->GetCounters();
            cout << "usb: " << c.ticks << " ticks, " << c.frames << " frames, " << c.transactions << " transactions, "
                 << c.setupRetries << " SETUP retries" << endl;
        }
        usb.Stop();
        if (sdlEventHandler.InBackground()) audioDriver.Abandon();
        else audioDriver.Pause();
        reportAudioUnderruns();
        if (!options.runFor && !options.desktopSocket) cli::Stop();
        // A window still open is written out.
        if (auto* profiler = options.profile || options.profileStart ? soc->GuestProfiler() : nullptr)
            profiler->stop(false);
        // A candidate card no save adopted holds nothing the folder needs.
        sdCardReset();
        frondSdCandidate::releaseUnused();
        sdCardStore(1).reset();
        sdCardStore(2).reset();
        frondSdCandidate::releaseUnused(2);
        frondSdCandidate::releaseUnused(1);

        if (renderError) rethrow_exception(renderError);
        if (guestError) rethrow_exception(guestError);
        if (!ssdSaved) return false;
        // The last frame the guest thread published, as the one-thread loop drew it.
        if (options.framebufferOutput) drawPending();

        if (desktop && desktop->SaveFailed()) return false;

        if (options.framebufferOutput) {
            bool blank = false;
            if (!sdlRenderer->SaveFramebuffer(options.framebufferOutput->c_str(), blank)) {
                cerr << "failed to save framebuffer: " << SDL_GetError() << endl;
                return false;
            }
            if (blank) cout << "framebuffer output with the LCD off, saved a black frame" << endl;
        }

        return true;
    }

}  // namespace

#ifndef __ANDROID__
// --controller-listen: "ready", then each game controller key as it goes down, by its ControllerMap.h
// name, a line each. For the desktop's press-to-assign, which stops it; it ends by itself after 60 s.
static int listenControllers() {
    if (SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) < 0) {
        cerr << "no game controllers: " << SDL_GetError() << endl;
        return 1;
    }
    cout << "ready" << endl;
    std::map<SDL_JoystickID, PadReading> pads;
    std::map<SDL_JoystickID, PadKeyMask> held;
    const uint32_t end = SDL_GetTicks() + 60000;
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_Event event;
        if (!SDL_WaitEventTimeout(&event, 500)) continue;
        SDL_JoystickID which = -1;
        switch (event.type) {
            case SDL_CONTROLLERDEVICEADDED: SDL_GameControllerOpen(event.cdevice.which); break;
            case SDL_CONTROLLERDEVICEREMOVED:
                if (auto* controller = SDL_GameControllerFromInstanceID(event.cdevice.which)) SDL_GameControllerClose(controller);
                pads.erase(event.cdevice.which);
                held.erase(event.cdevice.which);
                break;
            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP: {
                which = event.cbutton.which;
                auto& pad = pads[which];
                if (event.cbutton.button >= padButtonCount) break;
                const uint32_t bit = uint32_t(1) << event.cbutton.button;
                pad.buttons = event.type == SDL_CONTROLLERBUTTONDOWN ? pad.buttons | bit : pad.buttons & ~bit;
                break;
            }
            case SDL_CONTROLLERAXISMOTION: {
                which = event.caxis.which;
                auto& pad = pads[which];
                const int16_t value = event.caxis.value;
                switch (event.caxis.axis) {
                    case SDL_CONTROLLER_AXIS_LEFTX: pad.leftX = value; break;
                    case SDL_CONTROLLER_AXIS_LEFTY: pad.leftY = value; break;
                    case SDL_CONTROLLER_AXIS_RIGHTX: pad.rightX = value; break;
                    case SDL_CONTROLLER_AXIS_RIGHTY: pad.rightY = value; break;
                    case SDL_CONTROLLER_AXIS_TRIGGERLEFT: pad.leftTrigger = value; break;
                    case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: pad.rightTrigger = value; break;
                    default: break;
                }
                break;
            }
            default: break;
        }
        if (which < 0 || !pads.count(which)) continue;
        const PadKeyMask now = padKeysHeld(pads[which]), pressed = now & ~held[which];
        held[which] = now;
        for (int key = 0; key < int(PadKey::count); ++key)
            if (pressed & padKeyBit(PadKey(key))) cout << padKeyId(PadKey(key)) << endl;
    }
    SDL_Quit();
    return 0;
}
#endif

namespace {
bool readWholeFile(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

// frond --zaurus-maintenance --nand FILE [--dbk FILE --output FILE]: with a DBK, writes a copy of a
// raw Zaurus NAND with Sharp's update mode copied from that same-model backup. Without one, says
// whether the NAND has update mode (exit 0) or not (exit 1).
int zaurusMaintenanceMain(const std::vector<std::string>& args) {
    std::string nandPath, dbkPath, output;
    const auto usage = [] {
        std::cerr << "Usage: frond --zaurus-maintenance --nand FILE [--dbk FILE --output FILE]" << std::endl;
        return 2;
    };
    for (size_t i = 0; i < args.size(); ++i) {
        const bool hasValue = i + 1 < args.size();
        if (args[i] == "--nand" && hasValue) nandPath = args[++i];
        else if (args[i] == "--dbk" && hasValue) dbkPath = args[++i];
        else if (args[i] == "--output" && hasValue) output = args[++i];
        else return usage();
    }
    if (nandPath.empty() || dbkPath.empty() != output.empty()) return usage();
    std::vector<uint8_t> nand, dbk;
    if (!readWholeFile(nandPath, nand)) {
        std::cerr << "Could not read the NAND image." << std::endl;
        return 1;
    }
    if (nand.size() == spitzNandDbkSize || nand.size() == spitzLargeNandDbkSize ||
        nand.size() == spitzClamshell64DbkSize || nand.size() == spitzClamshell128DbkSize) {
        std::vector<uint8_t> raw;
        if (!spitzImportDbk(nand.data(), nand.size(), raw)) {
            std::cerr << "The NAND image is not a Zaurus NAND." << std::endl;
            return 1;
        }
        nand.swap(raw);
    }
    if (dbkPath.empty()) {
        const bool has = spitzHasUpdateMode(nand.data(), nand.size());
        std::cout << (has ? "update mode: yes" : "update mode: no") << std::endl;
        return has ? 0 : 1;
    }
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::symlink_status(output, ec))) {
        std::cerr << "The output already exists: " << output << std::endl;
        return 1;
    }
    if (!readWholeFile(dbkPath, dbk)) {
        std::cerr << "Could not read the DBK." << std::endl;
        return 1;
    }
    const char* problem = nullptr;
    switch (spitzCopyMaintenance(nand, dbk.data(), dbk.size())) {
        case SpitzMaintenanceCopy::copied: break;
        case SpitzMaintenanceCopy::badNand: problem = "The NAND image is not a Zaurus NAND."; break;
        case SpitzMaintenanceCopy::badDbk: problem = "The DBK is not a Zaurus NAND backup."; break;
        case SpitzMaintenanceCopy::otherModel: problem = "The DBK is from another model."; break;
        case SpitzMaintenanceCopy::noMaintenance: problem = "The DBK has no update mode."; break;
        case SpitzMaintenanceCopy::noSpace: problem = "The NAND's boot area has no free blocks."; break;
    }
    if (problem) {
        std::cerr << problem << std::endl;
        return 1;
    }
    const std::string temp = output + ".partial";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(nand.data()), std::streamsize(nand.size()));
        if (!out.flush()) {
            std::filesystem::remove(temp, ec);
            std::cerr << "Could not write the output." << std::endl;
            return 1;
        }
    }
    std::filesystem::rename(temp, output, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        std::cerr << "Could not write the output." << std::endl;
        return 1;
    }
    return 0;
}
}  // namespace

#ifdef __ANDROID__
std::string frondChangeNokiaMmc(const std::string& folder, const std::string& image,
                              const std::optional<std::string>& keep,
                              const std::function<bool(const std::string&)>& exportOld) {
    try {
        return changeNokiaMmc(folder, image, keep, exportOld);
    } catch (const std::exception&) {
        return "Couldn't change the Nokia 9110 MMC.";
    }
}
#endif

int main(int argc, char** argv) {
    // A launcher that dies leaves stdout and stderr without a reader; the core still has to save.
#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN);
#endif
    // The card tool: make, import or export a card file without starting a machine.
    if (argc >= 2 && std::string(argv[1]) == "--card")
        return frondCardTool::cliMain(std::vector<std::string>(argv + 2, argv + argc));
    // The Zaurus CF builder: an SL-C3000 Microdrive image from a Sharp HDD1 archive.
    if (argc >= 2 && std::string(argv[1]) == "--zaurus-cf")
        return frondZaurusCf::cliMain(std::vector<std::string>(argv + 2, argv + argc));
    // A Zaurus NAND's update mode: check it, or copy it from a same-model DBK.
    if (argc >= 2 && std::string(argv[1]) == "--zaurus-maintenance")
        return zaurusMaintenanceMain(std::vector<std::string>(argv + 2, argv + argc));

    argparse::ArgumentParser program("frond-core", "0.25.0");

    program.add_description("Frond handheld emulator");

    program.add_argument("nor_or_session").help("Firmware image or saved session").required();

    program.add_argument("--wifi-security").help("Virtual Wi-Fi security (open, wep, wpa, wpa2 or mixed). WPA and WPA2 work on the iPAQ 210. Other protected modes are for driver tests.");
    program.add_argument("--mde-network").help("Device Emulator: Off, CS8900 or NE2000 network adapter");
    program.add_argument("--mde-folder").help("Device Emulator: Host folder shared as a Storage Card");
    program.add_argument("--mde-com1").help("Device Emulator: COM1 endpoint");
    program.add_argument("--mde-com2").help("Device Emulator: COM2 endpoint");
    program.add_argument("--mde-com3").help("Device Emulator: COM3 endpoint");
    program.add_argument("--mde-infrared").help("Device Emulator: Infrared endpoint");
    program.add_argument("--rapi-listen").help("Device Emulator: local RAPI endpoint (unix:PATH or tcp:PORT)");
    program.add_argument("--mde-sync").help("Device Emulator: ActiveSync on DMA or COM1");
    program.add_argument("--mde-cellular").help("Device Emulator: Cellular radio off, local or PORT:PEER");
    program.add_argument("--mde-audio-route").scan<'u', unsigned>().help("Device Emulator: audio route bits (0–7)");
    program.add_argument("--mde-storage").scan<'u', unsigned>().help("Device Emulator: WM 6.x Storage MiB for a new machine (32, 64 or 128)");
    program.add_argument("--mde-screen").help("Device Emulator: screen size (240x320, 480x640...) for a new machine with an unrecognized image and --any-firmware");
    program.add_argument("--mde-bar").help("Device Emulator: Pocket PC button bar, phone, numbered or numbered-below");
    program.add_argument("--mde-edition").help("Device Emulator: pocketpc or smartphone keys for a new machine with an unrecognized image and --any-firmware");
    program.add_argument("--nokia-language").help("Nokia Communicator language pack (.l18 or similar)").metavar("<file>");
    program.add_argument("--nokia-user").help("Nokia Communicator user disk (.u18 or similar)").metavar("<file>");
    program.add_argument("--p900-rolf").help("Sony Ericsson P-series language pack (F11 opens or closes the flip)").metavar("<file>");
    program.add_argument("--p900-cdrive").help("Sony Ericsson P-series factory C: drive").metavar("<file>");
    program.add_argument("--nand", "-n").help("NAND rom file").metavar("<nand file>");
    program.add_argument("--spitz-prom").help("8 MiB CS0 dump for SL-C3000 PROM boot or sibling font resources").metavar("<prom file>");
    program.add_argument("--zaurus-factory-reset")
        .help("Initialise the Zaurus home and factory disk folders on a cold boot where supported")
        .default_value(false).implicit_value(true);
    program.add_argument("--zaurus-update-mode")
        .help("Start a Zaurus with OK held, into Sharp's Maintenance Menu")
        .default_value(false).implicit_value(true);
    program.add_argument("--microdrive").help("Internal Microdrive disk image (Zaurus or LifeDrive)").metavar("<disk image>");
    program.add_argument("--microdrive-writable").help("Let the device write to the Microdrive image").default_value(false).implicit_value(true);

    program.add_argument("--a300-backpack").help("Attach the SL-A300 CF backpack on cold boot").default_value(false).implicit_value(true);
    program.add_argument("--cf").help("Raw image for the CompactFlash slot").metavar("<disk image>");
    program.add_argument("--psion-os").help("Series 5mx Pro OS file or netBook OS.IMG/nb_450uk.zip to copy onto CompactFlash")
        .metavar("<OS image>");
    program.add_argument("--cf-protected").help("Write-protect the CF card").default_value(false).implicit_value(true);
    program.add_argument("--tosa-jacket-cf").help("Raw CF image for the SL-6000L jacket").metavar("<disk image>");
    program.add_argument("--tosa-jacket-cf-protected").help("Write-protect the jacket CF card")
        .default_value(false).implicit_value(true);
    program.add_argument("--mmc").help("Use a legacy MMC for the Zaurus --sd image on cold boot")
        .default_value(false).implicit_value(true);

    program.add_argument("--device")
        .help("device profile name for raw firmware; detected from firmware when omitted")
        .metavar("<name>");

    program.add_argument("--run-for")
        .help("exit after this many wall-clock seconds and print execution diagnostics")
        .scan<'u', unsigned int>();

    program.add_argument("--framebuffer-output")
        .help("save the unrotated LCD framebuffer as PNG at the end of --run-for");

    program.add_argument("--headphones-in")
        .help("start with headphones plugged in on a supported device")
        .default_value(false).implicit_value(true);

    program.add_argument("--any-firmware")
        .help("with --device, run a ROM the identity checks don't recognise as that device; an rx1950 takes any CEBL.nbf and a new machine's session records it")
        .default_value(false).implicit_value(true);

    program.add_argument("--battery")
        .help("the battery: max, level N or host N (0-100), then charging or battery (not charging); max charging by default")
        .metavar("<\"max|level N|host N [charging|battery]\">")
        .default_value(string("max"))
        .action([](const string& value) {
            BatteryPower parsed;
            if (!BatteryPower::Parse(value, parsed)) throw runtime_error("--battery is max, level N or host N, then charging or battery");
            return value;
        });

    program.add_argument("--engine")
        .help("CPU engine: exact (the interpreter) or fast (the JIT where it's built in, the Zodiac's own Fast path)")
        .metavar("<exact|fast>")
        .action([](const string& value) {
            if (value != "exact" && value != "fast") throw runtime_error("--engine is exact or fast");
            return value;
        });

    program.add_argument("--geofox-keyboard")
        .help("Geofox One keyboard (uk or us, takes effect at reset)")
        .action([](const string& value) {
            if (value != "uk" && value != "us") throw runtime_error("--geofox-keyboard is uk or us");
            return value;
        });
    program.add_argument("--gps-position")
        .help("HP iPAQ rx5915: where its GPS receiver is, in degrees, or off for no satellites; kept with the machine")
        .metavar("<latitude,longitude|off>");
    program.add_argument("--rom-language")
        .help("HP iPAQ rx5915 language: original (the ROM's own) or english; a saved machine takes it from its next hard reset")
        .metavar("<original|english>")
        .action([](const string& value) {
            if (value != "original" && value != "english") throw runtime_error("--rom-language is original or english");
            return value;
        });

    program.add_argument("--psion-model")
        .help("Psion Revo Plus model: revo-plus (UK) or mako (the Diamond Mako, US); a saved machine takes it from its next reset")
        .metavar("<revo-plus|mako>")
        .action([](const string& value) {
            if (value != "revo-plus" && value != "mako") throw runtime_error("--psion-model is revo-plus or mako");
            return value;
        });

    program.add_argument("--view-turn")
        .help("what turns a device whose OS turns its screen (the Zodiac): program (upright for the running "
              "program) or window (upright for the window's shape)")
        .metavar("<program|window>")
        .default_value(string("program"))
        .action([](const string& value) {
            if (value != "program" && value != "window") throw runtime_error("--view-turn is program or window");
            return value;
        });

    program.add_argument("--fast-audio", "--experimental-fast-audio")
        .help("preview one qualified stereo stream before the firmware audio queue")
        .default_value(false).implicit_value(true);

    program.add_argument("--low-latency-queue")
        .help("use the low-latency audio queue limits without the preview, on any device")
        .default_value(false).implicit_value(true);

    program.add_argument("--newton-dock-action")
        .help("Run one Newton Dock action: install, applications, remove, backup, restore, notes, names, dates or sync");
    program.add_argument("--newton-dock-file")
        .help("Input or output path for the Newton Dock action");
    program.add_argument("--newton-dock-package")
        .help("Installed package name for a Newton 2.x Dock removal");
    program.add_argument("--newton-card")
        .help("insert a Newton card: sram:PATH, flash:PATH, flash5v:PATH (eMate) or modem");
    program.add_argument("--newton-card-slot").scan<'u', unsigned>()
        .help("Select the Newton card slot for insert, eject, reinsert or export (default 1)");
    program.add_argument("--newton-card-export").help("Save the MessagePad card to a raw image");
    program.add_argument("--newton-card-protected").help("Write protect the inserted MessagePad card")
        .default_value(false).implicit_value(true);
    program.add_argument("--newton-card-eject").help("Eject the MessagePad card saved in the session")
        .default_value(false).implicit_value(true);
    program.add_argument("--newton-card-reinsert").help("Reinsert the previously ejected card saved in the session")
        .default_value(false).implicit_value(true);
    program.add_argument("--newton-backup-battery").scan<'u', unsigned>()
        .help("Set the MessagePad backup battery level (0–100, full by default)");
    program.add_argument("--newton-save")
        .help("save the Original MessagePad as a .frond session when the run ends");
    program.add_argument("--newton-reset")
        .help("reset the Original MessagePad at startup (soft, or hard to erase)");
    program.add_argument("--input-replay")
        .help("replay timestamped pen/key events and snapshots from a text file");

    program.add_argument("--emulated-time")
        .help("give every guest second the full --mips, however slow the host, and time input replays in guest time")
        .default_value(false).implicit_value(true);

    program.add_argument("--no-host-wait")
        .help("with --emulated-time, run guest time as fast as the host can").default_value(false).implicit_value(true);
    program.add_argument("--guest-channel")
        .help("let guest programs send markers and log lines and register their code (HP 360LX)")
        .default_value(false).implicit_value(true);
    program.add_argument("--profile").help("where the guest profiler writes its windows (HP 360LX)").metavar("<path prefix>");
    program.add_argument("--profile-start")
        .help("open or arm a profile window at start, with the profile-start command's options").metavar("<options>");

    program.add_argument("--sd", "-s").help("SD card file").metavar("<SD card file>");
    program.add_argument("--pc-card").help("Raw ATA image for the Series 7 PC Card slot").metavar("<disk image>");

    program.add_argument("--ram-size")
        .help("Memory size in MiB (1 or 2 for MessagePad 120)")
        .metavar("<size>")
        .scan<'u', unsigned int>();
    ;

    program.add_argument("--ram-kib")
        .help("RAM for a new SIBO machine in KiB (256, 512, 1024 or 2048)")
        .metavar("<size>")
        .scan<'u', unsigned int>();

    program.add_argument("--netpad-panel")
        .help("panel for a new netPad machine")
        .action([](const string& value) {
            if (value != "reflective" && value != "transflective")
                throw invalid_argument("Use reflective or transflective for the netPad panel.");
            return value;
        });

    program.add_argument("--netpad-orientation")
        .help("orientation for a new netPad machine")
        .action([](const string& value) {
            if (value != "landscape" && value != "portrait")
                throw invalid_argument("Use landscape or portrait for the netPad orientation.");
            return value;
        });

    program.add_argument("--audio-period")
        .help("host audio period in frames (64..8192); default 512")
        .metavar("<frames>")
        .scan<'u', unsigned int>()
        .default_value(512u);

    program.add_argument("--controller-map")
        .help("game controller buttons for the device's buttons, as KEY:BUTTON,... (SDL button names), or none")
        .metavar("<map>");

    program.add_argument("--controller-listen")
        .help("print each game controller button as it is pressed, for 60 s, and exit")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--no-rumble")
        .help("Zodiac: no rumble on game controllers or in the window")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--direct-stick")
        .help("Zodiac, Fast engine only: the ROM takes each stick sample as it is, without its filter")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--no-host-gpu-3d")
        .help("Dell Axim X51v, Fast engine only: OpenGL ES through the guest's own driver instead of the host GPU")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--ce-clipboard")
        .help("allow h4350, X51v and iPAQ 210 guest apps to exchange clipboard text while focused")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--clipboard")
        .help("share text with the stock Palm T|X while focused")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--no-sound", "-q")
        .help("start with audio off")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--gdb")
        .help("wait for ARM/Thumb or SH-3 GDB on 127.0.0.1 (port 1..65535)")
        .metavar("<port>")
        .scan<'u', unsigned int>();

    program.add_argument("--fault-history")
        .help("HP 360LX: write the last instructions when the guest takes one of these faults, such as address,illegal")
        .metavar("<faults>");

    program.add_argument("--fault-history-file")
        .help("file for --fault-history; default: the terminal")
        .metavar("<file>");

    program.add_argument("--mips")
        .help("fixed core clock in MHz; default: the device's own clock (Original)")
        .metavar("<mhz>")
        .scan<'u', unsigned int>();

    program.add_argument("--speed")
        .help("original (the device's own clock), 1.5x, 2x, 3x, 4x or 8x that clock (Faster), or uncapped")
        .metavar("<speed>");

    program.add_argument("--small-window")
        .help("use a 1x window (alias for --window-scale 1)")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--window-scale")
        .help("window scale, 1 to 8; default: largest up to 2 that fits")
        .action([](const string& value) {
            float scale;
            if (!parseWindowScale(value, scale)) throw runtime_error("invalid window scale: " + value);
            return scale;
        });
    program.add_argument("--window-fit")
        .help("fit the device to a resizable window: fit, whole, fill or fixed:SCALE")
        .action([](const string& value) {
            WindowFitArgument argument;
            if (!parseWindowFit(value, argument.fit, &argument.fixedScale)) throw runtime_error("invalid window fit: " + value);
            return argument;
        });
    program.add_argument("--window-background")
        .help("colour around a fitted device as RRGGBB; default: 000000")
        .action([](const string& value) {
            uint32_t colour;
            if (!parseWindowColour(value, colour)) throw runtime_error("invalid window background: " + value);
            return colour;
        });
    program.add_argument("--window-hidden")
        .help("start with the window unmapped, for the desktop app to embed; window-show shows it")
        .default_value(false).implicit_value(true);
    program.add_argument("--smooth-lcd")
        .help("smooth LCD scaling instead of sharp nearest-neighbour pixels")
        .default_value(false).implicit_value(true);

    program.add_argument("--hide-keyboard")
        .help("hide the device keyboard panel or close the Tungsten slider")
        .default_value(false).implicit_value(true);
    program.add_argument("--slider")
        .help("Tungsten T, T2, T3 or Zire 71 slider: open or closed; default: the session's position")
        .action([](const string& value) {
            if (value != "open" && value != "closed") throw runtime_error("invalid --slider: " + value);
            return value == "open";
        });
    program.add_argument("--fold")
        .help("start a machine that folds shut open or closed; default: the session's position")
        .action([](const string& value) {
            if (value != "open" && value != "closed") throw runtime_error("invalid --fold: " + value);
            return value == "open";
        });
    program.add_argument("--hide-buttons")
        .help("start without the device's button bar art and keys")
        .default_value(false).implicit_value(true);
    program.add_argument("--gamepad")
        .help("CLIÉ game controller on the TG50 at start, on or off, over the session's; default: the session's")
        .action([](const string& value) {
            if (value != "on" && value != "off") throw runtime_error("invalid --gamepad: " + value);
            return value == "on";
        });
    program.add_argument("--hide-jog-controls")
        .help("hide the TG50 jog controls; same as --jog-controls hidden")
        .default_value(false).implicit_value(true);
    program.add_argument("--jog-controls")
        .help("TG50 jog controls: hidden, screen (left of the LCD) or keyboard (left of the keyboard); default: screen")
        .action([](const string& value) {
            JogPlacement placement;
            if (!parseJogPlacement(value, placement)) throw runtime_error("invalid jog controls: " + value);
            return placement;
        });
    program.add_argument("--jog-controls-landscape")
        .help("TG50 jog controls in landscape with the game controller: hidden, beside (left of the left grip), "
              "under or over (the screen, turned on their side); default: beside")
        .action([](const string& value) {
            JogLandscape placement;
            if (!parseJogLandscape(value, placement)) throw runtime_error("invalid landscape jog controls: " + value);
            return placement;
        });

    program.add_argument("--display")
        .help(
            "display mode (if supported); valid are 160x160, 160x240, 240x240, 240x320, "
            "320x320, 320x480, 480x480, 480x720")
        .metavar("<resolution>")
        .action([](const string& value) {
            if (value == "640x200") return DisplayMode::mode_640x200;
            if (value == "640x320") return DisplayMode::mode_640x320;
            if (value == "640x480") return DisplayMode::mode_640x480;
            if (value == "336x240") return DisplayMode::mode_336x240;
            if (value == "160x160") return DisplayMode::mode_160x160;
            if (value == "160x220") return DisplayMode::mode_160x220;
            if (value == "240x240") return DisplayMode::mode_240x240;
            if (value == "240x320") return DisplayMode::mode_240x320;
            if (value == "320x320") return DisplayMode::mode_320x320;
            if (value == "320x480") return DisplayMode::mode_320x480;
            if (value == "480x480") return DisplayMode::mode_480x480;
            if (value == "480x720") return DisplayMode::mode_480x720;

            throw runtime_error("invalid display mode");
        });

    program.add_argument("--desktop-socket").help("private desktop control socket");
    program.add_argument("--pc-link-cable").help("attach the P-series or Nokia Communicator PC link cable")
        .default_value(false).implicit_value(true);

    program.add_argument("--test-palm-wifi")
        .help("enable test-only Palm Wi-Fi Card commands on the desktop socket")
        .default_value(false).implicit_value(true);

    program.add_argument("--save-on-disconnect")
        .help("save the session here if the desktop's control socket goes without a quit")
        .metavar("<session file>");

    program.add_argument("--work-folder")
        .help("run a session from elsewhere in this empty machine folder; its cards are copied there")
        .metavar("<folder>");

    program.add_argument("--prepare-n900")
        .help("make a Nokia N900 machine from prepared onenand.bin, OTP and eMMC files")
        .metavar("<new machine folder>");

    program.add_argument("--card-swap")
        .help("the machine folder's card files may have changed since the save; a changed slot resumes as a hot swap")
        .default_value(false).implicit_value(true);
    program.add_argument("--card-identity")
        .help("with --card-swap, the identity of a card put in, as 64 hex digits")
        .metavar("<hex>");
    program.add_argument("--card-protected")
        .help("with --card-swap, a card put in is write protected")
        .default_value(false).implicit_value(true);

    program.add_argument("--sd2-card-identity")
        .help("with --card-swap, the identity of the card put in the second SD slot, as 64 hex digits")
        .metavar("<hex>");
    program.add_argument("--sd2-card-protected")
        .help("with --sd2-card-identity, the card put in the second SD slot is write protected")
        .default_value(false).implicit_value(true);

    program.add_argument("--serial")
        .help("connect the serial port to a host PTY (pty), a TCP listener on 127.0.0.1 "
              "(tcp:PORT), a Unix socket (unix:PATH, in a 0700 folder you own), one client at a time, or the "
              "built-in sync manager (sync), the Hayes modem (modem), or a printer on a Psion "
              "(printer for raw serial, plp-printer for Printer via PC). "
              "Nokia GEOS Communicators and the Original MessagePad accept a POSIX tty (host:PATH). "
              "The Original MessagePad also takes LocalTalk over UDP (localtalk[:IPv4]). Default off")
        .metavar("<off|pty|tcp:PORT|unix:PATH|host:PATH|localtalk[:IPv4]|sync|modem|printer|plp-printer>");

    program.add_argument("--ipaq-uart")
        .help("select an internal iPAQ 210 UART for a developer --serial endpoint")
        .metavar("<btuart|stuart>");

    program.add_argument("--3link-rom")
        .help("mount a 128 KiB accessory ROM in the SIBO 3-Link for this run")
        .metavar("<image>");

    program.add_argument("--3fax-rom")
        .help("Attach a Psion 3Fax firmware image to the SIBO port.");
    program.add_argument("--acorn-spell")
        .help("install the original Pocket Book's Acorn Spell image in SSD slot A")
        .metavar("<image>");

    program.add_argument("--workabout-serial")
        .help("Workabout serial device: dock (guest C), a (guest A), b (second expansion UART, guest D on MX), "
              "or laser (original Workabout integrated scanner with dock serial). Default dock on Workabout and a on MX")
        .metavar("<dock|a|b|laser>");

    program.add_argument("--workabout-nicd")
        .help("fit a rechargeable NiCd pack in the Workabout")
        .default_value(false).implicit_value(true);

    program.add_argument("--siena-language")
        .help("Siena locale held in the ROM, read at boot: uk (default), us, swedish or spanish")
        .metavar("<uk|us|swedish|spanish>");

    program.add_argument("--bluetooth")
        .help("connect the virtual Bluetooth radio to a local H4 controller Unix socket; default off")
        .metavar("<off|/controller/socket>");

    program.add_argument("--music-hooks")
        .help("Zodiac: catch the games' MIDI music calls and print them on stderr; default off")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--music-soundfont")
        .help("Zodiac: play the games' MIDI music through this SoundFont 2 file (turns the music hooks on)")
        .metavar("<file.sf2>");

    program.add_argument("--music-midi-out")
        .help("Zodiac: send the games' MIDI music to this MIDI output port: its number or part of its name from "
              "--music-midi-ports, or virtual for a port of Frond's own (turns the music hooks on)")
        .metavar("<port|virtual>");

    program.add_argument("--music-midi-ports")
        .help("list the MIDI output ports and exit")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--irda")
        .help("connect infrared SIR bytes to a host PTY, loopback TCP listener or Unix socket, phone for the core's "
              "mobile phone, printer for its IrDA printer or sync for a PC running the Sync Manager (IR HotSync); "
              "exclusive with keyboard; default off. Original MessagePad routes Sharp ASK bytes to a PTY, local "
              "TCP listener or Unix socket.")
        .metavar("<off|pty|tcp:PORT|unix:PATH|phone|printer|sync>");

    program.add_argument("--usb")
        .help("connect the TX USB HotSync port to a host PTY (pty) or a TCP listener on 127.0.0.1 "
              "(tcp:PORT, one client at a time) through a built-in USB host; on plugs in an iPAQ's USB network link. "
              "The iPAQ 210 USB serial mode also takes pty, tcp:PORT or unix:PATH. drive: serves the disks of a Tungsten T5 "
              "or LifeDrive in drive mode to an NBD client at tcp:PORT or unix:PATH, one export per disk. Default off.")
        .metavar("<off|on|pty|tcp:PORT|unix:PATH|sync|drive:tcp:PORT|drive:unix:PATH>");

    program.add_argument("--zaurus-usb-probe")
        .help("attach a virtual USB host and log standard enumeration on the Zaurus")
        .default_value(false).implicit_value(true);

    program.add_argument("--zaurus-usb-storage-probe")
        .help("read Zaurus Drive capacity and its first sector through the Zaurus USB connection")
        .default_value(false).implicit_value(true);

    program.add_argument("--zaurus-usb-storage-write-check")
        .help("compare, replace and read back one sector through Zaurus Drive on disposable media")
        .metavar("<LBA> <expected sector> <replacement sector>").nargs(3);

    program.add_argument("--zaurus-pc-link-files")
        .help("forward a local TCP port to the Sharp PC Link file server over USB")
        .metavar("<port>").scan<'u', unsigned>();

    program.add_argument("--nokia-mmc-change")
        .help("change the MMC in a stopped Nokia 9110 machine using a raw image, or empty to remove it");
    program.add_argument("--nokia-mmc-keep")
        .help("new folder for the outgoing Nokia MMC image");
    program.add_argument("--nokia-csd")
        .help("enable the Nokia 9110 or 9110i circuit-switched data modem")
        .default_value(false).implicit_value(true);
    program.add_argument("--nokia-fax-output")
        .help("save Nokia fax pages as TIFF files in an absolute folder")
        .metavar("<folder>");
    program.add_argument("--nokia-fax-input")
        .help("offer the stock Nokia fax modem one local raw Group 3 page")
        .metavar("<file>");
    program.add_argument("--nokia-terminal")
        .help("route calls to this exact number to a local raw Terminal listener and all other numbers to PPP")
        .metavar("<number> <tcp:PORT|unix:PATH>").nargs(2);
    program.add_argument("--nokia-phone-peer")
        .help("connect Nokia 9110 calls and SMS to a test phone or a localhost peer")
        .metavar("<test|local-port:peer-port>");
    program.add_argument("--pccom-list-drives")
        .help("list the stock Nokia 9110 or 9110i drives over the virtual cable")
        .default_value(false).implicit_value(true);
    program.add_argument("--pccom-list")
        .help("list a Nokia 9110 or 9110i DOS path or wildcard over the virtual cable")
        .metavar("<path>");
    program.add_argument("--pccom-get")
        .help("download one Nokia 9110 or 9110i DOS file to a new host file")
        .metavar("<path> <output>").nargs(2);
    program.add_argument("--pccom-file")
        .help("stage one file for Nokia 9110 cable installation. Repeat to stage more files")
        .metavar("<file>").append();
    program.add_argument("--pccom-ir")
        .help("offer --pccom-file staging to Nokia 9000 and 9000i File transfer over infrared")
        .default_value(false).implicit_value(true);
    program.add_argument("--pccom-backup")
        .help("save one completed Nokia 9110 cable backup to a new ZIP file")
        .metavar("<zip>");
    program.add_argument("--pccom-contacts")
        .help("save a stock Nokia Communicator cable Contacts export to a new text file")
        .metavar("<file>");
    program.add_argument("--pccom-restore")
        .help("offer one Frond Nokia 9110 backup ZIP to the stock cable restore app")
        .metavar("<zip>");

    program.add_argument("--zaurus-usb-network-probe")
        .help("attach a virtual desktop to the Zaurus stock PC Link USB TCP/IP mode")
        .default_value(false).implicit_value(true);

    program.add_argument("--sync-network").help("route Network HotSync to the built-in sync manager").default_value(false).implicit_value(true);
    program.add_argument("--sync-folder")
        .help("the sync manager's folder of profiles and backups; default the user's data folder")
        .metavar("<folder>");
    program.add_argument("--sync-profile").help("sync with this profile instead of the handheld's assigned one").metavar("<name>");
    program.add_argument("--sync-machine").help("this machine's key in the sync manager, to remember its profile").metavar("<key>");
    program.add_argument("--messaging-folder").help("Frond Messaging Centre storage").metavar("<folder>");
    program.add_argument("--messaging-machine").help("Frond Messaging Centre session identity").metavar("<id>");
    program.add_argument("--sync-user").help("the user name a new handheld gets on its first HotSync").metavar("<name>");

    program.add_argument("--script").help("execute script on startup").metavar("<script file>");

#ifndef __ANDROID__
    // Before parsing, which wants a session.
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) != "--music-midi-ports") continue;
        std::vector<std::string> ports;
        std::string error;
        if (!zodiacMidiPorts(ports, error)) {
            cerr << "no MIDI: " << error << endl;
            return 1;
        }
        if (ports.empty()) cout << "no MIDI output ports" << endl;
        for (size_t p = 0; p < ports.size(); ++p) cout << p << ": " << ports[p] << endl;
        return 0;
    }
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--controller-listen") return listenControllers();
#endif

    try {
        program.parse_args(argc, argv);
    } catch (const invalid_argument& e) {
        cerr << "invalid argument" << endl << endl;
        cerr << program;

        exit(1);
    } catch (const runtime_error& e) {
        cerr << e.what() << endl << endl;
        cerr << program;

        exit(1);
    }

    const auto pcCard = program.present("--pc-card");
    if (pcCard && program.present("--sd")) {
        cerr << "Choose either --sd or --pc-card" << endl;
        return 1;
    }
    Options options = {.norOrSession = program.get("nor_or_session"),
                       .p900Rolf = program.present("--p900-rolf"),
                       .p900CDrive = program.present("--p900-cdrive"),
                       .nokiaLanguage = program.present("--nokia-language"),
                       .nokiaUser = program.present("--nokia-user"),
                       .nand = program.present("--nand"),
                       .sd = pcCard ? pcCard : program.present("--sd"),
                       .pcCard = bool(pcCard),
                       .gdbPort = program.present<unsigned int>("--gdb"),
                       .faultHistory = program.present("--fault-history"),
                       .faultHistoryFile = program.present("--fault-history-file"),
                       .mips = program.present<unsigned int>("--mips"),
                       .speed = program.present("--speed"),
                       .disableAudio = program.get<bool>("--no-sound"),
                       .clipboard = program.get<bool>("--clipboard"),
                       .ceClipboard = program.get<bool>("--ce-clipboard"),
                       .audioPeriod = program.get<unsigned int>("--audio-period"),
                       .script = program.present("--script"),
                       .ramSize = program.present<unsigned int>("--ram-size"),
                       .ramKib = program.present<unsigned int>("--ram-kib"),
                       .netPadPanel = program.present("--netpad-panel"),
                       .netPadOrientation = program.present("--netpad-orientation"),
                       .smallWindow = program.get<bool>("--small-window"),
                       .windowScale = program.present<float>("--window-scale"),
                       .smoothLcd = program.get<bool>("--smooth-lcd"),
                       .hideKeyboard = program.get<bool>("--hide-keyboard"),
                       .sliderOpen = program.present<bool>("--slider"),
                       .foldOpen = program.present<bool>("--fold"),
                       .hideButtons = program.get<bool>("--hide-buttons"),
                       .gamepad = program.present<bool>("--gamepad"),
                       .hideJogControls = program.get<bool>("--hide-jog-controls"),
                       .jogPlacement = program.present<JogPlacement>("--jog-controls"),
                       .jogLandscape = program.present<JogLandscape>("--jog-controls-landscape"),
                       .windowFit = program.present<WindowFitArgument>("--window-fit").value_or(WindowFitArgument{}).fit,
                       .windowFixedScale = program.present<WindowFitArgument>("--window-fit").value_or(WindowFitArgument{}).fixedScale,
                       .windowHidden = program.get<bool>("--window-hidden"),
                       .windowBackground = program.present<uint32_t>("--window-background").value_or(0),
                       .displayMode = program.present<DisplayMode>("--display"),
                       .device = program.present("--device"),
                       .experimentalFastAudio = program.get<bool>("--fast-audio"),
                       .lowLatencyQueue = program.get<bool>("--low-latency-queue"),
                       .runFor = program.present<unsigned int>("--run-for"),
                       .framebufferOutput = program.present("--framebuffer-output"),
                       .inputReplay = program.present("--input-replay"),
                       .newtonSave = program.present("--newton-save"),
                       .newtonReset = program.present("--newton-reset"),
                       .newtonDockAction = program.present("--newton-dock-action"),
                       .newtonDockFile = program.present("--newton-dock-file"),
                       .newtonDockPackage = program.present("--newton-dock-package"),
                       .newtonCard = program.present("--newton-card"),
                       .newtonCardExport = program.present("--newton-card-export"),
                       .newtonCardSlot = program.present<unsigned>("--newton-card-slot"),
                       .newtonBackupBattery = program.present<unsigned>("--newton-backup-battery"),
                       .newtonCardProtected = program.get<bool>("--newton-card-protected"),
                       .newtonCardEject = program.get<bool>("--newton-card-eject"),
                       .newtonCardReinsert = program.get<bool>("--newton-card-reinsert"),
                       .emulatedTime = program.get<bool>("--emulated-time"),
                       .noHostWait = program.get<bool>("--no-host-wait"),
                       .guestChannel = program.get<bool>("--guest-channel"),
                       .profile = program.present("--profile"),
                       .profileStart = program.present("--profile-start"),
                       .desktopSocket = program.present("--desktop-socket"),
                       .pcLinkCable = program.get<bool>("--pc-link-cable"),
                       .testPalmWifi = program.get<bool>("--test-palm-wifi"),
                       .saveOnDisconnect = program.present("--save-on-disconnect"),
                       .workFolder = program.present("--work-folder"),
                       .prepareN900 = program.present("--prepare-n900"),
                       .serial = program.present("--serial"),
                       .ipaqUart = program.present("--ipaq-uart"),
                       .acornSpell = program.present("--acorn-spell"),
                       .threeLinkRom = program.present("--3link-rom"),
                       .threeFaxRom = program.present("--3fax-rom"),
                       .workaboutSerial = program.present("--workabout-serial"),
                       .workaboutNicd = program.get<bool>("--workabout-nicd"),
                       .sienaLanguage = program.present("--siena-language"),
                       .infrared = program.present("--irda"),
                       .usb = program.present("--usb"),
                       .zaurusUsbProbe = program.get<bool>("--zaurus-usb-probe"),
                       .zaurusUsbStorageProbe = program.get<bool>("--zaurus-usb-storage-probe"),
                       .zaurusUsbNetworkProbe = program.get<bool>("--zaurus-usb-network-probe"),
                       .zaurusUsbWriteCheck = program.present<vector<string>>("--zaurus-usb-storage-write-check"),
                       .zaurusPcLinkFiles = program.present<unsigned>("--zaurus-pc-link-files"),
                       .pcComFiles = program.present<vector<string>>("--pccom-file"),
                       .pcComInfrared = program.get<bool>("--pccom-ir"),
                       .pcComBackup = program.present("--pccom-backup"),
                       .pcComRestore = program.present("--pccom-restore"),
                       .pcComContacts = program.present("--pccom-contacts"),
                       .pcComListDrives = program.get<bool>("--pccom-list-drives"),
                       .pcComList = program.present("--pccom-list"),
                       .pcComGet = program.present<vector<string>>("--pccom-get"),
                       .nokiaCsd = program.get<bool>("--nokia-csd"),
                       .nokiaFaxOutput = program.present("--nokia-fax-output"),
                       .nokiaFaxInput = program.present("--nokia-fax-input"),
                       .nokiaTerminal = program.present<vector<string>>("--nokia-terminal"),
                       .nokiaMmcChange = program.present("--nokia-mmc-change"),
                       .nokiaMmcKeep = program.present("--nokia-mmc-keep"),
                       .nokiaPhonePeer = program.present("--nokia-phone-peer"),
                       .syncNetwork = program.get<bool>("--sync-network"),
                       .syncFolder = program.present("--sync-folder"),
                       .syncProfile = program.present("--sync-profile"),
                       .syncMachine = program.present("--sync-machine"),
                       .syncUser = program.present("--sync-user"),
                       .bluetooth = program.present("--bluetooth"),
                       .messagingFolder = program.present("--messaging-folder"),
                       .messagingMachine = program.present("--messaging-machine"),
                       .rapiListen = program.present("--rapi-listen"),
                       .wifiSecurity = program.present("--wifi-security"),
                       .mdeNetwork = program.present("--mde-network"),
                       .mdeFolder = program.present("--mde-folder"),
                       .mdeCom1 = program.present("--mde-com1"),
                       .mdeCom2 = program.present("--mde-com2"),
                       .mdeCom3 = program.present("--mde-com3"),
                       .mdeInfrared = program.present("--mde-infrared"),
                       .mdeSync = program.present("--mde-sync"),
                       .mdeCellular = program.present("--mde-cellular"),
                       .mdeAudioRoute = program.present<unsigned>("--mde-audio-route"),
                       .mdeStorage = program.present<unsigned>("--mde-storage"),
                       .mdeScreen = program.present("--mde-screen"),
                       .mdeEdition = program.present("--mde-edition"),
                       .mdeBar = program.present("--mde-bar"),
                       .musicHooks = program.get<bool>("--music-hooks"),
                       .musicSoundFont = program.present("--music-soundfont"),
                       .musicMidiOut = program.present("--music-midi-out"),
                       .cardSwap = program.get<bool>("--card-swap"),
                       .cardIdentity = program.present("--card-identity"),
                       .cardProtected = program.get<bool>("--card-protected"),
                       .sd2CardIdentity = program.present("--sd2-card-identity"),
                       .sd2CardProtected = program.get<bool>("--sd2-card-protected"),
                       .engine = program.present("--engine"),
                       .geofoxKeyboard = program.present("--geofox-keyboard"),
                       .psionModel = program.present("--psion-model"),
                       .romLanguage = program.present("--rom-language"),
                       .gpsPosition = program.present("--gps-position"),
                       .spitzProm = program.present("--spitz-prom"),
                       .microdrive = program.present("--microdrive"),
                       .microdriveWritable = program.get<bool>("--microdrive-writable"),
                       .compactFlash = program.present("--cf"),
                       .psionOs = program.present("--psion-os"),
                       .compactFlashProtected = program.get<bool>("--cf-protected"),
                       .tosaJacketCf = program.present("--tosa-jacket-cf"),
                       .tosaJacketCfProtected = program.get<bool>("--tosa-jacket-cf-protected"),
                       .a300Backpack = program.get<bool>("--a300-backpack"),
                       .spitzMmc = program.get<bool>("--mmc"),
                       .spitzFactoryReset = program.get<bool>("--zaurus-factory-reset"),
                       .spitzUpdateMode = program.get<bool>("--zaurus-update-mode"),
                       .viewFollowsWindow = program.get("--view-turn") == "window",
                       .disableRumble = program.get<bool>("--no-rumble"),
                       .directStick = program.get<bool>("--direct-stick"),
                       .noHostGpu3d = program.get<bool>("--no-host-gpu-3d"),
                       .controllerMap = program.present("--controller-map"),
                       .headphonesIn = program.get<bool>("--headphones-in"),
                       .anyFirmware = program.get<bool>("--any-firmware")};
    BatteryPower::Parse(program.get("--battery"), options.battery);

    logEnable();

    try {
        if (!run(options)) return 1;
    } catch (const std::exception& error) {
        cerr << error.what() << endl;
        return 1;
    }

    return 0;
}
