#ifndef FROND_DEVICE_PROFILE5_H
#define FROND_DEVICE_PROFILE5_H

#include "newton_card.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include "sync/Sha256.h"
#include "device_type5.h"
#include "jornada720_image.h"
#include "jornada820_image.h"
#include "zaurus_collie_image.h"
#include "LegacyCardGeometry.h"
#include "lifedrive_import.h"
#include "tungsten_t5_import.h"
#include "treo680_import.h"
#include "treo700p_import.h"
#include "upstream_68k_rom.h"

// These values are stored in existing sessions.
enum class DisplayMode {
    mode_160x160 = 1, mode_160x220 = 2, mode_240x240 = 3, mode_240x320 = 4,
    mode_320x320 = 5, mode_320x480 = 6, mode_480x480 = 7, mode_480x720 = 8, mode_560x160 = 9,
    mode_480x320 = 10, mode_480x640 = 11, mode_480x160 = 12, mode_640x240 = 13, mode_320x200 = 14, mode_640x320 = 15,
    mode_240x160 = 16, mode_240x100 = 17, mode_240x80 = 18, mode_176x220 = 19, mode_320x240 = 20,
    mode_240x400 = 21, mode_480x800 = 22, mode_800x480 = 23, mode_480x854 = 24, mode_640x480 = 25, mode_208x320 = 26, mode_336x240 = 27, mode_640x200 = 28, mode_800x352 = 29
};

enum class DeviceCohort5 { txNand, e2Nand, patchedE2, paravirtual, zire72Nor, tg50Nor, reserved, ez68k, vz68k, zodiacNor, rx1950Nand, spitzNand, epoc, zire31Nor, z22Nand, hplxRom, treoDiskOnChip, siboRom, deviceEmulator, h4350DiskOnChip, ipaq210Nand, tungstenTNor, clieHhe, clieTj, sz68k, aximX51vDiskOnChip, nokia770Nand, nokiaN8x0OneNand, nokiaN900OneNand, magiccapRom, jornada720Rom, jornada820Rom, p900Flash, p800Flash, p910Flash, newtonRom, tungstenCNor, tungstenT3Nor, tungstenT5DiskOnChip, lifeDriveNor, palmOmap31xNor, treo700pNor, treo680DiskOnChip, centroMdoc, rx5915Mdoc, collieRom, a300Nor, nokiaS80Flash, be300Nand, lindaNor, nokiaE90Flash, communicatorFlash };

enum class DeviceSupport5 { txDesktop, e2Desktop, zire72Desktop, inheritedUnverified, staged, reserved, experimentalDesktop, deviceEmulatorDesktop, desktop };
// How a device is told from its firmware: the card header's company and HAL IDs, the NOR size, or a
// big-endian 68k card header, an EPOC ROM image, a NAND boot header or an HP LX Windows CE ROM.
enum class DeviceDetect5 { cardHeader, norSize, none, romHeader68k, epocRom, nandBoot, hplxRom, treoUpdater, siboRom, deviceEmulator, h4350Updater, ipaq210Update, clieHheSplit, aximX51vDisk, nokia770Nand, nokiaN8x0OneNand, nokiaN900OneNand, magiccapRom, jornada720Rom, jornada820Rom, p900Flash, p800Flash, p910Flash, newtonRom, tungstenT5Updater, lifeDriveUpdater, treo700pUpdater, treo680Updater, centroArchive, rx5915Disk, collieRom, nokiaS80Flash, be300Nand, nokiaE90Flash, communicatorFlash };
// Which board model runs it. ez328, vz328 and sz328 run in frond-68k, the others in frond. imx1Zodiac is the
// guarded i.MX1 machine behind SocIMX1 (imx1ClieTj the same machine behind SocClieTj), s3c2442Rx1950 the S3C2442 machine behind SocS3C2442, windermereRevo
// the Windermere machine behind SocRevo.
enum class DeviceBoard5 { pxa255E2, pxa270Tx, pxa270Zire72, paravirtual, none, pxa250SonyTG50, ez328, vz328, imx1Zodiac,
                          s3c2442Rx1950, pxa270Spitz, windermereRevo, pxa255Zire31, s3c2410Z22, sh7707HpLx, eigerSeries5, eigerOsaris, eigerGeofox,
                          pxa270Treo650, siboAsic9, s3c2410DeviceEmulator, pxa255H4350, pxa310Ipaq210, sa1100Series7,
                          sa1110NetPad, omap1510TungstenT, sonyHhe, sz328, pxa270AximX51v, omap1710Nokia770, omap2420NokiaN8x0, omap3430NokiaN900, magiccapSony, magiccapEnvoy, sa1110Jornada720, sa1100Jornada820, rita, newtonA, newtonB, voyager, imx1ClieTj, pxa255TungstenC, pxa263TungstenT3, pxa270PalmDoc, pxa270LifeDrive, pxa270Treo700p, pxa270Treo680, pxa270Centro, s3c2442Rx5915, pxa25xCorgi, sa1110Collie, pxa255Tosa, pxa210A300, pxa25xPoodle, omap1510Helen, vr4131Be300, linda, omap2420NokiaE90, elanSc400, intelE3g };

// Which button bar and silkscreen art a device gets (native/DeviceControls.h draws them).
enum class DeviceArt { none, tx, e2, zire72, m515, iiix, tg50, zodiac, hpIpaq210, hpIpaqRx1950, hpIpaqH4350,
                       m125, iiie, iiixe, v, vx, m100, m105, m500, c500, iiic, m505, m130, m520, t415, iii,
                       treo650, zire31, pilotProfessional,
                       t615c, n710c, nx70v,
                       revo, pilotPersonal, pilot1000, pilot5000, palmZ22, treo650Sprint, hp360lx, sibo,
                       deviceEmulator, ux50, ux40, th55, vz90, visor, visorDeluxe, visorSolo,
                       visorPlatinum, visorPrism, visorNeo, visorPro, visorEdge,
                       treo90, treo180, treo180g, treo270, treo300, tungstenT, tungstenT2, hpIpaqRx5915,
                       s300, s320, s360, n600c, n610c, t600c, t625c, sj22, palmVII, palmVIIx, palmI705, acerS11, trgPro, sl10,
                       handera330, legendP168, nr70, nr70v, nr70Tablet, nr70vTablet,
                       t650c, t675c, sj33, tungstenW,
                       nokia770, nokiaN800, nokiaN810, nokiaN900,
                       tungstenE, zire21, zire71, treo600,
                       tungstenC, tungstenT3, nx60, nx73v, nx80v, nz90,
                       tungstenT5, lifeDrive, treo680, treo700p, treo755p, centro,
                       tj25, tj27, tj35, tj37, aximX51v,
                       ipaqH3600, ipaqH3700, ipaqH3800, jornada545, jornada548, jornada720, jornada728,
                       mobilePro900, mobilePro790, workPadZ50, velo1, mobilePro450, casioA11, casioA51, mobilePro700, mobilePro750c, mobilePro880, casioE55, casioEm500, casioE700, casioBe300, philipsNino,
                       newtonOmp, sharpPi7000, siemensNotePhone, newtonMp110, newtonMp120, newtonMp130, motorolaMarco, emate300,
                       magicLink, envoy, p900, p800, p910,
                       p910Open,
                       ngage, ngageQd,
                       nokia9000, nokia9000Closed, nokia9110, nokia9110Closed, nokia9210, nokia9210Closed,
                       nokia9300, nokia9300i, nokia9300Closed, nokia9500, nokia9500Closed, nokiaE90, nokiaE90Closed,
                       jornada820, newtonMp2x00, collie, tosa, a300, nokia6600, nokia7610, nokia3650, nokia7650,
                                nokia6630, nokia6680, nokiaN70, nokiaN72, nokiaN90, nokiaE61, nokiaN90Closed,
                                nokiaN93, nokiaN93Twist, nokiaN95, nokiaN95Black, nokiaN95Media, nokiaN95BlackMedia, nokiaN93Closed, zaurusB500,
                                zaurus5600,
                                 blackberry950, blackberry957, hiptop1, hiptop1Closed, hiptop2, hiptop2Closed,
                                 aximX50v, aximX50, aximX51, aximX3, aximX3i, aximX30, aximX5 };
// Settings and peripherals a device supports; the desktop and core gate on these.
// backgroundPanel: the device menu keeps the machine running without drawing and fences its audio.
// modem: a Hayes modem for the serial port, snap-on on the Palms and on the serial cable on the Psions (the core's
// own, through PPP to slirp).
// irPhone: a mobile phone with a data modem on the infrared port (the core's IrDA peer, same PPP).
struct DeviceCapabilities5 {
    bool network, keyboard, serial, usb, fastAudio, infrared, bluetooth; bool sound{false}; bool microphone{false};
    bool backgroundPanel{false};
    bool modem{false};
    bool irPhone{false};
    // usbPrinter: a USB printer leaf on the host port that collects raw print jobs (Dana).
    bool usbPrinter{false};
    // usbWifi: a USB Wi-Fi adapter for the same host port, one device at a time (Dana).
    bool usbWifi{false};
    // builtInWifi: the Dana Wireless's internal 802.11b module (a Prism 2.5 on the ISP1161's second
    // root port, powered by PK0).
    bool builtInWifi{false};
    // The LED the button bar draws (AttentionState colour bits it can show, 0 for none) and a vibrate motor.
    uint8_t ledColours{0};
    bool vibrate{false};
    // wifiOnlyNetwork: the Network setting offers only Disabled and Virtual Wi-Fi (the Palm modes do nothing).
    bool wifiOnlyNetwork{false};
};

// A device's fixed name is what sessions, settings, the control socket and command line use.
// DeviceType5 is internal only and never saved.
enum class DeviceNorLayout5 { any, headerOffset, smallAndBigCards };
enum class DeviceStorageSlot5 { none, sd, memoryStick, mmc, pcCard };
inline constexpr int f6Key5 = 1073741887; // SDLK_F6, which the Android app sends for a controller's Home.
struct DeviceFrontend5 {
    bool available{false};
    const char* setup{""}; // Public setup recipe in the Palm boot harness.
    int width{0}, height{0}, silkscreenHeight{0}, stripHeight{0};
    const char* appNames{""}; // Four hard-key labels, separated by |.
    const char* buttons{""}; // Controller button IDs, separated by |.
    int homeX{-1}, homeY{-1}, menuX{-1}, menuY{-1};
    bool rotatingStatusBar{false};
    bool sdSlot{false}, camera{false};
    const char* fastAudioNorMd5{""};
    const char* launcher{""}; // Frame predicate in the Palm boot harness.
    DeviceStorageSlot5 storageSlot{DeviceStorageSlot5::none};
    int homeKey{0}; // SDL keycode for a physical Home button.
    bool holdPresent{false}, holdSupported{false};
    int sideTabWidth{0};
    bool memoryStick{false};
    // Takes the CLIÉ game controller (PEGA-GC10) on its interface connector.
    bool clieGamepad{false};
};

// The picker's groups, in the order it lists them. psion isn't listed until a Psion is offered.
enum class DeviceGroup5 { none, palmOs5, palmClassic, sonyClie, tapwave, hp, alphaSmart, ibm, sharp, psion, microsoft, handspring, dell, nokia, magiccap, sonyEricsson, newton, casio };
inline constexpr DeviceGroup5 deviceGroups5[] = {DeviceGroup5::palmOs5, DeviceGroup5::palmClassic, DeviceGroup5::handspring, DeviceGroup5::sonyClie,
    DeviceGroup5::tapwave, DeviceGroup5::dell, DeviceGroup5::hp, DeviceGroup5::alphaSmart, DeviceGroup5::ibm, DeviceGroup5::sharp, DeviceGroup5::psion, DeviceGroup5::microsoft, DeviceGroup5::nokia, DeviceGroup5::magiccap, DeviceGroup5::sonyEricsson, DeviceGroup5::newton, DeviceGroup5::casio};
inline constexpr const char* deviceGroupName5(DeviceGroup5 group) {
    switch (group) {
        case DeviceGroup5::palmOs5: return "Palm OS 5";
        case DeviceGroup5::palmClassic: return "Palm classic";
        case DeviceGroup5::handspring: return "Handspring";
        case DeviceGroup5::sonyClie: return "Sony CLIÉ";
        case DeviceGroup5::tapwave: return "Tapwave";
        case DeviceGroup5::dell: return "Dell";
        case DeviceGroup5::hp: return "HP";
        case DeviceGroup5::alphaSmart: return "AlphaSmart";
        case DeviceGroup5::ibm: return "IBM";
        case DeviceGroup5::sharp: return "Sharp";
        case DeviceGroup5::psion: return "Psion";
        case DeviceGroup5::microsoft: return "Microsoft";
        case DeviceGroup5::nokia: return "Nokia";
        case DeviceGroup5::casio: return "Casio";
        case DeviceGroup5::newton: return "Newton";
        case DeviceGroup5::magiccap: return "Magic Cap";
        case DeviceGroup5::sonyEricsson: return "Sony Ericsson";
        case DeviceGroup5::none: break;
    }
    return "";
}

struct DeviceProfile5 {
    DeviceType5 deviceType;  // deviceTypeInvalid for a name reserved for a device not built yet
    const char* name;
    const char* displayName;
    DeviceGroup5 group;      // The picker's group; none only for a name that is not offered.
    uint32_t released;       // Year * 100 + month the maker released it; orders a group, oldest first.
    DeviceCohort5 cohort;
    DeviceSupport5 support;
    DeviceDetect5 detect;
    uint32_t companyId, halId; // Card header IDs for cardHeader; companyId 0 matches any.
    DeviceBoard5 board;
    DeviceArt art;
    DeviceCapabilities5 capabilities;
    size_t norSize;  // Zero means no fixed size established by this profile.
    size_t nandSize; // Raw NAND includes spare bytes; zero means no NAND.
    uint32_t minRam, maxRam; // Bounds in bytes.
    DisplayMode defaultDisplay;
    uint32_t displayModes; // Bit n represents persisted DisplayMode n.
    bool requiresExplicitNand;
    DeviceNorLayout5 norLayout{DeviceNorLayout5::any};
    size_t headerOffset{0}, bigCardOffset{0};
    bool legacySessionNor{false};
    uint64_t sdMin{512}, sdMax{UINT64_MAX};
    DeviceFrontend5 frontend{};
    // Classic Memory Stick sizes in MB, ORed together (each is a power of two); 0 for no slot.
    uint32_t msSizes{0};
    // Largest Memory Stick Pro in MiB (256, 512, 1024 or 1886 for "2 GB"); 0 for none.
    uint32_t msProMaxMib{0};
    // Real CPU clock in Hz, the fallback for Original speed until the guest sets one (PXA, from CCCR and
    // CLKCFG); 0 where the board works it out itself (an ARM device then runs at 100 MHz).
    uint32_t cpuHz{0};
    // XScale Fast charges data cache and write buffer time late, on a model thread (cpuSetLateCharges).
    // The largest clock step that may make, in microseconds, well under the guest's timer tick; 0 for off.
    uint16_t lateStepUs{0};
    // The panel is wired in landscape and the machine starts that way: the view turns when the guest turns its
    // screen (SoC::GuestOrientation), as the Zodiac's does with its own quarter-turned frame. The counter-clockwise
    // quarter turns that show it upright in portrait; 0 for a panel that isn't wired so.
    uint8_t portraitTurns{0};
};

inline constexpr uint32_t deviceCompanyPalm5 = 0x50616c6d;  // 'Palm'
inline constexpr size_t deviceNameMax5 = 31;

constexpr DeviceProfile5 zodiacProfile5(DeviceType5 type, const char* name, const char* label, uint32_t released, uint32_t ram) {
    return {type, name, label, DeviceGroup5::tapwave, released, DeviceCohort5::zodiacNor, DeviceSupport5::experimentalDesktop,
            DeviceDetect5::cardHeader, 0x54707776 /* Tpwv */, 0x4d583161 /* MX1a */,
            DeviceBoard5::imx1Zodiac, DeviceArt::zodiac,
            {false, false, true, true, false, true, true, true, false, false, false, true, false, false, false, 3, true},
            0x7d0000, 0, ram, ram, DisplayMode::mode_480x320, 1u << 10, false,
            DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 32u << 20, 2048ull << 20,
            {true, "", 480, 320, 0, 200, "", "app1|app2|app3|app4|home|power", -1, -1, -1, -1, false, true}};
}

inline constexpr size_t clieNxNorBytes5 = 0xb90000;  // the small card and the NX70V's 0xb70000 byte big card

constexpr DeviceProfile5 clieNxProfile5(DeviceType5 type, const char* name, const char* label, DeviceArt art,
                                        uint32_t released = 200211, uint32_t halId = 0x63726462 /* crdb */,
                                        size_t norSize = clieNxNorBytes5, size_t bigCard = 0x20000,
                                        uint32_t ram = 16u << 20, uint16_t stripHeight = 330) {
    return {type, name, label, DeviceGroup5::sonyClie, released, DeviceCohort5::tg50Nor,
            DeviceSupport5::desktop,
            DeviceDetect5::cardHeader, 0x736f6e79 /* sony */, halId,
            DeviceBoard5::pxa250SonyTG50, art,
            {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
             .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true},
            norSize, 0, ram, ram, DisplayMode::mode_320x480, 1u << 6, false,
            DeviceNorLayout5::smallAndBigCards, 0, bigCard, false, 0, 0,
            {.available = true, .setup = "clie-nx", .width = 320, .height = 480, .stripHeight = stripHeight,
             .appNames = "Date Book|Address|To Do|Memo Pad",
             .buttons = "up|down|app1|app2|app3|app4|home|menu|power|voice|jog-up|jog-down|jog-press|back",
             .homeX = 12, .homeY = 466, .menuX = 36, .menuY = 466,
             .camera = deviceTypeIsClieNxCamera5(type),
             .launcher = "clie-nx", .storageSlot = DeviceStorageSlot5::memoryStick, .holdPresent = true, .holdSupported = true,
             .sideTabWidth = 38, .memoryStick = true},
            4 | 8 | 16 | 32 | 64 | 128, 0, 200000000};
}

// Inventory of native models and reserved names, not a list of verified Palm devices.
inline constexpr size_t treo650IplBytes5 = 2048;
inline constexpr size_t treo650DiskOnChipBytes5 = 528u * 131072;
inline constexpr size_t h4350DiskOnChipBytes5 = 1056u * 32768;
inline constexpr size_t palmZ22NandBytes5 = 34603008;
inline constexpr size_t nokia770NandBytes5 = 2112u * 65536;
inline constexpr size_t nokiaN8x0OneNandBytes5 = 2112u * 131072;
inline constexpr size_t nokiaE90OneNandBytes5 = 2112u * 131072;
inline constexpr size_t nokiaN900OneNandBytes5 = 2112u * 131072;
inline constexpr uint64_t nokiaN900EmmcBytes5 = 32000000000ull;
inline constexpr size_t psionSeries5RomBytes5 = 6u << 20;
inline constexpr size_t hp360lxNorBytes5 = 0x9086a8;

constexpr DeviceProfile5 jornada720Profile5(DeviceType5 type, const char* name, const char* label,
                                            uint32_t released, uint32_t ram) {
    return {type, name, label, DeviceGroup5::hp, released, DeviceCohort5::jornada720Rom, DeviceSupport5::desktop,
            DeviceDetect5::jornada720Rom, 0, 0, DeviceBoard5::sa1110Jornada720,
            type == deviceTypeHpJornada728 ? DeviceArt::jornada728 : DeviceArt::jornada720,
            {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
             .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .modem = true, .irPhone = true},
            jornada720Image::flashBytes, 0, ram, ram, DisplayMode::mode_640x240,
            1u << int(DisplayMode::mode_640x240), false, DeviceNorLayout5::any, 0, 0, false, 0, 0,
            {.available = true, .width = 640, .height = 240, .stripHeight = 264, .buttons = "power"}, 0, 0, 206400000};
}

inline constexpr size_t siboRomBytes5 = 2u << 20;

constexpr DeviceProfile5 siboProfile5(DeviceType5 type, const char* name, const char* label, uint32_t released) {
    const bool asic1 = deviceTypeIsAsic1Sibo5(type);
    const bool siena = type == deviceTypePsionSiena;
    const bool clamshellWithIr = deviceTypeSiboHasBacklight5(type);
    const bool workabout = deviceTypeIsWorkabout5(type);
    const bool mx = deviceTypeIsAsic9Mx5(type);
    const bool infrared = siena || clamshellWithIr || mx;
    const auto display = asic1 ? DisplayMode::mode_240x80 : workabout ? DisplayMode::mode_240x100 :
                         siena ? DisplayMode::mode_240x160 : DisplayMode::mode_480x160;
    const unsigned minRamKib = type == deviceTypePsion3 ? 128 : asic1 ? 256 : siena ? 512 : clamshellWithIr ? 1024 : workabout && mx ? 2048 : 256;
    const unsigned maxRamKib = asic1 ? 256 : siena || type == deviceTypePsionWorkabout ? 1024 : 2048;
    return {type, name, label, DeviceGroup5::psion, released, DeviceCohort5::siboRom, DeviceSupport5::experimentalDesktop,
            DeviceDetect5::siboRom, 0, 0, DeviceBoard5::siboAsic9, DeviceArt::sibo,
            {false, false, true, false, false, infrared, false, true, !asic1 && !siena && !workabout, false, true},
            asic1 ? siboRomBytes5 / 4 : siena ? siboRomBytes5 / 2 : siboRomBytes5, 0,
            minRamKib << 10, maxRamKib << 10, display, 1u << int(display), false,
            DeviceNorLayout5::any, 0, 0, false, 0, 0,
            {true, "sibo", asic1 || siena || workabout ? 240 : 480, asic1 ? 80 : workabout ? 100 : 160, 0, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "sibo"},
            0, 0, asic1 ? 3840000u : mx ? 27648000u : 7680000u};
}

constexpr DeviceProfile5 clieDragonBallProfile5(DeviceType5 type, const char* name, const char* label, uint32_t released,
                                               DeviceArt art, uint32_t hal, uint32_t ramMib, size_t romSize) {
    const bool ez = type == deviceTypeClieS300;
    const bool mono = type <= deviceTypeClieS360;
    const bool n6xx = type == deviceTypeClieN600C || type == deviceTypeClieN610C;
    const bool modem = n6xx || type == deviceTypeClieS320 || type == deviceTypeClieS360;
    const bool t6xx = type >= deviceTypeClieT600C && type <= deviceTypeClieT625C;
    const bool attentionLed = t6xx || type == deviceTypeClieSJ22;
    const int side = mono ? 160 : 320;
    const auto mode = mono ? DisplayMode::mode_160x160 : DisplayMode::mode_320x320;
    return {type, name, label, DeviceGroup5::sonyClie, released,
            ez ? DeviceCohort5::ez68k : DeviceCohort5::vz68k, DeviceSupport5::desktop,
            DeviceDetect5::romHeader68k, 0x736f6e79, hal, ez ? DeviceBoard5::ez328 : DeviceBoard5::vz328, art,
            {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
             .infrared = true, .bluetooth = false, .sound = true, .modem = modem, .irPhone = true,
             .ledColours = uint8_t(attentionLed ? 3 : 0), .vibrate = t6xx},
            romSize, 0, ramMib << 20, ramMib << 20, mode, 1u << int(mode), false,
            DeviceNorLayout5::any, 0, 0, false, 0, 0,
            {true, mono ? "classic" : "classic-hires", side, side, mono ? 76 : n6xx ? 128 : 120,
             mono ? 56 : n6xx ? 80 : type == deviceTypeClieSJ22 ? 92 : 86,
             "Date Book|Address|To Do|Memo Pad",
             mono ? "up|down|app1|app2|app3|app4|jog-up|jog-down|jog-press"
                  : "up|down|app1|app2|app3|app4|jog-up|jog-down|jog-press|back",
             -1, -1, -1, -1, false, false, false, "", mono ? "classic" : "classic-hires",
             DeviceStorageSlot5::memoryStick, 0, false, false, mono ? 19 : 38, true},
            4 | 8 | 16 | 32 | 64 | 128, 0, ez ? 20250624u : 33161216u};
}

constexpr DeviceProfile5 clieSzProfile5(DeviceType5 type, const char* name, const char* label,
                                      uint32_t released, uint32_t hal, bool redwood) {
    const auto mode = redwood ? DisplayMode::mode_320x480 : DisplayMode::mode_320x320;
    return {type, name, label, DeviceGroup5::sonyClie, released,
            DeviceCohort5::sz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0x736f6e79, hal,
            DeviceBoard5::sz328, type == deviceTypeClieNR70V ? DeviceArt::nr70v :
                type == deviceTypeClieNR70 ? DeviceArt::nr70 :
                type == deviceTypeClieSJ33 ? DeviceArt::sj33 :
                type == deviceTypeClieT650C ? DeviceArt::t650c : DeviceArt::t675c,
            {.network = false, .keyboard = redwood, .serial = false, .usb = false, .fastAudio = false,
             .infrared = false, .bluetooth = false, .sound = true, .ledColours = 3},
            8u << 20, 0, 16u << 20, 16u << 20, mode, 1u << int(mode), false,
            DeviceNorLayout5::any, 0, 0, false, 0, 0,
            {true, redwood ? "clie-redwood" : "classic-hires", 320, redwood ? 480 : 320,
             redwood ? 0 : 120, redwood ? 358 : type == deviceTypeClieSJ33 ? 88 : 86, "Date Book|Address|To Do|Memo Pad",
             "up|down|app1|app2|app3|app4|power|jog-up|jog-down|jog-press|back",
             -1, -1, -1, -1, false, false, type == deviceTypeClieNR70V, "", redwood ? "clie-redwood" : "classic-hires",
             DeviceStorageSlot5::memoryStick, 0, true, true, 38, true},
            4 | 8 | 16 | 32 | 64 | 128, 0, 66292851};
}

constexpr DeviceProfile5 clieN7xxProfile5(DeviceType5 type, const char* name, const char* label,
                                         uint32_t released, size_t romSize) {
    const auto mode = DisplayMode::mode_320x320;
    return {type, name, label, DeviceGroup5::sonyClie, released,
            DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0x736f6e79, 0x79736d74,
            DeviceBoard5::vz328, DeviceArt::n710c,
            {.network = false, .keyboard = false, .serial = false, .usb = false, .fastAudio = false,
             .infrared = false, .bluetooth = false, .sound = true},
            romSize, 0, 8u << 20, 8u << 20, mode, 1u << int(mode), false,
            DeviceNorLayout5::any, 0, 0, false, 0, 0,
            {true, "classic-hires", 320, 320, 144, 108, "Date Book|Address|To Do|Memo Pad",
             "up|down|app1|app2|app3|app4|power|jog-up|jog-down|jog-press|back|hold",
             -1, -1, -1, -1, false, false, false, "", "classic-hires",
             DeviceStorageSlot5::memoryStick, 0, true, true, 38, true},
            4 | 8 | 16 | 32 | 64 | 128, 0, 33161216};
}

inline constexpr size_t magiccapRomBytes5 = 4u << 20;

constexpr DeviceProfile5 magiccapProfile5(DeviceType5 type, const char* name, const char* label,
                                          uint32_t released, DeviceBoard5 board, DeviceArt art) {
    const uint32_t ramBytes = type == deviceTypeMagicLinkPic2000 ? 2u << 20 : 1u << 20;
    const bool astro = type == deviceTypeMagicLinkPic2000;
    const bool available = astro || type == deviceTypeMotorolaEnvoy;
    // The keys drawn on each bar: the Magic Link's two Option keys, the Envoy's one, none on the HIX-300 yet.
    const char* buttons = art == DeviceArt::magicLink ? "app1|app2|power" : art == DeviceArt::envoy ? "app1|power" : "power";
    return {type, name, label, DeviceGroup5::magiccap, released, DeviceCohort5::magiccapRom,
            available ? DeviceSupport5::desktop : DeviceSupport5::staged, DeviceDetect5::magiccapRom,
            0, 0, board, art, {.network = false, .keyboard = astro, .serial = available, .usb = false,
                              .fastAudio = false, .infrared = astro, .bluetooth = false, .sound = astro,
                              .microphone = astro},
            magiccapRomBytes5, 0, ramBytes, ramBytes, DisplayMode::mode_480x320, 1u << 10, false,
            DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX,
            {.available = available, .width = 480, .height = 320, .buttons = buttons}, 0, 0, 16777216};
}

constexpr DeviceProfile5 geosCommunicatorProfile5(DeviceType5 type, const char* name, const char* label,
                                                    uint32_t released, bool elan) {
    return {type, name, label, DeviceGroup5::nokia, released, DeviceCohort5::communicatorFlash,
            DeviceSupport5::desktop, DeviceDetect5::communicatorFlash, 0, 0,
            elan ? DeviceBoard5::elanSc400 : DeviceBoard5::intelE3g,
            elan ? DeviceArt::nokia9110 : DeviceArt::nokia9000,
            {.network = true, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
             .infrared = true, .bluetooth = false, .sound = true, .microphone = elan},
            4u << 20, 0, 2u << 20, 2u << 20, DisplayMode::mode_640x200,
            1u << int(DisplayMode::mode_640x200), false, DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX,
            {.available = true, .width = 640, .height = 200},
            0, 0, elan ? 33000000u : 24000000u};
}

inline constexpr DeviceProfile5 deviceProfiles5[] = {
    geosCommunicatorProfile5(deviceTypeNokia9000, "nokia-9000", "Nokia 9000", 199608, false),
    geosCommunicatorProfile5(deviceTypeNokia9000i, "nokia-9000i", "Nokia 9000i", 199711, false),
    geosCommunicatorProfile5(deviceTypeNokia9110, "nokia-9110", "Nokia 9110", 199811, true),
    geosCommunicatorProfile5(deviceTypeNokia9110i, "nokia-9110i", "Nokia 9110i", 200005, true),
    magiccapProfile5(deviceTypeMagicLinkPic1000, "sony-magic-link-pic1000", "Sony Magic Link PIC-1000",
                     199409, DeviceBoard5::magiccapSony, DeviceArt::magicLink),
    magiccapProfile5(deviceTypeMagicLinkPic2000, "sony-magic-link-pic2000", "Sony Magic Link PIC-2000",
                     199511, DeviceBoard5::magiccapSony, DeviceArt::magicLink),
    magiccapProfile5(deviceTypeMotorolaEnvoy, "motorola-envoy", "Motorola Envoy",
                     199502, DeviceBoard5::magiccapEnvoy, DeviceArt::envoy),
    magiccapProfile5(deviceTypeHix300, "magiccap-hix300", "HIX-300",
                     0, DeviceBoard5::magiccapSony, DeviceArt::none),
    {deviceTypeTX, "palm-tx", "Palm TX", DeviceGroup5::palmOs5, 200510, DeviceCohort5::txNand, DeviceSupport5::txDesktop,
     DeviceDetect5::norSize, 0, 0, DeviceBoard5::pxa270Tx, DeviceArt::tx,
     {true, true, true, true, true, true, true, true, false, false, false, true},
     16u << 20, 2112u * 64 * 1024, 32u << 20, 32u << 20, DisplayMode::mode_320x480, 1u << 6, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048u << 20,
     {true, "tx", 320, 480, 0, 86, "Home|Calendar|Contacts|Web",
      "up|down|left|right|centre|app1|app2|app3|app4|menu|power", -1, -1, 54, 466, true, true, false,
      "85b048a692aa317763a7077ea72da6cb", "wallpaper"},
     0, 0, 312000000, 2500},
    {deviceTypePalmTungstenT5, "palm-tungsten-t5", "Palm Tungsten T5", DeviceGroup5::palmOs5, 200410,
     DeviceCohort5::tungstenT5DiskOnChip, DeviceSupport5::desktop, DeviceDetect5::tungstenT5Updater,
     deviceCompanyPalm5, 0x61545435 /* aTT5 */, DeviceBoard5::pxa270PalmDoc, DeviceArt::tungstenT5,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true},
     tungstenT5Firmware::iplBytes, tungstenT5Firmware::flashBytes, 32u << 20, 32u << 20,
     DisplayMode::mode_320x480, 1u << 6, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048u << 20,
     {true, "tungsten-t5", 320, 480, 0, 86, "Home|Calendar|Contacts|Files",
      "up|down|left|right|centre|app1|app2|app3|app4|menu|power", -1, -1, 88, 466, true, true, false,
      "", "wallpaper", DeviceStorageSlot5::sd},
     0, 0, 416000000},
    {deviceTypePalmLifeDrive, "palm-lifedrive", "Palm LifeDrive", DeviceGroup5::palmOs5, 200505,
     DeviceCohort5::lifeDriveNor, DeviceSupport5::desktop, DeviceDetect5::lifeDriveUpdater,
     deviceCompanyPalm5, 0x61547558 /* aTuX */, DeviceBoard5::pxa270LifeDrive, DeviceArt::lifeDrive,
     {.network = true, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true,
      .wifiOnlyNetwork = true},
     lifeDriveFirmware::norBytes, 0, 64u << 20, 64u << 20,
     DisplayMode::mode_320x480, 1u << 6, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048u << 20,
     {true, "lifedrive", 320, 480, 0, 148, "Home|Media|Files|Favorites",
      "up|down|left|right|centre|app1|app2|app3|app4|menu|power|voice|rotate", -1, -1, 89, 466, true, true, false,
      "", "wallpaper", DeviceStorageSlot5::sd, 0, true},
     0, 0, 416000000},
    {deviceTypeTungstenT, "palm-tungsten-t", "Palm Tungsten T", DeviceGroup5::palmOs5, 200210,
     DeviceCohort5::tungstenTNor, DeviceSupport5::desktop, DeviceDetect5::cardHeader,
     deviceCompanyPalm5, 0x61466731 /* aFg1 */, DeviceBoard5::omap1510TungstenT, DeviceArt::tungstenT,
     {false, false, true, true, false, true, true, true, true, false, false, true},
     8u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 32u << 20, 2048ull << 20,
     {true, "tungsten-t", 320, 320, 120, 128, "Date Book|Address Book|To Do List|Note Pad",
      "app1|app2|app3|app4|up|down|left|right|centre|power|voice", 26, 356, 26, 412,
      false, true, false, "", "tungsten-t"},
     0, 0, 144000000},
    {deviceTypeTungstenT2, "palm-tungsten-t2", "Palm Tungsten T2", DeviceGroup5::palmOs5, 200307,
     DeviceCohort5::tungstenTNor, DeviceSupport5::desktop, DeviceDetect5::cardHeader,
     deviceCompanyPalm5, 0x61466732 /* aFg2 */, DeviceBoard5::omap1510TungstenT, DeviceArt::tungstenT2,
     {false, false, true, true, false, true, true, true, true, false, false, true},
     8u << 20, 0, 32u << 20, 32u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 32u << 20, 2048ull << 20,
     {true, "tungsten-t2", 320, 320, 120, 128, "Date Book|Address Book|To Do List|Note Pad",
      "app1|app2|app3|app4|up|down|left|right|centre|power|voice", 26, 356, 26, 412,
      false, true, false, "", "tungsten-t"},
     0, 0, 144000000},
    {deviceTypePalmTungstenE, "palm-tungsten-e", "Palm Tungsten E", DeviceGroup5::palmOs5, 200310,
     DeviceCohort5::palmOmap31xNor, DeviceSupport5::desktop, DeviceDetect5::cardHeader,
     deviceCompanyPalm5, 0x45637431 /* Ect1 */, DeviceBoard5::omap1510TungstenT, DeviceArt::tungstenE,
     {false, true, false, true, false, true, false, true},
     0x3d0000, 0, 32u << 20, 32u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 32u << 20, 1024ull << 20,
     {true, "tungsten-e", 320, 320, 120, 86, "Calendar|Contacts|Tasks|Note Pad",
      "app1|app2|app3|app4|up|down|left|right|centre|power", 26, 356, 26, 412,
      false, true, false, "", "tungsten-e"},
     0, 0, 126000000},
    // The dump leaves out the blank end of the big card.
    {deviceTypePalmZire21, "palm-zire-21", "Palm Zire 21", DeviceGroup5::palmOs5, 200310,
     DeviceCohort5::palmOmap31xNor, DeviceSupport5::desktop, DeviceDetect5::cardHeader,
     deviceCompanyPalm5, 0x45627432 /* Ebt2 */, DeviceBoard5::omap1510TungstenT, DeviceArt::zire21,
     {false, true, false, true, false, true, false, true},
     0x310880, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 0, 0,
     {true, "zire-21", 160, 160, 60, 64, "Date Book|Address||",
      "app1|app2|up|down|power", 13, 178, 13, 206,
      false, false, false, "", "zire-21"},
     0, 0, 126000000},
    {deviceTypePalmZire71, "palm-zire-71", "Palm Zire 71", DeviceGroup5::palmOs5, 200304,
     DeviceCohort5::palmOmap31xNor, DeviceSupport5::desktop, DeviceDetect5::cardHeader,
     deviceCompanyPalm5, 0x61507468 /* aPth */, DeviceBoard5::omap1510TungstenT, DeviceArt::zire71,
     {false, true, true, true, false, true, false, true},
     4u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 32u << 20, 1024ull << 20,
     {true, "zire-71", 320, 320, 120, 100, "Date Book|Address|Photos|Note Pad",
      "app1|app2|app3|app4|up|down|left|right|centre|power", 26, 356, 26, 412,
      false, true, true, "", "zire-71"},
     0, 0, 144000000},
    // The GSM model, from its updater's flash image. The radio comes later.
    {deviceTypePalmTreo600, "palm-treo-600", "Palm Treo 600", DeviceGroup5::palmOs5, 200310,
     DeviceCohort5::palmOmap31xNor, DeviceSupport5::desktop, DeviceDetect5::cardHeader,
     0x68737072 /* hspr */, 0x61726d30 /* arm0 */, DeviceBoard5::omap1510TungstenT, DeviceArt::treo600,
     {false, false, false, true, false, true, false, true},
     8u << 20, 0, 32u << 20, 32u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::headerOffset, 0, 0, false, 32u << 20, 1024ull << 20,
     {true, "treo-600", 160, 160, 0, 116, "Phone|Calendar|Mail|",
      "app1|app2|app3|up|down|left|right|centre|home|menu|power", -1, -1, -1, -1,
      false, true, true, "", "treo-600", DeviceStorageSlot5::none, f6Key5, true, true},
     0, 0, 144000000},
    {deviceTypeE2, "palm-e2", "Tungsten E2", DeviceGroup5::palmOs5, 200504, DeviceCohort5::e2Nand, DeviceSupport5::e2Desktop,
     DeviceDetect5::cardHeader, deviceCompanyPalm5, 0x68737072 /* hspr */, DeviceBoard5::pxa255E2,
     DeviceArt::e2, {false, true, true, true, true, true, true, true, false, false, false, true},
     8u << 20, 34603008, 16u << 20, 32u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::headerOffset, 0x20000, 0, true, 512, 1024u << 20,
     {true, "e2", 320, 320, 120, 86, "Calendar|Contacts|Tasks|Note Pad",
      "up|down|left|right|centre|app1|app2|app3|app4|home|menu|power", 27, 351, 27, 405, false, true, false,
      "2a9faf69b43ba590cfb9ba78e4eef11c", "wallpaper-upper"},
     0, 0, 200000000},
    // The E2 board with a patched E3-style ROM. The ROM has no Bluetooth stack, and its Fake Net
    // Library links to BtLib, so NetLib can't open: no Bluetooth and no mobile phone.
    {deviceTypeFrankenE2, "palm-e2-franken", "Tungsten E3", DeviceGroup5::palmOs5, 200504, DeviceCohort5::patchedE2,
     DeviceSupport5::experimentalDesktop, DeviceDetect5::cardHeader, deviceCompanyPalm5,
     0x446d4752 /* DmGR */, DeviceBoard5::pxa255E2, DeviceArt::e2,
     {false, true, true, true, true, true, false, true, false, false, false, false},
     8u << 20, 34603008, 16u << 20, 32u << 20, DisplayMode::mode_320x480, 1u << 6, false,
     DeviceNorLayout5::headerOffset, 0x20000, 0, true, 512, 1024u << 20,
     {true, "e3", 320, 480, 0, 86, "Calendar|Contacts|Tasks|Note Pad",
      "up|down|left|right|centre|app1|app2|app3|app4|home|menu", 20, 466, 88, 466, false, true, false, "a79f98bddd50c61e7eb89eee46eb81bd", "e3-stock"},
     0, 0, 200000000},
    {deviceTypePV, "repalm", "rePalm paravirtualized", DeviceGroup5::none, 0, DeviceCohort5::paravirtual,
     DeviceSupport5::inheritedUnverified, DeviceDetect5::cardHeader, 0, 0x50765076 /* PvPv */,
     DeviceBoard5::paravirtual, DeviceArt::none, {},
     0, 0, 8u << 20, 1u << 31, DisplayMode::mode_320x480, 0x1fe, false},
    {deviceTypeZire31, "palm-zire-31", "Zire 31", DeviceGroup5::palmOs5, 200404, DeviceCohort5::zire31Nor,
     DeviceSupport5::experimentalDesktop, DeviceDetect5::cardHeader, deviceCompanyPalm5,
     0x615a3232 /* aZ22 */, DeviceBoard5::pxa255Zire31, DeviceArt::zire31,
     {false, true, false, true, false, true, false, true, false, false, false, true},
     0x3d0000, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 512, 1024u << 20,
     {true, "zire31", 160, 160, 64, 73, "Calendar|Contacts||",
      "up|down|left|right|centre|app1|app2|home|menu|power", 12, 177, 12, 208, false, true, false, "", "zire31"},
     0, 0, 200000000},
    // Its small card is Palm's shared loader, so only the big card's IDs name it.
    {deviceTypePalmTungstenC, "palm-tungsten-c", "Palm Tungsten C", DeviceGroup5::palmOs5, 200304,
     DeviceCohort5::tungstenCNor, DeviceSupport5::desktop, DeviceDetect5::cardHeader, deviceCompanyPalm5,
     0x4d543634 /* MT64 */, DeviceBoard5::pxa255TungstenC, DeviceArt::tungstenC,
     {.network = true, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .ledColours = 1,
      .vibrate = true, .wifiOnlyNetwork = true},
     0x950000, 0, 64u << 20, 64u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x40000, false, 32u << 20, 2048ull << 20,
     {true, "tungsten-c", 320, 320, 0, 194, "Date Book|Contacts|VersaMail|Web",
      "up|down|left|right|centre|app1|app2|app3|app4|home|menu|power", -1, -1, -1, -1, false, true, false,
      "", "tungsten-c", DeviceStorageSlot5::sd, f6Key5},
     0, 0, 398000000},
    // The dump is the whole 16 MiB flash. The big card ends before it.
    {deviceTypePalmTungstenT3, "palm-tungsten-t3", "Palm Tungsten T3", DeviceGroup5::palmOs5, 200310,
     DeviceCohort5::tungstenT3Nor, DeviceSupport5::desktop, DeviceDetect5::cardHeader, deviceCompanyPalm5,
     0x61417a31 /* aAz1 */, DeviceBoard5::pxa263TungstenT3, DeviceArt::tungstenT3,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true, .ledColours = 1,
      .vibrate = true},
     16u << 20, 0, 64u << 20, 64u << 20, DisplayMode::mode_320x480, 1u << 6, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x40000, false, 32u << 20, 1024ull << 20,
     {true, "tungsten-t3", 320, 480, 0, 166, "Calendar|Contacts|Tasks|Note Pad",
      "up|down|left|right|centre|app1|app2|app3|app4|power|voice", -1, -1, -1, -1, true, true, false,
      "", "tungsten-t3", DeviceStorageSlot5::sd},
     0, 0, 398000000},
    {deviceTypeTreo650, "palm-treo650", "Palm Treo 650", DeviceGroup5::palmOs5, 200411,
     DeviceCohort5::treoDiskOnChip, DeviceSupport5::experimentalDesktop, DeviceDetect5::treoUpdater,
     0, 0, DeviceBoard5::pxa270Treo650, DeviceArt::treo650,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true, .irPhone = true,
      .ledColours = 3, .vibrate = true},
     treo650IplBytes5, treo650DiskOnChipBytes5, 32u << 20, 32u << 20,
     DisplayMode::mode_320x320, 1u << 5, true,
     DeviceNorLayout5::any, 0, 0, false, 512, 2048u << 20,
     {true, "treo650", 320, 320, 0, 252, "Phone|Calendar|Messaging|",
      "up|down|left|right|centre|app1|app2|app3|home|menu|power",
      -1, -1, -1, -1, false, true, true, "", "treo650", DeviceStorageSlot5::sd,
      f6Key5, true, true},
     0, 0, 312000000},
    // Same board as the 650, with a DiskOnChip G4 and 64 MB of RAM.
    {deviceTypePalmTreo680, "palm-treo680", "Palm Treo 680", DeviceGroup5::palmOs5, 200611,
     DeviceCohort5::treo680DiskOnChip, DeviceSupport5::experimentalDesktop, DeviceDetect5::treo680Updater,
     0, 0, DeviceBoard5::pxa270Treo680, DeviceArt::treo680,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true, .irPhone = true, .vibrate = true},
     treo680Firmware::iplBytes, treo680Firmware::flashBytes, 64u << 20, 64u << 20,
     DisplayMode::mode_320x320, 1u << 5, true,
     DeviceNorLayout5::any, 0, 0, false, 512, 2048u << 20,
     {true, "treo680", 320, 320, 0, 262, "Phone|Calendar|Messaging|Send",
      "up|down|left|right|centre|app1|app2|app3|app4|home|menu|power",
      -1, -1, -1, -1, false, true, true, "", "treo680", DeviceStorageSlot5::sd,
      f6Key5, true, true},
     0, 0, 312000000},
    // The 680's board and loaders, with the user store on an mDOC H3. Frond keeps both chips in one image.
    {deviceTypePalmCentro, "palm-centro", "Palm Centro", DeviceGroup5::palmOs5, 200710,
     DeviceCohort5::centroMdoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::centroArchive,
     0, 0, DeviceBoard5::pxa270Centro, DeviceArt::centro,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true, .irPhone = true, .vibrate = true},
     treo680Firmware::iplBytes, treo680Firmware::flashBytes, 64u << 20, 64u << 20,
     DisplayMode::mode_320x320, 1u << 5, true,
     DeviceNorLayout5::any, 0, 0, false, 512, 2048u << 20,
     {true, "centro", 320, 320, 0, 284, "Phone|Calendar|Messaging|Send",
      "up|down|left|right|centre|app1|app2|app3|app4|home|menu|power",
      -1, -1, -1, -1, false, true, true, "", "centro", DeviceStorageSlot5::sd,
      f6Key5, true, true},
     0, 0, 312000000},
    // The CDMA Treos. Same board as the 650, with the OS in NOR and the user store in a raw NAND.
    {deviceTypePalmTreo700p, "palm-treo700p", "Palm Treo 700p", DeviceGroup5::palmOs5, 200605,
     DeviceCohort5::treo700pNor, DeviceSupport5::experimentalDesktop, DeviceDetect5::treo700pUpdater,
     0, 0, DeviceBoard5::pxa270Treo700p, DeviceArt::treo700p,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true, .irPhone = true, .ledColours = 3, .vibrate = true},
     treo700pFirmware::ventura, treo700pFirmware::nandBytes, 32u << 20, 32u << 20,
     DisplayMode::mode_320x320, 1u << 5, true,
     DeviceNorLayout5::any, 0, 0, false, 512, 2048u << 20,
     {true, "treo700p", 320, 320, 0, 262, "Phone|Calendar|Messaging|Send",
      "up|down|left|right|centre|app1|app2|app3|app4|home|menu|power",
      -1, -1, -1, -1, false, true, true, "", "treo700p", DeviceStorageSlot5::sd,
      f6Key5, true, true},
     0, 0, 312000000},
    {deviceTypePalmTreo755p, "palm-treo755p", "Palm Treo 755p", DeviceGroup5::palmOs5, 200705,
     DeviceCohort5::treo700pNor, DeviceSupport5::experimentalDesktop, DeviceDetect5::treo700pUpdater,
     0, 0, DeviceBoard5::pxa270Treo700p, DeviceArt::treo755p,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true, .irPhone = true, .ledColours = 3, .vibrate = true},
     treo700pFirmware::torino, treo700pFirmware::nandBytes, 32u << 20, 32u << 20,
     DisplayMode::mode_320x320, 1u << 5, true,
     DeviceNorLayout5::any, 0, 0, false, 512, 2048u << 20,
     {true, "treo755p", 320, 320, 0, 262, "Phone|Calendar|Messaging|Send",
      "up|down|left|right|centre|app1|app2|app3|app4|home|menu|power",
      -1, -1, -1, -1, false, true, true, "", "treo755p", DeviceStorageSlot5::sd,
      f6Key5, true, true},
     0, 0, 312000000},
    // Samsung S3C2410 boots this Palm directly from its small-page NAND. Its ROM has no PPP or Network panel, so
    // no infrared phone; the infrared keyboard needs the add-on driver like the other Palms.
    {deviceTypePalmZ22, "palm-z22", "Palm Z22", DeviceGroup5::palmOs5, 200510, DeviceCohort5::z22Nand,
     DeviceSupport5::experimentalDesktop, DeviceDetect5::nandBoot, deviceCompanyPalm5,
     0x50303531 /* P051 */, DeviceBoard5::s3c2410Z22, DeviceArt::palmZ22,
     {false, true, false, true, false, true, false, true},
     0, palmZ22NandBytes5, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, true,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "z22", 160, 160, 68, 69, "Calendar|Contacts||",
      "up|down|left|right|centre|app1|app2|home|menu|power", 12, 175, 12, 204, false, false, false, "", "z22"}, 0, 0, 200000000},
    // XIP NOR with a small and a big card like the E2, on a PXA270; no NAND, Wi-Fi or serial. The camera stays
    // off until it's emulated.
    {deviceTypeZire72, "palm-zire-72", "Zire 72", DeviceGroup5::palmOs5, 200404, DeviceCohort5::zire72Nor,
     DeviceSupport5::zire72Desktop, DeviceDetect5::cardHeader, deviceCompanyPalm5,
     0x615a3732 /* aZ72 */, DeviceBoard5::pxa270Zire72, DeviceArt::zire72,
     {false, true, false, true, true, true, true, true, true, false, false, true},
     14942208, 0, 32u << 20, 32u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 32u << 20, 2048u << 20,
     {true, "zire", 320, 320, 120, 114, "Calendar|Contacts|Music|Camera",
      "up|down|left|right|centre|app1|app2|app3|app4|home|menu|voice|power", 23, 352, 23, 412, false, true, true,
      "0f3e0bf04ceaa5ad73a1768b7d9ede98", "wallpaper"},
     0, 0, 312000000},
    // The DiskOnChip size counts data bytes.
    {deviceTypeClieUX50, "sony-clie-ux50", "Sony CLIÉ UX50", DeviceGroup5::sonyClie, 200309,
     DeviceCohort5::clieHhe, DeviceSupport5::desktop, DeviceDetect5::clieHheSplit, 0x736f6e79 /* sony */, 0x70726d72 /* prmr */,
     DeviceBoard5::sonyHhe, DeviceArt::ux50,
     {.network = true, .keyboard = true, .serial = true, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true,
      .microphone = true, .irPhone = true, .ledColours = 3, .wifiOnlyNetwork = true},
     16u << 20, 64u << 20, 32u << 20, 32u << 20, DisplayMode::mode_480x320, 1u << 10, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .width = 480, .height = 320, .stripHeight = 336,
      .appNames = "Web|CLIE Mail|Date Book|", .buttons = "app1|app2|app3|voice|power", .camera = true,
      .storageSlot = DeviceStorageSlot5::memoryStick, .holdPresent = true, .holdSupported = true, .memoryStick = true},
     4 | 8 | 16 | 32 | 64 | 128, 512, 123000000},
    {deviceTypeClieUX40, "sony-clie-ux40", "Sony CLIÉ UX40", DeviceGroup5::sonyClie, 200309,
     DeviceCohort5::clieHhe, DeviceSupport5::desktop, DeviceDetect5::clieHheSplit, 0x736f6e79 /* sony */, 0x616d6e6f /* amno */,
     DeviceBoard5::sonyHhe, DeviceArt::ux40,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true,
      .microphone = true, .irPhone = true, .ledColours = 3, .wifiOnlyNetwork = false},
     16u << 20, 64u << 20, 32u << 20, 32u << 20, DisplayMode::mode_480x320, 1u << 10, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .width = 480, .height = 320, .stripHeight = 336,
      .appNames = "Web|CLIE Mail|Date Book|", .buttons = "app1|app2|app3|voice|power", .camera = true,
      .storageSlot = DeviceStorageSlot5::memoryStick, .holdPresent = true, .holdSupported = true, .memoryStick = true},
     4 | 8 | 16 | 32 | 64 | 128, 512, 123000000},
    {deviceTypeClieTH55, "sony-clie-th55", "Sony CLIÉ TH55", DeviceGroup5::sonyClie, 200402,
     DeviceCohort5::clieHhe, DeviceSupport5::desktop, DeviceDetect5::clieHheSplit, 0x736f6e79 /* sony */, 0x61746f6d /* atom */,
     DeviceBoard5::sonyHhe, DeviceArt::th55,
     {.network = true, .keyboard = false, .serial = true, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true,
      .microphone = true, .irPhone = true, .ledColours = 3, .wifiOnlyNetwork = true},
     32u << 20, 0, 32u << 20, 32u << 20, DisplayMode::mode_320x480, 1u << 6, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .width = 320, .height = 480, .stripHeight = 54,
      .appNames = "Date Book|CLIE Memo|データ活用|CLIE Organizer", .buttons = "app1|app2|app3|app4|voice|power", .camera = true,
      .storageSlot = DeviceStorageSlot5::memoryStick, .holdPresent = true, .holdSupported = true, .sideTabWidth = 38, .memoryStick = true},
     4 | 8 | 16 | 32 | 64 | 128, 512, 123000000},
    {deviceTypeClieVZ90, "sony-clie-vz90", "Sony CLIÉ VZ90", DeviceGroup5::sonyClie, 200409,
     DeviceCohort5::clieHhe, DeviceSupport5::desktop, DeviceDetect5::clieHheSplit, 0x736f6e79 /* sony */, 0x616e6379 /* ancy */,
     DeviceBoard5::sonyHhe, DeviceArt::vz90,
     {.network = true, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = false, .sound = true,
      .microphone = false, .irPhone = true, .ledColours = 3, .wifiOnlyNetwork = true},
     23u << 20, 132u << 20, 64u << 20, 64u << 20, DisplayMode::mode_480x320, 1u << 10, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .width = 480, .height = 320, .stripHeight = 128,
      .appNames = "Movie|Music|データ活用|Photo", .buttons = "app1|app2|app3|app4|home|power",
      .storageSlot = DeviceStorageSlot5::memoryStick, .homeKey = f6Key5, .holdPresent = true, .holdSupported = true, .memoryStick = true},
     4 | 8 | 16 | 32 | 64 | 128, 512, 123000000},
    // The i.MX1 CLIÉs. The DAL sits at the start of the ROM and the card at 0x30000.
    {deviceTypeClieTJ25, "sony-clie-tj25", "Sony CLIÉ TJ25", DeviceGroup5::sonyClie, 200310,
     DeviceCohort5::clieTj, DeviceSupport5::desktop, DeviceDetect5::clieHheSplit, 0x736f6e79 /* sony */, 0x676f6861 /* goha */,
     DeviceBoard5::imx1ClieTj, DeviceArt::tj25,
     {.network = false, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = false, .sound = true, .irPhone = true, .ledColours = 3},
     16u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .setup = "clie-tj", .width = 320, .height = 320, .silkscreenHeight = 120, .stripHeight = 96,
      .appNames = "Date Book|Address|To Do|Memo Pad", .buttons = "left|right|app1|app2|app3|app4|home|menu|power|jog-up|jog-down|jog-press",
      .homeX = 20, .homeY = 340, .menuX = 20, .menuY = 406,
      .launcher = "tg50-clie", .storageSlot = DeviceStorageSlot5::memoryStick,
      .holdPresent = true, .holdSupported = true, .memoryStick = true},
     4 | 8 | 16 | 32 | 64 | 128, 1886, 196608000},
    {deviceTypeClieTJ35, "sony-clie-tj35", "Sony CLIÉ TJ35", DeviceGroup5::sonyClie, 200310,
     DeviceCohort5::clieTj, DeviceSupport5::desktop, DeviceDetect5::clieHheSplit, 0x736f6e79 /* sony */, 0x676f6b75 /* goku */,
     DeviceBoard5::imx1ClieTj, DeviceArt::tj35,
     {.network = false, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = false, .sound = true, .irPhone = true, .ledColours = 3},
     16u << 20, 0, 32u << 20, 32u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .setup = "clie-tj", .width = 320, .height = 320, .silkscreenHeight = 120, .stripHeight = 96,
      .appNames = "Date Book|Address|To Do|Memo Pad", .buttons = "left|right|app1|app2|app3|app4|home|menu|power|jog-up|jog-down|jog-press",
      .homeX = 20, .homeY = 340, .menuX = 20, .menuY = 406,
      .launcher = "tg50-clie", .storageSlot = DeviceStorageSlot5::memoryStick,
      .holdPresent = true, .holdSupported = true, .memoryStick = true},
     4 | 8 | 16 | 32 | 64 | 128, 1886, 196608000},
    {deviceTypeClieTJ27, "sony-clie-tj27", "Sony CLIÉ TJ27", DeviceGroup5::sonyClie, 200402,
     DeviceCohort5::clieTj, DeviceSupport5::desktop, DeviceDetect5::clieHheSplit, 0x736f6e79 /* sony */, 0x6c656961 /* leia */,
     DeviceBoard5::imx1ClieTj, DeviceArt::tj27,
     {.network = false, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = false, .sound = true, .irPhone = true, .ledColours = 3},
     16u << 20, 0, 32u << 20, 32u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .setup = "clie-tj", .width = 320, .height = 320, .silkscreenHeight = 120, .stripHeight = 110,
      .appNames = "Date Book|Address|To Do|Memo Pad", .buttons = "left|right|app1|app2|app3|app4|home|menu|power|jog-up|jog-down|jog-press",
      .homeX = 20, .homeY = 340, .menuX = 20, .menuY = 406, .camera = true,
      .launcher = "tg50-clie", .storageSlot = DeviceStorageSlot5::memoryStick,
      .holdPresent = true, .holdSupported = true, .memoryStick = true},
     4 | 8 | 16 | 32 | 64 | 128, 1886, 196608000},
    {deviceTypeClieTJ37, "sony-clie-tj37", "Sony CLIÉ TJ37", DeviceGroup5::sonyClie, 200402,
     DeviceCohort5::clieTj, DeviceSupport5::desktop, DeviceDetect5::clieHheSplit, 0x736f6e79 /* sony */, 0x6c756b65 /* luke */,
     DeviceBoard5::imx1ClieTj, DeviceArt::tj37,
     {.network = true, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = false, .sound = true, .irPhone = true, .ledColours = 3, .wifiOnlyNetwork = true},
     16u << 20, 0, 32u << 20, 32u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .setup = "clie-tj", .width = 320, .height = 320, .silkscreenHeight = 120, .stripHeight = 110,
      .appNames = "Date Book|Address|To Do|Memo Pad", .buttons = "left|right|app1|app2|app3|app4|home|menu|power|jog-up|jog-down|jog-press",
      .homeX = 20, .homeY = 340, .menuX = 20, .menuY = 406, .camera = true,
      .launcher = "tg50-clie", .storageSlot = DeviceStorageSlot5::memoryStick,
      .holdPresent = true, .holdSupported = true, .memoryStick = true},
     4 | 8 | 16 | 32 | 64 | 128, 1886, 196608000},
    // PXA250 with a built-in keyboard; unsupported transports stay disabled.
    {deviceTypeTG50, "sony-clie-tg50", "Sony CLIÉ TG50", DeviceGroup5::sonyClie, 200303, DeviceCohort5::tg50Nor, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::cardHeader, 0x736f6e79 /* sony */, 0x76726e61 /* vrna */,
     DeviceBoard5::pxa250SonyTG50, DeviceArt::tg50,
     {false, true, true, true, false, true, true, true, true, true, false, true},
     0xc70000, 0, 16u << 20, 16u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::smallAndBigCards, 0, 0x20000, false, 0, 0,
     {true, "tg50", 320, 320, 0, 260, "Date Book|Address|To Do|Memo Pad",
      "up|down|app1|app2|app3|app4|home|power", -1, -1, -1, -1, false, false, false, "", "tg50-clie",
      DeviceStorageSlot5::memoryStick, f6Key5, true, true, 38, true, true},
     4 | 8 | 16 | 32 | 64 | 128, 1886, 200000000},
    // The same ROM code and card IDs. A flat ROM is taken as an NX70V unless the NX60 is picked.
    clieNxProfile5(deviceTypeClieNX70V, "sony-clie-nx70v", "Sony CLIÉ NX70V", DeviceArt::nx70v),
    clieNxProfile5(deviceTypeClieNX60, "sony-clie-nx60", "Sony CLIÉ NX60", DeviceArt::nx60),
    clieNxProfile5(deviceTypeClieNX73V, "sony-clie-nx73v", "Sony CLIÉ NX73V", DeviceArt::nx73v,
                   200306, 0x746c646f /* tldo */, 32u << 20, 0xc0000, 16u << 20, 270),
    clieNxProfile5(deviceTypeClieNX80V, "sony-clie-nx80v", "Sony CLIÉ NX80V", DeviceArt::nx80v,
                   200306, 0x6d647264 /* mdrd */, 32u << 20, 0xc0000, 32u << 20, 270),
    clieNxProfile5(deviceTypeClieNZ90, "sony-clie-nz90", "Sony CLIÉ NZ90", DeviceArt::nz90,
                   200302, 0x67726e64 /* grnd */, 16u << 20, 0x20000, 16u << 20, 282),
    {deviceTypePilotProfessional, "pilot-professional", "PalmPilot Professional", DeviceGroup5::palmClassic, 199703,
     DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::pilotProfessional,
     {false, false, true, false, false, false, false, true, false, false, true},
     0, 0, 1u << 20, 1u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "palmpilot", 160, 160, 60, 54, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "palmpilot"},
     0, 0, 16580608},
    {deviceTypePilotPersonal, "pilot-personal", "PalmPilot Personal", DeviceGroup5::palmClassic, 199703,
     DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::pilotPersonal,
     {false, false, true, false, false, false, false, true, false, false, true},
     0, 0, 512u << 10, 512u << 10, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "palmpilot", 160, 160, 60, 54, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "palmpilot"},
     0, 0, 16580608},
    {deviceTypePilot1000, "pilot-1000", "Pilot 1000", DeviceGroup5::palmClassic, 199604,
     DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::pilot1000,
     {false, false, true, false, false, false, false, true, false, false, true},
     0, 0, 128u << 10, 128u << 10, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "pilot", 160, 160, 60, 54, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "pilot"},
     0, 0, 16580608},
    {deviceTypePilot5000, "pilot-5000", "Pilot 5000", DeviceGroup5::palmClassic, 199604,
     DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::pilot5000,
     {false, false, true, false, false, false, false, true, false, false, true},
     0, 0, 512u << 10, 512u << 10, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "pilot", 160, 160, 60, 54, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "pilot"},
     0, 0, 16580608},
    // The 2 MB upgrade card has its own infrared UART and Palm OS 3.0 ROM.
    {deviceTypePilot2MbUpgrade, "pilot-2mb-upgrade", "PalmPilot with 2 MB Upgrade", DeviceGroup5::palmClassic, 199803,
     DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::pilotProfessional,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iii", 160, 160, 60, 54, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "iii"},
     0, 0, 16580608},
    {deviceTypePilotOriginal2MbUpgrade, "pilot-original-2mb-upgrade", "Pilot 1000/5000 with 2 MB Upgrade",
     DeviceGroup5::palmClassic, 199803, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::pilot5000,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iii", 160, 160, 60, 54, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "iii"},
     0, 0, 16580608},
    // Palm III: the original 68328 board (not the EZ) with 2 MiB of RAM and OS 3.0 in flash. Its ROMs (header
    // version 2, 3 or 5 with no EZ flag) are told by the missing EZ flag and, from version 5, the HAL ID. Serial,
    // IrDA, piezo and the snap-on Palm III modem like the IIIx.
    {deviceTypePalmIII, "palm-iii", "Palm III", DeviceGroup5::palmClassic, 199803, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x72636b79 /* rcky */, DeviceBoard5::ez328, DeviceArt::iii,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iii", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "iii"},
     0, 0, 16580608},
    // DragonBall EZ with 4 MiB RAM and a 2 MiB flash part, run by frond-68k. Takes the IIIx 3.1 ROMs, the
    // generic OS 3.5 EZ ROMs and the IIIx/V 4.1 ROM. Piezo, serial, IrDA and the snap-on Palm III modem; nothing else
    // is on the device.
    // The desktop and Android run it in their 68k runners (frond-68k, libmain68k.so).
    {deviceTypeIIIx, "palm-iiix", "Palm IIIx", DeviceGroup5::palmClassic, 199902, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x73756d6f /* sumo */, DeviceBoard5::ez328, DeviceArt::iiix,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 4u << 20, 4u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "iiix"},
     0, 0, 16580608},
    // Palm IIIe: the IIIx board with 2 MiB of RAM and no flash. It has no ROM of its own; it runs the IIIx 3.1 ROM and
    // is picked by choosing the device, as the ROM can only say IIIx.
    {deviceTypeIIIe, "palm-iiie", "Palm IIIe", DeviceGroup5::palmClassic, 199907, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::iiie,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "iiix"},
     0, 0, 16580608},
    // Palm IIIxe: the IIIx board with 8 MiB of RAM. Its ROM header has no HAL ID, so it is picked by choosing the device.
    {deviceTypeIIIxe, "palm-iiixe", "Palm IIIxe", DeviceGroup5::palmClassic, 200002, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::iiixe,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "iiix"},
     0, 0, 16580608},
    {deviceTypeVisor, "visor", "Handspring Visor", DeviceGroup5::handspring, 199909,
     DeviceCohort5::ez68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::ez328, DeviceArt::visor,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true},
     0, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "visor", 160, 160, 60, 62, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 16580608},
    {deviceTypeVisorDeluxe, "visor-deluxe", "Handspring Visor Deluxe", DeviceGroup5::handspring, 199909,
     DeviceCohort5::ez68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::ez328, DeviceArt::visorDeluxe,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "visor", 160, 160, 60, 62, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 16580608},
    {deviceTypeVisorSolo, "visor-solo", "Handspring Visor Solo", DeviceGroup5::handspring, 199911,
     DeviceCohort5::ez68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::ez328, DeviceArt::visorSolo,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true},
     0, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "visor", 160, 160, 60, 62, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 16580608},
    {deviceTypeVisorPlatinum, "visor-platinum", "Handspring Visor Platinum", DeviceGroup5::handspring, 200010,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::visorPlatinum,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .irPhone = true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "visor", 160, 160, 60, 62, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeVisorEdge, "visor-edge", "Handspring Visor Edge", DeviceGroup5::handspring, 200103,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::visorEdge,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .irPhone = true, .ledColours = 1},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "visor", 160, 160, 60, 63, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeVisorPrism, "visor-prism", "Handspring Visor Prism", DeviceGroup5::handspring, 200010,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::visorPrism,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .irPhone = true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "visor", 160, 160, 60, 62, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeVisorNeo, "visor-neo", "Handspring Visor Neo", DeviceGroup5::handspring, 200109,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::visorNeo,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .irPhone = true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "visor", 160, 160, 60, 62, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeVisorPro, "visor-pro", "Handspring Visor Pro", DeviceGroup5::handspring, 200109,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::visorPro,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .irPhone = true},
     0, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "visor", 160, 160, 60, 62, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeTreo90, "treo-90", "Handspring Treo 90", DeviceGroup5::handspring, 200205,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k,
     0x68737072 /* hspr */, 0x73686570 /* shep */, DeviceBoard5::vz328, DeviceArt::treo90,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .irPhone = true, .ledColours = 1},
     0, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0x8000, false, 32u << 20, 1024ull << 20,
     {true, "treo90", 160, 160, 0, 107, "Date Book|Contacts|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, true, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeTreo180, "treo-180", "Handspring Treo 180", DeviceGroup5::handspring, 200202,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::treo180,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true, .ledColours = 3,
      .vibrate = true},
     0, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0x8000, false, 0, 0,
     {true, "treo180", 160, 160, 0, 107, "Phone|Date Book|Blazer|SMS",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeTreo180g, "treo-180g", "Handspring Treo 180g", DeviceGroup5::handspring, 200202,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::treo180g,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true, .ledColours = 3,
      .vibrate = true},
     0, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0x8000, false, 0, 0,
     {true, "treo180g", 160, 160, 60, 39, "Phone|Date Book|Blazer|SMS",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeTreo270, "treo-270", "Handspring Treo 270", DeviceGroup5::handspring, 200205,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::treo270,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true, .ledColours = 3,
      .vibrate = true},
     0, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0x8000, false, 0, 0,
     {true, "treo270", 160, 160, 0, 107, "Phone|Date Book|Blazer|SMS",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    {deviceTypeTreo300, "treo-300", "Handspring Treo 300", DeviceGroup5::handspring, 200208,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::vz328, DeviceArt::treo300,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true, .ledColours = 3,
      .vibrate = true},
     0, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0x8000, false, 0, 0,
     {true, "treo300", 160, 160, 0, 107, "Phone|Date Book|Blazer|SMS",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, false, false, "", "visor"},
     0, 0, 33161216},
    // Palm V: 2 MiB of RAM, the IIIx peripherals (the snap-on modem is the Palm V one) and no power key in the bar.
    {deviceTypeV, "palm-v", "Palm V", DeviceGroup5::palmClassic, 199902, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::v,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, false, false, "", "iiix"},
     0, 0, 16580608},
    // Palm Vx: the V with 8 MiB of RAM.
    {deviceTypeVx, "palm-vx", "Palm Vx", DeviceGroup5::palmClassic, 199910, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::vx,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, false, false, "", "iiix"},
     0, 0, 20250624},  // the Vx ROMs set the PLL to 20.25 MHz
    // Palm m100: 2 MiB of RAM, serial cradle and infrared. The ROM is told by its clock database (no HAL ID in the header).
    {deviceTypeM100, "palm-m100", "Palm m100", DeviceGroup5::palmClassic, 200008, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::m100,
     {false, false, true, false, false, true, false, true, false, false, false, true},
     0, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix", 160, 160, 60, 77, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, false, false, "", "iiix"},
     0, 0, 16580608},
    // Palm m105: the m100 with 8 MiB of RAM. Its ROM looks like the m100's, so it is picked by choosing the device.
    {deviceTypeM105, "palm-m105", "Palm m105", DeviceGroup5::palmClassic, 200103, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0, 0, DeviceBoard5::ez328, DeviceArt::m105,
     {false, false, true, false, false, true, false, true, false, false, false, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix", 160, 160, 60, 77, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, false, false, "", "iiix"},
     0, 0, 16580608},
    // Palm m125: DragonBall VZ with 8 MiB of RAM, one SD/MMC slot, serial and USB HotSync on the Universal
    // Connector and infrared. Power is on the top edge, outside the bar.
    {deviceTypeM125, "palm-m125", "Palm m125", DeviceGroup5::palmClassic, 200109, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x76737475 /* vstu */, DeviceBoard5::vz328, DeviceArt::m125,
     {false, false, true, true, false, true, false, true, false, false, true, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "iiix", 160, 160, 60, 77, "Date Book|Address|To Do List|Note Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, true, false, "", "iiix"},
     0, 0, 33161216},
    // Palm m500: the m125's board with the m515's keys, 8 MiB of RAM and the same slot and connector.
    {deviceTypeM500, "palm-m500", "Palm m500", DeviceGroup5::palmClassic, 200104, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x7674726e /* vtrn */, DeviceBoard5::vz328, DeviceArt::m500,
     {false, false, true, true, false, true, false, true, false, false, true, true, false, false, false, 1, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "iiix", 160, 160, 60, 50, "Date Book|Address|To Do List|Note Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, true, false, "", "iiix"},
     0, 0, 33161216},
    // IBM WorkPad c500: an m500 sold by IBM. Its ROM has the m500's HAL ID, so it is picked by choosing the device.
    {deviceTypeC500, "ibm-workpad-c500", "IBM WorkPad c500", DeviceGroup5::ibm, 200105, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::none, 0x70616c6d /* palm */, 0x7674726e /* vtrn */, DeviceBoard5::vz328, DeviceArt::c500,
     {false, false, true, true, false, true, false, true, false, false, true, true, false, false, false, 1, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "iiix", 160, 160, 60, 50, "Date Book|Address|To Do List|Note Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, true, false, "", "iiix"},
     0, 0, 33161216},
    // Palm IIIc: the EZ board with 8 MiB of RAM and a colour STN panel on Epson's SED1375 controller, picked by
    // its HAL ID. Serial cradle, IrDA, piezo and the snap-on modem like the IIIx.
    {deviceTypeIIIc, "palm-iiic", "Palm IIIc", DeviceGroup5::palmClassic, 200002, DeviceCohort5::ez68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x6173746e /* astn */, DeviceBoard5::ez328, DeviceArt::iiic,
     {false, false, true, false, false, true, false, true, false, false, true, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix", 160, 160, 60, 48, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "iiix"},
     0, 0, 20250624},  // the IIIc ROM sets the PLL to 20.25 MHz
    // Palm m505: the m500 with a colour reflective TFT on Epson's SED1376 controller, 8 MiB of RAM.
    {deviceTypeM505, "palm-m505", "Palm m505", DeviceGroup5::palmClassic, 200105, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x65637479 /* ecty */, DeviceBoard5::vz328, DeviceArt::m505,
     {false, false, true, true, false, true, false, true, false, false, true, true, false, false, false, 1, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "iiix", 160, 160, 60, 50, "Date Book|Address|To Do List|Note Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, true, false, "", "iiix"},
     0, 0, 33161216},
    // Palm m515: the m505 with a brighter colour TFT and 16 MiB of RAM.
    {deviceTypeM515, "palm-m515", "Palm m515", DeviceGroup5::palmClassic, 200203, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x766c6974 /* vlit */, DeviceBoard5::vz328, DeviceArt::m515,
     {false, false, true, true, false, true, false, true, false, false, true, true, false, false, false, 1, true},
     0, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "iiix", 160, 160, 60, 50, "Date Book|Address|To Do List|Note Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, true, false, "", "iiix"},
     0, 0, 33161216},
    // Palm m130: the m125's keys with a colour STN panel on a MediaQ MQ1100, 8 MiB of RAM and an SD/MMC slot.
    {deviceTypeM130, "palm-m130", "Palm m130", DeviceGroup5::palmClassic, 200203, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x76686273 /* vhbs */, DeviceBoard5::vz328, DeviceArt::m130,
     {false, false, true, true, false, true, false, true, false, false, true, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "iiix", 160, 160, 60, 77, "Date Book|Address|To Do List|Note Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, true, false, "", "iiix"},
     0, 0, 33161216},
    // Palm m520: an unreleased m515 with a 320x320 colour panel on a MediaQ MQ1100 and 16 MiB of RAM.
    {deviceTypeM520, "palm-m520", "Palm m520", DeviceGroup5::palmClassic, 200212, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x70616c6d /* palm */, 0x7366676f /* sfgo */, DeviceBoard5::vz328, DeviceArt::m520,
     {false, false, true, true, false, true, false, true, false, false, true, true, false, false, false, 1, true},
     0, 0, 16u << 20, 16u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "iiix-hires", 320, 320, 120, 100, "Date Book|Address|To Do List|Note Pad",
      "up|down|app1|app2|app3|app4", -1, -1, -1, -1, false, true, false, "", "iiix-hires"},
     0, 0, 33161216},
    // Dana uses its built-in keyboard and two independent SD/MMC slots. Its IR phone needs a new Modem via
    // Infrared connection, as the ROM's own Infrared connection is to a PC.
    {deviceTypeDana, "alphasmart-dana", "AlphaSmart Dana", DeviceGroup5::alphaSmart, 200206, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x61736d74 /* asmt */, 0x44616e61 /* Dana */,
     DeviceBoard5::vz328, DeviceArt::none, {false, true, false, false, false, true, false, true, false, false, false, true, true, true, false, 3},
     6u << 20, 0, 8u << 20, 8u << 20, DisplayMode::mode_560x160, 1u << 9, false,
     DeviceNorLayout5::any, 0, 0x8000, false, 32u << 20, 2048ull << 20,
     {true, "dana", 560, 160, 0, 0, "", "", -1, -1, -1, -1, false, true, false, "", "dana"},
     0, 0, 33161216},
    // The Dana board with 16 MiB and built-in Wi-Fi, on the same ROM: the core makes the ROM's serial
    // number token read as a Wireless one. The USB host port takes the printer only, as the module
    // already gives it Wi-Fi.
    {deviceTypeDanaWireless, "alphasmart-dana-wireless", "AlphaSmart Dana Wireless", DeviceGroup5::alphaSmart, 200309, DeviceCohort5::vz68k,
     DeviceSupport5::experimentalDesktop, DeviceDetect5::none, 0x61736d74 /* asmt */, 0x44616e61 /* Dana */,
     DeviceBoard5::vz328, DeviceArt::none, {false, true, false, false, false, true, false, true, false, false, false, true, true, false, true, 3},
     6u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_560x160, 1u << 9, false,
     DeviceNorLayout5::any, 0, 0x8000, false, 32u << 20, 2048ull << 20,
     {true, "dana", 560, 160, 0, 0, "", "", -1, -1, -1, -1, false, true, false, "", "dana"},
     0, 0, 33161216},
    // Both models use the same ROM; the header inspector defaults to the Zodiac 2.
    zodiacProfile5(deviceTypeZodiac2, "tapwave-zodiac-2", "Tapwave Zodiac 2", 200310, 128u << 20),
    zodiacProfile5(deviceTypeZodiac1, "tapwave-zodiac-1", "Tapwave Zodiac 1", 200310, 32u << 20),

    // Sony CLIE T415: DragonBall VZ with 8 MiB of RAM, a 320x320 16-grey panel and the silkscreen below it,
    // a classic Memory Stick slot (4 to 128 MB, no Pro), IrDA, USB cradle and Sony FM and ADPCM sound.
    {deviceTypeT415, "sony-clie-t415", "Sony CLIÉ T415", DeviceGroup5::sonyClie, 200111, DeviceCohort5::vz68k, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::romHeader68k, 0x736f6e79 /* sony */, 0x766e6365 /* vnce */, DeviceBoard5::vz328, DeviceArt::t415,
     {false, false, true, true, false, true, false, true, false, false, false, true, false, false, false, 3, true},
     0, 0, 8u << 20, 8u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "iiix-hires", 320, 320, 128, 86, "Date Book|Address|To Do|Memo Pad",
      "up|down|app1|app2|app3|app4|jog-up|jog-down|jog-press|back", -1, -1, -1, -1, false, false, false, "", "iiix-hires",
      DeviceStorageSlot5::memoryStick, 0, false, false, 38, true},
     4 | 8 | 16 | 32 | 64 | 128, 0, 33161216},
    clieDragonBallProfile5(deviceTypeClieS300, "sony-clie-s300", "Sony CLIÉ S300", 200009, DeviceArt::s300,
                           0, 8, 0x190000),
    clieDragonBallProfile5(deviceTypeClieS320, "sony-clie-s320", "Sony CLIÉ S320", 200107, DeviceArt::s320,
                           0x6e617363, 8, 0x2d0000),
    clieDragonBallProfile5(deviceTypeClieS360, "sony-clie-s360", "Sony CLIÉ S360", 200201, DeviceArt::s360,
                           0x6e617332, 16, 0x2c8000),
    clieDragonBallProfile5(deviceTypeClieN600C, "sony-clie-n600c", "Sony CLIÉ N600C", 200106, DeviceArt::n600c,
                           0x7973746e, 8, 0x360000),
    clieDragonBallProfile5(deviceTypeClieN610C, "sony-clie-n610c", "Sony CLIÉ N610C", 200107, DeviceArt::n610c,
                           0x7973746e, 8, 0x360000),
    clieDragonBallProfile5(deviceTypeClieT600C, "sony-clie-t600c", "Sony CLIÉ T600C", 200111, DeviceArt::t600c,
                           0x6d646e61, 16, 0x360000),
    clieDragonBallProfile5(deviceTypeClieT615C, "sony-clie-t615c", "Sony CLIÉ T615C", 200201, DeviceArt::t615c,
                           0x6d646e61, 16, 0x400000),
    clieDragonBallProfile5(deviceTypeClieT625C, "sony-clie-t625c", "Sony CLIÉ T625C", 200202, DeviceArt::t625c,
                           0x6d646e61, 16, 0x400000),
    clieDragonBallProfile5(deviceTypeClieSJ22, "sony-clie-sj22", "Sony CLIÉ SJ22", 200303, DeviceArt::sj22,
                           0x676c7073, 16, 0x800000),
    {deviceTypeClieSL10, "sony-clie-sl10", "Sony CLIÉ SL10", DeviceGroup5::sonyClie, 200209,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0x736f6e79, 0x66727461,
     DeviceBoard5::vz328, DeviceArt::sl10,
     {false, false, true, true, false, true, false, true, false, false, false, true},
     4u << 20, 0, 8u << 20, 8u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "classic-hires", 320, 320, 128, 92, "Date Book|Address|To Do|Memo Pad",
      "up|down|app1|app2|app3|app4|jog-up|jog-down|jog-press|back", -1, -1, -1, -1, false, false, false, "", "classic-hires",
      DeviceStorageSlot5::memoryStick, 0, false, false, 38, true},
     4 | 8 | 16 | 32 | 64 | 128, 0, 33161216},
    {deviceTypePalmVII, "palm-vii", "Palm VII", DeviceGroup5::palmClassic, 199905,
     DeviceCohort5::ez68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0, 0,
     DeviceBoard5::ez328, DeviceArt::palmVII,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .modem = true},
     2u << 20, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "palm-wireless", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power|antenna", -1, -1, -1, -1, false, false, false, "", "iii"},
     0, 0, 16580608},
    {deviceTypePalmVIIEZ, "palm-vii-ez", "Palm VII EZ", DeviceGroup5::palmClassic, 199905,
     DeviceCohort5::ez68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0, 0,
     DeviceBoard5::ez328, DeviceArt::palmVII,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .modem = true},
     2u << 20, 0, 2u << 20, 2u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "palm-wireless", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power|antenna", -1, -1, -1, -1, false, false, false, "", "iii"},
     0, 0, 16580608},
    {deviceTypePalmVIIx, "palm-viix", "Palm VIIx", DeviceGroup5::palmClassic, 200008,
     DeviceCohort5::ez68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0, 0,
     DeviceBoard5::ez328, DeviceArt::palmVIIx,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .modem = true, .irPhone = true},
     2u << 20, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "palm-wireless", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power|antenna", -1, -1, -1, -1, false, false, false, "", "iii"},
     0, 0, 20054016},
    {deviceTypePalmI705, "palm-i705", "Palm i705", DeviceGroup5::palmClassic, 200201,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0x70616c6d, 0x736b7977,
     DeviceBoard5::vz328, DeviceArt::palmI705,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .modem = true, .irPhone = true, .ledColours = 3, .vibrate = true},
     4u << 20, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2ull << 30,
     {true, "palm-wireless", 160, 160, 60, 58, "Date Book|Address|Web|MultiMail",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, true, false, "", "iii"},
     0, 0, 33161216},
    {deviceTypeAcerS11, "acer-s11", "Acer s11", DeviceGroup5::palmClassic, 200203,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0x61636572, 0x6d6f6d6f,
     DeviceBoard5::vz328, DeviceArt::acerS11,
     {.network = false, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true, .ledColours = 1},
     3u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "classic", 160, 160, 70, 58, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power|voice", -1, -1, -1, -1, false, false, false, "", "iii",
      DeviceStorageSlot5::memoryStick, 0, false, false, 0, true},
     4 | 8 | 16 | 32 | 64 | 128, 0, 33161216},
    {deviceTypeTrgPro, "trgpro", "TRGpro", DeviceGroup5::palmClassic, 199911,
     DeviceCohort5::ez68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0, 0,
     DeviceBoard5::ez328, DeviceArt::trgPro,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .irPhone = true},
     0x250000, 0, 8u << 20, 8u << 20, DisplayMode::mode_160x160, 1u << 1, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 512u << 20,
     {true, "classic", 160, 160, 60, 55, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power", -1, -1, -1, -1, false, false, false, "", "iii",
      DeviceStorageSlot5::pcCard},
     0, 0, 16580608},
    {deviceTypeHandEra330, "handera-330", "HandEra 330", DeviceGroup5::palmClassic, 200104,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0x74726770, 0x74726732,
     DeviceBoard5::vz328, DeviceArt::handera330,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true},
     0x1f8000, 0, 8u << 20, 8u << 20, DisplayMode::mode_240x320, 1u << 4, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2ull << 30,
     {true, "handera-330", 240, 320, 0, 92, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power|jog-up|jog-down|jog-press|back",
      -1, -1, -1, -1, false, true, false, "", "handera-330", DeviceStorageSlot5::sd, 0, false, false, 38, true},
     0, 0, 33161216},
    {deviceTypeLegendP168, "legend-p168", "Legend P168", DeviceGroup5::palmClassic, 200304,
     DeviceCohort5::sz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0x6c676e64, 0x70313638,
     DeviceBoard5::sz328, DeviceArt::legendP168,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
      .infrared = false, .bluetooth = false, .sound = true, .microphone = true},
     8u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_240x320, 1u << 4, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2ull << 30,
     {true, "legend-p168", 240, 320, 0, 84, "Date Book|Address|To Do List|Memo Pad",
      "up|down|app1|app2|app3|app4|power|jog-up|jog-down|jog-press",
      -1, -1, -1, -1, false, true, false, "", "legend-p168", DeviceStorageSlot5::sd, 0, true, true, 38, true},
     0, 0, 66292851},
    clieSzProfile5(deviceTypeClieNR70V, "sony-clie-nr70v", "Sony CLIÉ NR70V", 200204, 0x72647764, true),
    clieSzProfile5(deviceTypeClieNR70, "sony-clie-nr70", "Sony CLIÉ NR70", 200204, 0x72647764, true),
    clieSzProfile5(deviceTypeClieT650C, "sony-clie-t650c", "Sony CLIÉ T650C", 200207, 0x6e706c73, false),
    clieSzProfile5(deviceTypeClieT675C, "sony-clie-t675c", "Sony CLIÉ T675C", 200207, 0x6e706c73, false),
    clieSzProfile5(deviceTypeClieSJ33, "sony-clie-sj33", "Sony CLIÉ SJ33", 200302, 0x6d636e64, false),
    clieN7xxProfile5(deviceTypeClieN700C, "sony-clie-n700c", "Sony CLIÉ N700C", 200104, 0x340000),
    clieN7xxProfile5(deviceTypeClieN710C, "sony-clie-n710c", "Sony CLIÉ N710C", 200106, 0x400000),
    clieN7xxProfile5(deviceTypeClieN770C, "sony-clie-n770c", "Sony CLIÉ N770C", 200109, 0x3d8000),
    {deviceTypePalmTungstenW, "palm-tungsten-w", "Palm Tungsten W", DeviceGroup5::palmClassic, 200302,
     DeviceCohort5::vz68k, DeviceSupport5::desktop, DeviceDetect5::romHeader68k, 0x70616c6d, 0x61746c63,
     DeviceBoard5::vz328, DeviceArt::tungstenW,
     {.network = true, .keyboard = true, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .ledColours = 3, .vibrate = true},
     0x5f0000, 0, 16u << 20, 16u << 20, DisplayMode::mode_320x320, 1u << 5, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2ull << 30,
     {true, "tungsten-w", 320, 320, 0, 214, "Date Book|Address|Messages|Browser",
      "up|down|left|right|centre|app1|app2|app3|app4|power", -1, -1, -1, -1, false, true, false, "",
      "classic-hires"},
     0, 0, 33161216},
    // The iPAQ 210 boots from its 256 MiB NAND, with spare, and has 128 MiB DDR.
    {deviceTypeIpaq210, "hp-ipaq-210", "HP iPAQ 210", DeviceGroup5::hp, 200801, DeviceCohort5::ipaq210Nand,
     DeviceSupport5::experimentalDesktop, DeviceDetect5::ipaq210Update, 0, 0, DeviceBoard5::pxa310Ipaq210,
     DeviceArt::hpIpaq210, {true, false, false, true, false, false, true, true, true, false, false, false, false, false, false, 3, false, true}, 0, 2112u * 64 * 2048, 128u << 20, 128u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 32ull << 30,
     {true, "ipaq210", 480, 640, 0, 176, "Calendar|Start|OK|Messaging",
      "app1|app2|app3|app4|up|down|left|right|centre|power|voice", -1, -1, -1, -1, false, true, false, "", "ipaq210"},
     0, 0, 624000000},
    // HP iPAQ rx1950 (Windows Mobile 5): a Samsung S3C2442 (ARM920T) at 300 MHz, 32 MB of SDRAM, 64 MB of NAND,
    // a 240x320 colour panel, an SD slot (cards up to 2 GB, no SDHC in WM5), 802.11b Wi-Fi, IrDA, USB (device),
    // serial on the connector and sound with a microphone (a UDA1380 codec). Wi-Fi (an ACX100) reaches the Frond
    // access point in the Virtual Wi-Fi network mode. IrDA is UART2 in IrDA mode and serial the connector's UART0.
    // USB is WM5's RNDIS function (03F0:1C1D) on Frond's RNDIS host, with ActiveSync's connections going to the
    // desktop's sync program. The charge LED shows green, red or amber. The NOR is HP's bootloader (CEBL.nbf) and the NAND the flash made from it and
    // CEOS.nbf at import.
    {deviceTypeRx1950, "hp-ipaq-rx1950", "HP iPAQ rx1950", DeviceGroup5::hp, 200509, DeviceCohort5::rx1950Nand, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::norSize, 0, 0, DeviceBoard5::s3c2442Rx1950, DeviceArt::hpIpaqRx1950,
     {true, false, true, true, false, true, false, true, true, false, false, true, false, false, false, 3, false, true},
     264794, 69206016, 32u << 20, 32u << 20, DisplayMode::mode_240x320, 1u << 4, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 240, 320, 0, 106, "Calendar|Contacts|Inbox|Wireless",
      "app1|app2|app3|app4|up|down|left|right|centre|power", -1, -1, -1, -1, false, true},
     0, 0, 296352000},
    // HP iPAQ rx5915 (Windows Mobile 5): a Samsung S3C2442A at 400 MHz, 64 MB of SDRAM and an M-Systems mDOC, a
    // 240x320 panel, an SD slot, Wi-Fi, Bluetooth, GPS, USB (device) and sound. No infrared and no camera. The ROM
    // is the DSK1 dump (rx5915_image.h).
    {deviceTypeRx5915, "hp-ipaq-rx5915", "HP iPAQ rx5915", DeviceGroup5::hp, 200609, DeviceCohort5::rx5915Mdoc,
     DeviceSupport5::desktop, DeviceDetect5::rx5915Disk, 0, 0, DeviceBoard5::s3c2442Rx5915, DeviceArt::hpIpaqRx5915,
     {.network = true, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = false,
      .bluetooth = true, .sound = true, .microphone = true, .ledColours = 3, .wifiOnlyNetwork = true},
     0, 0, 64u << 20, 64u << 20, DisplayMode::mode_320x240, 1u << int(DisplayMode::mode_320x240), false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {.available = true, .setup = "rx5915", .width = 320, .height = 240, .appNames = "Quick Launch|Navigation|Media Player|Rotate",
      .buttons = "app1|app2|app3|app4|up|down|left|right|centre|home|back|power|voice",
      .sdSlot = true, .launcher = "rx5915", .storageSlot = DeviceStorageSlot5::sd, .homeKey = f6Key5},
     0, 0, 400000000, false, 3},
    {deviceTypeNokia770, "nokia-770", "Nokia 770", DeviceGroup5::nokia, 200511,
     DeviceCohort5::nokia770Nand, DeviceSupport5::experimentalDesktop,
     DeviceDetect5::nokia770Nand, 0, 0, DeviceBoard5::omap1710Nokia770, DeviceArt::nokia770,
     {.network = true, .keyboard = false, .serial = false, .usb = true, .fastAudio = false,
      .infrared = false, .bluetooth = true, .sound = true, .microphone = true, .wifiOnlyNetwork = true},
     0, nokia770NandBytes5, 64u << 20, 64u << 20, DisplayMode::mode_800x480, 1u << 23, false,
     DeviceNorLayout5::any, 0, 0, false, 8u << 20, 1ull << 30,
     {.available = true, .setup = "nokia-770", .width = 800, .height = 480,
      .appNames = "Menu|Full screen|Zoom in|Zoom out",
      .buttons = "up|down|left|right|centre|back|app1|app2|app3|app4|home|power",
      .launcher = "nokia-770", .storageSlot = DeviceStorageSlot5::mmc, .homeKey = f6Key5, .sideTabWidth = 182},
     0, 0, 252000000},
    {deviceTypeNokiaN800, "nokia-n800", "Nokia N800", DeviceGroup5::nokia, 200701,
     DeviceCohort5::nokiaN8x0OneNand, DeviceSupport5::desktop,
     DeviceDetect5::nokiaN8x0OneNand, 0, 0, DeviceBoard5::omap2420NokiaN8x0, DeviceArt::nokiaN800,
     {.network = true, .keyboard = false, .serial = false, .usb = true, .fastAudio = false,
      .infrared = false, .bluetooth = true, .sound = true, .microphone = true, .wifiOnlyNetwork = true},
     0, nokiaN8x0OneNandBytes5, 128u << 20, 128u << 20, DisplayMode::mode_800x480, 1u << 23, false,
     DeviceNorLayout5::any, 0, 0, false, 8u << 20, 32ull << 30,
     {.available = true, .setup = "nokia-n800", .width = 800, .height = 480,
      .appNames = "Menu|Full screen|Zoom in|Zoom out",
      .buttons = "up|down|left|right|centre|back|app1|app2|app3|app4|home|power",
      .sdSlot = true, .camera = true, .launcher = "nokia-n800", .storageSlot = DeviceStorageSlot5::sd, .homeKey = f6Key5,
      .sideTabWidth = 182},
     0, 0, 330000000},
    {deviceTypeNokiaN810, "nokia-n810", "Nokia N810", DeviceGroup5::nokia, 200711,
     DeviceCohort5::nokiaN8x0OneNand, DeviceSupport5::desktop,
     DeviceDetect5::nokiaN8x0OneNand, 0, 0, DeviceBoard5::omap2420NokiaN8x0, DeviceArt::nokiaN810,
     {.network = true, .keyboard = true, .serial = false, .usb = true, .fastAudio = false,
      .infrared = false, .bluetooth = true, .sound = true, .microphone = true, .wifiOnlyNetwork = true},
     0, nokiaN8x0OneNandBytes5, 128u << 20, 128u << 20, DisplayMode::mode_800x480, 1u << 23, false,
     DeviceNorLayout5::any, 0, 0, false, 8u << 20, 32ull << 30,
     {.available = true, .setup = "nokia-n810", .width = 800, .height = 480,
      .appNames = "Menu|Full screen|Zoom in|Zoom out",
      .buttons = "up|down|left|right|centre|back|app1|app2|app3|app4|home|power",
      .sdSlot = true, .camera = true, .launcher = "nokia-n810", .storageSlot = DeviceStorageSlot5::sd, .homeKey = f6Key5,
      .sideTabWidth = 70},
     0, 0, 330000000},
    {deviceTypeNokiaN900, "nokia-n900", "Nokia N900", DeviceGroup5::nokia, 200911,
     DeviceCohort5::nokiaN900OneNand, DeviceSupport5::desktop,
     DeviceDetect5::nokiaN900OneNand, 0, 0, DeviceBoard5::omap3430NokiaN900, DeviceArt::nokiaN900,
     {.network = true, .keyboard = true, .serial = false, .usb = true, .fastAudio = false,
      .infrared = false, .bluetooth = true, .sound = true, .microphone = true, .wifiOnlyNetwork = true},
     0, nokiaN900OneNandBytes5, 256u << 20, 256u << 20, DisplayMode::mode_800x480, 1u << 23, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 32ull << 30,
     {.available = true, .setup = "nokia-n900", .width = 800, .height = 480,
      .appNames = "Volume down|Volume up|Camera focus|Shutter",
      .buttons = "up|down|left|right|app1|app2|app3|app4|power",
      .sdSlot = true, .camera = true, .launcher = "nokia-n900", .storageSlot = DeviceStorageSlot5::sd},
     0, 0, 500000000},
    {deviceTypeNewtonNotepad, "newton-notepad", "Apple Newton Notepad", DeviceGroup5::newton, 199200,
     DeviceCohort5::newtonRom, DeviceSupport5::staged, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonA, DeviceArt::none, {},
     4u << 20, 0, 640u << 10, 640u << 10, DisplayMode::mode_336x240, 1u << unsigned(DisplayMode::mode_336x240), false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.width = 336, .height = 240},
     0, 0, 20000000},
    {deviceTypeNewtonOmp, "newton-omp", "Apple MessagePad / MessagePad 100", DeviceGroup5::newton, 199308,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonA, DeviceArt::newtonOmp, {false, false, true, false, false, true, false, true},
     4u << 20, 0, 640u << 10, 640u << 10, DisplayMode::mode_336x240, 1u << unsigned(DisplayMode::mode_336x240), false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 240, .height = 336},
     0, 0, 20000000},
    {deviceTypeSharpPi7000, "sharp-pi7000", "Sharp ExpertPad PI-7000", DeviceGroup5::newton, 199300,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonA, DeviceArt::sharpPi7000, {false, false, false, false, false, false, false, false},
     4u << 20, 0, 640u << 10, 640u << 10, DisplayMode::mode_336x240, 1u << unsigned(DisplayMode::mode_336x240), false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 240, .height = 336, .sideTabWidth = 12},
     0, 0, 20000000},
    {deviceTypeSiemensNotePhone, "siemens-notephone", "Siemens NotePhone", DeviceGroup5::newton, 199400,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonA, DeviceArt::siemensNotePhone, {false, false, false, false, false, false, false, false},
     4u << 20, 0, 640u << 10, 640u << 10, DisplayMode::mode_336x240, 1u << unsigned(DisplayMode::mode_336x240), false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 240, .height = 336},
     0, 0, 20000000},
    {deviceTypeNewtonMp110, "newton-mp110", "Apple MessagePad 110", DeviceGroup5::newton, 199403,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonB, DeviceArt::newtonMp110, {false, false, false, false, false, false, false, false},
     4u << 20, 0, 1024u << 10, 1024u << 10, DisplayMode::mode_320x240, 1u << 20, false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 240, .height = 320},
     0, 0, 20000000},
    {deviceTypeNewtonMp120, "newton-mp120", "Apple MessagePad 120", DeviceGroup5::newton, 199410,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonB, DeviceArt::newtonMp120, {false, false, true, false, false, false, false, false},
     4u << 20, 0, 1024u << 10, 2048u << 10, DisplayMode::mode_320x240, 1u << 20, false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 240, .height = 320},
     0, 0, 20000000},
    {deviceTypeMotorolaMarco, "motorola-marco", "Motorola Marco", DeviceGroup5::newton, 199501,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonB, DeviceArt::motorolaMarco, {false, false, false, false, false, false, false, false},
     4u << 20, 0, 1024u << 10, 1024u << 10, DisplayMode::mode_320x240, 1u << 20, false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 240, .height = 320},
     0, 0, 20000000},
    {deviceTypeNewtonLindy, "newton-lindy", "Apple Newton Lindy", DeviceGroup5::newton, 199500,
     DeviceCohort5::newtonRom, DeviceSupport5::staged, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonB, DeviceArt::none, {},
     8u << 20, 0, 1024u << 10, 2560u << 10, DisplayMode::mode_320x240, 1u << 20, false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.width = 320, .height = 240},
     0, 0, 20000000},
    {deviceTypeNewtonMp130, "newton-mp130", "Apple MessagePad 130", DeviceGroup5::newton, 199603,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonB, DeviceArt::newtonMp130, {false, false, true, false, false, false, false, false},
     8u << 20, 0, 2560u << 10, 2560u << 10, DisplayMode::mode_320x240, 1u << 20, false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 240, .height = 320},
     0, 0, 20000000},
    {deviceTypeNewtonJ1, "newton-j1", "Apple Newton J1 Armistice", DeviceGroup5::newton, 0,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::newtonA, DeviceArt::newtonOmp, {},
     4u << 20, 0, 640u << 10, 640u << 10, DisplayMode::mode_336x240, 1u << unsigned(DisplayMode::mode_336x240), false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 240, .height = 336},
     0, 0, 20000000},
    {deviceTypeEmate300, "apple-emate300", "Apple eMate 300", DeviceGroup5::newton, 199703,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::voyager, DeviceArt::emate300, {false, true, true, false, false, true, false, true},
     8u << 20, 0, 1024u << 10, 1024u << 10, DisplayMode::mode_480x320, 1u << 10, false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 480, .height = 320},
     0, 0, 25000000},
    {deviceTypeNewtonMp2000, "newton-mp2000", "Apple MessagePad 2000", DeviceGroup5::newton, 199703,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::voyager, DeviceArt::newtonMp2x00, {false, false, true, false, false, false, false, false},
     8u << 20, 0, 1024u << 10, 1024u << 10, DisplayMode::mode_320x480, 1u << 6, false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 320, .height = 480, .sideTabWidth = 40},
     0, 0, 160000000},
    {deviceTypeNewtonMp2100, "newton-mp2100", "Apple MessagePad 2100", DeviceGroup5::newton, 199711,
     DeviceCohort5::newtonRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::newtonRom, 0, 0,
     DeviceBoard5::voyager, DeviceArt::newtonMp2x00, {false, false, false, false, false, false, false, false},
     8u << 20, 0, 4096u << 10, 4096u << 10, DisplayMode::mode_320x480, 1u << 6, false,
     DeviceNorLayout5::any, 0, 0, false, 512, UINT64_MAX, {.available = true, .width = 320, .height = 480, .sideTabWidth = 40},
     0, 0, 162000000},
    {deviceTypeA300, "sharp-zaurus-sl-a300", "Sharp Zaurus SL-A300", DeviceGroup5::sharp, 200207,
     DeviceCohort5::a300Nor, DeviceSupport5::experimentalDesktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa210A300, DeviceArt::a300, {.network = false, .keyboard = false, .serial = false, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true},
     16u << 20, 0, 64u << 20, 64u << 20, DisplayMode::mode_240x320, 1u << 4, false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {.available = true, .setup = "zaurus-a300", .width = 240, .height = 320, .sdSlot = true, .launcher = "zaurus-a300"},
     0, 0, 199065600},
    {deviceTypeSpitz, "sharp-zaurus-sl-c3000", "Sharp Zaurus SL-C3000", DeviceGroup5::sharp, 200411,
     DeviceCohort5::spitzNand, DeviceSupport5::experimentalDesktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa270Spitz, DeviceArt::none, {true, true, false, true, false, true, false, true, true, false, false, true},
     8u << 20, 528u * 32 * 1024, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Mail|Menu",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power",
      -1, -1, -1, -1, false, true},
     0, 0, 416000000},
    {deviceTypeAkita, "sharp-zaurus-sl-c1000", "Sharp Zaurus SL-C1000", DeviceGroup5::sharp, 200503,
     DeviceCohort5::spitzNand, DeviceSupport5::experimentalDesktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa270Spitz, DeviceArt::none, {true, true, false, true, false, true, false, true, true, false, false, true},
     8u << 20, 2112u * 64 * 1024, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Mail|Menu",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power",
      -1, -1, -1, -1, false, true},
     0, 0, 416000000},
    {deviceTypeBorzoi, "sharp-zaurus-sl-c3100", "Sharp Zaurus SL-C3100", DeviceGroup5::sharp, 200506,
     DeviceCohort5::spitzNand, DeviceSupport5::experimentalDesktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa270Spitz, DeviceArt::none, {true, true, false, true, false, true, false, true, true, false, false, true},
     8u << 20, 2112u * 64 * 1024, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Mail|Menu",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power",
      -1, -1, -1, -1, false, true},
     0, 0, 416000000},
    {deviceTypeTerrier, "sharp-zaurus-sl-c3200", "Sharp Zaurus SL-C3200", DeviceGroup5::sharp, 200603,
     DeviceCohort5::spitzNand, DeviceSupport5::experimentalDesktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa270Spitz, DeviceArt::none, {true, true, false, true, false, true, false, true, true, false, false, true},
     8u << 20, 2112u * 64 * 1024, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Mail|Menu",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power",
      -1, -1, -1, -1, false, true},
     0, 0, 416000000},
    {deviceTypeZaurusB500, "sharp-zaurus-sl-b500", "Sharp Zaurus SL-B500", DeviceGroup5::sharp, 200212,
     DeviceCohort5::spitzNand, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa25xPoodle, DeviceArt::zaurusB500,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true},
     8u << 20, 528u * 32 * 4096, 32u << 20, 32u << 20, DisplayMode::mode_240x320,
     1u << int(DisplayMode::mode_240x320), false, DeviceNorLayout5::any, 0, 0, false, 512, 2ull << 30,
     {.available = true, .width = 240, .height = 320, .sdSlot = true},
     0, 0, 400000000},
    {deviceTypeZaurusC700, "sharp-zaurus-sl-c700", "Sharp Zaurus SL-C700", DeviceGroup5::sharp, 200212,
     DeviceCohort5::spitzNand, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa25xCorgi, DeviceArt::none,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true},
     8u << 20, 528u * 32 * 4096, 32u << 20, 32u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Mail|Menu",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power",
      -1, -1, -1, -1, false, true},
     0, 0, 400000000},
    {deviceTypeZaurusC750, "sharp-zaurus-sl-c750", "Sharp Zaurus SL-C750", DeviceGroup5::sharp, 200305,
     DeviceCohort5::spitzNand, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa25xCorgi, DeviceArt::none,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true},
     8u << 20, 528u * 32 * 4096, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Mail|Menu",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power",
      -1, -1, -1, -1, false, true},
     0, 0, 400000000},
    {deviceTypeZaurusC760, "sharp-zaurus-sl-c760", "Sharp Zaurus SL-C760", DeviceGroup5::sharp, 200306,
     DeviceCohort5::spitzNand, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa25xCorgi, DeviceArt::none,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true},
     8u << 20, 528u * 32 * 8192, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Mail|Menu",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power",
      -1, -1, -1, -1, false, true},
     0, 0, 400000000},
    {deviceTypeZaurusC860, "sharp-zaurus-sl-c860", "Sharp Zaurus SL-C860", DeviceGroup5::sharp, 200311,
     DeviceCohort5::spitzNand, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa25xCorgi, DeviceArt::none,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .irPhone = true},
     8u << 20, 528u * 32 * 8192, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Mail|Menu",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|jog-up|jog-down|jog-press|power",
      -1, -1, -1, -1, false, true},
     0, 0, 400000000},
    {deviceTypeTosa, "sharp-zaurus-sl-6000l", "Sharp Zaurus SL-6000L", DeviceGroup5::sharp, 200403,
     DeviceCohort5::spitzNand, DeviceSupport5::experimentalDesktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::pxa255Tosa, DeviceArt::tosa,
     {.network = true, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .wifiOnlyNetwork = true},
     16u << 20, 528u * 32 * 4096, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << 11, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {true, "", 480, 640, 0, 0, "Calendar|Address|Menu|Mail",
      "app1|app2|app3|app4|up|down|left|right|centre|home|back|power", -1, -1, -1, -1, false, true},
     0, 0, 398131200},
    // Psion Revo (EPOC Release 5): a Cirrus Logic Windermere (ARM710T) at 36.864 MHz, 8 MB of DRAM, 8 MB of ROM,
    // a 480x160 grey LCD with a touch panel that runs past it for the icon bar, and a keyboard. The core and
    // runner start it from the ROM image; infrared (beaming and the IR phone), the dock's serial port with an
    // external modem and sound (the codec and the buzzer). The keyboard is its own (capabilities.keyboard); the
    // red light is the charge light.
    {deviceTypePsionRevo, "psion-revo", "Psion Revo", DeviceGroup5::psion, 199909,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::windermereRevo, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, false, false, true, true, false, false, false, 2},
     8u << 20, 0, 8u << 20, 8u << 20, DisplayMode::mode_480x160, 1u << 12, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "revo", 480, 160, 50, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "revo"},
     0, 0, 36864000},
    // The Revo Plus: the Revo with 16 MB of DRAM, on the same ROMs. The Diamond Mako is a Revo Plus with the US
    // locale in its EEPROM, a setting of this device rather than one of its own.
    {deviceTypePsionRevoPlus, "psion-revo-plus", "Psion Revo Plus", DeviceGroup5::psion, 200006,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::windermereRevo, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, false, false, true, true, false, false, false, 2},
     8u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_480x160, 1u << 12, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "revo", 480, 160, 50, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "revo"},
     0, 0, 36864000},
    // The Revo 618c: Traditional Chinese EPOC 1.08 on a 16 MB ROM, 8 MB on each chip select, with 16 MB of
    // DRAM. Chinese text comes through EPOC's own input methods (UniFEP) on the keyboard.
    {deviceTypePsionRevo618c, "psion-revo-618c", "Psion Revo 618c", DeviceGroup5::psion, 200106,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::windermereRevo, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, false, false, true, true, false, false, false, 2},
     16u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_480x160, 1u << 12, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "revo", 480, 160, 50, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "revo"},
     0, 0, 36864000},
    siboProfile5(deviceTypePsion3, "psion-3", "Psion Series 3", 199109),
    siboProfile5(deviceTypeAcornPocketBook, "acorn-pocket-book", "Acorn Pocket Book", 199200),
    siboProfile5(deviceTypePsion3a, "psion-3a", "Psion Series 3a", 199309),
    siboProfile5(deviceTypeAcornPocketBook2, "acorn-pocket-book-2", "Acorn Pocket Book II", 199409),
    siboProfile5(deviceTypePsion3c, "psion-3c", "Psion Series 3c", 199609),
    siboProfile5(deviceTypePsion3mx, "psion-3mx", "Psion Series 3mx", 199807),
    siboProfile5(deviceTypePsionSiena, "psion-siena", "Psion Siena", 199609),
    siboProfile5(deviceTypePsionWorkabout, "psion-workabout", "Psion Workabout", 199500),
    siboProfile5(deviceTypePsionWorkaboutMx, "psion-workabout-mx", "Psion Workabout MX", 199800),
    {deviceTypePsionSeries5, "psion-series5", "Psion Series 5", DeviceGroup5::psion, 199706,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::eigerSeries5, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, true, false, true, true},
     psionSeries5RomBytes5, 0, 4u << 20, 8u << 20, DisplayMode::mode_640x240, 1u << 13, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "series5", 640, 240, 0, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "series5"},
     0, 0, 18432000},
    {deviceTypeOregonOsaris, "oregon-osaris", "Oregon Osaris", DeviceGroup5::psion, 199910,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::eigerOsaris, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, false, false, true, true},
     8u << 20, 0, 4u << 20, 16u << 20, DisplayMode::mode_320x200, 1u << 14, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "osaris", 320, 200, 0, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "osaris"},
     0, 0, 18432000},
    {deviceTypeGeofoxOne, "geofox-one", "Geofox One", DeviceGroup5::psion, 199710,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::eigerGeofox, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, true, false, true, true},
     8u << 20, 0, 4u << 20, 16u << 20, DisplayMode::mode_640x320, 1u << 15, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "geofox", 640, 320, 0, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "geofox"},
     0, 0, 18432000},
    {deviceTypePsion5mx, "psion-5mx", "Psion Series 5mx", DeviceGroup5::psion, 199906,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::windermereRevo, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, true, false, true, true, false, false, false, 3},
     16u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_640x240, 1u << 13, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "5mx", 640, 240, 0, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "5mx"},
     0, 0, 36864000},
    {deviceTypePsionMc218, "psion-mc218", "Ericsson MC218", DeviceGroup5::psion, 199906,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::windermereRevo, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, true, false, true, true, false, false, false, 3},
     12u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_640x240, 1u << 13, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "5mx", 640, 240, 0, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "5mx"},
     0, 0, 36864000},
    {deviceTypePsion5mxPro, "psion-5mx-pro", "Psion Series 5mx Pro", DeviceGroup5::psion, 199911,
     DeviceCohort5::epoc, DeviceSupport5::experimentalDesktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::windermereRevo, DeviceArt::revo,
     {false, true, true, false, false, true, false, true, true, false, true, true, false, false, false, 3},
     128u << 10, 0, 32u << 20, 32u << 20, DisplayMode::mode_640x240, 1u << 13, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "5mx", 640, 240, 0, 0, "", "power", -1, -1, -1, -1, false, false, false, "", "5mx"},
     0, 0, 36864000},
    {deviceTypePsionSeries7, "psion-series7", "Psion Series 7", DeviceGroup5::psion, 200001,
     DeviceCohort5::epoc, DeviceSupport5::desktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::sa1100Series7, DeviceArt::revo,
     {.network = false, .keyboard = true, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .ledColours = 3},
     16u << 20, 0, 16u << 20, 32u << 20, DisplayMode::mode_640x480, 1u << int(DisplayMode::mode_640x480), false,
     DeviceNorLayout5::any, 0, 0, false, 512, 2048ull << 20,
     {.available = true, .setup = "series7", .width = 640, .height = 480, .launcher = "series7", .storageSlot = DeviceStorageSlot5::pcCard},
     0, 0, 132710400},
    {deviceTypePsionNetBook, "psion-netbook", "Psion netBook", DeviceGroup5::psion, 199910,
     DeviceCohort5::epoc, DeviceSupport5::desktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::sa1100Series7, DeviceArt::revo,
     {.network = false, .keyboard = true, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .ledColours = 3},
     2u << 20, 0, 32u << 20, 64u << 20, DisplayMode::mode_640x480, 1u << int(DisplayMode::mode_640x480), false,
     DeviceNorLayout5::any, 0, 0, false, 512, 2048ull << 20,
     {.available = true, .setup = "netbook", .width = 640, .height = 480, .launcher = "netbook", .storageSlot = DeviceStorageSlot5::pcCard},
     0, 0, 191692800},
    {deviceTypePsionNetPad, "psion-netpad", "Psion netPad", DeviceGroup5::psion, 200109,
     DeviceCohort5::epoc, DeviceSupport5::desktop, DeviceDetect5::epocRom, 0, 0,
     DeviceBoard5::sa1110NetPad, DeviceArt::revo,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .ledColours = 3},
     16u << 20, 0, 16u << 20, 64u << 20, DisplayMode::mode_640x240, 1u << int(DisplayMode::mode_640x240), false,
     DeviceNorLayout5::any, 0, 0, false, 8u << 20, 64u << 20,
     {.available = true, .setup = "netpad", .width = 640, .height = 240, .launcher = "netpad", .storageSlot = DeviceStorageSlot5::mmc},
     0, 0, 206438400},
    // The 1 KiB IPL comes from the DOC reset window. The DOC size counts data bytes.
    {deviceTypeH4350, "hp-ipaq-h4350", "HP iPAQ h4350", DeviceGroup5::hp, 200309,
     DeviceCohort5::h4350DiskOnChip, DeviceSupport5::desktop, DeviceDetect5::h4350Updater, 0, 0,
     DeviceBoard5::pxa255H4350, DeviceArt::hpIpaqH4350,
     {.network = true, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true, .irPhone = true, .ledColours = 3, .wifiOnlyNetwork = true},
     1024, 32u << 20, 64u << 20, 64u << 20, DisplayMode::mode_240x320, 1u << 4, true,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {.available = true, .width = 240, .height = 320, .stripHeight = 143,
      .appNames = "Calendar|Contacts|Inbox|Task switcher", .buttons = "app1|app2|app3|app4|up|down|left|right|centre|power",
      .sdSlot = true},
     0, 0, 398000000},
    {deviceTypeAximX51v, "dell-axim-x51v", "Dell Axim X51v", DeviceGroup5::dell, 200509,
     DeviceCohort5::aximX51vDiskOnChip, DeviceSupport5::desktop, DeviceDetect5::aximX51vDisk, 0, 0,
     DeviceBoard5::pxa270AximX51v, DeviceArt::aximX51v,
     {.network = true, .keyboard = false, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = true, .sound = true, .microphone = true, .irPhone = true, .ledColours = 3,
      .wifiOnlyNetwork = true}, 0, 0, 64u << 20, 64u << 20, DisplayMode::mode_480x640, 1u << int(DisplayMode::mode_480x640), false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2048ull << 20,
     {.available = true, .setup = "x51v", .width = 480, .height = 640, .stripHeight = 202, .appNames = "Calendar|Contacts|Inbox|Home",
      .buttons = "app1|app2|app3|app4|up|down|left|right|centre|power|voice",
      .sdSlot = true, .launcher = "x51v", .holdPresent = true, .holdSupported = true},
     0, 0, 624000000, 750},
    {deviceTypeNokia9210, "nokia-9210", "Nokia 9210", DeviceGroup5::nokia, 200106,
     DeviceCohort5::lindaNor, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::linda, DeviceArt::nokia9210,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false, .infrared = true, .bluetooth = false, .sound = true, .microphone = true},
     12u << 20, 0, 8u << 20, 8u << 20, DisplayMode::mode_640x200, 1u << int(DisplayMode::mode_640x200), false,
     DeviceNorLayout5::any, 0, 0, false, 4u * 512, 1ull << 30,
     {.available = true, .setup = "nokia-9210", .width = 640, .height = 200, .launcher = "nokia-9210", .storageSlot = DeviceStorageSlot5::mmc},
     0, 0, 52000000},
    {deviceTypeNokia9210i, "nokia-9210i", "Nokia 9210i", DeviceGroup5::nokia, 200200,
     DeviceCohort5::lindaNor, DeviceSupport5::desktop, DeviceDetect5::none, 0, 0,
     DeviceBoard5::linda, DeviceArt::nokia9210,
     {.network = false, .keyboard = false, .serial = true, .usb = false, .fastAudio = false, .infrared = true, .bluetooth = false, .sound = true, .microphone = true},
     16u << 20, 0, 8u << 20, 8u << 20, DisplayMode::mode_640x200, 1u << int(DisplayMode::mode_640x200), false,
     DeviceNorLayout5::any, 0, 0, false, 4u * 512, 1ull << 30,
     {.available = true, .setup = "nokia-9210i", .width = 640, .height = 200, .launcher = "nokia-9210i", .storageSlot = DeviceStorageSlot5::mmc},
     0, 0, 52000000},
    {deviceTypeSonyEricssonP900, "sonyericsson-p900", "Sony Ericsson P900", DeviceGroup5::sonyEricsson, 200310,
     DeviceCohort5::p900Flash, DeviceSupport5::staged, DeviceDetect5::p900Flash, 0, 0,
     DeviceBoard5::rita, DeviceArt::p900,
     {.network = false, .keyboard = false, .serial = false, .usb = false, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true, .microphone = true},
     32u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_208x320, 1u << int(DisplayMode::mode_208x320), false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .width = 208, .height = 320, .storageSlot = DeviceStorageSlot5::memoryStick, .memoryStick = true},
     16 | 32 | 64 | 128, 0, 156000000},
    {deviceTypeSonyEricssonP800, "sonyericsson-p800", "Sony Ericsson P800", DeviceGroup5::sonyEricsson, 200212,
     DeviceCohort5::p800Flash, DeviceSupport5::staged, DeviceDetect5::p800Flash, 0, 0,
     DeviceBoard5::rita, DeviceArt::p800,
     {.network = false, .keyboard = false, .serial = false, .usb = false, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true, .microphone = true},
     16u << 20, 0, 16u << 20, 16u << 20, DisplayMode::mode_208x320, 1u << int(DisplayMode::mode_208x320), false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .width = 208, .height = 320, .storageSlot = DeviceStorageSlot5::memoryStick, .memoryStick = true},
     16 | 32 | 64 | 128, 0, 156000000},
    {deviceTypeSonyEricssonP910, "sonyericsson-p910", "Sony Ericsson P910", DeviceGroup5::sonyEricsson, 200409,
     DeviceCohort5::p910Flash, DeviceSupport5::staged, DeviceDetect5::p910Flash, 0, 0,
     DeviceBoard5::rita, DeviceArt::p910,
     {.network = false, .keyboard = false, .serial = false, .usb = false, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true, .microphone = true},
     32u << 20, 0, 32u << 20, 32u << 20, DisplayMode::mode_208x320, 1u << int(DisplayMode::mode_208x320), false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available = true, .width = 208, .height = 320, .storageSlot = DeviceStorageSlot5::memoryStick, .memoryStick = true},
     16 | 32 | 64 | 128, 1024, 156000000},
    // Boots straight into RAM from the flash set.
    {deviceTypeNokia9300, "nokia-9300", "Nokia 9300", DeviceGroup5::nokia, 200503,
     DeviceCohort5::nokiaS80Flash, DeviceSupport5::desktop, DeviceDetect5::nokiaS80Flash, 0, 0,
     DeviceBoard5::omap1510Helen, DeviceArt::nokia9300,
     {.network = false, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true, .microphone = true},
     0, 0, 64u << 20, 64u << 20, DisplayMode::mode_640x200, 1u << int(DisplayMode::mode_640x200), false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2ull << 30,
     {.available = true, .setup = "nokia-9300", .width = 640, .height = 200, .launcher = "nokia-9300", .storageSlot = DeviceStorageSlot5::mmc},
     0, 0, 150000000},
    {deviceTypeNokia9300i, "nokia-9300i", "Nokia 9300i", DeviceGroup5::nokia, 200601,
     DeviceCohort5::nokiaS80Flash, DeviceSupport5::desktop, DeviceDetect5::nokiaS80Flash, 0, 0,
     DeviceBoard5::omap1510Helen, DeviceArt::nokia9300i,
     {.network = false, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true, .microphone = true},
     0, 0, 64u << 20, 64u << 20, DisplayMode::mode_640x200, 1u << int(DisplayMode::mode_640x200), false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2ull << 30,
     {.available = true, .setup = "nokia-9300i", .width = 640, .height = 200, .launcher = "nokia-9300i", .storageSlot = DeviceStorageSlot5::mmc},
     0, 0, 150000000},
    {deviceTypeNokia9500, "nokia-9500", "Nokia 9500", DeviceGroup5::nokia, 200411,
     DeviceCohort5::nokiaS80Flash, DeviceSupport5::desktop, DeviceDetect5::nokiaS80Flash, 0, 0,
     DeviceBoard5::omap1510Helen, DeviceArt::nokia9500,
     {.network = false, .keyboard = false, .serial = false, .usb = true, .fastAudio = false, .infrared = true, .bluetooth = true, .sound = true, .microphone = true},
     0, 0, 64u << 20, 64u << 20, DisplayMode::mode_640x200, 1u << int(DisplayMode::mode_640x200), false,
     DeviceNorLayout5::any, 0, 0, false, 32u << 20, 2ull << 30,
     {.available = true, .setup = "nokia-9500", .width = 640, .height = 200, .camera = true, .launcher = "nokia-9500", .storageSlot = DeviceStorageSlot5::mmc},
     0, 0, 150000000},
    // OMAP2420 with S60 3.1, its flash built from Nokia's three files.
    {deviceTypeNokiaE90, "nokia-e90", "Nokia E90", DeviceGroup5::nokia, 200706,
     DeviceCohort5::nokiaE90Flash, DeviceSupport5::desktop, DeviceDetect5::nokiaE90Flash, 0, 0,
     DeviceBoard5::omap2420NokiaE90, DeviceArt::nokiaE90,
     {.network=false,.keyboard=false,.serial=false,.usb=false,.fastAudio=false,.infrared=false,.bluetooth=false,.sound=false,.microphone=false},
     0, nokiaE90OneNandBytes5, 128u<<20, 128u<<20, DisplayMode::mode_800x352, 1u<<int(DisplayMode::mode_800x352), false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {.available=true,.setup="nokia-e90",.width=800,.height=352,.launcher="nokia-e90"},
     0, 0, 330000000},
    // Spitfire with Windows CE 2.0, keyboard, touch, speaker, serial, IrDA, PC Card and CF.
    {deviceTypeHp360lx, "hp-360lx", "HP 360LX", DeviceGroup5::hp, 199711,
     DeviceCohort5::hplxRom, DeviceSupport5::experimentalDesktop, DeviceDetect5::hplxRom, 0, 0,
     DeviceBoard5::sh7707HpLx, DeviceArt::hp360lx,
     {false, true, true, false, false, true, false, true, false, false, true, true},
     hp360lxNorBytes5, 0, 8u << 20, 8u << 20, DisplayMode::mode_640x240, 1u << 13, false,
     DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "hp-360lx", 640, 240, 0, 266, "", "power", -1, -1, -1, -1, false, false, false, "", "hp-360lx"},
     0, 0, 60000000},
    {deviceTypeZaurusCollie, "sharp-zaurus-sl-5500", "Sharp Zaurus SL-5500", DeviceGroup5::sharp, 200203,
     DeviceCohort5::collieRom, DeviceSupport5::desktop, DeviceDetect5::collieRom, 0, 0,
     DeviceBoard5::sa1110Collie, DeviceArt::collie,
     {.network = false, .keyboard = true, .serial = true, .usb = true, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true},
     zaurusCollieImage::flashBytes, 0, 64u << 20, 64u << 20, DisplayMode::mode_240x320,
     1u << int(DisplayMode::mode_240x320), false, DeviceNorLayout5::any, 0, 0,
     false, 512, 2ull << 30, {.available = true, .width = 240, .height = 320, .sdSlot = true}, 0, 0, 206438400},
    {deviceTypeCasioBe300, "casio-be300", "Casio Cassiopeia BE-300", DeviceGroup5::casio, 200109,
     DeviceCohort5::be300Nand, DeviceSupport5::desktop, DeviceDetect5::be300Nand, 0, 0,
     DeviceBoard5::vr4131Be300, DeviceArt::casioBe300,
     {.network = false, .keyboard = false, .serial = false, .usb = false, .fastAudio = false,
      .infrared = false, .bluetooth = false, .sound = true}, 16384, 528 * 32768,
     16u << 20, 16u << 20, DisplayMode::mode_240x320, 1u << 4, true, DeviceNorLayout5::any,
     0, 0, false, 0, 0, {.available = true, .width = 240, .height = 320, .camera = true}, 0, 0, 165888000},
    jornada720Profile5(deviceTypeHpJornada720, "hp-jornada-720", "HP Jornada 720", 200000, 32u << 20),
    jornada720Profile5(deviceTypeHpJornada728, "hp-jornada-728", "HP Jornada 728", 200200, 64u << 20),
    {deviceTypeHpJornada820, "hp-jornada-820", "HP Jornada 820", DeviceGroup5::hp, 199800,
     DeviceCohort5::jornada820Rom, DeviceSupport5::desktop, DeviceDetect5::jornada820Rom, 0, 0,
     DeviceBoard5::sa1100Jornada820, DeviceArt::jornada820,
     {.network = false, .keyboard = true, .serial = true, .usb = false, .fastAudio = false,
      .infrared = true, .bluetooth = false, .sound = true, .microphone = true, .modem = true, .irPhone = true},
     jornada820Image::romBytes, 0, 16u << 20, 16u << 20,
     DisplayMode::mode_640x480, 1u << int(DisplayMode::mode_640x480), false, DeviceNorLayout5::any, 0, 0,
     false, 0, 0, {.available = true, .width = 640, .height = 480, .stripHeight = 426, .buttons = "power"}, 0, 0, 191692800},
    {deviceTypeMicrosoftDeviceEmulator, "microsoft-device-emulator", "Microsoft Device Emulator", DeviceGroup5::microsoft, 0,
     DeviceCohort5::deviceEmulator, DeviceSupport5::deviceEmulatorDesktop, DeviceDetect5::deviceEmulator, 0, 0,
     DeviceBoard5::s3c2410DeviceEmulator, DeviceArt::deviceEmulator,
     {false, false, false, false, false, false, false, true, true, false, false, false, false, false, false, 3, true},
     0, 0, 64u << 20, 256u << 20, DisplayMode::mode_240x320,
     (1u << 3) | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 11) | (0x3fu << 19),
     false, DeviceNorLayout5::any, 0, 0, false, 0, 0,
     {true, "", 240, 320, 0, 164, "Contacts|Calendar|Soft key 1|Soft key 2", "up|down|left|right|centre|home|back|app1|app2|app3|app4|power"}, 0, 0, 203000000},
};

// The HP iPAQ rx1950's firmware Frond runs: HP's WM5 ROM (OS 5.1.1702, ROM 1.01.00 ENG) as the CEBL.nbf
// bootloader, the NOR, and CEOS.nbf, the NAND at import. The desktop checks the SHA-256, the core the CRC-32.
struct DeviceFirmwareFile5 {
    const char* name;
    size_t bytes;
    const char* sha256;  // lower case hex
    uint32_t crc32;
};
inline constexpr DeviceFirmwareFile5 rx1950Cebl5{
    "CEBL.nbf", 264794, "33807007a49ab40e8190f2fdb20080d1d7efe6d3a56a6b551422373271a94b3f", 0x7cd1403a};
inline constexpr DeviceFirmwareFile5 rx1950Ceos5{
    "CEOS.nbf", 67095130, "764807c7aacd780876462b62a9ca2555226d2f11acccc69e0785fc159be20f6e", 0x6b53ffbe};
inline constexpr DeviceFirmwareFile5 psion5mxProBootFlash5{
    "s5mx_blge_v109.bin", 128u << 10, "5e7d7467eef1301589755747ea4d4dc64476df864c1003949d28f06514b17aa9", 0x95b6d2b0};
inline constexpr DeviceFirmwareFile5 psion5mxProGermanOs5{
    "sys$rom.bin", 0x9fd000, "7aa02a695f00827d4f9ba78e13f99e0f3e4eb770a3a66e3f4ffdf3bc46545d62", 0xa4e8ace2};
inline constexpr DeviceFirmwareFile5 psion5mxProEnglishOs5{
    "sys$rom.bin", 0xa4cb7c, "10660c75be69a7e74270574efa54b6295a73243479573b5e82314ac89177829d", 0xf22d9868};

// Firmware variants keep their board's device and session identity.
struct DeviceFirmwareVariant5 {
    DeviceType5 deviceType;
    const char* id;
    size_t norSize, headerOffset;
    const char* cardName;
    const char* manufacturer;
    uint32_t companyId, halId;
    bool cardEndsAtEof;
    const char* fastAudioNorMd5;
    uint32_t fastAudioArmStartEntry{0}, fastAudioArmStartCall{0}, fastAudioArmStartBranch{0};
    bool disableSleep{false};
};
inline constexpr DeviceFirmwareVariant5 deviceFirmwareVariants5[] = {
    {deviceTypeE2, "e2-denvfs", 6u << 20, 0x20000, "rePalm", "Dmitry.GR",
     deviceCompanyPalm5, 0x68737072 /* hspr */, true, "c2d90f775b1737de5bcd11634bf51d7d",
     0x205bc180, 0x205bc200, 0xeb00543b, true},
};

// The caller supplies the variant parsed from this NOR's identity and geometry.
inline bool deviceProfileFastAudioQualified5(const DeviceProfile5& profile, const char* digest,
    const DeviceFirmwareVariant5* variant = nullptr) {
    if (!profile.capabilities.fastAudio || !digest || !*digest) return false;
    auto matches = [&](const char* expected) {
        if (!expected || !*expected) return false;
        const char* actual = digest;
        while (*expected && *expected == *actual) ++expected, ++actual;
        return !*expected && !*actual;
    };
    return matches(profile.frontend.fastAudioNorMd5) ||
        (variant && variant->deviceType == profile.deviceType && matches(variant->fastAudioNorMd5));
}

// 68k ROMs: a big-endian card header at 0 with the reset vector inside the ROM at its base address.
inline constexpr uint32_t rom68kEzBase5 = 0x10c00000;
inline constexpr uint64_t rom68kMaxSize5 = 2u << 20; // The IIIx's flash part.
// VZ ROMs run from 0x10000000; the m5xx series has the largest, 4 MiB.
inline constexpr uint32_t rom68kVzBase5 = 0x10000000;
inline constexpr uint64_t rom68kVzMaxSize5 = 4u << 20;

// 68k devices with a colour panel, whose controllers give Cloudpilot's 24-bit frames.
inline bool deviceProfileColourLcd5(int32_t deviceType) {
    if (deviceType == deviceTypeCasioBe300) return true;
    switch (deviceType) {
        case deviceTypeIIIc: case deviceTypeM505: case deviceTypeM515: case deviceTypeM130: case deviceTypeM520:
        case deviceTypeVisorPrism: case deviceTypeTreo90: case deviceTypeTreo270: case deviceTypeTreo300:
        case deviceTypeClieN600C: case deviceTypeClieN610C: case deviceTypeClieT600C: case deviceTypeClieT615C:
        case deviceTypeClieT625C: case deviceTypeClieSJ22: case deviceTypeLegendP168:
        case deviceTypeClieNR70V: case deviceTypeClieNR70: case deviceTypeClieT650C:
        case deviceTypeClieT675C: case deviceTypeClieSJ33:
        case deviceTypeClieN700C: case deviceTypeClieN710C: case deviceTypeClieN770C:
        case deviceTypePalmTungstenW: case deviceTypeA300: return true;
        default: return false;
    }
}

// The Dana board: the Dana and the Dana Wireless.
inline bool deviceTypeIsTreoGsm5(int32_t type) {
    return type == deviceTypeTreo180 || type == deviceTypeTreo180g || type == deviceTypeTreo270;
}

inline bool deviceTypeIsDana5(int32_t deviceType) {
    return deviceType == deviceTypeDana || deviceType == deviceTypeDanaWireless;
}

// Picker order inside a release month: the Zodiac 2 after the Zodiac 1 (the table lists it first, as the
// shared ROM's default); other ties keep the table order.
inline int deviceProfilePickerRank5(int32_t deviceType) { return deviceType == deviceTypeZodiac2 ? 1 : 0; }

inline bool deviceTypeIsZodiac5(int32_t deviceType) {
    return deviceType == deviceTypeZodiac2 || deviceType == deviceTypeZodiac1;
}

// The Revo, Revo Plus and 618c: the Windermere board behind SocRevo.
inline bool deviceTypeIsPsionRevo5(int32_t deviceType) {
    return deviceType == deviceTypePsionRevo || deviceType == deviceTypePsionRevoPlus || deviceType == deviceTypePsionRevo618c;
}

inline bool deviceTypeIsWindermere5(int32_t deviceType) {
    return deviceTypeIsPsionRevo5(deviceType) || deviceTypeIsPsion5mxFamily5(deviceType);
}

inline bool deviceTypeIsPsionEpoc5(int32_t deviceType) {
    return deviceTypeIsWindermere5(deviceType) || deviceType == deviceTypePsionSeries5 || deviceType == deviceTypeOregonOsaris || deviceType == deviceTypeGeofoxOne || deviceTypeIsPsionStrongArm5(deviceType);
}

// A drawn keyboard, keypad or slider that can be closed in the display settings.
inline bool deviceKeyboardChoice5(int32_t deviceType) {
    return deviceTypeIsPoodle5(deviceType) || deviceTypeHasSlider5(deviceType) || deviceTypeIsClieTg5(deviceType) || deviceTypeIsClieUx5(deviceType) ||
           deviceTypeIsPxaTreo5(deviceType) || deviceType == deviceTypePalmTreo600 ||
           deviceType == deviceTypeH4350 || deviceType == deviceTypeNokiaN810 ||
           deviceType == deviceTypeNokiaN900 ||
           deviceType == deviceTypeHp360lx || deviceType == deviceTypeTosa || deviceType == deviceTypeZaurusCollie || deviceTypeIsJornada5(deviceType) ||
           deviceType == deviceTypeMicrosoftDeviceEmulator ||
           (deviceTypeIsPsionEpoc5(deviceType) && deviceType != deviceTypePsionNetPad) || deviceTypeIsSibo5(deviceType);
}

// Identify the Z22 by the IPL and SPL on the statically mapped boot pages. The user store
// can change independently of these reads. Offsets include 16 spare bytes per page.
// The boot signatures end at 0x14a10 + 8; an image shorter than that has no header to check.
inline constexpr size_t palmZ22NandHeaderBytes5 = 0x14a18;

template <class Reader>
inline bool palmZ22NandHeader5(Reader read) {
    uint8_t bytes[8];
    auto matches = [&](size_t at, const char* expected, size_t count) {
        return read(at, bytes, count) && std::memcmp(bytes, expected, count) == 0;
    };
    return matches(0, "\x18\xf0\x9f\xe5", 4) && matches(0x40, "sectIPL1", 8) &&
           matches(0x58, "TIGA", 4) && matches(0x1a0, "\x04\x00\x00\x4c", 4) &&
           matches(0x5a4, "\x0c\x00\x00\x4e", 4) && matches(0x14a10, "sectSPL1", 8);
}

template <class Reader>
inline bool palmZ22NandImage5(size_t size, Reader read) {
    return size == palmZ22NandBytes5 && palmZ22NandHeader5(read);
}

// A shared ROM can identify the family. Sessions still check the exact device type.
inline bool deviceProfileTakesArmRom5(int32_t device, int32_t detected) {
    return detected >= 0 && (device == detected || (deviceTypeIsZodiac5(device) && deviceTypeIsZodiac5(detected)) ||
                             (deviceTypeIsClieNx70Rom5(device) && deviceTypeIsClieNx70Rom5(detected)));
}

// Built devices only; reserved names have no internal type.
inline const DeviceProfile5* deviceProfile5(int32_t deviceType) {
    if (deviceType < 0) return nullptr;
    for (const auto& profile : deviceProfiles5)
        if (int32_t(profile.deviceType) == deviceType) return &profile;
    return nullptr;
}

// Shared board hardware, including variants with their own ROM patches and display geometry.
inline bool deviceProfileIsE2Board5(int32_t deviceType) {
    const auto* profile = deviceProfile5(deviceType);
    return profile && profile->board == DeviceBoard5::pxa255E2;
}

inline bool deviceProfileHasPalmBoardInputs5(int32_t deviceType) {
    return deviceTypeIsPalmTxBoard5(deviceType) || deviceType == deviceTypeZire31 || deviceType == deviceTypeZire72 ||
           deviceTypeIsPxaTreo5(deviceType) || deviceType == deviceTypePalmTungstenC ||
           deviceType == deviceTypePalmTungstenT3 || deviceProfileIsE2Board5(deviceType);
}

inline bool deviceProfileSdWriteProtection5(int32_t deviceType) {
    return deviceTypeIsTungstenSlider5(deviceType) || deviceType == deviceTypeH4350 || deviceType == deviceTypeA300 ||
           deviceType == deviceTypePalmTungstenE || deviceType == deviceTypePalmZire71 ||
           deviceType == deviceTypePalmTreo600 || deviceType == deviceTypeAximX51v || deviceType == deviceTypeRx5915 || deviceTypeIsZodiac5(deviceType) || deviceTypeIsZaurusNand5(deviceType) ||
           deviceType == deviceTypeZaurusCollie || deviceProfileHasPalmBoardInputs5(deviceType);
}

// The Treos' ringer switch: Hold in the profile, on at silent.
inline bool deviceHoldIsSilent5(int32_t deviceType) {
    return deviceTypeIsPxaTreo5(deviceType) || deviceType == deviceTypePalmTreo600;
}

inline bool deviceTypeIsPilot5(int32_t deviceType) {
    return deviceType == deviceTypePilotProfessional || deviceType == deviceTypePilotPersonal ||
           deviceType == deviceTypePilot1000 || deviceType == deviceTypePilot5000;
}

inline bool deviceTypeIsPilotUpgrade5(int32_t deviceType) {
    return deviceType == deviceTypePilot2MbUpgrade || deviceType == deviceTypePilotOriginal2MbUpgrade;
}

inline bool deviceProfileNetworkHotSync5(const DeviceProfile5& profile) {
    // The early Pilots offer Local and Modem HotSync. The Revo's IR phone is for EPOC's own internet.
    if (deviceTypeIsPilot5(profile.deviceType) || deviceTypeIsZaurus5(profile.deviceType) ||
        profile.cohort == DeviceCohort5::epoc || profile.cohort == DeviceCohort5::siboRom) return false;
    const auto& caps = profile.capabilities;
    return profile.deviceType == deviceTypeTX || caps.modem || caps.irPhone || caps.usbWifi || caps.builtInWifi;
}

// The Palm Portable Keyboard fits the PalmPilot and Palm III series cradle port.
inline bool deviceProfileSerialKeyboard5(int32_t deviceType) {
    return deviceType == deviceTypePalmIII || deviceType == deviceTypeIIIx || deviceType == deviceTypeIIIe ||
           deviceType == deviceTypeIIIxe || deviceType == deviceTypeIIIc || deviceType == deviceTypePilotProfessional ||
           deviceType == deviceTypePilotPersonal || deviceType == deviceTypePilot2MbUpgrade ||
           deviceType == deviceTypePilotOriginal2MbUpgrade;
}


inline bool deviceProfileHasPalmSdioWifi5(int32_t deviceType) {
    return deviceType == deviceTypeZire72 || deviceProfileIsE2Board5(deviceType);
}

// The Zodiac's button is on the cradle. The ROM only counts it while docked.
inline bool deviceProfileHasHotSyncButton5(int32_t deviceType) {
    const auto* profile = deviceProfile5(deviceType);
    return profile && (profile->board == DeviceBoard5::pxa255E2 || profile->board == DeviceBoard5::pxa255TungstenC ||
                       profile->board == DeviceBoard5::pxa263TungstenT3 ||
                       profile->board == DeviceBoard5::imx1Zodiac || profile->board == DeviceBoard5::imx1ClieTj ||
                       profile->board == DeviceBoard5::pxa270Tx || profile->board == DeviceBoard5::pxa270PalmDoc ||
                       profile->board == DeviceBoard5::pxa270LifeDrive || deviceTypeIsPxaTreo5(deviceType) ||
                       (profile->board == DeviceBoard5::ez328) ||
                       (profile->board == DeviceBoard5::vz328 && !deviceTypeIsDana5(deviceType)));
}

// Boards with a button wired to keyIdVoice.
inline bool deviceProfileHasVoiceKey5(int32_t deviceType) {
    return deviceType == deviceTypeZire72 || deviceTypeIsClieTg5(deviceType) || deviceTypeIsTungstenSlider5(deviceType) ||
           deviceType == deviceTypePalmTungstenT3 || deviceType == deviceTypePalmLifeDrive ||
           deviceType == deviceTypeRx1950 || deviceType == deviceTypeH4350 || deviceType == deviceTypeIpaq210 ||
           deviceType == deviceTypeRx5915 || deviceType == deviceTypeAximX51v || deviceTypeIsClieUx5(deviceType) || deviceType == deviceTypeClieTH55;
}

// The disabled USB entry in Connections. The Dana computer port and the remaining
// VZ cradle ports need their USB device controllers.
inline const char* deviceProfilePendingUsb5(int32_t deviceType) {
    if (deviceType == deviceTypePsionNetBook) return "USB";
    const auto* profile = deviceProfile5(deviceType);
    if (!profile || profile->board != DeviceBoard5::vz328 || profile->capabilities.usb) return "";
    return deviceTypeIsDana5(deviceType) ? "USB computer" : "USB HotSync";
}

// Any table entry, reserved names included; nullptr for an unknown name.
inline const DeviceProfile5* deviceProfileNamed5(const char* name) {
    if (!name) return nullptr;
    for (const auto& profile : deviceProfiles5) {
        const char *a = profile.name, *b = name;
        while (*a && *a == *b) ++a, ++b;
        if (!*a && !*b) return &profile;
    }
    return nullptr;
}

// The big card runs to the end of the image. The Tungsten T3's covers the whole flash instead, and the Zire 21's
// stops before the card's blank end.
inline bool deviceProfileBigCardFits5(const DeviceProfile5& p, uint64_t big, uint32_t length, uint64_t size) {
    const uint64_t end = big + length;
    if (p.deviceType == deviceTypePalmTungstenT3) return size == p.norSize && end <= size;
    return end == size || (p.deviceType == deviceTypePalmZire21 && size == p.norSize && end == 0x320000);
}

// A reader returns false for a short read. Header identity is kept when its layout is invalid.
// Palm's shared small card, 'palm' and 'arm0', says nothing about the device. The big card after it does.
inline bool deviceProfileSharedSmallCard5(uint32_t company, uint32_t hal) {
    return company == 0x70616c6d && hal == 0x61726d30;
}
struct DeviceNorInfo5 {
    const DeviceProfile5* profile{nullptr};
    bool hasHeader{false}, validLayout{true};
    const DeviceFirmwareVariant5* variant{nullptr};
};
template <typename Reader>
inline DeviceNorInfo5 deviceProfileInspectNor5(uint64_t size, Reader read) {
    if (zaurusCollieImage::Matches(size, read)) return {deviceProfile5(deviceTypeZaurusCollie)};
    auto word = [&](uint64_t at, uint32_t& value) {
        uint8_t b[4];
        if (at > size || size - at < 4 || !read(at, b, 4)) return false;
        value = uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
        return true;
    };
    auto text = [&](uint64_t at, const char* expected) {
        // Card names and manufacturers occupy separate 32-byte, nul-terminated fields.
        uint8_t b[32];
        if (at > size || size - at < sizeof(b) || !read(at, b, sizeof(b))) return false;
        for (unsigned i = 0; i < sizeof(b); ++i) {
            if (b[i] != uint8_t(expected[i])) return false;
            if (!expected[i]) return true;
        }
        return false;
    };
    auto cardName = [&](uint64_t at) {
        uint8_t b[9];
        const char name[] = "PalmCard";
        if (at > size || size - at < 0x19 || !read(at + 0x10, b, 9)) return false;
        for (unsigned i = 0; i < 9; ++i) if (b[i] != uint8_t(name[i])) return false;
        return true;
    };
    // The boot tokens: a reversed four letter name, a length and the text. "mnrc" is the carrier.
    auto treo600Gsm = [&](uint64_t end) {
        for (uint64_t at = 0x10000; at + 8 <= end && at < 0x11000;) {
            uint32_t name, length, carrier;
            if (!word(at, name) || !word(at + 4, length) || length > 0x1000) return false;
            if (name == 0x63726e6d) return length >= 4 && word(at + 8, carrier) && carrier == 0x574f5243;  // CROW
            at += 8 + length;
        }
        return false;
    };
    bool sharedSmallCard = false;
    for (uint64_t offset = 0; offset + 12 <= size; offset += 32768) {
        uint64_t at = offset;
        uint32_t signature, company, hal;
        if (!word(at + 8, signature) || signature != 0xfeedbeef) continue;
        if (!word(at + 0x80, company) || !word(at + 0x84, hal)) return {};
        if (at == 0 && deviceProfileSharedSmallCard5(company, hal)) {
            sharedSmallCard = true;
            continue;
        }
        const uint64_t idCard = at;
        if (sharedSmallCard) at = 0;
        for (const auto& p : deviceProfiles5) {
            if (p.detect != DeviceDetect5::cardHeader || p.halId != hal || (p.companyId && p.companyId != company)) continue;
            bool valid = p.norLayout == DeviceNorLayout5::any || at == p.headerOffset;
            if (p.norLayout == DeviceNorLayout5::smallAndBigCards) {
                const uint64_t big = p.bigCardOffset;
                uint32_t bigSignature, bigCompany, bigHal, length;
                valid = valid && (!sharedSmallCard || idCard == big) && cardName(at) && cardName(big) && word(big + 8, bigSignature) && bigSignature == signature &&
                    word(big + 0x80, bigCompany) && bigCompany == company && word(big + 0x84, bigHal) && bigHal == hal &&
                    word(big + 0x6c, length) && deviceProfileBigCardFits5(p, big, length, size);
            }
            // The Sprint Treo 600 has the same card, 4 MiB of flash and "SPCS" for its carrier.
            if (p.deviceType == deviceTypePalmTreo600) valid = valid && size == p.norSize && treo600Gsm(size);
            const DeviceFirmwareVariant5* variant = nullptr;
            for (const auto& v : deviceFirmwareVariants5) {
                uint32_t length;
                if (v.deviceType == p.deviceType && v.norSize == size && v.headerOffset == at &&
                    v.companyId == company && v.halId == hal && text(at + 0x10, v.cardName) &&
                    text(at + 0x30, v.manufacturer) &&
                    (!v.cardEndsAtEof || (word(at + 0x6c, length) && at + length == size))) {
                    variant = &v;
                    break;
                }
            }
            return {&p, true, valid, variant};
        }
        return {nullptr, true, true};
    }
    return {nullptr, sharedSmallCard, true};
}

// Reads only the card header of a 68k ROM, so a ROM it accepts can still be one the board can't run;
// frond-68k checks that properly. Header version 1 and 68328 ROMs other than the Palm III's are refused.
// Version 5 headers carry company and HAL IDs, which must match the profile's; older ones have none.
struct Device68kRomInfo5 {
    const DeviceProfile5* profile{nullptr};
    bool hasHeader{false};
    uint16_t headerVersion{0};
    uint32_t companyId{0}, halId{0};
    bool visorPlatinumRom{false};
    Upstream68kRom upstream;
};
// Whether a text (without its nul) is in the file, read in 64 KiB pieces.
template <typename Reader>
inline bool rom68kHasText5(uint64_t size, Reader read, const char* text) {
    const size_t length = std::strlen(text);
    std::vector<uint8_t> buffer(0x10000 + length);
    for (uint64_t at = 0; at < size; at += 0x10000) {
        const size_t count = size_t(std::min<uint64_t>(buffer.size(), size - at));
        if (!read(at, buffer.data(), count)) return false;
        for (size_t i = 0; i + length <= count; ++i)
            if (std::memcmp(&buffer[i], text, length) == 0) return true;
    }
    return false;
}

template <typename Reader>
inline Device68kRomInfo5 deviceProfileInspect68kRom5(uint64_t size, Reader read) {
    uint8_t h[0x100];
    if (size < sizeof(h) || !read(0, h, sizeof(h))) return {};
    auto be16 = [&](unsigned at) { return uint16_t((h[at] << 8) | h[at + 1]); };
    auto be32 = [&](unsigned at) {
        return uint32_t(h[at]) << 24 | uint32_t(h[at + 1]) << 16 | uint32_t(h[at + 2]) << 8 | h[at + 3];
    };
    if (const auto upstream = inspectSwappedUpstream68kRom(size, h); !upstream.model.empty()) {
        Device68kRomInfo5 info;
        info.upstream = upstream;
        return info;
    }
    const char name[] = "PalmCard";
    for (unsigned i = 0; i < sizeof(name); ++i) if (h[0x10 + i] != uint8_t(name[i])) return {};
    if (be32(8) != 0xfeedbeef) return {};
    Device68kRomInfo5 info;
    info.hasHeader = true;
    info.headerVersion = be16(0x0c);
    const uint16_t flags = be16(0x0e);
    const uint32_t reset = be32(4), cardBytes = be32(0x6c);
    if (info.headerVersion >= 5) info.companyId = be32(0x7e), info.halId = be32(0x82);
    info.upstream = inspectUpstream68kRom(size, h, read);
    if (!info.upstream.model.empty()) {
        const auto* upstream = deviceProfileNamed5(info.upstream.model.data());
        if (upstream && deviceTypeUsesUpstream68kRom5(upstream->deviceType) && size == upstream->norSize)
            info.profile = upstream;
        return info;
    }
    constexpr char handspring[] = "Handspring, Inc.";
    if (std::memcmp(h + 0x30, handspring, sizeof(handspring)) == 0) {
        // The Solo shares the original Visor's header and identifies itself as 3.1H2 inside the ROM.
        if (info.headerVersion == 3 && flags == 0x0020 && size == 2u << 20 &&
            cardBytes <= size && reset >= rom68kEzBase5 && reset - rom68kEzBase5 < size)
            info.profile = deviceProfile5(rom68kHasText5(size, read, "v. 3.1H2")
                                              ? deviceTypeVisorSolo : deviceTypeVisorDeluxe);
        const auto* treo90 = deviceProfile5(deviceTypeTreo90);
        if (info.headerVersion == 5 && flags == 0x0060 && reset == 0x10000262 &&
            info.companyId == treo90->companyId && info.halId == treo90->halId &&
            (size == 2u << 20 || size == 16u << 20) && cardBytes <= 0x8000) {
            uint8_t big[0x100];
            if (be32(0x68) == 0x10008000 && read(0x8000, big, sizeof(big)) &&
                std::memcmp(big + 8, h + 8, 8) == 0 &&
                std::memcmp(big + 0x10, name, sizeof(name)) == 0 &&
                std::memcmp(big + 0x7e, h + 0x7e, 8) == 0)
                info.profile = treo90;
        }
        if (info.headerVersion == 4 && flags == 0x0020 && reset == 0x10000262) {
            // The VZ dumps share their header flags and vector. The timestamp and card checksum
            // distinguish the Edge 3.5.2H3.0 from the Neo/Pro with the same OS version.
            const uint32_t creation = be32(0x52);
            const uint16_t checksum = be16(0x70);
            int32_t type = deviceTypeInvalid;
            uint32_t romBytes = 2u << 20;
            if (creation == 0xb62db16e && checksum == 0x5f1f && size == 16u << 20)
                type = deviceTypeVisorPlatinum;
            else if (creation == 0xb62eddcd && checksum == 0xbc6b)
                type = deviceTypeVisorPrism;
            else if (creation == 0xb6077c41 && checksum == 0x50e7) {
                type = deviceTypeVisorPrism;
                romBytes = 4u << 20;
            } else if (creation == 0xb7aac459 && checksum == 0x2478) {
                type = deviceTypeVisorEdge;
                romBytes = 4u << 20;
            } else if ((creation == 0xb6c55d08 && checksum == 0x2bd9) ||
                     (creation == 0xb6d65029 && checksum == 0x5659) ||
                     (creation == 0xb6c565bb && checksum == 0x8273))
                type = deviceTypeVisorEdge;
            else if (creation == 0xb7739cc0 && checksum == 0xaf95)
                type = deviceTypeVisorNeo;
            else if (creation == 0xb885d5e2 && checksum == 0x53c3) {
                // The 180 and 180g share the card headers. The updater can be used by
                // either model and the 180g dump has a distinct resource at this offset.
                uint8_t marker[8];
                constexpr uint8_t graffiti[] = {0xe2, 0x00, 0x0a, 0x81, 0x41, 0x00, 0x07, 0x01};
                type = read(0x13a100, marker, sizeof(marker)) &&
                       std::memcmp(marker, graffiti, sizeof(marker)) == 0
                           ? deviceTypeTreo180g : deviceTypeTreo180;
                romBytes = 4u << 20;
            } else if (creation == 0xb9deb640 && checksum == 0xb53a) {
                type = deviceTypeTreo270;
                romBytes = 4u << 20;
            } else if (creation == 0xba9b7917 && checksum == 0xf0cc && size == 4u << 20) {
                type = deviceTypeTreo300;
                romBytes = 4u << 20;
            }
            if (type != deviceTypeInvalid && (size == romBytes || size == 16u << 20))
                info.profile = deviceProfile5(type);
            info.visorPlatinumRom = size == 2u << 20 &&
                                    creation == 0xb62db16e && checksum == 0x5f1f;
        }
        return info;
    }
    if (info.headerVersion == 1) {
        constexpr char manufacturer[] = "Palm Computing";
        if (flags || size > rom68kMaxSize5 || size % 0x1000 ||
            reset < rom68kEzBase5 || reset - rom68kEzBase5 >= size ||
            std::memcmp(h + 0x30, manufacturer, sizeof(manufacturer)) != 0) return info;
        // OS 2.0 has the serial HotSync transport. The Professional also has the Net Library.
        auto type = deviceTypePilot1000;
        if (rom68kHasText5(size, read, "PADHTAL Library"))
            type = rom68kHasText5(size, read, "Net Library") ? deviceTypePilotProfessional : deviceTypePilotPersonal;
        info.profile = deviceProfile5(type);
        return info;
    }
    const auto* dana = deviceProfileNamed5("alphasmart-dana");
    if (info.headerVersion == 5 && info.companyId == dana->companyId && info.halId == dana->halId) {
        // Dana has a VZ small card and a second card at 32 KiB, with padding after it.
        if (!(flags & 0x0040) || (flags & 0x0001) || size != dana->norSize ||
            cardBytes < sizeof(h) || cardBytes > 0x8000 ||
            reset < 0x10000000 || reset - 0x10000000 >= cardBytes)
            return info;
        uint8_t big[0x100];
        if (!read(0x8000, big, sizeof(big))) return info;
        auto word = [&](unsigned at) {
            return uint32_t(big[at]) << 24 | uint32_t(big[at + 1]) << 16 |
                   uint32_t(big[at + 2]) << 8 | big[at + 3];
        };
        for (unsigned i = 0; i < sizeof(name); ++i) if (big[0x10 + i] != uint8_t(name[i])) return info;
        const auto bigReset = word(4), length = word(0x6c);
        if (word(8) != 0xfeedbeef || big[0x0c] || big[0x0d] != 5 ||
            !(big[0x0f] & 0x40) || (big[0x0f] & 1) || word(0x7e) != info.companyId ||
            word(0x82) != info.halId || length < sizeof(big) || length > size - 0x8000 ||
            bigReset < 0x10008000 || bigReset - 0x10008000 >= length) return info;
        info.profile = dana;
        return info;
    }
    // Card flags: 0x0001 RAM only, 0x0020 runs on the 68EZ328, 0x0040 on the 68VZ328. A VZ ROM has a version 5
    // header whose company and HAL IDs name the device.
    if (info.headerVersion == 5 && (flags & 0x0040) && !(flags & 0x0021)) {
        const bool mirroredT415 = size > rom68kVzMaxSize5;
        if (mirroredT415) {
            const auto* t415 = deviceProfile5(deviceTypeT415);
            if (info.companyId != t415->companyId || info.halId != t415->halId ||
                size != 2 * rom68kVzMaxSize5) return info;
            // The retail T415 dump can contain two copies of its 4 MiB flash.
            std::vector<uint8_t> first(0x10000), mirror(first.size());
            for (uint64_t at = 0; at < rom68kVzMaxSize5; at += first.size()) {
                if (!read(at, first.data(), first.size()) ||
                    !read(at + rom68kVzMaxSize5, mirror.data(), mirror.size()) || first != mirror)
                    return info;
            }
            size = rom68kVzMaxSize5;
        }
        if (size % 0x1000 || cardBytes > size) return info;
        if (reset < rom68kVzBase5 || reset - rom68kVzBase5 >= size) return info;
        // A ROM split into a small card and a big one (m515, m130, m520) names its device in the big card's
        // header, as Cloudpilot reads it; the m520's small card carries the m505's IDs.
        const uint32_t big = be32(0x68);
        uint8_t b[0x100];
        if (big >= rom68kVzBase5 && big - rom68kVzBase5 >= cardBytes && big - rom68kVzBase5 <= size - sizeof(b) &&
            read(big - rom68kVzBase5, b, sizeof(b))) {
            auto bigBe32 = [&](unsigned at) {
                return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3];
            };
            bool named = bigBe32(8) == 0xfeedbeef && ((b[0x0c] << 8) | b[0x0d]) == 5;
            for (unsigned i = 0; named && i < sizeof(name); ++i) named = b[0x10 + i] == uint8_t(name[i]);
            if (named) info.companyId = bigBe32(0x7e), info.halId = bigBe32(0x82);
        }
        for (const auto& p : deviceProfiles5) {
            if (p.detect != DeviceDetect5::romHeader68k || p.board != DeviceBoard5::vz328 ||
                deviceTypeUsesUpstream68kRom5(p.deviceType) || (mirroredT415 && p.deviceType != deviceTypeT415) ||
                deviceTypeIsDana5(p.deviceType) || info.companyId != p.companyId || info.halId != p.halId) continue;
            info.profile = &p;
            return info;
        }
        return info;
    }
    // The Palm III's ROMs have no EZ, VZ or 0x0080 flag: header version 2, 3 or 5, with the Palm III's HAL ID from
    // version 5. Symbol's scanner ROMs carry ScanMgr and the Palm VII's carry "RAM NetIF"; the Palm III has neither.
    if ((info.headerVersion == 2 || info.headerVersion == 3 || info.headerVersion == 5) && !(flags & 0x00e1)) {
        const auto* iii = deviceProfileNamed5("palm-iii");
        if (info.headerVersion == 5 && (info.companyId != iii->companyId || info.halId != iii->halId)) return info;
        if (size > rom68kMaxSize5 || size % 0x1000 || cardBytes > size) return info;
        if (reset < rom68kEzBase5 || reset - rom68kEzBase5 >= size) return info;
        if (rom68kHasText5(size, read, "ScanMgr") || rom68kHasText5(size, read, "RAM NetIF")) return info;
        if (info.headerVersion == 2 && flags == 0 && cardBytes == 0x128000 &&
            rom68kHasText5(size, read, "16C650A Serial Driver") && rom68kHasText5(size, read, "IrSerial Library")) {
            info.profile = deviceProfile5(deviceTypePilot2MbUpgrade);
            return info;
        }
        info.profile = iii;
        return info;
    }
    if (info.headerVersion < 3 || info.headerVersion > 5 || (flags & 0x0001) || !(flags & 0x0020)) return info;
    if (size > rom68kMaxSize5 || size % 0x1000 || cardBytes > size) return info;
    if (reset < rom68kEzBase5 || reset - rom68kEzBase5 >= size) return info;
    // The m100 and m105 ROMs have a version 4 header with no HAL ID. Cloudpilot tells their family by the
    // clock database only the m100 series carries, and the two only by the device chosen (2 or 8 MiB).
    // The family is the m100 until the user chooses the m105.
    if (info.headerVersion < 5 && rom68kHasText5(size, read, "cclkPalmClock")) {
        info.profile = deviceProfileNamed5("palm-m100");
        return info;
    }
    for (const auto& p : deviceProfiles5) {
        if (p.detect != DeviceDetect5::romHeader68k || p.board != DeviceBoard5::ez328 ||
            p.deviceType == deviceTypePalmIII || deviceTypeUsesUpstream68kRom5(p.deviceType)) continue;
        if (info.headerVersion >= 5 && (info.companyId != p.companyId || info.halId != p.halId)) continue;
        info.profile = &p;
        return info;
    }
    return info;
}

// Header bytes for EPOC ROMs and the Series 5mx Pro v1.09 boot flash.
inline constexpr size_t psion5mxProBootHeaderBytes5 = 0x27c;
enum class DeviceEpocRom5 { none, revo, revo618c, series5mx, mc218, series5mxPro, series5, series5Early, series5EarlyRepaired, osaris, geofox, series7, series7Patch, netBook, netPad, netPad247 };
inline constexpr size_t psionSeries5HeaderBytes5 = 0xd0;
inline constexpr size_t psionSeries5NameOffset5 = 0x7bab8, psionSeries5EarlyNameOffset5 = 0x7a454;
inline constexpr char psionSeries5RomName5[] = "SERIES5 R1";

inline constexpr DeviceFirmwareFile5 psionSeries5Build113Firmware5{
    "S5_v1.00(113)_eng.bin", psionSeries5RomBytes5,
    "37fbd91093dfe80b49d7925da54d945eb1ee5126618aecbdd931c217d46552ce", 0xb4dd658a,
};

inline constexpr DeviceFirmwareFile5 psionSeries5Firmware5[] = {
    {"S5_v1.01(145)_eng.bin", psionSeries5RomBytes5,
      "6c98c2a1b5e9cca26e9075779973a4f39222d9ab9fae9123acfa5315d9ed279a", 0x1d386469},
    {"S5_v1.01(145)_ger.bin", psionSeries5RomBytes5,
      "91c384d94ac29b9a317216dc2d014c2797917f6fa20108647f0886ae48b8c479", 0x8f45aff3},
    {"S5_v1.01(145)_ita.bin", psionSeries5RomBytes5,
      "4660c499b629df4060b926e4206e8f5760362deeea9d459d61a47fc9279a5fdb", 0x798fcc74},
    {"S5_v1.01(145)_nl.bin", psionSeries5RomBytes5,
      "d2fd7e8b0ff01dca6ac5382c4a318c7ea26bf0c09e36d2ea687ce7815308c7c0", 0x2eccb3b0},
    {"sys$rom.bin", psionSeries5RomBytes5,
      "42e255222dfe3e436b020e7e51e3286e38f955ffe889e4e1a4b43bf649143d6a", 0x560bcc41},
    psionSeries5Build113Firmware5,
};

inline DeviceEpocRom5 deviceProfilePsionSeries5Rom5(const uint8_t* header, const uint8_t* name145,
                                                    const uint8_t* name113) {
    auto word = [&](size_t at) {
        return uint32_t(header[at]) | uint32_t(header[at + 1]) << 8 | uint32_t(header[at + 2]) << 16 |
               uint32_t(header[at + 3]) << 24;
    };
    if (word(0) != 0xea00003e || word(4) || word(0x8c) != 0x50000000 || word(0x90) != psionSeries5RomBytes5 ||
        word(0x94) < 0x50000000 || word(0x94) >= 0x50000000 + psionSeries5RomBytes5 ||
        word(0x98) != 0x80100000 || word(0x9c) != 0x80000000 || word(0xcc))
        return DeviceEpocRom5::none;
    constexpr auto nameBytes = sizeof(psionSeries5RomName5) - 1;
    if (word(0x80) == 0x00910101 && !std::memcmp(name145, psionSeries5RomName5, nameBytes))
        return DeviceEpocRom5::series5;
    if (word(0x80) == 0x00710001 && !std::memcmp(name113, psionSeries5RomName5, nameBytes))
        return DeviceEpocRom5::series5Early;
    return DeviceEpocRom5::none;
}

inline constexpr DeviceFirmwareFile5 osarisFirmware5[] = {
    {"Osaris_v1.02(209)_eng.bin", 8u << 20,
     "da4895c9363b098bd2247180ce92e978dd1e34e4c80995a9fd61adae72b032d3", 0x2ea9ff1e},
    {"Osaris_v1.02(209)_fre.bin", 8u << 20,
     "05ce4f3a4879c75fee75fa4b1896444ff8db0b721abf8ee1fe02f0e457ae1605", 0x9cbe31d0},
};
inline constexpr size_t osarisHeaderBytes5 = 0xd0;

// The Series 5mx OEM build 254 (no Psion branding) comes as its 9.55 MiB of used ROM; the logical ROM in its
// header is the full 16 MiB. The core pads it to 16 MiB of erased flash, so both sizes are taken.
inline constexpr size_t psion5mxBuild254RomBytes5 = 0x98e000;

inline constexpr DeviceFirmwareFile5 psionNetBookBootFlash5{
    "nb_bl_v011.bin", 2u << 20,
    "76d18f8b9cc86a7a338274d151b14ef4bdb36d86402e169debc3e56313cc7d1a", 0xd98d3302,
};
inline constexpr DeviceFirmwareFile5 psionNetBookOs5{
    "NB_450UK.IMG", 0xdf9100,
    "d2db75389b32b32798df794cab234476416a01090d879ddc5af42e844204cdfa", 0x7a3f8590,
};

inline constexpr DeviceFirmwareFile5 psionNetPadFirmware5{
    "netPad_v1.40(174)_ger.bin", 16u << 20,
    "ba901d548cabe801033d9827adb1cfb48937bd308b015af1b4968ef8acb84a02", 0x71e8efaa,
};

inline constexpr DeviceFirmwareFile5 psionNetPad247Updater5{
    "Netpad.img", 0xbba004,
    "094ca2458b1c63864feeb01b3ead5c9008948830f86da21f5da567cfecc64e5f", 0xe7b439c9,
};
inline constexpr size_t psionNetPad247RomOffset5 = 0xc0000;
inline constexpr DeviceFirmwareFile5 psionNetPad247Flash5{
    "netPad_v1.75(247)_eng.bin", 16u << 20,
    "ee5b2aa7090994505ed70d0e500f808f47eea63cbf609609a6390c32ab6454e6", 0x1668f6b4,
};

inline bool deviceProfilePsionNetPadHeader5(const uint8_t* data, size_t bytes) {
    return data && bytes >= 0x94 && std::memcmp(data, "\x3e\x00\x00\xea", 4) == 0 &&
           std::memcmp(data + 0x0c, "\x80\x00\x00\x00", 4) == 0 &&
           std::memcmp(data + 0x80, "\x01\x28\xae\x00", 4) == 0 &&
           std::memcmp(data + 0x8c, "\x00\x00\x00\x50\x00\x00\xb0\x00", 8) == 0;
}

inline bool deviceProfilePsionNetPad247Header5(const uint8_t* data, size_t bytes) {
    return data && bytes >= 0x94 && std::memcmp(data, "\x3f\x00\x00\xea", 4) == 0 &&
           std::memcmp(data + 0x80, "\x01\x4b\xf7\x00", 4) == 0 &&
           std::memcmp(data + 0x8c, "\x00\x00\x00\x50\x00\x00\xb0\x00", 8) == 0;
}

inline DeviceEpocRom5 deviceProfileEpocRom5(const uint8_t* data, size_t size) {
    constexpr size_t revoSize = 8u << 20, mc218Size = 12u << 20, fullSize = 16u << 20;
    if (!data) return DeviceEpocRom5::none;
    if (size == psionNetPadFirmware5.bytes && deviceProfilePsionNetPadHeader5(data, size))
        return frondSync::Sha256Hex(data, size) == psionNetPadFirmware5.sha256
            ? DeviceEpocRom5::netPad : DeviceEpocRom5::none;
    if (size == psionNetPad247Updater5.bytes && std::memcmp(data + 8, "EPOCnetP", 8) == 0)
        return frondSync::Sha256Hex(data, size) == psionNetPad247Updater5.sha256
            ? DeviceEpocRom5::netPad247 : DeviceEpocRom5::none;
    if (size == psionNetPad247Flash5.bytes && deviceProfilePsionNetPad247Header5(data, size))
        return frondSync::Sha256Hex(data, size) == psionNetPad247Flash5.sha256
            ? DeviceEpocRom5::netPad247 : DeviceEpocRom5::none;
    if (size == psionNetBookBootFlash5.bytes && frondSync::Sha256Hex(data, size) == psionNetBookBootFlash5.sha256)
        return DeviceEpocRom5::netBook;
    if (size == (4u << 20) + 0x100 &&
        frondSync::Sha256Hex(data, size) == "f29f6455a3673c62a91800db2d45aed071565bb99d12c3dfff468774387e9e5a")
        return DeviceEpocRom5::series7Patch;
    if ((size == mc218Size || size == fullSize) &&
        std::memcmp(data, "\x3e\x00\x00\xea", 4) == 0 &&
        std::memcmp(data + 12, "\x80\xff\xbf\x00", 4) == 0) {
        // Builds 754 and 756, as full flash dumps, raw boot images and boot images padded with erased flash.
        constexpr const char* known[] = {
            "803c3d8a14c01fa11f4da616508695680415c21d6e6d9af9a9ecc86a296032ba",
            "b9aaf76dac7307e0db4f6180d67c260e2faebbc6eb987f1d621b4c153b605c23",
            "756ea663606334d445fab027ddef521a6bf9bb1f704738c08e51630d82d5a413",
            "8372c3f6ed3f496d0b0bd9dd37f69036c00c8211fa947d524dc17cd02763fc0e",
            "5f49edaba610a0847b81ac7b03c5bc7039f0431b7e880857d742899769b2a142",
            "df24e89155008f172aa6dcb3acdaf958ab156ba1ccbda2306eb4dfac45b3f07e",
        };
        const auto hash = frondSync::Sha256Hex(data, size);
        for (const auto* image : known)
            if (hash == image) return DeviceEpocRom5::series7;
        return DeviceEpocRom5::none;
    }
    if (size == psionSeries5RomBytes5) {
        const auto kind = deviceProfilePsionSeries5Rom5(data, data + psionSeries5NameOffset5,
                                                       data + psionSeries5EarlyNameOffset5);
        if (kind == DeviceEpocRom5::series5Early &&
            frondSync::Sha256Hex(data, size) == psionSeries5Build113Firmware5.sha256)
            return DeviceEpocRom5::series5EarlyRepaired;
        return kind;
    }
    auto word = [&](size_t at) {
        return uint32_t(data[at]) | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24;
    };
    if (size == psion5mxProBootFlash5.bytes)
        return word(0) == 0xea000006 && word(4) == 0xea000006 && word(0x18) == 0xea00199b && word(0x278) == 0xeb0033ed
            ? DeviceEpocRom5::series5mxPro : DeviceEpocRom5::none;
    if (size != revoSize && size != mc218Size && size != fullSize && size != psion5mxBuild254RomBytes5)
        return DeviceEpocRom5::none;
    if (size == revoSize && word(0) == 0xea00003e && word(4) == 0 && word(0x80) == 0x00d10201 &&
        word(0x84) == 0xfe692c00 && word(0x8c) == 0x50000000 && word(0x90) == size &&
        word(0x94) == 0x50000ca0 && word(0x98) == 0x80000000 && word(0xcc) == 0x50001710)
        return DeviceEpocRom5::osaris;
    if (size == revoSize && word(0) == 0xea00003e && word(4) == 0 && word(0x80) == 0x00920101 &&
        word(0x84) == 0x2fc43000 && word(0x8c) == 0x50000000 && word(0x90) == size &&
        word(0x94) == 0x50001010 && word(0x98) == 0x80100000 && word(0x9c) == 0x80000000 && word(0xcc) == 0)
        return DeviceEpocRom5::geofox;
    // The MC218 has 12 MiB of physical ROM in a 16 MiB logical ROM image.
    if (word(0) != 0xea00003e || word(4) != 0xea0003cc || word(0x8c) != 0x50000000 ||
        word(0x90) != (size == mc218Size || size == psion5mxBuild254RomBytes5 ? fullSize : size))
        return DeviceEpocRom5::none;
    if (size == revoSize) return DeviceEpocRom5::revo;
    if (size == psion5mxBuild254RomBytes5)
        return word(0x80) == 0x00fe0501 && word(0x84) == 0x5f691000 ? DeviceEpocRom5::series5mx : DeviceEpocRom5::none;
    if (size == mc218Size)
        return word(0x80) == 0x01030501 && word(0x84) == 0xba96d000 ? DeviceEpocRom5::mc218 : DeviceEpocRom5::none;
    if (word(0x80) == 0x01040501 && word(0x84) == 0xbde61000) return DeviceEpocRom5::series5mx;
    if (word(0x80) == 0x00fe0501 && word(0x84) == 0x5f691000) return DeviceEpocRom5::series5mx;
    if (word(0x80) == 0x000e0801) return DeviceEpocRom5::revo618c;
    return DeviceEpocRom5::none;
}

// The default device for a recognised EPOC ROM.
inline DeviceType5 deviceProfileEpocDevice5(DeviceEpocRom5 rom) {
    return rom == DeviceEpocRom5::revo ? deviceTypePsionRevo
           : rom == DeviceEpocRom5::revo618c ? deviceTypePsionRevo618c
           : rom == DeviceEpocRom5::series5mx ? deviceTypePsion5mx
           : rom == DeviceEpocRom5::mc218 ? deviceTypePsionMc218
           : rom == DeviceEpocRom5::series5mxPro ? deviceTypePsion5mxPro
           : (rom == DeviceEpocRom5::series5 || rom == DeviceEpocRom5::series5EarlyRepaired) ? deviceTypePsionSeries5
           : rom == DeviceEpocRom5::osaris ? deviceTypeOregonOsaris
           : (rom == DeviceEpocRom5::netPad || rom == DeviceEpocRom5::netPad247) ? deviceTypePsionNetPad
           : rom == DeviceEpocRom5::netBook ? deviceTypePsionNetBook
           : rom == DeviceEpocRom5::series7 ? deviceTypePsionSeries7
           : rom == DeviceEpocRom5::geofox ? deviceTypeGeofoxOne : deviceTypeInvalid;
}
inline bool deviceProfileTakesEpocRom5(int32_t deviceType, DeviceEpocRom5 rom) {
    if (rom == DeviceEpocRom5::revo) return deviceType == deviceTypePsionRevo || deviceType == deviceTypePsionRevoPlus;
    return deviceType != deviceTypeInvalid && deviceType == deviceProfileEpocDevice5(rom);
}

// Whether a chosen 68k device can take a ROM whose header named info.profile. The IIIx, IIIxe, V, Vx, IIIe,
// m100 and m105 share the EZ board and ROM format, and the header can't tell all of them apart (the IIIe has
// no ROM of its own), so any of them may be chosen for their ROM and frond-68k's full check decides; the IIIc
// takes only its own ROM. The Dana
// Wireless takes the Dana's ROM, and a VZ Palm takes a ROM with its company and HAL IDs (the WorkPad c500 the
// m500's).
inline bool deviceProfileTakes68kRom5(const DeviceProfile5& chosen, const Device68kRomInfo5& info) {
    if (!info.profile) return false;
    if (info.profile == &chosen) return true;
    if (deviceTypeUsesUpstream68kRom5(chosen.deviceType) || deviceTypeUsesUpstream68kRom5(info.profile->deviceType))
        return info.upstream.takes(chosen.name);
    if (deviceTypeIsPilot5(chosen.deviceType) || deviceTypeIsPilot5(info.profile->deviceType))
        return chosen.deviceType == deviceTypePilot5000 && info.profile->deviceType == deviceTypePilot1000;
    if (deviceTypeIsPilotUpgrade5(chosen.deviceType) || deviceTypeIsPilotUpgrade5(info.profile->deviceType))
        return deviceTypeIsPilotUpgrade5(chosen.deviceType) && deviceTypeIsPilotUpgrade5(info.profile->deviceType);
    if (deviceTypeIsVzVisor5(chosen.deviceType) || deviceTypeIsVzVisor5(info.profile->deviceType))
        return chosen.deviceType == deviceTypeVisorPro && info.profile->deviceType == deviceTypeVisorNeo;
    if (deviceTypeIsLego5(chosen.deviceType) || deviceTypeIsLego5(info.profile->deviceType))
        return chosen.deviceType == deviceTypeVisor && info.profile->deviceType == deviceTypeVisorDeluxe;
    if (chosen.deviceType == deviceTypeTreo300 || info.profile->deviceType == deviceTypeTreo300)
        return false;
    if (deviceTypeIsTreoGsm5(chosen.deviceType) || deviceTypeIsTreoGsm5(info.profile->deviceType))
        return deviceTypeIsTreoGsm5(chosen.deviceType) && deviceTypeIsTreoGsm5(info.profile->deviceType) &&
               chosen.deviceType != deviceTypeTreo270 && info.profile->deviceType != deviceTypeTreo270;
    if (chosen.deviceType == deviceTypeDanaWireless) return info.profile->deviceType == deviceTypeDana;
    if (chosen.board == DeviceBoard5::vz328)
        return !deviceTypeIsDana5(chosen.deviceType) && info.profile->board == DeviceBoard5::vz328 &&
               chosen.companyId == info.profile->companyId && chosen.halId == info.profile->halId;
    // The IIIc's ROM (its own HAL ID) goes to the IIIc only and the IIIc takes no other; the rest of the EZ
    // devices share the IIIx family's ROMs.
    if (chosen.deviceType == deviceTypeIIIc || info.profile->deviceType == deviceTypeIIIc) return false;
    // The Palm III's ROMs (68328, no EZ flag) are its own too.
    if (chosen.deviceType == deviceTypePalmIII || info.profile->deviceType == deviceTypePalmIII) return false;
    return chosen.board == DeviceBoard5::ez328 && info.profile->board == DeviceBoard5::ez328;
}

// The internal type for a name Frond can run, or deviceTypeInvalid.
inline DeviceType5 deviceTypeNamed5(const char* name) {
    const auto* profile = deviceProfileNamed5(name);
    return profile ? profile->deviceType : deviceTypeInvalid;
}

// The fixed name of a built device, or nullptr.
inline const char* deviceName5(int32_t deviceType) {
    const auto* profile = deviceProfile5(deviceType);
    return profile ? profile->name : nullptr;
}

inline DeviceArt deviceArtFor5(int32_t deviceType) {
    const auto* profile = deviceProfile5(deviceType);
    return profile ? profile->art : DeviceArt::none;
}

// Whether frond (the ARM runner) can start it with the Palm OS tools (setup recipes, app runner, benchmark
// replay). Native qualification can precede desktop/Android acceptance. Art reservations and inventory-only
// profiles have no board and cannot enter a runner. HHE uses its own split-ROM boot harness.
inline bool deviceProfileRunnerEligible5(int32_t deviceType) {
    if (deviceType == deviceTypeCasioBe300) return false;
    const auto* profile = deviceProfile5(deviceType);
    return profile && (profile->support != DeviceSupport5::staged || deviceTypeIsPalmOmap15xx5(deviceType)) &&
           !deviceTypeIsJornada5(deviceType) && deviceType != deviceTypeZaurusCollie && !deviceTypeIsNewton5(deviceType) &&
           profile->board != DeviceBoard5::none && profile->board != DeviceBoard5::pxa255H4350 &&
           profile->board != DeviceBoard5::ez328 &&
           profile->board != DeviceBoard5::vz328 && profile->board != DeviceBoard5::sz328 &&
           profile->board != DeviceBoard5::s3c2442Rx1950 && profile->board != DeviceBoard5::s3c2442Rx5915 &&
           !deviceTypeIsZaurusNand5(deviceType) && deviceType != deviceTypeA300 && !deviceTypeIsPsionEpoc5(deviceType) &&
           profile->board != DeviceBoard5::sh7707HpLx && profile->board != DeviceBoard5::siboAsic9 &&
           profile->board != DeviceBoard5::s3c2410DeviceEmulator && profile->board != DeviceBoard5::pxa310Ipaq210 &&
           profile->board != DeviceBoard5::sonyHhe && profile->board != DeviceBoard5::pxa270AximX51v && profile->board != DeviceBoard5::omap1710Nokia770 &&
           profile->board != DeviceBoard5::omap2420NokiaN8x0 && profile->board != DeviceBoard5::omap3430NokiaN900 &&
           profile->board != DeviceBoard5::magiccapSony && profile->board != DeviceBoard5::magiccapEnvoy &&
           profile->board != DeviceBoard5::rita && profile->board != DeviceBoard5::elanSc400 &&
           profile->board != DeviceBoard5::intelE3g && profile->board != DeviceBoard5::omap1510Helen && profile->board != DeviceBoard5::linda &&
           profile->board != DeviceBoard5::omap2420NokiaE90;
}

// The OS a device runs, from its board. Palm OS guest services (installing, the application list, hard reset)
// only exist on Palm OS.
enum class DeviceOs5 { palmOs, windowsCe, linuxOs, epoc, magiccap, symbian, newtonOs, geos };
inline DeviceOs5 deviceProfileOs5(const DeviceProfile5& profile) {
    if (profile.cohort == DeviceCohort5::communicatorFlash) return DeviceOs5::geos;
    if (deviceTypeIsNewton5(profile.deviceType)) return DeviceOs5::newtonOs;
    if (profile.cohort == DeviceCohort5::magiccapRom) return DeviceOs5::magiccap;
    if (profile.board == DeviceBoard5::rita || profile.board == DeviceBoard5::omap1510Helen ||
        profile.board == DeviceBoard5::linda || profile.board == DeviceBoard5::omap2420NokiaE90) return DeviceOs5::symbian;
    if (profile.board == DeviceBoard5::pxa210A300 || profile.board == DeviceBoard5::sa1110Collie || deviceTypeIsZaurusNand5(profile.deviceType) || profile.board == DeviceBoard5::omap1710Nokia770 ||
        profile.board == DeviceBoard5::omap2420NokiaN8x0 || profile.board == DeviceBoard5::omap3430NokiaN900)
        return DeviceOs5::linuxOs;
    if (deviceTypeIsPsionEpoc5(profile.deviceType) || deviceTypeIsSibo5(profile.deviceType)) return DeviceOs5::epoc;
    if (profile.board == DeviceBoard5::vr4131Be300) return DeviceOs5::windowsCe;
    if (profile.board == DeviceBoard5::pxa310Ipaq210 || profile.board == DeviceBoard5::s3c2442Rx1950 ||
        profile.board == DeviceBoard5::sh7707HpLx || profile.board == DeviceBoard5::s3c2410DeviceEmulator ||
        profile.board == DeviceBoard5::pxa255H4350 || profile.board == DeviceBoard5::pxa270AximX51v ||
        profile.board == DeviceBoard5::sa1110Jornada720 || profile.board == DeviceBoard5::sa1100Jornada820 ||
        profile.board == DeviceBoard5::s3c2442Rx5915)
        return DeviceOs5::windowsCe;
    return DeviceOs5::palmOs;
}

// Devices frond-68k runs instead of frond.
inline bool deviceProfileRuns68k5(int32_t deviceType) {
    const auto* profile = deviceProfile5(deviceType);
    return profile && (profile->board == DeviceBoard5::ez328 || profile->board == DeviceBoard5::vz328 ||
                       profile->board == DeviceBoard5::sz328);
}

// Direct PPP needs the ROM's Net Library: the 68k devices have it except the Pilot 1000, Pilot 5000 and PalmPilot
// Personal (the OS 2.0 Personal and OS 1.0 ROMs carry none; the Professional and the 2 MB Upgrade's OS 3.0 do).
inline bool deviceProfileDirectPpp5(int32_t deviceType) {
    return deviceProfileRuns68k5(deviceType) && deviceType != deviceTypePilot1000 && deviceType != deviceTypePilot5000 &&
           deviceType != deviceTypePilotPersonal;
}

// Hardware tracked by the profile, one bit each. A part the device doesn't have is hidden; one it has that
// Frond doesn't run yet is greyed with deviceHardwareReason5; the rest work.
enum class DeviceHardware5 : uint64_t {
    network = 1u << 0,          // the Network row: host network over Wi-Fi or NAT; not the Zaurus, whose is its CF card
    infraredKeyboard = 1u << 1, // an infrared keyboard, on devices with infrared and no full keyboard of their own
    serial = 1u << 2,
    usb = 1u << 3,
    infrared = 1u << 4,
    bluetooth = 1u << 5,
    microphone = 1u << 6,
    camera = 1u << 7,
    serialKeyboard = 1u << 8,   // the Palm Portable Keyboard, a serial port choice
    compactFlash = 1u << 9,
    usbHost = 1u << 10,
    display = 1u << 11,
    touch = 1u << 12,
    backlight = 1u << 13,
    buttons = 1u << 14,
    jogDial = 1u << 15,
    builtInKeyboard = 1u << 16,
    holdSwitch = 1u << 17,
    memoryStick = 1u << 18,
    internalMedia = 1u << 19,
    speaker = 1u << 20,
    headphones = 1u << 21,
    battery = 1u << 22,
    indicators = 1u << 23,
    atrac = 1u << 24,
    smaf = 1u << 25,
    phs = 1u << 26,
    wiredRemote = 1u << 27,
    lid = 1u << 28,              // the Treo 180, 270 and 300 flip lid's switch
    callAudio = 1u << 29,        // phone call audio through the host speaker and microphone
    mobitex = 1u << 30,
    infraredRemote = 1u << 31,
    compactFlashModem = uint64_t{1} << 32,
    modem = uint64_t{1} << 33,
    pcCard = uint64_t{1} << 34,
    ardisRadio = uint64_t{1} << 35,
    eeprom = uint64_t{1} << 36,
    rtc = uint64_t{1} << 37,
    smartCard = uint64_t{1} << 38,
    touchpad = uint64_t{1} << 39,
    externalDisplay = uint64_t{1} << 40,
    vibrator = uint64_t{1} << 41,
    localTalk = uint64_t{1} << 42,
    gps = uint64_t{1} << 43,
};
inline constexpr DeviceHardware5 deviceHardwareAll5[] = {
    DeviceHardware5::network, DeviceHardware5::infraredKeyboard, DeviceHardware5::serial, DeviceHardware5::usb,
    DeviceHardware5::infrared, DeviceHardware5::bluetooth, DeviceHardware5::microphone, DeviceHardware5::camera,
    DeviceHardware5::serialKeyboard, DeviceHardware5::compactFlash, DeviceHardware5::usbHost,
    DeviceHardware5::display, DeviceHardware5::touch, DeviceHardware5::backlight,
    DeviceHardware5::buttons, DeviceHardware5::jogDial, DeviceHardware5::builtInKeyboard, DeviceHardware5::holdSwitch,
    DeviceHardware5::memoryStick, DeviceHardware5::internalMedia, DeviceHardware5::speaker, DeviceHardware5::headphones,
    DeviceHardware5::battery, DeviceHardware5::indicators, DeviceHardware5::atrac, DeviceHardware5::smaf,
    DeviceHardware5::phs, DeviceHardware5::wiredRemote, DeviceHardware5::lid, DeviceHardware5::callAudio,
    DeviceHardware5::mobitex, DeviceHardware5::infraredRemote, DeviceHardware5::compactFlashModem,
    DeviceHardware5::modem, DeviceHardware5::pcCard, DeviceHardware5::ardisRadio, DeviceHardware5::eeprom,
    DeviceHardware5::rtc, DeviceHardware5::smartCard, DeviceHardware5::touchpad, DeviceHardware5::externalDisplay,
    DeviceHardware5::vibrator, DeviceHardware5::localTalk,
    DeviceHardware5::gps};
inline constexpr const char* deviceHardwareName5(DeviceHardware5 part) {
    switch (part) {
        case DeviceHardware5::network: return "network";
        case DeviceHardware5::infraredKeyboard: return "infrared-keyboard";
        case DeviceHardware5::serial: return "serial";
        case DeviceHardware5::usb: return "usb";
        case DeviceHardware5::infrared: return "infrared";
        case DeviceHardware5::bluetooth: return "bluetooth";
        case DeviceHardware5::microphone: return "microphone";
        case DeviceHardware5::camera: return "camera";
        case DeviceHardware5::serialKeyboard: return "serial-keyboard";
        case DeviceHardware5::compactFlash: return "compact-flash";
        case DeviceHardware5::usbHost: return "usb-host";
        case DeviceHardware5::display: return "display";
        case DeviceHardware5::touch: return "touch";
        case DeviceHardware5::backlight: return "backlight";
        case DeviceHardware5::buttons: return "buttons";
        case DeviceHardware5::jogDial: return "jog-dial";
        case DeviceHardware5::builtInKeyboard: return "built-in-keyboard";
        case DeviceHardware5::holdSwitch: return "hold-switch";
        case DeviceHardware5::memoryStick: return "memory-stick";
        case DeviceHardware5::internalMedia: return "internal-media";
        case DeviceHardware5::speaker: return "speaker";
        case DeviceHardware5::headphones: return "headphones";
        case DeviceHardware5::battery: return "battery";
        case DeviceHardware5::indicators: return "indicators";
        case DeviceHardware5::atrac: return "atrac";
        case DeviceHardware5::smaf: return "smaf";
        case DeviceHardware5::phs: return "phs";
        case DeviceHardware5::wiredRemote: return "wired-remote";
        case DeviceHardware5::mobitex: return "mobitex";
        case DeviceHardware5::infraredRemote: return "infrared-remote";
        case DeviceHardware5::compactFlashModem: return "compact-flash-modem";
        case DeviceHardware5::modem: return "modem";
        case DeviceHardware5::pcCard: return "pc-card";
        case DeviceHardware5::ardisRadio: return "ardis-radio";
        case DeviceHardware5::eeprom: return "eeprom";
        case DeviceHardware5::rtc: return "rtc";
        case DeviceHardware5::smartCard: return "smart-card";
        case DeviceHardware5::touchpad: return "touchpad";
        case DeviceHardware5::externalDisplay: return "external-display";
        case DeviceHardware5::vibrator: return "vibrator";
        case DeviceHardware5::localTalk: return "localtalk";
        case DeviceHardware5::gps: return "gps";
        case DeviceHardware5::lid: return "lid";
        case DeviceHardware5::callAudio: return "call-audio";
    }
    return "";
}
// The note or tooltip on a greyed row, the same words in the core and both apps. Frond doesn't run the part
// yet; the device doesn't have it; the firmware image doesn't have it.
inline constexpr const char* deviceHardwareReason5 = "Not emulated yet";
inline constexpr const char* deviceUnsupportedReason5 = "Not supported yet";  // a Frond feature, not hardware
inline constexpr const char* deviceAbsentReason5 = "Not on this device";
inline constexpr const char* deviceImageReason5 = "Not in this image";
inline constexpr const char* h4350UsbReason5 = deviceHardwareReason5;

// What Frond runs, from the capabilities.
inline uint64_t deviceProfileSupportedHardware5(const DeviceProfile5& p) {
    if (p.cohort == DeviceCohort5::communicatorFlash)
        return p.frontend.available
            ? uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::buttons) |
              uint64_t(DeviceHardware5::builtInKeyboard) | uint64_t(DeviceHardware5::lid) |
              uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::rtc) |
              uint64_t(DeviceHardware5::modem) | uint64_t(DeviceHardware5::callAudio) |
              (p.capabilities.microphone ? uint64_t(DeviceHardware5::microphone) : 0) |
              (p.capabilities.serial ? uint64_t(DeviceHardware5::serial) : 0) |
              (p.capabilities.infrared ? uint64_t(DeviceHardware5::infrared) : 0) |
              (p.capabilities.network ? uint64_t(DeviceHardware5::network) : 0) |
              (p.capabilities.sound ? uint64_t(DeviceHardware5::speaker) : 0)
            : 0;
    if (p.board == DeviceBoard5::linda)
        return uint64_t(DeviceHardware5::speaker) | uint64_t(DeviceHardware5::microphone) |
               uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::buttons) |
               uint64_t(DeviceHardware5::builtInKeyboard) | uint64_t(DeviceHardware5::lid) |
               uint64_t(DeviceHardware5::serial) | uint64_t(DeviceHardware5::infrared) |
               uint64_t(DeviceHardware5::rtc) | uint64_t(DeviceHardware5::internalMedia);
    const auto& caps = p.capabilities;
    if (p.deviceType == deviceTypeCasioBe300)
        return uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
               uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::buttons) |
               uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::speaker) |
               uint64_t(DeviceHardware5::camera) | uint64_t(DeviceHardware5::compactFlash) |
               uint64_t(DeviceHardware5::compactFlashModem);
    if (p.deviceType == deviceTypeA300)
        return uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
               uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::buttons) |
               uint64_t(DeviceHardware5::compactFlash) | uint64_t(DeviceHardware5::speaker) |
               uint64_t(DeviceHardware5::headphones) | uint64_t(DeviceHardware5::battery) |
               uint64_t(DeviceHardware5::microphone) | uint64_t(DeviceHardware5::infrared) |
               uint64_t(DeviceHardware5::usb);
    if (p.board == DeviceBoard5::s3c2442Rx5915)
        return uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) | uint64_t(DeviceHardware5::buttons) |
               uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::battery) |
               uint64_t(DeviceHardware5::indicators) | uint64_t(DeviceHardware5::speaker) |
               uint64_t(DeviceHardware5::headphones) | uint64_t(DeviceHardware5::microphone) |
               uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::bluetooth) |
               uint64_t(DeviceHardware5::network) | uint64_t(DeviceHardware5::gps) |
               uint64_t(DeviceHardware5::internalMedia);
    const bool palmOs = deviceProfileOs5(p) == DeviceOs5::palmOs;
    auto bit = [](bool on, DeviceHardware5 part) { return on ? uint64_t(part) : 0u; };
    if (deviceTypeIsNokiaS80v25(p.deviceType)) {
        if (!p.frontend.available) return 0;
        return uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::buttons) |
               uint64_t(DeviceHardware5::builtInKeyboard) | uint64_t(DeviceHardware5::lid) |
               uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::callAudio) | uint64_t(DeviceHardware5::network) |
               bit(caps.sound, DeviceHardware5::speaker) | bit(caps.microphone, DeviceHardware5::microphone) |
               bit(caps.infrared, DeviceHardware5::infrared) | bit(caps.bluetooth, DeviceHardware5::bluetooth) |
               bit(caps.usb, DeviceHardware5::usb) | bit(p.frontend.camera, DeviceHardware5::camera);
    }
    if (p.deviceType == deviceTypeNokiaE90)
        return uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::buttons) |
               uint64_t(DeviceHardware5::builtInKeyboard) | uint64_t(DeviceHardware5::lid) |
               uint64_t(DeviceHardware5::battery);
    if (deviceTypeIsJornada5(p.deviceType)) {
        if (!p.frontend.available) return 0;
        const bool touchscreen = p.deviceType != deviceTypeHpJornada820;
        return uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::buttons) | uint64_t(DeviceHardware5::builtInKeyboard) |
               uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::compactFlash) | uint64_t(DeviceHardware5::backlight) |
               uint64_t(DeviceHardware5::pcCard) | bit(caps.sound, DeviceHardware5::speaker) | bit(caps.microphone, DeviceHardware5::microphone) |
               bit(caps.serial, DeviceHardware5::serial) | bit(caps.usb, DeviceHardware5::usb) |
               bit(caps.infrared, DeviceHardware5::infrared) |
               bit(touchscreen, DeviceHardware5::touch) | bit(touchscreen, DeviceHardware5::headphones) |
               bit(!touchscreen, DeviceHardware5::touchpad) | bit(!touchscreen, DeviceHardware5::usbHost);
    }
    if (p.deviceType == deviceTypeZaurusCollie)
        return uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) | uint64_t(DeviceHardware5::backlight) |
               uint64_t(DeviceHardware5::buttons) | uint64_t(DeviceHardware5::builtInKeyboard) | uint64_t(DeviceHardware5::battery) |
               uint64_t(DeviceHardware5::speaker) | uint64_t(DeviceHardware5::microphone) | uint64_t(DeviceHardware5::headphones) |
               uint64_t(DeviceHardware5::compactFlash) | bit(caps.usb, DeviceHardware5::usb) |
               bit(caps.serial, DeviceHardware5::serial) | bit(caps.infrared, DeviceHardware5::infrared);
    const bool hhe = p.board == DeviceBoard5::sonyHhe;
    const bool x51v = p.board == DeviceBoard5::pxa270AximX51v;
    const bool tj = p.board == DeviceBoard5::imx1ClieTj;
    const bool nx = deviceTypeIsClieNx5(p.deviceType);
    const bool hheMedia = hhe && p.deviceType != deviceTypeClieTH55;
    const bool maemo = deviceTypeIsMaemo5(p.deviceType);
    if (deviceTypeIsNewton5(p.deviceType) && p.frontend.available) {
        const bool emate = p.deviceType == deviceTypeEmate300;
        const bool handheld = p.deviceType == deviceTypeNewtonMp2000 || p.deviceType == deviceTypeNewtonMp2100;
        const bool original = p.deviceType == deviceTypeNewtonOmp;
        return bit(true, DeviceHardware5::display) | bit(true, DeviceHardware5::touch) |
               bit(!handheld, DeviceHardware5::buttons) | bit(true, DeviceHardware5::battery) |
               bit(caps.serial, DeviceHardware5::serial) | bit(caps.infrared, DeviceHardware5::infrared) |
               bit(caps.sound, DeviceHardware5::speaker) |
               bit(newtonCard::supported(static_cast<DeviceType5>(p.deviceType), 1, newtonCard::Media::sram) ||
                   newtonCard::supported(static_cast<DeviceType5>(p.deviceType), 1, newtonCard::Media::ethernet),
                   DeviceHardware5::pcCard) |
               bit(original, DeviceHardware5::localTalk) | bit(emate, DeviceHardware5::builtInKeyboard) |
               bit(emate, DeviceHardware5::headphones) | bit(emate, DeviceHardware5::lid) |
               bit(emate || p.deviceType == deviceTypeNewtonMp130, DeviceHardware5::backlight) |
               bit(p.board == DeviceBoard5::voyager || p.deviceType == deviceTypeNewtonMp120 ||
                   p.deviceType == deviceTypeMotorolaMarco || p.deviceType == deviceTypeNewtonMp130,
                   DeviceHardware5::internalMedia);
    }
    const bool magiccap = p.cohort == DeviceCohort5::magiccapRom && p.frontend.available;
    return bit(hhe || tj || nx || x51v || maemo || magiccap, DeviceHardware5::display) |
           bit(hhe || tj || nx || x51v || maemo || magiccap, DeviceHardware5::touch) |
           bit(magiccap, DeviceHardware5::pcCard) |
           // The PIC-2000's built-in modem runs as a Hayes modem on the host; the Envoy's is pending.
           bit(magiccap && p.deviceType == deviceTypeMagicLinkPic2000, DeviceHardware5::modem) |
           bit(magiccap && p.deviceType == deviceTypeMotorolaEnvoy,
               DeviceHardware5::ardisRadio) |
           bit(magiccap && p.deviceType == deviceTypeMotorolaEnvoy, DeviceHardware5::eeprom) |
           bit((hhe && p.deviceType != deviceTypeClieVZ90) || tj || nx || x51v || maemo, DeviceHardware5::backlight) |
           bit(hhe || tj || nx || x51v || maemo || magiccap, DeviceHardware5::buttons) | bit(hhe || tj || nx, DeviceHardware5::jogDial) |
           bit((hhe || nx || deviceTypeIsClieRedwood5(p.deviceType) || p.deviceType == deviceTypePalmTungstenW ||
                p.deviceType == deviceTypePalmTungstenC ||
                (p.deviceType == deviceTypeNokiaN810 || p.deviceType == deviceTypeNokiaN900)) &&
               caps.keyboard,
               DeviceHardware5::builtInKeyboard) |
           bit(p.frontend.holdSupported, DeviceHardware5::holdSwitch) |
           bit((hhe || p.board == DeviceBoard5::rita || tj || nx) && p.frontend.memoryStick, DeviceHardware5::memoryStick) |
           bit(hheMedia || maemo, DeviceHardware5::internalMedia) |
           bit((hhe || tj || nx || x51v || maemo || magiccap || p.board == DeviceBoard5::rita || p.deviceType == deviceTypeLegendP168) &&
               caps.sound, DeviceHardware5::speaker) | bit(hhe || nx || x51v || maemo || (tj && deviceTypeIsClieTjCodec5(p.deviceType)) ||
               p.deviceType == deviceTypePalmTungstenE || p.deviceType == deviceTypePalmZire71 ||
               p.deviceType == deviceTypePalmTreo600, DeviceHardware5::headphones) |
           bit(hhe || tj || nx || x51v || maemo, DeviceHardware5::battery) |
           bit((hhe || tj || x51v || deviceTypeIsPxaTungsten5(p.deviceType)) && caps.ledColours, DeviceHardware5::indicators) |
           bit(deviceTypeIsPxaTungsten5(p.deviceType) && caps.vibrate, DeviceHardware5::vibrator) |
           bit((caps.network || deviceProfileHasPalmSdioWifi5(p.deviceType)) && !deviceTypeIsZaurus5(p.deviceType),
               DeviceHardware5::network) |
           // The Dana and the Treos have their own keyboards.
           bit(palmOs && caps.keyboard && caps.infrared && !hhe && !deviceTypeIsDana5(p.deviceType) &&
               !deviceTypeIsPxaTreo5(p.deviceType) && p.deviceType != deviceTypeTreo90 &&
               p.deviceType != deviceTypePalmTungstenW && p.deviceType != deviceTypePalmTungstenC &&
               !deviceTypeIsTreoPhone5(p.deviceType), DeviceHardware5::infraredKeyboard) |
           bit(deviceTypeHasMobitex5(p.deviceType), DeviceHardware5::mobitex) |
           bit(caps.serial, DeviceHardware5::serial) |
           bit(caps.usb && p.deviceType != deviceTypeH4350, DeviceHardware5::usb) |
           bit(caps.infrared, DeviceHardware5::infrared) | bit(caps.bluetooth, DeviceHardware5::bluetooth) |
           bit(caps.microphone, DeviceHardware5::microphone) | bit(p.frontend.camera, DeviceHardware5::camera) |
           bit((caps.serial && deviceProfileSerialKeyboard5(p.deviceType)) || (magiccap && caps.keyboard),
               DeviceHardware5::serialKeyboard) |
           bit(x51v || deviceTypeIsClieNx73Board5(p.deviceType) || p.deviceType == deviceTypeIpaq210 || p.deviceType == deviceTypeClieVZ90 ||
               p.deviceType == deviceTypeTrgPro || p.deviceType == deviceTypeZaurusCollie || p.deviceType == deviceTypeHandEra330 || p.deviceType == deviceTypeTosa,
               DeviceHardware5::compactFlash) |
           bit(p.deviceType == deviceTypeTrgPro || p.deviceType == deviceTypeHandEra330, DeviceHardware5::compactFlashModem) |
           bit(p.deviceType == deviceTypeIpaq210 || p.deviceType == deviceTypeTosa || deviceTypeIsN8x05(p.deviceType),
               DeviceHardware5::usbHost) |
           bit(nx || deviceTypeIsNokiaS80v25(p.deviceType) || deviceTypeIsTreoPhone5(p.deviceType), DeviceHardware5::lid) |
           bit(deviceTypeIsTreoPhone5(p.deviceType), DeviceHardware5::callAudio);
}

// What the device has that Frond doesn't run yet; anything else it doesn't run, it doesn't have. Palm made
// the Portable Keyboard for the V, m100 and m500 connectors too, and Frond only runs the cradle-port one.
// It never fit the Pilot 1000 and 5000. Every device with infrared can take an infrared keyboard, except
// those with a full keyboard of their own: the Zaurus, the Psions, Osaris and Geofox, the HP 360LX, the Dana,
// the Treo 90 to 300 and the CLIÉ UX40 and UX50.
inline bool deviceProfileFullKeyboard5(int32_t deviceType) {
    if (deviceType >= deviceTypeNokia9000 && deviceType <= deviceTypeNokia9110i) return true;
    return deviceTypeIsNokiaCommunicator5(deviceType) || deviceType == deviceTypeZaurusCollie || deviceTypeIsZaurusNand5(deviceType) || deviceTypeIsPsionEpoc5(deviceType) ||
           deviceTypeIsSibo5(deviceType) ||
           deviceType == deviceTypeHp360lx || deviceTypeIsDana5(deviceType) || deviceType == deviceTypeTreo90 ||
           deviceTypeIsTreoPhone5(deviceType) || deviceType == deviceTypePalmTreo600 ||
           deviceTypeIsTreo700p5(deviceType) || deviceTypeIsTreo6805(deviceType) || deviceTypeIsClieUx5(deviceType) ||
           deviceTypeIsClieRedwood5(deviceType) || deviceType == deviceTypePalmTungstenW ||
           deviceType == deviceTypeSonyEricssonP910 || deviceType == deviceTypePalmTungstenC;
}
// The Cloudpilot device ID for a 68k device type, null for the others.
inline const char* deviceProfileCloudpilotId5(int32_t deviceType) {
    switch (deviceType) {
        case deviceTypePilotProfessional:
        case deviceTypePilotPersonal: return "PalmPilot";
        case deviceTypePilot1000:
        case deviceTypePilot5000: return "Pilot";
        case deviceTypePilot2MbUpgrade: return "PalmPilotGordon";
        case deviceTypePilotOriginal2MbUpgrade: return "PilotGordon";
        case deviceTypePalmIII: return "PalmIII";
        case deviceTypePalmVII: return "PalmVII";
        case deviceTypePalmVIIEZ: return "PalmVIIEZ";
        case deviceTypePalmVIIx: return "PalmVIIx";
        case deviceTypePalmI705: return "PalmI705";
        case deviceTypePalmTungstenW: return "PalmI710";
        case deviceTypeAcerS11: return "Acer-S11";
        case deviceTypeTrgPro: return "TRGpro";
        case deviceTypeHandEra330: return "HandEra330";
        case deviceTypeLegendP168: return "Legend-P168";
        case deviceTypeClieNR70V: case deviceTypeClieNR70: return "NR70";
        case deviceTypeClieN700C: case deviceTypeClieN710C: case deviceTypeClieN770C: return "PEG-N700C/N710C";
        case deviceTypeClieT650C: case deviceTypeClieT675C: case deviceTypeClieSJ33: return "YSX1230";
        case deviceTypeIIIx: return "PalmIIIx";
        case deviceTypeIIIe: return "PalmIIIe";
        case deviceTypeIIIxe: return "PalmIIIxe";
        case deviceTypeVisor: return "Visor";
        case deviceTypeVisorDeluxe: return "VisorDeluxe";
        case deviceTypeVisorSolo: return "VisorSolo";
        case deviceTypeVisorPlatinum: return "VisorPlatinum";
        case deviceTypeVisorEdge: return "VisorEdge";
        case deviceTypeVisorPrism: return "VisorPrism";
        case deviceTypeVisorNeo: return "VisorNeo";
        case deviceTypeVisorPro: return "VisorPro";
        case deviceTypeTreo90: return "Treo90";
        case deviceTypeTreo180: return "Treo180";
        case deviceTypeTreo180g: return "Treo180g";
        case deviceTypeTreo270: return "Treo270";
        case deviceTypeTreo300: return "Treo300";
        case deviceTypeV: return "PalmV";
        case deviceTypeVx: return "PalmVx";
        case deviceTypeM100: return "PalmM100";
        case deviceTypeM105: return "PalmM105";
        case deviceTypeM125: return "PalmM125";
        // The WorkPad c500 is an m500 sold by IBM, on the same ROM.
        case deviceTypeM500: case deviceTypeC500: return "PalmM500";
        case deviceTypeIIIc: return "PalmIIIc";
        case deviceTypeM505: return "PalmM505";
        case deviceTypeM515: return "PalmM515";
        case deviceTypeM130: return "PalmM130";
        case deviceTypeM520: return "PalmM520";
        case deviceTypeT415: return "PEG-T400";
        case deviceTypeClieS300: return "PEG-S300";
        case deviceTypeClieS320: return "PEG-S320";
        case deviceTypeClieS360: return "PEG-S360";
        case deviceTypeClieN600C: case deviceTypeClieN610C: return "PEG-N600C/N610C";
        case deviceTypeClieT600C: case deviceTypeClieT615C: case deviceTypeClieT625C: return "PEG-T600";
        case deviceTypeClieSJ22: return "PEG-SJ22";
        case deviceTypeClieSL10: return "PEG-SL10";
        case deviceTypeDana: return "AlphaSmartDana";
        case deviceTypeDanaWireless: return "DanaWireless";
        default: return nullptr;
    }
}
// Whether Charging reaches the guest. The 68k devices take it only where Cloudpilot's
// EmDevice::BatteryChargingSupported does: the ones with a modelled charger input or dock status. The
// Palm III, the Pilots, the Visors except the Edge, the Treos and the other 68k Palms don't. Devices run
// by the other cores take it.
inline bool deviceProfileChargingEmulated5(const DeviceProfile5& p) {
    if (p.board == DeviceBoard5::linda) return false;

    if (p.deviceType == deviceTypeCasioBe300) return false;
    if (deviceTypeIsNewton5(p.deviceType)) return false;
    if (!deviceProfileCloudpilotId5(p.deviceType)) return true;
    if (deviceTypeIsClieSz5(p.deviceType)) return true;
    switch (p.deviceType) {
        case deviceTypeVisorEdge: case deviceTypeIIIc: case deviceTypeV: case deviceTypeVx: case deviceTypeM130:
        case deviceTypeDana: case deviceTypeDanaWireless: case deviceTypeM500: case deviceTypeC500:
        case deviceTypeM505: case deviceTypeM515: case deviceTypeM520: case deviceTypeT415:
        case deviceTypeClieS300: case deviceTypeClieS320: case deviceTypeClieS360:
        case deviceTypeClieN600C: case deviceTypeClieN610C:
        case deviceTypeClieT600C: case deviceTypeClieT615C: case deviceTypeClieT625C:
        case deviceTypeClieSJ22: case deviceTypePalmI705: case deviceTypeAcerS11: case deviceTypeHandEra330:
        case deviceTypePalmTungstenW: return true;
        default: return false;
    }
}
inline uint64_t deviceProfilePendingHardware5(const DeviceProfile5& p) {
    if (p.cohort == DeviceCohort5::communicatorFlash) {
        const auto bit = [](DeviceHardware5 part) { return uint64_t(part); };
        return (bit(DeviceHardware5::display) | bit(DeviceHardware5::buttons) |
                bit(DeviceHardware5::builtInKeyboard) | bit(DeviceHardware5::battery) |
                bit(DeviceHardware5::serial) | bit(DeviceHardware5::infrared) |
                bit(DeviceHardware5::speaker) | bit(DeviceHardware5::microphone) |
                bit(DeviceHardware5::callAudio) | bit(DeviceHardware5::modem) |
                bit(DeviceHardware5::network) | bit(DeviceHardware5::lid) |
                bit(DeviceHardware5::internalMedia) | bit(DeviceHardware5::rtc)) &
               ~deviceProfileSupportedHardware5(p);
    }
    if (p.board == DeviceBoard5::linda)
        return uint64_t(DeviceHardware5::headphones) | uint64_t(DeviceHardware5::battery) |
               uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::callAudio) |
               uint64_t(DeviceHardware5::modem) | uint64_t(DeviceHardware5::network);

    if (p.deviceType == deviceTypeZaurusCollie)
        return (uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::serial) |
                uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::wiredRemote) |
                uint64_t(DeviceHardware5::indicators)) & ~deviceProfileSupportedHardware5(p);
    if (deviceTypeIsNokiaCommunicator5(p.deviceType)) {
        uint64_t hardware = 0;
        for (const auto part : {DeviceHardware5::display, DeviceHardware5::backlight, DeviceHardware5::buttons,
                                DeviceHardware5::builtInKeyboard, DeviceHardware5::lid, DeviceHardware5::battery,
                                DeviceHardware5::speaker, DeviceHardware5::microphone, DeviceHardware5::headphones,
                                DeviceHardware5::callAudio, DeviceHardware5::infrared, DeviceHardware5::bluetooth,
                                DeviceHardware5::usb, DeviceHardware5::network})
            hardware |= uint64_t(part);
        if (p.deviceType == deviceTypeNokia9500 || p.deviceType == deviceTypeNokiaE90)
            hardware |= uint64_t(DeviceHardware5::camera);
        if (p.deviceType == deviceTypeNokiaE90)
            hardware |= uint64_t(DeviceHardware5::gps) | uint64_t(DeviceHardware5::vibrator) |
                        uint64_t(DeviceHardware5::indicators);
        return hardware & ~deviceProfileSupportedHardware5(p);
    }
    if (deviceTypeIsNewton5(p.deviceType)) {
        const auto bit = [](DeviceHardware5 part) { return uint64_t(part); };
        uint64_t hardware = bit(DeviceHardware5::display) | bit(DeviceHardware5::touch) |
                            bit(DeviceHardware5::buttons) | bit(DeviceHardware5::battery) |
                            bit(DeviceHardware5::serial) | bit(DeviceHardware5::infrared) |
                            bit(DeviceHardware5::speaker) | bit(DeviceHardware5::pcCard);
        if (p.board != DeviceBoard5::voyager) hardware |= bit(DeviceHardware5::localTalk);
        if (p.board == DeviceBoard5::voyager || p.deviceType == deviceTypeNewtonMp130)
            hardware |= bit(DeviceHardware5::backlight) | bit(DeviceHardware5::internalMedia) |
                        bit(DeviceHardware5::serialKeyboard);
        if (p.deviceType == deviceTypeNewtonMp120 || p.deviceType == deviceTypeMotorolaMarco)
            hardware |= bit(DeviceHardware5::internalMedia);
        if (p.deviceType == deviceTypeNewtonMp130) hardware |= bit(DeviceHardware5::infraredRemote);
        if (p.deviceType == deviceTypeEmate300)
            hardware |= bit(DeviceHardware5::builtInKeyboard) | bit(DeviceHardware5::headphones) |
                        bit(DeviceHardware5::lid);
        if (p.deviceType == deviceTypeNewtonMp2000 || p.deviceType == deviceTypeNewtonMp2100)
            hardware |= bit(DeviceHardware5::microphone);
        if (p.deviceType == deviceTypeMotorolaMarco) hardware |= bit(DeviceHardware5::ardisRadio);
        if (p.deviceType == deviceTypeSiemensNotePhone) hardware |= bit(DeviceHardware5::modem);
        return hardware & ~deviceProfileSupportedHardware5(p);
    }
    uint64_t pending = p.deviceType == deviceTypeH4350 ? uint64_t(DeviceHardware5::usb) : 0;
    if (p.board == DeviceBoard5::vr4131Be300)
        pending |= uint64_t(DeviceHardware5::serial) | uint64_t(DeviceHardware5::usb);
    if (p.board == DeviceBoard5::sa1110Jornada720)
        pending |= uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
                   uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::buttons) |
                   uint64_t(DeviceHardware5::builtInKeyboard) | uint64_t(DeviceHardware5::battery) |
                   uint64_t(DeviceHardware5::speaker) | uint64_t(DeviceHardware5::headphones) |
                   uint64_t(DeviceHardware5::microphone) | uint64_t(DeviceHardware5::serial) |
                   uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::usb) |
                   uint64_t(DeviceHardware5::compactFlash) | uint64_t(DeviceHardware5::pcCard) |
                   uint64_t(DeviceHardware5::smartCard) | uint64_t(DeviceHardware5::modem);
    if (p.board == DeviceBoard5::sa1100Jornada820)
        pending |= uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touchpad) |
                   uint64_t(DeviceHardware5::externalDisplay) | uint64_t(DeviceHardware5::backlight) |
                   uint64_t(DeviceHardware5::buttons) | uint64_t(DeviceHardware5::builtInKeyboard) |
                   uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::speaker) |
                   uint64_t(DeviceHardware5::microphone) | uint64_t(DeviceHardware5::serial) |
                   uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::usbHost) |
                   uint64_t(DeviceHardware5::compactFlash) | uint64_t(DeviceHardware5::pcCard) |
                   uint64_t(DeviceHardware5::modem);
    if (p.cohort == DeviceCohort5::magiccapRom) {
        pending |= uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
                   uint64_t(DeviceHardware5::buttons) | uint64_t(DeviceHardware5::serialKeyboard) |
                   uint64_t(DeviceHardware5::serial) |
                   uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::speaker) |
                   uint64_t(DeviceHardware5::microphone) | uint64_t(DeviceHardware5::pcCard) |
                   uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::rtc);
        if (p.deviceType != deviceTypeMagicLinkPic2000)
            pending |= uint64_t(DeviceHardware5::modem);
        if (p.deviceType == deviceTypeMagicLinkPic1000 || p.deviceType == deviceTypeMagicLinkPic2000)
            pending |= uint64_t(DeviceHardware5::holdSwitch) | uint64_t(DeviceHardware5::infraredRemote);
        if (p.deviceType == deviceTypeMotorolaEnvoy)
            pending |= uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::indicators) |
                       uint64_t(DeviceHardware5::ardisRadio) | uint64_t(DeviceHardware5::eeprom);
    }
    if (p.board == DeviceBoard5::s3c2442Rx5915)
        pending |= uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
                   uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::buttons) |
                   uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::indicators) |
                   uint64_t(DeviceHardware5::speaker) | uint64_t(DeviceHardware5::headphones) |
                   uint64_t(DeviceHardware5::microphone) | uint64_t(DeviceHardware5::usb) |
                   uint64_t(DeviceHardware5::bluetooth) | uint64_t(DeviceHardware5::network) |
                   uint64_t(DeviceHardware5::gps) | uint64_t(DeviceHardware5::internalMedia);
    if (p.board == DeviceBoard5::rita)
        pending |= uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
                   uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::buttons) |
                   uint64_t(DeviceHardware5::jogDial) | uint64_t(DeviceHardware5::lid) |
                   uint64_t(DeviceHardware5::internalMedia) | uint64_t(DeviceHardware5::memoryStick) |
                   uint64_t(DeviceHardware5::serial) | uint64_t(DeviceHardware5::vibrator) |
                   uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::bluetooth) |
                   uint64_t(DeviceHardware5::network) | uint64_t(DeviceHardware5::modem) |
                   uint64_t(DeviceHardware5::callAudio) | uint64_t(DeviceHardware5::speaker) |
                   uint64_t(DeviceHardware5::microphone) | uint64_t(DeviceHardware5::headphones) |
                   uint64_t(DeviceHardware5::camera) | uint64_t(DeviceHardware5::battery) |
                   uint64_t(DeviceHardware5::rtc) | uint64_t(DeviceHardware5::indicators);
    if (p.deviceType == deviceTypeAximX51v)
        pending |= uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
                   uint64_t(DeviceHardware5::buttons) |
                   uint64_t(DeviceHardware5::infrared) |
                   uint64_t(DeviceHardware5::infraredKeyboard);
    if (p.deviceType == deviceTypeClieS360) pending |= uint64_t(DeviceHardware5::wiredRemote);
    if (p.deviceType == deviceTypeClieT600C || p.deviceType == deviceTypeClieT615C ||
        p.deviceType == deviceTypeClieT625C)
        pending |= uint64_t(DeviceHardware5::infraredRemote);
    if (deviceTypeIsClieSz5(p.deviceType) || deviceTypeIsClieN7xx5(p.deviceType))
        pending |= uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::serial) |
                   uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::headphones) |
                   uint64_t(DeviceHardware5::atrac) | uint64_t(DeviceHardware5::wiredRemote);
    if (deviceTypeIsClieSz5(p.deviceType) && p.deviceType != deviceTypeClieSJ33)
        pending |= uint64_t(DeviceHardware5::infraredRemote);
    if (p.deviceType == deviceTypePalmTungstenW)
        pending |= uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::callAudio) |
                   uint64_t(DeviceHardware5::headphones);
    if (p.deviceType == deviceTypeLegendP168)
        pending |= uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::headphones) |
                   uint64_t(DeviceHardware5::infrared);
    if (p.deviceType == deviceTypeHandEra330) pending |= uint64_t(DeviceHardware5::network);
    if (p.cohort == DeviceCohort5::clieHhe)
        pending |= uint64_t(DeviceHardware5::atrac) | uint64_t(DeviceHardware5::smaf);
    if (p.cohort == DeviceCohort5::clieTj)
        pending |= uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
                   uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::buttons) |
                   uint64_t(DeviceHardware5::jogDial) |
                   uint64_t(DeviceHardware5::speaker) | uint64_t(DeviceHardware5::battery) |
                   uint64_t(DeviceHardware5::indicators) | uint64_t(DeviceHardware5::infrared) |
                   uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::serial);
    if (p.deviceType == deviceTypeClieTJ25) pending |= uint64_t(DeviceHardware5::holdSwitch);
    if (p.deviceType == deviceTypeClieTJ27 || p.deviceType == deviceTypeClieTJ37)
        pending |= uint64_t(DeviceHardware5::camera);
    if (p.deviceType == deviceTypeClieTJ37) pending |= uint64_t(DeviceHardware5::network);
    if (p.deviceType == deviceTypeClieUX50 || p.deviceType == deviceTypeClieTH55 ||
        p.deviceType == deviceTypeClieVZ90)
        pending |= uint64_t(DeviceHardware5::network);
    if (deviceTypeIsClieNx5(p.deviceType))
        pending |= uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
                   uint64_t(DeviceHardware5::backlight) | uint64_t(DeviceHardware5::buttons) |
                   uint64_t(DeviceHardware5::builtInKeyboard) | uint64_t(DeviceHardware5::jogDial) |
                   uint64_t(DeviceHardware5::lid) | uint64_t(DeviceHardware5::memoryStick) |
                   uint64_t(DeviceHardware5::compactFlash) | uint64_t(DeviceHardware5::speaker) |
                   uint64_t(DeviceHardware5::headphones) | uint64_t(DeviceHardware5::microphone) |
                   uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::indicators) |
                   uint64_t(DeviceHardware5::serial) |
                   uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::atrac) |
                   uint64_t(DeviceHardware5::wiredRemote);
    if (p.deviceType == deviceTypeClieNX73V || p.deviceType == deviceTypeClieNZ90)
        pending |= uint64_t(DeviceHardware5::bluetooth);
    if (deviceTypeIsClieUx5(p.deviceType) || p.deviceType == deviceTypeClieTH55)
        pending |= uint64_t(DeviceHardware5::serial) |
                   uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::infrared) |
                   uint64_t(DeviceHardware5::bluetooth) | uint64_t(DeviceHardware5::microphone) |
                   uint64_t(DeviceHardware5::camera) | uint64_t(DeviceHardware5::display) |
                   uint64_t(DeviceHardware5::touch) | uint64_t(DeviceHardware5::backlight) |
                   uint64_t(DeviceHardware5::buttons) | uint64_t(DeviceHardware5::jogDial) |
                   uint64_t(DeviceHardware5::holdSwitch) | uint64_t(DeviceHardware5::memoryStick) |
                   uint64_t(DeviceHardware5::speaker) | uint64_t(DeviceHardware5::headphones) |
                   uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::indicators);
    if (p.deviceType == deviceTypeClieVZ90)
        pending |= uint64_t(DeviceHardware5::compactFlash) | uint64_t(DeviceHardware5::phs) |
                   uint64_t(DeviceHardware5::wiredRemote) |
                   uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::infrared) |
                   uint64_t(DeviceHardware5::display) | uint64_t(DeviceHardware5::touch) |
                   uint64_t(DeviceHardware5::buttons) | uint64_t(DeviceHardware5::jogDial) |
                   uint64_t(DeviceHardware5::holdSwitch) | uint64_t(DeviceHardware5::memoryStick) |
                   uint64_t(DeviceHardware5::speaker) | uint64_t(DeviceHardware5::headphones) |
                   uint64_t(DeviceHardware5::battery) | uint64_t(DeviceHardware5::indicators) |
                   uint64_t(DeviceHardware5::internalMedia);
    if (deviceTypeIsClieUx5(p.deviceType))
        pending |= uint64_t(DeviceHardware5::builtInKeyboard) | uint64_t(DeviceHardware5::internalMedia);
    if (p.deviceType == deviceTypePalmTungstenT5 || p.deviceType == deviceTypePalmLifeDrive)
        pending |= uint64_t(DeviceHardware5::network) | uint64_t(DeviceHardware5::serial) |
                   uint64_t(DeviceHardware5::usb) | uint64_t(DeviceHardware5::infrared) |
                   uint64_t(DeviceHardware5::bluetooth);
    if (deviceTypeIsTungstenSlider5(p.deviceType))
        pending |= uint64_t(DeviceHardware5::serial) | uint64_t(DeviceHardware5::usb) |
                   uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::bluetooth) |
                   uint64_t(DeviceHardware5::infraredKeyboard) | uint64_t(DeviceHardware5::microphone);
    if (p.deviceType == deviceTypePalmTreo600)
        pending |= uint64_t(DeviceHardware5::serial) | uint64_t(DeviceHardware5::microphone) |
                   uint64_t(DeviceHardware5::callAudio);
    if (deviceTypeIsTreo700p5(p.deviceType) || deviceTypeIsTreo6805(p.deviceType))
        pending |= uint64_t(DeviceHardware5::serial) | uint64_t(DeviceHardware5::usb) |
                   uint64_t(DeviceHardware5::infrared) | uint64_t(DeviceHardware5::bluetooth) |
                   uint64_t(DeviceHardware5::microphone) | uint64_t(DeviceHardware5::camera) |
                   uint64_t(DeviceHardware5::callAudio);
    // Infrared Frond doesn't run yet counts too.
    if ((p.capabilities.infrared || (pending & uint64_t(DeviceHardware5::infrared))) &&
        p.board != DeviceBoard5::rita && p.cohort != DeviceCohort5::magiccapRom && !deviceProfileFullKeyboard5(p.deviceType))
        pending |= uint64_t(DeviceHardware5::infraredKeyboard);
    if (deviceProfileRuns68k5(p.deviceType) && p.capabilities.serial && !deviceTypeIsPilot5(p.deviceType) &&
        (p.group == DeviceGroup5::palmClassic || p.group == DeviceGroup5::handspring || p.group == DeviceGroup5::ibm))
        pending |= uint64_t(DeviceHardware5::serialKeyboard);
    return pending & ~deviceProfileSupportedHardware5(p);
}

inline bool deviceProfileInfraredPrinter5(const DeviceProfile5& p) {
    return p.capabilities.infrared && p.board != DeviceBoard5::rita && p.board != DeviceBoard5::linda &&
           (!deviceTypeIsNewton5(p.deviceType) || p.deviceType == deviceTypeEmate300);
}

inline uint64_t deviceProfilePresentHardware5(const DeviceProfile5& p) {
    return deviceProfileSupportedHardware5(p) | deviceProfilePendingHardware5(p);
}
inline bool deviceProfileHas5(const DeviceProfile5& p, DeviceHardware5 part) {
    return (deviceProfilePresentHardware5(p) & uint64_t(part)) != 0;
}
inline bool deviceProfileRuns5(const DeviceProfile5& p, DeviceHardware5 part) {
    return (deviceProfileSupportedHardware5(p) & uint64_t(part)) != 0;
}

// The clock an ARM device runs at in Original speed before its guest has set one: the profile's CPU
// clock, 100 MHz for the boards without one (the Zodiac works its own out). PXA devices then follow
// their CCCR and CLKCFG.
inline uint32_t deviceProfileOriginalHz5(int32_t deviceType) {
    if (deviceProfileRuns68k5(deviceType)) return 100000000;
    const auto* profile = deviceProfile5(deviceType);
    return profile && profile->cpuHz ? profile->cpuHz : 100000000;
}

inline DeviceStorageSlot5 deviceProfileStorageSlot5(const DeviceProfile5& profile) {
    return profile.frontend.sdSlot ? DeviceStorageSlot5::sd : profile.frontend.storageSlot;
}

// Physical IDs match EmHAL::Slot and ExternalStorage; labels are one-based.
enum class DeviceCardSlot5 : int { sd0 = 0, memoryStick = 1, sd2 = 2 };
enum class DeviceCardFamily5 { sdsc, legacyMmc, memoryStick, memoryStickPro, ata };
struct DeviceCardSlotInfo5 {
    DeviceCardSlot5 id;
    unsigned label;
    DeviceStorageSlot5 kind;
};
inline unsigned deviceProfileCardSlotCount5(const DeviceProfile5& p) {
    return deviceTypeIsDana5(p.deviceType) || p.board == DeviceBoard5::imx1Zodiac ||
        p.deviceType == deviceTypeHandEra330 || deviceTypeIsN8x05(p.deviceType) || p.deviceType == deviceTypeNokiaN900 ? 2 :
        deviceProfileStorageSlot5(p) == DeviceStorageSlot5::none ? 0 : 1;
}
inline bool deviceProfileCardSlot5(const DeviceProfile5& p, unsigned index, DeviceCardSlotInfo5& out) {
    if (index >= deviceProfileCardSlotCount5(p)) return false;
    auto kind = deviceProfileStorageSlot5(p);
    if (index == 1 && p.deviceType == deviceTypeHandEra330) kind = DeviceStorageSlot5::pcCard;
    if (index == 1 && (p.deviceType == deviceTypeNokiaN810 || p.deviceType == deviceTypeNokiaN900)) kind = DeviceStorageSlot5::mmc;
    out = {kind == DeviceStorageSlot5::memoryStick ? DeviceCardSlot5::memoryStick :
           index ? DeviceCardSlot5::sd2 : DeviceCardSlot5::sd0, index + 1, kind};
    return true;
}
struct DeviceCardRule5 {
    uint64_t minBytes{}, maxBytes{};
    const uint64_t* sizes{};
    unsigned sizeCount{};
    bool legacyCsd{};
    const uint64_t* guestSizes{};
    unsigned guestSizeCount{};
    bool legacyCsdFull{};  // C_SIZE may reach 0xFFF, as the Maemo MMC slots allow
    bool legacyCsdWide{};  // and cards past 1 GiB with 1024-byte blocks, as the Nokia 9300 allows
};
inline constexpr uint64_t danaMmcSizes5[] = {32ull<<20, 64ull<<20, 128ull<<20, 256ull<<20};
inline constexpr uint64_t danaGuestCardSizes5[] = {32ull<<20};
// Sizes the m125, m500 and c500 have been seen to mount.
inline constexpr uint64_t vzPalmGuestCardSizes5[] = {32ull<<20};
// Linked SD/MMC and PC Card slots on DragonBall devices.
inline bool deviceProfileLinkedCards5(const DeviceProfile5& p) {
    return p.deviceType == deviceTypeTrgPro || p.deviceType == deviceTypeLegendP168 ||
           (p.board == DeviceBoard5::vz328 && deviceProfileStorageSlot5(p) == DeviceStorageSlot5::sd);
}
// DragonBall Memory Stick slots use the linked card file.
inline bool deviceProfileLinkedStick5(const DeviceProfile5& p) {
    return deviceProfileRuns68k5(p.deviceType) && deviceProfileStorageSlot5(p) == DeviceStorageSlot5::memoryStick;
}
inline bool deviceProfileCardRule5(const DeviceProfile5& p, DeviceCardSlot5 slot,
                                  DeviceCardFamily5 family, DeviceCardRule5& rule) {
    rule = {};
    bool found = false;
    DeviceCardSlotInfo5 info{};
    for (unsigned n=0; deviceProfileCardSlot5(p,n,info); ++n)
        if (info.id == slot) { found = true; break; }
    if (!found) return false;
    if (info.kind == DeviceStorageSlot5::sd && family == DeviceCardFamily5::sdsc) {
        rule = {p.sdMin, p.sdMax};
    } else if (info.kind == DeviceStorageSlot5::pcCard && family == DeviceCardFamily5::ata) {
        rule = {p.sdMin, p.deviceType == deviceTypeHandEra330 ? 512ull << 20 : p.sdMax};
    } else if (info.kind == DeviceStorageSlot5::mmc && family == DeviceCardFamily5::legacyMmc) {
        if (p.deviceType == deviceTypeNokiaN900 && slot == DeviceCardSlot5::sd2)
            rule = {nokiaN900EmmcBytes5, nokiaN900EmmcBytes5, nullptr, 0, false};
        else if (p.deviceType == deviceTypeNokiaN810 && slot == DeviceCardSlot5::sd2)
            rule = {2ull << 30, 2ull << 30};
        else {
            rule = {p.sdMin, p.sdMax, nullptr, 0, true};
            rule.legacyCsdWide = p.board == DeviceBoard5::omap1510Helen;
            rule.legacyCsdFull = deviceTypeIsMaemo5(p.deviceType) || rule.legacyCsdWide || deviceTypeIsLinda5(p.deviceType);
        }
    } else if (info.kind == DeviceStorageSlot5::sd && deviceProfileLinkedCards5(p) && family == DeviceCardFamily5::legacyMmc) {
        rule = {danaMmcSizes5[0], danaMmcSizes5[3], danaMmcSizes5, 4};
    } else return false;
    if (info.kind == DeviceStorageSlot5::sd && deviceProfileLinkedCards5(p)) {
        rule.legacyCsd = true;
        if (deviceTypeIsDana5(p.deviceType)) rule.guestSizes = danaGuestCardSizes5, rule.guestSizeCount = 1;
        else rule.guestSizes = vzPalmGuestCardSizes5, rule.guestSizeCount = sizeof(vzPalmGuestCardSizes5) / sizeof(vzPalmGuestCardSizes5[0]);
    }
    return true;
}
// Native media validation. Guest-qualified sizes are evidence, not runtime limits.
inline bool deviceProfileCardSizeValid5(int32_t type, DeviceCardSlot5 slot,
                                       DeviceCardFamily5 family, uint64_t bytes) {
    const auto* p = deviceProfile5(type);
    DeviceCardRule5 rule;
    if (!p || !deviceProfileCardRule5(*p,slot,family,rule) || !bytes || bytes%512 ||
        bytes < rule.minBytes || bytes > rule.maxBytes) return false;
    if (rule.sizeCount) {
        bool found = false;
        for (unsigned i=0;i<rule.sizeCount;++i) found |= bytes == rule.sizes[i];
        if (!found) return false;
    }
    uint32_t mult, size;
    return !rule.legacyCsd || (rule.legacyCsdWide && mmcCardFits(bytes/512,true)) || legacyCardLayout(bytes/512,mult,size,rule.legacyCsdFull);
}

// Slots that take SDHC cards, past 2 GiB.
inline bool deviceProfileTakesSdhc5(const DeviceProfile5& p) { return p.board == DeviceBoard5::pxa310Ipaq210; }
// Raw SD image sizes the CLI takes. Bounds are the largest card each device is believed to read,
// standard capacity up to 2 GiB unless the slot takes SDHC; the E2 stays at 1 GiB, and its minimum
// stays 512 bytes so old sessions load. With no profile the bound is 2 GiB. Past 2 GiB a card is
// SDHC, whose CSD gives its size in 512 KiB units, so the size must be a whole number of them.
inline bool deviceProfileSdSizeValid5(int32_t deviceType, uint64_t bytes) {
    if (!bytes || bytes % 512) return false;
    const auto* profile = deviceProfile5(deviceType);
    if (profile && deviceProfileStorageSlot5(*profile) == DeviceStorageSlot5::mmc)
        return deviceProfileCardSizeValid5(deviceType, DeviceCardSlot5::sd0, DeviceCardFamily5::legacyMmc, bytes);
    if (bytes > (2048ull << 20) && (!(profile && deviceProfileTakesSdhc5(*profile)) || bytes % (512ull << 10))) return false;
    if (profile && deviceProfileLinkedCards5(*profile))
        return deviceProfileCardSizeValid5(deviceType,DeviceCardSlot5::sd0,DeviceCardFamily5::sdsc,bytes);
    return !profile || (bytes >= profile->sdMin && bytes <= profile->sdMax);
}

// Classic Memory Stick sizes the device's driver takes, in MB.
inline bool deviceProfileMsSizeValid5(int32_t deviceType, uint64_t megabytes) {
    const auto* profile = deviceProfile5(deviceType);
    return profile && megabytes && megabytes <= 128 && !(megabytes & (megabytes - 1)) &&
           (profile->msSizes & megabytes);
}

// Memory Stick Pro sizes the device takes, in MiB, up to its largest.
inline bool deviceProfileMsProSizeValid5(int32_t deviceType, uint64_t mib) {
    const auto* profile = deviceProfile5(deviceType);
    return profile && mib >= 256 && mib <= profile->msProMaxMib;
}

inline bool deviceProfileSupportsDesktop5(int32_t deviceType) {
    const auto* profile = deviceProfile5(deviceType);
    return profile && profile->frontend.available;
}

inline bool deviceProfileSupportsRam5(int32_t deviceType, uint32_t bytes) {
    const auto* profile = deviceProfile5(deviceType);
    if (deviceType == deviceTypeGeofoxOne) return bytes == (4u << 20) || bytes == (16u << 20);
    if (profile && deviceTypeIsNewton5(deviceType) && (bytes == profile->minRam || bytes == profile->maxRam))
        return true;
    // HHE devices have on-chip eDRAM in addition to SDRAM.
    if (deviceTypeIsClieUx5(deviceType) || deviceType == deviceTypeClieTH55 ||
        deviceType == deviceTypeClieVZ90)
        return profile && bytes == profile->minRam;
    return profile && bytes >= profile->minRam && bytes <= profile->maxRam &&
           bytes != 0 && (bytes & (bytes - 1)) == 0;
}

inline bool deviceProfileSupportsDisplay5(int32_t deviceType, int32_t mode) {
    const auto* profile = deviceProfile5(deviceType);
    return profile && mode >= 1 && mode <= int32_t(DisplayMode::mode_800x352) && (profile->displayModes & (1u << mode));
}

enum class DeviceFirmwareError5 { none, unknownDevice, norSize, explicitNand, nandSize, norLayout };

// E2-board NOR: 128 KiB boot block, then the PalmCard header that maps the 8 MiB part.
// Fresh firmware only: sessions from earlier builds may use another layout.
inline constexpr size_t e2NorHeaderOffset5 = 0x20000;

// Zire 72 NOR: a small card at 0x0 and a big card at 0x20000 (0x40000 on the Tungsten C and T3)
// running to the end of the image, or on the T3 up to the unused end of the flash.
// smallAndBigCards says the two cards were found and agree (RomInfo5::HasSmallAndBigCards).
inline DeviceFirmwareError5 deviceProfileValidateNorLayout5(int32_t deviceType, size_t headerOffset,
                                                            bool fromSession, bool smallAndBigCards = false) {
    const auto* profile = deviceProfile5(deviceType);
    if (!profile) return DeviceFirmwareError5::unknownDevice;
    if (fromSession && profile->legacySessionNor) return DeviceFirmwareError5::none;
    if (profile->norLayout != DeviceNorLayout5::any && headerOffset != profile->headerOffset)
        return DeviceFirmwareError5::norLayout;
    if (profile->norLayout == DeviceNorLayout5::smallAndBigCards && !smallAndBigCards)
        return DeviceFirmwareError5::norLayout;
    return DeviceFirmwareError5::none;
}

// Bounds for readers that hash a NOR before matching its firmware fingerprint.
inline bool deviceProfileNorSizeSupported5(int32_t deviceType, uint64_t bytes) {
    const auto* profile = deviceProfile5(deviceType);
    if (!profile || !bytes || (profile->detect == DeviceDetect5::nandBoot || profile->detect == DeviceDetect5::ipaq210Update)) return false;
    if (!profile->norSize || bytes == profile->norSize) return true;
    for (const auto& v : deviceFirmwareVariants5)
        if (int32_t(v.deviceType) == deviceType && v.norSize == bytes) return true;
    return false;
}

// Geometry checks cannot identify a dump's device or establish boot compatibility.
inline DeviceFirmwareError5 deviceProfileValidateFirmware5(
    int32_t deviceType, size_t norSize, size_t nandSize, bool fromSession, bool explicitNand,
    const DeviceFirmwareVariant5* variant = nullptr) {
    const auto* profile = deviceProfile5(deviceType);
    if (!profile) return DeviceFirmwareError5::unknownDevice;
    // Legacy sessions saved before size checks may hold another NOR size; they still load.
    const bool norSizeChecked = profile->norSize && !(fromSession && profile->legacySessionNor);
    bool variantSize = false;
    for (const auto& v : deviceFirmwareVariants5)
        if (&v == variant && int32_t(v.deviceType) == deviceType && v.norSize == norSize) variantSize = true;
    if (profile->detect == DeviceDetect5::h4350Updater) {
        if (norSize != 0) return DeviceFirmwareError5::norSize;
        return nandSize == h4350DiskOnChipBytes5 ? DeviceFirmwareError5::none : DeviceFirmwareError5::nandSize;
    }
    if (profile->detect == DeviceDetect5::nandBoot || profile->detect == DeviceDetect5::ipaq210Update) {
        if (norSize != 0) return DeviceFirmwareError5::norSize;
    } else if (norSize == 0 || (norSizeChecked && norSize != profile->norSize && !variantSize)) {
        return DeviceFirmwareError5::norSize;
    }
    if (profile->requiresExplicitNand && !fromSession && !explicitNand)
        return DeviceFirmwareError5::explicitNand;
    if (nandSize != profile->nandSize) return DeviceFirmwareError5::nandSize;
    return DeviceFirmwareError5::none;
}

#endif
