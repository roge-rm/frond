#ifndef FROND_DEVICE_CONTROLS_H
#define FROND_DEVICE_CONTROLS_H
#include <SDL.h>
#include "KeyOutline.h"
#include <algorithm>
#include <array>
#include <bitset>
#include <optional>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "../uarm/FoldView.h"
#include "device_profile5.h"
#include "../uarm/helen_keys.h"
#include "keys.h"
#include "TosaKeyboardMapping.h"
#include "SiboControls.h"
#include "../uarm/zaurus_collie_keys.h"

enum class DeviceControlIcon { home, calendar, contacts, web, up, down, left, right, select, power, tasks, notes,
                               media, music, phone, memo, graffiti, back, legend, stick, action, function,
                               trigger, bluetooth, inbox, start, ok, wireless, taskSwitch, today,
                               calendarGrid, menu, phoneEnd, rotate, contextMenu, close, photos, screen, files, favorites,
                               clieDate, cliePhone, clieTasks, clieMemo };
enum class DeviceControlStyle { tx, e2, zire72, m515, iiix, tg50, zodiac, ipaq210, rx1950, h4350, m125, v, m100, m500,
                                iiie, iiixe, vx, m105, c500, iiic, m505, m130, m520, t415, iii, treo650, zire31, pilot, n710c,
                                nx70v, pilotPersonal, pilotEarly, palmZ22, treo650Sprint, hp360lx, t615c,
                                deviceEmulator, deviceEmulatorSmartphone, ux50, ux40, th55, vz90,
                                visorGraphite, visorIce, visorBlue, visorOrange, visorGreen,
                                visorPlatinum, visorPrism, visorNeoBlue, visorNeoSmoke, visorNeoRed, visorPro,
                                visorEdgeSilver, visorEdgeBlue, visorEdgeRed,
                                treoSilver, treoBlueSilver, treoSlate, treoLightSilver,
                                tungstenT, tungstenT2, rx5915,
                                clieS300, clieS320, clieS360, n610c, t600c, t625c, sj22, palmVII, i705, acerS11, trgPro, sl10,
                                handera330, legendP168, nr70, tungstenW, t650c, t675c, sj33,
                                nokia770, nokiaN800, nokiaN810, nokiaN900,
                                tungstenE, zire21, zire71, treo600,
                                tungstenC, tungstenT3, nx73v, nx80v, nz90,
                                tungstenT5, lifeDrive, treo680, treo700p, treo755p, centro,
                                tj25, tj27, tj37, aximX51v,
                                ipaqH3600, ipaqH3700, ipaqH3800, jornada545, jornada548, jornada720, jornada728,
                                mobilePro900, mobilePro790, workPadZ50, velo1, mobilePro450, casioA11, casioA51, mobilePro750, mobilePro700, mobilePro880, casioE55, casioEm500, casioE700, casioBe300, philipsNino,
                                newtonOmp, newtonPi7000, newtonNotePhone, newtonLindy, newtonMarco, emate300,
                                magicLink, envoy, p900, p800, p910, p910Open,
                                ngage, ngageQd,
                                nokia9000, nokia9000Closed, nokia9110, nokia9110Closed, nokia9210, nokia9210Closed,
                                nokia9300, nokia9300i, nokia9300Closed, nokia9500, nokia9500Closed, nokiaE90, nokiaE90Closed,
                                jornada820, newtonMp2x00, collie, tosa, a300, nokia6600, nokia7610, nokia3650, nokia7650,
                                nokia6630, nokia6680, nokiaN70, nokiaN72, nokiaN90, nokiaE61,
                                nokiaN93, nokiaN93Twist, nokiaN95, nokiaN95Black, nokiaN95Media, nokiaN95BlackMedia, zaurusB500, zaurus5600,
                                nr70v, nr70Tablet, nr70vTablet,
                                 blackberry950, blackberry957, hiptop1, hiptop1Closed, hiptop2, hiptop2Closed,
                                 aximX50, aximX3, aximX3i, aximX5 };
// Parts of a strip that can be hidden: the TG50's and h4350's keyboards and the TG50's side tab. A device with two
// arrangements, like the Zodiac, puts its keys under the screen (below) or in panels either side of
// it (around), and only the current arrangement's keys are shown.
// A Nokia Communicator's lid keys sit in columns either side of the screen (lid). The Zire 71's shutter
// is on the base its open slider uncovers (sliderBase).
enum class DeviceControlSection { main, keyboard, sideTab, below, around, lid, sliderBase };
struct DeviceButton {
    KeyId key;
    SDL_Rect bounds;
    const char* label;
    DeviceControlIcon icon;
    // Corner radius in strip units; 0 takes the profile's.
    float corner{0};
    DeviceControlSection section{DeviceControlSection::main};
    // A key that is part of a bigger rounded shape, like half a rocker, hits where that shape
    // (with the corner above) and its bounds overlap; w 0 for none.
    SDL_Rect shape{0,0,0,0};
    bool interactive{true};
};
struct DeviceControlProfile {
    int width, height;
    const DeviceButton* buttons;
    size_t count;
    // Rounded five-way ring and its centre select pill, in strip coordinates; w 0 for none.
    SDL_Rect navigator;
    int navigatorCorner;
    SDL_Rect select;
    DeviceControlStyle style{DeviceControlStyle::tx};
    // App key corner radius as a fraction of the key's shorter side.
    float buttonCorner{0.3f};
    // Strip units per screen pixel. Art is authored 320 units wide, so 160-wide screens use 2.
    int unit{1};
    // Select key corner radius in strip units; 0 for a pill.
    float selectCorner{0};
    // Strip units at the bottom that belong to the keyboard; hiding it takes them off.
    int keyboardHeight{0};
    // Side panel left of the screen, and the strip units it adds to the window's width.
    SDL_Rect sideTab{0,0,0,0};
    int sideTabWidth{0};
    // Zodiac: width of each panel beside the screen in the around arrangement, and the panel
    // height its keys are placed in, in strip units.
    int panelWidth{0};
    int panelHeight{0};
    // Silkscreen units between the LCD and the strip. A device with a side tab and no keyboard
    // can put the tab beside the silkscreen and strip, which are then drawn narrower.
    int silkscreenHeight{0};
    // Five-way outline: 0 for the rounded rectangle above; above 0 an egg filling the navigator
    // rectangle, its upper half this much wider than its lower half (the Treo 650's).
    float navigatorEgg{0};
    // The side tab is on the keyboard's half (the NX70V's): with the keyboard shown it sits left of
    // the keyboard in every placement, so nothing is beside the LCD.
    bool sideTabOnBase{false};
    // First strip row of the keyboard when rows follow it (the UX's front keys); -1 for a keyboard
    // at the strip's foot. Hiding it closes the gap.
    int keyboardTop{-1};
    // Strip units at the foot that show only while a camera slider is pulled out (the Zire 71's
    // silver base under its face, DeviceControlView::sliderOpen). Keys sit above them.
    int sliderHeight{0};
    // Columns left and right of the screen, in strip units, from the window's top to the screen's
    // foot: a Nokia Communicator's command keys beside its inner screen, or its closed body beside
    // the cover screen. Their keys are in the lid section, in lid units: x from 0 at the left
    // column's left edge across the screen (its width times unit) to the right column's right
    // edge, y from 0 at the screen's top. The strip under the screen spans both columns.
    int lidLeft{0};
    int lidRight{0};
    // LCD rows at the screen's foot the keyboard covers while it's shown (a Sony Ericsson P800, P900
    // or P910 flip closed over the screen): the host shows only the rows above
    // (deviceScreenShownHeight) and the keyboard sits right under them. Side tab rows are placed for
    // that shorter screen.
    int screenCoveredRows{0};
};
// The CLIÉ Jog Dial and Back, the same on every Sony device: a side tab clieJogWidth units wide
// with the jog up, press and down keys and Back at fixed places from its top, then a slot for an
// extra control (the N710C's Hold). A device gives only the tab's top and height; new CLIÉs use
// these as they are. Beside the screen the tab's top is placed so jog up starts clieJogTopGap
// units below the window's top: tabTop = clieJogTopGap - 6 - screen rows * unit.
constexpr int clieJogWidth=38;
constexpr int clieJogTopGap=30;
// The extra control's place under Back, from the tab's top.
constexpr int clieJogExtraY=174;
constexpr SDL_Rect clieJogTab(int top,int height) {return {-clieJogWidth,top,clieJogWidth,height};}
// Key i of the tab (0 jog up, 1 press, 2 jog down, 3 Back) for a tab whose top is at tabTop.
constexpr DeviceButton clieJogKey(int i,int tabTop) {
    const KeyId keys[]={keyIdJogUp,keyIdJogPress,keyIdJogDown,keyIdBack};
    const char* const labels[]={"Jog up","Jog press","Jog down","Back"};
    const DeviceControlIcon icons[]={DeviceControlIcon::up,DeviceControlIcon::select,DeviceControlIcon::down,
                                     DeviceControlIcon::back};
    const int y[]={6,38,108,142},h[]={26,64,26,26};
    return {keys[i],{-34,tabTop+y[i],30,h[i]},labels[i],icons[i],6,DeviceControlSection::sideTab};
}
// Where a device with two arrangements puts its controls: in a strip under the screen, or in panels
// either side of it as on the real landscape Zodiac.
enum class DeviceControlArrangement { below, around };
// Where the CLIE jog controls go in landscape with the game controller's grips beside the screen:
// hidden, upright left of the left grip, or turned on their side under or over the screen.
enum class JogLandscape { hidden, beside, under, over };
inline bool parseJogLandscape(const std::string& value, JogLandscape& placement) {
    if(value=="hidden")placement=JogLandscape::hidden;
    else if(value=="beside")placement=JogLandscape::beside;
    else if(value=="under")placement=JogLandscape::under;
    else if(value=="over")placement=JogLandscape::over;
    else return false;
    return true;
}
// Which hideable parts of a strip are shown.
enum class ZaurusStyle { clamshell, view };
// The Psion Revo family's bodies (DeviceControls' Revo art).
// The Series 5mx family shares one wider body with a 640x240 LCD, the Series 5 the same body
// with its own lid. The Oregon Osaris and the Geofox One have their own bodies. The Series 7 and the
// netBook share one body in two colours; the netPad has a landscape and a portrait body.
enum class RevoVariant { revo, revoPlus, mako, psion618c, series5mx, mc218, series5mxPro, series5mxProEnglish,
                         series5, series5German, series5Italian, series5Dutch, osaris, osarisFrench, geofox, geofoxUs,
                         series7, netBook, netPad, netPadPortrait };
// The Microsoft Device Emulator's bar depends on the running image: a Pocket PC (Classic, or
// Professional with Talk and End) or a Smartphone, and its screen size.
enum class DeviceEmulatorKind { pocketPc, pocketPcPhone, smartphone };
// The Pocket PC bar a machine picks: the SDK skin's (phone), or Buttons 1-4 beside the
// five-way with the soft keys under them (numbered) or in their own row below (numberedBelow).
// Smartphones keep their keypad bar.
enum class DeviceEmulatorBar { phone, numbered, numberedBelow };
struct DeviceEmulatorSkin {
    DeviceEmulatorKind kind{DeviceEmulatorKind::pocketPcPhone};
    int screenWidth{240}, screenHeight{320};
    DeviceEmulatorBar bar{DeviceEmulatorBar::phone};
};
// --mde-bar and the apps' saved value: phone, numbered or numbered-below.
inline const char* deviceEmulatorBarName(DeviceEmulatorBar bar) {
    return bar==DeviceEmulatorBar::numbered ? "numbered" : bar==DeviceEmulatorBar::numberedBelow ? "numbered-below" : "phone";
}
inline bool parseDeviceEmulatorBar(const std::string& value, DeviceEmulatorBar& bar) {
    if(value=="phone")bar=DeviceEmulatorBar::phone;
    else if(value=="numbered")bar=DeviceEmulatorBar::numbered;
    else if(value=="numbered-below")bar=DeviceEmulatorBar::numberedBelow;
    else return false;
    return true;
}

struct DeviceControlView {
    bool keyboard{true};
    bool sideTab{true};
    // Side tab under a full-width LCD: left of the keyboard, or on a device without one left of
    // the silkscreen and strip. Beside the LCD while the keyboard is hidden.
    bool sideTabBesideKeyboard{false};
    DeviceControlArrangement arrangement{DeviceControlArrangement::below};
    // The CLIE game controller is attached: the TG50 shows it in place of its keyboard.
    bool gamepad{false};
    // The side tab in the around arrangement, where sideTab and sideTabBesideKeyboard don't apply.
    JogLandscape jogLandscape{JogLandscape::hidden};
    // The button bar art and its keys are left out (the host hides them while a controller is used).
    // The TG50 keeps its keyboard, so it ignores this.
    bool bare{false};
    std::optional<ZaurusStyle> zaurus;
    // The Revo's lid and keyboard art around the LCD; keyboard shows or hides the keyboard half.
    std::optional<RevoVariant> revo;
    bool treoSprint{false};
    bool zaurus5600{false};                    // an SL-B500 running the SL-5600 software, with its US keyboard
    // Tungsten T and T2: the slider is closed over the Graffiti silkscreen, so the strip sits right
    // under the LCD (deviceSilkscreenShown). The strip itself is the same either way.
    bool sliderClosed{false};
    // Zire 71: the face is pulled up for the camera, showing the silver base under it (the
    // profile's sliderHeight rows). The keys stay where they are.
    bool sliderOpen{false};
    // Treo 180, 180g, 270 and 300: the flip lid is closed over the keyboard (the 180g's Graffiti
    // area, drawn by the runner with createTreoLid). Same size either way; the lid hits keyIdLid.
    bool lidClosed{false};
    // The P910 thumb keyboard sits on the inside of the open flip.
    bool p910FlipOpen{false};
    bool nokiaGeosClosed{false};
    int flipCoveredRows{0};
    std::optional<SiboVariant> sibo;
    // Set for the Device Emulator: picks its bar in place of the device's art.
    std::optional<DeviceEmulatorSkin> deviceEmulator;
    // Quarter turns anticlockwise of the whole case from the way it's drawn, strip under the screen: 1 puts
    // the strip right of the screen, 2 above it, 3 left of it. Set by deviceControlViewTurned.
    int caseTurns{0};
    // A machine that folds shut (SoC::Fold). Closed, it draws its deviceClosedArt.
    std::optional<FoldView> fold;
};
// Where the CLIE jog controls go: hidden, left of the LCD, or left of the keyboard. keyboard is
// the saved name; on a CLIE without a keyboard it puts them beside the silkscreen and buttons.
enum class JogPlacement { hidden, screen, keyboard };
inline bool parseJogPlacement(const std::string& value, JogPlacement& placement) {
    if(value=="hidden")placement=JogPlacement::hidden;
    else if(value=="screen")placement=JogPlacement::screen;
    else if(value=="keyboard")placement=JogPlacement::keyboard;
    else return false;
    return true;
}
inline DeviceControlView deviceControlView(bool keyboard, JogPlacement jog) {
    DeviceControlView view;
    view.keyboard=keyboard;
    view.sideTab=jog!=JogPlacement::hidden;
    view.sideTabBesideKeyboard=jog==JogPlacement::keyboard;
    return view;
}
// LCD rows shown above the controls: all of them, less the rows a shown keyboard covers.
inline int deviceScreenShownHeight(const DeviceControlProfile& profile, const DeviceControlView& view, int lcdHeight) {
    if (view.flipCoveredRows) return lcdHeight - view.flipCoveredRows;
    return view.keyboard && !view.bare ? lcdHeight-profile.screenCoveredRows : lcdHeight;
}
// Pressed keys, one bit per KeyId.
class DeviceKeyMask {
    std::array<uint64_t, (keyIdCount + 63) / 64> bits{};
   public:
    DeviceKeyMask(uint64_t low = 0) : bits{low} {}
    explicit operator bool() const { return std::any_of(bits.begin(), bits.end(), [](uint64_t word) { return word != 0; }); }
    bool operator==(const DeviceKeyMask& other) const { return bits == other.bits; }
    bool operator!=(const DeviceKeyMask& other) const { return !(*this == other); }
    DeviceKeyMask& operator|=(const DeviceKeyMask& other) {
        for (size_t i = 0; i < bits.size(); ++i) bits[i] |= other.bits[i];
        return *this;
    }
    DeviceKeyMask operator|(const DeviceKeyMask& other) const { auto mask = *this; return mask |= other; }
    DeviceKeyMask& operator&=(const DeviceKeyMask& other) {
        for (size_t i = 0; i < bits.size(); ++i) bits[i] &= other.bits[i];
        return *this;
    }
    DeviceKeyMask operator&(const DeviceKeyMask& other) const { auto mask = *this; return mask &= other; }
    DeviceKeyMask operator~() const {
        auto mask = *this;
        for (auto& word : mask.bits) word = ~word;
        return mask;
    }
    static DeviceKeyMask key(KeyId key) {
        DeviceKeyMask mask;
        mask.bits[key / 64] = uint64_t(1) << (key % 64);
        return mask;
    }
};
// Analogue stick position, each axis -1 to 1 with right and down positive; 0,0 and not held when let go.
struct DeviceStick {
    float x{0}, y{0};
    bool held{false};
    // The disc jog's turn in radians, clockwise, for drawing its ring (deviceDialSteps).
    float dial{0};
    // The power LED's colour bits (AttentionState::ledColour), carried
    // here so a change redraws the strip like a stick move.
    uint8_t lamp{0};
    bool lampShown{false};  // the device profile has an LED (DeviceCapabilities5::ledColours)
    int revoIcon{-1};
    bool keyboardLit{false};
    bool operator==(const DeviceStick& o) const {
        return x==o.x && y==o.y && held==o.held && dial==o.dial && lamp==o.lamp && lampShown==o.lampShown &&
               revoIcon==o.revoIcon && keyboardLit==o.keyboardLit;
    }
    bool operator!=(const DeviceStick& o) const {return !(*this==o);}
    // The same but for where the stick is held.
    bool movedFrom(const DeviceStick& o) const {
        DeviceStick at=o;at.x=x;at.y=y;at.held=held;
        return *this!=o && *this==at;
    }
};
inline DeviceKeyMask deviceKeyBit(KeyId key) {return DeviceKeyMask::key(key);}
// Button bar and silkscreen art from the device table. Reserved names have art for tests and renders.
inline DeviceArt deviceArt(DeviceType5 device) { return deviceArtFor5(device); }
inline DeviceArt deviceArt(const char* name) {
    const auto* profile = deviceProfileNamed5(name);
    return profile ? profile->art : DeviceArt::none;
}
// h4350 thumb keyboard key n, 0-38 from the top left, in the keyboard id range.
constexpr KeyId h4350Key(int n) { return KeyId(keyIdKeyboard + n); }
// Treo 650 thumb keyboard key n, 0-34 from the top left, and its Menu key (35), in the keyboard id
// range until a board maps them.
// CLIE NX70V thumb keyboard key n, 0-41 from the top left, in the keyboard id range until a board
// maps them.
constexpr KeyId nx70vKey(int n) { return KeyId(keyIdKeyboard + n); }
constexpr int nx70vKeyCount=42;
// CLIE UX50 and UX40 thumb keyboard key n, 0-49 from the top left. They are more than the keyboard
// id range holds, so they take the Geofox's range, free on a CLIE, until a board maps them.
constexpr KeyId uxKey(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int uxKeyCount=50;
// HP Jornada 720 and NEC MobilePro 900 keyboard key n from the top left. They are more than the
// keyboard id range holds, so they take the Geofox's range until a board maps them.
constexpr KeyId jornada720Key(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int jornada720KeyCount=73;
constexpr KeyId mobilePro900Key(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int mobilePro900KeyCount=78;
constexpr KeyId z50Key(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int z50KeyCount=79;
// A-11 ids run to 65, without 28 and 55: it has no Caps or Fn key.
constexpr KeyId casioA11Key(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int casioA11KeyCount=66;
// The A-51 has no Off key and five more of a Japanese keyboard's, numbered on from the A-11's.
constexpr int casioA51KeyCount=70;
constexpr KeyId mobilePro450Key(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int mobilePro450KeyCount=61;
constexpr KeyId veloKey(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int veloKeyCount=62;
// BlackBerry 950 and 957 keyboard key n from the top left, and the Hiptops' with their other keys from hiptopMenu up.
// Placeholders until a board maps them.
constexpr KeyId blackberryKey(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr KeyId hiptopKey(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int hiptopMenu=50, hiptopJump=51, hiptopCancel=52, hiptopEnd=53, hiptopSend=54;
constexpr KeyId emateKey(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int emateKeyCount=77;
// Sony Ericsson P800, P900 and P910 flip key n (0 OK, 1 the flip's Back, 2 C, 3 Menu, then 1 to 9,
// *, 0 and #), in the keyboard id range until a board maps them.
constexpr KeyId p900Key(int n) { return KeyId(keyIdKeyboard + n); }
constexpr int p900KeyCount=16;
// P910 thumb keyboard key n, in rows: Q to P, A to L and Backspace, the comma key, Z to M, the full
// stop key and Enter, then Caps, Space and 123. In the Geofox keyboard id range, clear of the flip's
// keys and of the fixed keys after keyIdKeyboard's 42.
constexpr KeyId p910ThumbKey(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr int p910ThumbKeyCount=33;
// Nokia N-Gage and N-Gage QD key n: 0 Call, 1 End, 2 left and 3 right selection keys, 4 Menu, 5 Clear, 6 Edit,
// 7 Music and 8 Radio (N-Gage only), 9 to 12 the controller's up, down, left and right, 13 select (the
// controller pressed in, the QD's OK key), then 1 to 9, *, 0 and #. In the keyboard id range until a board
// maps them.
constexpr KeyId ngageKey(int n) { return KeyId(keyIdKeyboard + n); }
constexpr int ngageKeyCount=26;
// Casio BE-300 printed icon n under the screen, left to right: Calendar, Contacts, Tasks, Notes, Mail,
// Internet, Control Panel (guest virtual keys 0x70 to 0x76, sent by its touch driver). In the
// keyboard id range until a board maps them.
constexpr KeyId casioBe300IconKey(int n) { return KeyId(keyIdKeyboard + n); }
constexpr int casioBe300IconCount=7;
// Nokia Communicator keyboard and lid key n (open) and phone keypad key n (closed), in profile
// order, in the Geofox's and the keyboard's id ranges until a board maps them.
constexpr KeyId communicatorKey(int n) { return KeyId(keyIdGeofoxKeyboard + n); }
constexpr KeyId communicatorPhoneKey(int n) { return KeyId(keyIdKeyboard + n); }
// The Series 80 phones with this keyboard (nokiaS80Key): keyboard and lid key n, and cover key n, in
// profile order. Plus, At and Minus are a guess at which keys carry those caps.
constexpr KeyId nokiaS80OpenKey(int n) {
    namespace K = HelenKeys;
    constexpr uint8_t numbers[75] = {
        K::application[0], K::application[1], K::application[2], K::application[3], K::application[4], K::application[5],
        K::application[6], K::application[7], K::escape, K::digits[1], K::digits[2], K::digits[3], K::digits[4], K::digits[5],
        K::digits[6], K::digits[7], K::digits[8], K::digits[9], K::digits[0], K::equals, K::backspace, K::tab,
        K::letters['q'-'a'], K::letters['w'-'a'], K::letters['e'-'a'], K::letters['r'-'a'], K::letters['t'-'a'],
        K::letters['y'-'a'], K::letters['u'-'a'], K::letters['i'-'a'], K::letters['o'-'a'], K::letters['p'-'a'], K::hash,
        K::enter, K::caps, K::letters['a'-'a'], K::letters['s'-'a'], K::letters['d'-'a'], K::letters['f'-'a'],
        K::letters['g'-'a'], K::letters['h'-'a'], K::letters['j'-'a'], K::letters['k'-'a'], K::letters['l'-'a'],
        K::apostrophe, K::semicolon, K::leftShift, K::letters['z'-'a'], K::letters['x'-'a'], K::letters['c'-'a'],
        K::letters['v'-'a'], K::letters['b'-'a'], K::letters['n'-'a'], K::letters['m'-'a'], K::up, K::slash, K::rightShift,
        K::control, K::character, K::comma, K::period, K::space, K::left, K::down, K::right, K::menu, K::stickUp, K::stickLeft,
        K::select, K::stickRight, K::stickDown, K::command[0], K::command[1], K::command[2], K::command[3]};
    return nokiaS80Key(numbers[n]);
}
constexpr KeyId nokiaS80CoverKey(int n) {
    namespace K = HelenKeys;
    constexpr uint8_t numbers[21] = {
        K::coverLeftSoft, K::coverRightSoft, K::coverCall, K::coverEnd, K::coverUp, K::coverLeft, K::coverSelect,
        K::coverRight, K::coverDown, K::coverDigits[1], K::coverDigits[2], K::coverDigits[3], K::coverDigits[4],
        K::coverDigits[5], K::coverDigits[6], K::coverDigits[7], K::coverDigits[8], K::coverDigits[9], K::coverStar,
        K::coverDigits[0], K::coverHash};
    return nokiaS80Key(numbers[n]);
}
// The PEGA-GC10 game controller's keys.
constexpr bool clieGamepadKey(KeyId key) { return key>=keyIdPadUp && key<=keyIdPadHold; }
constexpr int deviceEmulatorKeypadTop=220;
// A fixed list of buttons built at compile time.
template <size_t N>
struct DeviceButtonList {
    DeviceButton buttons[N]{};
    size_t count{0};
    constexpr void add(const DeviceButton& b) {buttons[count++]=b;}
};
// The Device Emulator's Pocket PC bar, after the SDK skins: a thin dark band under the screen,
// then a silver chin with a pod in its middle: App Launch 1 and 2 over Talk and End (blank plates
// on Classic) either side of a chrome five-way. The soft keys are plain low keys at the far left
// and right, level with the pod's top row. Authored 2 units per pixel of a 240-wide screen and
// scaled to the screen's width, as the skins are; width is the strip's width in units, 480 for
// portrait and square screens, wider for landscape ones, with the pod kept the same size.
constexpr DeviceButtonList<11> deviceEmulatorPocketPcKeys(int width, bool phone) {
    DeviceButtonList<11> l;
    const int c=width/2;
    l.add({deviceEmulatorKey(0),{12,32,84,38},"Soft key 1",DeviceControlIcon::legend,6});
    l.add({deviceEmulatorKey(1),{width-96,32,84,38},"Soft key 2",DeviceControlIcon::legend,6});
    l.add({keyIdHard1,{c-124,26,64,50},"App Launch 1",DeviceControlIcon::contacts,6});
    l.add({keyIdHard2,{c+60,26,64,50},"App Launch 2",DeviceControlIcon::calendarGrid,6});
    l.add({keyIdUp,{c-18,30,36,28},"Up",DeviceControlIcon::up});
    l.add({keyIdDown,{c-18,102,36,28},"Down",DeviceControlIcon::down});
    l.add({keyIdLeft,{c-54,60,36,38},"Left",DeviceControlIcon::left});
    l.add({keyIdRight,{c+18,60,36,38},"Right",DeviceControlIcon::right});
    l.add({keyIdSelect,{c-28,60,56,38},"Enter",DeviceControlIcon::select});
    if(phone) {
        l.add({deviceEmulatorKey(2),{c-124,82,64,52},"Talk",DeviceControlIcon::phone,6});
        l.add({deviceEmulatorKey(3),{c+60,82,64,52},"End",DeviceControlIcon::phoneEnd,6});
    }
    return l;
}
// The four-button Pocket PC bars (the numbered ones in code): Buttons 1 and 2 left of the five-way
// and 3 and 4 right of it in one wide pod, marked with WM 6's default jobs for them: Start menu,
// rotate screen, context menu and OK/Close. Numbered keeps today's 164-unit strip with each soft key under its pair; numberedBelow
// has square keys centred on the five-way and the soft keys in their own row, 200 units. The keys
// stay 480 units wide on a wider landscape strip.
constexpr DeviceButtonList<11> deviceEmulatorNumberedKeys(int width, bool below) {
    DeviceButtonList<11> l;
    const int c=width/2,x=c-240;
    if(below) {
        l.add({keyIdHard1,{x+26,44,72,72},"Button 1",DeviceControlIcon::start,6});
        l.add({keyIdHard2,{x+104,44,72,72},"Button 2",DeviceControlIcon::rotate,6});
        l.add({deviceEmulatorButton3,{x+304,44,72,72},"Button 3",DeviceControlIcon::contextMenu,6});
        l.add({deviceEmulatorButton4,{x+382,44,72,72},"Button 4",DeviceControlIcon::close,6});
        l.add({deviceEmulatorKey(0),{x+64,150,160,38},"Soft key 1",DeviceControlIcon::legend,6});
        l.add({deviceEmulatorKey(1),{x+256,150,160,38},"Soft key 2",DeviceControlIcon::legend,6});
    } else {
        l.add({keyIdHard1,{x+24,26,70,50},"Button 1",DeviceControlIcon::start,6});
        l.add({keyIdHard2,{x+102,26,70,50},"Button 2",DeviceControlIcon::rotate,6});
        l.add({deviceEmulatorButton3,{x+308,26,70,50},"Button 3",DeviceControlIcon::contextMenu,6});
        l.add({deviceEmulatorButton4,{x+386,26,70,50},"Button 4",DeviceControlIcon::close,6});
        l.add({deviceEmulatorKey(0),{x+24,88,148,40},"Soft key 1",DeviceControlIcon::legend,6});
        l.add({deviceEmulatorKey(1),{x+308,88,148,40},"Soft key 2",DeviceControlIcon::legend,6});
    }
    l.add({keyIdUp,{c-18,30,36,28},"Up",DeviceControlIcon::up});
    l.add({keyIdDown,{c-18,102,36,28},"Down",DeviceControlIcon::down});
    l.add({keyIdLeft,{c-54,60,36,38},"Left",DeviceControlIcon::left});
    l.add({keyIdRight,{c+18,60,36,38},"Right",DeviceControlIcon::right});
    l.add({keyIdSelect,{c-28,60,56,38},"Enter",DeviceControlIcon::select});
    return l;
}
inline constexpr int deviceEmulatorNumberedBelowHeight=200;
// The Smartphone bar: a grey pod with the five-way, the soft keys, Home and Talk down its left
// and the other soft key, Back and End down its right, then the 12-key pad in four rows, the
// middle column widest. The pad is the keyboard section and can be hidden. Same units as the
// Pocket PC bar; the keys stay 480 units wide on a wider landscape strip.
constexpr DeviceButtonList<23> deviceEmulatorSmartphoneKeys(int width) {
    DeviceButtonList<23> l;
    const int c=width/2,x=c-240;
    l.add({deviceEmulatorKey(0),{x+4,20,92,34},"Soft key 1",DeviceControlIcon::legend,6});
    l.add({deviceEmulatorKey(1),{x+384,20,92,34},"Soft key 2",DeviceControlIcon::legend,6});
    l.add({keyIdHome,{x+4,60,92,44},"Home",DeviceControlIcon::home,6});
    l.add({deviceEmulatorKey(2),{x+4,110,92,94},"Talk",DeviceControlIcon::phone,8});
    l.add({keyIdBack,{x+384,60,92,44},"Back",DeviceControlIcon::back,6});
    l.add({deviceEmulatorKey(3),{x+384,110,92,94},"End",DeviceControlIcon::phoneEnd,8});
    l.add({keyIdUp,{x+220,35,40,34},"Up",DeviceControlIcon::up});
    l.add({keyIdDown,{x+220,155,40,34},"Down",DeviceControlIcon::down});
    l.add({keyIdLeft,{x+162,92,36,40},"Left",DeviceControlIcon::left});
    l.add({keyIdRight,{x+282,92,36,40},"Right",DeviceControlIcon::right});
    l.add({keyIdSelect,{x+202,74,76,76},"Enter",DeviceControlIcon::select});
    const char* const labels[]={"1","2 abc","3 def","4 ghi","5 jkl","6 mno","7 pqrs","8 tuv","9 wxyz","*","0 +","#"};
    const int cx[]={4,154,330},cw[]={144,170,146};
    for(int i=0;i<12;++i)
        l.add({deviceEmulatorKey(4+i),{x+cx[i%3],232+76*(i/3),cw[i%3],70},labels[i],DeviceControlIcon::legend,10,
               DeviceControlSection::keyboard});
    return l;
}
// The bar for an image's kind and screen. Portrait and square screens take the 480-unit strip;
// landscape ones a 640-unit strip (4:3) or an 800-unit one (5:3 and wider), so the keys keep
// the size they have under the screen's short side.
// bar applies to the Pocket PC kinds only.
inline const DeviceControlProfile& deviceEmulatorControls(DeviceEmulatorKind kind, int screenWidth, int screenHeight,
                                                          DeviceEmulatorBar bar=DeviceEmulatorBar::phone) {
    static constexpr auto ppc480=deviceEmulatorPocketPcKeys(480,false),ppc640=deviceEmulatorPocketPcKeys(640,false),
                          ppc800=deviceEmulatorPocketPcKeys(800,false);
    static constexpr auto phone480=deviceEmulatorPocketPcKeys(480,true),phone640=deviceEmulatorPocketPcKeys(640,true),
                          phone800=deviceEmulatorPocketPcKeys(800,true);
    static constexpr auto sp480=deviceEmulatorSmartphoneKeys(480),sp640=deviceEmulatorSmartphoneKeys(640),
                          sp800=deviceEmulatorSmartphoneKeys(800);
    static constexpr auto num480=deviceEmulatorNumberedKeys(480,false),num640=deviceEmulatorNumberedKeys(640,false),
                          num800=deviceEmulatorNumberedKeys(800,false);
    static constexpr auto below480=deviceEmulatorNumberedKeys(480,true),below640=deviceEmulatorNumberedKeys(640,true),
                          below800=deviceEmulatorNumberedKeys(800,true);
    auto ppc=[](const DeviceButtonList<11>& l,int w,int height=164) {
        return DeviceControlProfile{w,height,l.buttons,l.count,{w/2-58,26,116,108},22,{w/2-28,60,56,38},
                                    DeviceControlStyle::deviceEmulator,0.12f,2,6};
    };
    auto sp=[](const DeviceButtonList<23>& l,int w) {
        DeviceControlProfile p{w,550,l.buttons,l.count,{w/2-82,31,164,162},32,{w/2-38,74,76,76},
                               DeviceControlStyle::deviceEmulatorSmartphone,0.12f,2,10};
        p.keyboardHeight=550-deviceEmulatorKeypadTop;
        return p;
    };
    static const DeviceControlProfile profiles[]={ppc(ppc480,480),ppc(ppc640,640),ppc(ppc800,800),
                                                  ppc(phone480,480),ppc(phone640,640),ppc(phone800,800),
                                                  sp(sp480,480),sp(sp640,640),sp(sp800,800),
                                                  ppc(num480,480),ppc(num640,640),ppc(num800,800),
                                                  ppc(below480,480,deviceEmulatorNumberedBelowHeight),
                                                  ppc(below640,640,deviceEmulatorNumberedBelowHeight),
                                                  ppc(below800,800,deviceEmulatorNumberedBelowHeight)};
    const int width=screenWidth<=screenHeight ? 0 : screenWidth*3<screenHeight*5 ? 1 : 2;
    if(kind!=DeviceEmulatorKind::smartphone && bar!=DeviceEmulatorBar::phone)
        return profiles[9+3*(bar==DeviceEmulatorBar::numberedBelow)+width];
    return profiles[3*int(kind)+width];
}
// Handspring Visor body colours. The Visor and Visor Solo came in graphite only, the Visor Deluxe
// in the first five translucent ones, the Neo in translucent blue, smoke and red. The Platinum,
// Prism and Pro have one painted colour each.
enum class VisorColour { graphite, ice, blue, orange, green, platinum, prism, neoBlue, neoSmoke, neoRed, pro };
constexpr VisorColour visorDeluxeDefaultColour=VisorColour::green;
constexpr VisorColour visorNeoDefaultColour=VisorColour::neoBlue;
// The Visor body under its 160-wide screen, 2 units per pixel, the whole body's width drawn at 0.78
// of the real size so its rounded lower corners show: four round app keys (Date Book, Address,
// To Do, Memo Pad) in a straight row, each pair in a shallow trough, and the two half-dome scroll
// keys between them with a ridge of body between, over a flat chin, and the small dark oval power
// key set into the body's left edge, level with Date Book. The Prism has its power key on the
// right edge. Each app key hits its whole pocket.
inline const DeviceControlProfile& visorControls(VisorColour colour) {
    static const DeviceButton keys[] = {
        {keyIdHard1, {35,41,38,38}, "Date Book", DeviceControlIcon::calendar},
        {keyIdHard2, {89,41,38,38}, "Address", DeviceControlIcon::phone},
        {keyIdHard3, {193,41,38,38}, "To Do", DeviceControlIcon::tasks},
        {keyIdHard4, {247,41,38,38}, "Memo Pad", DeviceControlIcon::memo},
        {keyIdUp, {141,33,38,21}, "Up", DeviceControlIcon::up, 8},
        {keyIdDown, {141,66,38,21}, "Down", DeviceControlIcon::down, 8},
        {keyIdPower, {0,44,16,32}, "Power", DeviceControlIcon::power, 8},
    };
    static const DeviceButton prismKeys[] = {
        {keyIdHard1, {35,41,38,38}, "Date Book", DeviceControlIcon::calendar},
        {keyIdHard2, {89,41,38,38}, "Address", DeviceControlIcon::phone},
        {keyIdHard3, {193,41,38,38}, "To Do", DeviceControlIcon::tasks},
        {keyIdHard4, {247,41,38,38}, "Memo Pad", DeviceControlIcon::memo},
        {keyIdUp, {141,33,38,21}, "Up", DeviceControlIcon::up, 8},
        {keyIdDown, {141,66,38,21}, "Down", DeviceControlIcon::down, 8},
        {keyIdPower, {304,44,16,32}, "Power", DeviceControlIcon::power, 8},
    };
    auto body=[](const DeviceButton* k, DeviceControlStyle style) {
        return DeviceControlProfile{320,124,k,7,{0,0,0,0},0,{0,0,0,0},style,0.5f,2};
    };
    static const DeviceControlProfile profiles[] = {
        body(keys,DeviceControlStyle::visorGraphite),body(keys,DeviceControlStyle::visorIce),
        body(keys,DeviceControlStyle::visorBlue),body(keys,DeviceControlStyle::visorOrange),
        body(keys,DeviceControlStyle::visorGreen),body(keys,DeviceControlStyle::visorPlatinum),
        body(prismKeys,DeviceControlStyle::visorPrism),body(keys,DeviceControlStyle::visorNeoBlue),
        body(keys,DeviceControlStyle::visorNeoSmoke),body(keys,DeviceControlStyle::visorNeoRed),
        body(keys,DeviceControlStyle::visorPro),
    };
    return profiles[int(colour)];
}
// Visor Edge anodised colours.
enum class VisorEdgeColour { silver, blue, red };
constexpr VisorEdgeColour visorEdgeDefaultColour=VisorEdgeColour::silver;
// The Visor Edge's flat metal face under the screen, 2 units per pixel, the whole face's width
// drawn a little bigger than the Visor's scale so the keys fill it: four round satin metal app keys
// in round wells and, between them, a tall rounded well holding one capsule with Up and Down
// domes, its top just above the app keys'. Keys, wells and gaps keep the photos' proportions.
// The power key is on the top edge, so it isn't drawn. Each key hits its whole well.
inline const DeviceControlProfile& visorEdgeControls(VisorEdgeColour colour) {
    static const DeviceButton keys[] = {
        {keyIdHard1, {17,29,48,48}, "Date Book", DeviceControlIcon::calendar},
        {keyIdHard2, {76,29,48,48}, "Address", DeviceControlIcon::phone},
        {keyIdHard3, {196,29,48,48}, "To Do", DeviceControlIcon::tasks},
        {keyIdHard4, {255,29,48,48}, "Memo Pad", DeviceControlIcon::memo},
        {keyIdUp, {136,25,48,46}, "Up", DeviceControlIcon::up, 24, DeviceControlSection::main, {136,25,48,92}},
        {keyIdDown, {136,71,48,46}, "Down", DeviceControlIcon::down, 24, DeviceControlSection::main, {136,25,48,92}},
    };
    static const DeviceControlProfile profiles[] = {
        {320,126,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::visorEdgeSilver,0.5f,2},
        {320,126,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::visorEdgeBlue,0.5f,2},
        {320,126,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::visorEdgeRed,0.5f,2},
    };
    return profiles[int(colour)];
}
// Handspring Treo 90, 180, 180g, 270 and 300 under their 160-wide screens, 2 units per pixel, from
// a straight-on photo of the 180 with its lid open. All share one body: its whole width is drawn at
// 0.72 of the LCD's scale (0.81 units per photo pixel, the body 394 pixels over a 285-pixel LCD) so
// its rounded lower end shows. The keyboard models have three rows of ten tilted oval keys, 24x25
// on a 29.3 by 30.5 pitch, each row dipping 6 units at its ends, then the Shift and Find pill, the
// space bar, 0 and the Menu and Home pill. Under it four oval app keys in an arch round the two
// stacked scroll keys, and the rounded chin. The 180g has the Graffiti silkscreen in the keyboard's
// place and only the app key part of the strip. Power is on the top edge, so it isn't drawn.
// Keyboard keys follow the Treo 650's treoKey numbers: Q to P 0-9, A to L 10-18, Backspace 19,
// Option 20, Z to M 21-27, full stop 28, Enter 29, Shift and Find 30, 0 31, space 32, Menu and
// Home 35. Each key hits its rounded rectangle.
enum class TreoModel { treo90, treo180, treo180g, treo270, treo300 };
// The crease the closed lid's lower edge lies on, in strip units: under the keyboard's last row, falling to the middle
// and rising again over the scroll keys.
inline float treoLidEdge(float x) {
    const float u=x<160 ? 160-x : x-160;
    return u<29 ? 152+11.5f*(u/29)*(u/29) : 163.5f-0.0014f*(u*u-841);
}
constexpr int treoKeyboardHeight=136;
constexpr int treoStripHeight=214;
// App and scroll key i (Hard1, Hard2, Up, Down, Hard3, Hard4) moved up by dy. The Treo 90 has
// the Palm set (Date Book, Address, To Do, Memo Pad), the phones Phone, Date Book, Web and Mail.
constexpr DeviceButton treoAppKey(int i, bool palmKeys, int dy) {
    const KeyId keys[]={keyIdHard1,keyIdHard2,keyIdUp,keyIdDown,keyIdHard3,keyIdHard4};
    const SDL_Rect r[]={{37,156,38,24},{84,166,38,23},{133,158,54,22},{133,184,54,22},{198,166,38,23},{245,156,38,24}};
    const char* const phoneLabels[]={"Phone","Date Book","Up","Down","Web","Mail"};
    const char* const palmLabels[]={"Date Book","Address","Up","Down","To Do","Memo Pad"};
    const DeviceControlIcon phoneIcons[]={DeviceControlIcon::phone,DeviceControlIcon::calendar,DeviceControlIcon::up,
                                          DeviceControlIcon::down,DeviceControlIcon::web,DeviceControlIcon::inbox};
    const DeviceControlIcon palmIcons[]={DeviceControlIcon::calendar,DeviceControlIcon::phone,DeviceControlIcon::up,
                                         DeviceControlIcon::down,DeviceControlIcon::tasks,DeviceControlIcon::memo};
    return {keys[i],{r[i].x,r[i].y-dy,r[i].w,r[i].h},palmKeys ? palmLabels[i] : phoneLabels[i],
            palmKeys ? palmIcons[i] : phoneIcons[i],i==2 || i==3 ? 10.f : 11.5f};
}
// Keyboard key i in profile order: the 30 oval keys in treoKey order, then Shift and Find, space,
// 0 and Menu and Home.
constexpr DeviceButton treoKeyboardKey(int i) {
    const char* const labels[]={"Q","W","E","R","T","Y","U","I","O","P","A","S","D","F","G","H","J","K","L",
                                "Backspace","Option","Z","X","C","V","B","N","M","Full stop","Enter"};
    const int x[]={15,44,74,103,132,164,193,222,252,281},dip[]={6,3,2,1,0,0,1,2,3,6},row[]={29,60,90};
    constexpr auto kb=DeviceControlSection::keyboard;
    if(i<30)return {treoKey(i),{x[i%10],row[i/10]+dip[i%10],24,25},labels[i],DeviceControlIcon::legend,12,kb};
    switch(i) {
        case 30: return {treoKey(30),{47,125,50,21},"Shift and Find",DeviceControlIcon::legend,10.5f,kb};
        case 31: return {treoKey(32),{102,125,84,21},"Space",DeviceControlIcon::legend,10.5f,kb};
        case 32: return {treoKey(31),{193,122,24,25},"0",DeviceControlIcon::legend,12,kb};
        default: return {treoKey(35),{223,125,50,21},"Menu and Home",DeviceControlIcon::legend,10.5f,kb};
    }
}
template<size_t... I>
constexpr std::array<DeviceButton,sizeof...(I)+6> treoKeys(bool palmKeys, std::index_sequence<I...>) {
    return {treoKeyboardKey(int(I))...,treoAppKey(0,palmKeys,0),treoAppKey(1,palmKeys,0),treoAppKey(2,palmKeys,0),
            treoAppKey(3,palmKeys,0),treoAppKey(4,palmKeys,0),treoAppKey(5,palmKeys,0)};
}
inline const DeviceControlProfile& treoControls(TreoModel model) {
    static constexpr auto phone=treoKeys(false,std::make_index_sequence<34>{});
    static constexpr auto palm=treoKeys(true,std::make_index_sequence<34>{});
    static constexpr std::array<DeviceButton,6> graffiti{treoAppKey(0,false,treoKeyboardHeight),
        treoAppKey(1,false,treoKeyboardHeight),treoAppKey(2,false,treoKeyboardHeight),treoAppKey(3,false,treoKeyboardHeight),
        treoAppKey(4,false,treoKeyboardHeight),treoAppKey(5,false,treoKeyboardHeight)};
    auto body=[](const DeviceButton* keys, size_t count, DeviceControlStyle style) {
        DeviceControlProfile p{320,treoStripHeight,keys,count,{0,0,0,0},0,{0,0,0,0},style,0.5f,2};
        p.keyboardHeight=treoKeyboardHeight;
        p.keyboardTop=0;
        return p;
    };
    static const DeviceControlProfile profiles[] = {
        body(palm.data(),palm.size(),DeviceControlStyle::treoBlueSilver),
        body(phone.data(),phone.size(),DeviceControlStyle::treoSilver),
        {320,treoStripHeight-treoKeyboardHeight,graffiti.data(),graffiti.size(),{0,0,0,0},0,{0,0,0,0},
         DeviceControlStyle::treoSilver,0.5f,2},
        body(phone.data(),phone.size(),DeviceControlStyle::treoSlate),
        body(phone.data(),phone.size(),DeviceControlStyle::treoLightSilver),
    };
    return profiles[int(model)];
}
// Palm Tungsten T and T2 under their 320x320 LCD, 1 unit per pixel, measured from a straight-on
// photo of the T2 with the slider closed. Both share one slider: its whole width (438 photo pixels
// over a 303-pixel LCD) is drawn across the strip, 0.73 units per photo pixel, so its rounded lower
// corners and the underside rolling away below the face show. Four rounded-square app keys in dark
// grooves, Date Book, Address, To Do and Note Pad, either side of a round five-way: a dark well,
// a silver ring and a round centre button. The T2 is only a lighter silver. Power and Voice Memo
// are on the edges, so they aren't drawn. With the slider open the 'aslk' silkscreen sits between
// the LCD and the strip; closed it's covered (DeviceControlView::sliderClosed).
constexpr int tungstenTStripHeight=128;
inline const DeviceControlProfile& tungstenTControls(bool t2) {
    static const DeviceButton keys[] = {
        {keyIdHard1, {43,48,32,29}, "Date Book", DeviceControlIcon::calendar},
        {keyIdHard2, {83,48,32,29}, "Address", DeviceControlIcon::contacts},
        {keyIdHard3, {205,48,32,29}, "To Do", DeviceControlIcon::tasks},
        {keyIdHard4, {245,48,32,29}, "Note Pad", DeviceControlIcon::notes},
        {keyIdUp, {121,24,78,39}, "Up", DeviceControlIcon::up},
        {keyIdDown, {121,63,78,39}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {121,24,39,78}, "Left", DeviceControlIcon::left},
        {keyIdRight, {160,24,39,78}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {145,48,30,30}, "Select", DeviceControlIcon::select},
    };
    static const DeviceControlProfile profiles[] = {
        {320,tungstenTStripHeight,keys,std::size(keys),{121,24,78,78},39,{145,48,30,30},DeviceControlStyle::tungstenT,0.38f,1,15},
        {320,tungstenTStripHeight,keys,std::size(keys),{121,24,78,78},39,{145,48,30,30},DeviceControlStyle::tungstenT2,0.38f,1,15},
    };
    return profiles[t2 ? 1 : 0];
}
// The Palm Treo 600, 650, 680, 700p and 755p and the Centro, their keys traced from photos taken out of
// perspective by their 30 letter keys. The strip is the whole body's width, 320 units. Under the screen a metal
// face holds the bar keys round an oval five-way; below it the keyboard deck, whose rows bow down in the middle
// on all but the 600 and the Centro. The 30 letter keys, then Shift and Find, 0, Space, Alt, the 650's right
// Shift (34) and the others' Menu (35), are treoKey numbers. End, or the 600's screen key, is also power.
// 600: tilted oval keys in straight rows, Home in Alt's place. 650: the same leaning caps in bowed rows, Phone
// and End as tilted eggs at the ends, Home and Menu as wings. 680 and 755p: Send and End over a slim bent bar
// split into two keys either side; the 755p's body tapers to its foot and its keys are smaller. 700p: the 680's
// places, the lower keys taller and apart. Centro: straight rows, Send and End tall at the ends, the four keys
// between them flat parts of the band.
constexpr int treo600StripHeight=232,treo600KeyboardHeight=140;
constexpr int treo650StripHeight=252,treo650KeyboardHeight=155;
constexpr int treo700StripHeight=262,treo700KeyboardHeight=159;
constexpr int centroStripHeight=284,centroKeyboardHeight=165,centroBandTop=16,centroBandBottom=115;
struct TreoLayout {
    // Places in traced.body: the deck and the metal face, each with the keyboard shown and hidden, then the light
    // lip under the 650's screen and the coloured patch on Option.
    enum {deck, deckHidden, face, faceHidden, patch, lip};
    std::vector<DeviceButton> buttons;
    TracedKeys traced;
    DeviceControlProfile profile{};
    bool egg;                                  // caps that lean

    explicit TreoLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        using I=DeviceControlIcon;
        const bool is600=style==S::treo600,is650=style==S::treo650,is700=style==S::treo700p,is755=style==S::treo755p,centro=style==S::centro;
        egg=is600 || is650;
        constexpr KeyTrace m{1,0,0,0,1,0};
        // The 755p's photo is straight on, so its knots are in photo pixels.
        constexpr KeyTrace m755{0.2014f,0,-50.26f,0,0.2014f,-32.2f};
        constexpr float middle=160;
        auto& t=traced;
        auto add=[&](KeyId key,const char* label,I icon,const KeyOutline& o,DeviceControlSection section) {
            t.keys.push_back(o);
            buttons.push_back({key,o.bounds(),label,icon,0,section});
        };
        const auto bar=[&](KeyId key,const char* label,I icon,const KeyOutline& o) {
            add(key,label,icon,o,DeviceControlSection::main);
        };
        const auto key=[&](int n,const char* label,const KeyOutline& o,I icon=I::legend) {
            add(treoKey(n),label,icon,o,DeviceControlSection::keyboard);
        };
        // The five-way: n its middle and half sizes, s select's half sizes.
        auto pad=[&](float y,float w,float h,float sw,float sh,float power,float selectPower) {
            t.nav=m.oval(middle,y,w,h,power);
            t.select=m.oval(middle,y,sw,sh,selectPower);
            const SDL_Rect n=t.nav.bounds();
            const KeyId keys[]={keyIdUp,keyIdDown,keyIdLeft,keyIdRight,keyIdSelect};
            const char* const labels[]={"Up","Down","Left","Right","Select"};
            const I icons[]={I::up,I::down,I::left,I::right,I::select};
            const int mx=n.x+n.w/2,my=n.y+n.h/2;
            const SDL_Rect parts[]={{n.x,n.y,n.w,my-n.y},{n.x,my,n.w,n.y+n.h-my},{n.x,n.y,mx-n.x,n.h},{mx,n.y,n.x+n.w-mx,n.h},
                                    t.select.bounds()};
            for(int i=0;i<5;++i) {
                t.pad[i]=int(buttons.size());
                t.keys.push_back({});
                buttons.push_back({keys[i],parts[i],labels[i],icons[i]});
            }
            t.padX=middle;t.padY=y;t.padR=std::max(w,h);
            profile.navigator=n;
            profile.navigatorCorner=n.h/2;
            profile.select=t.select.bounds();
        };
        int height=0,keyboard=0;
        if(is600) {
            height=treo600StripHeight;keyboard=treo600KeyboardHeight;
            const auto phone=m.outline({{29,20},{41,24},{50,37},{50.5f,47},{43,55.8f},{34,56.4f},{23,50},{17.6f,38},{20,25}},34,38);
            const auto calendar=m.outline({{70,33},{82,37},{91.5f,50},{91,62},{82,68.2f},{74,67.6f},{63,58.5f},{58.4f,46},{61.5f,36}},75,51);
            bar(keyIdHard1,"Phone",I::phone,phone);
            bar(keyIdHard2,"Calendar",I::calendar,calendar);
            bar(keyIdHard3,"Mail",I::inbox,keyMirrored(calendar,middle));
            bar(keyIdPower,"Power and screen",I::screen,keyMirrored(phone,middle));
            pad(50,55,34,24,14,2.15f,2.1f);
            t.body={m.outline({{0,-20,0},{320,-20,0},{320,196},{314,215},{296,224,10},{230,229},{160,231},{90,229},{24,224,10},{6,215},{0,196}},160,150),
                    m.outline({{0,-20,0},{320,-20,0},{320,92,8},{0,92,8}},160,50),
                    m.outline({{9.5f,-20,0},{310.5f,-20,0},{310,60,8},{262,72},{211,79,8},{196,83.6f},{179,87.6f},{160,89},{141,87.6f},
                               {124,83.6f},{109,79,8},{58,72},{10,60,8}},160,50)};
            t.body.push_back(t.body[face]);
        } else if(is650) {
            height=treo650StripHeight;keyboard=treo650KeyboardHeight;
            const auto phone=m.outline({{31,30.6f},{40,34.5f},{46.4f,44},{48.2f,55},{45.4f,64},{38,67.4f},{29,62.5f},{23,53},{21,42},{24,33}},35,49);
            const auto calendar=m.outline({{71,43.2f},{79,46.5f},{84.6f,55},{86.4f,65},{83.5f,73.6f},{77,76.6f},{69.4f,72},{63,63},{60.8f,53},{64,45.4f}},73.5f,60);
            const auto home=m.outline({{51,21.6f,2},{57,19.4f},{72,19.2f},{86,20.8f},{96,25.5f},{101.8f,33},{99,38},{90,38.4f},{77,35.4f},{62,29}},84,29);
            bar(keyIdHard1,"Phone",I::phone,phone);
            bar(keyIdHard2,"Calendar",I::calendar,calendar);
            bar(keyIdHome,"Home",I::home,home);
            bar(treoKey(35),"Menu",I::menu,keyMirrored(home,middle));
            bar(keyIdHard3,"Mail",I::inbox,keyMirrored(calendar,middle));
            bar(keyIdPower,"End and power",I::phoneEnd,keyMirrored(phone,middle));
            pad(53.5f,51.5f,34,22,14,2.12f,2.3f);
            t.body={m.outline({{0,-20,0},{320,-20,0},{320,226,12},{260,243},{160,250.8f},{60,243},{0,226,12}},160,150),
                    m.outline({{0,-20,0},{320,-20,0},{320,97,8},{0,97,8}},160,50),
                    m.outline({{9.5f,-20,0},{310.5f,-20,0},{310.5f,46},{308.6f,62},{298,73.5f},{272,81.6f},{220,90.6f},{160,94.6f},
                               {100,90.6f},{48,81.6f},{22,73.5f},{11.4f,62},{9.5f,46}},160,50)};
            t.body.push_back(t.body[face]);
        } else if(centro) {
            height=centroStripHeight;keyboard=centroKeyboardHeight;
            const auto send=m.outline({{11.5f,28,11},{51.5f,28,11},{51.5f,102,11},{11.5f,102,11}},31.5f,65);
            const auto phone=m.outline({{54.5f,18,1},{126,18,0},{114,34},{109.6f,48},{108.4f,63.8f,0},{54.5f,63.8f,0}},82,42);
            const auto calendar=m.outline({{54.5f,65.4f,0},{108.4f,65.4f,0},{109.6f,81},{114,95},{126,112,0},{54.5f,112,1}},82,88);
            bar(keyIdHard4,"Send",I::phone,send);
            bar(keyIdHard1,"Phone",I::phone,phone);
            bar(keyIdHard2,"Calendar",I::calendar,calendar);
            bar(keyIdHome,"Home",I::home,keyMirrored(phone,middle));
            bar(keyIdHard3,"Mail",I::inbox,keyMirrored(calendar,middle));
            bar(keyIdPower,"End and power",I::phoneEnd,keyMirrored(send,middle));
            pad(64.5f,49,36.5f,37.5f,25,2.7f,2.9f);
            t.body={m.outline({{0,-20,0},{320,-20,0},{320,200},{310,244},{282,270},{230,281},{160,283.4f},{90,281},{38,270},{10,244},{0,200}},160,150),
                    m.outline({{0,-20,0},{320,-20,0},{320,119,9},{0,119,9}},160,50),
                    m.outline({{4,centroBandTop,3},{316,centroBandTop,3},{316,centroBandBottom,3},{4,centroBandBottom,3}},160,64)};
            t.body.push_back(t.body[face]);
        } else {
            height=treo700StripHeight;keyboard=treo700KeyboardHeight;
            KeyOutline send,phone,calendar;
            if(is700) {
                send=m.outline({{21.5f,23.4f,4},{60,25.4f},{98,27.6f,4},{94,48.8f,5},{60,45},{26.5f,39.2f,8}},60,35);
                phone=m.outline({{12.4f,47,4},{32,51},{51.6f,56,3},{52.2f,86,3},{33,82},{17.5f,76,8}},33,65);
                calendar=m.outline({{61,59.2f,4},{79,61.4f},{96,63.4f,9},{100,80},{102.6f,97.2f,4},{82,95},{62,91.4f,4}},81,78);
            } else if(is755) {
                send=m755.outline({{362,313,5},{550,312},{741,313,5.5f},{727,418,5},{550,400},{362,369,7}},560,362);
                phone=m755.outline({{361,434,5},{445,447},{553,467,1},{556,585,1},{450,562},{362,530,8}},458,508);
                calendar=m755.outline({{575,471,1},{660,479},{741,488,5.5f},{758,620,5.5f},{660,607},{578,590,1}},660,540);
            } else {
                send=m.outline({{19.5f,30,6},{58,30.6f},{98.6f,31.8f,6},{95,52.4f,6},{58,48.8f},{21.5f,43.6f,7}},58,40);
                phone=m.outline({{17.6f,53.8f,6},{36,57.6f},{56,60.6f,1.5f},{56,83.8f,1.5f},{37,80},{20,73.8f,8}},37,68);
                calendar=m.outline({{61.4f,61.4f,1.5f},{79,63},{96.4f,65.8f,6},{101.4f,90.2f,6},{80,88.4f},{61.4f,85,1.5f}},80,75);
            }
            bar(keyIdHard4,"Send",I::phone,send);
            bar(keyIdPower,"End and power",I::phoneEnd,keyMirrored(send,middle));
            bar(keyIdHard1,"Phone",I::phone,phone);
            bar(keyIdHard2,"Calendar",I::calendar,calendar);
            bar(keyIdHard3,"Mail",I::inbox,keyMirrored(calendar,middle));
            bar(keyIdHome,"Home",I::home,keyMirrored(phone,middle));
            if(is700)pad(63,54.5f,37.5f,20.5f,14,3.3f,3.2f);
            else if(is755)pad(66,52,35,22,14,3,3);
            else pad(64.5f,54,35.5f,21.5f,14,2.9f,3);
            t.body={is755 ? m755.outline({{246,0,0},{1842,0,0},{1840,660},{1826,860},{1796,1030},{1744,1190},{1654,1350,6},{1390,1421},{1044,1450},{698,1421},
                                          {434,1350,6},{344,1190},{292,1030},{262,860},{248,660}},1000,700)
                    : is700 ? m.outline({{0,-20,0},{320,-20,0},{320,196},{314,218},{303,237,13},{252,252.5f},{160,260},{68,252.5f},{17,237,13},{6,218},{0,196}},160,150)
                          : m.outline({{0,-20,0},{320,-20,0},{320,190},{313,214},{298,235,18},{252,251},{160,260},{68,251},{22,235,18},{7,214},{0,190}},160,150),
                    m.outline({{0,-20,0},{320,-20,0},{320,103,8},{0,103,8}},160,50)};
            // Hidden, the face stops just short of the strip's end.
            for(const float end:{1e9f,treo700StripHeight-treo700KeyboardHeight-1.5f}) {
                auto line=is755 ? m755.field({{310,0,0},{1778,0,0},{1778,480},{1768,548},{1716,588},{1548,640},{1348,677},{1044,692},{740,677},{540,640},
                                             {372,588},{320,548},{310,480}})
                                : is700 ? m.field({{-2,-20,0},{322,-20,0},{322,66},{313,77},{296,88},{242,101},{160,107},{78,101},{24,88},{7,77},{-2,66}})
                                : m.field({{4,-20,0},{316,-20,0},{316,66},{311,78},{292,90.5f},{242,101.5f},{160,107.5f},{78,101.5f},{28,90.5f},{9,78},{4,66}});
                for(auto& p:line)p.y=std::min(p.y,end);
                t.body.push_back(KeyOutline(line,160,50));
            }
        }
        // The caps, from the outer key of each row in, and how the bow tips each one.
        struct Rows {float across[3][5],down[3][5];};
        constexpr Rows rows650{{{139,108.3f,77.4f,46.5f,15.5f},{139,108.3f,77.4f,46.5f,15.5f},{139,108.3f,77.4f,46.5f,15.5f}},
            {{97.3f,104.5f,110.6f,114.8f,116.4f},{132.1f,139.5f,145.8f,149.8f,151.6f},{166.6f,174.8f,180.7f,184.6f,186.4f}}};
        constexpr Rows rows700{{{143.4f,111.9f,80,48,16},{143.4f,111.9f,80,48,16},{143.4f,111.9f,80,48,16}},
            {{108,117,123.8f,128.6f,130.6f},{144.4f,153.6f,160.6f,165.3f,167.2f},{181.7f,191,198,202.4f,204.5f}}};
        constexpr Rows rows755{{{135.2f,104.9f,75.1f,45.5f,15.3f},{133.6f,103.5f,74.1f,44.8f,15.2f},{130.9f,101.7f,72.6f,43.8f,14.9f}},
            {{110.7f,119.2f,124.9f,128.4f,130.1f},{146.3f,153.6f,158.7f,162.6f,164.2f},{181.7f,188.6f,193.1f,196.6f,198.4f}}};
        const Rows& rows=is650 ? rows650 : is755 ? rows755 : rows700;
        // Half a cap's size against the shapes below.
        const float wide=is600 ? 0.93f : is650 ? 0.945f : is755 ? 0.9f : 0.97f,tall=is755 ? 0.945f : 0.98f;
        constexpr float tip[]={0.25f,0.18f,0.11f,0.06f,0.02f};
        const char* const labels[]={"Q","W","E","R","T","Y","U","I","O","P","A","S","D","F","G","H","J","K","L",
                                    "Backspace","Option","Z","X","C","V","B","N","M","Full stop","Enter"};
        for(int i=0;i<30;++i) {
            const int row=i/10,col=i%10,in=std::min(col,9-col),side=col<5 ? -1 : 1;
            float x,y;
            if(is600) {x=20.5f+31*col;y=106.5f+31.8f*row;}
            else if(centro) {x=37.2f+27.29f*col;y=140+37.f*row;}
            else {x=middle+side*rows.across[row][in];y=rows.down[row][in];}
            const KeyTrace at{wide,0,x,0,tall,y};
            KeyOutline o;
            if(egg)
                o=is600 ? at.outline({{2.5f,-14.6f},{9,-12.8f},{12.8f,-6.5f},{13.9f,1.5f},{12.8f,9.5f},{7.5f,13.8f},{0,14.5f},{-8,13.8f},{-13,10.2f},
                                      {-13.8f,4},{-11,-4.5f},{-5,-12}},0,0)
                        : at.outline({{3.6f,-15.6f},{10,-13.4f},{13.3f,-7},{13.6f,1},{11.4f,9.4f},{5,14.8f},{-3,15.6f},{-10,12.8f},{-13.6f,5.6f},
                                      {-12.8f,-3},{-9.6f,-10.4f},{-4,-14.8f}},0,0);
            else if(centro)
                o=at.outline({{-12,-15,6},{12,-15,6},{12.2f,15,6},{-11.8f,15,6}},0,0);
            else {
                const float k=-side*tip[in];
                // Option and Enter have their outer lower corner cut to a big curve.
                const float cut=i==20 ? 15.f : 6.5f,cutRight=i==29 ? 15.f : 6.5f;
                o=at.outline({{-13.4f,-15-13.4f*k,7.5f},{0,-15.6f},{13.4f,-15+13.4f*k,7.5f},{14,0},{13.2f,15+13.2f*k,cutRight},{0,15.6f},
                              {-13.2f,15-13.2f*k,cut},{-14,0}},0,0);
            }
            if(i==20) {
                KeyCurve c=o.line;
                const float s=centro ? 0.66f : 0.72f;
                for(auto& p:c)p={x+(p.x-x)*s*(centro ? 0.9f : 0.94f)-(egg ? 0.f : 0.6f),y+(p.y-y)*s+(centro ? 0.8f : -0.4f)};
                t.body.push_back(KeyOutline(c,x,y));
            }
            key(i,labels[i],o);
        }
        if(is600) {
            auto pill=[&](float l,float r) {
                return m.outline({{l,189.5f,10.5f},{r,189.5f,10.5f},{r+0.5f,214,10.5f},{l-0.5f,214,10.5f}},(l+r)/2,202);
            };
            key(30,"Shift and Find",pill(38,87));
            key(31,"0",pill(91.5f,124.5f));
            key(32,"Space",pill(130.5f,201.5f));
            add(keyIdHome,"Home",I::home,pill(207,240),DeviceControlSection::keyboard);
            key(35,"Menu",pill(246,285));
        } else if(is650) {
            key(30,"Shift and Find",m.outline({{37,200.6f,9},{61,201},{84.6f,205.4f,9},{86.4f,224.4f,9},{62,221.8f},{39,215.6f,10}},61,211));
            key(31,"0",m.outline({{91.4f,205.4f,10},{124,208,10},{125.4f,230,10},{92.2f,227.4f,10}},108,217));
            key(32,"Space",m.outline({{131,207.4f,10},{165,208.6f},{199,207.4f,10},{201,230.2f,11},{165,232},{129.4f,230.2f,11}},165,219.5f));
            key(33,"Alt",m.outline({{206.8f,207.8f,10},{238.4f,204,10},{240.6f,224.6f,10},{206,229.4f,10}},223,216));
            key(34,"Shift",m.outline({{246,203.4f,9},{264,200},{282.4f,198.2f,9},{280.8f,216.4f,10},{264,221.4f},{246.6f,223.8f,9}},264,210));
            t.body.push_back(m.outline({{9.5f,-20,0},{310.5f,-20,0},{310.5f,-9},{299,0.6f},{270,5.6f},{220,10.4f},{160,12.6f},{100,10.4f},
                                        {50,5.6f},{21,0.6f},{9.5f,-9}},160,2));
        } else if(centro) {
            key(30,"Shift and Find",m.outline({{50.5f,235.4f,4},{90.6f,235.4f,6},{91,259.4f,6},{73,259},{60,252}},74,247));
            key(31,"0",m.outline({{94.4f,235.4f,6},{118.8f,235.4f,6},{119.2f,261.4f,6},{94.8f,261.4f,6}},107,248));
            key(32,"Space",m.outline({{122.6f,235.4f,6},{198.8f,235.4f,6},{198.4f,261.8f,6},{122.8f,261.8f,6}},160.5f,248));
            key(33,"Alt",m.outline({{202.4f,235.4f,6},{226.8f,235.4f,6},{226.4f,260.4f,6},{202,261,6}},214.5f,248));
            key(35,"Menu",m.outline({{230.2f,235.4f,6},{270.5f,235.4f,4},{260.5f,251.6f},{248,257.6f},{230,259.2f,6}},247,246),I::menu);
        } else if(is755) {
            key(30,"Shift and Find",m755.outline({{490,1196,7},{572,1208},{660,1225,7},{656,1312,7},{570,1302},{490,1278,8}},573,1254));
            key(31,"0",m755.outline({{694,1228,7},{770,1236},{847,1240,7},{845,1348,7},{770,1342},{692,1332,7}},770,1289));
            key(32,"Space",m755.outline({{886,1246,7},{1044,1252},{1206,1246,7},{1208,1352,8},{1044,1360},{884,1352,8}},1044,1302));
            key(33,"Alt",m755.outline({{1250,1238,7},{1324,1234},{1392,1225,7},{1392,1330,7},{1320,1342},{1248,1346,7}},1322,1286));
            key(35,"Menu",m755.outline({{1430,1220,7},{1514,1206},{1600,1194,7},{1598,1280,8},{1520,1302},{1430,1312,7}},1515,1252),I::menu);
        } else {
            key(30,"Shift and Find",m.outline({{34,208.6f,8},{53,212.6f},{73,217,8},{74.4f,241,8},{55,238.4f},{36.4f,232,10}},54,225));
            key(31,"0",m.outline({{78,219,8},{96,221.6f},{114,223,8},{114.8f,248.2f,8},{97,246.6f},{79,243,9}},97,234));
            key(32,"Space",m.outline({{119,224,8},{160,226.2f},{201,224,8},{201.8f,250,9},{160,252.6f},{118.2f,250,9}},160,238));
            key(33,"Alt",m.outline({{206,223,8},{224,221.4f},{242,218.6f,8},{241.4f,243,9},{224,246.4f},{205.4f,248.2f,8}},224,234));
            key(35,"Menu",m.outline({{246.6f,217,8},{267,212.6f},{286,208.6f,8},{284,232,10},{265,238.4f},{245.8f,241,8}},266,225),I::menu);
        }
        profile.width=320;profile.height=height;
        profile.buttons=buttons.data();profile.count=buttons.size();
        profile.style=style;
        profile.unit=is600 ? 2 : 1;
        profile.keyboardHeight=keyboard;
    }
    TreoLayout(const TreoLayout&)=delete;
};
// The layout a style is drawn from: the Sprint 650 shares the GSM one's.
inline const TreoLayout* treoLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::treo600: {static const TreoLayout l(s);return &l;}
        case S::treo650:
        case S::treo650Sprint: {static const TreoLayout l(S::treo650);return &l;}
        case S::treo680: {static const TreoLayout l(s);return &l;}
        case S::treo755p: {static const TreoLayout l(s);return &l;}
        case S::treo700p: {static const TreoLayout l(s);return &l;}
        case S::centro: {static const TreoLayout l(s);return &l;}
        default: return nullptr;
    }
}
inline const DeviceControlProfile& treoControls(DeviceArt art) {
    using S=DeviceControlStyle;
    static const DeviceControlProfile sprint=[] {auto p=treoLayout(S::treo650)->profile;p.style=S::treo650Sprint;return p;}();
    switch(art) {
        case DeviceArt::treo600: return treoLayout(S::treo600)->profile;
        case DeviceArt::treo650Sprint: return sprint;
        case DeviceArt::treo680: return treoLayout(S::treo680)->profile;
        case DeviceArt::treo700p: return treoLayout(S::treo700p)->profile;
        case DeviceArt::treo755p: return treoLayout(S::treo755p)->profile;
        case DeviceArt::centro: return treoLayout(S::centro)->profile;
        default: return treoLayout(S::treo650)->profile;
    }
}
// Palm Tungsten C under its 320x320 LCD, 1 unit per pixel, measured from a straight-on product photo.
// The whole body width (398 photo pixels over a 296-pixel LCD) is drawn across the strip, 0.8 units
// per photo pixel, so its big rounded lower corners show. The thumb keyboard on the face: three
// straight rows of ten oval keys leaning right, letters with the symbols printed in blue, then
// Function (blue), Caps and Find, Space, Menu and Home; below it Date Book, Contacts, VersaMail and
// Web, the outer pair higher, round either side of a round five-way.
// The 30 thumb keys, then Function, Caps, Space and Menu, are tungstenCKey(0..33).
constexpr int tungstenCStripHeight=194;
inline const DeviceControlProfile& tungstenCControls() {
    static const std::vector<DeviceButton> keys=[] {
        std::vector<DeviceButton> k={
            {keyIdHard1, {44,138,26,26}, "Date Book", DeviceControlIcon::calendar, 13},
            {keyIdHard2, {92,145,26,26}, "Contacts", DeviceControlIcon::contacts, 13},
            {keyIdHard3, {202,145,26,26}, "VersaMail", DeviceControlIcon::inbox, 13},
            {keyIdHard4, {250,138,26,26}, "Web", DeviceControlIcon::web, 13},
            {keyIdUp, {133,134,54,27}, "Up", DeviceControlIcon::up},
            {keyIdDown, {133,161,54,27}, "Down", DeviceControlIcon::down},
            {keyIdLeft, {133,134,27,54}, "Left", DeviceControlIcon::left},
            {keyIdRight, {160,134,27,54}, "Right", DeviceControlIcon::right},
            {keyIdSelect, {149,150,22,22}, "Select", DeviceControlIcon::select},
        };
        // Oval keys 21x24 on a 27.4 pitch, the rows straight under each other.
        const char* const labels[]={"Q","W","E","R","T","Y","U","I","O","P","A","S","D","F","G","H","J","K","L",
                                    "Backspace","Tab","Z","X","C","V","B","N","M","Full stop","Enter"};
        for(int i=0;i<30;++i)
            k.push_back({tungstenCKey(i),{26+int(std::lround(27.4f*(i%10))),12+31*(i/10),21,24},labels[i],
                         DeviceControlIcon::legend,10});
        k.push_back({tungstenCKey(30),{27,107,37,18},"Function",DeviceControlIcon::legend,9});
        k.push_back({tungstenCKey(31),{72,107,36,18},"Caps and Find",DeviceControlIcon::legend,9});
        k.push_back({tungstenCKey(32),{116,107,88,18},"Space",DeviceControlIcon::legend,9});
        k.push_back({tungstenCKey(33),{212,107,36,18},"Menu",DeviceControlIcon::legend,9});
        k.push_back({keyIdHome,{256,107,37,18},"Home",DeviceControlIcon::home,9});
        return k;
    }();
    static const DeviceControlProfile profile=[] {
        DeviceControlProfile p{320,tungstenCStripHeight,keys.data(),keys.size(),{133,134,54,54},27,{149,150,22,22},
                               DeviceControlStyle::tungstenC,0.5f,1,11};
        return p;
    }();
    return profile;
}
// Palm Tungsten T3's slider under its 320x480 LCD, 1 unit per pixel, measured from a straight-on
// photo with the slider open. The whole slider width (790 photo pixels) is drawn across the strip,
// 0.405 units per photo pixel. The four app keys wrap round a wide oval five-way in one dark
// surround: Date Book over Address on the left, Note Pad over To Do on the right, each a crescent
// whose inner edge follows the oval's groove. The strip is the same with the slider closed; the
// front end then shows fewer LCD rows (UpstreamDWindowFit.h).
// ASSUMPTION: Hard1 to Hard4 run Date Book, Address, To Do, Note Pad as on the Tungsten T.
constexpr int tungstenT3StripHeight=166;
inline const DeviceControlProfile& tungstenT3Controls() {
    static const DeviceButton keys[] = {
        {keyIdHard1, {59,30,70,43}, "Date Book", DeviceControlIcon::calendar, 16},
        {keyIdHard2, {59,85,70,43}, "Address", DeviceControlIcon::contacts, 16},
        {keyIdHard3, {191,85,70,43}, "To Do", DeviceControlIcon::tasks, 16},
        {keyIdHard4, {191,30,70,43}, "Note Pad", DeviceControlIcon::notes, 16},
        {keyIdUp, {101,46,118,32}, "Up", DeviceControlIcon::up},
        {keyIdDown, {101,78,118,33}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {101,46,59,65}, "Left", DeviceControlIcon::left},
        {keyIdRight, {160,46,59,65}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {134,66,52,25}, "Select", DeviceControlIcon::select},
    };
    static const DeviceControlProfile profile{320,tungstenT3StripHeight,keys,std::size(keys),{101,46,118,65},32,{134,66,52,25},
                                              DeviceControlStyle::tungstenT3,0.3f,1};
    return profile;
}
// Palm LifeDrive under its 320x480 LCD, 1 unit per pixel, measured from a straight-on photo. The
// whole body width (855 photo pixels over a 623-pixel LCD) is drawn across the strip, 0.374 units
// per photo pixel, so the silver frame's rounded lower corners show. A darker key plate sits in
// the frame, split across its middle into four flat keys, Home and Files above, Media and
// Favorites below, round a big oval chrome five-way. Power is on the top edge, so it isn't drawn.
// ASSUMPTION: Hard1 Home, Hard2 Media, Hard3 Files, Hard4 Favorites.
constexpr int lifeDriveStripHeight=148;
constexpr SDL_Rect lifeDrivePlate{29,8,262,100};
inline const DeviceControlProfile& lifeDriveControls() {
    static const DeviceButton keys[] = {
        {keyIdHard1, {30,9,76,50}, "Home", DeviceControlIcon::home, 3},
        {keyIdHard2, {30,61,76,46}, "Media", DeviceControlIcon::photos, 3},
        {keyIdHard3, {214,9,76,50}, "Files", DeviceControlIcon::files, 3},
        {keyIdHard4, {214,61,76,46}, "Favorites", DeviceControlIcon::favorites, 3},
        {keyIdUp, {108,21,104,39}, "Up", DeviceControlIcon::up},
        {keyIdDown, {108,60,104,39}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {108,21,52,78}, "Left", DeviceControlIcon::left},
        {keyIdRight, {160,21,52,78}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {127,39,66,42}, "Select", DeviceControlIcon::select},
    };
    static const DeviceControlProfile profile{320,lifeDriveStripHeight,keys,std::size(keys),{108,21,104,78},34,{127,39,66,42},
                                              DeviceControlStyle::lifeDrive,0.3f,1,19};
    return profile;
}
// Sony CLIE PEG-TJ25, TJ35, TJ27 and TJ37 under the 320x320 LCD and the T615C's silkscreen, 1 unit
// per pixel, measured from straight-on photos. The whole body width is drawn across the strip
// (0.92 units per photo pixel of the TJ25's 348-pixel body, 0.87 of the TJ37's 367), so the rounded
// lower corners show. The Jog Dial sits on the face, upright in the middle of the key row, with the
// Left and Right keys either side of it; there's no side tab and no Back key.
// TJ25 and TJ35 (one body): Date Book and Address, To Do and Memo Pad as round keys in pairs, each
// pair in one figure-eight groove, either side of a pill well holding a satin pill key with the
// left and right arrows at its ends and the chrome jog barrel through its middle.
// TJ27 and TJ37 (one body, pewter and platinum): two long chrome bars each split into two keys,
// their icons printed on the body above them, either side of a dark oval ring holding two glossy
// black square arrow keys and the jog barrel in its own slot.
// ASSUMPTION: Hard1 to Hard4 run Date Book, Address, To Do, Memo Pad; the arrow keys send Left and
// Right; the barrel's upper and lower thirds are jog up and down, its middle the jog press.
constexpr int clieTj25StripHeight=96,clieTj37StripHeight=110;
// The TJ25's pill well and the TJ37's oval ring round the arrow keys and the jog barrel.
constexpr SDL_Rect clieTj25Well{109,19,102,43},clieTj37Ring{118,13,84,74};
constexpr SDL_Rect clieTj25Barrel{138,24,44,33},clieTj37Barrel{138,33,44,34};
inline const DeviceControlProfile& clieTjControls(DeviceArt art) {
    static const DeviceButton tj25[] = {
        {keyIdHard1, {25,25,31,31}, "Date Book", DeviceControlIcon::calendar, 15.5f},
        {keyIdHard2, {61,25,31,31}, "Address", DeviceControlIcon::phone, 15.5f},
        {keyIdHard3, {228,25,31,31}, "To Do", DeviceControlIcon::tasks, 15.5f},
        {keyIdHard4, {264,25,31,31}, "Memo Pad", DeviceControlIcon::memo, 15.5f},
        {keyIdLeft, {113,24,25,33}, "Left", DeviceControlIcon::left, 16.5f, DeviceControlSection::main, {113,24,94,33}},
        {keyIdRight, {182,24,25,33}, "Right", DeviceControlIcon::right, 16.5f, DeviceControlSection::main, {113,24,94,33}},
        {keyIdJogUp, {138,24,44,10}, "Jog up", DeviceControlIcon::up, 1},
        {keyIdJogPress, {138,34,44,13}, "Jog press", DeviceControlIcon::select, 1},
        {keyIdJogDown, {138,47,44,10}, "Jog down", DeviceControlIcon::down, 1},
    };
    static const DeviceButton tj37[] = {
        {keyIdHard1, {13,40,40,20}, "Date Book", DeviceControlIcon::calendar, 10},
        {keyIdHard2, {53,40,40,20}, "Address", DeviceControlIcon::phone, 10},
        {keyIdHard3, {227,40,40,20}, "To Do", DeviceControlIcon::tasks, 10},
        {keyIdHard4, {267,40,40,20}, "Memo Pad", DeviceControlIcon::memo, 10},
        {keyIdLeft, {96,35,35,30}, "Left", DeviceControlIcon::left, 6},
        {keyIdRight, {189,35,35,30}, "Right", DeviceControlIcon::right, 6},
        {keyIdJogUp, {138,33,44,11}, "Jog up", DeviceControlIcon::up, 1},
        {keyIdJogPress, {138,44,44,12}, "Jog press", DeviceControlIcon::select, 1},
        {keyIdJogDown, {138,56,44,11}, "Jog down", DeviceControlIcon::down, 1},
    };
    static const DeviceControlProfile tj25Profile{320,clieTj25StripHeight,tj25,std::size(tj25),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::tj25,0.5f,1};
    static const DeviceControlProfile tj27Profile{320,clieTj37StripHeight,tj37,std::size(tj37),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::tj27,0.5f,1};
    static const DeviceControlProfile tj37Profile=[] {auto p=tj27Profile;p.style=DeviceControlStyle::tj37;return p;}();
    switch(art) {
        case DeviceArt::tj27: return tj27Profile;
        case DeviceArt::tj37: return tj37Profile;
        default: return tj25Profile;
    }
}
// HP iPAQ rx5915 held in portrait, under its 240x320 LCD at 2 units per pixel, measured from a
// straight-on landscape photo turned a quarter clockwise. The whole body width (244 photo pixels
// over a 175-pixel LCD) is drawn across the strip, 1.97 units per photo pixel, so the rolled sides
// and rounded lower corners show. Start and OK are thin upright bars with a four-square Start mark
// and a boxed X printed right of each, then the square chrome five-way with its square centre key.
// Under the face, from rx5915EndTop, a slim band shows the lower end face (the landscape right
// edge), squashed to 14 units: power, then the rotate, media, navigation and QuickLaunch keys in
// their real order, evenly spaced, each a wide low chrome slit with its mark right of it.
constexpr int rx5915StripHeight=182,rx5915EndTop=168;
inline const DeviceControlProfile& rx5915Controls() {
    static const DeviceButton keys[] = {
        {keyIdHome, {141,42,50,86}, "Start", DeviceControlIcon::start, 4},
        {keyIdBack, {196,42,46,86}, "OK", DeviceControlIcon::ok, 4},
        {keyIdUp, {252,35,100,50}, "Up", DeviceControlIcon::up},
        {keyIdDown, {252,85,100,50}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {252,35,50,100}, "Left", DeviceControlIcon::left},
        {keyIdRight, {302,35,50,100}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {280,63,44,44}, "Select", DeviceControlIcon::select},
        {keyIdPower, {44,rx5915EndTop,72,14}, "Power", DeviceControlIcon::power, 3},
        {keyIdHard4, {124,rx5915EndTop,72,14}, "Rotate", DeviceControlIcon::rotate, 3},
        {keyIdHard3, {204,rx5915EndTop,72,14}, "Media Player", DeviceControlIcon::music, 3},
        {keyIdHard2, {284,rx5915EndTop,72,14}, "Navigation", DeviceControlIcon::web, 3},
        {keyIdHard1, {364,rx5915EndTop,72,14}, "QuickLaunch", DeviceControlIcon::home, 3},
    };
    static const DeviceControlProfile profile{480,rx5915StripHeight,keys,std::size(keys),{252,35,100,100},24,{280,63,44,44},
                                              DeviceControlStyle::rx5915,0.1f,2,6};
    return profile;
}
// Dell Axim X51v under its 480x640 LCD at 1 unit per pixel, measured from a straight-on photo:
// 0.81 units per photo pixel across, 0.84 down to undo the photo's lean, so the keys keep their
// real size beside the LCD. The black glass face is as wide as the LCD and runs down to
// elliptical lower corners (75 across, 110 high) at row 155, bulging round the five-way's recess;
// the silver body shows under it and in its corners, its own lower corners rounding off past the
// strip's sides at row 201.
// Calendar, Contacts, Inbox and Home are round satin keys in one straight row either side of the
// wide satin five-way with its chrome pill centre key, which sits lower. Power is on the top
// edge and the scroll wheel, record, Wi-Fi and hold switches on the left side; none are drawn.
constexpr int aximX51vStripHeight=202,aximX51vFaceBottom=155,aximX51vBodyBottom=201;
inline const DeviceControlProfile& aximX51vControls() {
    static const DeviceButton keys[] = {
        {keyIdHard1, {30,54,44,44}, "Calendar", DeviceControlIcon::calendarGrid, 22},
        {keyIdHard2, {110,54,44,44}, "Contacts", DeviceControlIcon::contacts, 22},
        {keyIdHard3, {326,54,44,44}, "Inbox", DeviceControlIcon::inbox, 22},
        {keyIdHard4, {406,54,44,44}, "Home", DeviceControlIcon::home, 22},
        {keyIdUp, {181,49,118,51}, "Up", DeviceControlIcon::up},
        {keyIdDown, {181,100,118,51}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {181,49,59,102}, "Left", DeviceControlIcon::left},
        {keyIdRight, {240,49,59,102}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {213,86,54,28}, "Select", DeviceControlIcon::select},
    };
    static const DeviceControlProfile profile{480,aximX51vStripHeight,keys,std::size(keys),{181,49,118,102},46,{213,86,54,28},
                                              DeviceControlStyle::aximX51v,0.5f,1,0};
    return profile;
}
// The Axim's face and body as the painter takes them, in strip units. side is how far the glass runs past the strip's
// sides and body how far the silver does.
struct AximFace {int side, body, bodyCorner, cornerW, cornerH, faceBottom, bodyBottom, bulge; float mark;};
constexpr AximFace aximX51vFace{0,51,113,75,110,aximX51vFaceBottom,aximX51vBodyBottom,14,21};
// Dell Axim X50 and X51 under their 240x320 LCD, 2 units per pixel. They have the X50v's and X51v's case and keys with
// a 3.5 inch LCD in place of the 3.7 inch one, so beside the LCD everything is 1.057 times bigger and the glass is 14
// units wider than the LCD each side. Checked against straight-on photos of an X51.
constexpr AximFace aximX50Face{14,68,119,79,116,164,200,15,22};
constexpr int aximX50StripHeight=202;
inline const DeviceControlProfile& aximX50Controls() {
    static const DeviceButton keys[] = {
        {keyIdHard1, {18,57,46,46}, "Calendar", DeviceControlIcon::calendarGrid, 23},
        {keyIdHard2, {103,57,46,46}, "Contacts", DeviceControlIcon::contacts, 23},
        {keyIdHard3, {331,57,46,46}, "Inbox", DeviceControlIcon::inbox, 23},
        {keyIdHard4, {416,57,46,46}, "Home", DeviceControlIcon::home, 23},
        {keyIdUp, {177,52,126,54}, "Up", DeviceControlIcon::up},
        {keyIdDown, {177,106,126,54}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {177,52,63,108}, "Left", DeviceControlIcon::left},
        {keyIdRight, {240,52,63,108}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {211,91,58,30}, "Select", DeviceControlIcon::select},
    };
    static const DeviceControlProfile profile{480,aximX50StripHeight,keys,std::size(keys),{177,52,126,108},49,{211,91,58,30},
                                              DeviceControlStyle::aximX50,0.5f,2,0};
    return profile;
}
// HP Jornada 720 and 728 under the 640x240 screen, 1 unit per pixel: the lid's edge and the
// hinge, then the keyboard from a straight-on photo of a 720, its rows evened out of the photo's
// perspective. The real base is about 1.4 times the screen's width; it keeps the screen's width
// here, scaled down with its proportions kept. A row of short keys on top (Esc, eleven hot keys,
// On/off), then five rows: a tall Enter across two, the record key left of Q, arrows in the
// bottom right. The whole strip is the keyboard. Ids are jornada720Key placeholders.
inline const DeviceControlProfile& jornada720Controls(DeviceControlStyle style) {
    constexpr auto kb=DeviceControlSection::keyboard;
    static const DeviceButton keys[] = {
        {jornada720Key(0), {16,36,38,18}, "Esc", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(1), {78,36,40,18}, "Hot key 1", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(2), {123,36,39,18}, "Hot key 2", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(3), {167,36,39,18}, "Hot key 3", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(4), {211,36,39,18}, "Hot key 4", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(5), {255,36,39,18}, "Hot key 5", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(6), {299,36,39,18}, "Hot key 6", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(7), {343,36,39,18}, "Hot key 7", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(8), {387,36,40,18}, "Hot key 8", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(9), {432,36,39,18}, "Hot key 9", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(10), {476,36,39,18}, "Hot key 10", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(11), {520,36,39,18}, "Hot key 11", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(12), {581,36,38,18}, "On/off", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(13), {16,61,41,33}, "1", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(14), {62,61,40,33}, "2", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(15), {107,61,41,33}, "3", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(16), {153,61,40,33}, "4", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(17), {198,61,41,33}, "5", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(18), {244,61,40,33}, "6", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(19), {289,61,41,33}, "7", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(20), {335,61,41,33}, "8", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(21), {381,61,40,33}, "9", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(22), {426,61,41,33}, "0", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(23), {472,61,40,33}, "Minus", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(24), {517,61,41,33}, "Equals", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(25), {563,61,56,33}, "Backspace", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(26), {16,99,20,33}, "Record", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(27), {41,99,44,33}, "Q", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(28), {90,99,44,33}, "W", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(29), {139,99,44,33}, "E", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(30), {188,99,44,33}, "R", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(31), {237,99,44,33}, "T", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(32), {286,99,44,33}, "Y", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(33), {335,99,44,33}, "U", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(34), {384,99,44,33}, "I", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(35), {433,99,44,33}, "O", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(36), {482,99,44,33}, "P", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(37), {531,99,44,33}, "Backslash", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(38), {580,99,39,71}, "Enter", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(39), {16,137,31,33}, "Tab", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(40), {52,137,43,33}, "A", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(41), {100,137,43,33}, "S", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(42), {148,137,43,33}, "D", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(43), {196,137,43,33}, "F", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(44), {244,137,43,33}, "G", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(45), {292,137,43,33}, "H", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(46), {340,137,43,33}, "J", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(47), {388,137,43,33}, "K", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(48), {436,137,43,33}, "L", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(49), {484,137,43,33}, "Semicolon", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(50), {532,137,43,33}, "Apostrophe", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(51), {16,175,52,33}, "Shift", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(52), {73,175,44,33}, "Z", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(53), {122,175,45,33}, "X", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(54), {172,175,44,33}, "C", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(55), {221,175,45,33}, "V", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(56), {271,175,44,33}, "B", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(57), {320,175,44,33}, "N", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(58), {369,175,45,33}, "M", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(59), {419,175,44,33}, "Comma", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(60), {468,175,45,33}, "Full stop", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(61), {518,175,44,33}, "Up", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(62), {567,175,52,33}, "Right shift", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(63), {16,213,50,33}, "Ctrl", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(64), {71,213,43,33}, "Windows", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(65), {119,213,42,33}, "Alt", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(66), {166,213,43,33}, "Fn", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(67), {214,213,167,33}, "Space", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(68), {386,213,42,33}, "Slash", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(69), {433,213,43,33}, "Del", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(70), {481,213,43,33}, "Left", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(71), {529,213,42,33}, "Down", DeviceControlIcon::legend, 0, kb},
        {jornada720Key(72), {576,213,43,33}, "Right", DeviceControlIcon::legend, 0, kb},
    };
    static_assert(std::size(keys)==size_t(jornada720KeyCount));
    static const DeviceControlProfile j720{640,264,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},
                                           DeviceControlStyle::jornada720,0.16f,1,0,264};
    static const DeviceControlProfile j728=[] {
        auto p=j720;
        p.style=DeviceControlStyle::jornada728;
        return p;
    }();
    return style==DeviceControlStyle::jornada728 ? j728 : j720;
}

// The 820 uses the keyboard controller's scan code as its key index.
constexpr KeyId jornada820Key(unsigned scan) { return KeyId(keyIdGeofoxKeyboard + scan); }
constexpr KeyId jornada820PointerLeft = jornada820Key(0x80), jornada820PointerRight = jornada820Key(0x81);
constexpr SDL_Rect jornada820Touchpad{218,305,124,86};
constexpr int jornada820KeyCount = 75;

inline const DeviceControlProfile& jornada820Controls() {
    constexpr auto kb = DeviceControlSection::keyboard;
    static constexpr DeviceButton keys[] = {
        {jornada820Key(0x60), {16,35,45,30}, "Esc", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x01), {73,35,39,30}, "Hot key 1", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x09), {117,35,39,30}, "Hot key 2", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x11), {161,35,39,30}, "Hot key 3", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x19), {205,35,39,30}, "Hot key 4", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x21), {249,35,39,30}, "Hot key 5", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x29), {293,35,39,30}, "Hot key 6", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x31), {337,35,39,30}, "Hot key 7", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x39), {381,35,39,30}, "Hot key 8", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x41), {434,35,39,30}, "Hot key 9", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x49), {478,35,39,30}, "Hot key 10", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x51), {522,35,39,30}, "Hot key 11", DeviceControlIcon::legend, 0, kb},
        {keyIdPower, {574,35,50,30}, "On/off", DeviceControlIcon::legend, 0, kb},

        {jornada820Key(0x02), {16,69,41,40}, "1", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x0a), {61,69,41,40}, "2", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x12), {106,69,41,40}, "3", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x1a), {151,69,41,40}, "4", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x22), {196,69,41,40}, "5", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x2a), {241,69,41,40}, "6", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x32), {286,69,41,40}, "7", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x3a), {331,69,41,40}, "8", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x42), {376,69,41,40}, "9", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x4a), {421,69,41,40}, "0", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x52), {466,69,41,40}, "Minus", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x53), {511,69,41,40}, "Equals", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x54), {556,69,68,40}, "Backspace", DeviceControlIcon::legend, 0, kb},

        {jornada820Key(0x03), {43,113,41,40}, "Q", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x0b), {88,113,41,40}, "W", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x13), {133,113,41,40}, "E", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x1b), {178,113,41,40}, "R", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x23), {223,113,41,40}, "T", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x2b), {268,113,41,40}, "Y", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x33), {313,113,41,40}, "U", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x3b), {358,113,41,40}, "I", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x43), {403,113,41,40}, "O", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x4b), {448,113,41,40}, "P", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x4c), {493,113,41,40}, "Left bracket", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x4d), {538,113,41,40}, "Right bracket", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x55), {583,113,41,40}, "Backslash", DeviceControlIcon::legend, 0, kb},

        {jornada820Key(0x06), {16,157,34,40}, "Tab", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x04), {55,157,41,40}, "A", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x0c), {100,157,41,40}, "S", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x14), {145,157,41,40}, "D", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x1c), {190,157,41,40}, "F", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x24), {235,157,41,40}, "G", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x2c), {280,157,41,40}, "H", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x34), {325,157,41,40}, "J", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x3c), {370,157,41,40}, "K", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x44), {415,157,41,40}, "L", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x3d), {460,157,41,40}, "Semicolon", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x45), {505,157,41,40}, "Apostrophe", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x4e), {550,157,74,40}, "Enter", DeviceControlIcon::legend, 0, kb},

        {jornada820Key(0x0e), {16,201,54,40}, "Left shift", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x05), {74,201,42,40}, "Z", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x0d), {120,201,42,40}, "X", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x15), {166,201,42,40}, "C", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x1d), {212,201,42,40}, "V", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x25), {258,201,42,40}, "B", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x2d), {304,201,42,40}, "N", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x35), {350,201,42,40}, "M", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x36), {396,201,42,40}, "Comma", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x3e), {442,201,42,40}, "Full stop", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x46), {488,201,42,40}, "Slash", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x56), {534,201,90,40}, "Right shift", DeviceControlIcon::legend, 0, kb},

        {jornada820Key(0x68), {16,245,54,40}, "Ctrl", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x18), {74,245,43,40}, "Windows", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x17), {121,245,43,40}, "Alt", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x1f), {168,245,42,40}, "Grave", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x28), {214,245,175,40}, "Space", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x30), {393,245,44,40}, "Fn", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x38), {441,245,44,40}, "Delete", DeviceControlIcon::legend, 0, kb},

        {jornada820Key(0x47), {535,245,42,31}, "Up", DeviceControlIcon::legend, 0, kb},

        {jornada820Key(0x4f), {490,280,42,31}, "Left", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x48), {535,280,42,31}, "Down", DeviceControlIcon::legend, 0, kb},
        {jornada820Key(0x50), {580,280,42,31}, "Right", DeviceControlIcon::legend, 0, kb},

        {jornada820PointerLeft, {204,395,73,23}, "Left touchpad button", DeviceControlIcon::legend, 5, kb},
        {jornada820PointerRight, {282,395,73,23}, "Right touchpad button", DeviceControlIcon::legend, 5, kb},
    };
    static_assert(std::size(keys) == jornada820KeyCount + 2);
    static const DeviceControlProfile profile{640,426,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},
                                              DeviceControlStyle::jornada820,0.13f,1,0,426};
    return profile;
}
// NEC MobilePro 900 and 900c under the 640x240 screen, 1 unit per pixel: the lid's edge and the
// hinge with its silver barrel, then the 78-key keyboard from the user's guide's straight-on
// figure: a row of short keys (Esc, grave, ten application keys, brightness up and down, Del,
// Power), then five rows. The real base is about 1.3 times the screen's width; it keeps the
// screen's width here with its proportions kept. The whole strip is the keyboard. Ids are
// mobilePro900Key placeholders. The MobilePro 790, 700 and 750c have the same keyboard in their
// own colours.
inline const DeviceControlProfile& mobilePro900Controls(DeviceControlStyle style=DeviceControlStyle::mobilePro900) {
    constexpr auto kb=DeviceControlSection::keyboard;
    static const DeviceButton keys[] = {
        {mobilePro900Key(0), {12,33,35,22}, "Esc", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(1), {48,33,37,22}, "Grave", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(2), {86,33,35,22}, "App key 1", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(3), {122,33,35,22}, "App key 2", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(4), {158,33,35,22}, "App key 3", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(5), {194,33,36,22}, "App key 4", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(6), {231,33,35,22}, "App key 5", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(7), {267,33,35,22}, "App key 6", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(8), {303,33,35,22}, "App key 7", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(9), {339,33,37,22}, "App key 8", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(10), {377,33,38,22}, "App key 9", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(11), {416,33,38,22}, "App key 10", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(12), {455,33,40,22}, "Brightness up", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(13), {496,33,38,22}, "Brightness down", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(14), {535,33,37,22}, "Del", DeviceControlIcon::legend, 0, kb},
        {keyIdPower, {573,33,54,22}, "Power", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(16), {12,56,49,36}, "1", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(17), {62,56,42,36}, "2", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(18), {105,56,43,36}, "3", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(19), {149,56,43,36}, "4", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(20), {193,56,43,36}, "5", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(21), {237,56,43,36}, "6", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(22), {281,56,44,36}, "7", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(23), {326,56,45,36}, "8", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(24), {372,56,44,36}, "9", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(25), {417,56,46,36}, "0", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(26), {464,56,43,36}, "Minus", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(27), {508,56,42,36}, "Equals", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(28), {551,56,76,36}, "Backspace", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(29), {12,93,31,36}, "Tab", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(30), {44,93,39,36}, "Q", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(31), {84,93,41,36}, "W", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(32), {126,93,43,36}, "E", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(33), {170,93,44,36}, "R", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(34), {215,93,44,36}, "T", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(35), {260,93,44,36}, "Y", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(36), {305,93,44,36}, "U", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(37), {350,93,45,36}, "I", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(38), {396,93,45,36}, "O", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(39), {442,93,47,36}, "P", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(40), {490,93,42,36}, "Left bracket", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(41), {533,93,43,36}, "Right bracket", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(42), {577,93,50,36}, "Backslash", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(43), {12,130,37,36}, "Caps lock", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(44), {50,130,43,36}, "A", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(45), {94,130,42,36}, "S", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(46), {137,130,44,36}, "D", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(47), {182,130,43,36}, "F", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(48), {226,130,44,36}, "G", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(49), {271,130,45,36}, "H", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(50), {317,130,44,36}, "J", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(51), {362,130,46,36}, "K", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(52), {409,130,46,36}, "L", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(53), {456,130,43,36}, "Semicolon", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(54), {500,130,43,36}, "Apostrophe", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(55), {544,130,83,36}, "Enter", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(56), {12,167,58,36}, "Shift", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(57), {71,167,43,36}, "Z", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(58), {115,167,43,36}, "X", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(59), {159,167,44,36}, "C", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(60), {204,167,44,36}, "V", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(61), {249,167,44,36}, "B", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(62), {294,167,45,36}, "N", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(63), {340,167,45,36}, "M", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(64), {386,167,47,36}, "Comma", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(65), {434,167,47,36}, "Full stop", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(66), {482,167,43,36}, "Slash", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(67), {526,167,101,36}, "Right shift", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(68), {12,204,38,36}, "Ctrl", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(69), {51,204,41,36}, "Windows", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(70), {93,204,44,36}, "Alt", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(71), {138,204,43,36}, "Fn", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(72), {182,204,203,36}, "Space", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(73), {386,204,48,36}, "Right alt", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(74), {435,204,47,36}, "Left", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(75), {483,204,49,36}, "Up", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(76), {533,204,49,36}, "Down", DeviceControlIcon::legend, 0, kb},
        {mobilePro900Key(77), {583,204,44,36}, "Right", DeviceControlIcon::legend, 0, kb},
    };
    static_assert(std::size(keys)==size_t(mobilePro900KeyCount));
    static const DeviceControlProfile profile{640,258,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},
                                              DeviceControlStyle::mobilePro900,0.16f,1,0,258};
    static const DeviceControlProfile mp790=[] {
        auto p=profile;
        p.style=DeviceControlStyle::mobilePro790;
        return p;
    }();
    static const DeviceControlProfile mp750=[] {
        auto p=profile;
        p.style=DeviceControlStyle::mobilePro750;
        return p;
    }();
    static const DeviceControlProfile mp700=[] {
        auto p=profile;
        p.style=DeviceControlStyle::mobilePro700;
        return p;
    }();
    return style==DeviceControlStyle::mobilePro790 ? mp790 : style==DeviceControlStyle::mobilePro750 ? mp750
         : style==DeviceControlStyle::mobilePro700 ? mp700 : profile;
}
// Nokia Communicators. Each has two views that the device's open and closed state switch between:
// open is the inner landscape screen with the keyboard under it (the real base scaled to the
// strip's width, proportions kept) and the command keys in lid columns beside the screen; closed
// is the portrait cover screen with the phone's front beside it in lid columns and the keypad
// under it. Both keyboards hide like a flip. deviceClosedArt gives the closed view's art.
// Nokia 9000 and 9000i. Open: the 640x200 screen at 1 unit per pixel with two scroll keys in a
// column left of it and four command keys right of it, and the keyboard under it (see the table).
// Closed: the 50x38 cover at 3 units per pixel and the front's
// soft keys, scroll rocker, C, ABC, Call and End over the 4x3 keypad.
inline const DeviceControlProfile& nokia9000Controls(bool closed) {
    constexpr auto kb=DeviceControlSection::keyboard;
    constexpr auto lid=DeviceControlSection::lid;
    static const DeviceButton keys[] = {
        {communicatorKey(0), {24,20,59,22}, "Esc", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(1), {96,20,72,25}, "Tel", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(2), {176,20,67,25}, "Fax", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(3), {254,20,64,25}, "SMS", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(4), {332,20,66,25}, "Internet", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(5), {420,20,66,25}, "Contacts", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(6), {500,20,64,25}, "Notes", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(7), {576,20,67,25}, "Calendar", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(8), {656,20,64,25}, "System", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(9), {734,20,64,25}, "Extras", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(10), {830,20,56,22}, "Help", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(11), {24,58,62,27}, "1", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(12), {96,58,64,27}, "2", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(13), {174,58,64,27}, "3", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(14), {248,58,62,27}, "4", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(15), {320,58,64,27}, "5", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(16), {398,58,64,27}, "6", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(17), {472,58,64,27}, "7", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(18), {566,58,64,27}, "8", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(19), {638,58,59,27}, "9", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(20), {704,58,61,27}, "0", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(21), {774,58,59,27}, "Equals", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(22), {840,58,61,27}, "Backspace", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(23), {8,99,61,27}, "Tab", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(24), {86,99,64,27}, "Q", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(25), {160,99,64,27}, "W", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(26), {236,99,64,27}, "E", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(27), {310,99,64,27}, "R", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(28), {384,99,61,27}, "T", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(29), {460,99,61,27}, "Y", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(30), {536,99,62,27}, "U", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(31), {610,99,62,27}, "I", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(32), {686,99,64,27}, "O", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(33), {760,99,61,27}, "P", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(34), {836,97,66,62}, "Enter", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(35), {14,139,64,27}, "Caps", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(36), {88,139,61,27}, "A", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(37), {164,139,61,27}, "S", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(38), {238,139,64,27}, "D", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(39), {312,139,61,27}, "F", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(40), {400,139,64,27}, "G", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(41), {478,139,64,27}, "H", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(42), {552,139,64,27}, "J", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(43), {630,139,64,27}, "K", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(44), {704,139,61,27}, "L", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(45), {16,179,64,27}, "Shift", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(46), {92,179,61,27}, "Z", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(47), {168,179,62,27}, "X", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(48), {240,179,61,27}, "C", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(49), {312,179,64,27}, "V", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(50), {400,179,64,27}, "B", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(51), {476,179,64,27}, "N", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(52), {552,179,64,27}, "M", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(53), {638,179,59,27}, "Minus", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(54), {36,220,61,27}, "Ctrl", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(55), {112,220,61,27}, "Chr", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(56), {188,220,61,27}, "Slash", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(57), {296,220,169,27}, "Space", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(58), {496,220,62,27}, "Comma", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(59), {572,220,61,27}, "Full stop", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(60), {646,220,59,27}, "Colon", DeviceControlIcon::legend, 9, kb},
        {communicatorKey(61), {784,163,64,28}, "Up", DeviceControlIcon::legend, 8, kb},
        {communicatorKey(62), {744,183,38,48}, "Left", DeviceControlIcon::legend, 8, kb},
        {communicatorKey(63), {850,183,38,48}, "Right", DeviceControlIcon::legend, 8, kb},
        {communicatorKey(64), {784,223,64,28}, "Down", DeviceControlIcon::legend, 8, kb},
        {communicatorKey(65), {37,58,61,52}, "Scroll up", DeviceControlIcon::legend, 8, lid},
        {communicatorKey(66), {37,116,61,50}, "Scroll down", DeviceControlIcon::legend, 8, lid},
        {communicatorKey(67), {808,30,68,30}, "Command key 1", DeviceControlIcon::legend, 15, lid},
        {communicatorKey(68), {808,76,68,30}, "Command key 2", DeviceControlIcon::legend, 15, lid},
        {communicatorKey(69), {808,120,68,30}, "Command key 3", DeviceControlIcon::legend, 15, lid},
        {communicatorKey(70), {808,166,68,30}, "Command key 4", DeviceControlIcon::legend, 15, lid},
    };
    static const DeviceButton phone[] = {
        {communicatorPhoneKey(0), {11,57,55,20}, "Left soft key", DeviceControlIcon::legend, 8, kb},
        {communicatorPhoneKey(1), {82,57,69,28}, "Up", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(2), {166,57,55,20}, "Right soft key", DeviceControlIcon::legend, 8, kb},
        {communicatorPhoneKey(3), {32,97,30,28}, "C", DeviceControlIcon::legend, 14, kb},
        {communicatorPhoneKey(4), {82,89,69,28}, "Down", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(5), {170,97,30,28}, "ABC", DeviceControlIcon::legend, 14, kb},
        {communicatorPhoneKey(6), {37,140,70,30}, "Call", DeviceControlIcon::legend, 14, kb},
        {communicatorPhoneKey(7), {125,140,70,30}, "End", DeviceControlIcon::legend, 14, kb},
        {communicatorPhoneKey(8), {8,193,62,27}, "1", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(9), {85,193,62,27}, "2", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(10), {162,193,62,27}, "3", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(11), {8,235,62,27}, "4", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(12), {85,235,62,27}, "5", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(13), {162,235,62,27}, "6", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(14), {8,280,62,27}, "7", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(15), {85,280,62,27}, "8", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(16), {162,280,62,27}, "9", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(17), {8,323,62,27}, "*", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(18), {85,323,62,27}, "0", DeviceControlIcon::legend, 6, kb},
        {communicatorPhoneKey(19), {162,323,62,27}, "#", DeviceControlIcon::legend, 6, kb},
    };
    static const DeviceControlProfile open=[] {
        DeviceControlProfile p{910,256,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::nokia9000,0.3f,1,0,256};
        p.lidLeft=135;p.lidRight=135;
        return p;
    }();
    static const DeviceControlProfile shut=[] {
        DeviceControlProfile p{232,372,phone,std::size(phone),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::nokia9000Closed,0.3f,3,0,372};
        p.lidLeft=42;p.lidRight=42;
        return p;
    }();
    return closed ? shut : open;
}
// Nokia 9300 and 9300i (one body, the 9300 silver all over, the 9300i on a charcoal base with black
// keys). Open: the 640x200 screen at 1 unit per pixel with four square command keys in a column
// right of it; the keyboard a flat grid of keys from a straight photo of a 9300i: eight application
// keys, five rows, Enter over two, arrow keys round Down and the round joystick at the right.
inline const DeviceControlProfile& nokia9300Controls(DeviceControlStyle style) {
    constexpr auto kb=DeviceControlSection::keyboard;
    constexpr auto lid=DeviceControlSection::lid;
    static const DeviceButton keys[] = {
        {nokiaS80OpenKey(0), {12,22,87,21}, "Desk", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(1), {101,22,87,21}, "Telephone", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(2), {190,22,87,21}, "Messaging", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(3), {279,22,87,21}, "Web", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(4), {367,22,87,21}, "Contacts", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(5), {456,22,87,21}, "Documents", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(6), {545,22,87,21}, "Calendar", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(7), {634,22,87,21}, "My own", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(8), {12,46,60,41}, "Esc", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(9), {74,46,60,41}, "1", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(10), {136,46,60,41}, "2", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(11), {197,46,60,41}, "3", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(12), {259,46,60,41}, "4", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(13), {321,46,60,41}, "5", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(14), {383,46,60,41}, "6", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(15), {445,46,60,41}, "7", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(16), {506,46,60,41}, "8", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(17), {568,46,60,41}, "9", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(18), {630,46,60,41}, "0", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(19), {692,46,60,41}, "Plus", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(20), {754,46,60,41}, "Backspace", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(21), {12,89,60,41}, "Tab", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(22), {74,89,60,41}, "Q", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(23), {136,89,60,41}, "W", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(24), {197,89,60,41}, "E", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(25), {259,89,60,41}, "R", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(26), {321,89,60,41}, "T", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(27), {383,89,60,41}, "Y", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(28), {445,89,60,41}, "U", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(29), {506,89,60,41}, "I", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(30), {568,89,60,41}, "O", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(31), {630,89,60,41}, "P", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(32), {692,89,60,41}, "At", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(33), {754,89,60,84}, "Enter", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(34), {12,132,60,41}, "Caps", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(35), {74,132,60,41}, "A", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(36), {136,132,60,41}, "S", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(37), {197,132,60,41}, "D", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(38), {259,132,60,41}, "F", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(39), {321,132,60,41}, "G", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(40), {383,132,60,41}, "H", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(41), {445,132,60,41}, "J", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(42), {506,132,60,41}, "K", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(43), {568,132,60,41}, "L", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(44), {630,132,60,41}, "Apostrophe", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(45), {692,132,60,41}, "Semicolon", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(46), {12,175,60,41}, "Shift", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(47), {74,175,60,41}, "Z", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(48), {136,175,60,41}, "X", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(49), {197,175,60,41}, "C", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(50), {259,175,60,41}, "V", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(51), {321,175,60,41}, "B", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(52), {383,175,60,41}, "N", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(53), {445,175,60,41}, "M", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(54), {506,175,60,41}, "Up", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(55), {568,175,60,41}, "Minus", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(56), {630,175,60,41}, "Right shift", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(57), {12,218,60,41}, "Ctrl", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(58), {74,218,60,41}, "Chr", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(59), {136,218,60,41}, "Comma", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(60), {197,218,60,41}, "Full stop", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(61), {259,218,183,41}, "Space", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(62), {445,218,60,41}, "Left", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(63), {506,218,60,41}, "Down", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(64), {568,218,60,41}, "Right", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(65), {630,218,60,41}, "Menu", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(66), {743,188,19,19}, "Stick up", DeviceControlIcon::legend, 28.5, kb,{724,188,57,57}},
        {nokiaS80OpenKey(67), {724,207,19,19}, "Stick left", DeviceControlIcon::legend, 28.5, kb,{724,188,57,57}},
        {nokiaS80OpenKey(68), {743,207,19,19}, "Stick select", DeviceControlIcon::legend, 28.5, kb,{724,188,57,57}},
        {nokiaS80OpenKey(69), {762,207,19,19}, "Stick right", DeviceControlIcon::legend, 28.5, kb,{724,188,57,57}},
        {nokiaS80OpenKey(70), {743,226,19,19}, "Stick down", DeviceControlIcon::legend, 28.5, kb,{724,188,57,57}},
        {nokiaS80OpenKey(71), {756,2,46,48}, "Command key 1", DeviceControlIcon::legend, 3, lid},
        {nokiaS80OpenKey(72), {756,52,46,48}, "Command key 2", DeviceControlIcon::legend, 3, lid},
        {nokiaS80OpenKey(73), {756,101,46,48}, "Command key 3", DeviceControlIcon::legend, 3, lid},
        {nokiaS80OpenKey(74), {756,150,46,48}, "Command key 4", DeviceControlIcon::legend, 3, lid},
    };
    auto open=[](DeviceControlStyle s) {
        DeviceControlProfile p{826,264,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},s,0.2f,1,0,264};
        p.lidLeft=93;p.lidRight=93;
        return p;
    };
    static const DeviceControlProfile n9300=open(DeviceControlStyle::nokia9300),n9300i=open(DeviceControlStyle::nokia9300i);
    return style==DeviceControlStyle::nokia9300i ? n9300i : n9300;
}
// Nokia 9500. Open: the 640x200 screen at 1 unit per pixel with four square command keys in a
// column right of it; the keyboard a flat black grid from a straight photo: eight application keys,
// five rows, Enter over two, arrow keys round Down and the joystick in the grid's lower right.
inline const DeviceControlProfile& nokia9500Controls() {
    constexpr auto kb=DeviceControlSection::keyboard;
    constexpr auto lid=DeviceControlSection::lid;
    static const DeviceButton keys[] = {
        {nokiaS80OpenKey(0), {50,22,88,21}, "Desk", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(1), {141,22,88,21}, "Telephone", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(2), {231,22,88,21}, "Messaging", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(3), {321,22,88,21}, "Web", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(4), {412,22,88,21}, "Contacts", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(5), {503,22,88,21}, "Documents", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(6), {593,22,88,21}, "Calendar", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(7), {683,22,88,21}, "My own", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(8), {36,46,55,40}, "Esc", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(9), {93,46,55,40}, "1", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(10), {150,46,55,40}, "2", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(11), {206,46,55,40}, "3", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(12), {263,46,55,40}, "4", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(13), {320,46,55,40}, "5", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(14), {377,46,55,40}, "6", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(15), {433,46,55,40}, "7", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(16), {490,46,55,40}, "8", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(17), {547,46,55,40}, "9", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(18), {604,46,55,40}, "0", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(19), {660,46,55,40}, "Plus", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(20), {717,46,55,40}, "Backspace", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(21), {36,88,55,40}, "Tab", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(22), {93,88,55,40}, "Q", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(23), {150,88,55,40}, "W", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(24), {206,88,55,40}, "E", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(25), {263,88,55,40}, "R", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(26), {320,88,55,40}, "T", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(27), {377,88,55,40}, "Y", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(28), {433,88,55,40}, "U", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(29), {490,88,55,40}, "I", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(30), {547,88,55,40}, "O", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(31), {604,88,55,40}, "P", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(32), {660,88,55,40}, "Hash", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(33), {717,88,55,82}, "Enter", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(34), {36,130,55,40}, "Caps", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(35), {93,130,55,40}, "A", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(36), {150,130,55,40}, "S", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(37), {206,130,55,40}, "D", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(38), {263,130,55,40}, "F", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(39), {320,130,55,40}, "G", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(40), {377,130,55,40}, "H", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(41), {433,130,55,40}, "J", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(42), {490,130,55,40}, "K", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(43), {547,130,55,40}, "L", DeviceControlIcon::legend, 2, kb},
        {nokiaS80Key(HelenKeys::semicolon), {604,130,55,40}, "Semicolon", DeviceControlIcon::legend, 2, kb},
        {nokiaS80Key(HelenKeys::apostrophe), {660,130,55,40}, "At", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(46), {36,172,55,40}, "Shift", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(47), {93,172,55,40}, "Z", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(48), {150,172,55,40}, "X", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(49), {206,172,55,40}, "C", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(50), {263,172,55,40}, "V", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(51), {320,172,55,40}, "B", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(52), {377,172,55,40}, "N", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(53), {433,172,55,40}, "M", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(54), {490,172,55,40}, "Up", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(55), {547,172,55,40}, "Slash", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(56), {717,172,55,40}, "Right shift", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(57), {36,214,55,40}, "Ctrl", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(58), {93,214,55,40}, "Chr", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(59), {150,214,55,40}, "Comma", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(60), {206,214,55,40}, "Full stop", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(61), {263,214,168,40}, "Space", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(62), {433,214,55,40}, "Left", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(63), {490,214,55,40}, "Down", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(64), {547,214,55,40}, "Right", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(65), {717,214,55,40}, "Menu", DeviceControlIcon::legend, 2, kb},
        {nokiaS80OpenKey(66), {649,184,19,19}, "Stick up", DeviceControlIcon::legend, 29, kb,{630,184,58,58}},
        {nokiaS80OpenKey(67), {630,203,19,19}, "Stick left", DeviceControlIcon::legend, 29, kb,{630,184,58,58}},
        {nokiaS80OpenKey(68), {649,203,19,19}, "Stick select", DeviceControlIcon::legend, 29, kb,{630,184,58,58}},
        {nokiaS80OpenKey(69), {669,203,19,19}, "Stick right", DeviceControlIcon::legend, 29, kb,{630,184,58,58}},
        {nokiaS80OpenKey(70), {649,223,19,19}, "Stick down", DeviceControlIcon::legend, 29, kb,{630,184,58,58}},
        {nokiaS80OpenKey(71), {731,3,70,41}, "Command key 1", DeviceControlIcon::legend, 3, lid},
        {nokiaS80OpenKey(72), {731,46,70,41}, "Command key 2", DeviceControlIcon::legend, 3, lid},
        {nokiaS80OpenKey(73), {731,89,70,41}, "Command key 3", DeviceControlIcon::legend, 3, lid},
        {nokiaS80OpenKey(74), {731,132,70,41}, "Command key 4", DeviceControlIcon::legend, 3, lid},
    };
    static const DeviceControlProfile open=[] {
        DeviceControlProfile p{808,260,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::nokia9500,0.2f,1,0,260};
        p.lidLeft=84;p.lidRight=84;
        return p;
    }();
    return open;
}
// Nokia E90. Open: the 800x352 inner screen at 1 unit per pixel with Call and End in a column left
// of it and the two soft keys right of it; the keyboard from a straight photo: eight application
// keys, five rows of flat keys with the five-way over the top two rows' right end, Backspace and
// Enter on the right.
inline const DeviceControlProfile& nokiaE90Controls() {
    constexpr auto kb=DeviceControlSection::keyboard;
    constexpr auto lid=DeviceControlSection::lid;
    static const DeviceButton keys[] = {
        {communicatorKey(0), {90,20,107,42}, "Desk", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(1), {202,20,107,42}, "Contacts", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(2), {312,20,107,42}, "Messaging", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(3), {424,20,107,42}, "Web", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(4), {534,20,107,42}, "Notes", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(5), {644,20,107,42}, "Calendar", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(6), {756,20,107,42}, "My own", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(7), {866,20,107,42}, "Applications", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(8), {10,70,117,66}, "Light", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(9), {132,70,68,66}, "1", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(10), {206,70,68,66}, "2", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(11), {278,70,68,66}, "3", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(12), {350,70,68,66}, "4", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(13), {424,70,68,66}, "5", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(14), {496,70,68,66}, "6", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(15), {568,70,68,66}, "7", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(16), {642,70,68,66}, "8", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(17), {714,70,68,66}, "9", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(18), {786,70,68,66}, "0", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(19), {10,139,117,66}, "Home", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(20), {132,139,68,66}, "Q", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(21), {206,139,68,66}, "W", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(22), {278,139,68,66}, "E", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(23), {350,139,68,66}, "R", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(24), {424,139,68,66}, "T", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(25), {496,139,68,66}, "Y", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(26), {568,139,68,66}, "U", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(27), {642,139,68,66}, "I", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(28), {714,139,68,66}, "O", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(29), {786,139,68,66}, "P", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(30), {10,208,117,66}, "Tab", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(31), {132,208,68,66}, "A", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(32), {206,208,68,66}, "S", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(33), {278,208,68,66}, "D", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(34), {350,208,68,66}, "F", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(35), {424,208,68,66}, "G", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(36), {496,208,68,66}, "H", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(37), {568,208,68,66}, "J", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(38), {642,208,68,66}, "K", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(39), {714,208,68,66}, "L", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(40), {786,208,68,66}, "Semicolon", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(41), {860,208,66,66}, "Apostrophe", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(42), {930,208,122,66}, "Backspace", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(43), {10,277,117,66}, "Shift", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(44), {132,277,68,66}, "Z", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(45), {206,277,68,66}, "X", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(46), {278,277,68,66}, "C", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(47), {350,277,68,66}, "V", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(48), {424,277,68,66}, "B", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(49), {496,277,68,66}, "N", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(50), {568,277,68,66}, "M", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(51), {642,277,68,66}, "Comma", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(52), {714,277,68,66}, "Full stop", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(53), {786,277,68,66}, "Slash", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(54), {860,277,66,66}, "Right shift", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(55), {930,277,122,135}, "Enter", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(56), {10,346,117,66}, "Ctrl", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(57), {132,346,68,66}, "Chr", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(58), {206,346,68,66}, "Backslash", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(59), {278,346,68,66}, "Bracket", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(60), {350,346,286,66}, "Space", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(61), {642,346,68,66}, "Minus", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(62), {714,346,68,66}, "Plus", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(63), {786,346,68,66}, "Hash", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(64), {860,346,66,66}, "Right Chr", DeviceControlIcon::legend, 3, kb},
        {communicatorKey(65), {932,78,46,30}, "Navi up", DeviceControlIcon::legend, 26, kb,{902,78,106,112}},
        {communicatorKey(66), {902,78,30,112}, "Navi left", DeviceControlIcon::legend, 26, kb,{902,78,106,112}},
        {communicatorKey(67), {932,108,46,52}, "Navi select", DeviceControlIcon::legend, 26, kb,{902,78,106,112}},
        {communicatorKey(68), {978,78,30,112}, "Navi right", DeviceControlIcon::legend, 26, kb,{902,78,106,112}},
        {communicatorKey(69), {932,160,46,30}, "Navi down", DeviceControlIcon::legend, 26, kb,{902,78,106,112}},
        {communicatorKey(70), {38,78,54,104}, "Call", DeviceControlIcon::legend, 6, lid},
        {communicatorKey(71), {38,184,54,104}, "End", DeviceControlIcon::legend, 6, lid},
        {communicatorKey(72), {970,78,54,104}, "Left soft key", DeviceControlIcon::legend, 6, lid},
        {communicatorKey(73), {970,184,54,104}, "Right soft key", DeviceControlIcon::legend, 6, lid},
    };
    static const DeviceControlProfile open=[] {
        DeviceControlProfile p{1062,416,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::nokiaE90,0.2f,1,0,416};
        p.lidLeft=131;p.lidRight=131;
        return p;
    }();
    return open;
}
// Nokia 9210 and 9210i (one body). Open: the 640x200 inner screen, 1 unit per pixel, with the four
// command keys in a 110-unit column right of it; the keyboard from a front photo of a 9210, its
// camera lean taken out: eight small application keys, then five rows on one 60-unit column grid
// (no stagger once the lean is out), Enter over two rows, the arrow rocker two columns wide bottom
// right and Menu a key after a gap beside the space bar. Closed: the 84x48 cover screen at 2 units
// per pixel, the soft keys, scroll rocker, Call and End in a
// cluster under it, voice and power keys either side, then the 4x3 keypad of long oval keys.
inline const DeviceControlProfile& nokia9210Controls(bool closed) {
    constexpr auto kb=DeviceControlSection::keyboard;
    constexpr auto lid=DeviceControlSection::lid;
    static const DeviceButton keys[] = {
        {communicatorKey(0), {76,20,59,15}, "Desk", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(1), {147,20,59,15}, "Tel", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(2), {214,20,65,15}, "Messaging", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(3), {285,20,64,15}, "Internet", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(4), {377,20,64,15}, "Contacts", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(5), {447,20,67,15}, "Calendar", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(6), {520,20,65,15}, "Office", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(7), {679,20,53,15}, "Extras", DeviceControlIcon::legend, 7, kb},
        {communicatorKey(8), {27,40,54,33}, "Esc", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(9), {87,40,54,33}, "1", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(10), {147,40,54,33}, "2", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(11), {207,40,54,33}, "3", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(12), {267,40,54,33}, "4", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(13), {327,40,54,33}, "5", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(14), {387,40,54,33}, "6", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(15), {447,40,54,33}, "7", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(16), {507,40,54,33}, "8", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(17), {567,40,54,33}, "9", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(18), {627,40,54,33}, "0", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(19), {687,40,54,33}, "Backspace", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(20), {27,81,54,33}, "Tab", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(21), {87,81,54,33}, "Q", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(22), {147,81,54,33}, "W", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(23), {207,81,54,33}, "E", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(24), {267,81,54,33}, "R", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(25), {327,81,54,33}, "T", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(26), {387,81,54,33}, "Y", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(27), {447,81,54,33}, "U", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(28), {507,81,54,33}, "I", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(29), {567,81,54,33}, "O", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(30), {627,81,54,33}, "P", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(31), {687,81,54,74}, "Enter", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(32), {27,122,54,33}, "Caps", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(33), {87,122,54,33}, "A", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(34), {147,122,54,33}, "S", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(35), {207,122,54,33}, "D", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(36), {267,122,54,33}, "F", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(37), {327,122,54,33}, "G", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(38), {387,122,54,33}, "H", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(39), {447,122,54,33}, "J", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(40), {507,122,54,33}, "K", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(41), {567,122,54,33}, "L", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(42), {627,122,54,33}, "Colon", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(43), {27,163,54,33}, "Shift", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(44), {87,163,54,33}, "Z", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(45), {147,163,54,33}, "X", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(46), {207,163,54,33}, "C", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(47), {267,163,54,33}, "V", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(48), {327,163,54,33}, "B", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(49), {387,163,54,33}, "N", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(50), {447,163,54,33}, "M", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(51), {507,163,54,33}, "Comma", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(52), {567,163,54,33}, "Full stop", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(53), {27,204,54,33}, "Ctrl", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(54), {87,204,54,33}, "Chr", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(55), {147,204,54,33}, "Help", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(56), {207,204,54,33}, "Slash", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(57), {267,204,54,33}, "Plus", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(58), {327,204,191,33}, "Space", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(59), {538,204,54,33}, "Menu", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(60), {663,163,42,24}, "Up", DeviceControlIcon::legend, 22, kb,{627,163,114,74}},
        {communicatorKey(61), {627,187,36,26}, "Left", DeviceControlIcon::legend, 22, kb,{627,163,114,74}},
        {communicatorKey(62), {705,187,36,26}, "Right", DeviceControlIcon::legend, 22, kb,{627,163,114,74}},
        {communicatorKey(63), {663,213,42,24}, "Down", DeviceControlIcon::legend, 22, kb,{627,163,114,74}},
        {communicatorKey(64), {710,2,52,47}, "Command key 1", DeviceControlIcon::legend, 3, lid},
        {communicatorKey(65), {710,51,52,47}, "Command key 2", DeviceControlIcon::legend, 3, lid},
        {communicatorKey(66), {710,100,52,47}, "Command key 3", DeviceControlIcon::legend, 3, lid},
        {communicatorKey(67), {710,149,52,47}, "Command key 4", DeviceControlIcon::legend, 3, lid},
    };
    static const DeviceButton phone[] = {
        {communicatorPhoneKey(0), {16,18,66,26}, "Left soft key", DeviceControlIcon::legend, 7, kb},
        {communicatorPhoneKey(1), {84,18,84,24}, "Up", DeviceControlIcon::legend, 9, kb},
        {communicatorPhoneKey(2), {170,18,66,26}, "Right soft key", DeviceControlIcon::legend, 7, kb},
        {communicatorPhoneKey(3), {28,50,70,54}, "Call", DeviceControlIcon::legend, 9, kb},
        {communicatorPhoneKey(4), {100,44,52,56}, "Down", DeviceControlIcon::legend, 9, kb},
        {communicatorPhoneKey(5), {154,50,70,54}, "End", DeviceControlIcon::legend, 9, kb},
        {communicatorPhoneKey(6), {20,112,36,30}, "Voice", DeviceControlIcon::legend, 16, kb},
        {keyIdPower, {196,112,36,30}, "Power", DeviceControlIcon::legend, 16, kb},
        {communicatorPhoneKey(8), {21,160,64,30}, "1", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(9), {94,160,64,30}, "2", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(10), {167,160,64,30}, "3", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(11), {21,198,64,30}, "4", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(12), {94,198,64,30}, "5", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(13), {167,198,64,30}, "6", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(14), {21,236,64,30}, "7", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(15), {94,236,64,30}, "8", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(16), {167,236,64,30}, "9", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(17), {21,274,64,30}, "*", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(18), {94,274,64,30}, "0", DeviceControlIcon::legend, 15, kb},
        {communicatorPhoneKey(19), {167,274,64,30}, "#", DeviceControlIcon::legend, 15, kb},
    };
    static const DeviceControlProfile open=[] {
        DeviceControlProfile p{768,248,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::nokia9210,0.45f,1,0,248};
        p.lidLeft=64;p.lidRight=64;
        return p;
    }();
    static const DeviceControlProfile shut=[] {
        DeviceControlProfile p{252,316,phone,std::size(phone),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::nokia9210Closed,0.45f,2,0,316};
        p.lidLeft=42;p.lidRight=42;
        return p;
    }();
    (void)lid;
    return closed ? shut : open;
}
// Nokia 9110 and 9110i (one body). Open: the 640x200 screen at 1 unit per pixel between a left
// column with Menu, zoom and light keys and a right column with the four command keys; the keyboard
// from a straight front photo of a 9110: Tel and seven application keys over five rows of lozenge
// keys, four arrow keys at the lower right. Closed: the 9210's front and keypad in charcoal.
inline const DeviceControlProfile& nokia9110Controls(bool closed) {
    constexpr auto kb=DeviceControlSection::keyboard;
    constexpr auto lid=DeviceControlSection::lid;
    static const DeviceButton keys[] = {
        {communicatorKey(0), {16,19,46,24}, "Tel", DeviceControlIcon::legend, 8, kb},
        {communicatorKey(1), {92,19,74,24}, "Fax", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(2), {185,19,72,24}, "SMS", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(3), {274,19,74,24}, "Internet", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(4), {412,19,75,24}, "Contacts", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(5), {504,19,69,24}, "Notes", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(6), {592,19,74,24}, "Calendar", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(7), {682,19,72,24}, "System", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(8), {795,19,42,24}, "Extras", DeviceControlIcon::legend, 8, kb},
        {communicatorKey(9), {16,52,64,32}, "1", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(10), {92,52,64,32}, "2", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(11), {169,52,64,32}, "3", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(12), {246,52,64,32}, "4", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(13), {322,52,64,32}, "5", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(14), {398,52,64,32}, "6", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(15), {475,52,64,32}, "7", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(16), {552,52,64,32}, "8", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(17), {628,52,64,32}, "9", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(18), {704,52,64,32}, "0", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(19), {782,52,64,32}, "Backspace", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(20), {16,92,36,32}, "Tab", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(21), {62,92,60,32}, "Q", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(22), {133,92,60,32}, "W", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(23), {204,92,60,32}, "E", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(24), {275,92,60,32}, "R", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(25), {346,92,60,32}, "T", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(26), {417,92,60,32}, "Y", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(27), {488,92,60,32}, "U", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(28), {559,92,60,32}, "I", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(29), {630,92,60,32}, "O", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(30), {701,92,60,32}, "P", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(31), {772,92,74,32}, "Plus", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(32), {16,132,42,32}, "Caps", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(33), {68,132,60,32}, "A", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(34), {139,132,60,32}, "S", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(35), {210,132,60,32}, "D", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(36), {281,132,60,32}, "F", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(37), {352,132,60,32}, "G", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(38), {423,132,60,32}, "H", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(39), {494,132,60,32}, "J", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(40), {565,132,60,32}, "K", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(41), {636,132,60,32}, "L", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(42), {707,132,60,32}, "Semicolon", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(43), {778,132,68,36}, "Enter", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(44), {16,172,46,32}, "Chr", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(45), {74,172,60,32}, "Z", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(46), {145,172,60,32}, "X", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(47), {216,172,60,32}, "C", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(48), {287,172,60,32}, "V", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(49), {358,172,60,32}, "B", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(50), {429,172,60,32}, "N", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(51), {500,172,60,32}, "M", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(52), {571,172,60,32}, "Comma", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(53), {642,172,60,32}, "Full stop", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(54), {16,212,36,32}, "Ctrl", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(55), {82,212,76,32}, "Shift", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(56), {180,212,62,32}, "Less", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(57), {264,212,62,32}, "Slash", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(58), {360,212,248,32}, "Space", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(59), {642,212,60,32}, "Right shift", DeviceControlIcon::legend, 0, kb},
        {communicatorKey(60), {760,173,50,22}, "Up", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(61), {724,192,34,32}, "Left", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(62), {812,192,34,32}, "Right", DeviceControlIcon::legend, 12, kb},
        {communicatorKey(63), {760,222,50,22}, "Down", DeviceControlIcon::legend, 10, kb},
        {communicatorKey(64), {34,11,42,54}, "Menu", DeviceControlIcon::legend, 18, lid},
        {communicatorKey(65), {36,116,38,37}, "Zoom", DeviceControlIcon::legend, 16, lid},
        {communicatorKey(66), {36,164,38,35}, "Light", DeviceControlIcon::legend, 16, lid},
        {communicatorKey(67), {782,0,49,41}, "Command key 1", DeviceControlIcon::legend, 15, lid},
        {communicatorKey(68), {782,53,49,41}, "Command key 2", DeviceControlIcon::legend, 15, lid},
        {communicatorKey(69), {782,106,49,41}, "Command key 3", DeviceControlIcon::legend, 15, lid},
        {communicatorKey(70), {782,159,49,41}, "Command key 4", DeviceControlIcon::legend, 15, lid},
    };
    static const DeviceControlProfile open=[] {
        DeviceControlProfile p{862,260,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},DeviceControlStyle::nokia9110,0.5f,1,0,260};
        p.lidLeft=111;p.lidRight=111;
        return p;
    }();
    static const DeviceControlProfile shut=[] {
        DeviceControlProfile p=nokia9210Controls(true);
        p.style=DeviceControlStyle::nokia9110Closed;
        p.lidLeft=46;p.lidRight=46;
        return p;
    }();
    return closed ? shut : open;
}
// Nokia Communicator profiles end here.
// NEC MobilePro 880 under the 800x600 screen: the MobilePro 900's keyboard (the 880 user's guide's
// keyboard figure has the same keys in the same places) scaled by 5/4 to the wider screen.
inline const DeviceControlProfile& mobilePro880Controls() {
    static const std::array<DeviceButton,mobilePro900KeyCount> keys=[] {
        const auto& mp900=mobilePro900Controls();
        std::array<DeviceButton,mobilePro900KeyCount> k{};
        for(int i=0;i<mobilePro900KeyCount;++i) {
            k[i]=mp900.buttons[i];
            const SDL_Rect b=k[i].bounds;
            const int x0=b.x*5/4,y0=b.y*5/4;
            k[i].bounds={x0,y0,(b.x+b.w)*5/4-x0,(b.y+b.h)*5/4-y0};
        }
        return k;
    }();
    static const DeviceControlProfile profile{800,322,keys.data(),keys.size(),{0,0,0,0},0,{0,0,0,0},
                                              DeviceControlStyle::mobilePro880,0.16f,1,0,322};
    return profile;
}
// Casio Cassiopeia BE-300 under its 240x320 screen, 2 units per pixel, measured from straight-on
// photos. First the strip of the touch panel's glass with seven printed icons, at the screen's own
// scale: their cells are where the touch driver has them, panel rows 327 to 376. Then the front of
// the case, its whole width scaled to the strip's: the rounded cursor diamond in the middle with no
// centre press, Top Menu and OK left of it, power and Esc right. The icons are keys with placeholder
// ids (casioBe300IconKey) until a board turns them into pen taps at the middle of their cell.
constexpr int casioBe300GlassBottom=116;
constexpr int casioBe300ChinBottom=303;
inline const DeviceControlProfile& casioBe300Controls() {
#define BE300_ICON(n,label,icon) \
        {casioBe300IconKey(n), {480*(n)/7,14,480*((n)+1)/7-480*(n)/7,100}, label, DeviceControlIcon::icon, 2}
    static const DeviceButton keys[] = {
        {keyIdHome, {23,142,69,62}, "Top Menu", DeviceControlIcon::menu, 12},
        {keyIdHard1, {103,216,71,64}, "OK", DeviceControlIcon::ok, 12},
        {keyIdPower, {388,142,69,62}, "Power", DeviceControlIcon::power, 12},
        {keyIdBack, {306,216,71,64}, "Esc", DeviceControlIcon::close, 12},
        {keyIdUp, {174,138,132,50}, "Up", DeviceControlIcon::up},
        {keyIdDown, {174,188,132,50}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {174,138,66,100}, "Left", DeviceControlIcon::left},
        {keyIdRight, {240,138,66,100}, "Right", DeviceControlIcon::right},
        BE300_ICON(0,"Calendar",calendarGrid),
        BE300_ICON(1,"Contacts",contacts),
        BE300_ICON(2,"Tasks",tasks),
        BE300_ICON(3,"Notes",notes),
        BE300_ICON(4,"Mail",legend),
        BE300_ICON(5,"Internet",legend),
        BE300_ICON(6,"Control Panel",legend),
    };
#undef BE300_ICON
    static const DeviceControlProfile profile{480,306,keys,std::size(keys),{174,138,132,100},34,{0,0,0,0},
                                              DeviceControlStyle::casioBe300,0.5f,2,0};
    return profile;
}
// Newton MessagePads before the 2000 under their portrait screens, 2 units per pixel: the
// silkscreen printed on the digitiser glass under the LCD (Names, Dates, Extras, the scroll
// arrows with Overview between them, Undo, Find, Assist), then a band of the case under the
// glass. The real icons are part of the touch area; here they're keys with placeholder ids until a
// board maps them: Names keyIdHard1, Dates keyIdHard2, Extras keyIdHome, Undo keyIdBack, Find
// keyIdHard3, Assist keyIdHard4, the arrows keyIdUp and keyIdDown and Overview keyIdSelect.
// Positions are measured from straight-on photos of a MessagePad 130 and the original. The Sharp
// PI-7000 (ExpertPad) shares the layout; no photo of one was found, so its case is a guess. The
// Siemens NotePhone's Newton slate has the same strip with German names. The MessagePad 110, 120
// and 130 share one case (the Lindy look) and the same strip; the Motorola Marco has it too, in a
// flat-bottomed window.
// glassBottom is where the glass ends at the sides; the original's dips by glassDip in the middle.
struct NewtonSilkGeometry { int height, glassBottom, glassDip; };
constexpr int sharpExpertPadHingeWidth = 12;
constexpr NewtonSilkGeometry newtonSilkGeometry(DeviceControlStyle style) {
    return style==DeviceControlStyle::newtonOmp ? NewtonSilkGeometry{148,100,26}
         : style==DeviceControlStyle::newtonMarco ? NewtonSilkGeometry{120,100,0} : NewtonSilkGeometry{124,100,6};
}
inline const DeviceControlProfile& newtonSilkControls(DeviceControlStyle style) {
    static constexpr DeviceButton keys[] = {
        {keyIdHard1, {8,6,60,88}, "Names", DeviceControlIcon::contacts},
        {keyIdHard2, {84,6,60,88}, "Dates", DeviceControlIcon::calendar},
        {keyIdHome, {154,6,60,88}, "Extras", DeviceControlIcon::home},
        {keyIdUp, {222,4,32,34}, "Scroll up", DeviceControlIcon::up},
        {keyIdSelect, {222,40,32,28}, "Overview", DeviceControlIcon::select},
        {keyIdDown, {222,70,32,28}, "Scroll down", DeviceControlIcon::down},
        {keyIdBack, {261,6,60,88}, "Undo", DeviceControlIcon::back},
        {keyIdHard3, {331,6,60,88}, "Find", DeviceControlIcon::legend},
        {keyIdHard4, {404,6,60,88}, "Assist", DeviceControlIcon::legend},
    };
    static const auto german = [] {
        std::array<DeviceButton, std::size(keys)> result{};
        std::copy(std::begin(keys), std::end(keys), result.begin());
        constexpr const char* labels[] = {"Kartei", "Termine", "Extras", "Nach oben",
                                          "Übersicht", "Nach unten", "Storno", "Suchen", "Assist."};
        for (size_t i = 0; i < result.size(); ++i) result[i].label = labels[i];
        return result;
    }();
    auto make = [](DeviceControlStyle style, const DeviceButton* buttons) {
        return DeviceControlProfile{480,newtonSilkGeometry(style).height,buttons,std::size(keys),
                                    {0,0,0,0},0,{0,0,0,0},style,0.15f,2,0};
    };
    static const DeviceControlProfile omp=make(DeviceControlStyle::newtonOmp,keys),pi7000=make(DeviceControlStyle::newtonPi7000,keys);
    static const DeviceControlProfile notePhone=make(DeviceControlStyle::newtonNotePhone,german.data());
    static const DeviceControlProfile lindy=make(DeviceControlStyle::newtonLindy,keys);
    static const DeviceControlProfile marco=make(DeviceControlStyle::newtonMarco,keys);
    switch(style) {
        case DeviceControlStyle::newtonPi7000: return pi7000;
        case DeviceControlStyle::newtonNotePhone: return notePhone;
        case DeviceControlStyle::newtonLindy: return lindy;
        case DeviceControlStyle::newtonMarco: return marco;
        default: return omp;
    }
}
// The MessagePad 2000 and 2100 put the power slider on the left edge. Their icon row is on the LCD.
inline const DeviceControlProfile& newtonMp2x00Controls() {
    static const DeviceControlProfile profile{
        .width = 320, .height = 0, .buttons = nullptr, .count = 0,
        .navigator = {}, .navigatorCorner = 0, .select = {}, .style = DeviceControlStyle::newtonMp2x00,
        .sideTab = {-40,-480,40,480}, .sideTabWidth = 40,
    };
    return profile;
}

// Apple eMate 300 under the 480x320 screen, 1 unit per pixel: the lid's edge and hinge, then the
// keyboard from a three-quarter photo with the perspective taken out, the real base scaled to the
// screen's width. A short row of Newton keys on top (Close, Extras; Dock, Send, Receive; the scroll
// keys and Overview; Undo, Find, Assist; Light and Power), then five rows with the arrows bottom
// right. The whole strip is the keyboard. Ids are emateKey(n) placeholders by position, Power is
// keyIdPower (it sits on the keyboard).
inline const DeviceControlProfile& emate300Controls() {
    constexpr auto kb=DeviceControlSection::keyboard;
    static const DeviceButton keys[] = {
        {emateKey(0), {45,30,25,18}, "Close", DeviceControlIcon::legend, 0, kb},
        {emateKey(1), {73,30,24,18}, "Extras", DeviceControlIcon::legend, 0, kb},
        {emateKey(2), {117,30,24,18}, "Dock", DeviceControlIcon::legend, 0, kb},
        {emateKey(3), {144,30,25,18}, "Send", DeviceControlIcon::legend, 0, kb},
        {emateKey(4), {172,30,24,18}, "Receive", DeviceControlIcon::legend, 0, kb},
        {emateKey(5), {216,30,24,18}, "Scroll up", DeviceControlIcon::legend, 0, kb},
        {emateKey(6), {243,30,24,18}, "Overview", DeviceControlIcon::legend, 0, kb},
        {emateKey(7), {270,30,25,18}, "Scroll down", DeviceControlIcon::legend, 0, kb},
        {emateKey(8), {314,30,25,18}, "Undo", DeviceControlIcon::legend, 0, kb},
        {emateKey(9), {342,30,24,18}, "Find", DeviceControlIcon::legend, 0, kb},
        {emateKey(10), {369,30,25,18}, "Assist", DeviceControlIcon::legend, 0, kb},
        {emateKey(11), {413,30,25,18}, "Light", DeviceControlIcon::legend, 0, kb},
        {keyIdPower, {441,30,24,18}, "Power", DeviceControlIcon::legend, 0, kb},
        {emateKey(13), {42,52,28,28}, "1", DeviceControlIcon::legend, 0, kb},
        {emateKey(14), {73,52,27,28}, "2", DeviceControlIcon::legend, 0, kb},
        {emateKey(15), {103,52,28,28}, "3", DeviceControlIcon::legend, 0, kb},
        {emateKey(16), {134,52,27,28}, "4", DeviceControlIcon::legend, 0, kb},
        {emateKey(17), {164,52,27,28}, "5", DeviceControlIcon::legend, 0, kb},
        {emateKey(18), {194,52,28,28}, "6", DeviceControlIcon::legend, 0, kb},
        {emateKey(19), {225,52,27,28}, "7", DeviceControlIcon::legend, 0, kb},
        {emateKey(20), {255,52,28,28}, "8", DeviceControlIcon::legend, 0, kb},
        {emateKey(21), {286,52,27,28}, "9", DeviceControlIcon::legend, 0, kb},
        {emateKey(22), {316,52,27,28}, "0", DeviceControlIcon::legend, 0, kb},
        {emateKey(23), {346,52,28,28}, "Minus", DeviceControlIcon::legend, 0, kb},
        {emateKey(24), {377,52,27,28}, "Equals", DeviceControlIcon::legend, 0, kb},
        {emateKey(25), {407,52,58,28}, "Delete", DeviceControlIcon::legend, 0, kb},
        {emateKey(26), {12,83,43,28}, "Tab", DeviceControlIcon::legend, 0, kb},
        {emateKey(27), {58,83,27,28}, "Q", DeviceControlIcon::legend, 0, kb},
        {emateKey(28), {88,83,27,28}, "W", DeviceControlIcon::legend, 0, kb},
        {emateKey(29), {118,83,28,28}, "E", DeviceControlIcon::legend, 0, kb},
        {emateKey(30), {149,83,27,28}, "R", DeviceControlIcon::legend, 0, kb},
        {emateKey(31), {179,83,28,28}, "T", DeviceControlIcon::legend, 0, kb},
        {emateKey(32), {210,83,27,28}, "Y", DeviceControlIcon::legend, 0, kb},
        {emateKey(33), {240,83,27,28}, "U", DeviceControlIcon::legend, 0, kb},
        {emateKey(34), {270,83,28,28}, "I", DeviceControlIcon::legend, 0, kb},
        {emateKey(35), {301,83,27,28}, "O", DeviceControlIcon::legend, 0, kb},
        {emateKey(36), {331,83,28,28}, "P", DeviceControlIcon::legend, 0, kb},
        {emateKey(37), {362,83,27,28}, "LeftBracket", DeviceControlIcon::legend, 0, kb},
        {emateKey(38), {392,83,27,28}, "RightBracket", DeviceControlIcon::legend, 0, kb},
        {emateKey(39), {422,83,43,28}, "Backslash", DeviceControlIcon::legend, 0, kb},
        {emateKey(40), {12,114,50,28}, "Caps lock", DeviceControlIcon::legend, 0, kb},
        {emateKey(41), {65,114,28,28}, "A", DeviceControlIcon::legend, 0, kb},
        {emateKey(42), {96,114,27,28}, "S", DeviceControlIcon::legend, 0, kb},
        {emateKey(43), {126,114,27,28}, "D", DeviceControlIcon::legend, 0, kb},
        {emateKey(44), {156,114,28,28}, "F", DeviceControlIcon::legend, 0, kb},
        {emateKey(45), {187,114,27,28}, "G", DeviceControlIcon::legend, 0, kb},
        {emateKey(46), {217,114,28,28}, "H", DeviceControlIcon::legend, 0, kb},
        {emateKey(47), {248,114,27,28}, "J", DeviceControlIcon::legend, 0, kb},
        {emateKey(48), {278,114,27,28}, "K", DeviceControlIcon::legend, 0, kb},
        {emateKey(49), {308,114,28,28}, "L", DeviceControlIcon::legend, 0, kb},
        {emateKey(50), {339,114,27,28}, "Semicolon", DeviceControlIcon::legend, 0, kb},
        {emateKey(51), {369,114,28,28}, "Quote", DeviceControlIcon::legend, 0, kb},
        {emateKey(52), {400,114,65,28}, "Return", DeviceControlIcon::legend, 0, kb},
        {emateKey(53), {12,145,50,28}, "Shift", DeviceControlIcon::legend, 0, kb},
        {emateKey(54), {65,145,28,28}, "Z", DeviceControlIcon::legend, 0, kb},
        {emateKey(55), {96,145,27,28}, "X", DeviceControlIcon::legend, 0, kb},
        {emateKey(56), {126,145,27,28}, "C", DeviceControlIcon::legend, 0, kb},
        {emateKey(57), {156,145,28,28}, "V", DeviceControlIcon::legend, 0, kb},
        {emateKey(58), {187,145,27,28}, "B", DeviceControlIcon::legend, 0, kb},
        {emateKey(59), {217,145,28,28}, "N", DeviceControlIcon::legend, 0, kb},
        {emateKey(60), {248,145,27,28}, "M", DeviceControlIcon::legend, 0, kb},
        {emateKey(61), {278,145,27,28}, "Comma", DeviceControlIcon::legend, 0, kb},
        {emateKey(62), {308,145,28,28}, "Period", DeviceControlIcon::legend, 0, kb},
        {emateKey(63), {339,145,27,28}, "Slash", DeviceControlIcon::legend, 0, kb},
        {emateKey(64), {369,145,35,28}, "Right shift", DeviceControlIcon::legend, 0, kb},
        {emateKey(65), {407,145,28,28}, "Up", DeviceControlIcon::legend, 0, kb},
        {emateKey(66), {12,176,27,28}, "Ctrl", DeviceControlIcon::legend, 0, kb},
        {emateKey(67), {42,176,28,28}, "Grave", DeviceControlIcon::legend, 0, kb},
        {emateKey(68), {73,176,27,28}, "Option", DeviceControlIcon::legend, 0, kb},
        {emateKey(69), {103,176,28,28}, "Command", DeviceControlIcon::legend, 0, kb},
        {emateKey(70), {134,176,149,28}, "Space", DeviceControlIcon::legend, 0, kb},
        {emateKey(71), {286,176,27,28}, "Right command", DeviceControlIcon::legend, 0, kb},
        {emateKey(72), {316,176,27,28}, "Right option", DeviceControlIcon::legend, 0, kb},
        {emateKey(73), {346,176,28,28}, "Enter", DeviceControlIcon::legend, 0, kb},
        {emateKey(74), {377,176,27,28}, "Left", DeviceControlIcon::legend, 0, kb},
        {emateKey(75), {407,176,28,28}, "Down", DeviceControlIcon::legend, 0, kb},
        {emateKey(76), {438,176,27,28}, "Right", DeviceControlIcon::legend, 0, kb},
    };
    static_assert(std::size(keys)==size_t(emateKeyCount));
    static const DeviceControlProfile profile{480,216,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},
                                              DeviceControlStyle::emate300,0.16f,1,0,216};
    return profile;
}
// Magic Cap machines under their 480x320 screens, 1 unit per pixel. Magic Cap draws its own
// controls on the screen, so only the case keys are drawn, in a short chin of the dark case. The
// Magic Link (PIC-1000, PIC-2000) has an Option key in a slot at each top corner beside the
// screen; here they sit at the chin's ends, "OPTION" printed over each. The power switch is on the
// front edge, not drawn. Ids are placeholders (Hard1 left, Hard2 right) until a board maps them.
inline const DeviceControlProfile& magicLinkControls() {
    static const DeviceButton keys[] = {
        {keyIdHard1, {20,24,16,34}, "Option", DeviceControlIcon::legend, 4, DeviceControlSection::main, {}, false},
        {keyIdHard2, {444,24,16,34}, "Option", DeviceControlIcon::legend, 4, DeviceControlSection::main, {}, false},
    };
    static const DeviceControlProfile profile{480,72,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},
                                              DeviceControlStyle::magicLink,0.3f,1,0};
    return profile;
}
// Motorola Envoy: an oval key under the screen right of centre, and a small key at the screen's
// top left moved here to the chin's left end. Which is which is a guess from the Magic Link (its
// Option keys are at the top corners): the small one Option (keyIdHard1), the oval one power.
inline const DeviceControlProfile& envoyControls() {
    static const DeviceButton keys[] = {
        {keyIdHard1, {24,18,28,15}, "Option", DeviceControlIcon::legend, 7, DeviceControlSection::main, {}, false},
        {keyIdPower, {322,16,46,19}, "Power", DeviceControlIcon::legend, 9.5f},
    };
    static const DeviceControlProfile profile{480,56,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},
                                              DeviceControlStyle::envoy,0.5f,1,0};
    return profile;
}
// Sony Ericsson P800, P900 and P910 under their 208x320 screens, 2 units per pixel. The flip closed
// over the screen's foot covers its lower rows (screenCoveredRows): the P800's from row 144, as its
// closed-flip screen shot shows, the shorter P900 and P910 flips from row 208, as their photos
// show. Only the rows above show, with the flip drawn right under them as a keyboard (hiding it is
// the flip open or off, the whole screen): OK, Back, C and Menu, then twelve keys in four rows. The P900's come from a straight-on
// photo. The P800's flip is clear with sixteen pill studs over the keypad the LCD draws under them,
// placed from a closed-flip screen shot (the flip covers rows 144 to 319,
// drawn a little shorter here to leave the plate's foot). The Jog Dial is on the
// left side beside the upper screen, drawn as the CLIE side tab with jog up clieJogTopGap units
// under the window's top; its Back key stands for pushing the jog backwards, which all three
// phones do. The P910's face keys are boxed and measured from a closed-flip photo; the thumb
// keyboard on the flip's inside is p910OpenControls.
constexpr int p800FlipHeight=340;
constexpr int p900FlipHeight=312;
constexpr int p910FlipHeight=314;
constexpr int p800CoveredRows=176, p900CoveredRows=112;
constexpr int p800JogTop=clieJogTopGap-6-(320-p800CoveredRows)*2;
constexpr int p900JogTop=clieJogTopGap-6-(320-p900CoveredRows)*2;
// The P910 with its flip open shows the whole screen.
constexpr int p910OpenJogTop=clieJogTopGap-6-320*2;
inline const DeviceControlProfile& p900Controls(DeviceControlStyle style) {
    constexpr auto kb=DeviceControlSection::keyboard;
    static const DeviceButton p900Keys[] = {
        {p900Key(0), {10,18,114,38}, "OK", DeviceControlIcon::legend, 19, kb},
        {p900Key(1), {146,24,47,38}, "Back", DeviceControlIcon::back, 9, kb},
        {p900Key(2), {215,24,47,38}, "C", DeviceControlIcon::legend, 9, kb},
        {p900Key(3), {284,18,114,38}, "Menu", DeviceControlIcon::menu, 19, kb},
        {p900Key(4), {12,70,113,52}, "1", DeviceControlIcon::legend, 0, kb},
        {p900Key(5), {148,70,117,52}, "2", DeviceControlIcon::legend, 0, kb},
        {p900Key(6), {288,70,115,52}, "3", DeviceControlIcon::legend, 0, kb},
        {p900Key(7), {12,128,113,52}, "4", DeviceControlIcon::legend, 0, kb},
        {p900Key(8), {148,128,117,52}, "5", DeviceControlIcon::legend, 0, kb},
        {p900Key(9), {288,128,115,52}, "6", DeviceControlIcon::legend, 0, kb},
        {p900Key(10), {12,186,113,52}, "7", DeviceControlIcon::legend, 0, kb},
        {p900Key(11), {148,186,117,52}, "8", DeviceControlIcon::legend, 0, kb},
        {p900Key(12), {288,186,115,52}, "9", DeviceControlIcon::legend, 0, kb},
        {p900Key(13), {12,244,113,52}, "*", DeviceControlIcon::legend, 0, kb},
        {p900Key(14), {148,244,117,52}, "0", DeviceControlIcon::legend, 0, kb},
        {p900Key(15), {288,244,115,52}, "#", DeviceControlIcon::legend, 0, kb},
        clieJogKey(0,p900JogTop),clieJogKey(1,p900JogTop),clieJogKey(2,p900JogTop),clieJogKey(3,p900JogTop),
    };
    static const DeviceButton p800Keys[] = {
        {p900Key(0), {30,27,88,40}, "OK", DeviceControlIcon::legend, 20, kb},
        {p900Key(1), {132,46,70,36}, "Back", DeviceControlIcon::back, 18, kb},
        {p900Key(2), {218,46,70,36}, "C", DeviceControlIcon::legend, 18, kb},
        {p900Key(3), {299,27,88,40}, "Menu", DeviceControlIcon::menu, 20, kb},
        {p900Key(4), {27,93,94,44}, "1", DeviceControlIcon::legend, 22, kb},
        {p900Key(5), {163,93,94,44}, "2", DeviceControlIcon::legend, 22, kb},
        {p900Key(6), {296,93,94,44}, "3", DeviceControlIcon::legend, 22, kb},
        {p900Key(7), {27,153,94,44}, "4", DeviceControlIcon::legend, 22, kb},
        {p900Key(8), {163,153,94,44}, "5", DeviceControlIcon::legend, 22, kb},
        {p900Key(9), {296,153,94,44}, "6", DeviceControlIcon::legend, 22, kb},
        {p900Key(10), {27,213,94,44}, "7", DeviceControlIcon::legend, 22, kb},
        {p900Key(11), {163,213,94,44}, "8", DeviceControlIcon::legend, 22, kb},
        {p900Key(12), {296,213,94,44}, "9", DeviceControlIcon::legend, 22, kb},
        {p900Key(13), {27,273,94,44}, "*", DeviceControlIcon::legend, 22, kb},
        {p900Key(14), {163,273,94,44}, "0", DeviceControlIcon::legend, 22, kb},
        {p900Key(15), {296,273,94,44}, "#", DeviceControlIcon::legend, 22, kb},
        clieJogKey(0,p800JogTop),clieJogKey(1,p800JogTop),clieJogKey(2,p800JogTop),clieJogKey(3,p800JogTop),
    };
    static const DeviceButton p910Keys[] = {
        {p900Key(0), {11,16,121,44}, "OK", DeviceControlIcon::legend, 6, kb},
        {p900Key(1), {150,16,58,44}, "Back", DeviceControlIcon::back, 6, kb},
        {p900Key(2), {215,16,57,44}, "C", DeviceControlIcon::legend, 6, kb},
        {p900Key(3), {285,16,121,44}, "Menu", DeviceControlIcon::menu, 6, kb},
        {p900Key(4), {11,84,121,48}, "1", DeviceControlIcon::legend, 6, kb},
        {p900Key(5), {148,84,121,48}, "2", DeviceControlIcon::legend, 6, kb},
        {p900Key(6), {285,84,121,48}, "3", DeviceControlIcon::legend, 6, kb},
        {p900Key(7), {11,137,121,48}, "4", DeviceControlIcon::legend, 6, kb},
        {p900Key(8), {148,137,121,48}, "5", DeviceControlIcon::legend, 6, kb},
        {p900Key(9), {285,137,121,48}, "6", DeviceControlIcon::legend, 6, kb},
        {p900Key(10), {11,190,121,48}, "7", DeviceControlIcon::legend, 6, kb},
        {p900Key(11), {148,190,121,48}, "8", DeviceControlIcon::legend, 6, kb},
        {p900Key(12), {285,190,121,48}, "9", DeviceControlIcon::legend, 6, kb},
        {p900Key(13), {11,243,121,48}, "*", DeviceControlIcon::legend, 6, kb},
        {p900Key(14), {148,243,121,48}, "0", DeviceControlIcon::legend, 6, kb},
        {p900Key(15), {285,243,121,48}, "#", DeviceControlIcon::legend, 6, kb},
        clieJogKey(0,p900JogTop),clieJogKey(1,p900JogTop),clieJogKey(2,p900JogTop),clieJogKey(3,p900JogTop),
    };
    auto body=[](DeviceControlStyle s,const DeviceButton* keys,size_t count,int height=p900FlipHeight,
                 int covered=p900CoveredRows) {
        DeviceControlProfile p{416,height,keys,count,{0,0,0,0},0,{0,0,0,0},s,0.3f,2};
        p.keyboardHeight=height;
        p.keyboardTop=0;
        p.sideTab=clieJogTab(clieJogTopGap-6-(320-covered)*2,208);
        p.sideTabWidth=clieJogWidth;
        p.screenCoveredRows=covered;
        return p;
    };
    static const DeviceControlProfile profiles[]={body(DeviceControlStyle::p900,p900Keys,std::size(p900Keys)),
                                                   body(DeviceControlStyle::p800,p800Keys,std::size(p800Keys),p800FlipHeight,p800CoveredRows),
                                                   body(DeviceControlStyle::p910,p910Keys,std::size(p910Keys),p910FlipHeight)};
    return profiles[style==DeviceControlStyle::p800 ? 1 : style==DeviceControlStyle::p910 ? 2 : 0];
}
// The P910 with its flip open: the thumb keyboard on the flip's inside hangs under the screen in
// place of the keypad face (hiding it is the flip off). Ten columns of tall boxed keys in three
// rows, then Caps, Space and 123 under the middle, from an open-flip photo scaled to the screen's
// width. The jog tab is the same as with the flip closed.
constexpr int p910OpenHeight=232;
inline const DeviceControlProfile& p910OpenControls() {
    static const auto keys=[] {
        static const char* const names[p910ThumbKeyCount]={
            "Q","W","E","R","T","Y","U","I","O","P",
            "A","S","D","F","G","H","J","K","L","Backspace",
            ",","Z","X","C","V","B","N","M",".","Enter",
            "Caps","Space","123"};
        std::array<DeviceButton,p910ThumbKeyCount+4> k{};
        for(int i=0;i<30;++i)
            k[i]={p910ThumbKey(i),{20+38*(i%10),18+54*(i/10),34,44},names[i],DeviceControlIcon::legend,6,
                  DeviceControlSection::keyboard};
        // Caps from mid W to the end of E, Space from R to N, 123 from M to mid full stop.
        const SDL_Rect bottom[3]={{68,180,60,30},{134,180,148,30},{288,180,53,30}};
        for(int i=0;i<3;++i)
            k[30+i]={p910ThumbKey(30+i),bottom[i],names[30+i],DeviceControlIcon::legend,6,DeviceControlSection::keyboard};
        for(int i=0;i<4;++i)k[p910ThumbKeyCount+i]=clieJogKey(i,p910OpenJogTop);
        return k;
    }();
    static const DeviceControlProfile profile=[] {
        DeviceControlProfile p{416,p910OpenHeight,keys.data(),keys.size(),{0,0,0,0},0,{0,0,0,0},
                               DeviceControlStyle::p910Open,0.3f,2};
        p.keyboardHeight=p910OpenHeight;
        p.keyboardTop=0;
        p.sideTab=clieJogTab(p910OpenJogTop,208);
        p.sideTabWidth=clieJogWidth;
        return p;
    }();
    return profile;
}
// Nokia N-Gage and N-Gage QD, held sideways for games with the 176x208 screen upright between the hands, so the
// keys are always in panels either side of it (around, nothing under it): the controller on the left and the
// keypad on the right, 5 and 7 being the game keys. 2 units per pixel, each panel 290 wide and as tall as the
// screen (416), the right one authored from x 290. Traced from straight-on photos (ngageTrace, ngageQdTrace) at
// about 0.53 units per photo pixel, so the keys above and below the real screen fit its height, and packed up to
// the screen with the body past the keys trimmed. The bounds are the boxes round the traced keys.
// N-Gage: Call over the controller, Music, Radio and Menu in a lens under it, Clear and the left selection key
// in a lens at the foot; End over four rows of three keys tilted with the right edge, the right selection key
// and Edit under them. QD: the controller with OK below it, Menu and the left selection key on a black arc,
// Call at its end; three curved key columns (1 4 7 *, Edit 2 5 8 0, Clear 3 6 9 #), the right selection key
// and End at the arcs' foot.
constexpr int ngagePanelWidth=290;
// Both traced from the straight-on photos, in photo pixels. The right panel's map puts it from x 290.
constexpr KeyTrace ngageLeftMap{0.525f,0,-23,0,0.525f,-27},ngageRightMap{0.525f,0,-404,0,0.525f,-27};
constexpr KeyTrace ngageQdLeftMap{0.53f,0,-55,0,0.53f,-54},ngageQdRightMap{0.53f,0,-381,0,0.53f,-54};
inline TracedKeys ngageTrace() {
    constexpr KeyTrace l=ngageLeftMap,r=ngageRightMap;
    constexpr float gap=2.8f,round=1.5f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(ngageKeyCount);
    k[0]=l.outline({{356,84},{366,77},{400,74},{470,71},{490,72},{502,77},{532,93},{560,115},{574,134},{577,148},
                    {568,159},{545,162},{500,156},{450,144},{400,126},{366,111},{354,99}},462,113);
    k[1]=r.outline({{1337,146},{1345,129},{1370,107},{1400,87},{1430,71},{1446,67},{1500,69},{1545,73},{1558,81},
                    {1560,94},{1550,106},{1520,120},{1470,138},{1420,151},{1375,158},{1345,157}},1450,112);
    // Music, Radio and Menu in one lens, Clear and the left selection key in the one under it.
    const auto lens=l.field({{98,543},{112,536},{170,526},{244,515},{320,505},{395,500},{440,497},{490,500},{530,510},
                             {547,523},{546,538},{520,564},{470,590},{408,612},{340,632},{275,648},{225,661},{195,667},
                             {170,663},{148,646},{124,615},{105,583},{96,557}});
    const auto l1=l.line({{246,508},{257,560},{275,655}}),l2=l.line({{391,492},{395,545},{408,620}});
    k[7]=l.key(lens,{&l1,&l2},190,595,gap,round);
    k[8]=l.key(lens,{&l1,&l2},329,573,gap,round);
    k[4]=l.key(lens,{&l1,&l2},464,540,gap,round);
    const auto foot=l.field({{317,752},{324,741},{345,732},{380,722},{430,714},{480,709},{530,708},{560,713},{577,726},
                             {578,745},{565,766},{540,787},{510,808},{484,822},{466,827},{445,825},{420,815},{370,795},
                             {335,778},{320,765}});
    const auto l3=l.line({{435,706},{455,763},{482,830}});
    k[5]=l.key(foot,{&l3},410,768,gap,round);
    k[2]=l.key(foot,{&l3},515,752,gap,round);
    const auto foot2=r.field({{1343,725},{1350,712},{1370,705},{1400,703},{1440,704},{1490,712},{1540,721},{1588,731},
                              {1601,741},{1602,754},{1590,766},{1560,780},{1510,803},{1480,817},{1462,822},{1446,819},
                              {1430,809},{1400,791},{1365,765},{1348,742}});
    const auto r1=r.line({{1489,702},{1468,757},{1436,826}});
    k[3]=r.key(foot2,{&r1},1410,752,gap,round);
    k[6]=r.key(foot2,{&r1},1522,764,gap,round);
    // The four rows, each a lens cut into three.
    const KeyCurve rows[4]={
        r.field({{1360,240},{1365,227},{1382,213},{1410,199},{1450,185},{1550,160},{1650,141},{1700,134},{1728,134},
                 {1749,150},{1762,185},{1771,215},{1767,229},{1740,237},{1655,246},{1580,256},{1510,264},{1460,267},
                 {1420,265},{1385,258},{1365,249}}),
        r.field({{1370,349},{1372,341.5f},{1378,334},{1396,322},{1430,310},{1470,301},{1530,291},{1600,284},{1700,277},{1770,274},
                 {1787,280},{1794,297},{1800,330},{1806,372},{1801,388},{1784,393},{1650,395},{1540,395},{1470,390},
                 {1420,378},{1394,367},{1380,362},{1372.5f,356}}),
        r.field({{1372,468},{1374,460},{1380,452.5f},{1397,443},{1430,433},{1470,429},{1530,427},{1600,428},{1700,430},{1800,434},
                 {1819,442},{1825,462},{1828,500},{1829,532},{1823,549},{1805,555},{1760,552},{1680,546},{1600,539},
                 {1530,532},{1480,525},{1430,508},{1397,491},{1382,483},{1374.5f,476}}),
        r.field({{1370,576},{1372,569},{1379,563},{1397,558},{1440,556},{1515,560},{1590,566},{1655,576},{1720,587},{1766,594},
                 {1785,602},{1789,616},{1779,634},{1750,662},{1720,688},{1698,701},{1678,704},{1650,699},{1570,676},
                 {1500,655},{1450,638},{1410,617},{1385,597},{1373,584}})};
    const KeyCurve cuts[4][2]={
        {r.line({{1475,165},{1492,212},{1505,272}}),r.line({{1616,140},{1633,186},{1651,254}})},
        {r.line({{1511,288},{1520,340},{1527,400}}),r.line({{1658,275},{1666,330},{1671,400}})},
        {r.line({{1528,421},{1531,470},{1526,539}}),r.line({{1676,424},{1676,490},{1669,552}})},
        {r.line({{1520,554},{1515,600},{1501,663}}),r.line({{1660,570},{1650,632},{1630,702}})}};
    constexpr float at[12][2]={{1440,235},{1565,210},{1695,195},{1455,350},{1592,340},{1732,338},
                               {1455,477},{1598,485},{1745,495},{1450,603},{1575,625},{1700,645}};
    for(int i=0;i<12;++i)k[14+i]=r.key(rows[i/3],{&cuts[i/3][0],&cuts[i/3][1]},at[i][0],at[i][1],gap,round);
    const auto pad=l.at(343,296);
    t.padX=pad.x;t.padY=pad.y;t.padR=62;t.padInner=17;
    t.pad={10,11,12,13,9};
    // The silver body, the grey face round the screen and the raised plate the controller sits in.
    t.body.push_back(l.outline({{760,37},{510,42},{400,48},{300,54},{185,64},{140,81},{114,112},{100,160},{80,235},
                                {60,330},{40,440},{29,520},{30,585},{40,630},{62,668},{110,712},{200,772},{300,828},
                                {400,875},{500,915},{760,970}},300,500));
    t.body.push_back(r.outline({{1160,37},{1400,42},{1500,46},{1600,50},{1735,60},{1775,75},{1800,108},{1815,155},
                                {1835,235},{1857,330},{1880,430},{1894,520},{1892,585},{1880,625},{1855,652},{1800,705},
                                {1700,765},{1600,820},{1500,868},{1400,908},{1160,970}},1650,410));
    t.body.push_back(l.outline({{760,30,0},{512,30,0},{493,68},{445,155},{443,178},{500,211},{540,256},{557,310},
                                {553,350},{535,385},{500,419},{450,443},{393,456,1},{392,490},{397,545},{410,612},{425,670},
                                {437,710},{460,770},{480,818},{500,845},{540,862},{640,888},{760,908,0}},600,500));
    t.body.push_back(r.outline({{1160,30,0},{1402,30,0},{1422,66},{1440,100},{1462,150},{1474,177},{1507,272},
                                {1520,340},{1529,425},{1528,500},{1520,556},{1502,660},{1486,707},{1462,765},{1438,820},
                                {1420,843},{1395,853},{1300,880},{1160,908,0}},1300,500));
    t.body.push_back(l.outline({{152,170},{165,140},{190,123},{215,121},{260,126},{340,146},{443,178},{500,211},
                                {540,256},{557,310},{553,350},{535,385},{500,419},{450,443},{393,456},{310,466},{230,468},
                                {130,461},{108,452},{101,432},{108,385},{130,270}},300,300));
    return t;
}
inline TracedKeys ngageQdTrace() {
    constexpr KeyTrace l=ngageQdLeftMap,r=ngageQdRightMap;
    constexpr float gap=3,round=2;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(ngageKeyCount-2);
    k[0]=l.outline({{312,787,3},{355,781},{400,769,3},{430,795},{470,824},{514,846,2},{492,873,3},{430,857},{370,830},
                    {325,803}},408,815);
    k[4]=l.outline({{326,637,3},{385,633},{449,621,2},{466,668},{484,706},{502,734,2},{455,741},{409,757,2},{372,717},
                    {345,678}},420,685);
    k[2]=l.outline({{419,769,2},{460,755},{509,747,2},{542,767},{576,785,3},{548,813},{519,839,2},{478,818},{445,795}},
                   497,790);
    k[7]=l.circle(533,553,26.5f);
    // Three curved columns, each cut across between its keys.
    const auto inner=r.field({{1344,268},{1350,257},{1364,252},{1399,250,5},{1425,289},{1446,325},{1463,368},{1475,420},
                              {1481,485},{1479,550},{1470,610},{1453,655},{1430,695},{1398,734,5},{1366,728},{1351,721},
                              {1345,706},{1348,650},{1351,580},{1351,480},{1351,400},{1348,330}});
    const auto middle=r.field({{1351,189,3},{1370,165},{1386,149,3},{1430,165},{1475,195},{1520,243},{1560,297},{1592,357},
                               {1612,420},{1620,495},{1614,565},{1597,632},{1565,697},{1517,757},{1465,800},{1404,831,3},
                               {1377,810},{1352,787,3},{1408,741},{1445,690},{1472,630},{1486,560},{1490,490},{1486,420},
                               {1472,350},{1445,288},{1408,240}});
    const auto outer=r.field({{1397,141,4},{1410,121,3},{1470,135},{1530,157},{1585,187},{1628,218},{1667,263},{1700,320},
                              {1730,385},{1750,450},{1756,500},{1750,570},{1733,628},{1705,690},{1660,745},{1610,795},
                              {1550,830},{1490,855},{1427,868,3},{1409,843,4},{1465,811},{1525,765},{1572,703},{1604,638},
                              {1621,570},{1628,500},{1620,425},{1600,357},{1570,298},{1528,240},{1485,192},{1440,158}});
    const KeyCurve in[3]={r.line({{1335,376},{1405,371},{1475,363}}),r.line({{1335,495},{1410,494},{1495,491}}),
                          r.line({{1335,607},{1410,612},{1485,622}})};
    const KeyCurve mid[5]={r.line({{1395,249},{1450,240},{1520,225}}),r.line({{1460,366},{1530,357},{1605,350}}),
                           r.line({{1475,495},{1550,493},{1635,491}}),r.line({{1465,614},{1530,622},{1610,633}}),
                           r.line({{1393,741},{1450,751},{1530,760}})};
    const KeyCurve out[5]={r.line({{1500,232},{1560,220},{1635,201}}),r.line({{1585,353},{1660,347},{1735,339}}),
                           r.line({{1612,494},{1690,494},{1770,494}}),r.line({{1592,632},{1660,641},{1745,651}}),
                           r.line({{1510,763},{1570,771},{1635,787}})};
    auto cut=[&](int i, const KeyCurve& field, const KeyCurve* c, int n, float x, float y) {
        k[i]=n==3 ? r.key(field,{&c[0],&c[1],&c[2]},x,y,gap,round)
                  : r.key(field,{&c[0],&c[1],&c[2],&c[3],&c[4]},x,y,gap,round);
    };
    cut(12,inner,in,3,1400,310);cut(15,inner,in,3,1412,430);cut(18,inner,in,3,1414,550);cut(21,inner,in,3,1400,665);
    cut(6,middle,mid,5,1420,197);cut(13,middle,mid,5,1508,290);cut(16,middle,mid,5,1546,425);
    cut(19,middle,mid,5,1548,555);cut(22,middle,mid,5,1510,680);cut(3,middle,mid,5,1428,782);
    cut(5,outer,out,5,1505,172);cut(14,outer,out,5,1620,275);cut(17,outer,out,5,1680,420);
    cut(20,outer,out,5,1684,560);cut(23,outer,out,5,1632,690);cut(1,outer,out,5,1510,820);
    const auto pad=l.at(403,385);
    t.padX=pad.x;t.padY=pad.y;t.padR=74;t.padInner=18;
    t.pad={8,9,10,11,-1};
    // The olive body, the pale face, the black band and the pale plate beside the screen; then the right panel's.
    t.body.push_back(l.outline({{760,45},{640,58},{500,80},{300,122},{200,148},{140,172},{100,204},{70,260},{48,340},
                                {40,440},{44,520},{58,620},{90,720},{130,790},{190,853},{290,930},{420,985},{600,1030},
                                {760,1055}},130,450));
    t.body.push_back(r.outline({{1160,45},{1300,58},{1450,80},{1650,120},{1760,146},{1815,172},{1850,215},{1870,270},
                                {1882,360},{1884,440},{1876,520},{1850,630},{1810,720},{1770,785},{1700,853},{1610,915},
                                {1480,980},{1300,1030},{1160,1055}},1790,450));
    t.body.push_back(l.outline({{760,99},{640,104},{545,113},{450,132},{370,162},{300,205},{240,265},{195,340},{168,430},
                                {160,515},{168,585},{190,655},{228,720},{293,786},{330,800},{430,862},{498,875},{600,885},
                                {760,898}},250,500));
    t.body.push_back(l.outline({{760,113},{690,117},{600,130},{520,157},{455,193},{390,255},{320,360},{302,470},{302,530},
                                {311,595},{323,640},{370,715},{412,764},{470,822},{535,843},{600,857},{690,868},
                                {760,872}},380,560));
    t.body.push_back(l.outline({{590,193},{618,181},{638,184},{646,205},{646,480},{646,770},{640,791},{620,796},{585,786},
                                {545,765},{505,734},{472,685},{452,620},{441,560},{438,515},{445,400},{480,300},{530,235}},
                               590,450));
    t.body.push_back(r.outline({{1160,98},{1300,105},{1409,117.5f,1},{1440,180},{1460,480},{1450,800},{1427,871.5f,1},
                                {1300,884},{1160,897}},1300,480));
    t.body.push_back(r.outline({{1160,113},{1270,121},{1340,134},{1378,147,2},{1412,124,1},{1470,136},{1531,157},{1586,187},
                                {1629,218},{1668,263},{1701,320},{1731,385},{1751,450},{1757,500},{1751,570},{1734,628},
                                {1706,690},{1661,745},{1611,795},{1550,831},{1489,856},{1427,869,1},{1400,836,2},{1340,850},
                                {1260,864},{1160,874}},1500,480));
    t.body.push_back(r.outline({{1273,195},{1279,179},{1295,175},{1318,183},{1345,197},{1396,237,3},{1355,247},{1338,257},
                                {1333,272},{1340,340},{1343,480},{1341,600},{1335,700},{1338,718},{1356,729},{1396,739,3},
                                {1350,775},{1318,792},{1298,796},{1284,790},{1279,772},{1276,480}},1305,480));
    return t;
}
// The controller's buttons: select in its middle, then the four directions, each with its quarter of the disc.
inline void tracedPadButtons(DeviceButton* k, const TracedKeys& t) {
    const auto n=[](float v) {return int(std::lround(v));};
    const SDL_Rect disc{n(t.padX-t.padR),n(t.padY-t.padR),n(2*t.padR),n(2*t.padR)};
    const float w=t.padR*0.5f,l=t.padR*0.45f;
    const SDL_Rect parts[5]={{n(t.padX-w),disc.y,n(2*w),n(l)},{n(t.padX-w),n(t.padY+t.padR-l),n(2*w),n(l)},
                             {disc.x,n(t.padY-w),n(l),n(2*w)},{n(t.padX+t.padR-l),n(t.padY-w),n(l),n(2*w)},
                             {n(t.padX-t.padInner),n(t.padY-t.padInner),n(2*t.padInner),n(2*t.padInner)}};
    for(int i=0;i<5;++i)if(t.pad[i]>=0) {
        k[t.pad[i]].bounds=parts[i];
        if(i<4)k[t.pad[i]].shape=disc;
    }
}
struct NgageLayout {
    TracedKeys traced;
    DeviceButton buttons[ngageKeyCount]{};
    DeviceControlProfile profile{};
    explicit NgageLayout(DeviceControlStyle style) {
        constexpr auto a=DeviceControlSection::around;
        constexpr auto legend=DeviceControlIcon::legend;
        static const char* const names[12]={"1","2","3","4","5","6","7","8","9","*","0","#"};
        const bool qd=style==DeviceControlStyle::ngageQd;
        traced=qd ? ngageQdTrace() : ngageTrace();
        int n=0;
        auto add=[&](int key,const char* label,DeviceControlIcon icon) {
            if(!traced.keys[n].line.empty())buttons[n].bounds=traced.keys[n].bounds();
            buttons[n].key=ngageKey(key);buttons[n].label=label;buttons[n].icon=icon;buttons[n].section=a;
            ++n;
        };
        add(0,"Call",DeviceControlIcon::phone);add(1,"End",DeviceControlIcon::phoneEnd);
        add(2,"Left selection",legend);add(3,"Right selection",legend);add(4,"Menu",legend);
        add(5,"Clear",legend);add(6,"Edit",legend);
        if(!qd) {add(7,"Music",DeviceControlIcon::music);add(8,"Radio",legend);}
        add(13,qd ? "OK" : "Select",legend);
        add(9,"Up",DeviceControlIcon::action);add(10,"Down",DeviceControlIcon::action);
        add(11,"Left",DeviceControlIcon::action);add(12,"Right",DeviceControlIcon::action);
        for(int i=0;i<12;++i)add(14+i,names[i],legend);
        tracedPadButtons(buttons,traced);
        profile={2*ngagePanelWidth,0,buttons,size_t(n),{0,0,0,0},0,{0,0,0,0},style,0.3f,2};
        profile.panelWidth=ngagePanelWidth;
        profile.panelHeight=416;
    }
    NgageLayout(const NgageLayout&)=delete;
};
inline const NgageLayout& ngageLayout(DeviceControlStyle style) {
    static const NgageLayout ngage(DeviceControlStyle::ngage),qd(DeviceControlStyle::ngageQd);
    return style==DeviceControlStyle::ngageQd ? qd : ngage;
}
inline const DeviceControlProfile& ngageControls(DeviceControlStyle style) {return ngageLayout(style).profile;}
// IBM WorkPad z50 under the 640x480 screen, 1 unit per pixel: the lid's edge and hinge, the
// keyboard from straight-on photos with its rows' perspective taken out (keys square in pitch),
// then the palm rest with the TrackPoint's two buttons. A row of short keys (Esc, A1-A12, NumLk,
// Delete), five rows, the arrows set low in the bottom right. The real base is about 1.8 times
// the screen's width; it keeps the screen's width here with its proportions kept. The whole strip
// is the keyboard. Ids are z50Key placeholders.
inline const DeviceControlProfile& workPadZ50Controls() {
    constexpr auto kb=DeviceControlSection::keyboard;
    static const DeviceButton keys[] = {
        {z50Key(0), {18,34,37,20}, "Esc", DeviceControlIcon::legend, 0, kb},
        {z50Key(1), {59,34,36,20}, "A1", DeviceControlIcon::legend, 0, kb},
        {z50Key(2), {99,34,37,20}, "A2", DeviceControlIcon::legend, 0, kb},
        {z50Key(3), {140,34,36,20}, "A3", DeviceControlIcon::legend, 0, kb},
        {z50Key(4), {180,34,37,20}, "A4", DeviceControlIcon::legend, 0, kb},
        {z50Key(5), {221,34,36,20}, "A5", DeviceControlIcon::legend, 0, kb},
        {z50Key(6), {261,34,37,20}, "A6", DeviceControlIcon::legend, 0, kb},
        {z50Key(7), {302,34,36,20}, "A7", DeviceControlIcon::legend, 0, kb},
        {z50Key(8), {342,34,37,20}, "A8", DeviceControlIcon::legend, 0, kb},
        {z50Key(9), {383,34,36,20}, "A9", DeviceControlIcon::legend, 0, kb},
        {z50Key(10), {423,34,37,20}, "A10", DeviceControlIcon::legend, 0, kb},
        {z50Key(11), {464,34,36,20}, "A11", DeviceControlIcon::legend, 0, kb},
        {z50Key(12), {504,34,37,20}, "A12", DeviceControlIcon::legend, 0, kb},
        {z50Key(13), {545,34,36,20}, "NumLk", DeviceControlIcon::legend, 0, kb},
        {z50Key(14), {585,34,37,20}, "Delete", DeviceControlIcon::legend, 0, kb},
        {z50Key(15), {18,58,41,38}, "1", DeviceControlIcon::legend, 0, kb},
        {z50Key(16), {63,58,40,38}, "2", DeviceControlIcon::legend, 0, kb},
        {z50Key(17), {107,58,41,38}, "3", DeviceControlIcon::legend, 0, kb},
        {z50Key(18), {152,58,41,38}, "4", DeviceControlIcon::legend, 0, kb},
        {z50Key(19), {197,58,41,38}, "5", DeviceControlIcon::legend, 0, kb},
        {z50Key(20), {242,58,40,38}, "6", DeviceControlIcon::legend, 0, kb},
        {z50Key(21), {286,58,41,38}, "7", DeviceControlIcon::legend, 0, kb},
        {z50Key(22), {331,58,41,38}, "8", DeviceControlIcon::legend, 0, kb},
        {z50Key(23), {376,58,40,38}, "9", DeviceControlIcon::legend, 0, kb},
        {z50Key(24), {420,58,41,38}, "0", DeviceControlIcon::legend, 0, kb},
        {z50Key(25), {465,58,41,38}, "Minus", DeviceControlIcon::legend, 0, kb},
        {z50Key(26), {510,58,40,38}, "Equals", DeviceControlIcon::legend, 0, kb},
        {z50Key(27), {554,58,68,38}, "Backspace", DeviceControlIcon::legend, 0, kb},
        {z50Key(28), {18,100,38,38}, "Grave", DeviceControlIcon::legend, 0, kb},
        {z50Key(29), {60,100,37,38}, "Q", DeviceControlIcon::legend, 0, kb},
        {z50Key(30), {101,100,38,38}, "W", DeviceControlIcon::legend, 0, kb},
        {z50Key(31), {143,100,38,38}, "E", DeviceControlIcon::legend, 0, kb},
        {z50Key(32), {185,100,37,38}, "R", DeviceControlIcon::legend, 0, kb},
        {z50Key(33), {226,100,38,38}, "T", DeviceControlIcon::legend, 0, kb},
        {z50Key(34), {268,100,38,38}, "Y", DeviceControlIcon::legend, 0, kb},
        {z50Key(35), {310,100,37,38}, "U", DeviceControlIcon::legend, 0, kb},
        {z50Key(36), {351,100,38,38}, "I", DeviceControlIcon::legend, 0, kb},
        {z50Key(37), {393,100,37,38}, "O", DeviceControlIcon::legend, 0, kb},
        {z50Key(38), {434,100,38,38}, "P", DeviceControlIcon::legend, 0, kb},
        {z50Key(39), {476,100,38,38}, "Left bracket", DeviceControlIcon::legend, 0, kb},
        {z50Key(40), {518,100,37,38}, "Right bracket", DeviceControlIcon::legend, 0, kb},
        {z50Key(41), {559,100,63,38}, "Backslash", DeviceControlIcon::legend, 0, kb},
        {z50Key(42), {18,142,52,38}, "Tab", DeviceControlIcon::legend, 0, kb},
        {z50Key(43), {74,142,38,38}, "A", DeviceControlIcon::legend, 0, kb},
        {z50Key(44), {116,142,38,38}, "S", DeviceControlIcon::legend, 0, kb},
        {z50Key(45), {158,142,37,38}, "D", DeviceControlIcon::legend, 0, kb},
        {z50Key(46), {199,142,38,38}, "F", DeviceControlIcon::legend, 0, kb},
        {z50Key(47), {241,142,37,38}, "G", DeviceControlIcon::legend, 0, kb},
        {z50Key(48), {282,142,38,38}, "H", DeviceControlIcon::legend, 0, kb},
        {z50Key(49), {324,142,38,38}, "J", DeviceControlIcon::legend, 0, kb},
        {z50Key(50), {366,142,37,38}, "K", DeviceControlIcon::legend, 0, kb},
        {z50Key(51), {407,142,38,38}, "L", DeviceControlIcon::legend, 0, kb},
        {z50Key(52), {449,142,38,38}, "Semicolon", DeviceControlIcon::legend, 0, kb},
        {z50Key(53), {491,142,37,38}, "Apostrophe", DeviceControlIcon::legend, 0, kb},
        {z50Key(54), {532,142,90,38}, "Enter", DeviceControlIcon::legend, 0, kb},
        {z50Key(55), {18,184,73,38}, "Shift", DeviceControlIcon::legend, 0, kb},
        {z50Key(56), {95,184,38,38}, "Z", DeviceControlIcon::legend, 0, kb},
        {z50Key(57), {137,184,37,38}, "X", DeviceControlIcon::legend, 0, kb},
        {z50Key(58), {178,184,38,38}, "C", DeviceControlIcon::legend, 0, kb},
        {z50Key(59), {220,184,38,38}, "V", DeviceControlIcon::legend, 0, kb},
        {z50Key(60), {262,184,37,38}, "B", DeviceControlIcon::legend, 0, kb},
        {z50Key(61), {303,184,38,38}, "N", DeviceControlIcon::legend, 0, kb},
        {z50Key(62), {345,184,38,38}, "M", DeviceControlIcon::legend, 0, kb},
        {z50Key(63), {387,184,37,38}, "Comma", DeviceControlIcon::legend, 0, kb},
        {z50Key(64), {428,184,38,38}, "Full stop", DeviceControlIcon::legend, 0, kb},
        {z50Key(65), {470,184,37,38}, "Slash", DeviceControlIcon::legend, 0, kb},
        {z50Key(66), {511,184,111,38}, "Right shift", DeviceControlIcon::legend, 0, kb},
        {z50Key(67), {18,226,55,38}, "Ctrl", DeviceControlIcon::legend, 0, kb},
        {z50Key(68), {77,226,39,38}, "Windows", DeviceControlIcon::legend, 0, kb},
        {z50Key(69), {120,226,39,38}, "Alt", DeviceControlIcon::legend, 0, kb},
        {z50Key(70), {163,226,218,38}, "Space", DeviceControlIcon::legend, 0, kb},
        {z50Key(71), {385,226,39,38}, "Right alt", DeviceControlIcon::legend, 0, kb},
        {z50Key(72), {428,226,55,38}, "Right ctrl", DeviceControlIcon::legend, 0, kb},
        {z50Key(73), {489,256,40,22}, "Left", DeviceControlIcon::legend, 0, kb},
        {z50Key(74), {533,230,42,22}, "Up", DeviceControlIcon::legend, 0, kb},
        {z50Key(75), {533,256,42,22}, "Down", DeviceControlIcon::legend, 0, kb},
        {z50Key(76), {579,256,42,22}, "Right", DeviceControlIcon::legend, 0, kb},
        {z50Key(77), {212,290,58,20}, "Left button", DeviceControlIcon::legend, 0, kb},
        {z50Key(78), {274,290,58,20}, "Right button", DeviceControlIcon::legend, 0, kb},
    };
    static_assert(std::size(keys)==size_t(z50KeyCount));
    static const DeviceControlProfile profile{640,324,keys,std::size(keys),{0,0,0,0},0,{0,0,0,0},
                                              DeviceControlStyle::workPadZ50,0.14f,1,0,324};
    return profile;
}
// Nokia Maemo tablets (770, N800, N810, N900) beside and under their 800x480 LCD, 1 unit per
// pixel, measured from straight-on photos. The front keys sit in a column left of the LCD (side
// tab keys, x from -column width to 0, y from -480 at the LCD's top to 0 at its foot). The N810's
// and N900's slide-out keyboard is the strip under the LCD, spanning the column and the LCD, all
// of it in the keyboard section so a closed slider (view.keyboard false) leaves only the column.
// The top edge keys (power, fullscreen, zoom, the N900's camera key) aren't drawn.
enum class MaemoModel { n770, n800, n810, n900 };
constexpr int maemoLcdWidth=800,maemoLcdHeight=480;
// Column widths left of the LCD; the N900 has no front keys.
constexpr int maemoColumnWidth[]={182,182,70,0};
// Keyboard strip heights; the 770 and N800 have none.
constexpr int maemoKeyboardHeight[]={0,0,238,196};
// Keyboard key n from the top left, in the keyboard id range until a board maps them.
constexpr KeyId maemoKey(int n) { return KeyId(keyIdKeyboard + n); }
constexpr int n810KeyCount=40,n900KeyCount=38;
// The five-way as five keys inside the rounded square d with corner radius r: the centre key
// select, then bands for Up and Down across the whole square and Left and Right beside the centre,
// each hitting only inside the square.
constexpr DeviceButton maemoPadKey(int i, SDL_Rect d, SDL_Rect select, float r, float selectCorner,
                                   DeviceControlSection section) {
    const int sx=select.x,sy=select.y,sr=select.x+select.w,sb=select.y+select.h;
    switch(i) {
        case 0: return {keyIdSelect,select,"Select",DeviceControlIcon::select,selectCorner,section};
        case 1: return {keyIdUp,{d.x,d.y,d.w,sy-d.y},"Up",DeviceControlIcon::up,r,section,d};
        case 2: return {keyIdDown,{d.x,sb,d.w,d.y+d.h-sb},"Down",DeviceControlIcon::down,r,section,d};
        case 3: return {keyIdLeft,{d.x,sy,sx-d.x,select.h},"Left",DeviceControlIcon::left,r,section,d};
        default: return {keyIdRight,{sr,sy,d.x+d.w-sr,select.h},"Right",DeviceControlIcon::right,r,section,d};
    }
}
// N810 keyboard key i: rows of Q-P and Backspace, A-L, comma and Enter (two rows tall), Z-M and
// three symbol keys, then Fn, Shift, Chr, space, two punctuation keys, Ctrl and Shift, on a
// 61-unit pitch from x 158 and a 43-unit row pitch from y 35, keys 58x40.
constexpr DeviceButton n810KeyboardKey(int i) {
    const char* const labels[]={"Q","W","E","R","T","Y","U","I","O","P","Backspace",
                                "A","S","D","F","G","H","J","K","L","Comma","Enter",
                                "Z","X","C","V","B","N","M","Semicolon","Minus","Plus",
                                "Fn","Shift","Chr","Space","Less than","Greater than","Ctrl","Right shift"};
    constexpr auto kb=DeviceControlSection::keyboard;
    constexpr int x0=158,p=61,w=58,y0=35,rp=43,h=40;
    int x=0,y=0,kw=w,kh=h;
    if(i<=10) {x=x0+p*i;y=y0;}
    else if(i<=20) {x=x0+p*(i-11);y=y0+rp;}
    else if(i==21) {x=x0+p*10;y=y0+rp;kh=rp+h;}
    else if(i<=31) {x=x0+p*(i-22);y=y0+2*rp;}
    else {
        // Fn 1.5 keys wide, Shift, Chr, space 3 wide, <, >, Ctrl, Shift 1.5 wide.
        const int at[]={0,3,5,7,13,15,17,19},span[]={3,2,2,6,2,2,2,3};
        const int k=i-32;
        x=x0+p*at[k]/2;y=y0+3*rp;kw=x0+p*(at[k]+span[k])/2-(p-w)-x;
    }
    return {maemoKey(i),{x,y,kw,kh},labels[i],DeviceControlIcon::legend,6,kb};
}
// N900 keyboard key i: three rows of 13 cells on a 53-unit pitch from x 57 and a 43-unit row
// pitch from y 44, keys 50x40: Ctrl, Q-P, comma, Backspace; Fn, A-L, full stop, Up, Enter; Shift,
// Z-M, space two cells wide, Left, Down, Right.
constexpr DeviceButton n900KeyboardKey(int i) {
    const char* const labels[]={"Ctrl","Q","W","E","R","T","Y","U","I","O","P","Comma","Backspace",
                                "Fn","A","S","D","F","G","H","J","K","L","Full stop","Up","Enter",
                                "Shift","Z","X","C","V","B","N","M","Space","Left","Down","Right"};
    constexpr auto kb=DeviceControlSection::keyboard;
    constexpr int x0=57,p=53,w=50,y0=44,rp=43,h=40;
    const KeyId key=i==24 ? keyIdUp : i==35 ? keyIdLeft : i==36 ? keyIdDown : i==37 ? keyIdRight : maemoKey(i);
    const DeviceControlIcon icon=i==24 ? DeviceControlIcon::up : i==35 ? DeviceControlIcon::left :
                                 i==36 ? DeviceControlIcon::down : i==37 ? DeviceControlIcon::right : DeviceControlIcon::legend;
    const int row=i<13 ? 0 : i<26 ? 1 : 2,first=row==0 ? 0 : row==1 ? 13 : 26;
    int cell=i-first,cells=1;
    if(row==2 && i==34)cells=2;
    if(row==2 && i>34)cell+=1;
    return {key,{x0+p*cell,y0+rp*row,p*cells-(p-w),h},labels[i],icon,7,kb};
}
template<size_t... I>
constexpr std::array<DeviceButton,sizeof...(I)+6+2> n810Keys(std::index_sequence<I...>) {
    constexpr auto kb=DeviceControlSection::keyboard,tab=DeviceControlSection::sideTab;
    constexpr SDL_Rect pad{37,36,99,99},side{-57,-348,44,212};
    return {n810KeyboardKey(int(I))...,
            maemoPadKey(0,pad,{63,62,47,47},22,7,kb),maemoPadKey(1,pad,{63,62,47,47},22,7,kb),
            maemoPadKey(2,pad,{63,62,47,47},22,7,kb),maemoPadKey(3,pad,{63,62,47,47},22,7,kb),
            maemoPadKey(4,pad,{63,62,47,47},22,7,kb),
            DeviceButton{keyIdHard1,{50,165,72,40},"Menu",DeviceControlIcon::menu,11,kb},
            DeviceButton{keyIdHome,{side.x,side.y,side.w,side.h/2},"Home",DeviceControlIcon::taskSwitch,22,tab,side},
            DeviceButton{keyIdBack,{side.x,side.y+side.h/2,side.w,side.h/2},"Back",DeviceControlIcon::back,22,tab,side}};
}
template<size_t... I>
constexpr std::array<DeviceButton,sizeof...(I)> n900Keys(std::index_sequence<I...>) {
    return {n900KeyboardKey(int(I))...};
}
// The 770: a rounded-square five-way with a small square centre key, then Back, Menu and Home,
// centred under it. The N800: its five-way near the column's top, then Back, Menu and Home
// in one rounded-square frame, Menu a raised key across its middle and Back and Home the frame's
// top and bottom.
inline const DeviceControlProfile& maemoControls(MaemoModel model) {
    constexpr auto tab=DeviceControlSection::sideTab;
    static constexpr SDL_Rect pad770{-160,-395,138,134},select770{-113,-350,44,44};
    static constexpr DeviceButton keys770[]={
        maemoPadKey(0,pad770,select770,28,6,tab),maemoPadKey(1,pad770,select770,28,6,tab),
        maemoPadKey(2,pad770,select770,28,6,tab),maemoPadKey(3,pad770,select770,28,6,tab),
        maemoPadKey(4,pad770,select770,28,6,tab),
        {keyIdBack,{-116,-235,94,42},"Back",DeviceControlIcon::back,9,tab},
        {keyIdHard1,{-116,-166,94,42},"Menu",DeviceControlIcon::menu,9,tab},
        {keyIdHome,{-116,-97,94,42},"Home",DeviceControlIcon::home,9,tab},
    };
    static constexpr SDL_Rect pad800{-160,-440,138,132},select800{-117,-398,52,48},group800{-163,-285,143,172};
    static constexpr DeviceButton keys800[]={
        maemoPadKey(0,pad800,select800,30,12,tab),maemoPadKey(1,pad800,select800,30,12,tab),
        maemoPadKey(2,pad800,select800,30,12,tab),maemoPadKey(3,pad800,select800,30,12,tab),
        maemoPadKey(4,pad800,select800,30,12,tab),
        {keyIdBack,{-163,-285,143,51},"Back",DeviceControlIcon::back,30,tab,group800},
        {keyIdHard1,{-151,-234,119,70},"Menu",DeviceControlIcon::menu,14,tab},
        {keyIdHome,{-163,-164,143,51},"Home",DeviceControlIcon::home,30,tab,group800},
    };
    static constexpr auto keys810=n810Keys(std::make_index_sequence<n810KeyCount>{});
    static constexpr auto keys900=n900Keys(std::make_index_sequence<n900KeyCount>{});
    auto make=[](MaemoModel m, const DeviceButton* keys, size_t count, DeviceControlStyle style) {
        const int i=int(m),column=maemoColumnWidth[i];
        DeviceControlProfile p{maemoLcdWidth+column,maemoKeyboardHeight[i],keys,count,{0,0,0,0},0,{0,0,0,0},style,0.2f,1};
        p.keyboardHeight=maemoKeyboardHeight[i];
        p.sideTab={-column,-maemoLcdHeight,column,maemoLcdHeight};
        p.sideTabWidth=column;
        return p;
    };
    static const DeviceControlProfile profiles[]={
        make(MaemoModel::n770,keys770,std::size(keys770),DeviceControlStyle::nokia770),
        make(MaemoModel::n800,keys800,std::size(keys800),DeviceControlStyle::nokiaN800),
        make(MaemoModel::n810,keys810.data(),keys810.size(),DeviceControlStyle::nokiaN810),
        make(MaemoModel::n900,keys900.data(),keys900.size(),DeviceControlStyle::nokiaN900),
    };
    return profiles[int(model)];
}
inline bool maemoStyle(DeviceControlStyle style) {
    return style==DeviceControlStyle::nokia770 || style==DeviceControlStyle::nokiaN800 ||
           style==DeviceControlStyle::nokiaN810 || style==DeviceControlStyle::nokiaN900;
}
// gamepad picks the profile with the PEGA-GC10 attached on a CLIE that takes it.
inline const DeviceControlProfile& nxControls(DeviceArt art);
// The CLIE NX family: the NX70V's art and nxControls.
constexpr bool deviceNxStyle(DeviceControlStyle style) {
    return style==DeviceControlStyle::nx70v || style==DeviceControlStyle::nx73v || style==DeviceControlStyle::nx80v ||
           style==DeviceControlStyle::nz90;
}
// The 3650, 6600 and 7610, traced in photo pixels and numbered like S60Layout's buttons.
constexpr KeyTrace nokia3650Map{1.85f,0,-194,0,1.85f,-665},nokia6600Map{1.385f,0,-101,0,1.385f,-490.3f};
// The 6600's side keys run up beside the screen on the phone. Here they start under it, moved in along the body.
constexpr KeyTrace nokia6600SideMap{1.385f,0.097f,-120.4f,0,1.385f,-398.9f};
// The 7610's photo leans by about a degree, taken out against the screen's edges.
constexpr KeyTrace nokia7610Map{0.537f,-0.01235f,-114,0.0106f,0.537f,-572.4f};
inline TracedKeys nokia3650Trace() {
    // Both halves are alike about the ring's middle, x 200 in the photo.
    constexpr KeyTrace m=nokia3650Map;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(24);
    k[2]=m.outline({{132.5f,366.5f},{133.8f,364.4f},{137.5f,363},{146,363.1f},{160,364.5f},{172,365.6f},{177.5f,366.4f},
                    {180.8f,369},{184,374.2f},{186,377.8f},{184.6f,379.5f},{180,379.6f},{165,377.8f},{152,375},{141,371.4f},
                    {135,368.6f}},160,370);
    k[0]=m.circle(126.6f,391.5f,22.2f);
    k[6]=m.circle(117.8f,423,15.2f);
    k[4]=m.outline({{184.6f,497.5f},{187.8f,491},{193.2f,483.8f},{200,480.4f},{206.8f,483.8f},{212.2f,491},
                    {215.4f,497.5f},{212.4f,501.1f},{200,502},{187.6f,501.1f}},200,493);
    k[21]=m.outline({{161,445.8f,5},{170,450.4f},{176.5f,455.5f},{179.3f,461.5f},{177,467},{171,473},{163.3f,478,5},
                     {159.6f,470},{158.3f,461},{159,452}},167,462);
    // Outer edges on the ring, r 73.6 about 200,460.5.
    k[12]=m.outline({{136.3f,423.7f,2},{141.3f,416.1f},{147.5f,408.9f},{154.3f,402.8f,2},{161.5f,411.5f},{167.8f,421.3f,5},
                     {156.5f,433.8f,5},{146.5f,429}},152,419);
    k[13]=m.outline({{126.4f,459.5f,2},{127.1f,450.2f},{129.1f,440.7f},{132.2f,431.9f,2},{143,436.5f},{153.8f,442.3f,5},
                     {151.3f,450},{150.2f,458.7f,5},{138,459}},139,449);
    k[14]=m.outline({{134.8f,494.6f,2},{131,486},{128.2f,476.7f},{126.7f,467.4f,2},{138,466.8f},{150.6f,466.6f,5},
                     {152.4f,474},{155.6f,481.8f,5},{145,488}},139,479);
    k[15]=m.outline({{159.4f,521.9f,2},{151.9f,516.2f},{145,509.4f},{139.1f,501.9f,2},{149,496},{159.8f,489.6f,5},
                     {165,495.8f},{171.8f,501.8f,5},{165.5f,512}},156,506);
    k[16]=m.outline({{194.5f,533.9f,2},{185.2f,532.6f},{175.8f,530},{167.1f,526.3f,2},{173,515.5f},{179.4f,505.2f,5},
                     {187,508},{195.2f,509.4f,5},{195,522}},184,521);
    constexpr int pairs[9][2]={{2,3},{0,1},{6,5},{21,23},{12,22},{13,20},{14,19},{15,18},{16,17}};
    for(const auto& pair:pairs)k[pair[1]]=keyMirrored(k[pair[0]],176);
    t.padX=176;t.padY=107.4f;t.padR=48.5f;t.padInner=17;
    t.pad={7,8,9,10,11};
    // The body as far as its rounded foot, and the ring.
    t.body.push_back(m.outline({{60,340,0},{93,380},{95.5f,440},{101,480},{112,512},{128,536},{150,556},{200,572},
                                {250,556},{272,536},{288,512},{299,480},{304.5f,440},{307,380},{340,340,0}},200,440));
    t.body.push_back(m.circle(200,460.5f,137.6f));
    return t;
}
inline TracedKeys nokia6600Trace() {
    constexpr KeyTrace m=nokia6600Map,s=nokia6600SideMap;
    constexpr float gap=2,round=1;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(24);
    k[0]=s.outline({{70,292.6f,3},{75.5f,293.6f,3},{81,305},{86.5f,322},{90.2f,338},{92,350,4},{73,343.6f,6},{71,325}},
                   79,332);
    k[4]=s.outline({{72.6f,355,5},{93.2f,360.4f,5},{95,372},{97.4f,392},{99.6f,411.3f,6},{78,400,8},{74.5f,378}},86,382);
    k[6]=s.outline({{80.8f,413,4},{99.8f,419.3f,6},{102.4f,433},{106.4f,447.6f,6},{95,443},{86.4f,433}},94,430);
    k[1]=keyMirrored(k[0],176);
    k[5]=keyMirrored(s.outline({{72.8f,355,6},{95,361.6f,4},{96.8f,377},{98.6f,392.8f,5},{88,388.5f},{79.5f,379.5f},
                                {74.6f,368}},86,373),176);
    // One white field: the soft keys and four rows that bow down in the middle, narrowing to the foot.
    const auto field=m.field({{102.3f,364.6f,1},{124,372.6f},{143,379},{153.6f,385},{159.6f,394.6f},{163.5f,411.6f,0},
                              {181,413.2f},{200,413.7f},{219,413.2f},{236.5f,411.6f,0},{240.4f,394.6f},{246.4f,385},
                              {257,379},{276,372.6f},{297.7f,364.6f,1},{293.6f,398},{289.4f,426},{284.2f,455},
                              {278.6f,484},{273.6f,500.5f},{265.5f,512.5f},{252,519.8f},{226,526.2f},{200,527.8f},
                              {174,526.2f},{148,519.8f},{134.5f,512.5f},{126.4f,500.5f},{121.4f,484},{115.8f,455},
                              {110.6f,426},{106.4f,398}});
    const auto left=m.line({{168,396},{163.5f,411.6f,0},{167,440.3f},{170.3f,469},{173,498},{174.6f,530}});
    const auto right=keyMirrored(left,176);
    const auto soft=m.line({{102,396.3f},{118,402},{135,406.7f},{150,410},{166,412.4f}});
    const auto softRight=keyMirrored(soft,176);
    const auto r2=m.line({{106,424.4f},{135,433.6f},{167,440.2f},{200,442.5f},{233,440.2f},{265,433.6f},{294,424.4f}});
    const auto r3=m.line({{111.5f,453.2f},{140,462.6f},{170.3f,469.2f},{200,471.6f},{229.7f,469.2f},{260,462.6f},
                          {288.5f,453.2f}});
    const auto r4=m.line({{117.5f,482.2f},{145,491.6f},{173,498.2f},{200,500.6f},{227,498.2f},{255,491.6f},{282.5f,482.2f}});
    constexpr float at[14][2]={{130,389},{270,389},{135,418},{200,428},{265,418},{140,448},{200,457},{260,448},
                               {146,477},{200,486},{254,477},{150,506},{200,514},{250,506}};
    constexpr int button[14]={2,3,12,13,14,15,16,17,18,19,20,21,22,23};
    for(int i=0;i<14;++i)
        k[button[i]]=m.key(field,{&left,&right,&soft,&softRight,&r2,&r3,&r4},at[i][0],at[i][1],gap,round);
    t.padX=176;t.padY=1.385f*391-490.3f;t.padR=29.5f;t.padInner=12;
    t.pad={7,8,9,10,11};
    // The dark body, and the white front down to the soft keys.
    t.body.push_back(m.outline({{40,340,0},{68,390},{74,440},{85,490},{93,520},{104,541},{122,553},{160,559},{200,560},
                                {240,559},{278,553},{296,541},{307,520},{315,490},{326,440},{332,390},{360,340,0}},200,450));
    t.body.push_back(m.outline({{97.5f,340,0},{99.5f,352},{102.2f,364.4f},{112,400},{150,425},{200,428},{250,425},
                                {288,400},{297.8f,364.4f},{300.5f,352},{302.5f,340,0}},200,380));
    return t;
}
inline TracedKeys nokia7610Trace() {
    constexpr KeyTrace m=nokia7610Map;
    constexpr float gap=2.6f,round=1.5f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(24);
    // One field with a rounded lower left corner, cut by lines that all run through the whole pad.
    const auto field=m.field({{241,1067,2},{241.5f,1160},{243.5f,1250},{250,1335},{264,1405},{287,1457},{322,1502},
                              {366,1540},{412,1567},{462,1582},{530,1588},{600,1586},{690,1574},{780,1562},{880,1540,4},
                              {883,1450},{886,1300},{888.5f,1180},{890,1055,2},{813,1056.5f},{560,1061}});
    const auto dark=m.line({{311,1062},{318,1110},{328,1160},{341,1215},{352,1270},{366,1312},{382,1345},{406,1376},
                            {440,1400},{490,1418},{545,1425},{600,1419},{680,1409},{745,1399},{888,1378}});
    const auto red=m.line({{813.5f,1055},{808.5f,1100},{802.5f,1150},{794,1210},{783,1260},{770,1312},{756,1370},{745,1402},
                           {729,1448},{712,1492},{695,1535},{675,1580}});
    const auto middle=m.line({{676,1058},{673,1100},{668,1150},{658,1195},{645,1246},{626,1298},{603,1342},{579,1386},
                              {550,1425},{518,1461},{480,1497},{437,1539},{395,1573}});
    const auto foot=m.line({{318,1383},{330,1408},{346,1430},{372,1456},{410,1479},{460,1492},{520,1498},{600,1497},
                            {710,1485},{800,1467},{888,1450}});
    const auto edit=m.line({{254,1405},{320,1379},{382,1344},{442,1296},{474,1261},{496,1226}});
    const auto call=m.line({{238,1236},{290,1227},{341,1214},{400,1200},{438,1183},{471,1156}});
    const auto pad=m.line({{455,1060},{460,1106},{468,1156},{479,1196},{496,1227},{520,1243},{555,1251},{595,1252},
                           {646,1246}});
    const auto r2=m.line({{443,1295},{466,1316},{500,1331},{545,1339},{603,1337},{690,1323},{770,1307},{830,1297},
                          {888,1286}});
    const auto clear=m.line({{668,1155},{735,1143},{803,1130}}),end=m.line({{645,1247},{720,1230},{790,1216},{888,1192}});
    constexpr float at[18][2]={{290,1130},{845,1130},{395,1120},{735,1105},{418,1240},{735,1190},{303,1300},{560,1295},
                               {710,1280},{835,1245},{520,1375},{680,1365},{820,1335},{430,1430},{640,1455},{810,1420},
                               {350,1490},{580,1540}};
    for(int i=0;i<19;++i) {
        const int n=i<7 ? i : i+5;
        const float x=i<18 ? at[i][0] : 790,y=i<18 ? at[i][1] : 1520;
        k[n]=m.key(field,{&dark,&red,&middle,&foot,&edit,&call,&pad,&r2,&clear,&end},x,y,gap,round);
    }
    // The plate round the controller has the same edges.
    t.body.push_back(m.key(field,{&dark,&red,&middle,&foot,&edit,&call,&pad,&r2,&clear,&end},567,1160,gap,round));
    t.body.push_back(m.outline({{130,1000,0},{140,1250},{152,1380},{180,1470},{225,1545},{290,1595},{370,1625},{460,1640},
                                {600,1640},{960,1600,0},{960,1000,0}},500,1300));
    const auto at0=m.at(567,1160);
    t.padX=at0.x;t.padY=at0.y;t.padR=43.5f;t.padInner=24.5f;
    t.pad={7,8,9,10,11};
    return t;
}
// The rest of the Series 60 phones, each traced the same way with its middle on the strip's.
constexpr KeyTrace nokia6630Map{1.45f,0,-111.825f,0,1.45f,-538.5f},nokia6680Map{1.17f,0,-156.865f,0,1.17f,-490.5f};
constexpr KeyTrace nokia7650Map{2,0,-226,0,2,-608};
constexpr KeyTrace nokiaN70Map{0.84f,0,-55.42f,0,0.84f,-610.5f},nokiaN72Map{0.272f,0,-79,0,0.272f,-598};
constexpr KeyTrace nokiaN90Map{2.6f,0,-345.3f,0,2.6f,-882},nokiaE61Map{0.43f,0,-10.24f,0,0.43f,-588.5f};
constexpr KeyTrace nokiaN93Map{4.1f,0,-561.55f,0,4.1f,-1394};
// The N95s' keypads slide out from under the front, so each has a second map that puts them right below it.
constexpr KeyTrace nokiaN95Map{2.6f,0,-280,0,2.6f,-901},nokiaN95KeypadMap{2.6f,0,-283.9f,0,2.6f,-935};
constexpr KeyTrace nokiaN95BlackMap{2.35f,0,-229.295f,0,2.35f,-856.5f},nokiaN95BlackKeypadMap{2.35f,0,-229.295f,0,2.35f,-884};

// A controller that isn't round, w by h photo pixels either side of its middle, with a sw by sh select key.
inline void tracedPadShape(TracedKeys& t, const KeyTrace& m, float x, float y, float w, float h, float power, float sw,
                           float sh, float selectPower) {
    t.nav=m.oval(x,y,w,h,power);t.select=m.oval(x,y,sw,sh,selectPower);
    t.padX=t.nav.cx;t.padY=t.nav.cy;
    t.padR=std::max(w,h)*m.a;t.padInner=std::min(sw,sh)*m.a;
    t.pad={7,8,9,10,11};
}
// The twelve number keys, cut from a field between two columns and rows of lines.
inline void tracedNumbers(TracedKeys& t, const KeyTrace& m, const KeyCurve& field, std::initializer_list<const KeyCurve*> lines,
                          const float (&at)[12][2], float gap, float round) {
    for(int i=0;i<12;++i)t.keys[12+i]=m.key(field,lines,at[i][0],at[i][1],gap,round);
}
inline TracedKeys nokia6630Trace() {
    constexpr KeyTrace m=nokia6630Map;
    constexpr float c=198.5f,gap=2.4f,round=1.5f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(24);
    // The keypad: one shield with the controller's plate bulging out of its top.
    const auto field=m.field(keyBothSides({{c,374.4f},{183,375.8f},{166.3f,380.4f,0},{117,380.4f,2},{118.2f,407},{120.6f,438},
                                           {123.4f,468},{125.6f,497},{127,516.5f,4},{137,524},{152,531.6f},{171,538.4f},{c,541.4f}},c));
    const auto left=m.line({{166.3f,379},{165.4f,404},{166,430},{167.6f,460},{169.2f,487},{171,514},{172.6f,541}});
    const auto right=keyMirrored(left,176);
    auto row=[&](const KeyCurve& half) {return m.line(keyBothSides(half,c));};
    const auto r1=row({{116,407.2f},{140,418.4f},{166,430},{180,437.4f},{c,441}}),r2=row({{119,440.4f},{142,450.6f},{167.6f,459.8f},{c,464.6f}});
    const auto r3=row({{122,469.4f},{145,478.6f},{169.2f,486.8f},{c,490.4f}}),r4=row({{124,497.2f},{147,506},{171,512.6f},{c,515.8f}});
    tracedNumbers(t,m,field,{&left,&right,&r1,&r2,&r3,&r4},{{142,430},{c,452},{255,430},{145,460},{c,477},{252,460},
                  {147,487},{c,502},{250,487},{150,516},{c,528},{247,516}},gap,round);
    k[2]=m.key(field,{&left,&right,&r1},140,400,gap,round);
    k[3]=keyMirrored(k[2],176);
    t.nav=m.key(field,{&left,&right,&r1},c,408,gap,round);
    t.select=m.circle(c,408,14);
    t.padX=176;t.padY=m.at(c,408).y;t.padR=46;t.padInner=14;
    t.pad={7,8,9,10,11};
    // A leaf down either side, Call over Menu, and End over C and Edit.
    const auto leaf=m.field({{93,374.4f},{97.2f,376.8f},{101,382.4f},{103.4f,391},{105,410},{106.6f,437},{109,470},{111.8f,499,2.5f},
                             {104.6f,492.4f},{96.4f,478},{89,461.4f},{83.4f,441},{81,420},{82,404},{85.4f,390},{89.2f,378.6f}});
    const auto call=m.line({{78,414.6f},{94,423},{109,431.8f}}),edit=m.line({{84,462.6f},{114,462.6f}});
    k[0]=m.key(leaf,{&call},95,405,gap,round);
    k[4]=m.key(leaf,{&call},97,450,gap,round);
    k[1]=keyMirrored(k[0],176);
    k[5]=keyMirrored(m.key(leaf,{&call,&edit},97,450,gap,round),176);
    k[6]=keyMirrored(m.key(leaf,{&edit},103,475,gap,round),176);
    // The body, wider than the strip until its rounded foot.
    t.body.push_back(m.outline(keyBothSides({{c,300},{62,300,0},{62,380},{61.6f,420},{67,455},{81,487},{103,517},{133,541},{165,553.6f},{c,557.6f}},c),c,420));
    return t;
}
inline TracedKeys nokia6680Trace() {
    constexpr KeyTrace m=nokia6680Map;
    constexpr float c=284.5f,gap=2.2f,round=1.3f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(24);
    const auto field=m.field(keyBothSides({{c,442.6f},{230,441.8f},{178.6f,440.2f,2},{178.6f,530},{179.2f,628.6f,2},{205,641},{245,650},{c,653.2f}},c));
    const auto ring=m.loop(c,482.6f,44.4f,44.4f,2);
    const auto left=m.line({{245.6f,512},{245.6f,585},{246.4f,653}}),right=keyMirrored(left,176);
    const auto r1=m.line({{176,496.4f},{205,507.4f},{234,513.8f},{268,518}}),r1Right=keyMirrored(r1,176);
    auto row=[&](const KeyCurve& half) {return m.line(keyBothSides(half,c));};
    const auto r2=row({{176,529},{205,540.4f},{245.6f,549},{c,552}}),r3=row({{176,564.4f},{205,575.6f},{245.6f,583.8f},{c,586.6f}});
    const auto r4=row({{176,599},{205,610.4f},{246,618.8f},{c,621.8f}});
    tracedNumbers(t,m,field,{&ring,&r1,&r1Right,&left,&right,&r2,&r3,&r4},{{210,525},{c,538},{359,525},{210,559},{c,568},{359,559},
                  {210,594},{c,603},{359,594},{210,627},{c,637},{359,627}},gap,round);
    k[2]=m.key(field,{&ring,&r1,&r1Right},200,475,gap,round);
    k[3]=keyMirrored(k[2],176);
    t.padX=176;t.padY=m.at(c,482.6f).y;t.padR=48;t.padInner=15;
    t.pad={7,8,9,10,11};
    // The dark strip down either side.
    const auto side=m.field({{150,421,1.5f},{162,427.6f},{171,433.4f},{175.4f,440,4},{175.4f,530},{176.4f,627.4f,2},{164,619},{149.8f,607,16}});
    const auto call=m.line({{146,512.6f},{163,520.8f},{179,529.4f}}),edit=m.line({{146,560.4f},{163,568.6f},{179,577.4f}});
    k[0]=m.key(side,{&call},163,475,gap,round);
    k[4]=m.key(side,{&call},163,565,gap,round);
    k[1]=keyMirrored(k[0],176);
    k[5]=keyMirrored(m.key(side,{&call,&edit},163,545,gap,round),176);
    k[6]=keyMirrored(m.key(side,{&edit},163,595,gap,round),176);
    return t;
}
inline TracedKeys nokia7650Trace() {
    constexpr KeyTrace m=nokia7650Map;
    constexpr float c=201;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(24);
    k[2]=m.outline({{146.2f,307.6f,2.5f},{172,308.8f},{199.8f,309.6f,2},{199.8f,323.2f,1.5f},{182,324.4f},{167,327},{154.6f,330.6f,2.5f},
                    {149.4f,320.6f}},172,316);
    k[3]=keyMirrored(k[2],176);
    k[4]=m.outline({{131.2f,328.4f,3},{141.4f,328.6f,6},{154.4f,356.6f,2.5f},{138.6f,364.6f,2.5f},{134.4f,346}},142,347);
    // The slide: a rocker for Call and End, and leaves that fan out from the middle column.
    k[0]=m.outline({{165,422.4f,5},{200.6f,422.4f,1},{200.6f,430.9f,1},{197.6f,432.4f},{195.4f,437},{193,439.8f},
                    {184,439.8f},{175,436.4f},{168.4f,430.4f}},183,430);
    k[1]=keyMirrored(k[0],176);
    k[6]=m.outline({{135.6f,424.4f},{137.2f,420.4f},{141.4f,419.3f},{149.4f,421.2f},{156,426.2f},{160,434.6f},{158.6f,438.4f},{152,437.8f},{143.4f,434.4f},
                    {137.6f,429.6f}},148,429);
    k[5]=keyMirrored(k[6],176);
    k[12]=m.outline({{137.8f,448},{139.4f,444.6f},{143.6f,443.9f},{152,444.6f},{159.6f,447.2f},{167,452},{173.4f,460.2f},{171.8f,462.4f},{160,461},{148,457.4f},{140.4f,452.8f}},156,453.4f);
    k[15]=m.outline({{140.6f,470.4f},{142.2f,467},{146.4f,466.3f},{154.6f,467},{162,469.6f},{169,474.4f},{175,482.6f},{173.4f,484.8f},{162,483.6f},{150.4f,480},{143,475.4f}},158,475.8f);
    k[18]=m.outline({{144.6f,493},{146.2f,489.6f},{150.4f,488.9f},{158.6f,489.6f},{165.6f,492.2f},{172,497},{177.2f,505},{175.6f,507.2f},{164.6f,506},{153.6f,502.4f},{146.8f,498}},161,498.4f);
    k[21]=m.outline({{150.2f,516},{151.8f,512.8f},{156,512.1f},{163.4f,512.8f},{170,515.4f},{175.6f,520},{179.6f,527.4f},{178,529.4f},{168,528.2f},{158.4f,524.8f},{152.2f,520.6f}},165,521);
    constexpr int mirrored[4][2]={{12,14},{15,17},{18,20},{21,23}};
    for(const auto& pair:mirrored)k[pair[1]]=keyMirrored(k[pair[0]],176);
    k[13]=m.outline(keyBothSides({{c,447.6f,0},{179,448,5},{184.4f,455.2f},{191.6f,459.6f},{c,461.6f}},c),c,454);
    k[16]=m.outline(keyBothSides({{c,469.6f,0},{180.4f,470,5},{185.6f,477.2f},{192.4f,481.6f},{c,483.6f}},c),c,476);
    k[19]=m.outline(keyBothSides({{c,491.8f,0},{181.8f,492.2f,5},{186.8f,499.2f},{193,503.6f},{c,505.6f}},c),c,498);
    k[22]=m.outline(keyBothSides({{c,513.8f,0},{183.3f,514.2f,5},{188,521.2f},{193.8f,525.6f},{c,527.6f}},c),c,520);
    t.padX=176;t.padY=m.at(c,341.8f).y;t.padR=35;t.padInner=15;
    t.pad={7,8,9,10,11};
    // The front with its rounded foot, the line round it, the black shield and the dish the stick sits in.
    t.body.push_back(m.outline(keyBothSides({{c,240},{112,240,0},{112.4f,330},{113.4f,396},{119.6f,405},{133,409.4f},{164,413.2f},{c,414.6f}},c),c,390));
    t.body.push_back(m.outline(keyBothSides({{c,240},{118,240,0},{125.4f,293},{131.2f,328},{138.4f,364},{141.4f,377},{147.6f,384.6f},{164,389.8f},{c,392.8f}},c),c,350));
    t.body.push_back(m.outline(keyBothSides({{c,250},{134,250,0},{138.4f,287},{145.2f,309},{153.6f,331},{163,348},{175,361.6f},{187,370.4f},{c,374.2f}},c),c,340));
    t.body.push_back(m.outline(keyBothSides({{c,326},{181,327.4f},{155.6f,333.2f,2},{164.4f,347},{176,359.6f},{187.6f,368},{c,371.4f}},c),c,355));
    // The slide between its rails.
    t.body.push_back(m.outline(keyBothSides({{c,400},{126.4f,400,0},{126.4f,545,0},{c,545}},c),c,480));
    return t;
}
inline TracedKeys nokiaN70Trace() {
    constexpr KeyTrace m=nokiaN70Map;
    constexpr float c=275.5f,gap=2.6f,round=1.5f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(25);
    const auto field=m.field(keyBothSides({{c,744.6f},{210,746.8f},{145,750.4f},{74.4f,757,38},{74.4f,1063.6f,24},{145,1076.8f},{210,1084.4f},{c,1086.8f}},c));
    const auto ring=m.loop(c,810.6f,77,73,3.5f);
    auto row=[&](const KeyCurve& half) {return m.line(keyBothSides(half,c));};
    const auto soft=row({{72,808.4f},{140,811.6f},{210,814},{c,815}}),r1=row({{72,860.8f},{117,867.4f},{160,872.4f},{215,877},{c,880}});
    const auto c0=m.line({{118,864},{118,1075}}),c1=m.line({{223,872},{223,1088}});
    const auto c3=keyMirrored(c0,176),c2=keyMirrored(c1,176);
    const auto r2=row({{118,921},{170,925.4f},{223,928.2f},{c,929.4f}}),r3=row({{118,975},{170,979.6f},{223,982.4f},{c,983.6f}});
    const auto r4=row({{118,1030},{170,1034.6f},{223,1037.2f},{c,1038.2f}});
    const auto side=m.line({{72,966},{118,973.6f}}),sideRight=keyMirrored(side,176);
    auto key=[&](float x,float y) {
        return m.key(field,{&ring,&c0,&c1,&c2,&c3,&soft,&r1,&r2,&r3,&r4,&side,&sideRight},x,y,gap,round);
    };
    constexpr float at[12][2]={{170,900},{c,905},{381,900},{170,950},{c,955},{381,950},{170,1007},{c,1010},{381,1007},{170,1058},{c,1062},{381,1058}};
    for(int i=0;i<12;++i)k[12+i]=key(at[i][0],at[i][1]);
    k[2]=key(140,785);k[0]=key(140,840);k[4]=key(95,915);k[6]=key(95,1010);
    k[3]=keyMirrored(k[2],176);k[1]=keyMirrored(k[0],176);k[24]=keyMirrored(k[4],176);k[5]=keyMirrored(k[6],176);
    tracedPadShape(t,m,c,810.6f,66,63.6f,3.6f,28.5f,23.6f,3.6f);
    t.body.push_back(m.outline(keyBothSides({{c,742.8f},{210,745},{145,748.6f},{72.6f,755.2f,40},{72.6f,1065.2f,26},{145,1078.6f},{210,1086.2f},{c,1088.6f}},c),c,900));
    t.body.push_back(m.oval(c,810.6f,55,50.4f,3.6f));
    return t;
}
inline TracedKeys nokiaN72Trace() {
    constexpr KeyTrace m=nokiaN72Map;
    constexpr float c=937.5f,gap=2.4f,round=1.2f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(25);
    const auto field=m.field(keyBothSides({{c,2250},{416,2250,4},{416,3112,12},{476,3124},{700,3160},{c,3172}},c));
    const auto ring=m.loop(c,2419,205,194,6);
    auto row=[&](const KeyCurve& half) {return m.line(keyBothSides(half,c));};
    const auto soft=m.line({{400,2416},{1475,2416}}),r1=m.line({{400,2580},{1475,2580}});
    const auto c1=m.line({{761,2560},{761,3185}}),c2=keyMirrored(c1,176);
    const auto r2=row({{400,2726},{560,2732},{761,2740},{c,2742}}),r3=row({{400,2858},{560,2872},{761,2890},{c,2895}});
    const auto r4=row({{400,2988},{560,3006},{761,3028},{c,3034}});
    auto key=[&](float x,float y) {return m.key(field,{&ring,&c1,&c2,&soft,&r1,&r2,&r3,&r4},x,y,gap,round);};
    constexpr float at[12][2]={{590,2650},{c,2670},{1285,2650},{590,2800},{c,2815},{1285,2800},{590,2935},{c,2960},{1285,2935},{590,3070},{c,3100},{1285,3070}};
    for(int i=0;i<12;++i)k[12+i]=key(at[i][0],at[i][1]);
    k[2]=key(560,2330);k[0]=key(560,2500);
    k[3]=keyMirrored(k[2],176);k[1]=keyMirrored(k[0],176);
    // Menu and Edit are the foot of the silver band's left side, Music and Clear of its right.
    k[4]=m.outline({{301,2590,1.5f},{405,2590,1.5f},{405,2861,1.5f},{299.6f,2847,1.5f}},354,2715);
    k[6]=m.outline({{299.4f,2860,1.5f},{405,2874,1.5f},{405,3117,12},{430,3121,1.5f},{390,3151,1.5f},{299.4f,3134,24}},352,2985);
    k[24]=keyMirrored(k[4],176);k[5]=keyMirrored(k[6],176);
    tracedPadShape(t,m,c,2414,139,134,9,70,72,3);
    // The band's sides above the keys, then its foot, and the controller's silver frame.
    t.body.push_back(m.outline({{302,2100,0},{405,2100,0},{405,2578,1.5f},{302,2578,1.5f}},355,2300));
    t.body.push_back(keyMirrored(t.body[0],176));
    t.body.push_back(m.outline(keyBothSides({{c,3180},{700,3168},{470,3132.6f},{432,3121.4f,1.5f},{394,3152,1.5f},{420,3161},{600,3195},{c,3222}},c),c,3201));
    t.body.push_back(m.oval(c,2419,193,182,6));
    return t;
}
inline TracedKeys nokiaN90Trace() {
    constexpr KeyTrace m=nokiaN90Map;
    constexpr float c=200.5f,gap=2.8f,round=1.5f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(24);
    // The keys either side curve round the controller, whose housing narrows into the middle column.
    const auto field=m.field(keyBothSides({{c,350},{180,349.4f},{160,347.4f},{137.4f,344.8f,1},{139.4f,368},{141.2f,394},{142,420},{142,498},{143.8f,507},
                                           {150,513},{162,514.8f},{c,515.8f}},c));
    const auto spine=m.curve(keyBothSides({{c,342.6f},{190,344.4f},{180,350.4f},{172.8f,361},{170.8f,372.6f},{173,386},{177,399.6f},{179,412},{179.6f,430},{179.6f,492},
                                           {182,501.6f},{189,507.2f},{c,508.6f}},c),true);
    auto closed=spine;
    closed.push_back(spine.front());
    auto row=[&](const KeyCurve& half) {return m.line(keyBothSides(half,c));};
    const auto soft=row({{135,368.6f},{155,371},{175,373},{c,374}}),call=row({{138,394.8f},{160,396.8f},{180,398},{c,398.4f}});
    const auto r1=row({{138,418.4f},{160,419.4f},{180,420.4f},{c,420.8f}}),r2=row({{138,440},{160,441.2f},{180,442.4f},{c,442.8f}});
    const auto r3=row({{138,462},{160,463.2f},{180,464.2f},{c,464.6f}}),r4=row({{138,483.8f},{160,485.4f},{180,486.4f},{c,486.8f}});
    const auto foot=m.line({{c,500},{c,520}}),under=row({{165,380},{174.6f,391.6f},{186,399.6f},{c,402.4f}});
    auto side=[&](float x,float y) {return m.key(field,{&closed,&soft,&call,&r1,&r2,&r3,&r4,&foot},x,y,gap,round);};
    auto middle=[&](float y) {return m.key(spine,{&under,&r1,&r2,&r3,&r4},c,y,gap,round);};
    k[2]=side(155,360);k[0]=side(155,383);k[6]=side(160,408);
    k[3]=keyMirrored(k[2],176);k[1]=keyMirrored(k[0],176);k[5]=keyMirrored(k[6],176);
    k[4]=middle(412);
    constexpr float rows[4]={431,453,475,497};
    for(int j=0;j<4;++j) {
        k[12+3*j]=side(160,rows[j]);
        k[13+3*j]=middle(rows[j]);
        k[14+3*j]=keyMirrored(k[12+3*j],176);
    }
    t.padX=176;t.padY=m.at(c,372.6f).y;t.padR=65;t.padInner=28;
    t.select=m.oval(c,373,10.4f,10.4f,3.4f);
    t.pad={7,8,9,10,11};
    // The pod up to the screen, and the housing.
    t.body.push_back(m.outline(keyBothSides({{c,300},{133,300,0},{135,325},{137.4f,345},{140,370},{141.6f,395},{142.2f,420},{142,498},{143.8f,507},{150,513},
                                             {162,514.8f},{c,515.8f}},c),c,430));
    t.body.push_back(KeyOutline(spine,176,m.at(c,430).y));
    return t;
}
inline TracedKeys nokiaE61Trace() {
    constexpr KeyTrace m=nokiaE61Map;
    constexpr float c=768;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(50);
    k[2]=m.outline({{122,1387,5},{300,1386},{480,1387,3},{471.6f,1408},{469,1440},{469,1476,3},{300,1475},{122,1473,3}},290,1430);
    k[0]=m.outline({{122,1503,4},{300,1505},{469,1507,3},{471,1550},{477,1582},{489,1612,3},{330,1610},{225,1606},{178,1596},{146,1570},{127,1536}},290,1555);
    k[4]=m.outline({{634,1384,3},{622,1406},{617,1440},{616,1500},{619,1560},{625,1590},{636,1614,3},{565,1613},{533,1606},{511,1584},{504,1550},{503,1450},
                    {510,1412},{530,1391},{560,1384}},560,1500);
    // Ten columns of letters. The outer ones widen to the body's edge and their ends curve.
    constexpr float left[5]={62,218,357,500,638},right[5]={195,336,475,616,758};
    constexpr float top[3]={1646,1829,2008},bottom[3]={1810,1988,2167};
    for(int row=0;row<3;++row)for(int col=0;col<5;++col) {
        const float x=(left[col]+right[col])*0.5f,y=(top[row]+bottom[row])*0.5f;
        auto& o=k[12+10*row+col];
        if(!row && !col)
            o=m.outline({{64,1622,4},{92,1621},{122,1636},{152,1645},{195,1646,4},{195,1810,4},{62,1810,4}},x,y);
        else o=m.outline({{left[col],top[row],5},{right[col],top[row],5},{right[col],bottom[row],4},{left[col],bottom[row],4}},x,y);
        k[21+10*row-col]=keyMirrored(o,320);
    }
    constexpr float footLeft[4]={0,222,366,508},footRight[4]={0,347,486,626};
    k[6]=m.outline({{64,2185,4},{205,2185,5},{205,2307,4},{160,2302},{112,2282},{80,2247}},140,2240);
    for(int i=1;i<4;++i) {
        k[41+i]=m.outline({{footLeft[i],2186,5},{footRight[i],2186,5},{footRight[i],2310,4},{footLeft[i],2310,4}},(footLeft[i]+footRight[i])*0.5f,2248);
        k[49-i]=keyMirrored(k[41+i],320);
    }
    k[49]=keyMirrored(k[6],320);
    k[45]=m.outline({{646,2186,5},{890,2186,5},{890,2310,4},{646,2310,4}},c,2248);
    k[3]=keyMirrored(k[2],320);k[1]=keyMirrored(k[0],320);k[5]=keyMirrored(k[4],320);
    tracedPadShape(t,m,c,1499,122,108,4,60,60,3.6f);
    // The body's rounded foot, and the plate the stick stands on.
    t.body.push_back(m.oval(c,1499,132,113,5));
    return t;
}
inline TracedKeys nokiaN93Trace() {
    constexpr KeyTrace m=nokiaN93Map;
    constexpr float c=195.5f,gap=3.2f,round=2;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(25);
    const auto top=m.field(keyBothSides({{c,350.4f},{150.2f,350.8f,12},{150.2f,391,12},{c,391.4f}},c));
    const auto ring=m.loop(c,370.9f,20.6f,21,3.2f),soft=m.line({{145,370.6f},{246,370.6f}});
    auto key=[&](float x,float y) {return m.key(top,{&ring,&soft},x,y,gap,round);};
    k[2]=key(160,360);k[0]=key(160,382);
    k[3]=keyMirrored(k[2],240);k[1]=keyMirrored(k[0],240);
    const auto strip=m.field(keyBothSides({{c,398.6f},{150.2f,398.9f,27},{150.2f,415.1f,27},{c,415.4f}},c));
    const auto s1=m.line({{170.8f,395},{170.8f,420}}),s2=m.line({{c,395},{c,420}}),s3=keyMirrored(s1,240);
    constexpr int four[4]={6,4,24,5};
    constexpr float x4[4]={160,183,208,231};
    for(int i=0;i<4;++i)k[four[i]]=m.key(strip,{&s1,&s2,&s3},x4[i],407,gap,round);
    const auto field=m.field(keyBothSides({{c,434.4f},{149.8f,434.9f,18},{149.6f,519.4f,38},{c,522}},c));
    const auto c1=m.line({{179.8f,430},{179.8f,526}}),c2=keyMirrored(c1,240);
    const auto r2=m.line({{145,456.6f},{246,456.6f}}),r3=m.line({{145,478.6f},{246,478.6f}}),r4=m.line({{145,500.4f},{246,500.4f}});
    tracedNumbers(t,m,field,{&c1,&c2,&r2,&r3,&r4},{{164,445},{c,445},{227,445},{164,467},{c,467},{227,467},{164,489},{c,489},{227,489},
                  {164,511},{c,511},{227,511}},gap,round);
    tracedPadShape(t,m,c,370.9f,19.8f,20.2f,3.2f,7.6f,7.6f,3.6f);
    // Two silver plates.
    t.body.push_back(m.outline(keyBothSides({{c,343.8f},{141,345,32},{141,420.4f,36},{c,421.8f}},c),c,395));
    t.body.push_back(m.outline(keyBothSides({{c,427.2f},{140.8f,428.4f,32},{140.4f,524.4f,44},{c,527.8f}},c),c,524));
    // The recesses the keys lie in.
    t.body.push_back(KeyOutline(keyCornersRounded(top,true),240,m.at(c,371).y));
    t.body.push_back(KeyOutline(keyCornersRounded(strip,true),240,m.at(c,407).y));
    t.body.push_back(KeyOutline(keyCornersRounded(field,true),240,m.at(c,480).y));
    return t;
}
// The N95 and its 8GB model: a pod whose soft and call keys wrap round the two plates beside the controller, then the
// number keys on the slide.
inline TracedKeys nokiaN95Trace(bool black) {
    const KeyTrace m=black ? nokiaN95BlackMap : nokiaN95Map,n=black ? nokiaN95BlackKeypadMap : nokiaN95KeypadMap;
    constexpr float gap=2.8f,round=1.5f;
    const float c=black ? 199.7f : 200;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(25);
    const auto pod=black ? m.field(keyBothSides({{c,367},{101.2f,368,32},{101.2f,423,38},{c,428.8f}},c))
                         : m.field(keyBothSides({{c,352.2f},{116.4f,353.2f,38},{116.4f,424.6f,46},{c,428.8f}},c));
    const auto plates=keyCornersRounded(black ? m.field(keyBothSides({{c,380.4f},{123,381.2f,17},{123,409.6f,19},{c,413}},c))
                                              : m.field(keyBothSides({{c,360},{135.8f,360.8f,26},{135.8f,410.6f,27},{c,413.6f}},c)),true);
    // Each half's cuts start on the far side.
    auto from=[&](float x) {
        KeyCurve line=plates;
        size_t first=0;
        for(size_t i=0;i<line.size();++i)if((line[i].x-line[first].x)*(x<c ? 1 : -1)>0)first=i;
        std::rotate(line.begin(),line.begin()+first,line.end());
        line.push_back(line.front());
        return line;
    };
    const float ny=black ? 397.6f : 386.6f,nw=black ? 29.4f : 28.4f,nh=black ? 34 : 29;
    const auto rim=from(130),ring=m.loop(c,ny,nw,nh,black ? 4.6f : 5,0),middle=m.line({{c,340},{c,440}});
    const auto call=black ? m.line({{98,391.4f},{127,391.4f}}) : m.line({{112,390.6f},{140,390.6f}});
    const auto edit=black ? m.line({{131.8f,406},{131.8f,430}}) : m.line({{145.6f,406},{145.6f,432}});
    auto key=[&](float x,float y) {return m.key(pod,{&middle,&rim,&ring,&call,&edit},x,y,gap,round);};
    k[2]=black ? key(112,380) : key(126,375);
    k[0]=black ? key(112,403) : key(126,400);
    k[6]=black ? key(152,417) : key(162,420);
    k[4]=m.key(plates,{&middle,&ring},black ? 147 : 154,black ? 396 : 387,gap,round);
    constexpr int pairs[4][2]={{2,3},{0,1},{6,5},{4,24}};
    for(const auto& pair:pairs)k[pair[1]]=keyMirrored(k[pair[0]],240);
    tracedPadShape(t,m,c,ny,black ? 28.2f : 27.6f,black ? 29.8f : 28.2f,black ? 4.4f : 4.8f,black ? 14.6f : 11.8f,black ? 14.4f : 11.8f,4);
    const float d=black ? 199.7f : 201.5f;
    const auto field=black ? n.field(keyBothSides({{d,461.8f},{160,460.2f},{116.6f,456.6f,3},{116.4f,564,38},{171,566.8f},{d,567.8f}},d))
                           : n.field(keyBothSides({{d,452.4f},{165,451.4f},{125.2f,448.6f,3},{125.2f,546.4f,36},{172,548.8f},{d,549.6f}},d));
    auto row=[&](float edge,float at,float mid) {
        return n.line(keyBothSides({{black ? 112.f : 121.f,edge},{black ? 171.f : 175.4f,at},{d,mid}},d));
    };
    const auto c1=black ? n.line({{171.2f,450},{171.2f,575}}) : n.line({{175.6f,444},{175.6f,555}}),c2=keyMirrored(c1,240);
    const auto r2=black ? row(484.4f,489,490) : row(473.8f,477.8f,478.8f),r3=black ? row(509.2f,513.2f,514.2f) : row(496,500,501);
    const auto r4=black ? row(534.2f,538,539) : row(518.4f,522.2f,523.2f);
    const float x1=black ? 143.f : 150.f,y1=black ? 473.f : 463.f,step=black ? 25.f : 22.5f;
    for(int j=0;j<12;++j)
        k[12+j]=n.key(field,{&c1,&c2,&r2,&r3,&r4},d+(j%3-1)*(d-x1),y1+j/3*step+(j%3==1 ? 3 : 0),gap,round);
    // The pod's rim, the front's bowed foot and the keypad.
    t.body.push_back(KeyOutline(keyCornersRounded(pod,true),240,m.at(c,ny).y));
    t.body.push_back(black ? m.outline(keyBothSides({{c,300},{60,300,0},{60,430,0},{140,436.6f},{c,438.6f}},c),c,400)
                           : m.outline(keyBothSides({{c,300},{70,300,0},{70,426,0},{140,432.6f},{c,434.6f}},c),c,400));
    t.body.push_back(KeyOutline(keyCornersRounded(field,true),240,n.at(d,500).y));
    return t;
}
// The four keys the N95 slides out beside its screen, on one dark panel.
constexpr int nokiaN95MediaWidth=98;
inline void nokiaN95MediaKeys(TracedKeys& t) {
    constexpr KeyTrace m{1,0,0,0,1,0};
    const auto panel=m.field({{nokiaN95MediaWidth-9,12,12},{nokiaN95MediaWidth-9,468,12},{20,468,14},{11,240},{20,12,14}});
    const auto a=m.line({{2,125},{96,125}}),b=m.line({{2,240},{96,240}}),c=m.line({{2,355},{96,355}});
    for(int i=0;i<4;++i)t.keys[12+i]=m.key(panel,{&a,&b,&c},52,68+115*float(i),2.4f,2);
}

// The Series 60 phones' profiles: strip units, two per LCD pixel except the N90's one.
struct S60Layout {
    DeviceButton buttons[50]{};
    TracedKeys traced;
    DeviceControlProfile profile{};
    explicit S60Layout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        static const char* const names[]={"Call","End","Left soft key","Right soft key","Menu","Clear","Edit",
            "Up","Down","Left","Right","Select","1","2","3","4","5","6","7","8","9","*","0","#","Multimedia"};
        static const char* const e61[]={"Q","W","E","R","T","Y","U","I","O","P","A","S","D","F","G","H","J","K","L","Backspace",
            "Z","X","C","V","B","N","M",",",".","Enter","Shift","&","@","Space","'","Ctrl","Shift","Chr"};
        static const char* const media[]={"Next","Play or pause","Stop","Previous"};
        const bool e=style==S::nokiaE61,twist=style==S::nokiaN93Twist;
        const bool black=style==S::nokiaN95Black || style==S::nokiaN95BlackMedia;
        const bool sideways=style==S::nokiaN95Media || style==S::nokiaN95BlackMedia;
        int width=352,height=0,shown=0;           // rows above a keyboard that slides or folds away
        switch(style) {
            case S::nokia3650: traced=nokia3650Trace();height=330;break;
            case S::nokia6600: traced=nokia6600Trace();height=250;break;
            case S::nokia7610: traced=nokia7610Trace();height=292;break;
            case S::nokia6630: traced=nokia6630Trace();height=268;break;
            case S::nokia6680: traced=nokia6680Trace();height=276;break;
            case S::nokia7650: traced=nokia7650Trace();height=466;shown=218;break;
            case S::nokiaN70: traced=nokiaN70Trace();height=312;break;
            case S::nokiaN72: traced=nokiaN72Trace();height=290;break;
            case S::nokiaN90: traced=nokiaN90Trace();height=472;break;
            case S::nokiaE61: traced=nokiaE61Trace();width=640;height=412;shown=108;break;
            case S::nokiaN93: case S::nokiaN93Twist: traced=nokiaN93Trace();width=480;height=782;break;
            default: traced=nokiaN95Trace(black);width=480;height=black ? 460 : 504;shown=black ? 176 : 230;break;
        }
        profile={width,height,buttons,traced.keys.size(),{},0,{},style,0,style==S::nokiaN90 ? 1 : 2,0,shown ? height-shown : 0};
        // The N93's screen twists above its keypad on its side. The N95 slides the other way, with four keys at left.
        if(twist) {
            traced=keyTurned(traced,0,480);
            profile.width=height;profile.height=480;
        } else if(sideways) {
            traced=keyTurned(traced,nokiaN95MediaWidth+640,480);
            nokiaN95MediaKeys(traced);
            traced.keys[16]=traced.keys[24];
            traced.keys.resize(17);
            profile.count=17;
            profile.height=profile.keyboardHeight=0;
            profile.lidLeft=nokiaN95MediaWidth;profile.lidRight=shown;
        }
        for(int n=0;n<int(profile.count);++n) {
            const int number=sideways && n>=12 ? n==16 ? 24 : n+13 : n;
            auto& b=buttons[n];
            b.key=KeyId((e ? keyIdGeofoxKeyboard : keyIdKeyboard)+number);
            b.label=e && n>=12 ? e61[n-12] : e && n==5 ? "Mail" : e && n==6 ? "Function" : sideways && n>=12 && n<16 ? media[n-12] :
                    n==24 && style==S::nokiaN72 ? "Music" : names[number];
            b.icon=DeviceControlIcon::legend;
            if(!traced.keys[n].line.empty())b.bounds=traced.keys[n].bounds();
        }
        tracedPadButtons(buttons,traced);
        for(int n=0;n<int(profile.count);++n)
            buttons[n].section=sideways ? DeviceControlSection::lid : shown && buttons[n].bounds.y>=shown ? DeviceControlSection::keyboard : DeviceControlSection::main;
    }
    S60Layout(const S60Layout&)=delete;
};
inline const S60Layout& s60Layout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::nokia7610: {static const S60Layout layout(s);return layout;}
        case S::nokia3650: {static const S60Layout layout(s);return layout;}
        case S::nokia7650: {static const S60Layout layout(s);return layout;}
        case S::nokia6630: {static const S60Layout layout(s);return layout;}
        case S::nokia6680: {static const S60Layout layout(s);return layout;}
        case S::nokiaN70: {static const S60Layout layout(s);return layout;}
        case S::nokiaN72: {static const S60Layout layout(s);return layout;}
        case S::nokiaN90: {static const S60Layout layout(s);return layout;}
        case S::nokiaE61: {static const S60Layout layout(s);return layout;}
        case S::nokiaN93: {static const S60Layout layout(s);return layout;}
        case S::nokiaN93Twist: {static const S60Layout layout(s);return layout;}
        case S::nokiaN95: {static const S60Layout layout(s);return layout;}
        case S::nokiaN95Black: {static const S60Layout layout(s);return layout;}
        case S::nokiaN95Media: {static const S60Layout layout(s);return layout;}
        case S::nokiaN95BlackMedia: {static const S60Layout layout(s);return layout;}
        default: {static const S60Layout layout(S::nokia6600);return layout;}
    }
}
// Sharp's Zauruses with their keys under the screen, traced from straight-on photos: the SL-5500, the SL-B500
// and SL-5600, the SL-6000L and the SL-A300. All but the SL-A300 slide a keyboard out between the screen and the bar.
constexpr KeyTrace zaurus5500Map{0.243f,0,-30.9f,0,0.243f,42.9f}, zaurus5500KeyboardMap{0.155f,0,-11.4f,0,0.145f,-30.7f};
constexpr KeyTrace zaurus6000AppMap{0.47f,0,-77.25f,0,0.47f,66.7f}, zaurus6000Map{0.47f,0,-77.25f,0,0.47f,39.9f};
constexpr KeyTrace zaurus6000KeyboardMap{0.2286f,0,0,0,0.2f,-11}, zaurusA300Map{0.19f,0,-18.2f,0,0.19f,-4.4f};
constexpr int zaurusKeyboardKeys=37;
struct ZaurusFrontLayout {
    std::vector<DeviceButton> buttons;
    TracedKeys traced;
    DeviceControlProfile profile{};
    int keyboard=0;                            // the first keyboard key, 0 for none

    explicit ZaurusFrontLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        using I=DeviceControlIcon;
        using namespace zaurus;
        auto& t=traced;
        auto add=[&](KeyId key,const char* label,I icon,const KeyOutline& o,DeviceControlSection section=DeviceControlSection::main) {
            t.keys.push_back(o);
            buttons.push_back({key,o.line.empty() ? SDL_Rect{} : o.bounds(),label,icon,0,section});
        };
        auto pad=[&](float x,float y,float r,float inner) {
            const int n=int(buttons.size());
            t.pad={n,n+1,n+2,n+3,n+4};
            t.padX=x;t.padY=y;t.padR=r;t.padInner=inner;
            add(keyIdUp,"Up",I::up,{});add(keyIdDown,"Down",I::down,{});
            add(keyIdLeft,"Left",I::left,{});add(keyIdRight,"Right",I::right,{});
            add(keyIdSelect,style==S::tosa ? "Centre" : "Select",I::select,{});
            tracedPadButtons(buttons.data(),t);
        };
        // The three keyboards have the same keys in the same order, a row of 7 under three of 10.
        auto keys=[&](const KeyTrace& m,const float (&at)[zaurusKeyboardKeys][2],float w,float h,float power) {
            // Letters in key order; the gaps are the keys named below.
            static constexpr char letters[]="QWERTYUIOPASDFGHJKL  ZXCVBNM";
            static const auto names=[] {
                std::array<std::array<char,2>,26> n{};
                for(int i=0;i<26;++i)n[i][0]=char('A'+i);
                return n;
            }();
            keyboard=int(buttons.size());
            const bool sixth=style==S::tosa,us=style==S::collie || style==S::zaurus5600;
            auto id=[&](SDL_Scancode scan,KeyId key) {return sixth ? tosaKeyboardKey(scan) : key;};
            for(int i=0;i<zaurusKeyboardKeys;++i) {
                const float x=at[i][0],y=at[i][1];
                const float half=i<30 ? sixth && i==29 ? 86.f : w : i==33 ? (sixth ? 215.f : 170.f) : sixth ? 92.f : 66.f;
                const auto k=i<30 || sixth ? m.oval(x,y,half,h,i<30 ? power : i==33 ? 26.f : 11.f) : m.oval(x,y,half,42,i==33 ? 7.f : 3.2f);
                KeyId key;
                const char* label;
                if(i<28 && letters[i]!=' ') {
                    const char c=letters[i];
                    label=names[c-'A'].data();
                    key=id(SDL_Scancode(SDL_SCANCODE_A+c-'A'),collieLetterKey(c));
                } else switch(i) {
                    case 19: key=id(SDL_SCANCODE_BACKSPACE,collieKeyBackspace);label="Backspace";break;
                    case 20: key=id(SDL_SCANCODE_LSHIFT,collieKeyShift);label="Shift";break;
                    case 28: key=id(SDL_SCANCODE_COMMA,collieKeyComma);label=",";break;
                    case 29: key=id(SDL_SCANCODE_RSHIFT,collieKeyRightShift);label=us ? "Shift" : ".";break;
                    case 30: key=id(SDL_SCANCODE_LALT,collieKeyFn);label="Fn";break;
                    case 31: key=id(SDL_SCANCODE_TAB,collieKeyTab);label="Tab";break;
                    case 32: key=id(SDL_SCANCODE_SLASH,collieKeySlash);label=us ? "/" : "Characters";break;
                    case 33: key=id(SDL_SCANCODE_SPACE,collieKeySpace);label="Space";break;
                    case 34: key=id(SDL_SCANCODE_APOSTROPHE,collieKeyApostrophe);label=us ? "'" : "Full or half width";break;
                    case 35: key=id(SDL_SCANCODE_PERIOD,collieKeyPeriod);label=us ? "." : "-";break;
                    default: key=id(SDL_SCANCODE_RETURN,collieKeyReturn);label="Enter";break;
                }
                add(key,label,I::legend,k,DeviceControlSection::keyboard);
            }
        };
        if(style==S::a300) {
            constexpr auto& m=zaurusA300Map;
            auto box=[&](float x0,float y0,float x1,float y1,float r) {
                return m.outline({{x0,y0,r},{x1,y0,r},{x1,y1,r},{x0,y1,r}},(x0+x1)/2,(y0+y1)/2);
            };
            add(keyIdHard1,"Home",I::home,box(160,137,352,337,1.2f));
            add(keyIdHard4,"Cancel",I::back,box(352,137,542,337,1.2f));
            add(keyIdHard3,"OK",I::ok,box(913,137,1104,337,1.2f));
            add(keyIdHard2,"Menu",I::menu,box(1104,137,1295,337,1.2f));
            const auto middle=m.at(727.5f,236.5f);
            t.nav=box(590,98,865,375,2);
            t.select=box(679,189,776,284,2);
            pad(middle.x,middle.y,26.3f,9.2f);
            // The recessed strip and the two plates.
            t.body.push_back(m.outline({{135,113,2.6f},{545,113,1},{545,60,2.6f},{910,60,2.6f},{910,113,1},{1320,113,2.6f},
                {1320,365,2.6f},{910,365,1},{910,415,2.6f},{545,415,2.6f},{545,365,1},{135,365,2.6f}},727,236));
            t.body.push_back(box(160,137,542,337,1.4f));
            t.body.push_back(box(913,137,1295,337,1.4f));
            profile={240,82,buttons.data(),buttons.size(),{},0,{},style};
        } else if(style==S::tosa) {
            constexpr auto& a=zaurus6000AppMap;
            constexpr auto& m=zaurus6000Map;
            // Each outer pair is one capsule, split down its middle.
            auto capsule=[](const KeyTrace& m,float x0,float y0,float x1,float y1,float left,float right) {
                return m.outline({{x0,y0,left},{x1,y0,right},{x1,y1,right},{x0,y1,left}},(x0+x1)/2,(y0+y1)/2);
            };
            add(keyIdHard1,"Calendar",I::legend,capsule(a,200,237,374,307,16,2.5f));
            add(keyIdHard2,"Address",I::legend,capsule(a,379,237,555,307,2.5f,16));
            add(keyIdHome,"Home",I::legend,capsule(a,582,237,768,307,16,16));
            add(keyIdHard3,"Menu",I::legend,capsule(a,795,237,971,307,16,2.5f));
            add(keyIdHard4,"Mail",I::legend,capsule(a,976,237,1150,307,2.5f,16));
            add(keyIdVoice,"Record",I::legend,capsule(m,318,378,502,440,14,14));
            add(tosaKeyboardKey(SDL_SCANCODE_F5),"Light / Rotate",I::legend,capsule(m,848,378,1032,440,14,14));
            add(keyIdBack,"Cancel",I::legend,capsule(m,203,523,458,600,18,18));
            add(tosaKeyboardKey(SDL_SCANCODE_INSERT),"OK",I::legend,capsule(m,892,523,1147,600,18,18));
            pad(240,m.at(675,562).y,75,31);
            float at[zaurusKeyboardKeys][2];
            for(int i=0;i<10;++i) {
                at[i][0]=162+190.5f*i;at[i][1]=195;
                at[10+i][0]=204+190.5f*i;at[10+i][1]=385;
                at[20+i][0]=i<9 ? 162+190.5f*i : 1905.f;at[20+i][1]=575;
            }
            constexpr float foot[7]={188,430,675,1045,1415,1660,1905};
            for(int i=0;i<7;++i) {at[30+i][0]=foot[i];at[30+i][1]=765;}
            keys(zaurus6000KeyboardMap,at,68,65,7);
            profile={480,387,buttons.data(),buttons.size(),{},0,{},style,0,1,0,168};
            profile.keyboardTop=0;
        } else {
            constexpr auto& m=zaurus5500Map;
            constexpr float c=621;
            const auto cancel=m.outline({{405,508,2.6f},{411,649,4.2f},{310,611},{212,555,3.2f},{290,519}},340,565);
            add(keyIdHard1,"Calendar",I::calendar,m.circle(220,405,13.4f));
            add(keyIdHard2,"Address Book",I::contacts,m.circle(375,380,13.4f));
            add(keyIdHard3,"Menu",I::menu,m.circle(2*c-375,380,13.4f));
            add(keyIdHard4,"Mail",I::inbox,m.circle(2*c-220,405,13.4f));
            // Home's foot is cut to a curve round the pad.
            add(keyIdHome,"Home",I::home,m.outline(keyBothSides({{523,282,1.4f},{719,282,1.4f},{719,406,1.2f},{670,384},{c,377}},c),c,325));
            add(keyIdPower,"Cancel / On-Off",I::power,cancel);
            add(collieKeyOk,"OK",I::ok,keyMirrored(cancel,120));
            pad(120,m.at(c,560).y,40.6f,18.5f);
            constexpr float at[zaurusKeyboardKeys][2]={{187,376},{332,351},{480,328},{626,312},{771,305},{917,305},{1061,312},{1206,328},{1353,347},{1502,372},
                {206,520},{351,494},{496,472},{640,458},{785,451},{932,451},{1078,458},{1224,472},{1369,494},{1516,520},
                {190,668},{334,640},{481,620},{628,605},{773,598},{917,598},{1062,605},{1209,618},{1353,638},{1503,665},
                {215,811},{394,777},{571,755},{853,745},{1132,755},{1311,777},{1490,809}};
            keys(zaurus5500KeyboardMap,at,53,47,3);
            // The bar's face under its curved strip, then the keyboard's plate.
            t.body.push_back(m.outline({{60,334,0},{240,285},{440,260},{c,254},{802,260},{1002,285},{1182,334,0},{1182,1300,0},{60,1300,0}},c,700));
            constexpr KeyTrace strip{1,0,0,0,1,0};
            t.body.push_back(strip.outline({{-6,-60,0},{246,-60,0},{246,100,0},{190,92},{120,89},{50,92},{-6,100,0}},120,40));
            profile={240,226,buttons.data(),buttons.size(),{},0,{},style,0,1,0,100};
            profile.keyboardTop=0;
        }
    }
    ZaurusFrontLayout(const ZaurusFrontLayout&)=delete;
};
inline const ZaurusFrontLayout* zaurusFrontLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::collie: {static const ZaurusFrontLayout layout(s);return &layout;}
        case S::zaurusB500: {static const ZaurusFrontLayout layout(s);return &layout;}
        case S::zaurus5600: {static const ZaurusFrontLayout layout(s);return &layout;}
        case S::tosa: {static const ZaurusFrontLayout layout(s);return &layout;}
        case S::a300: {static const ZaurusFrontLayout layout(s);return &layout;}
        default: return nullptr;
    }
}
// The CLIÉs drawn from traced keys. Their jog column's keys keep their plain bounds (paintClieColumn), so they have no
// outline here.
inline bool clieNr70Style(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    return s==S::nr70 || s==S::nr70v || s==S::nr70Tablet || s==S::nr70vTablet;
}
inline bool clieTracedStyle(DeviceControlStyle s) {return s==DeviceControlStyle::sj33 || clieNr70Style(s);}
// Photo pixels to strip units: the SJ33's front, then the NR70's app keys and keyboard.
constexpr KeyTrace sj33Map{1.24f,0,-114,0,1.24f,-994.9f};
constexpr KeyTrace nr70KeysMap{0.625f,0,-26.9f,0,0.625f,-614.6f}, nr70KeyboardMap{0.4486f,0,3,0,0.4486f,167.8f};
// The NR70's hinge row, which is all that shows with the screen turned over the keyboard.
constexpr int nr70Hinge=58, nr70Height=358;
struct ClieTracedLayout {
    std::vector<DeviceButton> buttons;
    TracedKeys traced;
    DeviceControlProfile profile{};
    int keyboard=0, capture=-1, camera=-1;     // button numbers, -1 for none

    explicit ClieTracedLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        using I=DeviceControlIcon;
        constexpr KeyTrace strip{1,0,0,0,1,0};
        auto& t=traced;
        auto add=[&](KeyId key,const char* label,I icon,const KeyOutline& o) {
            t.keys.push_back(o);
            buttons.push_back({key,o.bounds(),label,icon});
        };
        auto tab=[&](const DeviceButton& b) {t.keys.push_back({});buttons.push_back(b);};
        auto plate=[&](float x,float y,float w,float h,float r) {
            return strip.outline({{x,y,r},{x+w,y,r},{x+w,y+h,r},{x,y+h,r}},x+w*0.5f,y+h*0.5f);
        };
        // The upper or lower part of a disc, from side*gap off its middle, less a disc of radius inner.
        auto half=[&](float cx,float cy,float r,float inner,float gap,int side) {
            KeyCurve c;
            const float a=std::asin(gap/r);
            for(int i=0;i<=36;++i) {
                const float v=a+(3.14159265f-2*a)*i/36;
                c.push_back({cx+r*std::cos(v),cy+side*r*std::sin(v)});
            }
            if(inner>gap) {
                const float b=std::asin(gap/inner);
                for(int i=24;i>=0;--i) {
                    const float v=b+(3.14159265f-2*b)*i/24;
                    c.push_back({cx+inner*std::cos(v),cy+side*inner*std::sin(v)});
                }
            }
            return KeyOutline(c,cx,cy+side*(r+std::max(inner,gap))*0.5f);
        };
        if(style==S::sj33) {
            constexpr float y=837;
            add(keyIdHard1,"Date Book",I::clieDate,sj33Map.circle(118,y,13.9f));
            add(keyIdHard2,"Address",I::cliePhone,sj33Map.circle(166,y,13.9f));
            const auto c=sj33Map.at(221,y);
            add(keyIdUp,"Up",I::up,half(c.x,c.y,29.8f,14.6f,1.3f,-1));
            add(keyIdDown,"Down",I::down,half(c.x,c.y,29.8f,14.6f,1.3f,1));
            add(keyIdHard3,"To Do",I::clieTasks,sj33Map.circle(276,y,13.9f));
            add(keyIdHard4,"Memo Pad",I::clieMemo,sj33Map.circle(324,y,13.9f));
            for(int i=0;i<4;++i)tab(clieJogKey(i,-416));
            tab({keyIdHold,{-34,-242,30,24},"Hold",I::wireless,7,DeviceControlSection::sideTab});
            tab({keyIdPower,{-34,-212,30,24},"Power",I::power,7,DeviceControlSection::sideTab});
            profile={320,88,buttons.data(),buttons.size(),{},0,{},style,0.5f,1,0,0,clieJogTab(-416,236),clieJogWidth,0,0,120};
            return;
        }
        const bool camera=style==S::nr70v || style==S::nr70vTablet,tablet=style==S::nr70Tablet || style==S::nr70vTablet;
        // The hinge: its left knuckle turns the screen, and the power switch slides on the barrel.
        add(keyIdRedwoodSwivel,"Swivel screen",I::rotate,plate(5,5,38,45,5));
        add(keyIdPower,"Power",I::power,plate(186,20,60,18,9));
        if(!tablet) {
            add(keyIdHard1,"Date Book",I::clieDate,nr70KeysMap.circle(172,1121,15.4f));
            add(keyIdHard2,"Address",I::cliePhone,nr70KeysMap.circle(236,1203,15.4f));
            const auto c=nr70KeysMap.at(299,1121);
            add(keyIdUp,"Up",I::up,half(c.x,c.y,21,0,3.6f,-1));
            add(keyIdDown,"Down",I::down,half(c.x,c.y,21,0,3.6f,1));
            add(keyIdHard3,"To Do",I::clieTasks,nr70KeysMap.circle(362,1203,15.4f));
            add(keyIdHard4,"Memo Pad",I::clieMemo,nr70KeysMap.circle(426,1121,15.4f));
            keyboard=int(buttons.size());
            // Physical order, as matrix numbers: round keys, then pills by their ends.
            const KeyTrace& m=nr70KeyboardMap;
            auto round=[&](int index,const char* label,float x,float y) {
                add(redwoodKey(index/7,index%7),label,I::legend,m.circle(x,y,12));
            };
            auto pill=[&](int index,const char* label,float x0,float x1,float y) {
                const auto a=m.at(x0,y),b=m.at(x1,y);
                add(redwoodKey(index/7,index%7),label,I::legend,plate(a.x,a.y-12,b.x-a.x,24,12));
            };
            using Entry=std::pair<int,const char*>;
            auto row=[&](float x,float pitch,float y,std::initializer_list<Entry> keys) {
                for(const auto& [index,label]:keys) {round(index,label,x,y);x+=pitch;}
            };
            row(53,66.35f,41,{{1,"Q"},{2,"W"},{3,"E"},{4,"R"},{5,"T"},{8,"Y"},{9,"U"},{10,"I"},{11,"O"},{12,"P"}});
            row(78,68.3f,125,{{15,"A"},{16,"S"},{17,"D"},{18,"F"},{19,"G"},{6,"H"},{13,"J"},{20,"K"},{27,"L"}});
            row(78,68.3f,209,{{7,"Tab"},{22,"Z"},{23,"X"},{24,"C"},{25,"V"},{26,"B"},{29,"N"},{30,"M"},{41,"BS"}});
            row(78,68.3f,293,{{14,"Ctrl"},{28,"Fn"},{35,"Alt"},{37,","},{32,"."},{31,";"},{33,"PgUp"}});
            pill(40,"Enter",529,651,293);
            pill(0,"Shift",51,173,379);
            pill(36,"Space",222,344,379);
            row(419,68.3f,379,{{38,"Left"},{34,"PgDn"},{39,"Right"},{21,"Caps"}});
            t.body.push_back(plate(5,170,310,184,8));
        }
        if(camera) {
            // The camera turns with the ribbed roller, and the stub on the hinge's right end takes a picture.
            this->camera=int(buttons.size());
            add(keyIdCameraRotate,"Rotate camera",I::rotate,plate(62,8,39,42,1.5f));
            capture=int(buttons.size());
            add(keyIdCapture,"Capture",I::media,plate(302,11,13,33,4));
        }
        for(int i=0;i<4;++i)tab(clieJogKey(i,-452));
        tab({keyIdHold,{-34,-278,30,26},"Hold",I::wireless,7,DeviceControlSection::sideTab});
        profile={320,tablet ? nr70Hinge : nr70Height,buttons.data(),buttons.size(),{},0,{},style,0.5f,1,0,0,
                 clieJogTab(-452,208),clieJogWidth};
    }
    ClieTracedLayout(const ClieTracedLayout&)=delete;
};
inline const ClieTracedLayout& clieTracedLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::nr70: {static const ClieTracedLayout layout(s);return layout;}
        case S::nr70v: {static const ClieTracedLayout layout(s);return layout;}
        case S::nr70Tablet: {static const ClieTracedLayout layout(s);return layout;}
        case S::nr70vTablet: {static const ClieTracedLayout layout(s);return layout;}
        default: {static const ClieTracedLayout layout(S::sj33);return layout;}
    }
}
// The classic Palms, Pilot to i705, drawn from traced keys: the photos' body width at the key row is the strip's 320
// units. Each family's shapes are measured on one body and shared by the models built on it.
enum class PalmFamily { none, pilot, iii, iiic, v, m100, m125, m500, i705 };
inline PalmFamily palmFamily(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::pilot: case S::pilotPersonal: case S::pilotEarly: return PalmFamily::pilot;
        case S::iii: case S::iiix: case S::iiie: case S::iiixe: case S::palmVII: case S::trgPro: return PalmFamily::iii;
        case S::iiic: return PalmFamily::iiic;
        case S::v: case S::vx: return PalmFamily::v;
        case S::m100: case S::m105: return PalmFamily::m100;
        case S::m125: case S::m130: return PalmFamily::m125;
        case S::m500: case S::c500: case S::m505: case S::m515: case S::m520: return PalmFamily::m500;
        case S::i705: return PalmFamily::i705;
        default: return PalmFamily::none;
    }
}
struct PalmLayout {
    std::vector<DeviceButton> buttons;
    TracedKeys traced;
    DeviceControlProfile profile{};
    // The traced body's parts: the four app keys' dishes from 0, what the scroll keys sit in, the front's edge and on
    // the m100s the plate or the line on it.
    static constexpr int housing=4, front=5, plate=6;

    explicit PalmLayout(DeviceControlStyle style) {
        using F=PalmFamily;
        using I=DeviceControlIcon;
        const auto family=palmFamily(style);
        constexpr float c=160;
        constexpr KeyTrace m{1,0,0,0,1,0};
        auto& t=traced;
        auto add=[&](KeyId key,const char* label,I icon,const KeyOutline& o) {
            t.keys.push_back(o);
            buttons.push_back({key,o.bounds(),label,icon});
        };
        // A shape the same both sides of the middle, from its right half.
        auto both=[&](KeyCurve half,float y) {return m.outline(keyBothSides(std::move(half),c),c,y);};
        // The app keys, the outer pair out units from the middle at y0 and the inner pair in units at y1.
        auto apps=[&](float out,float y0,float in,float y1,float w,float h,float dishW,float dishH,bool memo) {
            const float x[4]={c-out,c-in,c+in,c+out},y[4]={y0,y1,y1,y0};
            const bool web=family==F::i705;
            const KeyId ids[4]={keyIdHard1,keyIdHard2,keyIdHard3,keyIdHard4};
            const char* labels[4]={"Date Book","Address",web ? "Web" : "To Do",web ? "MultiMail" : memo ? "Memo Pad" : "Note Pad"};
            const I icons[4]={I::calendar,I::phone,web ? I::web : I::tasks,web ? I::inbox : memo ? I::memo : I::notes};
            for(int i=0;i<4;++i) {
                add(ids[i],labels[i],icons[i],m.oval(x[i],y[i],w,h,2));
                t.body.push_back(m.oval(x[i],y[i],dishW,dishH,2));
            }
        };
        auto scroll=[&](const KeyOutline& up,const KeyOutline& down) {
            add(keyIdUp,"Up",I::up,up);
            add(keyIdDown,"Down",I::down,down);
        };
        auto power=[&](const KeyOutline& o) {add(keyIdPower,"Power",I::power,o);};
        // The front down to its lower edge, given from the middle out.
        auto front=[&](KeyCurve edge) {
            KeyCurve half{{c,-60}};
            half[0].r=0;half.push_back({322,-60,0});
            for(size_t i=edge.size();i--;)half.push_back(edge[i]);
            t.body.push_back(both(half,20));
        };
        int height=110;
        switch(family) {
            case F::pilot:
                height=108;
                apps(107.6f,48,52.2f,47.7f,16.8f,16.8f,23.6f,23.6f,true);
                scroll(both({{c,31},{168,31.7f},{177.5f,34,2.4f},{178.2f,47.6f,2},{c,47.6f}},40),
                       both({{c,64.3f},{178.2f,64.3f,2},{177.5f,78.6f,2.4f},{168,81.2f},{c,82}},73));
                power(m.outline({{1.5f,33,2},{18.5f,33,2.5f},{18.5f,61,2.5f},{1.5f,61,2}},10,47));
                // The front's lower edge sweeps down over the base from under power.
                t.body.push_back(both({{c,26},{181,28,5},{182,49,3},{182,64,3},{181,85,5},{c,87}},56));
                t.body.push_back(m.outline({{-2,-60,0},{322,-60,0},{322,81,0},{306,86.5f},{275,95},{237,101.5f},{195,105},{146,103},
                                            {110,95.5f},{74,84.5f},{45,77.5f},{20,75.2f},{-2,75,0}},c,20));
                break;
            case F::iii: {
                apps(107.2f,54.4f,49.6f,57.4f,16.7f,19.6f,23.8f,26.4f,true);
                scroll(both({{c,29.6f},{170.4f,33.9f},{174.7f,44.3f},{171.3f,54.4f},{168.3f,63,0}},45),
                       both({{168.3f,63,0},{171.3f,72.2f},{174.7f,82.2f},{170.4f,92.6f},{c,96.9f}},82));
                power(m.outline({{1.5f,35.5f,1.5f},{19.5f,34.5f,2.5f},{20.6f,72.5f,2.5f},{1.5f,73.5f,1.5f}},10,54));
                t.body.push_back(both({{c,29.6f},{170.4f,33.9f},{174.7f,44.3f},{171.3f,54.4f},{168.3f,63},{171.3f,72.2f},
                                       {174.7f,82.2f},{170.4f,92.6f},{c,96.9f}},63));
                front({{c,108.6f},{240,107.6f},{296,103},{322,92,0}});
                break;
            }
            case F::iiic:
                height=96;
                apps(104.6f,29.3f,48.4f,32.7f,16.4f,21.4f,22.6f,26.6f,true);
                scroll(m.oval(c,18.4f,15.7f,12.3f,2.2f),m.oval(c,59,15.7f,12.3f,2.2f));
                power(m.outline({{1.2f,9,1.5f},{16.4f,8.5f,2.5f},{17,50.5f,2.5f},{1.2f,50,1.5f}},8,30));
                t.body.push_back(both({{c,2.6f},{174,6.6f},{179.2f,18},{175,30},{172.6f,38.7f},{175,47},{179.2f,59.4f},{174,71},{c,75}},38));
                front({{c,94.4f},{240,93.2f},{298,89},{322,80,0}});
                break;
            case F::v: {
                apps(109.2f,42.5f,52.9f,53,17.5f,15,22,19.2f,true);
                scroll(both({{c,27},{170.6f,30},{176.4f,39.4f},{175.6f,49},{172.6f,59,0}},42),
                       both({{172.6f,59,0},{175.8f,69},{177.2f,78.6f},{171.4f,88.4f},{c,91.6f}},76));
                t.body.push_back(both({{c,27},{170.6f,30},{176.4f,39.4f},{175.6f,49},{172.6f,59},{175.8f,69},{177.2f,78.6f},
                                       {171.4f,88.4f},{c,91.6f}},59));
                front({{c,109},{220,105.5f},{280,94},{322,80,0}});
                break;
            }
            case F::m100:
            case F::m125: {
                const bool plain=family==F::m100;
                height=154;
                if(plain) {
                    apps(109,62,59,84,15.2f,15.2f,20.9f,20.9f,false);
                    scroll(both({{c,42},{169.4f,45},{174.4f,55},{175,74.4f,3},{c,74.4f}},60),
                           both({{c,83.4f},{175,83.4f,3},{174.4f,102.6f},{169.4f,112.6f},{c,115.6f}},98));
                    t.body.push_back(m.outline({{138.4f,34,21},{181.6f,34,21},{181.6f,124,21},{138.4f,124,21}},c,79));
                } else {
                    apps(110.2f,62,59.6f,83.6f,15.9f,15.9f,21,21,false);
                    scroll(both({{c,42.2f},{170,45.4f},{175.2f,55},{175.8f,75.2f,3},{c,75.2f}},60),
                           both({{c,83.7f},{175.8f,83.7f,3},{175.2f,104},{170,113.6f},{c,116.8f}},99));
                    t.body.push_back(both({{c,32.8f},{175,36.4f},{184.4f,49},{184.8f,62},{182.4f,79.4f},{184.8f,97},{184.4f,110},{175,122.4f},{c,126}},79));
                }
                front({{c,153},{205,148.5f},{250,134},{284,113},{308,86},{322,50,0}});
                if(plain)
                    // The moulded line round the window's surround and the scroll keys.
                    t.body.push_back(both({{c,-60,0},{294,-60,0},{293,-8},{286,12},{264,34},{232,48.4f},{191,54.6f,4},{191,100,0},{189,115},{178,127.6f},{c,132}},20));
                else
                    t.body.push_back(both({{c,-60,0},{282,-60,0},{282,-2},{293,26},{299,58},{293,86},{268,114},{225,135.5f},{c,144.4f}},20));
                break;
            }
            case F::m500:
                height=100;
                apps(112,46.4f,54,54.6f,16.4f,13.2f,20.8f,17.4f,false);
                scroll(m.oval(c,43.6f,13,10.2f,2),m.oval(c,70.6f,13,10.2f,2));
                {
                    const float r=style==DeviceControlStyle::c500 ? 11 : 17;
                    t.body.push_back(m.outline({{139.6f,26.4f,r},{180.4f,26.4f,r},{180.4f,87.8f,r},{139.6f,87.8f,r}},c,57));
                }
                front({{c,98.6f},{220,95.4f},{280,85.4f},{322,73.6f,0}});
                break;
            default:
                height=116;
                apps(104,50,50,55.4f,18.5f,18.5f,22.4f,22.4f,false);
                scroll(m.circle(c,42.4f,13.7f),m.circle(c,79.8f,13.7f));
                t.body.push_back(m.outline({{142,24.4f,18},{178,24.4f,18},{178,97.8f,18},{142,97.8f,18}},c,61));
                front({{c,114.4f},{230,111.4f},{290,100},{322,82,0}});
                break;
        }
        profile={320,height,buttons.data(),buttons.size(),{0,0,0,0},0,{0,0,0,0},style,0.5f,style==DeviceControlStyle::m520 ? 1 : 2};
    }
    PalmLayout(const PalmLayout&)=delete;
};
inline const PalmLayout* palmLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::pilot: {static const PalmLayout layout(s);return &layout;}
        case S::pilotPersonal: {static const PalmLayout layout(s);return &layout;}
        case S::pilotEarly: {static const PalmLayout layout(s);return &layout;}
        case S::iii: {static const PalmLayout layout(s);return &layout;}
        case S::iiix: {static const PalmLayout layout(s);return &layout;}
        case S::iiie: {static const PalmLayout layout(s);return &layout;}
        case S::iiixe: {static const PalmLayout layout(s);return &layout;}
        case S::palmVII: {static const PalmLayout layout(s);return &layout;}
        case S::trgPro: {static const PalmLayout layout(s);return &layout;}
        case S::iiic: {static const PalmLayout layout(s);return &layout;}
        case S::v: {static const PalmLayout layout(s);return &layout;}
        case S::vx: {static const PalmLayout layout(s);return &layout;}
        case S::m100: {static const PalmLayout layout(s);return &layout;}
        case S::m105: {static const PalmLayout layout(s);return &layout;}
        case S::m125: {static const PalmLayout layout(s);return &layout;}
        case S::m130: {static const PalmLayout layout(s);return &layout;}
        case S::m500: {static const PalmLayout layout(s);return &layout;}
        case S::c500: {static const PalmLayout layout(s);return &layout;}
        case S::m505: {static const PalmLayout layout(s);return &layout;}
        case S::m515: {static const PalmLayout layout(s);return &layout;}
        case S::m520: {static const PalmLayout layout(s);return &layout;}
        case S::i705: {static const PalmLayout layout(s);return &layout;}
        default: return nullptr;
    }
}
// The Acer s11, HandEra 330, Legend P168 and Tungsten W, drawn from traced keys: a body's width at its keys is the
// strip's.
constexpr KeyTrace handera330Map{0.1574f,0,-11.43f,0,0.1574f,-30.7f};
struct PalmOsLayout {
    std::vector<DeviceButton> buttons;
    TracedKeys traced;
    DeviceControlProfile profile{};
    // The body's parts. The front's lower edge comes first, then the s11's rocker and its chrome frame, the 330's
    // textured lobes, or the P168's four dishes, its rocker and the groove round it.
    static constexpr int front=0, rocker=1, frame=2, lobes=1, dishes=3;

    explicit PalmOsLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        using I=DeviceControlIcon;
        constexpr KeyTrace m{1,0,0,0,1,0};
        auto& t=traced;
        auto add=[&](KeyId key,const char* label,I icon,const KeyOutline& o) {
            t.keys.push_back(o);
            buttons.push_back({key,o.bounds(),label,icon});
        };
        auto tab=[&](const DeviceButton& b) {t.keys.push_back({});buttons.push_back(b);};
        const float c=style==S::acerS11 || style==S::tungstenW ? 160 : 120;
        auto both=[&](KeyCurve half,float y) {return m.outline(keyBothSides(std::move(half),c),c,y);};
        // The front down to its lower edge, given from the middle out. It runs on past the bar's sides, under a jog column.
        auto front=[&](KeyCurve edge) {
            KeyCurve half{{c,-80,0},{edge.back().x,-80,0}};
            for(size_t i=edge.size();i--;)half.push_back(edge[i]);
            t.body.push_back(both(half,20));
        };
        auto apps=[&](const std::array<KeyOutline,4>& o,const char* third,const char* fourth) {
            add(keyIdHard1,"Date Book",I::calendar,o[0]);
            add(keyIdHard2,"Address",I::phone,o[1]);
            add(keyIdHard3,third,style==S::tungstenW ? I::inbox : I::tasks,o[2]);
            add(keyIdHard4,fourth,style==S::tungstenW ? I::web : I::memo,o[3]);
        };
        switch(style) {
            case S::acerS11: {
                front({{c,113.4f},{225,110.4f},{285,102},{322,91,0}});
                const auto outer=m.outline({{18.5f,23.6f},{34,25.6f},{66.6f,30.2f,1.2f},{66.6f,48.6f,1.2f},{42,45.8f},{23.5f,42.2f},{13.8f,36},{11.2f,28.4f}},42,35.6f);
                const auto inner=m.outline({{69.8f,30.6f,1.2f},{131.5f,34,1.2f},{132.5f,53.4f,1.2f},{69.8f,49,1.2f}},100,42.2f);
                apps({outer,inner,keyMirrored(inner,c),keyMirrored(outer,c)},"To Do","Memo Pad");
                constexpr float split=56;
                add(keyIdUp,"Up",I::up,both({{c,20.6f},{174,21},{179.4f,23.2f,2.6f},{177.2f,38},{176.2f,split,0}},38));
                add(keyIdDown,"Down",I::down,both({{176.2f,split,0},{177.4f,73},{180.6f,88.4f,2.6f},{173,91.4f},{c,92.2f}},74));
                t.body.push_back(both({{c,20.6f},{174,21},{179.4f,23.2f,2.6f},{177.2f,38},{176.2f,split},{177.4f,73},{180.6f,88.4f,2.6f},{173,91.4f},{c,92.2f}},split));
                t.body.push_back(both({{c,17.2f},{177,17.4f},{189.4f,18.6f,1.4f},{185.8f,36},{184.6f,split},{185.4f,76},{187.6f,94,1.4f},{175,98.8f},{c,100}},split));
                profile={320,116,buttons.data(),buttons.size(),{},0,{},style,0.5f,2};
                return;
            }
            case S::handera330: {
                const KeyTrace& q=handera330Map;
                front({{c,79.6f,0},{290,79.6f,0}});
                auto pair=[&](float out,float y) {return q.oval(835-out,y,85,98,2.1f);};
                const auto outer=pair(502,425),inner=pair(252,481);
                apps({outer,inner,keyMirrored(inner,c),keyMirrored(outer,c)},"To Do","Memo Pad");
                add(keyIdUp,"Up",I::up,q.oval(835,380,67,72,2.1f));
                add(keyIdDown,"Down",I::down,q.oval(835,572,67,72,2.1f));
                const auto lobe=q.outline({{-500,225,0},{60,225},{180,212},{300,212},{420,234},{540,283},{640,347},{705,420},{723,482},{702,560},
                                           {645,628},{560,682},{480,706,0},{-500,706,0}},300,460);
                t.body.push_back(lobe);
                t.body.push_back(keyMirrored(lobe,c));
                for(int i=0;i<4;++i)tab(clieJogKey(i,-300));
                profile={240,92,buttons.data(),buttons.size(),{},0,{},style,0.5f,1,0,0,clieJogTab(-300,208),clieJogWidth};
                return;
            }
            case S::legendP168: {
                front({{c,67.6f},{150,66.2f},{194,58.8f},{226,49.4f},{290,26,0}});
                auto ball=[&](float x,float y) {return m.circle(x,y,11.2f);};
                const float x[4]={c-76.2f,c-40.5f,c+40.5f,c+76.2f},y[4]={23.2f,32.6f,32.6f,23.2f};
                apps({ball(x[0],y[0]),ball(x[1],y[1]),ball(x[2],y[2]),ball(x[3],y[3])},"To Do","Memo Pad");
                constexpr float split=34;
                add(keyIdUp,"Up",I::up,both({{c,6.8f},{130.5f,8.6f},{135.9f,14.4f},{132.6f,21},{129.8f,27.4f},{129.3f,split,0}},18));
                add(keyIdDown,"Down",I::down,both({{129.3f,split,0},{129.8f,41.4f},{132.6f,47.8f},{135,54},{130,59.6f},{c,61.2f}},50));
                add(keyIdPower,"Power",I::power,m.outline({{184,56.2f,1},{195,48.8f},{206,45},{216,43.8f,1.5f},{216,51},{213,57.2f},{206,61.8f},{197,62},{189.6f,59.6f}},202.4f,54.6f));
                t.body.push_back(both({{c,6.8f},{130.5f,8.6f},{135.9f,14.4f},{132.6f,21},{129.8f,27.4f},{129.3f,split},{129.8f,41.4f},{132.6f,47.8f},{135,54},{130,59.6f},{c,61.2f}},split));
                t.body.push_back(both({{c,3.8f},{132,5.6f},{139.6f,14},{137,22},{134.4f,28},{133.8f,split},{134.4f,41},{137.2f,47.6f},{138.8f,55},{132,62.4f},{c,64.2f}},split));
                for(int i=0;i<4;++i)t.body.push_back(m.oval(x[i]+0.6f,y[i]-1.2f,14.2f,15.4f,2));
                for(int i=0;i<3;++i)tab(clieJogKey(i,-296));
                tab({keyIdHold,{-34,-153,30,24},"Hold",I::wireless,7,DeviceControlSection::sideTab});
                profile={240,84,buttons.data(),buttons.size(),{},0,{},style,0.5f,1,0,0,clieJogTab(-296,206),clieJogWidth};
                return;
            }
            default: break;
        }
        // The Tungsten W: ten leaning oval keys a row, a row of pills, and the app keys bowed round the five-way.
        front({{c,212},{230,208},{282,197},{322,179,0}});
        auto disc=[&](float x,float y) {return m.circle(x,y,14.4f);};
        apps({disc(46.6f,162.4f),disc(100.4f,171),disc(219.6f,171),disc(273.4f,162.4f)},"Messages","Browser");
        const KeyId parts[5]={keyIdUp,keyIdDown,keyIdLeft,keyIdRight,keyIdSelect};
        const char* const names[5]={"Up","Down","Left","Right","Select"};
        const I icons[5]={I::up,I::down,I::left,I::right,I::select};
        const SDL_Rect places[5]={{150,146,20,15},{150,190,20,15},{130,165,17,21},{173,165,17,21},{147,163,26,25}};
        for(int i=0;i<5;++i) {
            t.pad[i]=int(buttons.size());
            tab({parts[i],places[i],names[i],icons[i]});
        }
        t.padX=c;t.padY=175.5f;t.padR=31;t.padInner=12;
        t.nav=m.circle(c,t.padY,t.padR);
        t.select=m.circle(c,t.padY,t.padInner);
        using Entry=std::pair<int,const char*>;
        auto row=[&](float y,const std::array<Entry,10>& keys) {
            float x=25.3f;
            for(const auto& [index,label]:keys) {
                add(tungstenWKey(index),label,I::legend,KeyTrace{0.9703f,-0.2419f,x,0.2419f,0.9703f,y}.oval(0,0,10.4f,13.6f,2.15f));
                x+=29.85f;
            }
        };
        row(23.6f,{{{20,"Q"},{36,"W"},{40,"E"},{25,"R"},{41,"T"},{18,"Y"},{30,"U"},{42,"I"},{22,"O"},{39,"P"}}});
        row(57.6f,{{{16,"A"},{32,"S"},{13,"D"},{21,"F"},{37,"G"},{14,"H"},{26,"J"},{38,"K"},{19,"L"},{35,"BS"}}});
        row(91.7f,{{{12,"Tab"},{28,"Z"},{5,"X"},{17,"C"},{33,"V"},{43,"B"},{23,"N"},{34,"M"},{15,"."},{31,"Enter"}}});
        auto pill=[&](KeyId key,const char* label,I icon,float x0,float x1) {
            add(key,label,icon,m.outline({{x0,115.3f,9.1f},{x1,115.3f,9.1f},{x1,133.7f,9.1f},{x0,133.7f,9.1f}},(x0+x1)*0.5f,124.5f));
        };
        pill(tungstenWKey(9),"Fn",I::legend,15.1f,55.5f);
        pill(tungstenWKey(10),"Caps",I::legend,64,102.6f);
        pill(tungstenWKey(29),"Space",I::legend,115.2f,204.8f);
        pill(tungstenWKey(11),"Command",I::legend,217.4f,255.4f);
        pill(keyIdHome,"Home",I::home,264.5f,303);
        profile={320,214,buttons.data(),buttons.size(),{129,144,62,63},31,{147,163,26,25},style,0.5f,1};
    }
    PalmOsLayout(const PalmOsLayout&)=delete;
};
inline const PalmOsLayout* palmOsLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::acerS11: {static const PalmOsLayout layout(s);return &layout;}
        case S::handera330: {static const PalmOsLayout layout(s);return &layout;}
        case S::legendP168: {static const PalmOsLayout layout(s);return &layout;}
        case S::tungstenW: {static const PalmOsLayout layout(s);return &layout;}
        default: return nullptr;
    }
}
// The palmOne handhelds: the Tungsten E, E2 and T5, the TX and the Zires, drawn from traced keys. The Tungstens' and the
// TX's fronts are one shape, a body's width across the strip: app keys in pairs close beside a wide five-way, which sits
// in a loop of the seam between the upper face and the lower. The Zire 72 is drawn at its screen's width and the Zire 31
// a little narrower than its body, so its power key just fits.
constexpr int zire71StripHeight=148,zire71SliderHeight=48;
constexpr SDL_Rect zire21Pod{80,42,160,56};
constexpr KeyTrace zire72Map{0.1573f,0,96.45f,0,0.1573f,1.745f};
struct PalmOneLayout {
    std::vector<DeviceButton> buttons;
    TracedKeys traced;
    DeviceControlProfile profile{};
    // The body's parts. The front's lower edge comes first, or the 71's band. Then the Tungstens' upper face with the
    // loop round the five-way and their keys' faces inside the rims, the 72's step, the 31's panel, the 21's whole pod
    // and hollow, or the 71's knob.
    static constexpr int front=0, upper=1, faces=2, step=1, panel=1, pod=1, hollow=2, band=0, knob=1;

    explicit PalmOneLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        using I=DeviceControlIcon;
        constexpr KeyTrace m{1,0,0,0,1,0};
        constexpr float c=160;
        auto& t=traced;
        auto add=[&](KeyId key,const char* label,I icon,const KeyOutline& o) {
            t.keys.push_back(o);
            buttons.push_back({key,o.bounds(),label,icon});
        };
        auto both=[&](KeyCurve half,float y) {return m.outline(keyBothSides(std::move(half),c),c,y);};
        auto box=[&](float x,float y,float w,float h,float r) {
            return m.outline({{x-w,y-h,r},{x+w,y-h,r},{x+w,y+h,r},{x-w,y+h,r}},x,y);
        };
        // The front runs on past the strip's ends, as a window turned on its side is wider than it.
        constexpr float wide=c+440;
        auto front=[&](KeyCurve edge) {
            KeyCurve half{{c,-80,0},{wide,-80,0},{wide,edge.back().y,0}};
            for(size_t i=edge.size();i--;)half.push_back(edge[i]);
            t.body.push_back(both(half,20));
        };
        // The five-way's parts, each from its edge to just inside the select key's.
        auto pad=[&](float cy,const KeyOutline& nav,const KeyOutline& select) {
            t.nav=nav;t.select=select;
            t.padX=c;t.padY=cy;
            t.padR=std::max(nav.x1-c,nav.y1-cy)+1;
            t.padInner=select.x1-c;
            const KeyId parts[5]={keyIdUp,keyIdDown,keyIdLeft,keyIdRight,keyIdSelect};
            const char* const names[5]={"Up","Down","Left","Right","Select"};
            const I icons[5]={I::up,I::down,I::left,I::right,I::select};
            const SDL_Rect n=nav.bounds();
            const int reach=int(select.y1-cy)-3,w=int(c)-reach-n.x,h=int(cy)-reach-n.y;
            const SDL_Rect places[5]={{n.x,n.y,n.w,h},{n.x,n.y+n.h-h,n.w,h},{n.x,n.y,w,n.h},{n.x+n.w-w,n.y,w,n.h},select.bounds()};
            for(int i=0;i<5;++i) {
                t.pad[i]=int(buttons.size());
                t.keys.push_back({});
                buttons.push_back({parts[i],places[i],names[i],icons[i]});
            }
        };
        auto finish=[&](int height,int unit,int navCorner=0,float selectCorner=0) {
            profile={320,height,buttons.data(),buttons.size(),t.nav.line.empty() ? SDL_Rect{} : t.nav.bounds(),navCorner,
                     t.select.line.empty() ? SDL_Rect{} : t.select.bounds(),style,0.3f,unit,selectCorner};
        };
        switch(style) {
            case S::zire21: {
                // One pod: its ends are keys that meet at a split between the Up and Down tabs, which join its edge.
                front({{c,127.4f},{222,124.5f},{282,114},{324,97,0}});
                constexpr float x0=80.1f,y0=42.1f,y1=97.9f,tab=25.7f,gap=1.5f,up=64,dn=76,round=9;
                const auto end=m.outline({{x0,y0,19},{c-tab-gap,y0,0},{c-tab-gap,up+gap,round+gap},{c-0.6f,up+gap,0},
                                          {c-0.6f,dn-gap,0},{c-tab-gap,dn-gap,round+gap},{c-tab-gap,y1,0},{x0,y1,19}},106,70);
                add(keyIdPower,"Power",I::power,m.outline({{38,53,8},{60,53,5},{60,84,5},{38,84,8}},49,68.5f));
                add(keyIdHard1,"Date Book",I::calendar,end);
                add(keyIdHard2,"Address",I::contacts,keyMirrored(end,c));
                for(int i:{1,2}) {buttons[i].corner=18;buttons[i].shape=zire21Pod;}
                add(keyIdUp,"Up",I::up,m.outline({{c-tab,y0,0},{c+tab,y0,0},{c+tab,up,round},{c-tab,up,round}},c,53));
                add(keyIdDown,"Down",I::down,m.outline({{c-tab,dn,round},{c+tab,dn,round},{c+tab,y1,0},{c-tab,y1,0}},c,87));
                t.body.push_back(box(c,70,c-x0,(y1-y0)*0.5f,19));
                t.body.push_back(m.oval(c,70,41,15,2.4f));
                finish(128,2);
                return;
            }
            case S::zire31: {
                front({{c,139.5f},{226,136},{284,127},{324,113,0}});
                add(keyIdPower,"Power",I::power,box(17.5f,65.5f,12.4f,22.2f,7));
                const auto key=box(75.4f,65.5f,19.6f,25.8f,12);
                add(keyIdHard1,"Calendar",I::calendar,key);
                add(keyIdHard2,"Contacts",I::contacts,keyMirrored(key,c));
                pad(65.5f,box(c,65.5f,47.8f,41,24),m.oval(c,65.5f,18.8f,10.2f,3.4f));
                t.body.push_back(box(c,65.5f,119.6f,51.4f,27));
                finish(146,2,24);
                return;
            }
            case S::zire71: {
                // Two joined pairs inside a band that widens round the knob.
                constexpr float cy=53;
                t.body.push_back(both({{c,cy-29},{c+16,cy-27.6f},{c+31,cy-22},{c+43,cy-18.2f},{c+62,cy-17.5f},{wide,cy-17.5f,0},
                                       {wide,cy+18.8f,0},{c+62,cy+18.8f},{c+43,cy+19.6f},{c+31,cy+23.6f},{c+16,cy+28},{c,cy+29}},cy));
                t.body.push_back(m.circle(c,cy,10.6f));
                constexpr float y0=cy-14.2f,y1=cy+16.2f;
                const auto outer=m.outline({{c-126,y0,11},{c-87,y0,1},{c-87,y1,1},{c-126,y1,11}},c-106.5f,cy+1);
                const auto inner=m.outline({{c-82,y0,1},{c-42.6f,y0,11},{c-42.6f,y1,11},{c-82,y1,1}},c-62.3f,cy+1);
                add(keyIdHard1,"Date Book",I::calendar,outer);
                add(keyIdHard2,"Address",I::contacts,inner);
                add(keyIdHard3,"Photos",I::photos,keyMirrored(inner,c));
                add(keyIdHard4,"Note Pad",I::notes,keyMirrored(outer,c));
                pad(cy,m.oval(c,cy,26.8f,25.4f,3.2f),m.circle(c,cy,10.9f));
                add(keyIdCapture,"Shutter",I::legend,box(c,118,18,13,12.9f));
                buttons.back().section=DeviceControlSection::sliderBase;
                finish(zire71StripHeight,1,20,11);
                profile.sliderHeight=zire71SliderHeight;
                return;
            }
            case S::zire72: {
                // Pills in stacked pairs, each a little slacker at the corner nearest the five-way's middle.
                const KeyTrace& q=zire72Map;
                front({{c,113},{230,110},{284,103},{324,87.6f,0}});
                const auto top=q.outline({{836,118,14.5f},{1356,118,14.5f},{1356,304,14.5f},{882,304,19},{836,252,14}},1100,210);
                const auto low=q.outline({{872,376,19},{1336,376,14.2f},{1336,500,14},{1288,559,19},{828,559,14.2f},{828,428,14}},1090,468);
                add(keyIdHard1,"Calendar",I::calendar,keyMirrored(top,c));
                add(keyIdHard2,"Contacts",I::contacts,keyMirrored(low,c));
                add(keyIdHard3,"Music",I::music,low);
                add(keyIdHard4,"Camera",I::media,top);
                constexpr float cy=57;
                pad(cy,m.oval(c,cy,55.6f,38.4f,3.5f),box(c,cy,23,16.4f,10));
                t.body.push_back(m.oval(c,cy,41.5f,28.6f,3.5f));
                finish(114,1,25,10);
                return;
            }
            default: break;
        }
        const bool tx=style==S::tx,t5=style==S::tungstenT5,e2=style==S::e2;
        constexpr int height=86;
        constexpr float cy=40;
        front({{c,height-0.4f},{210,cy+44},{260,cy+38},{324,cy+24.8f,0}});
        t.body.push_back(both({{c,-80,0},{wide,-80,0},{wide,cy-23.6f,0},{c+49,cy-23.6f,7.5f},{c+49,cy+36.5f,26},{c,cy+36.5f}},cy));
        const float x[4]={c-116.5f,c-76.3f,c+76.3f,c+116.5f};
        const char* const names[4]={t5 || tx ? "Home" : e2 ? "Calendar" : "Date Book",t5 || tx ? "Calendar" : e2 ? "Contacts" : "Address",
                                    t5 || tx ? "Contacts" : e2 ? "Tasks" : "To Do",tx ? "Web" : t5 ? "Files" : "Note Pad"};
        const I icons[4]={t5 || tx ? I::home : I::calendar,t5 || tx ? I::calendar : I::contacts,
                          t5 || tx ? I::contacts : I::tasks,tx ? I::web : t5 ? I::files : I::notes};
        const float rim=e2 ? 2.9f : 2;
        for(int i=0;i<4;++i) {
            add(KeyId(keyIdHard1+i),names[i],icons[i],box(x[i],cy,17,15,11));
            t.body.push_back(box(x[i],cy,17-rim,15-rim,11-rim));
        }
        pad(cy,box(c,cy,44,30,24),box(c,cy,23,13,8));
        finish(height,1,24,8);
    }
    PalmOneLayout(const PalmOneLayout&)=delete;
};
inline const PalmOneLayout* palmOneLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::tx: {static const PalmOneLayout layout(s);return &layout;}
        case S::e2: {static const PalmOneLayout layout(s);return &layout;}
        case S::tungstenE: {static const PalmOneLayout layout(s);return &layout;}
        case S::tungstenT5: {static const PalmOneLayout layout(s);return &layout;}
        case S::zire21: {static const PalmOneLayout layout(s);return &layout;}
        case S::zire31: {static const PalmOneLayout layout(s);return &layout;}
        case S::zire71: {static const PalmOneLayout layout(s);return &layout;}
        case S::zire72: {static const PalmOneLayout layout(s);return &layout;}
        default: return nullptr;
    }
}
// The fronts of the folded Nokia 9300, 9500 and E90, traced from straight-on photos: two strip units per cover screen
// pixel, one on the E90. The bodies run on above the strip, beside the screen. The 9300's map is from its middle.
constexpr KeyTrace nokia9300CoverMap{0.629f,0,194,0,0.629f,-622.2f},nokia9500CoverMap{1.28f,0,-322.1f,0,1.28f,-680.5f};
constexpr KeyTrace nokiaE90CoverMap{1.0435f,0,-249.8f,0,1.0435f,-622.2f};
inline TracedKeys nokia9300CoverTrace() {
    constexpr KeyTrace m=nokia9300CoverMap;
    constexpr float gap=5.8f,round=2.2f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(21);
    // Three curved columns, the outer two following the rim round the foot.
    const auto side=m.field({{-280,1016,3},{-277,1108},{-272.5f,1212},{-266,1343},{-258,1471},{-243,1597},{-216,1650},{-196,1676},
                             {-172,1703,9},{-103,1703,12},{-112.5f,1610},{-120,1490},{-126,1362},{-130,1245},{-134,1215},{-139,1120},
                             {-140,1075},{-134,1024.5f,3}});
    const auto a=m.line({{-284,1112},{-136,1127}}),b=m.line({{-276,1212},{-200,1222},{-129,1239}});
    const auto c=m.line({{-269,1346},{-123,1365}}),d=m.line({{-260,1474},{-117,1490}}),e=m.line({{-245,1598},{-109,1612}});
    const auto middle=m.field(keyBothSides({{0,1272},{-93,1259,3},{-90,1362},{-85,1487},{-80,1608},{-76,1650},{-66,1716,20},{0,1717}},0));
    const auto f=m.line({{-95,1363},{0,1369},{95,1363}}),g=m.line({{-90,1489},{0,1495},{90,1489}}),h=m.line({{-84,1608},{0,1614},{84,1608}});
    constexpr float at[6][2]={{-205,1065},{-205,1165},{-200,1290},{-195,1420},{-185,1545},{-165,1655}};
    for(int i=0;i<6;++i) {
        const int n=i<2 ? 2*i : 3*i+3;
        k[n]=m.key(side,{&a,&b,&c,&d,&e},at[i][0],at[i][1],gap,round);
        k[i<2 ? n+1 : n+2]=keyMirrored(k[n],194);
    }
    for(int i=0;i<4;++i)k[10+3*i]=m.key(middle,{&f,&g,&h},0,1315+120*float(i),gap,round);
    t.pad={4,8,5,7,6};
    const auto pad=m.at(0,1130);
    t.padX=pad.x;t.padY=pad.y;t.padR=61;t.padInner=27;
    // The rim's two edges.
    t.body.push_back(m.outline(keyBothSides({{-296,1200,0},{-294,1411},{-291,1500},{-283,1565},{-268,1625},{-245,1680},{-212,1727},
                                             {-170,1765},{-118,1792},{-60,1804},{0,1807}},0),0,1400));
    t.body.push_back(m.outline(keyBothSides({{-284,1200,0},{-277,1411},{-273,1500},{-264,1565},{-249,1620},{-226,1669},{-195,1711},
                                             {-156,1742},{-107,1765},{-55,1774},{0,1777}},0),0,1400));
    return t;
}
inline TracedKeys nokia9500CoverTrace() {
    constexpr KeyTrace m=nokia9500CoverMap;
    constexpr float c=398.5f,gap=3.2f,round=2.f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(21);
    // The panel: nearly straight on the left, swept in on the right. The keys stop just short of it.
    auto panel=[&](float in,float top,float foot,float r) {
        return m.field({{271.5f+in,top,2},{271.5f+in,552},{272+in,600},{274+in,671},{278+in,755},{283+in,863},{287+in,foot,r},
                        {512-in,foot,r},{514.6f-in,886},{520-in,809},{524-in,760},{527.5f-in,724},{534-in,680},{538.5f-in,651},
                        {541.6f-in,618},{542.5f-in,590},{542.5f-in,552},{542.5f-in,top,2}});
    };
    t.body.push_back(KeyOutline(keyCornersRounded(panel(0,100,938,18),true),188,0));
    const auto field=panel(1.6f,541,936,16);
    // Flat rows, each one plate but for the half-moon keys hanging from the top of the last four.
    const float rows[6]={606.5f,670,732,796.5f,860,919.5f};
    std::vector<KeyCurve> lines;
    for(float y:rows)lines.push_back(m.line({{262,y},{556,y}}));
    for(int i=0;i<7;++i)
        t.body.push_back(m.key(field,{&lines[0],&lines[1],&lines[2],&lines[3],&lines[4],&lines[5]},c,i==0 ? 575.f : i==6 ? 928.f : (rows[i-1]+rows[i])/2,gap,round));
    // The command keys reach the ring's edge, and the strips over and under it belong to neither side.
    const auto ringLeft=m.loop(397.5f,606,60.5f,60.5f,2,0),ringRight=m.loop(397.5f,606,60.5f,60.5f,2,180);
    const auto endLeft=m.line({{374,530},{374,680}}),endRight=m.line({{421,530},{421,680}});
    for(int i=0;i<2;++i) {
        k[2*i]=m.key(t.body[1+i].line,{&ringLeft,&endLeft},305,i ? 640.f : 575.f,1,1.5f);
        k[2*i+1]=m.key(t.body[1+i].line,{&ringRight,&endRight},492,i ? 640.f : 575.f,1,1.5f);
    }
    constexpr float wide[4]={54,51,48.5f,45.6f},deep[4]={45,42.5f,43,40};
    for(int i=0;i<4;++i) {
        const float y=rows[1+i]+1.4f,w=wide[i],d=deep[i];
        const KeyCurve moon{{-w,0},{-0.86f*w,0.34f*d},{-0.6f*w,0.7f*d},{-0.3f*w,0.93f*d},{0,d}};
        KeyCurve bowl,whole;
        for(const auto& p:moon)bowl.push_back({c+p.x*0.97f,y+p.y*0.97f,p.y==0 ? 1.5f : -1.f});
        for(const auto& p:moon)whole.push_back({c+p.x,y+p.y});
        // The side keys follow the half moon to its foot and part below it.
        auto left=m.line({{c-w-4,y-4},{c-w,y}});
        for(const auto& p:m.line(keyBothSides(whole,c)))if(p.x<187.9f && p.y>left.back().y+0.1f)left.push_back(p);
        left.push_back(m.at(c,y+d));left.push_back(m.at(c,rows[2+i]+3));
        const auto right=keyMirrored(left,188);
        k[9+3*i]=m.key(t.body[3+i].line,{&left},c-95,y+30,1,1.5f);
        k[11+3*i]=m.key(t.body[3+i].line,{&right},c+95,y+30,1,1.5f);
        k[10+3*i]=m.outline(keyBothSides(bowl,c),c,y+d*0.45f);
        // The groove round the half moon opens out where it meets the row above.
        KeyCurve groove{{c-w-6,y-1.6f,0},{c-w-0.5f,y+4}};
        for(size_t j=1;j<moon.size();++j)groove.push_back({c+moon[j].x*1.01f,y+moon[j].y*1.01f});
        t.body.push_back(m.outline(keyBothSides(groove,c),c,y+d*0.45f));
    }
    t.pad={4,8,5,7,6};
    const auto pad=m.at(397.5f,606);
    t.padX=pad.x;t.padY=pad.y;t.padR=62;t.padInner=38;
    return t;
}
inline TracedKeys nokiaE90CoverTrace() {
    constexpr KeyTrace m=nokiaE90CoverMap;
    constexpr float c=398.5f,gap=4.4f,round=2.2f;
    TracedKeys t;
    auto& k=t.keys;
    k.resize(23);
    t.body.push_back(m.outline({{253.5f,200,0},{253.5f,927,17},{543.5f,927,17},{543.5f,200,0}},c,800));
    const auto field=m.field({{256,602,3},{256,925,15},{541,925,15},{541,602,3}});
    auto row=[&](float y,float sag) {return m.line(keyBothSides({{250,y},{325,y+sag*0.7f},{c,y+sag}},c));};
    const auto a=row(716,4.5f),b=row(763,2.5f),d=row(807,3),e=row(852,4),f=row(898,3);
    const auto left=m.line({{c-49,700},{c-49,905}}),right=m.line({{c+49,700},{c+49,905}});
    for(int i=0;i<12;++i)k[11+i]=m.key(field,{&a,&b,&d,&e,&f,&left,&right},c-95+95*float(i%3),741+45*float(i/3),gap,round);
    t.body.push_back(m.key(field,{&f},c,915,gap,round));
    // Applications and C run into the five-way's ring, and the keys in the corners wrap round them.
    const auto ring=m.loop(c,660.8f,59.5f,60,5,0);
    const auto box=m.line({{350,629.5f},{325,629.5f},{305,629.5f},{297,629.7f},{288.5f,633},{285.2f,641},{285,649},{285,671},{285.2f,679},{288.5f,687},{297,690.3f},{305,690.5f},{325,690.5f},{350,690.5f}});
    const auto end=m.line({{354,596},{354,725}}),split=m.line({{250,660},{287,660}});
    k[0]=m.key(field,{&a,&ring,&box,&end,&split},270,617,gap,round);
    k[2]=m.key(field,{&a,&ring,&box,&end,&split},270,701,gap,round);
    k[1]=m.key(m.field({{287,631.5f,10},{287,688.5f,10},{360,688.5f,0},{360,631.5f,0}}),{&ring},310,660,2,round);
    k[3]=keyMirrored(k[0],166);k[4]=keyMirrored(k[1],166);k[5]=keyMirrored(k[2],166);
    tracedPadShape(t,m,c,660.8f,57.5f,58,5,38,36.5f,8);
    t.pad={6,10,7,9,8};
    return t;
}
struct NokiaCoverLayout {
    DeviceButton buttons[23]{};
    TracedKeys traced;
    DeviceControlProfile profile{};
    explicit NokiaCoverLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        static const char* const s80[]={"Left soft key","Right soft key","Call","End","Navi up","Navi left","Navi select","Navi right","Navi down"};
        static const char* const e90[]={"Left soft key","Applications","Call","Right soft key","Clear","End",
                                        "Navi up","Navi left","Navi select","Navi right","Navi down"};
        static const char* const numbers[]={"1","2","3","4","5","6","7","8","9","*","0","#"};
        const bool e=style==S::nokiaE90Closed;
        traced=e ? nokiaE90CoverTrace() : style==S::nokia9500Closed ? nokia9500CoverTrace() : nokia9300CoverTrace();
        const int first=e ? 11 : 9,lid=e ? 46 : style==S::nokia9500Closed ? 60 : 66;
        const int height=e ? 361 : style==S::nokia9500Closed ? 538 : 528;
        profile={2*lid+(e ? 240 : 256),height,buttons,traced.keys.size(),{},0,{},style,0.2f,e ? 1 : 2,0,height};
        profile.lidLeft=profile.lidRight=lid;
        for(int n=0;n<int(profile.count);++n) {
            auto& b=buttons[n];
            b.key=e ? communicatorPhoneKey(n) : nokiaS80CoverKey(n);
            b.label=n>=first ? numbers[n-first] : e ? e90[n] : s80[n];
            b.icon=DeviceControlIcon::legend;
            b.section=DeviceControlSection::keyboard;
            if(!traced.keys[n].line.empty())b.bounds=traced.keys[n].bounds();
        }
        tracedPadButtons(buttons,traced);
    }
    NokiaCoverLayout(const NokiaCoverLayout&)=delete;
};
inline const NokiaCoverLayout* nokiaCoverLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::nokia9300Closed: {static const NokiaCoverLayout layout(s);return &layout;}
        case S::nokia9500Closed: {static const NokiaCoverLayout layout(s);return &layout;}
        case S::nokiaE90Closed: {static const NokiaCoverLayout layout(s);return &layout;}
        default: return nullptr;
    }
}
// Pocket PCs under a 240-wide screen, two strip units per pixel, drawn from traced keys: the Compaq iPAQ H3600, H3700
// and H3800, the HP Jornada 545 and 548, the Casio EM-500, E-700 and E-55, the Philips Nino and the Dell Axim X3, X3i,
// X30 and X5. The Casio A-51's keyboard is one unit per pixel.
struct PocketPcLayout {
    std::vector<DeviceButton> buttons;
    TracedKeys traced;
    DeviceControlProfile profile{};
    // The body's parts: the front, the dish round each of the four app keys, then the iPAQs' hollow round the joypad
    // and its bevel and face. The Casios have a metal piece under each key, one joining the lower two, the groove round
    // each, the ring round the controller and the dark plate over a silver front. The A-51 has its keyboard's well. The
    // Axims have the five-way's dish after the four keys', then each key's face inside its polished ring.
    static constexpr int front=0, dishes=1, hollow=5, bevel=6, face=7;
    static constexpr int metal=1, groove=3, ring=5, plate=6, well=1;
    static constexpr int dish=5, faces=6, edgeKeys=10;

    explicit PocketPcLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        using I=DeviceControlIcon;
        constexpr KeyTrace m{1,0,0,0,1,0};
        constexpr float c=240;
        auto& t=traced;
        auto both=[&](const KeyCurve& half,float y) {return m.outline(keyBothSides(half,c),c,y);};
        // The front down to its lower edge, given from the middle out.
        auto front=[&](const KeyCurve& edge) {
            KeyCurve half{{c,-80,0},{edge.back().x,-80,0}};
            for(size_t i=edge.size();i--;)half.push_back(edge[i]);
            t.body.push_back(both(half,20));
        };
        auto finish=[&](int height) {
            profile={480,height,buttons.data(),buttons.size(),{},0,{},style,0.5f,2,0};
        };
        if(style==S::jornada545 || style==S::jornada548) {
            front({{c,300,0},{560,300,0}});
            // Ovals leaning out at the top.
            auto key=[&](float x,float y,float out) {
                return KeyTrace{0.927f,0.375f,x,-0.375f,0.927f,y}.oval(0,0,30+out,46+out,2);
            };
            const auto outer=key(49,81,0),inner=key(177,105,0);
            add(keyIdHard1,"Home",I::home,outer);
            add(keyIdHard2,"Contacts",I::contacts,inner);
            add(keyIdHard3,"Calendar",I::calendarGrid,keyMirrored(inner,c));
            add(keyIdHard4,"Tasks",I::tasks,keyMirrored(outer,c));
            const auto wide=key(50,82,6),near=key(178,106,6);
            for(const auto& o:{wide,near,keyMirrored(near,c),keyMirrored(wide,c)})t.body.push_back(o);
            finish(178);
            return;
        }
        if(style==S::philipsNino) {
            front({{c,300,0},{560,300,0}});
            add(keyIdHard1,"Record",I::legend,m.oval(427,33,32.5f,18.5f,2));
            finish(66);
            return;
        }
        if(style==S::casioA51) {
            casioA51();
            return;
        }
        if(style==S::aximX3 || style==S::aximX3i) {
            // The body is 1.39 times the screen's width, so the strip is the body's: 0.72 of a unit per half pixel. From
            // the middle out and down from the print under the screen.
            constexpr float k=0.72f;
            const KeyTrace q{k,0,c,0,k,-64*k};
            front({{c,137.5f},{480,132.5f,33}});
            static const char* const names[]={"Calendar","Contacts","Inbox","Home"};
            constexpr I icons[]={I::calendarGrid,I::contacts,I::inbox,I::home};
            constexpr float x[]={-220,-131,131,220},row=152;
            for(int i=0;i<4;++i)add(KeyId(keyIdHard1+i),names[i],icons[i],q.circle(x[i],row,31.5f*k));
            // Half a key runs off each side, its touch area up to the window's edge.
            auto half=[&](float from) {return m.outline({{from,45.8f,0},{36,45.8f,5},{36,81,5},{from,81,0}},18,63.4f);};
            add(keyIdVoice,"Record",I::legend,half(0));
            add(keyIdWireless,style==S::aximX3 ? "Media Player" : "Wireless",I::legend,keyMirrored(half(0),c));
            // Nearly a pill: flat for the middle third, then round ends.
            auto five=[&](float w,float h) {
                KeyCurve half;
                for(int i=0;i<=16;++i) {
                    const float a=i*0.19634954f;
                    half.push_back({w*(0.3f+0.7f*std::sin(a)),row-h*std::cos(a)});
                }
                return q.outline(keyBothSides(half,0),0,row);
            };
            for(float at:x)t.body.push_back(q.circle(at,row,37.5f*k));
            t.body.push_back(five(79.5f,59));
            for(float at:x)t.body.push_back(q.circle(at,row,26*k));
            t.body.push_back(half(-30));
            t.body.push_back(keyMirrored(half(-30),c));
            t.nav=five(72.8f,53.5f);
            t.select=q.outline({{-42,row-21,15},{42,row-21,15},{42,row+21,15},{-42,row+21,15}},0,row);
            joypad(c,t.nav.cy,t.nav.x1-c,21*k,"Select",41,27);
            finish(140);
            return;
        }
        if(style==S::aximX5) {
            // 0.79 of a unit per half pixel, as the body is wider than the screen. Its sides taper to the foot, where the
            // real one runs on for another 90 half pixels under the five-way.
            constexpr float k=0.79f;
            const KeyTrace q{k,0,c,0,k,-56*k};
            front({{c,187.5f},{449,184,42},{463,125},{469,100},{475,68},{479.5f,35},{484,0},{492,-60,0}});
            static const char* const names[]={"Calendar","Contacts","Inbox","Home"};
            constexpr I icons[]={I::calendarGrid,I::contacts,I::inbox,I::home};
            constexpr float x[]={-220,-139,139,220},y[]={119,154,154,119},middle=175;
            for(int i=0;i<4;++i)add(KeyId(keyIdHard1+i),names[i],icons[i],q.circle(x[i],y[i],33.5f*k));
            for(int i=0;i<4;++i)t.body.push_back(q.circle(x[i],y[i],40*k));
            t.body.push_back(q.circle(0,middle,88*k));
            for(int i=0;i<4;++i)t.body.push_back(q.circle(x[i],y[i],26*k));
            t.nav=q.circle(0,middle,85*k);
            t.select=q.circle(0,middle,52.5f*k);
            joypad(c,t.nav.cy,85*k,52.5f*k,"Select",52,52);
            finish(190);
            return;
        }
        if(style==S::casioEm500 || style==S::casioE700 || style==S::casioE55) {
            casioFront(style);
            return;
        }
        // The app keys either side, outer and inner, in dishes set a little higher and further out.
        auto apps=[&](float outX,float outY,float inX,float inY,float r,float dish,float dx,float dy) {
            const char* const names[4]={"Calendar","Contacts",style==S::ipaqH3600 ? "Q" : "Inbox","iPAQ Task"};
            const I icons[4]={I::calendarGrid,I::contacts,style==S::ipaqH3600 ? I::legend : I::inbox,I::taskSwitch};
            const float x[4]={c-outX,c-inX,c+inX,c+outX},y[4]={outY,inY,inY,outY};
            for(int i=0;i<4;++i)add(KeyId(keyIdHard1+i),names[i],icons[i],m.circle(x[i],y[i],r));
            for(int i=0;i<4;++i)t.body.push_back(m.circle(x[i]+(i<2 ? -dx : dx),y[i]-dy,dish));
        };
        if(style==S::ipaqH3800) {
            front({{c,257},{310,252},{380,236},{430,215},{480,176},{520,140,0}});
            apps(203,127.5f,150.5f,89.5f,22,30,3,10);
            constexpr float y=128;
            t.body.push_back(both({{c,58},{286,60},{316,74},{332,y},{316,182},{286,197},{c,200}},y));
            t.body.push_back(m.oval(c,y,126.5f,56,2));
            t.body.push_back(m.oval(c,y,103,48,2));
            t.nav=m.oval(c,y,131,60.5f,2);
            joypad(c,y,131,20,"Action");
            finish(261);
            return;
        }
        front({{c,282},{300,274},{360,257},{420,231},{480,197},{520,160,0}});
        apps(186.5f,79,118,61,22,33,1,5);
        // The joypad's chrome collar has four waisted lobes.
        constexpr float y=144;
        auto collar=[&](float wide,float tall) {
            KeyCurve half;
            for(const auto& p:KeyCurve{{0,50},{31,51.7f},{46,58},{58,70},{71,85},{86,95},{100,107},{108,123},{111,143},{108,163},{100,180},
                                       {86,193},{71,202},{60,213},{50,227},{35,236},{0,239}})
                half.push_back({c+p.x*wide,y+(p.y-144.5f)*tall});
            return both(half,y);
        };
        t.body.push_back(collar(1.14f,1.1f));
        t.body.push_back(m.oval(c,y,92,73,2));
        t.body.push_back(m.oval(c,y,84,69,2));
        t.nav=collar(1,1);
        joypad(c,y,112,18,"Action");
        finish(286);
    }
    PocketPcLayout(const PocketPcLayout&)=delete;

 private:
    void add(KeyId key, const char* label, DeviceControlIcon icon, const KeyOutline& o) {
        traced.keys.push_back(o);
        buttons.push_back({key,o.bounds(),label,icon});
    }
    // far and tall are how far the direction marks sit from its middle, far 0 for the usual share of its reach.
    void joypad(float x, float y, float reach, float inner, const char* middle, int far=0, int tall=43) {
        auto& t=traced;
        using I=DeviceControlIcon;
        const KeyId parts[5]={keyIdUp,keyIdDown,keyIdLeft,keyIdRight,keyIdSelect};
        const char* const names[5]={"Up","Down","Left","Right",middle};
        const I icons[5]={I::up,I::down,I::left,I::right,I::select};
        const int cx=int(x),cy=int(y);
        if(!far)far=int(reach*0.62f);
        const SDL_Rect places[5]={{cx-10,cy-tall-5,20,10},{cx-10,cy+tall-5,20,10},{cx-far-10,cy-10,20,20},{cx+far-10,cy-10,20,20},{cx-12,cy-12,24,24}};
        for(int i=0;i<5;++i) {
            t.pad[i]=int(buttons.size());
            t.keys.push_back({});
            buttons.push_back({parts[i],places[i],names[i],icons[i]});
        }
        t.padX=x;t.padY=y;t.padR=reach;t.padInner=inner;
    }
    // Two rounds of radius r in one piece, neck either side of its middle line at the waist.
    static KeyOutline joined(const KeyTrace& q, float ax, float ay, float bx, float by, float r, float neck) {
        const float dx=bx-ax,dy=by-ay,far=std::hypot(dx,dy),u=dx/far,v=dy/far;
        KeyCurve half;
        for(float a:{180.f,155.f,130.f,105.f,80.f,58.f})half.push_back({r*std::cos(a*0.017453293f),r*std::sin(a*0.017453293f)});
        half.push_back({far*0.5f,neck});
        for(size_t i=6;i--;)half.push_back({far-half[i].x,half[i].y});
        for(size_t i=half.size()-1;--i;)half.push_back({half[i].x,-half[i].y});
        for(auto& p:half)p={ax+p.x*u-p.y*v,ay+p.x*v+p.y*u};
        return q.outline(half,ax,ay);
    }
    // The Casios' bodies are wider than the screen, so the strip is the body's width: 0.74 of a strip unit per half pixel.
    void casioFront(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        using I=DeviceControlIcon;
        const bool e55=style==S::casioE55,em500=style==S::casioEm500;
        constexpr float k=0.74f;
        const float top=e55 ? 58 : 60;
        const KeyTrace q{k,0,84*k,0,k,-top*k};
        auto& t=traced;
        struct Round {float x,y,r;};
        const Round menu=em500 ? Round{426,116,33} : Round{410,117,32},left=em500 ? Round{399,208,38} : e55 ? Round{356.5f,212,32} : Round{389,208,37},
                    right=em500 ? Round{502,167,38} : e55 ? Round{467.5f,167,31} : Round{485,172,37},pad=em500 ? Round{34,175,81} : e55 ? Round{59,163,74} : Round{33,165,76};
        auto disc=[&](const Round& o,float more=0) {return q.circle(o.x,o.y,(o.r+more)*k);};
        // The E-55's menu key comes to a soft point at its foot.
        add(keyIdHard1,"Menu",I::menu,e55 ? q.outline({{368,98},{391,89},{414,98},{424,118},{416,138},{395,152},{375,145},{362,122}},392,119) : disc(menu));
        add(keyIdHard2,"Calendar",I::calendarGrid,disc(left));
        add(keyIdHard3,"Contacts",I::contacts,disc(right));
        const float edge=em500 ? 0 : -8;
        t.body.push_back(e55 ? q.outline({{-130,-80,0},{620,-80,0},{620,500,0},{-130,500,0}},200,100)
                             : q.outline({{-130,-80,0},{620,-80,0},{620,240+edge,0},{560,266+edge},{530,279+edge},{440,289+edge},{250,296+edge},{20,295+edge},{-36,290+edge},
                                          {-66,272+edge},{-84,244+edge},{-90,205+edge,0},{-130,205,0}},200,100));
        if(e55) {
            t.body.push_back(disc({396,116,42}));
            t.body.push_back(joined(q,362,209,477,164,42,16));
            t.body.push_back(disc({396,116,45}));
            t.body.push_back(joined(q,362,209,477,164,45,19));
            t.body.push_back(disc({66,158,89}));
        } else {
            t.body.push_back(disc(menu,1));
            t.body.push_back(joined(q,left.x,left.y,right.x,right.y,left.r+2,16));
            t.body.push_back(disc(menu,10));
            t.body.push_back(joined(q,left.x,left.y,right.x,right.y,left.r+11,25));
            t.body.push_back(disc(pad,5));
            t.body.push_back(em500 ? q.outline({{-130,-200,0},{-98,-60},{-72,40},{-62,92},{-46,140},{34,175,0},{45,255},{58,269},{86,280},{200,286},{350,282},{480,269},{580,252,0},{580,-200,0}},200,100)
                                   : q.outline({{-130,-200,0},{-90,-60},{-64,40},{-55,92},{-40,135},{33,165,0},{48,252},{60,262},{86,270},{200,277},{350,273},{489,262},{580,247,0},{580,-200,0}},200,100));
        }
        t.nav=disc(pad);
        joypad(t.nav.cx,t.nav.cy,pad.r*k,(e55 ? 40 : em500 ? 40 : 38)*k,"Select");
        profile={480,e55 ? 158 : em500 ? 176 : 170,buttons.data(),buttons.size(),{},0,{},style,0.5f,2,0};
    }
    // The A-51's Japanese keyboard, square caps on a 30.7 unit pitch. Ids follow the A-11's for the keys both have.
    void casioA51() {
        using I=DeviceControlIcon;
        constexpr KeyTrace m{1,0,0,0,1,0};
        constexpr float pitch=30.72f,gap=3.4f;
        auto cap=[&](float x0,float y0,float x1,float y1) {
            return m.outline({{x0,y0,3},{x1,y0,3},{x1,y1,3},{x0,y1,3}},(x0+x1)*0.5f,(y0+y1)*0.5f);
        };
        struct Key {int id; const char* label; float x0, x1;};
        std::array<KeyOutline,casioA11KeyCount+5> at;
        std::array<const char*,casioA11KeyCount+5> names{};
        auto row=[&](int r,std::initializer_list<Key> keys) {
            const float y=38.5f+r*pitch;
            for(const auto& k:keys) {at[k.id]=cap(k.x0,y,k.x1-gap,y+pitch-gap);names[k.id]=k.label;}
        };
        // A run of single keys from x.
        auto run=[&](int r,float x,std::initializer_list<std::pair<int,const char*>> keys) {
            for(const auto& [id,label]:keys) {row(r,{{id,label,x,x+pitch}});x+=pitch;}
        };
        constexpr float left=11.5f,end=472;
        run(0,left,{{0,"Esc"},{1,"1"},{2,"2"},{3,"3"},{4,"4"},{5,"5"},{6,"6"},{7,"7"},{8,"8"},{9,"9"},{10,"0"},{11,"Minus"},{12,"Caret"},{27,"Yen"},{13,"Backspace"}});
        run(1,left,{{14,"Tab"},{15,"Q"},{16,"W"},{17,"E"},{18,"R"},{19,"T"},{20,"Y"},{21,"U"},{22,"I"},{23,"O"},{24,"P"},{59,"At"},{25,"Left bracket"}});
        constexpr float a=left+1.5f*pitch,z=left+2*pitch;
        row(2,{{28,"Caps",left,a}});
        run(2,a,{{29,"A"},{30,"S"},{31,"D"},{32,"F"},{33,"G"},{34,"H"},{35,"J"},{36,"K"},{37,"L"},{38,"Semicolon"},{39,"Colon"},{26,"Right bracket"}});
        row(3,{{41,"Shift",left,z}});
        run(3,z,{{42,"Z"},{43,"X"},{44,"C"},{45,"V"},{46,"B"},{47,"N"},{48,"M"},{49,"Comma"},{50,"Full stop"},{51,"Slash"},{66,"Backslash"},{52,"Up"},{53,"Right shift"}});
        constexpr float alt=a+pitch,none=alt+1.5f*pitch,space=none+pitch,change=left+9*pitch;
        row(4,{{54,"Ctrl",left,a},{56,"Windows",a,alt},{57,"Alt",alt,none},{67,"No conversion",none,space},{58,"Space",space,change}});
        run(4,change,{{68,"Conversion"},{69,"Kana"},{70,"Half or full width"},{60,"Left"},{61,"Down"},{62,"Right"}});
        // Enter reaches down a row past the last key of the next.
        constexpr float e0=left+13*pitch,e1=a+12*pitch,y=38.5f+pitch;
        at[40]=m.outline({{e0,y,3},{end-gap,y,3},{end-gap,y+2*pitch-gap,3},{e1,y+2*pitch-gap,3},{e1,y+pitch-gap,2},{e0,y+pitch-gap,3}},(e1+end-gap)*0.5f,y+pitch-3);
        names[40]="Enter";
        // Func, Light and the power key above.
        auto small=[&](float x) {return m.outline({{x,16.5f,1},{x+24,16.5f,1},{x+24,26,6},{x+12,30.5f},{x,26,6}},x+12,23);};
        at[55]=small(337);names[55]="Func";
        at[65]=small(367.5f);names[65]="Light";
        at[63]=m.circle(447,18,12);names[63]="Power";
        for(int i=0;i<int(at.size());++i)if(names[i])add(i==63 ? keyIdPower : casioA11Key(i),names[i],I::legend,at[i]);
        for(auto& b:buttons)b.section=DeviceControlSection::keyboard;
        traced.body.push_back(m.outline({{-20,-20,0},{500,-20,0},{500,300,0},{-20,300,0}},240,100));
        traced.body.push_back(m.outline({{7.5f,34.5f,4},{472.5f,34.5f,4},{472.5f,192.7f,4},{7.5f,192.7f,4}},240,110));
        profile={480,200,buttons.data(),buttons.size(),{},0,{},DeviceControlStyle::casioA51,0.5f,1,0,200};
    }
};
inline const PocketPcLayout* pocketPcLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::ipaqH3600: {static const PocketPcLayout layout(s);return &layout;}
        case S::ipaqH3700: {static const PocketPcLayout layout(s);return &layout;}
        case S::ipaqH3800: {static const PocketPcLayout layout(s);return &layout;}
        case S::jornada545: {static const PocketPcLayout layout(s);return &layout;}
        case S::jornada548: {static const PocketPcLayout layout(s);return &layout;}
        case S::casioEm500: {static const PocketPcLayout layout(s);return &layout;}
        case S::casioE700: {static const PocketPcLayout layout(s);return &layout;}
        case S::casioE55: {static const PocketPcLayout layout(s);return &layout;}
        case S::aximX3: {static const PocketPcLayout layout(s);return &layout;}
        case S::aximX3i: {static const PocketPcLayout layout(s);return &layout;}
        case S::aximX5: {static const PocketPcLayout layout(s);return &layout;}
        case S::philipsNino: {static const PocketPcLayout layout(s);return &layout;}
        case S::casioA51: {static const PocketPcLayout layout(s);return &layout;}
        default: return nullptr;
    }
}
// Handheld PCs with an L-shaped Enter under a 480x240 screen, 1 unit per pixel, drawn and hit from traced keys: the
// Philips Velo 1, the NEC MobilePro 450 (from a photo of a 400, the same body) and the Casio Cassiopeia A-11. Key
// edges are the photos' own across, straightened, and the rows are spread evenly down. The whole strip is the keyboard.
// Ids are placeholders, power is keyIdPower.
struct HandheldPcLayout {
    std::vector<DeviceButton> buttons;
    TracedKeys traced;
    DeviceControlProfile profile{};

    explicit HandheldPcLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        if(style==S::velo1)velo();
        else if(style==S::mobilePro450)mobilePro450();
        else casioA11();
        profile={480,style==S::velo1 ? 222 : style==S::casioA11 ? 210 : 200,buttons.data(),buttons.size(),{},0,{},style,0.5f,1,0,0};
        profile.keyboardHeight=profile.height;
    }
    HandheldPcLayout(const HandheldPcLayout&)=delete;

 private:
    struct Key {int id; const char* label; float x0, x1;};
    float left=0, scale=1, tall=23, corner=4;  // the photo's left edge and scale, a key's height and its corners
    KeyId first=keyInvalid;
    float at(float x) const {return (x-left)*scale;}
    void add(KeyId key, const char* label, const KeyOutline& o) {
        traced.keys.push_back(o);
        buttons.push_back({key,o.bounds(),label,DeviceControlIcon::legend,0,DeviceControlSection::keyboard});
    }
    static KeyOutline box(float x0, float y0, float x1, float y1, float r) {
        return KeyTrace{1,0,0,0,1,0}.outline({{x0,y0,r},{x1,y0,r},{x1,y1,r},{x0,y1,r}},(x0+x1)*0.5f,(y0+y1)*0.5f);
    }
    void row(float y, std::initializer_list<Key> keys) {
        for(const auto& k:keys)add(KeyId(first+k.id),k.label,box(at(k.x0),y,at(k.x1),y+tall,corner));
    }
    // A narrow part beside the second row and a wide foot in the third.
    void enter(int id, float top, float foot, float right, float y0, float y1) {
        const float a=at(top),b=at(foot),c=at(right),low=y1+tall;
        add(KeyId(first+id),"Enter",KeyTrace{1,0,0,0,1,0}.outline({{a,y0,corner},{c,y0,corner},{c,low,corner},{b,low,corner},{b,y1,corner},{a,y1,3}},
                                                                 (b+c)*0.5f,y1+tall*0.5f));
    }
    void velo() {
        left=55;scale=0.2553f;tall=22;corner=11;first=veloKey(0);
        row(53,{{0,"Esc",103,200},{1,"1",236,332},{2,"2",369,465},{3,"3",501,597},{4,"4",632,727},{5,"5",763,857},{6,"6",893,988},
                {7,"7",1023,1117},{8,"8",1153,1248},{9,"9",1282,1377},{10,"0",1412,1506},{11,"Minus",1542,1636},{12,"Backspace",1668,1897}});
        row(86,{{13,"Grave",100,196},{14,"Q",232,328},{15,"W",365,460},{16,"E",499,594},{17,"R",630,725},{18,"T",761,856},{19,"Y",892,987},
                {20,"U",1023,1118},{21,"I",1153,1248},{22,"O",1284,1380},{23,"P",1415,1510},{24,"Equals",1544,1640},{25,"Backslash",1675,1770}});
        enter(26,1803,1742,1902,86,119);
        row(119,{{27,"Tab",97,255},{28,"A",296,392},{29,"S",430,525},{30,"D",562,657},{31,"F",695,790},{32,"G",827,922},{33,"H",958,1053},
                 {34,"J",1090,1185},{35,"K",1220,1315},{36,"L",1352,1447},{37,"Semicolon",1483,1578},{38,"Apostrophe",1615,1710}});
        row(152,{{39,"Shift",96,322},{40,"Z",360,455},{41,"X",495,590},{42,"C",628,723},{43,"V",760,855},{44,"B",892,987},{45,"N",1025,1120},
                 {46,"M",1157,1252},{47,"Comma",1289,1384},{48,"Full stop",1421,1516},{49,"Slash",1552,1647},{50,"Up",1684,1779},{51,"Right shift",1812,1907}});
        // The bottom row's places come from a photo of a whole one, so they're less sure.
        row(189,{{52,"Ctrl",97,259},{53,"Windows",308,411},{54,"Alt",443,607},{55,"Space",649,1275},{56,"Green key",1312,1407},{61,"Key beside Left",1434,1529},
                 {57,"Left",1554,1649},{58,"Down",1684,1779},{59,"Right",1812,1907}});
        add(keyIdPower,"Power",box(28,21,62,37,8));
    }
    void mobilePro450() {
        left=55;scale=0.254f;tall=23.5f;corner=4.6f;first=mobilePro450Key(0);
        row(35,{{0,"Esc",112,194},{1,"1",240,323},{2,"2",370,453},{3,"3",500,583},{4,"4",630,713},{5,"5",758,841},{6,"6",888,970},{7,"7",1017,1100},
                {8,"8",1147,1230},{9,"9",1277,1361},{10,"0",1408,1492},{11,"Minus",1541,1626},{12,"Del",1705,1897}});
        row(68,{{13,"Grave",106,189},{14,"Q",236,320},{15,"W",366,450},{16,"E",497,580},{17,"R",627,709},{18,"T",757,839},{19,"Y",885,968},
                {20,"U",1015,1098},{21,"I",1145,1229},{22,"O",1276,1361},{23,"P",1408,1494},{24,"Equals",1541,1627},{25,"Backslash",1676,1762}});
        enter(26,1808,1722,1898,68,101);
        row(101,{{27,"Tab",104,228},{28,"A",277,359},{29,"S",406,490},{30,"D",536,620},{31,"F",667,750},{32,"G",797,880},{33,"H",926,1009},
                 {34,"J",1058,1141},{35,"K",1189,1273},{36,"L",1321,1406},{37,"Semicolon",1454,1540},{38,"Apostrophe",1588,1674}});
        row(134,{{39,"Shift",100,268},{40,"Z",316,398},{41,"X",446,530},{42,"C",575,659},{43,"V",705,790},{44,"B",837,922},{45,"N",969,1053},
                 {46,"M",1101,1186},{47,"Comma",1233,1318},{48,"Full stop",1366,1452},{49,"Slash",1500,1586},{50,"Up",1633,1742},{51,"Right shift",1790,1898}});
        row(167,{{52,"Ctrl",96,243},{53,"Windows",290,396},{54,"Alt",443,590},{55,"Space",631,1170},{56,"Left bracket",1212,1298},{57,"Right bracket",1346,1431},
                 {58,"Left",1479,1586},{59,"Down",1633,1742},{60,"Right",1790,1898}});
    }
    // No Caps or Fn key. The On and Off halves of the power switch and the backlight key are above the keyboard.
    void casioA11() {
        left=20;scale=0.2443f;tall=23;corner=4;first=casioA11Key(0);
        row(46,{{0,"Esc",108,208},{1,"1",240,336},{2,"2",370,467},{3,"3",500,598},{4,"4",631,728},{5,"5",760,857},{6,"6",888,985},{7,"7",1016,1113},
                {8,"8",1145,1243},{9,"9",1275,1373},{10,"0",1405,1503},{11,"Minus",1535,1635},{13,"Backspace",1663,1893}});
        row(78,{{59,"Grave",100,198},{15,"Q",235,332},{16,"W",367,463},{17,"E",498,595},{18,"R",627,723},{19,"T",760,856},{20,"Y",888,985},{21,"U",1018,1114},
                {22,"I",1146,1242},{23,"O",1275,1372},{24,"P",1406,1504},{12,"Equals",1536,1634},{27,"Backslash",1665,1765}});
        enter(40,1799,1728,1904,78,110);
        row(110,{{14,"Tab",96,263},{29,"A",296,392},{30,"S",428,524},{31,"D",560,656},{32,"F",690,786},{33,"G",822,917},{34,"H",953,1047},{35,"J",1084,1180},
                 {36,"K",1212,1310},{37,"L",1342,1440},{38,"Semicolon",1473,1570},{39,"Apostrophe",1601,1698}});
        row(142,{{41,"Shift",88,322},{42,"Z",360,456},{43,"X",490,586},{44,"C",622,718},{45,"V",752,849},{46,"B",883,979},{47,"N",1014,1110},{48,"M",1143,1241},
                 {49,"Comma",1276,1374},{50,"Full stop",1407,1505},{51,"Slash",1538,1637},{52,"Up",1668,1769},{53,"Right shift",1801,1903}});
        row(174,{{54,"Ctrl",82,250},{56,"Windows",285,383},{57,"Alt",418,581},{58,"Space",617,1246},{25,"Left bracket",1275,1374},{26,"Right bracket",1405,1506},
                 {60,"Left",1538,1640},{61,"Down",1668,1772},{62,"Right",1802,1905}});
        tall=14;corner=2;
        add(keyIdPower,"On",box(45,22,80,36,2));
        add(casioA11Key(64),"Off",box(81.5f,22,116.5f,36,2));
        add(casioA11Key(65),"Backlight",box(418,22,454,36,2));
    }
};
inline const HandheldPcLayout* handheldPcLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::velo1: {static const HandheldPcLayout layout(s);return &layout;}
        case S::mobilePro450: {static const HandheldPcLayout layout(s);return &layout;}
        case S::casioA11: {static const HandheldPcLayout layout(s);return &layout;}
        default: return nullptr;
    }
}
// Messengers with a thumb keyboard, drawn from traced keys: the RIM BlackBerry 950 and 957 (three units per pixel) and
// the first two Danger Hiptops, their screens swivelled open over the keyboard or closed on it (two). The body carries
// on up both sides of the screen. Lid keys are in units from the screen's top, the rest and every body shape from its
// foot.
struct MessengerLayout {
    struct Print {const char* main; const char* second=""; const char* third="";};
    std::vector<DeviceButton> buttons;
    std::vector<Print> prints;
    TracedKeys traced;
    DeviceControlProfile profile{};
    float screen=0;                            // the screen's height
    // The body, then the wheel's slot and the wheel, and on a Hiptop the lid, the keyboard's plate and the line round
    // the second one's number keys.
    static constexpr int body=0, slot=1, wheel=2, lid=3, plate=4, numbers=5;

    explicit MessengerLayout(DeviceControlStyle style) {
        using S=DeviceControlStyle;
        if(style==S::blackberry950)blackberry950();
        else if(style==S::blackberry957)blackberry957();
        else if(style==S::hiptop1 || style==S::hiptop1Closed)hiptop1(style==S::hiptop1);
        else hiptop2(style==S::hiptop2);
        profile.buttons=buttons.data();
        profile.count=buttons.size();
        profile.style=style;
    }
    MessengerLayout(const MessengerLayout&)=delete;

 private:
    static constexpr KeyTrace strip{1,0,0,0,1,0};
    static constexpr auto keyboard=DeviceControlSection::keyboard, main=DeviceControlSection::main, side=DeviceControlSection::lid;
    void add(KeyId key, const char* label, const KeyOutline& o, DeviceControlSection section, Print print) {
        traced.keys.push_back(o);
        buttons.push_back({key,o.bounds(),label,DeviceControlIcon::legend,0,section});
        prints.push_back(print);
    }
    void add(KeyId key, const char* label, const KeyOutline& o, DeviceControlSection section) {add(key,label,o,section,Print{""});}
    void finish(int width, int height, int left, int right, int unit, int tall, bool hides) {
        profile={width,height,buttons.data(),buttons.size(),{},0,{},{},0.2f,unit,0,hides ? height : 0};
        profile.lidLeft=left;profile.lidRight=right;
        screen=float(tall*unit);
    }
    static KeyOutline box(float x0, float y0, float x1, float y1, float r) {
        return strip.outline({{x0,y0,r},{x1,y0,r},{x1,y1,r},{x0,y1,r}},(x0+x1)*0.5f,(y0+y1)*0.5f);
    }
    // An oval key leaning at the top, by turn degrees from flat.
    static KeyOutline leaning(float x, float y, float a, float b, float turn) {
        const float c=std::cos(turn*0.017453293f),s=std::sin(turn*0.017453293f);
        return KeyTrace{c,-s,x,s,c,y}.oval(0,0,a,b,2.1f);
    }
    // A wheel's three parts from y0 to y1, turned up, pressed and turned down, where its touches land.
    void turns(float x0, float x1, float y0, float y1, DeviceControlSection section) {
        static const KeyId ids[3]={keyIdJogUp,keyIdJogPress,keyIdJogDown};
        static const char* const names[3]={"Wheel up","Wheel press","Wheel down"};
        const float part=(y1-y0)/3;
        for(int i=0;i<3;++i)add(ids[i],names[i],box(x0,y0+i*part+0.3f,x1,y0+(i+1)*part-0.3f,2),section);
    }
    struct Place {float x, y; const char* label; Print print;};

    void blackberry950() {
        constexpr float k=0.4357f;
        const KeyTrace m{k,0,-175*k,0,k,-545*k};
        static const Place keys[]={
            {286,668,"Q",{"Q","1"}},{402,644,"W",{"W","2"}},{520,635,"E",{"E","3"}},{636,630,"R",{"R","4"}},{753,627,"T",{"T","5"}},
            {869,627,"Y",{"Y","6"}},{985,630,"U",{"U","7"}},{1101,635,"I",{"I","8"}},{1216,648,"O",{"O","9"}},{1330,667,"P",{"P","0"}},
            {279,795,"A",{"A","*"}},{398,774,"S",{"S","/"}},{516,757,"D",{"D","+"}},{635,748,"F",{"F","-"}},{752,745,"G",{"G","="}},
            {868,745,"H",{"H",":"}},{984,750,"J",{"J","'"}},{1101,758,"K",{"K","\""}},{1216,771,"L",{"L","@"}},{1338,790,"Enter",{"enter"}},
            {281,904,"Alt",{"alt"}},{402,897,"Z",{"Z","_"}},{518,878,"X",{"X","$"}},{635,862,"C",{"C",";"}},{755,857,"V",{"V","?"}},
            {869,857,"B",{"B","!"}},{985,862,"N",{"N",","}},{1101,875,"M",{"M","."}},{1222,896,"Cap",{"cap"}},{808,962,"Symbol",{"symbol"}}};
        int n=0;
        for(const auto& p:keys) {
            const auto c=m.at(p.x,p.y);
            const KeyOutline o=n==19 ? m.outline({{1294,779},{1316,752},{1352,749},{1385,772},{1377,800},{1350,829},{1315,828},{1297,807}},p.x,p.y)
                : n==20 ? m.outline({{236,884},{250,877},{305,879},{321,889},{318,914},{304,932},{286,931},{245,904}},p.x,p.y)
                : n==28 ? m.outline({{1178,908},{1190,872},{1220,858},{1256,864},{1266,886},{1248,921},{1213,936},{1186,930}},p.x,p.y)
                : n==29 ? m.oval(p.x,p.y,106,26,2.6f) : leaning(c.x,c.y,21.4f,16.4f,p.x<808 ? 55 : 125);
            add(blackberryKey(n++),p.label,o,keyboard,p.print);
        }
        turns(504,539,24,114,side);
        add(keyIdBack,"Escape",strip.outline({{502,134},{513,131},{522,140},{540,176},{538,185},{528,187},{504,180},{499,172}},512,164),side,{"back"});
        traced.body.push_back(strip.outline({{8,-260,0},{538,-260,0},{539,-90},{544,-50},{551,-8},{552,40},{552,118,16},{482,206,34},{4,206,36},{0,110},{0,0},{5,-100}},250,60));
        traced.body.push_back(box(501,20-195,541,118-195,7));
        traced.body.push_back(box(504,24-195,539,114-195,5));
        finish(552,204,63,93,3,65,true);
    }
    void blackberry957() {
        const KeyTrace m{0.5647f,0,-97.5f*0.5647f,0,0.638f,-930*0.638f};
        static const Place keys[]={
            {172,1036,"Q",{"Q","1"}},{277,1023,"W",{"W","2"}},{381,1014,"E",{"E","3"}},{488,1009,"R",{"R","4"}},{595,1007,"T",{"T","5"}},
            {705,1007,"Y",{"Y","6"}},{811,1009,"U",{"U","7"}},{917,1014,"I",{"I","8"}},{1022,1021,"O",{"O","9"}},{1128,1032,"P",{"P","0"}},
            {175,1139,"A",{"A","*"}},{281,1127,"S",{"S","/"}},{386,1118,"D",{"D","+"}},{490,1111,"F",{"F","-"}},{597,1107,"G",{"G","="}},
            {705,1107,"H",{"H",":"}},{811,1111,"J",{"J","'"}},{915,1116,"K",{"K","\""}},{1018,1123,"L",{"L","@"}},{1124,1132,"Backspace",{"back"}},
            {184,1256,"Alt",{"alt"}},{288,1239,"Z",{"Z","$"}},{392,1225,"X",{"X","("}},{494,1216,"C",{"C",")"}},{598,1212,"V",{"V","?"}},
            {705,1212,"B",{"B","!"}},{808,1215,"N",{"N",","}},{911,1221,"M",{"M","."}},{1015,1231,"Del",{"del"}},{1119,1243,"Enter",{"enter"}},
            {419,1310,"Num",{"num"}},{652,1304,"Space",{"space"}},{885,1310,"Cap",{"cap"}}};
        int n=0;
        for(const auto& p:keys) {
            const auto c=m.at(p.x,p.y);
            const KeyOutline o=n==31 ? strip.outline({{c.x-82,c.y-10,9},{c.x-68,c.y-19,9},{c.x,c.y-20},{c.x+68,c.y-19,9},{c.x+82,c.y-10,9},{c.x+74,c.y+15,10},{c.x,c.y+18},{c.x-74,c.y+15,10}},c.x,c.y)
                : n>=30 ? leaning(c.x,c.y,37,16,n==30 ? 4 : -4) : leaning(c.x,c.y,26.4f,20.2f,p.x<650 ? 56 : 124);
            add(blackberryKey(n++),p.label,o,keyboard,p.print);
        }
        turns(584,618,64,160,side);
        add(keyIdBack,"Escape",strip.outline({{579,262},{586,250},{606,232},{615,229},{620,240},{620,284},{614,295},{604,291},{586,275}},604,262),side,{"escape"});
        traced.body.push_back(strip.outline({{6,-520,0},{618,-520,0},{621,-250},{624,0},{622,200},{618,273,0},{618,330,0},{6,330,0},{6,273,0},{2,200},{0,0},{3,-250}},300,60));
        traced.body.push_back(box(581,60-480,624,164-480,9));
        traced.body.push_back(box(584,64-480,618,160-480,6));
        finish(624,273,72,72,3,160,true);
    }
    // A whole shape from its left half, which runs from the middle line back to it.
    static KeyOutline mirrored(const KeyTrace& map, KeyCurve half, float middle, float y) {
        for(size_t i=half.size()-1;--i;)half.push_back({2*middle-half[i].x,half[i].y,half[i].r});
        return map.outline(half,middle,y);
    }
    // Moves an outline down.
    static KeyOutline lowered(KeyOutline o, float y) {
        for(auto& p:o.line)p.y+=y;
        return KeyOutline(o.line,o.cx,o.cy+y);
    }
    void pad(float x, float y, float reach, float middle, DeviceControlSection section) {
        static const KeyId ids[4]={keyIdUp,keyIdDown,keyIdLeft,keyIdRight};
        static const char* const names[4]={"Up","Down","Left","Right"};
        static const DeviceControlIcon icons[4]={DeviceControlIcon::up,DeviceControlIcon::down,DeviceControlIcon::left,DeviceControlIcon::right};
        const int cx=int(x),cy=int(y),far=int(reach*0.66f);
        const SDL_Rect places[4]={{cx-10,cy-far-8,20,16},{cx-10,cy+far-8,20,16},{cx-far-8,cy-10,16,20},{cx+far-8,cy-10,16,20}};
        for(int i=0;i<4;++i) {
            traced.pad[i]=int(buttons.size());
            traced.keys.push_back({});
            buttons.push_back({ids[i],places[i],names[i],icons[i],0,section});
            prints.push_back({""});
        }
        traced.padX=x;traced.padY=y;traced.padR=reach;traced.padInner=middle;
    }
    // Open, the lid covers the top of the base, whose ends still show either side of it. Closed, the lid fills the
    // space between the ends.
    void hiptop2(bool open) {
        constexpr float middle=368;
        const KeyTrace m{0.628f,0,-290*0.628f,0,0.69f,-715*0.69f};
        // Closed, the ends sit this much lower against the screen.
        const float down=open ? 320 : 82;
        const auto low=open ? main : side;
        auto both=[&](const KeyCurve& left,float y) {return mirrored(strip,left,middle,y);};
        const auto menu=strip.outline({{37,-58,13},{108,-63,4},{106,-5,4},{29,-1,5}},70,-32);
        const auto jump=strip.outline({{24,158,18},{103,152,4},{102,210,4},{22,212,5},{18,184}},62,183);
        const auto cap=strip.outline({{24,27,24},{58,24},{92,29,25},{98,76},{93,124,24},{57,128},{20,123,24},{14,76}},middle,77);
        const float at=open ? 0 : 82;
        add(hiptopKey(hiptopMenu),"Menu",lowered(menu,down),side,{"menu"});
        add(hiptopKey(hiptopCancel),"Cancel",lowered(keyMirrored(menu,middle),down),side,{"cancel"});
        add(hiptopKey(hiptopJump),"Jump",lowered(jump,at),low,{"jump"});
        add(keyIdBack,"Done",lowered(keyMirrored(jump,middle),at),low,{"done"});
        traced.nav=lowered(KeyOutline(cap.line,57,77),at);
        pad(57,77+at,52,8,low);
        // The phone keys above and below the wheel.
        add(hiptopKey(hiptopEnd),"End call",strip.outline({{651,54+at},{655,32+at},{674,23+at},{692,28+at},{699,42+at},{700,56+at,2},{651,56+at,2}},675,42+at),low,{"end"});
        turns(649,703,57+at,105+at,low);
        add(hiptopKey(hiptopSend),"Call",strip.outline({{651,106+at,2},{700,106+at,2},{699,122+at},{690,139+at},{672,142+at},{656,132+at},{651,116+at}},675,122+at),low,{"send"});
        const float shift=open ? 0 : 82-320;
        if(open) {
            traced.body.push_back(both({{middle,-79,0},{120,-79,0},{88,-78},{50,-68},{23,-46},{8,0},{1,70},{0,140},{5,200},{15,238},{34,258,0},{34,300,0},{middle,300,0}},100));
        } else {
            traced.body.push_back(both({{middle,-420,0},{112,-420,0},{112,-344},{55,-322},{28,-298},{12,-258},{4,-200},{0,-130},{4,-50},{13,-8},{32,20,0},{32,60,0},{middle,60,0}},-100));
        }
        // The slot is the dark column the wheel and both phone keys are in.
        traced.body.push_back(lowered(strip.outline({{647,56},{651,29},{674,19},{695,25},{703,42},{704,55},{707,58,3},{707,104,3},{704,108},{702,126},{692,143},{672,146},{653,135},{647,116},
                                                     {645,104,3},{645,58,3}},675,80),shift));
        traced.body.push_back(lowered(box(649,57,703,105,3),shift));
        if(open) {
            traced.body.push_back(both({{middle,-400,0},{116,-400,0},{116,4,16},{126,12,10},{middle,12,0}},-100));
            traced.body.push_back(both({{middle,-6,0},{121,-6,0},{119,40},{118,140},{124,212},{142,250,9},{middle,250,0}},100));
            traced.body.push_back(m.outline({{862,814,16},{1056,814,12},{1058,880,8},{1086,882,12},{1088,947,8},{1120,949,12},{1122,1015,8},{1170,1017,14},{1170,1081,14},{971,1081,12},
                                             {969,1016,8},{921,1014,12},{919,948,8},{888,946,12},{886,880,8},{862,878,16}},1000,930));
            auto cut=[&](float x,float y,float w,float h) {
                const auto c=m.at(x,y);
                w*=0.314f;h*=0.345f;
                return strip.outline({{c.x-w,c.y-h,6},{c.x,c.y-h-0.8f},{c.x+w,c.y-h,5},{c.x+w,c.y-h*0.1f},{c.x+w*0.72f,c.y+h*0.68f},{c.x+w*0.1f,c.y+h},{c.x-w,c.y+h,8}},c.x,c.y);
            };
            static const Place keys[]={
                {577,779,"1",{"1","!"}},{642,779,"2",{"2","@"}},{708,779,"3",{"3","#"}},{773,779,"4",{"4","$"}},{838,779,"5",{"5","%"}},{903,779,"6",{"6","^"}},
                {969,779,"7",{"7","&"}},{1035,779,"8",{"8","*"}},{1099,779,"9",{"9","("}},{1163,779,"0",{"0",")"}},
                {570,845,"Q",{"q","`"}},{635,845,"W",{"w","|"}},{700,845,"E",{"e","\\"}},{765,845,"R",{"r","{"}},{830,845,"T",{"t","}"}},{895,845,"Y",{"y","","1"}},
                {960,845,"U",{"u","_","2"}},{1025,845,"I",{"i","-","3"}},{1088,845,"O",{"o","+"}},{1150,845,"P",{"p","="}},
                {595,912,"A",{"a"}},{660,912,"S",{"s","["}},{725,912,"D",{"d","]"}},{790,912,"F",{"f",":"}},{856,912,"G",{"g",";"}},{920,912,"H",{"h","","4"}},
                {985,912,"J",{"j","","5"}},{1050,912,"K",{"k","\"","6"}},{1114,912,"L",{"l","'"}},{1180,912,"Del",{"del"}},
                {560,980,"Sym",{"sym"}},{627,980,"Z",{"z"}},{692,980,"X",{"x"}},{758,980,"C",{"c"}},{823,980,"V",{"v","<"}},{888,980,"B",{"b",">"}},{952,980,"N",{"n","","7"}},
                {1020,980,"M",{"m","","8"}},{1087,980,"Comma",{",","?","9"}},{1165,980,"Return",{"enter"}},
                {612,1049,"Shift",{"shift"}},{679,1049,"Alt",{"alt"}},{746,1049,"At",{"@","~"}},{874,1049,"Space",{"space"}},{1003,1049,"Full stop",{".","/","*"}},
                {1070,1049,"Right alt",{"alt","","0"}},{1137,1049,"Right shift",{"shift","","#"}}};
            int n=0;
            for(const auto& p:keys) {
                const float w=n==39 ? 76 : n==43 ? 172 : 50;
                add(hiptopKey(n),p.label,cut(p.x,p.y,w,n<10 ? 42 : 46),keyboard,p.print);
                ++n;
            }
            finish(736,260,128,128,2,160,false);
        } else {
            traced.body.push_back(both({{middle,-420,0},{116,-420,0},{116,8,8},{124,16,6},{middle,16,0}},-100));
            finish(736,20,128,128,2,160,false);
        }
    }
    void hiptop1(bool open) {
        constexpr float middle=350;
        const KeyTrace m{0.498f,0,-47*0.498f,0,0.538f,-700*0.538f};
        // Closed, the ends are fitted to the screen's height.
        const float tall=open ? 1 : 0.947f,drop=open ? 0 : 6+46*tall-320;
        const KeyTrace q{1,0,0,0,tall,drop};
        const auto low=open ? main : side;
        const float at=open ? 0 : 320;
        auto both=[&](const KeyTrace& map,const KeyCurve& left,float y) {return mirrored(map,left,middle,y);};
        add(hiptopKey(hiptopMenu),"Menu",lowered(q.outline({{93,-46,3},{78,110,3},{13,110,3},{20,50},{31,-8},{52,-37},{76,-46}},56,40),320),side,{"menu"});
        add(hiptopKey(hiptopJump),"Jump",lowered(q.outline({{78,115,3},{79,230},{86,296,4},{44,290},{20,272},{10,232},{8,180},{12,115,3}},44,200),at),low,{"jump"});
        turns(645,676,54*tall+drop+at,156*tall+drop+at,low);
        add(keyIdBack,"Back",lowered(q.outline({{636,183,5},{691,183,4},{691,224},{679,284,6},{632,291,5},{636,240}},663,235),at),low,{"back"});
        if(open)traced.body.push_back(both(strip,{{middle,-60,0},{110,-60,0},{84,-52},{52,-44},{30,-22},{14,52},{3,140},{0,190},{4,262},{18,300},{48,321},{100,331},{180,337},{260,339,0},{middle,339,0}},100));
        else traced.body.push_back(both(q,{{middle,-200,0},{110,-200,0},{84,-52},{52,-46},{30,-22},{14,52},{3,140},{0,190},{4,256},{16,286},{40,304},{100,312},{180,314,0},{middle,314,0}},100));
        traced.body.push_back(q.outline({{641,48,16},{680,48,16},{680,162,16},{641,162,16}},660,105));
        traced.body.push_back(q.outline({{645,53,11},{676,53,11},{676,157,11},{645,157,11}},660,105));
        if(open) {
            traced.body.push_back(both(strip,{{middle,-400,0},{94,-400,0},{94,-60,0},{95,-18},{101,0},{116,8},{150,12},{210,14,0},{middle,14,0}},-100));
            traced.body.push_back(both(strip,{{middle,-10,0},{97,-10,0},{92,60},{84,150},{82,210},{88,276},{104,304},{134,317},{190,323},{260,325,0},{middle,325,0}},100));
            // Barrel shaped keys.
            auto cap=[&](float x,float y,float w,float h) {
                const auto c=m.at(x,y);
                w*=0.249f;h*=0.269f;
                return strip.outline({{c.x-w,c.y-h*0.86f,5},{c.x-w*0.55f,c.y-h*0.98f},{c.x,c.y-h},{c.x+w*0.55f,c.y-h*0.98f},{c.x+w,c.y-h*0.86f,5},
                                      {c.x+w,c.y+h*0.82f,6},{c.x+w*0.55f,c.y+h*0.97f},{c.x,c.y+h},{c.x-w*0.55f,c.y+h*0.97f},{c.x-w,c.y+h*0.82f,6}},c.x,c.y);
            };
            static const Place keys[]={
                {364,784,"1",{"1","!"}},{453,791,"2",{"2","\\"}},{541,796,"3",{"3","#"}},{630,799,"4",{"4","$"}},{719,801,"5",{"5","%"}},{808,801,"6",{"6","^"}},
                {896,799,"7",{"7","&"}},{983,796,"8",{"8","*"}},{1069,791,"9",{"9","("}},{1155,784,"0",{"0",")"}},
                {313,879,"Q",{"q"}},{404,886,"W",{"w"}},{495,892,"E",{"e"}},{584,896,"R",{"r"}},{674,898,"T",{"t","{"}},{766,899,"Y",{"y","}"}},
                {855,897,"U",{"u","_"}},{944,894,"I",{"i","-"}},{1033,890,"O",{"o","+"}},{1118,884,"P",{"p","="}},{1203,875,"Del",{"del"}},
                {357,999,"A",{"a"}},{450,1007,"S",{"s"}},{540,1012,"D",{"d"}},{632,1015,"F",{"f","["}},{722,1017,"G",{"g","]"}},{812,1016,"H",{"h",":"}},
                {903,1013,"J",{"j",";"}},{992,1009,"K",{"k","\""}},{1079,1003,"L",{"l","'"}},{1186,992,"Return",{"return"}},
                {303,1116,"Power",{"power"}},{396,1124,"Z",{"z"}},{488,1130,"X",{"x"}},{582,1134,"C",{"c"}},{675,1136,"V",{"v"}},{768,1136,"B",{"b"}},
                {863,1134,"N",{"n","<"}},{953,1130,"M",{"m",">"}},{1038,1125,"Comma",{",","?"}},
                {345,1228,"Shift",{"shift"}},{440,1236,"Alt",{"alt"}},{535,1240,"At",{"@","~"}},{770,1243,"Space",{"space"}},{1004,1232,"Full stop",{".","/"}}};
            int n=0;
            for(const auto& p:keys) {
                const bool first=n<10,power=n==31;
                const auto o=n==43 ? box(m.at(595,0).x,m.at(0,1208).y,m.at(945,0).x,m.at(0,1279).y,10)
                                   : cap(p.x,p.y,n==30 ? 110 : n==20 ? 70 : n==39 ? 66 : 74,first ? 62 : n>=40 ? 66 : 76);
                add(power ? keyIdPower : hiptopKey(n),p.label,o,keyboard,p.print);
                ++n;
            }
            const auto round=m.at(1172,1147);
            pad(round.x,round.y,44,7,keyboard);
            finish(700,340,110,110,2,160,false);
        } else {
            traced.body.push_back(both(strip,{{middle,-420,0},{97,-420,0},{94,-240},{84,-130},{82,-80},{86,-30},{94,2},{110,12},{150,14,0},{middle,14,0}},-100));
            finish(700,20,110,110,2,160,false);
        }
    }
};
inline const MessengerLayout* messengerLayout(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    switch(s) {
        case S::blackberry950: {static const MessengerLayout layout(s);return &layout;}
        case S::blackberry957: {static const MessengerLayout layout(s);return &layout;}
        case S::hiptop1: {static const MessengerLayout layout(s);return &layout;}
        case S::hiptop1Closed: {static const MessengerLayout layout(s);return &layout;}
        case S::hiptop2: {static const MessengerLayout layout(s);return &layout;}
        case S::hiptop2Closed: {static const MessengerLayout layout(s);return &layout;}
        default: return nullptr;
    }
}
// The traced keys a style's art is drawn and hit from, null for one without them.
inline const TracedKeys* tracedKeys(DeviceControlStyle s) {
    using S=DeviceControlStyle;
    if(s==S::ngage || s==S::ngageQd)return &ngageLayout(s).traced;
    if(s>=S::nokia6600 && s<=S::nokiaN95BlackMedia)return &s60Layout(s).traced;
    if(const auto* treo=treoLayout(s))return &treo->traced;
    if(const auto* front=zaurusFrontLayout(s))return &front->traced;
    if(clieTracedStyle(s))return &clieTracedLayout(s).traced;
    if(const auto* palm=palmLayout(s))return &palm->traced;
    if(const auto* other=palmOsLayout(s))return &other->traced;
    if(const auto* one=palmOneLayout(s))return &one->traced;
    if(const auto* cover=nokiaCoverLayout(s))return &cover->traced;
    if(const auto* pocket=pocketPcLayout(s))return &pocket->traced;
    if(const auto* handheld=handheldPcLayout(s))return &handheld->traced;
    if(const auto* messenger=messengerLayout(s))return &messenger->traced;
    return nullptr;
}

inline const DeviceControlProfile& deviceControls(DeviceArt art, bool gamepad) {
    // CLIE PEG-TG50: round Home and Graffiti keys at the ends of the app row, five slim keys in
    // a raised bar between them (Date Book, Address, the scroll rocker split across its middle,
    // To Do, Memo Pad), then the QWERTY keyboard. The Jog Dial and Back sit beside
    // the middle of the LCD on the left side of the body.
    constexpr auto kb=DeviceControlSection::keyboard;
    static const DeviceButton tg50[] = {
        {keyIdHome, {6,30,24,24}, "Home", DeviceControlIcon::home, 12},
        {keyIdHard1, {42,32,44,16}, "Date Book", DeviceControlIcon::calendar, 8},
        {keyIdHard2, {90,32,44,16}, "Address", DeviceControlIcon::phone, 8},
        {keyIdUp, {138,32,44,8}, "Up", DeviceControlIcon::up, 8, DeviceControlSection::main, {138,32,44,16}},
        {keyIdDown, {138,40,44,8}, "Down", DeviceControlIcon::down, 8, DeviceControlSection::main, {138,32,44,16}},
        {keyIdHard3, {186,32,44,16}, "To Do", DeviceControlIcon::tasks, 8},
        {keyIdHard4, {234,32,44,16}, "Memo Pad", DeviceControlIcon::memo, 8},
        {keyIdGraffiti, {290,30,24,24}, "Graffiti", DeviceControlIcon::graffiti, 12},
        // Keys 27x22 on a 31-unit pitch, rows 31 apart; each row below starts half a key in. Ids
        // follow the ROM's key matrix; the modifier column is Caps, Tab, Shift, Ctrl, Blue, Red
        // on drives 2-7, as in uARM's TG50 model.
        {tg50Key(2,1), {7,68,27,22}, "Q", DeviceControlIcon::legend, 0, kb},
        {tg50Key(2,2), {38,68,27,22}, "W", DeviceControlIcon::legend, 0, kb},
        {tg50Key(2,3), {69,68,27,22}, "E", DeviceControlIcon::legend, 0, kb},
        {tg50Key(2,4), {100,68,27,22}, "R", DeviceControlIcon::legend, 0, kb},
        {tg50Key(2,5), {131,68,27,22}, "T", DeviceControlIcon::legend, 0, kb},
        {tg50Key(3,1), {162,68,27,22}, "Y", DeviceControlIcon::legend, 0, kb},
        {tg50Key(3,2), {193,68,27,22}, "U", DeviceControlIcon::legend, 0, kb},
        {tg50Key(3,3), {224,68,27,22}, "I", DeviceControlIcon::legend, 0, kb},
        {tg50Key(3,4), {255,68,27,22}, "O", DeviceControlIcon::legend, 0, kb},
        {tg50Key(3,5), {286,68,27,22}, "P", DeviceControlIcon::legend, 0, kb},
        {tg50Key(4,1), {23,99,27,22}, "A", DeviceControlIcon::legend, 0, kb},
        {tg50Key(4,2), {54,99,27,22}, "S", DeviceControlIcon::legend, 0, kb},
        {tg50Key(4,3), {85,99,27,22}, "D", DeviceControlIcon::legend, 0, kb},
        {tg50Key(4,4), {116,99,27,22}, "F", DeviceControlIcon::legend, 0, kb},
        {tg50Key(4,5), {147,99,27,22}, "G", DeviceControlIcon::legend, 0, kb},
        {tg50Key(2,6), {178,99,27,22}, "H", DeviceControlIcon::legend, 0, kb},
        {tg50Key(3,6), {209,99,27,22}, "J", DeviceControlIcon::legend, 0, kb},
        {tg50Key(4,6), {240,99,27,22}, "K", DeviceControlIcon::legend, 0, kb},
        {tg50Key(5,6), {271,99,27,22}, "L", DeviceControlIcon::legend, 0, kb},
        {tg50Key(3,0), {7,130,43,22}, "Tab", DeviceControlIcon::legend, 0, kb},
        {tg50Key(5,1), {54,130,27,22}, "Z", DeviceControlIcon::legend, 0, kb},
        {tg50Key(5,2), {85,130,27,22}, "X", DeviceControlIcon::legend, 0, kb},
        {tg50Key(5,3), {116,130,27,22}, "C", DeviceControlIcon::legend, 0, kb},
        {tg50Key(5,4), {147,130,27,22}, "V", DeviceControlIcon::legend, 0, kb},
        {tg50Key(5,5), {178,130,27,22}, "B", DeviceControlIcon::legend, 0, kb},
        {tg50Key(6,1), {209,130,27,22}, "N", DeviceControlIcon::legend, 0, kb},
        {tg50Key(6,2), {240,130,27,22}, "M", DeviceControlIcon::legend, 0, kb},
        {tg50Key(7,6), {271,130,42,22}, "Backspace", DeviceControlIcon::legend, 0, kb},
        {tg50Key(5,0), {20,161,41,22}, "Ctrl", DeviceControlIcon::legend, 0, kb},
        {tg50Key(6,0), {65,161,47,22}, "Blue shift", DeviceControlIcon::legend, 0, kb},
        {tg50Key(7,2), {116,161,27,22}, "Minus", DeviceControlIcon::legend, 0, kb},
        {tg50Key(6,3), {147,161,27,22}, "Comma", DeviceControlIcon::legend, 0, kb},
        {tg50Key(6,4), {178,161,27,22}, "Full stop", DeviceControlIcon::legend, 0, kb},
        {tg50Key(6,5), {209,161,27,22}, "Up", DeviceControlIcon::legend, 0, kb},
        {tg50Key(7,5), {240,161,58,22}, "Enter", DeviceControlIcon::legend, 0, kb},
        {tg50Key(4,0), {20,192,41,22}, "Shift", DeviceControlIcon::legend, 0, kb},
        {tg50Key(7,0), {65,192,47,22}, "Red shift", DeviceControlIcon::legend, 0, kb},
        {tg50Key(7,1), {116,192,58,22}, "Space", DeviceControlIcon::legend, 0, kb},
        {tg50Key(7,3), {178,192,27,22}, "Left", DeviceControlIcon::legend, 0, kb},
        {tg50Key(6,6), {209,192,27,22}, "Down", DeviceControlIcon::legend, 0, kb},
        {tg50Key(7,4), {240,192,27,22}, "Right", DeviceControlIcon::legend, 0, kb},
        {tg50Key(2,0), {271,192,27,22}, "Caps lock", DeviceControlIcon::legend, 0, kb},
        // Side tab: the Jog Dial rolls up and down either side of its press, then Back.
        clieJogKey(0,-236),clieJogKey(1,-236),clieJogKey(2,-236),clieJogKey(3,-236),
    };
    static const DeviceControlProfile tg50Profile{320,232,tg50,std::size(tg50),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::tg50,0.3f,1,0,176,clieJogTab(-236,208),clieJogWidth};
    // TG50 with the PEGA-GC10 clipped over its keyboard. Below: the app row, then the whole pad
    // where the keyboard was: the arrow dish on the left, A and B in the right dish, Home and Menu
    // with X and Y under them in the middle and the Hold slide on the bottom edge. Around (rotated
    // to landscape): a grip either side of the screen, 150 wide and authored 320 tall, the arrow and
    // A/B dishes low and outward where thumbs rest, Home, X, Menu, Y and Hold in a row above them.
    // Hits are bigger than the drawn keys for thumbs: an arrow or A/B key's shape is its dish
    // (deviceGamepadDishAt), the other round keys hit a circle of deviceGamepadHitRadius.
    constexpr auto padBelow=DeviceControlSection::below;
    constexpr auto padAround=DeviceControlSection::around;
    using Icon=DeviceControlIcon;
    static const DeviceButton tg50Gamepad[] = {
        {keyIdHome, {6,30,24,24}, "Home", Icon::home, 12, padBelow},
        {keyIdHard1, {42,32,44,16}, "Date Book", Icon::calendar, 8, padBelow},
        {keyIdHard2, {90,32,44,16}, "Address", Icon::phone, 8, padBelow},
        {keyIdUp, {138,32,44,8}, "Up", Icon::up, 8, padBelow, {138,32,44,16}},
        {keyIdDown, {138,40,44,8}, "Down", Icon::down, 8, padBelow, {138,32,44,16}},
        {keyIdHard3, {186,32,44,16}, "To Do", Icon::tasks, 8, padBelow},
        {keyIdHard4, {234,32,44,16}, "Memo Pad", Icon::memo, 8, padBelow},
        {keyIdGraffiti, {290,30,24,24}, "Graffiti", Icon::graffiti, 12, padBelow},
        {keyIdPadUp, {46,73,28,28}, "Pad up", Icon::up, 14, padBelow, {11,65,98,98}},
        {keyIdPadDown, {46,127,28,28}, "Pad down", Icon::down, 14, padBelow, {11,65,98,98}},
        {keyIdPadLeft, {19,100,28,28}, "Pad left", Icon::left, 14, padBelow, {11,65,98,98}},
        {keyIdPadRight, {73,100,28,28}, "Pad right", Icon::right, 14, padBelow, {11,65,98,98}},
        {keyIdPadB, {263,81,30,30}, "B", Icon::legend, 15, padBelow, {211,65,98,98}},
        {keyIdPadA, {227,117,30,30}, "A", Icon::legend, 15, padBelow, {211,65,98,98}},
        {keyIdPadHome, {124,84,24,24}, "Pad Home", Icon::legend, 12, padBelow},
        {keyIdPadMenu, {172,84,24,24}, "Pad Menu", Icon::legend, 12, padBelow},
        {keyIdPadX, {110,138,26,26}, "X", Icon::legend, 13, padBelow},
        {keyIdPadY, {184,138,26,26}, "Y", Icon::legend, 13, padBelow},
        {keyIdPadHold, {136,194,48,11}, "Hold", Icon::legend, 5.5f, padBelow},
        {keyIdPadUp, {52,144,28,28}, "Pad up", Icon::up, 14, padAround, {17,137,98,98}},
        {keyIdPadDown, {52,200,28,28}, "Pad down", Icon::down, 14, padAround, {17,137,98,98}},
        {keyIdPadLeft, {24,172,28,28}, "Pad left", Icon::left, 14, padAround, {17,137,98,98}},
        {keyIdPadRight, {80,172,28,28}, "Pad right", Icon::right, 14, padAround, {17,137,98,98}},
        {keyIdPadHome, {108,102,24,24}, "Pad Home", Icon::legend, 12, padAround},
        {keyIdPadX, {55,101,26,26}, "X", Icon::legend, 13, padAround},
        {keyIdPadHold, {198,72,48,11}, "Hold", Icon::legend, 5.5f, padAround},
        {keyIdPadB, {237,153,30,30}, "B", Icon::legend, 15, padAround, {185,137,98,98}},
        {keyIdPadA, {201,189,30,30}, "A", Icon::legend, 15, padAround, {185,137,98,98}},
        {keyIdPadMenu, {168,102,24,24}, "Pad Menu", Icon::legend, 12, padAround},
        {keyIdPadY, {219,101,26,26}, "Y", Icon::legend, 13, padAround},
        clieJogKey(0,-236),clieJogKey(1,-236),clieJogKey(2,-236),clieJogKey(3,-236),
    };
    static const DeviceControlProfile tg50GamepadProfile{320,232,tg50Gamepad,std::size(tg50Gamepad),{0,0,0,0},0,
                                                         {0,0,0,0},DeviceControlStyle::tg50,0.3f,1,0,0,
                                                         clieJogTab(-236,208),clieJogWidth,150,320};
    // Tapwave Zodiac: power, the analogue stick, Function and Home on the left and four silver
    // Action keys in a round recess on the right, the shoulder triggers above them and the small
    // round Bluetooth button. Action keys are named by place and send hard1-4 as bottom, right, left,
    // top. Each Action key's shape is the cluster's recess; it hits in its own quarter
    // of it (deviceClusterKeyAt). The stick entries place its well and carry its press.
    // Below: one strip under the screen, scaled to the screen's width. Around: a panel either side
    // of the screen, each 150 wide and authored 320 tall; the right panel's keys are authored
    // from x 150 and move past the screen. On a taller screen the triggers stay at the top and
    // the rest are centred.
    constexpr auto below=DeviceControlSection::below;
    constexpr auto around=DeviceControlSection::around;
    constexpr auto action=DeviceControlIcon::action;
    static const DeviceButton zodiac[] = {
        {keyIdTriggerLeft, {8,8,120,24}, "Left trigger", DeviceControlIcon::trigger, 10, below},
        {keyIdTriggerRight, {352,8,120,24}, "Right trigger", DeviceControlIcon::trigger, 10, below},
        {keyIdPower, {150,41,30,30}, "Power", DeviceControlIcon::power, 15, below},
        {keyIdStickPress, {28,50,106,106}, "Analogue stick", DeviceControlIcon::stick, 53, below},
        {keyIdHard1, {363,119,74,35}, "Bottom action button", action, 0, below, {344,48,112,112}},
        {keyIdHard2, {415,67,35,74}, "Right action button", action, 0, below, {344,48,112,112}},
        {keyIdHard3, {350,67,35,74}, "Left action button", action, 0, below, {344,48,112,112}},
        {keyIdHard4, {363,54,74,35}, "Top action button", action, 0, below, {344,48,112,112}},
        {keyIdFunction, {150,103,30,30}, "Function", DeviceControlIcon::function, 15, below},
        {keyIdHome, {150,149,30,30}, "Home", DeviceControlIcon::home, 15, below},
        {keyIdBluetooth, {228,40,24,24}, "Bluetooth", DeviceControlIcon::bluetooth, 12, below},
        {keyIdTriggerLeft, {8,8,120,24}, "Left trigger", DeviceControlIcon::trigger, 10, around},
        {keyIdPower, {94,40,30,30}, "Power", DeviceControlIcon::power, 15, around},
        {keyIdStickPress, {10,76,106,106}, "Analogue stick", DeviceControlIcon::stick, 53, around},
        {keyIdFunction, {94,204,30,30}, "Function", DeviceControlIcon::function, 15, around},
        {keyIdHome, {94,258,30,30}, "Home", DeviceControlIcon::home, 15, around},
        {keyIdTriggerRight, {172,8,120,24}, "Right trigger", DeviceControlIcon::trigger, 10, around},
        {keyIdHard1, {189,144,74,35}, "Bottom action button", action, 0, around, {170,73,112,112}},
        {keyIdHard2, {241,92,35,74}, "Right action button", action, 0, around, {170,73,112,112}},
        {keyIdHard3, {176,92,35,74}, "Left action button", action, 0, around, {170,73,112,112}},
        {keyIdHard4, {189,79,74,35}, "Top action button", action, 0, around, {170,73,112,112}},
        {keyIdBluetooth, {182,42,24,24}, "Bluetooth", DeviceControlIcon::bluetooth, 12, around},
    };
    static const DeviceControlProfile zodiacProfile{480,200,zodiac,std::size(zodiac),{0,0,0,0},0,{0,0,0,0},
                                                    DeviceControlStyle::zodiac,0.5f,1,0,0,{0,0,0,0},0,150,320};
    // Windows Mobile iPAQs. Their strips are authored 480 units wide: 2 units per pixel under a
    // 240-wide screen, 1 under the iPAQ 210's 480-wide one.
    // iPAQ 210: gloss black under the screen, a thin plain band, then a strip of four flat keys
    // (Calendar, Start, OK, Messaging) split by a chrome shield five-way, wider than tall, level
    // with the strip's top and hanging about 40% of its height below it, with a small recessed
    // select key, over the measured chin. The shield's art tapers to big rounded lower corners;
    // its hit area is the navigator rect with a 24-unit corner.
    static const DeviceButton ipaq210[] = {
        {keyIdHard1, {2,16,80,68}, "Calendar", DeviceControlIcon::calendarGrid},
        {keyIdHard2, {85,16,77,68}, "Start", DeviceControlIcon::start},
        {keyIdHard3, {318,16,77,68}, "OK", DeviceControlIcon::ok},
        {keyIdHard4, {398,16,80,68}, "Messaging", DeviceControlIcon::inbox},
        {keyIdUp, {222,20,36,34}, "Up", DeviceControlIcon::up},
        {keyIdDown, {222,102,36,31}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {168,56,38,44}, "Left", DeviceControlIcon::left},
        {keyIdRight, {274,56,38,44}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {209,55,62,42}, "Select", DeviceControlIcon::select},
    };
    static const DeviceControlProfile ipaq210Profile{480,176,ipaq210,std::size(ipaq210),{166,18,148,114},24,{209,55,62,42},
                                                     DeviceControlStyle::ipaq210,0.06f,1,6};
    // iPAQ rx1950 on a 240-wide screen: a thin band of the silver face, then four round dark keys
    // in silver rings (Calendar, Contacts, Inbox, Wireless), the outer ones higher, close round a
    // near-square mirror chrome five-way with a dark glossy centre key, over the big rounded U
    // chin and the dark underside below it. Power is on the top edge.
    static const DeviceButton rx1950[] = {
        {keyIdHard1, {6,21,64,64}, "Calendar", DeviceControlIcon::calendar},
        {keyIdHard2, {78,43,64,64}, "Contacts", DeviceControlIcon::contacts},
        {keyIdHard3, {338,43,64,64}, "Inbox", DeviceControlIcon::inbox},
        {keyIdHard4, {410,21,64,64}, "Wireless", DeviceControlIcon::wireless},
        {keyIdUp, {222,20,36,30}, "Up", DeviceControlIcon::up},
        {keyIdDown, {222,104,36,30}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {176,59,36,34}, "Left", DeviceControlIcon::left},
        {keyIdRight, {268,59,36,34}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {215,55,50,42}, "Select", DeviceControlIcon::select},
    };
    static const DeviceControlProfile rx1950Profile{480,212,rx1950,std::size(rx1950),{172,16,136,120},40,{215,55,50,42},
                                                    DeviceControlStyle::rx1950,0.5f,2,14};
    // iPAQ h4350 on a 240-wide screen. The real keyboard deck is about 1.37 times the screen's
    // width; it keeps the strip's width here, the whole base scaled down with its proportions
    // kept. A thin band of the silver face, four round keys (Calendar, Contacts, Inbox, Task
    // switcher), the outer ones higher, round a chrome five-way in a chrome band, their lower
    // halves on the navy deck, then the thumb keyboard: ten columns on a 45-unit pitch in four
    // rows 44 units apart, each row sagging 24 units in the middle. Hiding the keyboard leaves
    // the row and drops the deck.
    static const DeviceButton h4350[] = {
        {keyIdHard1, {54,26,40,40}, "Calendar", DeviceControlIcon::calendarGrid},
        {keyIdHard2, {124,32,40,40}, "Contacts", DeviceControlIcon::contacts},
        {keyIdHard3, {316,32,40,40}, "Inbox", DeviceControlIcon::inbox},
        {keyIdHard4, {386,26,40,40}, "Task switcher", DeviceControlIcon::taskSwitch},
        {keyIdUp, {228,19,24,15}, "Up", DeviceControlIcon::up},
        {keyIdDown, {228,67,24,14}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {196,38,22,24}, "Left", DeviceControlIcon::left},
        {keyIdRight, {262,38,22,24}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {220,36,40,28}, "Select", DeviceControlIcon::select},
        {h4350Key(0), {19,88,34,32}, "Q", DeviceControlIcon::legend, 0, kb},
        {h4350Key(1), {64,97,34,32}, "W", DeviceControlIcon::legend, 0, kb},
        {h4350Key(2), {109,105,34,32}, "E", DeviceControlIcon::legend, 0, kb},
        {h4350Key(3), {154,109,34,32}, "R", DeviceControlIcon::legend, 0, kb},
        {h4350Key(4), {199,112,34,32}, "T", DeviceControlIcon::legend, 0, kb},
        {h4350Key(5), {244,112,34,32}, "Y", DeviceControlIcon::legend, 0, kb},
        {h4350Key(6), {289,109,34,32}, "U", DeviceControlIcon::legend, 0, kb},
        {h4350Key(7), {334,105,34,32}, "I", DeviceControlIcon::legend, 0, kb},
        {h4350Key(8), {379,97,34,32}, "O", DeviceControlIcon::legend, 0, kb},
        {h4350Key(9), {424,88,34,32}, "P", DeviceControlIcon::legend, 0, kb},
        {h4350Key(10), {19,132,34,32}, "A", DeviceControlIcon::legend, 0, kb},
        {h4350Key(11), {64,141,34,32}, "S", DeviceControlIcon::legend, 0, kb},
        {h4350Key(12), {109,149,34,32}, "D", DeviceControlIcon::legend, 0, kb},
        {h4350Key(13), {154,153,34,32}, "F", DeviceControlIcon::legend, 0, kb},
        {h4350Key(14), {199,156,34,32}, "G", DeviceControlIcon::legend, 0, kb},
        {h4350Key(15), {244,156,34,32}, "H", DeviceControlIcon::legend, 0, kb},
        {h4350Key(16), {289,153,34,32}, "J", DeviceControlIcon::legend, 0, kb},
        {h4350Key(17), {334,149,34,32}, "K", DeviceControlIcon::legend, 0, kb},
        {h4350Key(18), {379,141,34,32}, "L", DeviceControlIcon::legend, 0, kb},
        {h4350Key(19), {424,132,34,32}, "Backspace", DeviceControlIcon::legend, 0, kb},
        {h4350Key(20), {19,176,34,32}, "Shift", DeviceControlIcon::legend, 0, kb},
        {h4350Key(21), {64,185,34,32}, "Z", DeviceControlIcon::legend, 0, kb},
        {h4350Key(22), {109,193,34,32}, "X", DeviceControlIcon::legend, 0, kb},
        {h4350Key(23), {154,197,34,32}, "C", DeviceControlIcon::legend, 0, kb},
        {h4350Key(24), {199,200,34,32}, "V", DeviceControlIcon::legend, 0, kb},
        {h4350Key(25), {244,200,34,32}, "B", DeviceControlIcon::legend, 0, kb},
        {h4350Key(26), {289,197,34,32}, "N", DeviceControlIcon::legend, 0, kb},
        {h4350Key(27), {334,193,34,32}, "M", DeviceControlIcon::legend, 0, kb},
        {h4350Key(28), {379,185,34,32}, "Exclamation mark", DeviceControlIcon::legend, 0, kb},
        {h4350Key(29), {424,176,34,32}, "OK", DeviceControlIcon::legend, 0, kb},
        {h4350Key(30), {19,220,34,32}, "Fn", DeviceControlIcon::legend, 0, kb},
        {h4350Key(31), {64,229,34,32}, "Tab", DeviceControlIcon::legend, 0, kb},
        {h4350Key(32), {109,237,34,32}, "Start", DeviceControlIcon::legend, 0, kb},
        {h4350Key(33), {154,241,34,32}, "Today", DeviceControlIcon::legend, 0, kb},
        {h4350Key(34), {199,244,82,32}, "Space", DeviceControlIcon::legend, 0, kb},
        {h4350Key(35), {289,241,34,32}, "Full stop", DeviceControlIcon::legend, 0, kb},
        {h4350Key(36), {334,237,34,32}, "Comma", DeviceControlIcon::legend, 0, kb},
        {h4350Key(37), {379,229,34,32}, "Question mark", DeviceControlIcon::legend, 0, kb},
        {h4350Key(38), {424,220,34,32}, "Apostrophe", DeviceControlIcon::legend, 0, kb},
    };
    static const DeviceControlProfile h4350Profile{480,286,h4350,std::size(h4350),{192,17,96,66},24,{220,36,40,28},
                                                   DeviceControlStyle::h4350,0.5f,2,10,198};
    // HP 360LX under its 640x240 screen, 1 unit per pixel: a thin stylised hinge join, then the
    // base with the keyboard well in five rows of nearly square light keys and dark modifiers, from
    // a straight-on photo of a real US unit. The whole strip is the keyboard: hiding it leaves
    // nothing under the screen, as the device has no soft buttons. The real base is about 1.25 times the screen's width; it keeps the
    // screen's width here, scaled down with its proportions kept, so keys are 33x28 on a 42.5 by 39
    // pitch. Legends are in hp360lxLegends, in this order.
    static const DeviceButton hp360lx[] = {
#define LX(n,x,y,w,label) {hp360lxKey(n), {x,y,w,28}, label, DeviceControlIcon::legend, 0, kb}
        LX(0,28,36,33,"Esc"), LX(1,70,36,33,"1"), LX(2,112,36,33,"2"), LX(3,155,36,33,"3"), LX(4,198,36,33,"4"),
        LX(5,240,36,33,"5"), LX(6,282,36,33,"6"), LX(7,325,36,33,"7"), LX(8,368,36,33,"8"), LX(9,410,36,33,"9"),
        LX(10,452,36,33,"0"), LX(11,495,36,33,"Minus"), LX(12,538,36,33,"Equals"), LX(13,579,36,33,"Backspace"),
        LX(14,28,75,34,"Grave"), LX(15,73,75,33,"Q"), LX(16,115,75,33,"W"), LX(17,157,75,33,"E"),
        LX(18,199,75,33,"R"), LX(19,241,75,33,"T"), LX(20,284,75,33,"Y"), LX(21,326,75,33,"U"),
        LX(22,368,75,33,"I"), LX(23,410,75,33,"O"), LX(24,452,75,33,"P"), LX(25,494,75,33,"Left bracket"),
        LX(26,536,75,33,"Right bracket"), LX(27,578,75,34,"Backslash"),
        LX(28,28,114,51,"Tab"), LX(29,88,114,33,"A"), LX(30,130,114,33,"S"), LX(31,173,114,33,"D"),
        LX(32,215,114,33,"F"), LX(33,258,114,33,"G"), LX(34,300,114,33,"H"), LX(35,342,114,33,"J"),
        LX(36,385,114,33,"K"), LX(37,427,114,33,"L"), LX(38,470,114,33,"Semicolon"), LX(39,512,114,33,"Apostrophe"),
        LX(40,554,114,58,"Enter"),
        LX(41,28,153,70,"Shift"), LX(42,108,153,33,"Z"), LX(43,151,153,33,"X"), LX(44,193,153,33,"C"),
        LX(45,236,153,33,"V"), LX(46,278,153,33,"B"), LX(47,321,153,33,"N"), LX(48,364,153,33,"M"),
        LX(49,406,153,33,"Comma"), LX(50,449,153,33,"Full stop"), LX(51,491,153,33,"Slash"), LX(52,533,153,33,"Up"),
        LX(53,576,153,36,"Caps"),
        LX(54,28,192,45,"Ctrl"), LX(55,82,192,34,"Windows"), LX(56,124,192,45,"Alt"), LX(57,180,192,33,"Backlight"),
        LX(58,222,192,174,"Space and on"), LX(59,407,192,33,"Fn"), LX(60,450,192,33,"Del"), LX(61,493,192,33,"Left"),
        LX(62,536,192,33,"Down"), LX(63,579,192,33,"Right"),
#undef LX
    };
    static const DeviceControlProfile hp360lxProfile{640,266,hp360lx,std::size(hp360lx),{0,0,0,0},0,{0,0,0,0},
                                                     DeviceControlStyle::hp360lx,0.22f,1,0,266};
    // Palm Z22: white Calendar and Contacts keys are the ends of one long capsule with the oval
    // five-way ring over its middle; the power key and its green light sit at the left edge.
    // Measured at 293 units per LCD width.
    static const DeviceButton palmZ22[] = {
        {keyIdPower, {2,4,16,22}, "Power", DeviceControlIcon::power, 8},
        {keyIdHard1, {3,28,91,76}, "Calendar", DeviceControlIcon::calendar, 38},
        {keyIdHard2, {226,28,91,76}, "Contacts", DeviceControlIcon::contacts, 38},
        {keyIdUp, {148,16,24,13}, "Up", DeviceControlIcon::up},
        {keyIdDown, {148,102,24,12}, "Down", DeviceControlIcon::down},
        {keyIdLeft, {97,56,18,18}, "Left", DeviceControlIcon::left},
        {keyIdRight, {205,56,18,18}, "Right", DeviceControlIcon::right},
        {keyIdSelect, {116,34,88,62}, "Select", DeviceControlIcon::select},
    };
    static const DeviceControlProfile palmZ22Profile{320,138,palmZ22,std::size(palmZ22),{94,13,132,105},48,{116,34,88,62},
                                                     DeviceControlStyle::palmZ22,0.5f,2};
    // CLIE PEG-T415, and the T6xxC, under their 320-wide screen, 1 unit per pixel: a brushed plate with the keys' icons
    // printed on it over four wide, flat metal bars edge to edge (Date Book, Address, To Do, Memo Pad) either side of a
    // narrow rocker, and the body's thin edge below it. The Jog Dial and Back are on the left side, beside the top half
    // of the LCD, as on the TG50. Power is on the body below, left out with the chin. The T415's silkscreen is 128 rows
    // to the others' 120, so its side tab's top is 8 rows higher.
    static const auto clieBarKeys=[](int top) {
        return std::vector<DeviceButton>{
            {keyIdHard1, {4,31,66,24}, "Date Book", DeviceControlIcon::clieDate, 3},
            {keyIdHard2, {72,31,66,24}, "Address", DeviceControlIcon::cliePhone, 3},
            {keyIdHard3, {182,31,66,24}, "To Do", DeviceControlIcon::clieTasks, 3},
            {keyIdHard4, {250,31,66,24}, "Memo Pad", DeviceControlIcon::clieMemo, 3},
            {keyIdUp, {143,31,34,12}, "Up", DeviceControlIcon::up, 3, DeviceControlSection::main, {143,31,34,24}},
            {keyIdDown, {143,43,34,12}, "Down", DeviceControlIcon::down, 3, DeviceControlSection::main, {143,31,34,24}},
            clieJogKey(0,top),clieJogKey(1,top),clieJogKey(2,top),clieJogKey(3,top),
        };
    };
    static const auto t415=clieBarKeys(-424),t615c=clieBarKeys(-416);
    static const DeviceControlProfile t415Profile{320,86,t415.data(),t415.size(),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::t415,0.5f,1,0,0,clieJogTab(-424,208),clieJogWidth,0,0,128};
    static const DeviceControlProfile t615cProfile{320,86,t615c.data(),t615c.size(),{0,0,0,0},0,{0,0,0,0},
                                                   DeviceControlStyle::t615c,0.5f,1,0,0,clieJogTab(-416,208),clieJogWidth,0,0,120};
    // CLIE PEG-N710C under its 320-wide screen, 1 unit per pixel, the black surround spanning the
    // strip: right under the silkscreen a chrome face with four oval keys (Date Book, Address, To Do, Memo
    // Pad) in dark rings either side of a wide hourglass rocker split across its waist, and a
    // thin silver edge below. The Jog Dial and Back are on the left side, below the headphone and remote
    // jack and above the Hold slide. Power is below the keys, left out with the chin.
    static const DeviceButton n710c[] = {
        {keyIdHard1, {14,33,46,30}, "Date Book", DeviceControlIcon::clieDate, 15},
        {keyIdHard2, {76,33,46,30}, "Address", DeviceControlIcon::cliePhone, 15},
        {keyIdHard3, {198,33,46,30}, "To Do", DeviceControlIcon::clieTasks, 15},
        {keyIdHard4, {260,33,46,30}, "Memo Pad", DeviceControlIcon::clieMemo, 15},
        {keyIdUp, {132,19,56,29}, "Up", DeviceControlIcon::up, 6, DeviceControlSection::main, {132,19,56,58}},
        {keyIdDown, {132,48,56,29}, "Down", DeviceControlIcon::down, 6, DeviceControlSection::main, {132,19,56,58}},
        clieJogKey(0,-440),clieJogKey(1,-440),clieJogKey(2,-440),clieJogKey(3,-440),
        {keyIdHold, {-34,-440+clieJogExtraY,30,26}, "Hold", DeviceControlIcon::legend, 6, DeviceControlSection::sideTab},
    };
    static const DeviceControlProfile n710cProfile{320,108,n710c,std::size(n710c),{0,0,0,0},0,{0,0,0,0},
                                                   DeviceControlStyle::n710c,0.5f,1,0,0,clieJogTab(-440,208),clieJogWidth,0,0,144};
    // CLIE PEG-S300, S320 and S360 on a 160-wide screen, 2 units per pixel, measured from the S320's
    // front at about 0.5 units a photo pixel so the whole body width shows: under the silkscreen a
    // raised plate, then four oval keys in dark rings (Date Book, Address, To Do, Memo Pad) in a
    // band with rounded ends, either side of an hourglass rocker split across its waist (a tall
    // pill on the S300). The Jog Dial sits beside the upper LCD as on the T415. These models have
    // no Back key, so the tab holds only the jog keys.
    static const DeviceButton clieS3xx[] = {
        {keyIdHard1, {37,32,42,30}, "Date Book", DeviceControlIcon::clieDate, 15},
        {keyIdHard2, {91,32,42,30}, "Address", DeviceControlIcon::cliePhone, 15},
        {keyIdHard3, {187,32,42,30}, "To Do", DeviceControlIcon::clieTasks, 15},
        {keyIdHard4, {241,32,42,30}, "Memo Pad", DeviceControlIcon::clieMemo, 15},
        {keyIdUp, {138,28,44,25}, "Up", DeviceControlIcon::up, 8, DeviceControlSection::main, {138,28,44,50}},
        {keyIdDown, {138,53,44,25}, "Down", DeviceControlIcon::down, 8, DeviceControlSection::main, {138,28,44,50}},
        clieJogKey(0,-448),clieJogKey(1,-448),clieJogKey(2,-448),
    };
    // N600C and N610C under the 320-wide screen, 1 unit per pixel, from the N610C's front: a chrome
    // band under the silkscreen holds the S320's oval keys and an hourglass rocker. The navy glass
    // band with the logo between them is left out. Power is below the band, left out with the chin.
    static const DeviceButton clieN6xx[] = {
        {keyIdHard1, {34,21,42,30}, "Date Book", DeviceControlIcon::clieDate, 15},
        {keyIdHard2, {88,21,42,30}, "Address", DeviceControlIcon::cliePhone, 15},
        {keyIdHard3, {190,21,42,30}, "To Do", DeviceControlIcon::clieTasks, 15},
        {keyIdHard4, {244,21,42,30}, "Memo Pad", DeviceControlIcon::clieMemo, 15},
        {keyIdUp, {137,12,46,26}, "Up", DeviceControlIcon::up, 6, DeviceControlSection::main, {137,12,46,52}},
        {keyIdDown, {137,38,46,26}, "Down", DeviceControlIcon::down, 6, DeviceControlSection::main, {137,12,46,52}},
        clieJogKey(0,-424),clieJogKey(1,-424),clieJogKey(2,-424),clieJogKey(3,-424),
    };
    static const DeviceControlProfile s300Profile{320,112,clieS3xx,std::size(clieS3xx),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::clieS300,0.5f,2,0,0,clieJogTab(-448,208),clieJogWidth,0,0,152};
    static const DeviceControlProfile s320Profile{320,112,clieS3xx,std::size(clieS3xx),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::clieS320,0.5f,2,0,0,clieJogTab(-448,208),clieJogWidth,0,0,152};
    static const DeviceControlProfile s360Profile{320,112,clieS3xx,std::size(clieS3xx),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::clieS360,0.5f,2,0,0,clieJogTab(-448,208),clieJogWidth,0,0,152};
    static const DeviceControlProfile n610cProfile{320,80,clieN6xx,std::size(clieN6xx),{0,0,0,0},0,{0,0,0,0},
                                                   DeviceControlStyle::n610c,0.5f,1,0,0,clieJogTab(-424,208),clieJogWidth,0,0,128};
    // CLIE PEG-T600C and T625C: the T615C's bar, the T600C in dark navy and the T625C a cooler silver.
    static const DeviceControlProfile t600cProfile=[] {auto p=t615cProfile;p.style=DeviceControlStyle::t600c;return p;}();
    static const DeviceControlProfile t625cProfile=[] {auto p=t615cProfile;p.style=DeviceControlStyle::t625c;return p;}();
    // CLIE PEG-SJ22 under its 320-wide screen, 1 unit per pixel, measured from a straight-on photo: the
    // black face carries on under the silkscreen, then a row of four flat silver keys with their icons
    // printed on them (Date Book, Address, To Do, Memo Pad) in two pairs either side of a square
    // rocker split across its middle, then the silver lip. The Jog Dial and Back sit beside the
    // upper LCD.
    static const DeviceButton sj22[] = {
        {keyIdHard1, {12,38,52,26}, "Date Book", DeviceControlIcon::clieDate, 6},
        {keyIdHard2, {68,38,54,26}, "Address", DeviceControlIcon::cliePhone, 6},
        {keyIdHard3, {198,38,54,26}, "To Do", DeviceControlIcon::clieTasks, 6},
        {keyIdHard4, {256,38,52,26}, "Memo Pad", DeviceControlIcon::clieMemo, 6},
        {keyIdUp, {138,37,44,17}, "Up", DeviceControlIcon::up, 6, DeviceControlSection::main, {138,37,44,34}},
        {keyIdDown, {138,54,44,17}, "Down", DeviceControlIcon::down, 6, DeviceControlSection::main, {138,37,44,34}},
        clieJogKey(0,-416),clieJogKey(1,-416),clieJogKey(2,-416),clieJogKey(3,-416),
    };
    static const DeviceControlProfile sj22Profile{320,92,sj22,std::size(sj22),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::sj22,0.5f,1,0,0,clieJogTab(-416,208),clieJogWidth,0,0,120};
    // CLIE PEG-SL10 under its 320-wide screen, 1 unit per pixel, measured from a straight-on photo
    // with the key row drawn at 0.92 of the LCD's scale so it fits the strip: the black face carries on
    // under the silkscreen, then two pill troughs each holding a pair of black keys (Date Book and
    // Address, To Do and Memo Pad) either side of a rounded square rocker in its own trough, then the
    // silver lip. The Jog Dial and Back sit beside the upper LCD.
    static const DeviceButton sl10[] = {
        {keyIdHard1, {9,38,50,30}, "Date Book", DeviceControlIcon::clieDate, 8},
        {keyIdHard2, {61,38,50,30}, "Address", DeviceControlIcon::cliePhone, 8},
        {keyIdHard3, {209,38,50,30}, "To Do", DeviceControlIcon::clieTasks, 8},
        {keyIdHard4, {261,38,50,30}, "Memo Pad", DeviceControlIcon::clieMemo, 8},
        {keyIdUp, {134,38,52,16}, "Up", DeviceControlIcon::up, 8, DeviceControlSection::main, {134,38,52,32}},
        {keyIdDown, {134,54,52,16}, "Down", DeviceControlIcon::down, 8, DeviceControlSection::main, {134,38,52,32}},
        clieJogKey(0,-424),clieJogKey(1,-424),clieJogKey(2,-424),clieJogKey(3,-424),
    };
    static const DeviceControlProfile sl10Profile{320,92,sl10,std::size(sl10),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::sl10,0.5f,1,0,0,clieJogTab(-424,208),clieJogWidth,0,0,128};
    // CLIE PEG-NX70V, the base of the swivel clamshell under its 320x480 screen, 1 unit per pixel:
    // a panel with round Date Book and Memo Pad keys either side of a round rocker split across its
    // middle and Address and To Do below between them, then the thumb keyboard of round keys in
    // five rows in its well, and a thin edge below it (the real base runs on another 230 units
    // under the lid; that's left out). The Jog Dial and Back are on the base's left side, so with
    // the keyboard shown the side tab sits left of the base and the LCD has nothing beside it; with
    // the keyboard hidden it goes beside the LCD's lower half.
    static const DeviceButton nx70v[] = {
        {keyIdHard1, {64,26,34,34}, "Date Book", DeviceControlIcon::calendar, 17},
        {keyIdUp, {141,22,38,21}, "Up", DeviceControlIcon::up, 19, DeviceControlSection::main, {141,22,38,42}},
        {keyIdDown, {141,43,38,21}, "Down", DeviceControlIcon::down, 19, DeviceControlSection::main, {141,22,38,42}},
        {keyIdHard4, {222,26,34,34}, "Memo Pad", DeviceControlIcon::memo, 17},
        {keyIdHard2, {101,68,34,34}, "Address", DeviceControlIcon::phone, 17},
        {keyIdHard3, {185,68,34,34}, "To Do", DeviceControlIcon::tasks, 17},
        // Round keys 23 across in rows about 40 apart with the symbols printed under them: ten on a
        // 28.7 pitch on top, the rows below on about 30 and starting a third of a key further right,
        // as measured off the photos. Legends are in nx70vLegends.
        {nx70vKey(0), {22,126,23,23}, "Q", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(1), {51,126,23,23}, "W", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(2), {79,126,23,23}, "E", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(3), {108,126,23,23}, "R", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(4), {137,126,23,23}, "T", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(5), {165,126,23,23}, "Y", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(6), {194,126,23,23}, "U", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(7), {223,126,23,23}, "I", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(8), {251,126,23,23}, "O", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(9), {280,126,23,23}, "P", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(10), {31,166,23,23}, "A", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(11), {61,166,23,23}, "S", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(12), {91,166,23,23}, "D", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(13), {120,166,23,23}, "F", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(14), {150,166,23,23}, "G", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(15), {180,166,23,23}, "H", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(16), {210,166,23,23}, "J", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(17), {239,166,23,23}, "K", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(18), {269,166,23,23}, "L", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(19), {30,205,23,23}, "Tab", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(20), {60,205,23,23}, "Z", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(21), {90,205,23,23}, "X", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(22), {120,205,23,23}, "C", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(23), {150,205,23,23}, "V", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(24), {180,205,23,23}, "B", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(25), {210,205,23,23}, "N", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(26), {240,205,23,23}, "M", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(27), {270,205,23,23}, "Backspace", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(28), {27,245,23,23}, "Ctrl", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(29), {57,245,23,23}, "Fn", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(30), {87,245,23,23}, "Alt", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(31), {118,245,23,23}, "Comma", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(32), {148,245,23,23}, "Full stop", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(33), {179,245,23,23}, "Semicolon", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(34), {209,245,23,23}, "Page up", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(35), {241,245,53,23}, "Enter", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(36), {24,287,53,23}, "Shift", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(37), {101,287,54,23}, "Space", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(38), {178,287,23,23}, "Left", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(39), {209,287,23,23}, "Page down", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(40), {239,287,23,23}, "Right", DeviceControlIcon::legend, 11.5f, kb},
        {nx70vKey(41), {270,287,23,23}, "Caps lock", DeviceControlIcon::legend, 11.5f, kb},
        clieJogKey(0,-456),clieJogKey(1,-456),clieJogKey(2,-456),clieJogKey(3,-456),
    };
    static const DeviceControlProfile nx70vProfile{320,330,nx70v,std::size(nx70v),{0,0,0,0},0,{0,0,0,0},
                                                   DeviceControlStyle::nx70v,0.5f,1,0,214,clieJogTab(-456,208),clieJogWidth,
                                                   0,0,0,0,true};
    // CLIE PEG-UX50 and UX40: the pearl keyboard deck at real proportions measured off a photo
    // from above, scaled to the screen's width. The 50 round keys in five rows, then the front
    // edge's Jog Dial (a wheel rolled up and down, pressed in), BACK, Web, CLIE Mail and Date Book.
    // Capture/REC is on the hinge on the real one and goes in the app's top bar.
    static const DeviceButton ux50[] = {
        {keyIdJogUp, {128,412,69,15}, "Jog up", DeviceControlIcon::up, 2},
        {keyIdJogPress, {128,427,69,16}, "Jog press", DeviceControlIcon::select, 2, DeviceControlSection::main, {128,412,69,46}},
        {keyIdJogDown, {128,443,69,15}, "Jog down", DeviceControlIcon::down, 2},
        {keyIdBack, {235,420,53,33}, "Back", DeviceControlIcon::back, 6},
        {keyIdHard1, {314,420,74,33}, "Web", DeviceControlIcon::web, 6},
        {keyIdHard2, {403,420,74,33}, "CLIE Mail", DeviceControlIcon::inbox, 6},
        {keyIdHard3, {491,420,74,33}, "Date Book", DeviceControlIcon::calendar, 6},
        {uxKey(0), {28,14,44,40}, "1", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(1), {82,14,44,40}, "2", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(2), {139,14,44,40}, "3", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(3), {195,14,44,40}, "4", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(4), {251,14,44,40}, "5", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(5), {307,14,44,40}, "6", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(6), {363,14,44,40}, "7", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(7), {422,14,44,40}, "8", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(8), {480,14,44,40}, "9", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(9), {537,14,44,40}, "0", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(10), {596,14,50,40}, "Backspace", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(11), {31,89,48,42}, "Q", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(12), {90,89,48,42}, "W", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(13), {150,89,48,42}, "E", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(14), {212,89,48,42}, "R", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(15), {273,89,48,42}, "T", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(16), {336,89,48,42}, "Y", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(17), {399,89,48,42}, "U", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(18), {460,89,48,42}, "I", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(19), {525,89,48,42}, "O", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(20), {589,89,48,42}, "P", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(21), {14,162,48,42}, "@", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(22), {74,162,48,42}, "A", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(23), {133,162,48,42}, "S", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(24), {196,162,48,42}, "D", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(25), {257,162,48,42}, "F", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(26), {319,162,48,42}, "G", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(27), {382,162,48,42}, "H", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(28), {445,162,48,42}, "J", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(29), {509,162,48,42}, "K", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(30), {572,162,48,42}, "L", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(31), {25,237,54,42}, "Shift", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(32), {102,237,48,42}, "Z", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(33), {163,237,48,42}, "X", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(34), {224,237,48,42}, "C", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(35), {288,237,48,42}, "V", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(36), {350,237,48,42}, "B", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(37), {412,237,48,42}, "N", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(38), {475,237,48,42}, "M", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(39), {537,237,48,42}, "Page up", DeviceControlIcon::legend, 21.0f, kb},
        {uxKey(40), {600,227,52,62}, "Enter", DeviceControlIcon::legend, 26.0f, kb},
        {uxKey(41), {25,313,46,40}, "Ctrl", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(42), {87,313,46,40}, "Tab", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(43), {153,313,46,40}, "Blue shift", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(44), {222,313,118,40}, "Space", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(45), {357,313,46,40}, "Comma", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(46), {419,313,46,40}, "Full stop", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(47), {481,313,46,40}, "Left", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(48), {538,313,46,40}, "Page down", DeviceControlIcon::legend, 20.0f, kb},
        {uxKey(49), {596,313,46,40}, "Right", DeviceControlIcon::legend, 20.0f, kb},
    };
    static const DeviceControlProfile ux50Profile{666,466,ux50,std::size(ux50),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::ux50,0.3f,1,0,384,{0,0,0,0},0,
                                                  0,0,0,0,false,0};
    // The UX40 has the same front; it differs at the hinge (no camera), which isn't drawn.
    static const DeviceControlProfile ux40Profile{666,466,ux50,std::size(ux50),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::ux40,0.3f,1,0,384,{0,0,0,0},0,
                                                  0,0,0,0,false,0};
    // CLIE PEG-TH55 (1 unit a pixel of the 320x480 screen): a gunmetal face under the LCD with the
    // keys' marks printed on it, and along the body's black lower edge four thin flat keys joined end
    // to end: Date Book, CLIE Memo, Data (データ活用) and CLIE Organizer. The Jog Dial, BACK and the
    // left and right keys are on the back: the jog and BACK are the shared side tab beside the
    // screen's upper half, left and right aren't in the bar.
    static const DeviceButton th55[] = {
        {keyIdHard1, {28,30,65,19}, "Date Book", DeviceControlIcon::calendar, 2},
        {keyIdHard2, {94,30,65,19}, "CLIE Memo", DeviceControlIcon::notes, 2},
        {keyIdHard3, {160,30,65,19}, "データ活用", DeviceControlIcon::tasks, 2},
        {keyIdHard4, {226,30,65,19}, "CLIE Organizer", DeviceControlIcon::memo, 2},
        clieJogKey(0,-456),clieJogKey(1,-456),clieJogKey(2,-456),clieJogKey(3,-456),
    };
    static const DeviceControlProfile th55Profile{320,54,th55,std::size(th55),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::th55,0.3f,1,0,0,clieJogTab(-456,208),clieJogWidth};
    // CLIE PEG-VZ90: the silver panel under the OLED at real proportions measured off Sony's
    // front view, scaled to the screen's width: Movie, Music, a small BACK, the disc jog, a small
    // Data key (データ活用), Photo and CLIE Organizer, each mark printed over its key. The disc
    // turns (deviceDialSteps); its halves are jog up and down round the hub, jog press.
    static const DeviceButton vz90[] = {
        {keyIdHard1, {21,75,71,25}, "Movie", DeviceControlIcon::media, 12.5f},
        {keyIdHard2, {113,75,71,25}, "Music", DeviceControlIcon::music, 12.5f},
        {keyIdBack, {203,78,37,20}, "Back", DeviceControlIcon::back, 10},
        {keyIdJogPress, {292,68,40,40}, "Jog press", DeviceControlIcon::select, 20},
        {keyIdJogUp, {246,22,132,66}, "Jog up", DeviceControlIcon::up, 66, DeviceControlSection::main, {246,22,132,132}},
        {keyIdJogDown, {246,88,132,66}, "Jog down", DeviceControlIcon::down, 66, DeviceControlSection::main, {246,22,132,132}},
        {keyIdHard3, {384,78,37,20}, "データ活用", DeviceControlIcon::tasks, 10},
        {keyIdHard4, {440,75,71,25}, "Photo", DeviceControlIcon::media, 12.5f},
        {keyIdHome, {532,75,71,25}, "CLIE Organizer", DeviceControlIcon::memo, 12.5f},
    };
    static const DeviceControlProfile vz90Profile{624,166,vz90,std::size(vz90),{0,0,0,0},0,{0,0,0,0},
                                                  DeviceControlStyle::vz90,0.5f,1};
    static const DeviceControlProfile empty{0,0,nullptr,0,{0,0,0,0},0,{0,0,0,0}};
    static const auto naplesButtons = [] {
        auto keys=t615c;
        keys.push_back({keyIdHold,{-34,-242,30,24},"Hold",DeviceControlIcon::wireless,7,DeviceControlSection::sideTab});
        return keys;
    }();
    static const auto t650cProfile = [] {
        auto p = t615cProfile;
        p.buttons = naplesButtons.data();
        p.count = naplesButtons.size();
        p.style = DeviceControlStyle::t650c;
        return p;
    }();
    static const auto t675cProfile = [] {
        auto p = t650cProfile;
        p.style = DeviceControlStyle::t675c;
        return p;
    }();
    switch(art) {
        case DeviceArt::tx: return palmOneLayout(DeviceControlStyle::tx)->profile;
        case DeviceArt::e2: return palmOneLayout(DeviceControlStyle::e2)->profile;
        case DeviceArt::zire72: return palmOneLayout(DeviceControlStyle::zire72)->profile;
        case DeviceArt::m515: return palmLayout(DeviceControlStyle::m515)->profile;
        case DeviceArt::iiix: return palmLayout(DeviceControlStyle::iiix)->profile;
        case DeviceArt::m125: return palmLayout(DeviceControlStyle::m125)->profile;
        case DeviceArt::iiie: return palmLayout(DeviceControlStyle::iiie)->profile;
        case DeviceArt::iiixe: return palmLayout(DeviceControlStyle::iiixe)->profile;
        case DeviceArt::iii: return palmLayout(DeviceControlStyle::iii)->profile;
        case DeviceArt::m100: return palmLayout(DeviceControlStyle::m100)->profile;
        case DeviceArt::m105: return palmLayout(DeviceControlStyle::m105)->profile;
        case DeviceArt::v: return palmLayout(DeviceControlStyle::v)->profile;
        case DeviceArt::vx: return palmLayout(DeviceControlStyle::vx)->profile;
        case DeviceArt::m500: return palmLayout(DeviceControlStyle::m500)->profile;
        case DeviceArt::c500: return palmLayout(DeviceControlStyle::c500)->profile;
        case DeviceArt::m505: return palmLayout(DeviceControlStyle::m505)->profile;
        case DeviceArt::m520: return palmLayout(DeviceControlStyle::m520)->profile;
        case DeviceArt::m130: return palmLayout(DeviceControlStyle::m130)->profile;
        case DeviceArt::iiic: return palmLayout(DeviceControlStyle::iiic)->profile;
        case DeviceArt::tg50: return gamepad ? tg50GamepadProfile : tg50Profile;
        case DeviceArt::t415: return t415Profile;
        case DeviceArt::treo650: return treoControls(art);
        case DeviceArt::treo650Sprint: return treoControls(art);
        case DeviceArt::zire31: return palmOneLayout(DeviceControlStyle::zire31)->profile;
        case DeviceArt::palmZ22: return palmZ22Profile;
        case DeviceArt::pilotProfessional: return palmLayout(DeviceControlStyle::pilot)->profile;
        case DeviceArt::pilotPersonal: return palmLayout(DeviceControlStyle::pilotPersonal)->profile;
        case DeviceArt::pilot1000:
        case DeviceArt::pilot5000: return palmLayout(DeviceControlStyle::pilotEarly)->profile;
        case DeviceArt::t615c: return t615cProfile;
        case DeviceArt::n710c: return n710cProfile;
        case DeviceArt::nx70v: return nx70vProfile;
        case DeviceArt::handera330: return palmOsLayout(DeviceControlStyle::handera330)->profile;
        case DeviceArt::legendP168: return palmOsLayout(DeviceControlStyle::legendP168)->profile;
        case DeviceArt::nr70: return clieTracedLayout(DeviceControlStyle::nr70).profile;
        case DeviceArt::nr70v: return clieTracedLayout(DeviceControlStyle::nr70v).profile;
        case DeviceArt::nr70Tablet: return clieTracedLayout(DeviceControlStyle::nr70Tablet).profile;
        case DeviceArt::nr70vTablet: return clieTracedLayout(DeviceControlStyle::nr70vTablet).profile;
        case DeviceArt::tungstenW: return palmOsLayout(DeviceControlStyle::tungstenW)->profile;
        case DeviceArt::t650c: return t650cProfile;
        case DeviceArt::t675c: return t675cProfile;
        case DeviceArt::sj33: return clieTracedLayout(DeviceControlStyle::sj33).profile;
        case DeviceArt::ux50: return ux50Profile;
        case DeviceArt::ux40: return ux40Profile;
        case DeviceArt::th55: return th55Profile;
        case DeviceArt::vz90: return vz90Profile;
        case DeviceArt::visor:
        case DeviceArt::visorSolo: return visorControls(VisorColour::graphite);
        case DeviceArt::visorDeluxe: return visorControls(visorDeluxeDefaultColour);
        case DeviceArt::visorPlatinum: return visorControls(VisorColour::platinum);
        case DeviceArt::visorPrism: return visorControls(VisorColour::prism);
        case DeviceArt::visorNeo: return visorControls(visorNeoDefaultColour);
        case DeviceArt::visorPro: return visorControls(VisorColour::pro);
        case DeviceArt::visorEdge: return visorEdgeControls(visorEdgeDefaultColour);
        case DeviceArt::treo90: return treoControls(TreoModel::treo90);
        case DeviceArt::treo180: return treoControls(TreoModel::treo180);
        case DeviceArt::treo180g: return treoControls(TreoModel::treo180g);
        case DeviceArt::treo270: return treoControls(TreoModel::treo270);
        case DeviceArt::treo300: return treoControls(TreoModel::treo300);
        case DeviceArt::tungstenT: return tungstenTControls(false);
        case DeviceArt::tungstenT2: return tungstenTControls(true);
        case DeviceArt::hpIpaqRx5915: return rx5915Controls();
        // The X50v is the X51v's case, LCD and keys. Only the name on the glass differs, which isn't drawn.
        case DeviceArt::aximX50v:
        case DeviceArt::aximX51v: return aximX51vControls();
        case DeviceArt::aximX50:
        case DeviceArt::aximX51: return aximX50Controls();
        case DeviceArt::ipaqH3600: return pocketPcLayout(DeviceControlStyle::ipaqH3600)->profile;
        case DeviceArt::ipaqH3700: return pocketPcLayout(DeviceControlStyle::ipaqH3700)->profile;
        case DeviceArt::ipaqH3800: return pocketPcLayout(DeviceControlStyle::ipaqH3800)->profile;
        case DeviceArt::a300: return zaurusFrontLayout(DeviceControlStyle::a300)->profile;
        case DeviceArt::jornada545: return pocketPcLayout(DeviceControlStyle::jornada545)->profile;
        case DeviceArt::jornada548: return pocketPcLayout(DeviceControlStyle::jornada548)->profile;
        case DeviceArt::collie: return zaurusFrontLayout(DeviceControlStyle::collie)->profile;
        case DeviceArt::zaurusB500: return zaurusFrontLayout(DeviceControlStyle::zaurusB500)->profile;
        case DeviceArt::zaurus5600: return zaurusFrontLayout(DeviceControlStyle::zaurus5600)->profile;
        case DeviceArt::blackberry950: return messengerLayout(DeviceControlStyle::blackberry950)->profile;
        case DeviceArt::blackberry957: return messengerLayout(DeviceControlStyle::blackberry957)->profile;
        case DeviceArt::hiptop1: return messengerLayout(DeviceControlStyle::hiptop1)->profile;
        case DeviceArt::hiptop1Closed: return messengerLayout(DeviceControlStyle::hiptop1Closed)->profile;
        case DeviceArt::hiptop2: return messengerLayout(DeviceControlStyle::hiptop2)->profile;
        case DeviceArt::hiptop2Closed: return messengerLayout(DeviceControlStyle::hiptop2Closed)->profile;
        case DeviceArt::jornada720: return jornada720Controls(DeviceControlStyle::jornada720);
        case DeviceArt::jornada728: return jornada720Controls(DeviceControlStyle::jornada728);
        case DeviceArt::jornada820: return jornada820Controls();
        case DeviceArt::tosa: return zaurusFrontLayout(DeviceControlStyle::tosa)->profile;
        case DeviceArt::mobilePro900: return mobilePro900Controls();
        case DeviceArt::mobilePro790: return mobilePro900Controls(DeviceControlStyle::mobilePro790);
        case DeviceArt::mobilePro700: return mobilePro900Controls(DeviceControlStyle::mobilePro700);
        case DeviceArt::mobilePro750c: return mobilePro900Controls(DeviceControlStyle::mobilePro750);
        case DeviceArt::mobilePro880: return mobilePro880Controls();
        case DeviceArt::casioE55: return pocketPcLayout(DeviceControlStyle::casioE55)->profile;
        case DeviceArt::casioEm500: return pocketPcLayout(DeviceControlStyle::casioEm500)->profile;
        case DeviceArt::casioE700: return pocketPcLayout(DeviceControlStyle::casioE700)->profile;
        case DeviceArt::casioBe300: return casioBe300Controls();
        // The X3, X3i and X30 have the same front. On the ones without Wi-Fi the right edge key opens Media Player,
        // an X30 without it uses aximX3.
        case DeviceArt::aximX3: return pocketPcLayout(DeviceControlStyle::aximX3)->profile;
        case DeviceArt::aximX3i:
        case DeviceArt::aximX30: return pocketPcLayout(DeviceControlStyle::aximX3i)->profile;
        case DeviceArt::aximX5: return pocketPcLayout(DeviceControlStyle::aximX5)->profile;
        case DeviceArt::philipsNino: return pocketPcLayout(DeviceControlStyle::philipsNino)->profile;
        case DeviceArt::newtonOmp: return newtonSilkControls(DeviceControlStyle::newtonOmp);
        case DeviceArt::sharpPi7000: return newtonSilkControls(DeviceControlStyle::newtonPi7000);
        case DeviceArt::siemensNotePhone: return newtonSilkControls(DeviceControlStyle::newtonNotePhone);
        case DeviceArt::newtonMp110:
        case DeviceArt::newtonMp120:
        case DeviceArt::newtonMp130: return newtonSilkControls(DeviceControlStyle::newtonLindy);
        case DeviceArt::motorolaMarco: return newtonSilkControls(DeviceControlStyle::newtonMarco);
        case DeviceArt::emate300: return emate300Controls();
        case DeviceArt::newtonMp2x00: return newtonMp2x00Controls();
        case DeviceArt::magicLink: return magicLinkControls();
        case DeviceArt::envoy: return envoyControls();
        case DeviceArt::p900: return p900Controls(DeviceControlStyle::p900);
        case DeviceArt::p800: return p900Controls(DeviceControlStyle::p800);
        case DeviceArt::p910: return p900Controls(DeviceControlStyle::p910);
        case DeviceArt::p910Open: return p910OpenControls();
        case DeviceArt::nokia6600: return s60Layout(DeviceControlStyle::nokia6600).profile;
        case DeviceArt::nokia7610: return s60Layout(DeviceControlStyle::nokia7610).profile;
        case DeviceArt::nokia3650: return s60Layout(DeviceControlStyle::nokia3650).profile;
        case DeviceArt::nokia7650: return s60Layout(DeviceControlStyle::nokia7650).profile;
        case DeviceArt::nokia6630: return s60Layout(DeviceControlStyle::nokia6630).profile;
        case DeviceArt::nokia6680: return s60Layout(DeviceControlStyle::nokia6680).profile;
        case DeviceArt::nokiaN70: return s60Layout(DeviceControlStyle::nokiaN70).profile;
        case DeviceArt::nokiaN72: return s60Layout(DeviceControlStyle::nokiaN72).profile;
        case DeviceArt::nokiaN90: return s60Layout(DeviceControlStyle::nokiaN90).profile;
        case DeviceArt::nokiaE61: return s60Layout(DeviceControlStyle::nokiaE61).profile;
        case DeviceArt::nokiaN90Closed: return deviceControls(DeviceArt::none,false);
        case DeviceArt::nokiaN93: return s60Layout(DeviceControlStyle::nokiaN93).profile;
        case DeviceArt::nokiaN93Twist: return s60Layout(DeviceControlStyle::nokiaN93Twist).profile;
        case DeviceArt::nokiaN95: return s60Layout(DeviceControlStyle::nokiaN95).profile;
        case DeviceArt::nokiaN95Black: return s60Layout(DeviceControlStyle::nokiaN95Black).profile;
        case DeviceArt::nokiaN95Media: return s60Layout(DeviceControlStyle::nokiaN95Media).profile;
        case DeviceArt::nokiaN95BlackMedia: return s60Layout(DeviceControlStyle::nokiaN95BlackMedia).profile;
        case DeviceArt::nokiaN93Closed: return deviceControls(DeviceArt::none,false);
        case DeviceArt::ngage: return ngageControls(DeviceControlStyle::ngage);
        case DeviceArt::ngageQd: return ngageControls(DeviceControlStyle::ngageQd);
        case DeviceArt::nokia9210: return nokia9210Controls(false);
        case DeviceArt::nokia9210Closed: return nokia9210Controls(true);
        case DeviceArt::nokia9110: return nokia9110Controls(false);
        case DeviceArt::nokia9110Closed: return nokia9110Controls(true);
        case DeviceArt::nokia9000: return nokia9000Controls(false);
        case DeviceArt::nokia9000Closed: return nokia9000Controls(true);
        case DeviceArt::nokia9300: return nokia9300Controls(DeviceControlStyle::nokia9300);
        case DeviceArt::nokia9300i: return nokia9300Controls(DeviceControlStyle::nokia9300i);
        case DeviceArt::nokia9300Closed: return nokiaCoverLayout(DeviceControlStyle::nokia9300Closed)->profile;
        case DeviceArt::nokia9500: return nokia9500Controls();
        case DeviceArt::nokia9500Closed: return nokiaCoverLayout(DeviceControlStyle::nokia9500Closed)->profile;
        case DeviceArt::nokiaE90: return nokiaE90Controls();
        case DeviceArt::nokiaE90Closed: return nokiaCoverLayout(DeviceControlStyle::nokiaE90Closed)->profile;
        case DeviceArt::workPadZ50: return workPadZ50Controls();
        case DeviceArt::casioA11: return handheldPcLayout(DeviceControlStyle::casioA11)->profile;
        case DeviceArt::casioA51: return pocketPcLayout(DeviceControlStyle::casioA51)->profile;
        case DeviceArt::mobilePro450: return handheldPcLayout(DeviceControlStyle::mobilePro450)->profile;
        case DeviceArt::velo1: return handheldPcLayout(DeviceControlStyle::velo1)->profile;
        case DeviceArt::nokia770: return maemoControls(MaemoModel::n770);
        case DeviceArt::nokiaN800: return maemoControls(MaemoModel::n800);
        case DeviceArt::nokiaN810: return maemoControls(MaemoModel::n810);
        case DeviceArt::nokiaN900: return maemoControls(MaemoModel::n900);
        case DeviceArt::tungstenE: return palmOneLayout(DeviceControlStyle::tungstenE)->profile;
        case DeviceArt::zire21: return palmOneLayout(DeviceControlStyle::zire21)->profile;
        case DeviceArt::zire71: return palmOneLayout(DeviceControlStyle::zire71)->profile;
        case DeviceArt::treo600: return treoControls(art);
        case DeviceArt::tungstenC: return tungstenCControls();
        case DeviceArt::tungstenT3: return tungstenT3Controls();
        // The NX60 is the NX70V's body without the camera, which isn't drawn.
        case DeviceArt::nx60: return nx70vProfile;
        case DeviceArt::nx73v: case DeviceArt::nx80v: case DeviceArt::nz90: return nxControls(art);
        case DeviceArt::tungstenT5: return palmOneLayout(DeviceControlStyle::tungstenT5)->profile;
        case DeviceArt::lifeDrive: return lifeDriveControls();
        case DeviceArt::treo680: return treoControls(art);
        case DeviceArt::treo700p: return treoControls(art);
        case DeviceArt::treo755p: return treoControls(art);
        case DeviceArt::centro: return treoControls(art);
        case DeviceArt::tj25: case DeviceArt::tj27: case DeviceArt::tj35: case DeviceArt::tj37: return clieTjControls(art);
        case DeviceArt::s300: return s300Profile;
        case DeviceArt::s320: return s320Profile;
        case DeviceArt::s360: return s360Profile;
        case DeviceArt::n600c:
        case DeviceArt::n610c: return n610cProfile;
        case DeviceArt::t600c: return t600cProfile;
        case DeviceArt::t625c: return t625cProfile;
        case DeviceArt::sj22: return sj22Profile;
        case DeviceArt::sl10: return sl10Profile;
        case DeviceArt::palmVII:
        case DeviceArt::palmVIIx: return palmLayout(DeviceControlStyle::palmVII)->profile;
        case DeviceArt::palmI705: return palmLayout(DeviceControlStyle::i705)->profile;
        case DeviceArt::acerS11: return palmOsLayout(DeviceControlStyle::acerS11)->profile;
        case DeviceArt::trgPro: return palmLayout(DeviceControlStyle::trgPro)->profile;
        case DeviceArt::zodiac: return zodiacProfile;
        case DeviceArt::hpIpaq210: return ipaq210Profile;
        case DeviceArt::hpIpaqRx1950: return rx1950Profile;
        case DeviceArt::hpIpaqH4350: return h4350Profile;
        case DeviceArt::hp360lx: return hp360lxProfile;
        case DeviceArt::deviceEmulator: return deviceEmulatorControls(DeviceEmulatorKind::pocketPcPhone,240,320);
        default: return empty;
    }
}
inline const DeviceControlProfile& deviceControls(DeviceArt art) {return deviceControls(art,false);}
// A device that opens and closes, like a Nokia Communicator, draws its closed view (cover screen and
// keypad) with this art and its open view with its own; none for a device that doesn't close.
inline DeviceArt deviceClosedArt(DeviceArt art) {
    switch(art) {
        case DeviceArt::nokia9210: return DeviceArt::nokia9210Closed;
        case DeviceArt::nokia9110: return DeviceArt::nokia9110Closed;
        case DeviceArt::nokia9000: return DeviceArt::nokia9000Closed;
        case DeviceArt::nokia9300: case DeviceArt::nokia9300i: return DeviceArt::nokia9300Closed;
        case DeviceArt::nokia9500: return DeviceArt::nokia9500Closed;
        case DeviceArt::nokiaE90: return DeviceArt::nokiaE90Closed;
        case DeviceArt::nokiaN90: return DeviceArt::nokiaN90Closed;
        case DeviceArt::nokiaN93: return DeviceArt::nokiaN93Closed;
        case DeviceArt::hiptop1: return DeviceArt::hiptop1Closed;
        case DeviceArt::hiptop2: return DeviceArt::hiptop2Closed;
        default: return DeviceArt::none;
    }
}
// The NX73V, NX80V and NZ90, drawn from the foot of the hinge at one unit per LCD pixel (the body's width
// across the strip), with the NX70V's jog keys on the base's left side. All three keyboards have the
// TG50's matrix and the NX70V's 42 keys (nx70vKey, by nxMatrixKey), read from each ROM's DAL ('amdd'
// 19000); the places are their own.
//  - NX73V and NX80V: one layout, measured off a straight-on photo of the NX73V and Sony's manual (keys
//    on a 30 pitch in rows 36 apart). Date Book and Address, the round scroll keys, To Do and Memo Pad,
//    each app key in a wide shallow ring, then the keyboard. The four keys on the lid's edge only work
//    with the lid turned and closed, and aren't drawn.
//  - NZ90: four app keys and two round scroll keys on a silver plate that hangs from the hinge, its foot
//    bulging round the lower one, then square keys. Rows of ten on a 30 pitch, 37 apart.
// The NX60 uses the NX70V's art (same body, camera not drawn).
constexpr int nx80vMainHeight=70,nx80vKeyboardHeight=200,nz90MainHeight=84,nz90KeyboardHeight=198;
inline const DeviceControlProfile& nxControls(DeviceArt art) {
    const auto& base=deviceControls(DeviceArt::nx70v,false);
    // The keyboard keys at a matrix place, with the NX70V's jog keys after them.
    struct Key { int drive, column, x, w; const char* label; };
    auto keyboard=[&](std::vector<DeviceButton>& k,std::initializer_list<std::initializer_list<Key>> rows,int top,int pitch,int height,float corner) {
        for(const auto& row:rows) {
            for(const Key& key:row)
                k.push_back({nxMatrixKey(key.drive,key.column),{key.x,top,key.w,height},key.label,DeviceControlIcon::legend,corner,
                             DeviceControlSection::keyboard});
            top+=pitch;
        }
        for(size_t i=0;i<base.count;++i)if(base.buttons[i].section==DeviceControlSection::sideTab)k.push_back(base.buttons[i]);
    };
    auto profile=[&](const std::vector<DeviceButton>& k,DeviceControlStyle style,int main,int keys) {
        DeviceControlProfile p=base;
        p.buttons=k.data();p.count=k.size();p.style=style;
        p.height=main+keys;p.keyboardHeight=keys;
        return p;
    };
    static const std::vector<DeviceButton> nx80vKeys=[&] {
        std::vector<DeviceButton> k={
            {keyIdHard1, {55,21,24,24}, "Date Book", DeviceControlIcon::calendar, 12},
            {keyIdHard2, {108,21,24,24}, "Address", DeviceControlIcon::phone, 12},
            {keyIdUp, {149,5,22,22}, "Up", DeviceControlIcon::up, 11},
            {keyIdDown, {149,38,22,22}, "Down", DeviceControlIcon::down, 11},
            {keyIdHard3, {188,21,24,24}, "To Do", DeviceControlIcon::tasks, 12},
            {keyIdHard4, {241,21,24,24}, "Memo Pad", DeviceControlIcon::memo, 12},
        };
        keyboard(k,{
            {{2,1,13,24,"Q"},{2,2,43,24,"W"},{2,3,73,24,"E"},{2,4,103,24,"R"},{2,5,133,24,"T"},
             {3,1,163,24,"Y"},{3,2,193,24,"U"},{3,3,223,24,"I"},{3,4,253,24,"O"},{3,5,283,24,"P"}},
            {{4,1,28,24,"A"},{4,2,58,24,"S"},{4,3,88,24,"D"},{4,4,118,24,"F"},{4,5,148,24,"G"},
             {2,6,178,24,"H"},{3,6,208,24,"J"},{4,6,238,24,"K"},{5,6,268,24,"L"}},
            {{3,0,13,24,"Tab"},{5,1,43,24,"Z"},{5,2,73,24,"X"},{5,3,103,24,"C"},{5,4,133,24,"V"},
             {5,5,163,24,"B"},{6,1,193,24,"N"},{6,2,223,24,"M"},{7,6,253,54,"Backspace"}},
            {{5,0,13,38,"Ctrl"},{6,0,58,24,"Blue"},{7,2,103,24,"Minus"},{6,3,133,24,"Comma"},{6,4,163,24,"Full stop"},
             {6,5,193,24,"Page up"},{7,5,238,69,"Enter"}},
            {{4,0,13,38,"Shift"},{7,0,58,24,"Red"},{7,1,88,69,"Space"},{7,3,163,24,"Left"},{6,6,193,24,"Page down"},
             {7,4,223,24,"Right"},{2,0,253,54,"Caps lock"}},
        },86,36,24,12);
        return k;
    }();
    static const std::vector<DeviceButton> nz90Keys=[&] {
        std::vector<DeviceButton> k={
            {keyIdHard1, {52,12,32,32}, "Date Book", DeviceControlIcon::calendar, 16},
            {keyIdHard2, {98,12,32,32}, "Address", DeviceControlIcon::phone, 16},
            {keyIdUp, {148,11,24,24}, "Up", DeviceControlIcon::up, 12},
            {keyIdDown, {148,41,24,24}, "Down", DeviceControlIcon::down, 12},
            {keyIdHard3, {190,12,32,32}, "To Do", DeviceControlIcon::tasks, 16},
            {keyIdHard4, {236,12,32,32}, "Memo Pad", DeviceControlIcon::memo, 16},
        };
        keyboard(k,{
            {{2,1,13,24,"Q"},{2,2,43,24,"W"},{2,3,73,24,"E"},{2,4,103,24,"R"},{2,5,133,24,"T"},
             {3,1,163,24,"Y"},{3,2,193,24,"U"},{3,3,223,24,"I"},{3,4,253,24,"O"},{3,5,283,24,"P"}},
            {{4,1,27,24,"A"},{4,2,57,24,"S"},{4,3,87,24,"D"},{4,4,117,24,"F"},{4,5,147,24,"G"},
             {2,6,177,24,"H"},{3,6,207,24,"J"},{4,6,237,24,"K"},{5,6,267,24,"L"}},
            {{3,0,13,24,"Tab"},{5,1,43,24,"Z"},{5,2,73,24,"X"},{5,3,103,24,"C"},{5,4,133,24,"V"},
             {5,5,163,24,"B"},{6,1,193,24,"N"},{6,2,223,24,"M"},{7,6,253,54,"Backspace"}},
            {{5,0,13,37,"Ctrl"},{6,0,56,24,"Fn"},{7,0,87,24,"Alt"},{7,2,118,24,"Comma"},{6,4,149,24,"Full stop"},
             {6,3,180,24,"Semicolon"},{6,5,211,24,"Page up"},{7,5,242,65,"Enter"}},
            {{4,0,13,53,"Shift"},{7,1,73,100,"Space"},{7,3,180,24,"Left"},{6,6,211,24,"Page down"},{7,4,242,24,"Right"},
             {2,0,273,34,"Caps lock"}},
        },91,37,27,5);
        return k;
    }();
    static const DeviceControlProfile nx73v=profile(nx80vKeys,DeviceControlStyle::nx73v,nx80vMainHeight,nx80vKeyboardHeight);
    static const DeviceControlProfile nx80v=profile(nx80vKeys,DeviceControlStyle::nx80v,nx80vMainHeight,nx80vKeyboardHeight);
    static const DeviceControlProfile nz90=profile(nz90Keys,DeviceControlStyle::nz90,nz90MainHeight,nz90KeyboardHeight);
    switch(art) {
        case DeviceArt::nx80v: return nx80v;
        case DeviceArt::nz90: return nz90;
        default: return nx73v;
    }
}
inline const DeviceControlProfile& deviceControls(DeviceType5 device) {return deviceControls(deviceArt(device));}
// The profile a view shows: with the game controller when it is attached.
inline const DeviceControlProfile& deviceControls(DeviceType5 device, const DeviceControlView& view) {
    auto art = device == deviceTypeTreo650 && view.treoSprint ? DeviceArt::treo650Sprint : deviceArt(device);
    if (art == DeviceArt::zaurusB500 && view.zaurus5600) art = DeviceArt::zaurus5600;
    if (art == DeviceArt::p910 && view.p910FlipOpen) art = DeviceArt::p910Open;
    if (view.nokiaGeosClosed && (art == DeviceArt::nokia9000 || art == DeviceArt::nokia9110))
        art = deviceClosedArt(art);
    if (view.fold && !view.fold->open) art = deviceClosedArt(art);
    const auto& profile=view.deviceEmulator
        ? deviceEmulatorControls(view.deviceEmulator->kind,view.deviceEmulator->screenWidth,view.deviceEmulator->screenHeight,
                                 view.deviceEmulator->bar)
        : deviceControls(art,view.gamepad);
    if(view.bare)return deviceControls(DeviceArt::none,false);
    return profile;
}
inline bool deviceControlShown(const DeviceButton& button, const DeviceControlView& view) {
    switch(button.section) {
        case DeviceControlSection::main: return true;
        case DeviceControlSection::keyboard: return view.keyboard;
        // With panels either side of the screen the side tab follows the landscape choice.
        case DeviceControlSection::sideTab:
            return view.arrangement==DeviceControlArrangement::around ? view.jogLandscape!=JogLandscape::hidden : view.sideTab;
        case DeviceControlSection::below: return view.arrangement==DeviceControlArrangement::below;
        case DeviceControlSection::around: return view.arrangement==DeviceControlArrangement::around;
        case DeviceControlSection::lid: return true;
        case DeviceControlSection::sliderBase: return view.sliderOpen;
    }
    return false;
}
// True when the controls sit in panels either side of the screen and nothing goes under it.
inline bool deviceControlsAround(const DeviceControlProfile& profile, const DeviceControlView& view) {
    return profile.panelWidth>0 && view.arrangement==DeviceControlArrangement::around;
}
// The bar is left out (Screen only, or the touch controls hidden): nothing of it is drawn, sized
// or hit, the TG50's keyboard included. Callers pass the empty profile from deviceControls(type, view) when bare.
inline bool deviceControlsBare(const DeviceControlProfile&, const DeviceControlView& view) {
    return view.bare;
}
// The closed Treo lid drawn over a keyboard model's keyboard (the 90 has no lid).
inline bool treoLidShown(const DeviceControlProfile& profile, const DeviceControlView& view) {
    return view.lidClosed && view.keyboard && !view.bare && profile.keyboardHeight>0 &&
           (profile.style==DeviceControlStyle::treoSilver || profile.style==DeviceControlStyle::treoSlate ||
            profile.style==DeviceControlStyle::treoLightSilver);
}
// Visible lower controls keep their authored aspect ratio across the full TG50 body.
inline int deviceControlsUnits(const DeviceControlProfile& profile, const DeviceControlView& view) {
    if(deviceControlsAround(profile,view) || deviceControlsBare(profile,view))return 0;
    const int height=view.sliderOpen ? profile.height : profile.height-profile.sliderHeight;
    return view.keyboard ? height : height-profile.keyboardHeight;
}
// The view for a window rotation (Rotation's quarter turns anticlockwise): the rx5915's strip stays on its side
// of the panel, right of the screen on the panel's own landscape. Every other strip stays under the screen.
inline DeviceControlView deviceControlViewTurned(const DeviceControlProfile& profile, DeviceControlView view, int rotation) {
    view.caseTurns=profile.style==DeviceControlStyle::rx5915 ? (rotation+1)%4 : 0;
    return view;
}
// The view of the case as it's drawn, before its turns.
inline DeviceControlView deviceCaseUpright(DeviceControlView view) {view.caseTurns=0;return view;}
inline bool deviceCaseSideways(const DeviceControlView& view) {return view.caseTurns&1;}
// The key a five-way direction drawn as key gives once the case has turned: up is always the window's up.
inline KeyId deviceCaseKey(KeyId key, int turns) {
    constexpr KeyId ring[]={keyIdUp,keyIdLeft,keyIdDown,keyIdRight};
    for(int i=0;i<4;++i)if(ring[i]==key)return ring[(i+turns)&3];
    return key;
}
inline int deviceKeyboardTop(const DeviceControlProfile& profile) {
    return profile.keyboardTop>=0 ? profile.keyboardTop : profile.height-profile.keyboardHeight;
}
// A strip row as shown, from its authored row: with the keyboard hidden the rows after it move up.
inline int deviceShownRow(const DeviceControlProfile& profile, const DeviceControlView& view, int y) {
    return !view.keyboard && profile.keyboardHeight>0 && y>=deviceKeyboardTop(profile)+profile.keyboardHeight
               ? y-profile.keyboardHeight : y;
}
// The authored row of a shown strip row.
inline float deviceAuthoredRow(const DeviceControlProfile& profile, const DeviceControlView& view, float y) {
    return !view.keyboard && profile.keyboardHeight>0 && y>=deviceKeyboardTop(profile) ? y+profile.keyboardHeight : y;
}
// The TG50 profile with the game controller, which has grips for the around arrangement.
inline bool deviceGamepadProfile(const DeviceControlProfile& profile) {
    return profile.style==DeviceControlStyle::tg50 && profile.panelWidth>0;
}
// The side tab left of the keyboard, or left of the game controller under the screen, which
// takes the keyboard's place whether the keyboard is shown or not. A sideTabOnBase device puts it
// there whenever the keyboard is shown. A Maemo tablet's key column stays beside its LCD.
inline bool deviceSideTabBelowScreen(const DeviceControlProfile& profile, const DeviceControlView& view) {
    return profile.sideTabWidth>0 && !maemoStyle(profile.style) && view.sideTab && (view.sideTabBesideKeyboard || profile.sideTabOnBase) &&
           ((profile.keyboardHeight>0 && view.keyboard) ||
            (deviceGamepadProfile(profile) && view.arrangement==DeviceControlArrangement::below));
}
// A device without a keyboard: the side tab left of the silkscreen and strip, under a full-width LCD.
inline bool deviceSideTabBesideButtons(const DeviceControlProfile& profile, const DeviceControlView& view) {
    return profile.sideTabWidth>0 && profile.keyboardHeight==0 && profile.silkscreenHeight>0 && view.sideTab &&
           view.sideTabBesideKeyboard;
}
// The landscape side tab's place when the controls are around, hidden otherwise.
inline JogLandscape deviceJogLandscape(const DeviceControlProfile& profile, const DeviceControlView& view) {
    return deviceControlsAround(profile,view) && profile.sideTabWidth>0 ? view.jogLandscape : JogLandscape::hidden;
}
// The side tab turned on its side under or over the screen: window rows it adds.
inline int deviceJogBarHeight(const DeviceControlProfile& profile, const DeviceControlView& view) {
    const auto jog=deviceJogLandscape(profile,view);
    return jog==JogLandscape::under || jog==JogLandscape::over ? profile.sideTabWidth/profile.unit : 0;
}
// Window rows above the screen: the turned side tab when it goes over the screen, or a turned case's strip.
inline int deviceScreenTop(const DeviceControlProfile& profile, const DeviceControlView& view={}) {
    if(view.caseTurns==2)return deviceControlsUnits(profile,view)/profile.unit;
    return deviceJogLandscape(profile,view)==JogLandscape::over ? profile.sideTabWidth/profile.unit : 0;
}
// True for a profile with lid columns beside the screen.
inline bool deviceLidColumns(const DeviceControlProfile& profile) {return profile.lidLeft>0 || profile.lidRight>0;}
inline int deviceScreenLeft(const DeviceControlProfile& profile, const DeviceControlView& view={}) {
    if(view.caseTurns==3)return deviceControlsUnits(profile,view)/profile.unit;
    if(deviceLidColumns(profile))return profile.lidLeft/profile.unit;
    if(deviceControlsAround(profile,view))
        return (profile.panelWidth+(deviceJogLandscape(profile,view)==JogLandscape::beside ? profile.sideTabWidth : 0))/profile.unit;
    return view.sideTab && !deviceSideTabBelowScreen(profile,view) && !deviceSideTabBesideButtons(profile,view)
               ? profile.sideTabWidth/profile.unit : 0;
}
// The strip's own width when it's beside the screen, else the window's.
inline int deviceControlsWidth(const DeviceControlProfile& profile, int screenWidth, const DeviceControlView& view={}) {
    if(deviceCaseSideways(view))return deviceControlsUnits(profile,view)/profile.unit;
    const int hinge = profile.style == DeviceControlStyle::newtonPi7000 && !view.bare ? sharpExpertPadHingeWidth : 0;
    return screenWidth+deviceScreenLeft(profile,view)+hinge+
           (deviceControlsAround(profile,view) ? profile.panelWidth/profile.unit : 0)+profile.lidRight/profile.unit;
}
// Top and bottom of the side tab's keys, in side tab units.
inline std::pair<int,int> deviceSideTabKeys(const DeviceControlProfile& profile) {
    int top=0,bottom=0;
    bool any=false;
    for(size_t i=0;i<profile.count;++i) {
        const auto& r=profile.buttons[i].bounds;
        if(profile.buttons[i].section!=DeviceControlSection::sideTab)continue;
        top=any ? std::min(top,r.y) : r.y;bottom=any ? std::max(bottom,r.y+r.h) : r.y+r.h;any=true;
    }
    return {top,bottom};
}
// Strips scaled to the screen's width: the Zodiac's, the Device Emulator's, whose skins grow
// with the screen, and the UX's and VZ90's, drawn at real proportions wider than the screen.
inline bool deviceControlsFitWidth(const DeviceControlProfile& profile) {
    return profile.style==DeviceControlStyle::nokiaN93Twist ||
           profile.style==DeviceControlStyle::zodiac || profile.style==DeviceControlStyle::deviceEmulator ||
           profile.style==DeviceControlStyle::deviceEmulatorSmartphone || profile.style==DeviceControlStyle::ux50 ||
           profile.style==DeviceControlStyle::ux40 || profile.style==DeviceControlStyle::vz90;
}
// Strips scaled to the window's width: the TG50's and the Maemo tablets', so with the tab beside the
// screen the strip and keyboard span the tab's column and the screen together, and any strip
// under lid columns.
inline bool deviceControlsSpanWindow(const DeviceControlProfile& profile) {
    return profile.style==DeviceControlStyle::tg50 || profile.style==DeviceControlStyle::tosa || maemoStyle(profile.style) || deviceLidColumns(profile);
}
// The CLIEs' Jog Dial column: wherever it shows it runs down to the strip's foot with the key bar
// beside it, in the key bar's background. Every CLIE with a side tab but the TG50, whose keyboard
// spans the window. The Maemo tablets' key columns are drawn like the TG50's side tab.
inline bool deviceJogColumn(const DeviceControlProfile& profile) {
    return profile.sideTabWidth>0 && profile.style!=DeviceControlStyle::tg50 && !maemoStyle(profile.style);
}
// The jog column beside the screen, from the window's top to the strip's foot.
inline bool deviceJogColumnBesideScreen(const DeviceControlProfile& profile, const DeviceControlView& view) {
    return deviceJogColumn(profile) && !deviceControlsAround(profile,view) && deviceScreenLeft(profile,view)>0;
}
// Strip row where the key bar's background ends at the strip's foot, over the bottom border. The
// jog column's surface ends there too and its keys stay above it. units is the strip's height in
// the view (deviceControlsUnits).
inline float clieColumnFoot(const DeviceControlProfile& profile, int units) {
    switch(profile.style) {
        case DeviceControlStyle::t415:
        case DeviceControlStyle::t615c:
        case DeviceControlStyle::t600c:
        case DeviceControlStyle::t625c:
        case DeviceControlStyle::t650c:
        case DeviceControlStyle::t675c: return 76;
        case DeviceControlStyle::n710c: return 94;
        case DeviceControlStyle::sj22:
        case DeviceControlStyle::sl10: return 78;
        case DeviceControlStyle::clieS300:
        case DeviceControlStyle::clieS320:
        case DeviceControlStyle::clieS360: return 89;
        case DeviceControlStyle::nx70v:
        case DeviceControlStyle::nx73v:
        case DeviceControlStyle::nx80v:
        case DeviceControlStyle::nz90: return float(units-3);
        default: return float(units-6);
    }
}
// Strip units to window pixels: x=left+sx*scale, y=screenHeight+top+sy*scale; the Zodiac's strip is
// scaled to the screen's width so it fits at 90 and 270 too. Side tab units map
// 1:unit from (sidebarLeft, screenHeight+sidebarTop). screenHeight is the LCD's height plus the
// silkscreen's at full size.
struct DeviceControlTransform {
    const float scale;
    const float left;
    // Window pixels from screenHeight to the strip's top: negative beside the buttons, where the
    // silkscreen above the strip is drawn at its scale, rounded to whole rows.
    const int top;
    const float sidebarLeft;
    const int sidebarTop;
    DeviceControlTransform(const DeviceControlProfile& profile, int screenWidth, const DeviceControlView& view)
        : scale(deviceControlsFitWidth(profile) ? float(screenWidth)/profile.width
                : deviceSideTabBelowScreen(profile,view) || deviceSideTabBesideButtons(profile,view)
                    ? float(screenWidth-profile.sideTabWidth/profile.unit)/profile.width
                : deviceControlsSpanWindow(profile) ? float(deviceControlsWidth(profile,screenWidth,view))/profile.width
                : 1.f/profile.unit),
          left(deviceSideTabBelowScreen(profile,view) || deviceSideTabBesideButtons(profile,view)
                    ? float(profile.sideTabWidth/profile.unit)
                : deviceControlsSpanWindow(profile) ? 0.f
                : deviceControlsFitWidth(profile) ? float(deviceScreenLeft(profile,view))
                : deviceScreenLeft(profile,view)+float((screenWidth*profile.unit-profile.width)/2)/profile.unit),
          top(deviceSideTabBesideButtons(profile,view)
                    ? int(std::lround(profile.silkscreenHeight*scale))-profile.silkscreenHeight/profile.unit : 0),
          sidebarLeft(deviceSideTabBelowScreen(profile,view) || deviceSideTabBesideButtons(profile,view)
                    ? float(profile.sideTabWidth/profile.unit)
                    : deviceScreenLeft(profile,view)+(deviceControlsSpanWindow(profile) ? 0
                    : (screenWidth*profile.unit-profile.width)/2/profile.unit)),
          // Below the LCD the tab's keys are centred on a whole pixel on the strip's height left of
          // the keyboard; beside the buttons jog up starts 6 units under the LCD.
          sidebarTop(deviceSideTabBesideButtons(profile,view) && deviceJogColumn(profile)
                    ? -(profile.silkscreenHeight+deviceSideTabKeys(profile).first-6)/profile.unit
                    : deviceSideTabBelowScreen(profile,view) || deviceSideTabBesideButtons(profile,view)
                    ? int(std::lround((deviceControlsUnits(profile,view)*scale+top-profile.silkscreenHeight/profile.unit*
                                           float(deviceSideTabBesideButtons(profile,view))-
                                       float(deviceSideTabKeys(profile).second+deviceSideTabKeys(profile).first)/profile.unit)*0.5f))
                    // Keyboard hidden over a partly covered screen: the screen is that much taller, the
                    // tab stays the same distance under its top.
                    : view.keyboard ? 0 : -profile.screenCoveredRows) {}
};
// Window rows the controls add below screenHeight, less beside the buttons, where the silkscreen
// shrinks. Rounded up once in device pixels; drawing and input share the unrounded uniform scale.
// The strip's own height when it's beside the screen.
inline int deviceControlsHeight(const DeviceControlProfile& profile, int screenWidth, const DeviceControlView& view={}) {
    if(deviceCaseSideways(view))return profile.width/profile.unit;
    const DeviceControlTransform transform(profile,screenWidth,view);
    return transform.top+int(std::ceil(deviceControlsUnits(profile,view)*transform.scale))+deviceJogBarHeight(profile,view);
}
inline int deviceControlsHeight(const DeviceControlProfile& profile, const DeviceControlView& view={}) {
    return deviceControlsHeight(profile,profile.width/profile.unit,view);
}
// Signed distance from (x,y) to a rounded rectangle; negative inside.
inline float deviceRoundedDistance(const SDL_Rect& r, float radius, float x, float y) {
    const float qx=std::fabs(x-r.x-r.w*0.5f)-r.w*0.5f+radius;
    const float qy=std::fabs(y-r.y-r.h*0.5f)-r.h*0.5f+radius;
    return std::hypot(std::max(qx,0.f),std::max(qy,0.f))+std::min(std::max(qx,qy),0.f)-radius;
}
// Signed distance from (x,y) to an egg filling n, broad end up: an ellipse whose half width runs
// from (1+taper) at the top to (1-taper) at the bottom, scaled back to n's width. Distance is the
// implicit function over its gradient, close to exact near the outline.
inline float deviceEggDistance(const SDL_Rect& n, float taper, float x, float y) {
    const float a=n.w*0.5f,b=n.h*0.5f,cx=n.x+a,cy=n.y+b;
    // Widest point of (1-taper*v)*sqrt(1-v*v), so the egg just touches n's sides.
    const float vw=taper>0 ? (1-std::sqrt(1+8*taper*taper))/(4*taper) : 0;
    const float widest=(1-taper*vw)*std::sqrt(1-vw*vw);
    auto f=[&](float px,float py) {
        const float v=(py-cy)/b,rx=a*(1-taper*std::max(-1.f,std::min(1.f,v)))/widest;
        return std::hypot((px-cx)/rx,v)-1;
    };
    const float e=0.25f,f0=f(x,y),gx=(f(x+e,y)-f(x-e,y))/(2*e),gy=(f(x,y+e)-f(x,y-e))/(2*e);
    return f0/std::max(1e-4f,std::hypot(gx,gy));
}
// Signed distance from (x,y) to a five-way's outline placed at n (the profile's navigator, maybe moved).
inline float deviceNavigatorDistance(const DeviceControlProfile& profile, const SDL_Rect& n, float x, float y) {
    return profile.navigatorEgg>0 ? deviceEggDistance(n,profile.navigatorEgg,x,y)
                                  : deviceRoundedDistance(n,profile.navigatorCorner,x,y);
}
// Five-way part at a strip point: the select pill, else the ring split along its diagonals.
inline KeyId deviceNavigatorAt(const DeviceControlProfile& profile, float x, float y) {
    const auto& n=profile.navigator;
    const auto& s=profile.select;
    const auto* traced=n.w>0 ? tracedKeys(profile.style) : nullptr;
    if(traced) {
        if(traced->nav.distance(x,y)>0)return keyInvalid;
        if(traced->select.distance(x,y)<=1)return keyIdSelect;
    } else if(n.w<=0 || deviceNavigatorDistance(profile,n,x,y)>0)return keyInvalid;
    else if(deviceRoundedDistance(s,profile.selectCorner>0 ? profile.selectCorner : s.h*0.5f,x,y)<=1)return keyIdSelect;
    const float dx=x-n.x-n.w*0.5f,dy=y-n.y-n.h*0.5f;
    if(std::fabs(dx)*n.h>std::fabs(dy)*n.w)return dx<0 ? keyIdLeft : keyIdRight;
    return dy<0 ? keyIdUp : keyIdDown;
}
// How far below its authored place an around key sits on a panel taller than authored, in strip
// units: the triggers stay at the top, the rest are centred.
inline int deviceAroundTop(const DeviceControlProfile& profile, const DeviceButton& button, int screenHeight) {
    if(button.icon==DeviceControlIcon::trigger)return 0;
    return std::max(0,screenHeight*profile.unit-profile.panelHeight)/2;
}
// Window offset of an around key from its authored place: right panel keys move past the screen,
// both panels past an upright side tab, and the panels take the turned side tab's rows too.
inline SDL_Point deviceAroundOffset(const DeviceControlProfile& profile, const DeviceButton& button,
                                   int screenWidth, int screenHeight, const DeviceControlView& view={}) {
    const int tab=deviceJogLandscape(profile,view)==JogLandscape::beside ? profile.sideTabWidth/profile.unit : 0;
    return {(button.bounds.x>=profile.panelWidth ? screenWidth : 0)+tab,
            deviceAroundTop(profile,button,screenHeight+deviceJogBarHeight(profile,view))/profile.unit};
}
// The landscape side tab in window pixels, w 0 when hidden: upright left of the left grip and
// centred on the screen's height, or turned a quarter anticlockwise (jog up on the left, Back on
// the right) and centred under or over the screen.
inline SDL_Rect deviceJogLandscapeRect(const DeviceControlProfile& profile, int screenWidth, int screenHeight,
                                       const DeviceControlView& view) {
    const int u=profile.unit,across=profile.sideTab.w/u,along=profile.sideTab.h/u,left=deviceScreenLeft(profile,view);
    switch(deviceJogLandscape(profile,view)) {
        case JogLandscape::beside: return {0,(screenHeight-along)/2,across,along};
        case JogLandscape::under: return {left+(screenWidth-along)/2,screenHeight,along,across};
        case JogLandscape::over: return {left+(screenWidth-along)/2,0,along,across};
        default: return {0,0,0,0};
    }
}
// A window point on the landscape side tab in side tab units (as its keys' bounds), false when hidden.
inline bool deviceJogLandscapePoint(const DeviceControlProfile& profile, int screenWidth, int screenHeight,
                                    const DeviceControlView& view, float x, float y, float& tx, float& ty) {
    const auto r=deviceJogLandscapeRect(profile,screenWidth,screenHeight,view);
    if(r.w<=0)return false;
    const auto& tab=profile.sideTab;
    const int u=profile.unit;
    if(deviceJogBarHeight(profile,view)) {tx=tab.x+tab.w-(y-r.y)*u;ty=tab.y+(x-r.x)*u;}
    else {tx=tab.x+(x-r.x)*u;ty=tab.y+(y-r.y)*u;}
    return true;
}
// Where the strip's top left goes in the window.
inline SDL_Point deviceStripOrigin(int screenWidth, int screenHeight, const DeviceControlView& view) {
    return {view.caseTurns==1 ? screenWidth : 0,view.caseTurns ? 0 : screenHeight};
}
inline SDL_Rect deviceButtonRect(const DeviceControlProfile& profile,
                                const DeviceButton& button, int screenWidth, int screenHeight,
                                const DeviceControlView& view={}) {
    if(view.caseTurns) {
        // The key drawn in that place, turned with the case.
        const auto upright=deviceCaseUpright(view);
        const bool sideways=deviceCaseSideways(view);
        int w=sideways ? screenHeight : screenWidth,h=sideways ? screenWidth : screenHeight;
        const DeviceButton* drawn=&button;
        for(size_t i=0;i<profile.count;++i)
            if(deviceCaseKey(profile.buttons[i].key,view.caseTurns)==button.key)drawn=&profile.buttons[i];
        auto r=deviceButtonRect(profile,*drawn,w,h,upright);
        h+=deviceControlsHeight(profile,w,upright);
        for(int i=0;i<view.caseTurns;++i) {
            r={r.y,w-r.x-r.w,r.h,r.w};
            std::swap(w,h);
        }
        return r;
    }
    if(button.section==DeviceControlSection::sideTab && deviceControlsAround(profile,view)) {
        const auto r=deviceJogLandscapeRect(profile,screenWidth,screenHeight,view);
        const auto& tab=profile.sideTab;
        const auto& b=button.bounds;
        const int u=profile.unit;
        if(deviceJogBarHeight(profile,view))return {r.x+(b.y-tab.y)/u,r.y+(tab.x+tab.w-b.x-b.w)/u,b.h/u,b.w/u};
        return {r.x+(b.x-tab.x)/u,r.y+(b.y-tab.y)/u,b.w/u,b.h/u};
    }
    if(button.section==DeviceControlSection::lid) {
        const int u=profile.unit;
        const auto& b=button.bounds;
        return {b.x/u,b.y/u,(b.x+b.w)/u-b.x/u,(b.y+b.h)/u-b.y/u};
    }
    if(button.section==DeviceControlSection::around) {
        const auto offset=deviceAroundOffset(profile,button,screenWidth,screenHeight,view);
        auto r=button.bounds;
        r.x=r.x/profile.unit+offset.x;r.y=r.y/profile.unit+offset.y;r.w/=profile.unit;r.h/=profile.unit;
        return r;
    }
    if(!deviceControlsSpanWindow(profile) && !deviceControlsFitWidth(profile) &&
       !deviceSideTabBesideButtons(profile,view) && !deviceSideTabBelowScreen(profile,view)) {
        const int u=profile.unit;
        auto r=button.bounds;
        r.x=(r.x+(screenWidth*u-profile.width)/2)/u+deviceScreenLeft(profile,view);
        const bool sidebar=button.section==DeviceControlSection::sideTab;
        if(!sidebar)r.y=deviceShownRow(profile,view,r.y);
        // The side tab moves up with a keyboard hidden over a partly covered screen (DeviceControlTransform).
        r.y=r.y/u+screenHeight+(sidebar ? DeviceControlTransform(profile,screenWidth,view).sidebarTop : 0);r.w/=u;r.h/=u;
        return r;
    }
    const DeviceControlTransform transform(profile,screenWidth,view);
    const bool sidebar=button.section==DeviceControlSection::sideTab;
    const float scale=sidebar ? 1.f/profile.unit : transform.scale;
    const float left=sidebar ? transform.sidebarLeft : transform.left;
    const int top=screenHeight+(sidebar ? transform.sidebarTop : transform.top);
    auto r=button.bounds;
    if(!sidebar)r.y=deviceShownRow(profile,view,r.y);
    const int x=int(std::lround(left+r.x*scale)),y=int(std::lround(top+r.y*scale));
    return {x,y,int(std::lround(left+(r.x+r.w)*scale))-x,
                int(std::lround(top+(r.y+r.h)*scale))-y};
}
// App keys are rounded rectangles; their pockets share this corner.
inline float deviceButtonCorner(const DeviceControlProfile& profile, const SDL_Rect& r) {
    return std::min(r.w,r.h)*profile.buttonCorner;
}
inline float deviceButtonCorner(const DeviceControlProfile& profile, const DeviceButton& button) {
    return button.corner>0 ? button.corner : deviceButtonCorner(profile,button.bounds);
}
inline bool deviceNavigatorButton(const DeviceControlProfile& profile, const DeviceButton& button) {
    return profile.navigator.w>0 && button.icon>=DeviceControlIcon::up &&
           button.icon<=DeviceControlIcon::select;
}
// A key of a round cluster split along its diagonals, like the Zodiac's Action keys: the button's
// shape is the cluster's recess and the key takes the quarter its bounds lie in, outside a small
// dead middle. Strip units.
constexpr float deviceClusterMiddle=0.12f;
inline bool deviceClusterKeyAt(const DeviceButton& b, float x, float y) {
    const auto& s=b.shape;
    const float cx=s.x+s.w*0.5f,cy=s.y+s.h*0.5f,dx=x-cx,dy=y-cy,d=std::hypot(dx,dy);
    if(d>s.w*0.5f || d<s.w*deviceClusterMiddle)return false;
    const float kx=b.bounds.x+b.bounds.w*0.5f-cx,ky=b.bounds.y+b.bounds.h*0.5f-cy;
    if(std::fabs(kx)>std::fabs(ky))return std::fabs(dx)>=std::fabs(dy) && dx*kx>0;
    return std::fabs(dy)>std::fabs(dx) && dy*ky>0;
}
// The PEGA-GC10's dish keys hit in their dish (the button's shape) for thumbs. An arrow takes the
// quarter round its own direction outside a small dead middle, and within 22.5 degrees of a
// diagonal its neighbour too, so a thumb between two arrows presses both. A and B split their dish
// down the middle. 0 for a miss, 1 for the key's own part, 2 for the neighbour's half of a
// diagonal. Strip units.
constexpr float deviceGamepadDeadMiddle=0.14f;
inline int deviceGamepadDishAt(const DeviceButton& b, float x, float y) {
    const auto& s=b.shape;
    const float R=s.w*0.5f,cx=s.x+R,cy=s.y+R,dx=x-cx,dy=y-cy,d=std::hypot(dx,dy);
    const float kx=b.bounds.x+b.bounds.w*0.5f-cx,ky=b.bounds.y+b.bounds.h*0.5f-cy,k=std::hypot(kx,ky);
    if(d>R || k<=0)return 0;
    const float along=dx*kx+dy*ky;
    if(b.key==keyIdPadA || b.key==keyIdPadB)return along>=0 ? 1 : 0;
    if(d<R*deviceGamepadDeadMiddle)return 0;
    const float c=along/(d*k);
    return c>=0.70710678f ? 1 : c>=0.38268343f ? 2 : 0;
}
// The round keys off the dishes hit this far from their centre at least: 10 mm across under the
// screen and 9 mm in the grips on a 6.8" 1080x2460 phone, where a unit is about 0.22 mm either way.
inline float deviceGamepadHitRadius(const DeviceButton& b) {
    return std::max(b.bounds.w*0.5f,b.section==DeviceControlSection::around ? 21.f : 23.f);
}
// The Hold slide hits this far round its track.
constexpr float deviceGamepadHoldMargin=8;
// The key at a window point, keyInvalid for none. With also, a second key held by the same point
// goes there (an arrow pressed with its neighbour on a diagonal), keyInvalid for none.
inline KeyId deviceControlAt(const DeviceControlProfile& profile, int screenWidth,
                             int screenHeight, int x, int y, const DeviceControlView& view={},
                             KeyId* also=nullptr) {
    if(also)*also=keyInvalid;
    if(deviceControlsBare(profile,view))return keyInvalid;
    if(view.caseTurns) {
        const auto upright=deviceCaseUpright(view);
        const bool sideways=deviceCaseSideways(view);
        const int w=sideways ? screenHeight : screenWidth,h=sideways ? screenWidth : screenHeight;
        const int rows=deviceControlsHeight(profile,w,upright);
        // The window's size, turned back a quarter at a time.
        int across=sideways ? h+rows : w,down=sideways ? w : h+rows;
        for(int i=0;i<view.caseTurns;++i) {
            const int back=down-1-y;
            y=x;x=back;
            std::swap(across,down);
        }
        const auto key=deviceControlAt(profile,w,h,x,y,upright,also);
        if(also)*also=deviceCaseKey(*also,view.caseTurns);
        return deviceCaseKey(key,view.caseTurns);
    }
    // Integer window points hit-test at their pixel centre, in strip units.
    const DeviceControlTransform transform(profile,screenWidth,view);
    const float sx=(x+0.5f-transform.left)/transform.scale,
                sy=deviceAuthoredRow(profile,view,(y-screenHeight-transform.top+0.5f)/transform.scale);
    if(treoLidShown(profile,view) && sx>=0 && sx<profile.width && sy>=0 && sy<treoLidEdge(sx))return keyIdLid;
    const auto part=deviceNavigatorAt(profile,sx,sy);
    if(part!=keyInvalid)return part;
    KeyId hit=keyInvalid;
    const auto* traced=tracedKeys(profile.style);
    float nearest=tracedKeyReach;
    for(size_t i=0;i<profile.count;++i) {
        if(deviceNavigatorButton(profile,profile.buttons[i]) || !deviceControlShown(profile.buttons[i],view))continue;
        const auto& b=profile.buttons[i];
        const auto& r=b.bounds;
        if(!b.interactive || b.icon==DeviceControlIcon::stick)continue;
        const bool sidebar=b.section==DeviceControlSection::sideTab;
        const bool panel=b.section==DeviceControlSection::around;
        const SDL_Point offset=panel ? deviceAroundOffset(profile,b,screenWidth,screenHeight,view) : SDL_Point{0,0};
        const bool lid=b.section==DeviceControlSection::lid;
        float bx=lid ? (x+0.5f)*profile.unit : panel ? (x+0.5f-offset.x)*profile.unit
                 : sidebar ? (x+0.5f-transform.sidebarLeft)*profile.unit : sx;
        float by=lid ? (y+0.5f)*profile.unit : panel ? (y+0.5f-offset.y)*profile.unit
                 : sidebar ? (y-screenHeight-transform.sidebarTop+0.5f)*profile.unit : sy;
        if(sidebar && deviceControlsAround(profile,view))
            deviceJogLandscapePoint(profile,screenWidth,screenHeight,view,x+0.5f,y+0.5f,bx,by);
        if(traced && !sidebar) {
            const float d=traced->distance(int(i),bx,by);
            if(d<nearest) {nearest=d;hit=b.key;}
            continue;
        }
        bool on=false;
        // A keyboard's key numbers can be the pad's too. The pad is never in a keyboard section.
        const bool pad=clieGamepadKey(b.key) && (panel || b.section==DeviceControlSection::below);
        if(pad) {
            if(b.shape.w>0) {
                // Exactly on a diagonal both arrows claim the point as their own.
                const int at=deviceGamepadDishAt(b,bx,by);
                if((at==2 || (at==1 && hit!=keyInvalid)) && also && *also==keyInvalid)*also=b.key;
                on=at==1;
            } else if(b.key==keyIdPadHold)
                on=deviceRoundedDistance(r,r.h*0.5f,bx,by)<=deviceGamepadHoldMargin;
            else
                on=std::hypot(bx-r.x-r.w*0.5f,by-r.y-r.h*0.5f)<=deviceGamepadHitRadius(b);
        } else if(b.icon==DeviceControlIcon::action && b.shape.w>0) {
            on=deviceClusterKeyAt(b,bx,by);
        } else if(b.shape.w>0) {
            on=bx>=r.x && bx<r.x+r.w && by>=r.y && by<r.y+r.h &&
               deviceRoundedDistance(b.shape,deviceButtonCorner(profile,b),bx,by)<=0;
        } else on=deviceRoundedDistance(r,deviceButtonCorner(profile,b),bx,by)<=0;
        if(on && hit==keyInvalid) {
            hit=b.key;
            // Only the pad's arrows share a point; anything else stops here.
            if(!also || !pad)return hit;
        }
    }
    if(also && hit==keyInvalid)*also=keyInvalid;
    return hit;
}
inline SDL_Rect jornada820TouchpadRect(const DeviceControlProfile& profile, int screenWidth, int screenHeight,
                                       const DeviceControlView& view) {
    if (profile.style != DeviceControlStyle::jornada820 || !view.keyboard || view.bare) return {};
    constexpr DeviceButton pad{keyInvalid, jornada820Touchpad, "Touchpad", DeviceControlIcon::legend,
                               0, DeviceControlSection::keyboard};
    return deviceButtonRect(profile,pad,screenWidth,screenHeight,view);
}

// The analogue stick's well in window pixels for this view, w 0 for none.
inline SDL_Rect deviceStickRect(const DeviceControlProfile& profile, int screenWidth, int screenHeight,
                                const DeviceControlView& view={}) {
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.icon==DeviceControlIcon::stick && deviceControlShown(b,view))
            return deviceButtonRect(profile,b,screenWidth,screenHeight,view);
    }
    return {0,0,0,0};
}
// True when this view draws the analogue stick.
inline bool deviceStickDrawn(const DeviceControlProfile& profile, const DeviceControlView& view) {
    if(view.bare)return false;
    for(size_t i=0;i<profile.count;++i)
        if(profile.buttons[i].icon==DeviceControlIcon::stick && deviceControlShown(profile.buttons[i],view))return true;
    return false;
}
// The stick's knob travels this fraction of the well's width from its centre either way; its
// radius is deviceStickKnob of the well's width.
constexpr float deviceStickTravel=0.25f;
constexpr float deviceStickKnob=0.27f;
// True when a window point (device pixels) is on the stick's round well.
inline bool deviceStickGrab(const SDL_Rect& well, float x, float y) {
    if(well.w<=0)return false;
    return std::hypot(x-well.x-well.w*0.5f,y-well.y-well.h*0.5f)<=well.w*0.5f;
}
// True when a window point is on the knob at rest, where a tap pushes the stick in.
inline bool deviceStickKnobAt(const SDL_Rect& well, float x, float y) {
    if(well.w<=0)return false;
    return std::hypot(x-well.x-well.w*0.5f,y-well.y-well.h*0.5f)<=well.w*deviceStickKnob;
}
// True once a point held on the knob has moved far enough to be a drag rather than a press.
inline bool deviceStickDragged(const SDL_Rect& well, float x0, float y0, float x, float y) {
    return std::hypot(x-x0,y-y0)>std::max(2.f,well.w*0.08f);
}
// The stick held at a window point: its offset from the well's centre over the knob's travel,
// held to the unit circle, so a finger can leave the well and keep full deflection.
inline DeviceStick deviceStickAt(const SDL_Rect& well, float x, float y) {
    const float travel=std::max(1.f,well.w*deviceStickTravel);
    float dx=(x-well.x-well.w*0.5f)/travel,dy=(y-well.y-well.h*0.5f)/travel;
    const float length=std::hypot(dx,dy);
    if(length>1) {dx/=length;dy/=length;}
    return {dx,dy,true};
}
// A disc jog that turns, like the VZ90's: its jog up and down keys are the disc's upper and lower
// halves (bounds a half, shape the whole disc) round jog press, the hub. A tap on a half sends
// that key and the hub presses. A drag round the ring turns it one notch per deviceDialNotch,
// clockwise as jog down and anticlockwise as jog up. Frontends:
//   - deviceDialRect gives the disc in window pixels (w 0 for none) and deviceDialRing whether a
//     press is on its ring, outside the hub.
//   - A press on the ring sends nothing yet. Let go before deviceDialDragged: tap the key
//     deviceControlAt gives for the press point. Once dragged: keep the angle from
//     deviceDialAngle at the press, and on each move send one jog down (positive) or jog up
//     (negative) press and release per step deviceDialSteps returns.
//   - Add each step's deviceDialNotch to DeviceStick::dial (radians) to turn the drawn ring.
constexpr float deviceDialNotch=0.5235988f;  // 30 degrees, 12 notches a turn
inline bool deviceDialButton(const DeviceButton& b) {
    return (b.key==keyIdJogUp || b.key==keyIdJogDown) && b.shape.w>0 && b.shape.w==b.shape.h;
}
inline SDL_Rect deviceDialRect(const DeviceControlProfile& profile, int screenWidth, int screenHeight,
                               const DeviceControlView& view={}) {
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(!deviceDialButton(b) || !deviceControlShown(b,view))continue;
        DeviceButton disc=b;
        disc.bounds=b.shape;
        return deviceButtonRect(profile,disc,screenWidth,screenHeight,view);
    }
    return {0,0,0,0};
}
// The hub's radius as a fraction of the disc's.
constexpr float deviceDialHub=0.3f;
inline bool deviceDialRing(const SDL_Rect& disc, float x, float y) {
    if(disc.w<=0)return false;
    const float d=std::hypot(x-disc.x-disc.w*0.5f,y-disc.y-disc.h*0.5f);
    return d<=disc.w*0.5f && d>disc.w*0.5f*deviceDialHub;
}
inline float deviceDialAngle(const SDL_Rect& disc, float x, float y) {
    return std::atan2(y-disc.y-disc.h*0.5f,x-disc.x-disc.w*0.5f);
}
// True once a press on the ring has moved far enough round it to be a turn rather than a tap.
inline bool deviceDialDragged(const SDL_Rect& disc, float x0, float y0, float x, float y) {
    return std::hypot(x-x0,y-y0)>std::max(3.f,disc.w*0.08f);
}
// Whole notches turned from angle to the point, clockwise positive; angle moves on by them, so
// the part of a notch not yet turned carries to the next move.
inline int deviceDialSteps(const SDL_Rect& disc, float& angle, float x, float y) {
    const float pi=3.14159265f;
    float turn=deviceDialAngle(disc,x,y)-angle;
    while(turn>pi)turn-=2*pi;
    while(turn<-pi)turn+=2*pi;
    const int steps=int(turn/deviceDialNotch);
    angle+=steps*deviceDialNotch;
    return steps;
}
// Around in a landscape or square window, or with no window, below in a portrait one.
inline DeviceControlView deviceControlViewForWindow(const DeviceControlProfile& profile, DeviceControlView view,
                                                    int windowWidth, int windowHeight) {
    if(profile.panelWidth<=0)return view;
    // Nothing to put under the screen (the N-Gage's): always around.
    if(profile.height==0) {view.arrangement=DeviceControlArrangement::around;return view;}
    view.arrangement=windowWidth>0 && windowHeight>windowWidth ? DeviceControlArrangement::below
                                                               : DeviceControlArrangement::around;
    return view;
}
void drawDeviceLamp(SDL_Renderer* renderer, int x, int y, uint8_t colour);
// Draws the strip at deviceStripOrigin; a turned case's canvas is turned once it's painted. stickOnly
// paints just the patch round the analogue stick, over art already drawn with the same keys held.
void drawDeviceControls(SDL_Renderer* renderer, const DeviceControlProfile& profile,
                        int screenWidth, int screenHeight, float scale, DeviceKeyMask pressed,
                        const DeviceControlView& view={}, DeviceStick stick={}, bool stickOnly=false);

// Panels beside the screen: the TG50's side tab, or the Zodiac's two panels when around.
void drawDeviceSidebar(SDL_Renderer* renderer, const DeviceControlProfile& profile,
                       int screenWidth, int screenHeight, float scale, DeviceKeyMask pressed,
                       const DeviceControlView& view={}, DeviceStick stick={}, bool stickOnly=false);

// AlphaSmart Dana keyboard art, drawn below the 560x160 LCD at its width. Keys carry the
// physical names of dana_keyboard5.h; they have no KeyId and no bit in DeviceKeyMask.
// Geometry is in keyboard units: 600 wide, main keys on a 40 unit pitch, top row and arrow
// row on 34. Bounds are the whole cell a key hits in; the cap is drawn 2 units inside it.
enum class DanaKeyMark { none, tab, backspace, enter, up, down, left, right, command, apps };
struct DanaKeyArt {
    const char* name;
    SDL_Rect bounds;
    // White legends: the main one, and the shifted one printed above it.
    const char* legend;
    const char* upper;
    // Yellow function-layer legend.
    const char* second;
    DanaKeyMark mark;
    // Lighter cap colour of the top row.
    bool topRow = false;
};
struct DanaKeyboardArt {
    int width, height;
    const DanaKeyArt* keys;
    size_t count;
    // Dark well round the keys: the main block, and the arrow block below its right end.
    SDL_Rect well, arrowWell;
};
const DanaKeyboardArt& danaKeyboardArt();
// Art index of a physical key name, or -1.
inline int danaKeyArtIndex(std::string_view name) {
    const auto& art=danaKeyboardArt();
    for(size_t i=0;i<art.count;++i) if(name==art.keys[i].name) return int(i);
    return -1;
}
// Key under a point in keyboard units, or -1 in the gaps and on the body.
inline int danaKeyAt(float x, float y) {
    const auto& art=danaKeyboardArt();
    for(size_t i=0;i<art.count;++i) {
        const auto& r=art.keys[i].bounds;
        if(x>=r.x && x<r.x+r.w && y>=r.y && y<r.y+r.h) return int(i);
    }
    return -1;
}
// Held keys by art index, any number at once.
class DanaKeysHeld {
    std::bitset<128> held;
  public:
    bool Set(std::string_view name, bool down) {
        const int index=danaKeyArtIndex(name);
        if(index<0) return false;
        held.set(size_t(index),down);
        return true;
    }
    bool Held(size_t index) const { return index<held.size() && held.test(index); }
    size_t Count() const { return held.count(); }
    void Clear() { held.reset(); }
};
// Keyboard height in window pixels when drawn width pixels wide.
inline int danaKeyboardHeight(int width) {
    const auto& art=danaKeyboardArt();
    return int(std::lround(float(width)*art.height/art.width));
}
// Draws the keyboard into dest, scaled to its width; dest.h should be danaKeyboardHeight(dest.w).
void drawDanaKeyboard(SDL_Renderer* renderer, const SDL_Rect& dest, const DanaKeysHeld& held);
// The same cap and legend drawing with independently supplied compact bounds.
void drawDanaKeyCaps(SDL_Renderer* renderer,const SDL_Rect& dest,int width,int height,
                     const DanaKeyArt* keys,size_t count,const std::vector<bool>& held);

// The LCD with the keyboard below it, in one column as large as fits a view and centred.
// Portrait and landscape use the same column; the guest picture is never rotated. Without
// the keyboard the LCD fills the column alone.
struct DanaLayout { SDL_Rect screen, keyboard; };
inline DanaLayout danaLayout(int viewWidth, int viewHeight, bool keyboard) {
    const auto& art=danaKeyboardArt();
    const float perWidth=160.f/560+(keyboard ? float(art.height)/art.width : 0.f);
    const int width=std::max(0,std::min(viewWidth,int(std::floor(viewHeight/perWidth))));
    const int lcd=int(std::lround(width*160.f/560));
    const int below=keyboard ? danaKeyboardHeight(width) : 0;
    const int x=(viewWidth-width)/2,y=(viewHeight-lcd-below)/2;
    return {{x,y,width,lcd},{x,y+lcd,keyboard ? width : 0,below}};
}
// Psion Revo family art: the clamshell's lid with the LCD inside the touch panel, the printed icon
// bar left of and below the LCD, and the keyboard half below with its red charge light. Keys have no
// KeyId; they carry the Windermere keyboard matrix (KSCAN column, port A row bit). Silkscreen icons
// have row and column -1: taps on them reach the guest as pen input at digitiser coordinates
// (revoPenPoint), and EPOC turns them into its own keys. The Series 5mx family (the 5mx, the
// Ericsson MC218 and the German 5mx Pro) has its own wider art with the same key names and matrix
// places, plus the three recorder buttons on the lid.
// Key legends: UK on the Revo and Revo Plus, US on the Mako and the 618c; the 5mx's UK set, the
// MC218's (the 5mx's legends, its own icon names) and the German 5mx Pro's. The Series 5's UK,
// German, Italian and Dutch sets, the Osaris's English and French and the Geofox One's UK and US.
// Their keys carry the device's own keyboard matrix (column, row); see the art tables. The Series 7
// and netBook's UK set, and the netPad's landscape and portrait keys (no legends).
enum class RevoLegends { uk, us, series5mx, mc218, german, series5, series5German, series5Italian, series5Dutch,
                         osaris, osarisFrench, geofox, geofoxUs, series7, netPad, netPadPortrait };
// lid holds the 5mx's recorder buttons and the netPad's keys, in lid units.
enum class RevoPart { keyboard, silkscreen, lid };
enum class RevoMark { none, enter, del, up, down, left, right, fn,
                      menu, clipboard, infrared, zoomIn, zoomOut,
                      system, contacts, agenda, email, phone, time, calc, jotter, extras,
                      word, sheet, desktop, calendar, message, internet,
                      shift, tab, record, play, stop,
                      data, sketch, filer, backlight, power,
                      app, contrast, keyboard, notify };
struct RevoKeyArt {
    const char* name;
    RevoPart part;
    // Keyboard keys in keyboard units, silkscreen icons in digitiser units, lid buttons in lid units
    // (RevoGeometry).
    SDL_Rect bounds;
    // Enter's lower half in the row below, w 0 for other keys.
    SDL_Rect lower;
    // The main legend, the shifted one printed above it and the Fn one printed below it. On a
    // silkscreen icon, legend is its printed name.
    const char* legend;
    const char* upper;
    const char* fn;
    RevoMark mark;
    int row, column;
};
struct RevoArt {
    const RevoKeyArt* keys;
    size_t count;
};
const RevoArt& revoArt(RevoLegends legends);
// An icon's printed name: its legend, or on the 618c the Traditional Chinese name the icon bar
// carries (UTF-8, drawn from CjkGlyphs.h). Empty for the icons left of the LCD on the 618c.
const char* revoIconName(RevoVariant variant, const RevoKeyArt& key);
inline bool revoFiveMxPro(RevoVariant variant) {
    return variant == RevoVariant::series5mxPro || variant == RevoVariant::series5mxProEnglish;
}
inline bool revoFiveMx(RevoVariant variant) {
    return variant==RevoVariant::series5mx || variant==RevoVariant::mc218 || revoFiveMxPro(variant);
}
inline bool revoFiveMx(RevoLegends legends) {
    return legends==RevoLegends::series5mx || legends==RevoLegends::mc218 || legends==RevoLegends::german;
}
// Bodies that share art: the Revo's, the 5mx's, the Series 5's (the 5mx's body and keyboard, its
// own lid), the Osaris's, the Geofox One's, the Series 7's (and netBook's) and the netPad's in
// landscape and portrait.
enum class RevoFamily { revo, fiveMx, series5, osaris, geofox, series7, netPad, netPadPortrait };
inline RevoFamily revoFamily(RevoVariant variant) {
    switch(variant) {
        case RevoVariant::series7: case RevoVariant::netBook: return RevoFamily::series7;
        case RevoVariant::netPad: return RevoFamily::netPad;
        case RevoVariant::netPadPortrait: return RevoFamily::netPadPortrait;
        case RevoVariant::series5: case RevoVariant::series5German: case RevoVariant::series5Italian:
        case RevoVariant::series5Dutch: return RevoFamily::series5;
        case RevoVariant::osaris: case RevoVariant::osarisFrench: return RevoFamily::osaris;
        case RevoVariant::geofox: case RevoVariant::geofoxUs: return RevoFamily::geofox;
        default: return revoFiveMx(variant) ? RevoFamily::fiveMx : RevoFamily::revo;
    }
}
inline RevoFamily revoFamily(RevoLegends legends) {
    switch(legends) {
        case RevoLegends::series7: return RevoFamily::series7;
        case RevoLegends::netPad: return RevoFamily::netPad;
        case RevoLegends::netPadPortrait: return RevoFamily::netPadPortrait;
        case RevoLegends::series5: case RevoLegends::series5German: case RevoLegends::series5Italian:
        case RevoLegends::series5Dutch: return RevoFamily::series5;
        case RevoLegends::osaris: case RevoLegends::osarisFrench: return RevoFamily::osaris;
        case RevoLegends::geofox: case RevoLegends::geofoxUs: return RevoFamily::geofox;
        default: return revoFiveMx(legends) ? RevoFamily::fiveMx : RevoFamily::revo;
    }
}
inline bool revoHasRecorder(RevoVariant variant) {
    const auto family = revoFamily(variant);
    return family == RevoFamily::fiveMx || family == RevoFamily::series5;
}
inline RevoLegends revoDefaultLegends(RevoVariant variant) {
    switch(variant) {
        case RevoVariant::revo: case RevoVariant::revoPlus: return RevoLegends::uk;
        case RevoVariant::series5mx: case RevoVariant::series5mxProEnglish: return RevoLegends::series5mx;
        case RevoVariant::mc218: return RevoLegends::mc218;
        case RevoVariant::series5mxPro: return RevoLegends::german;
        case RevoVariant::series5: return RevoLegends::series5;
        case RevoVariant::series5German: return RevoLegends::series5German;
        case RevoVariant::series5Italian: return RevoLegends::series5Italian;
        case RevoVariant::series5Dutch: return RevoLegends::series5Dutch;
        case RevoVariant::osaris: return RevoLegends::osaris;
        case RevoVariant::osarisFrench: return RevoLegends::osarisFrench;
        case RevoVariant::geofox: return RevoLegends::geofox;
        case RevoVariant::geofoxUs: return RevoLegends::geofoxUs;
        case RevoVariant::series7: case RevoVariant::netBook: return RevoLegends::series7;
        case RevoVariant::netPad: return RevoLegends::netPad;
        case RevoVariant::netPadPortrait: return RevoLegends::netPadPortrait;
        default: return RevoLegends::us;
    }
}
// A family's sizes. Lid units: one is an LCD pixel; the touch panel (the digitiser) sits in the
// bezel at panelX, panelY, the LCD at lcdX, lcdY in the digitiser, as the ROM's HAL gives it.
// Keyboard units the same size, the keyboard half bodyWidth wide.
struct RevoGeometry {
    int bodyWidth, lidHeight, keyboardHeight;
    int digitiserWidth, digitiserHeight;
    int panelX, panelY, lcdX, lcdY, lcdWidth, lcdHeight;
    // The charge light's window on the keyboard half, left of Q, in keyboard units; w 0 for none.
    SDL_Rect chargeLight;
    // What's left of the lid with the keyboard hidden, in lid units: the touch panel with its
    // printed icon bar and names, none of the bezel or hinge round it.
    SDL_Rect hidden;
};
// The Revo's: the icon names are printed under the panel. The keyboard half is 0.45 of the body's
// width, with near-square keys 45 units apart in rows.
constexpr RevoGeometry revoGeometryRevo{551,246,248,527,208,12,12,45,5,480,160,{16,56,9,30},{12,12,527,224}};
// The 5mx's: the panel is 695x280 (MAME's psion5mx), names printed on the icon bar; the recorder
// buttons sit in the top bezel, so the side bezels are equal.
constexpr RevoGeometry revoGeometryFiveMx{723,324,292,695,280,14,28,45,5,640,240,{20,67,9,32},{14,28,695,280}};
// The Series 5's: the 5mx's, with the bar's names printed on the bezel under the panel.
constexpr RevoGeometry revoGeometrySeries5{723,324,292,695,280,14,28,45,5,640,240,{20,67,9,32},{14,28,695,294}};
// The Osaris's: a 440x200 panel, the 320x200 LCD between five printed zones on each side, the
// Revo's keyboard and a slim hinge barrel under the panel. No charge light.
constexpr RevoGeometry revoGeometryOsaris{551,252,248,440,200,55,32,60,0,320,200,{0,0,0,0},{55,32,440,200}};
// The Geofox One's: no touch panel, so the "panel" is the 640x320 LCD (taps drive the pointer);
// the keyboard half holds the app keys, touchpad, keypad and the full keyboard.
constexpr RevoGeometry revoGeometryGeofox{780,384,446,640,320,70,40,0,0,640,320,{0,0,0,0},{70,40,640,320}};
// The Series 7's and netBook's: no bezel. The 783x480 touch panel is the ADC's whole span under the
// ROM's calibration (psion7_board.h): the printed strip left of the 640x480 LCD is 81 wide, the
// one right of it 62. The keyboard deck below is as wide as the panel.
constexpr RevoGeometry revoGeometrySeries7{783,480,326,783,480,0,0,81,0,640,480,{0,0,0,0},{0,0,783,480}};
// The netPad's in landscape: the panel is the 640x240 LCD and the 43-wide printed command column
// right of it (touch x 640 to 682, netpad_board.h). The body round it has a rubber grip at each end
// standing a little above and below the middle, the navigation disc on the left grip and the two
// function keys in the band under the LCD. All of it is the lid; there's no keyboard half.
constexpr RevoGeometry revoGeometryNetPad{833,340,0,683,240,110,16,0,0,640,240,{0,0,0,0},{110,16,683,240}};
// The same turned a quarter left: the command column on top, the disc below the LCD and the
// function keys down the right.
constexpr RevoGeometry revoGeometryNetPadPortrait{340,833,0,240,683,16,40,0,43,240,640,{0,0,0,0},{16,40,240,683}};
// The Geofox One's touchpad in keyboard units: its recessed frame and the pad inside it.
constexpr SDL_Rect revoGeofoxTouchpadFrame{256,30,260,140}, revoGeofoxTouchpad{264,37,244,126};
inline const RevoGeometry& revoGeometry(RevoFamily family) {
    switch(family) {
        case RevoFamily::fiveMx: return revoGeometryFiveMx;
        case RevoFamily::series5: return revoGeometrySeries5;
        case RevoFamily::osaris: return revoGeometryOsaris;
        case RevoFamily::geofox: return revoGeometryGeofox;
        case RevoFamily::series7: return revoGeometrySeries7;
        case RevoFamily::netPad: return revoGeometryNetPad;
        case RevoFamily::netPadPortrait: return revoGeometryNetPadPortrait;
        default: return revoGeometryRevo;
    }
}
inline const RevoGeometry& revoGeometry(RevoVariant variant) {return revoGeometry(revoFamily(variant));}
inline const RevoGeometry& revoGeometry(RevoLegends legends) {return revoGeometry(revoFamily(legends));}
constexpr int revoBodyWidth=revoGeometryRevo.bodyWidth, revoLidHeight=revoGeometryRevo.lidHeight,
              revoKeyboardHeight=revoGeometryRevo.keyboardHeight;
constexpr int revoDigitiserWidth=revoGeometryRevo.digitiserWidth, revoDigitiserHeight=revoGeometryRevo.digitiserHeight;
constexpr int revoPanelX=revoGeometryRevo.panelX, revoPanelY=revoGeometryRevo.panelY,
              revoLcdX=revoGeometryRevo.lcdX, revoLcdY=revoGeometryRevo.lcdY;
constexpr SDL_Rect revoChargeLight=revoGeometryRevo.chargeLight;
inline int revoKeyIndex(RevoLegends legends, std::string_view name) {
    const auto& art=revoArt(legends);
    for(size_t i=0;i<art.count;++i) if(name==art.keys[i].name) return int(i);
    return -1;
}
// Held keys and icons by art index (the same in every legend set of a family), any number at once.
class RevoKeysHeld {
    std::bitset<128> held;
    RevoLegends legends;
  public:
    explicit RevoKeysHeld(RevoLegends legends=RevoLegends::uk) : legends(legends) {}
    bool Set(std::string_view name, bool down) {
        const int index=revoKeyIndex(legends,name);
        if(index<0) return false;
        held.set(size_t(index),down);
        return true;
    }
    bool Held(size_t index) const { return index<held.size() && held.test(index); }
    size_t Count() const { return held.count(); }
    void Clear() { held.reset(); }
};
// Window rectangles: the whole body, the lid, the touch panel, the LCD inside it and the
// keyboard half (w 0 when hidden), and the variant whose art and sizes they're for. With the
// keyboard hidden the body is the geometry's hidden part and the lid runs past it.
struct RevoLayout {
    SDL_Rect body, lid, panel, screen, keyboard;
    RevoVariant variant{RevoVariant::revo};
};
// The part of the art that's shown, in lid units.
inline SDL_Rect revoShownRect(bool keyboard, RevoVariant variant) {
    const auto& g=revoGeometry(variant);
    return keyboard ? SDL_Rect{0,0,g.bodyWidth,g.lidHeight+g.keyboardHeight} : g.hidden;
}
// As large as fits the view, centred; the LCD keeps its shape.
inline RevoLayout revoLayout(int viewWidth, int viewHeight, bool keyboard, RevoVariant variant=RevoVariant::revo) {
    const auto& g=revoGeometry(variant);
    const SDL_Rect shown=revoShownRect(keyboard,variant);
    const float k=std::max(0.f,std::min(viewWidth/float(shown.w),viewHeight/float(shown.h)));
    const int w=int(std::floor(shown.w*k)),h=int(std::floor(shown.h*k));
    const int x=(viewWidth-w)/2,y=(viewHeight-h)/2;
    auto at=[&](float ux,float uy,float uw,float uh) {
        const int x0=x+int(std::lround((ux-shown.x)*k)),y0=y+int(std::lround((uy-shown.y)*k));
        return SDL_Rect{x0,y0,x+int(std::lround((ux-shown.x+uw)*k))-x0,y+int(std::lround((uy-shown.y+uh)*k))-y0};
    };
    RevoLayout l{};
    l.variant=variant;
    l.body={x,y,w,h};
    l.lid=at(0,0,g.bodyWidth,g.lidHeight);
    l.panel=at(g.panelX,g.panelY,g.digitiserWidth,g.digitiserHeight);
    l.screen=at(g.panelX+g.lcdX,g.panelY+g.lcdY,g.lcdWidth,g.lcdHeight);
    l.keyboard=keyboard ? SDL_Rect{x,l.lid.y+l.lid.h,w,y+h-(l.lid.y+l.lid.h)} : SDL_Rect{x,y+h,0,0};
    return l;
}
// A rectangle of a part in window pixels, w 0 when the part isn't shown.
inline SDL_Rect revoScaledRect(const RevoLayout& layout, RevoPart part, const SDL_Rect& b) {
    const auto& g=revoGeometry(layout.variant);
    const SDL_Rect& d=part==RevoPart::keyboard ? layout.keyboard : part==RevoPart::lid ? layout.lid : layout.panel;
    // The lid's buttons go with its bezel when the keyboard is hidden.
    if(d.w<=0 || b.w<=0 || (part==RevoPart::lid && layout.keyboard.w<=0))return {0,0,0,0};
    const float kx=float(d.w)/(part==RevoPart::silkscreen ? g.digitiserWidth : g.bodyWidth);
    const float ky=float(d.h)/(part==RevoPart::keyboard ? g.keyboardHeight : part==RevoPart::lid ? g.lidHeight : g.digitiserHeight);
    const int x0=d.x+int(std::lround(b.x*kx)),y0=d.y+int(std::lround(b.y*ky));
    return {x0,y0,d.x+int(std::lround((b.x+b.w)*kx))-x0,d.y+int(std::lround((b.y+b.h)*ky))-y0};
}
inline SDL_Rect revoKeyRect(const RevoLayout& layout, const RevoKeyArt& key) {
    return revoScaledRect(layout,key.part,key.bounds);
}
inline SDL_Rect revoKeyLowerRect(const RevoLayout& layout, const RevoKeyArt& key) {
    return revoScaledRect(layout,key.part,key.lower);
}
// Key or icon under a window point, or -1 in the gaps, on the body and on the LCD.
inline int revoKeyAt(const RevoLayout& layout, int x, int y) {
    const auto& art=revoArt(revoDefaultLegends(layout.variant));
    const SDL_Point p{x,y};
    if(SDL_PointInRect(&p,&layout.screen))return -1;
    for(size_t i=0;i<art.count;++i) {
        const auto r=revoKeyRect(layout,art.keys[i]),lower=revoKeyLowerRect(layout,art.keys[i]);
        if((r.w>0 && SDL_PointInRect(&p,&r)) || (lower.w>0 && SDL_PointInRect(&p,&lower)))return int(i);
    }
    return -1;
}
// A window point on the touch panel (LCD and icon bar) in digitiser coordinates, false off it.
inline bool revoPenPoint(const RevoLayout& layout, int x, int y, int& penX, int& penY) {
    const auto& g=revoGeometry(layout.variant);
    const auto& d=layout.panel;
    if(d.w<=0 || x<d.x || y<d.y || x>=d.x+d.w || y>=d.y+d.h)return false;
    penX=std::min(g.digitiserWidth-1,int((x-d.x+0.5f)*g.digitiserWidth/d.w));
    penY=std::min(g.digitiserHeight-1,int((y-d.y+0.5f)*g.digitiserHeight/d.h));
    return true;
}
// Draws everything in a layout but the LCD. The indicator uses AttentionState's colour bits.
void drawRevoControls(SDL_Renderer* renderer, const RevoLayout& layout, RevoVariant variant,
                      const RevoKeysHeld& held, uint8_t light);
// The window at a scale: one lid unit is one LCD pixel, so the LCD is its pixel size times scale.
inline SDL_Point revoDeviceSize(bool keyboard, RevoVariant variant=RevoVariant::revo) {
    const SDL_Rect shown=revoShownRect(keyboard,variant);
    return {shown.w, shown.h};
}
inline RevoLayout revoDeviceLayout(bool keyboard, float scale = 1, RevoVariant variant=RevoVariant::revo) {
    const auto size = revoDeviceSize(keyboard, variant);
    return revoLayout(int(std::lround(size.x * scale)), int(std::lround(size.y * scale)), keyboard, variant);
}
// True for an entry of the Geofox One's tables (revoArt's own entries, not copies).
bool revoGeofoxKey(const RevoKeyArt& key);
// True for an entry of the Series 7's table, or the netPad's landscape or portrait table.
bool revoSeries7Key(const RevoKeyArt& key);
bool revoNetPadKey(const RevoKeyArt& key);
// A key's matrix KeyId, keyInvalid for a silkscreen icon or a key off the matrix. The Geofox One's
// 8x12 matrix uses its own KeyId range (geofoxKey), and its power switch has its own input.
// The Series 7's matrix is keyIdSeries7Keyboard + column * 8 + row (psion7_keys.h), On/Off its
// power input. The netPad's keys are FPGA bits (column 0, row the bit), as SocRevo::KeySpot.
inline KeyId revoArtKey(const RevoKeyArt& key) {
    if (revoSeries7Key(key)) {
        if (key.row < 0 || key.column < 0) return keyInvalid;
        if (key.column == 2 && key.row == 0) return keyIdPower;
        return KeyId(keyIdSeries7Keyboard + key.column * 8 + key.row);
    }
    if (revoNetPadKey(key)) {
        constexpr KeyId bits[] = {keyIdDown, keyIdRight, keyIdLeft, keyIdUp, keyIdFunction, keyIdBack, keyIdSelect};
        return key.row >= 0 && key.row < 7 ? bits[key.row] : keyInvalid;
    }
    if (revoGeofoxKey(key))
        return key.row >= 0 && key.column >= 0 ? geofoxKey(key.column, key.row) : keyIdPower;
    return key.row >= 0 && key.column >= 0 ? revoKey(key.column, key.row) : keyInvalid;
}
// A window point on the touch panel in the guest's pen coordinates (LCD pixels, past the LCD for the
// icon bar), false off the panel.
inline bool revoGuestPen(const RevoLayout& layout, int x, int y, int& penX, int& penY) {
    if (!revoPenPoint(layout, x, y, penX, penY)) return false;
    const auto& g = revoGeometry(layout.variant);
    penX -= g.lcdX;
    penY -= g.lcdY;
    return true;
}


// Sharp Zaurus SL-C3000 art. Clamshell: the 640x480 LCD with the bezel's hard icon strip on its
// right and the keyboard below. View style (screen swivelled and folded over the keyboard): the
// 480x640 LCD with the icon strip under it and the hinge edge's roller, OK and Cancel on its left.
// The guest's swivel switch picks the style. The hard icons have no keyboard matrix position.
enum class ZaurusPart { keyboard, icons, side };
enum class ZaurusMark { none, enter, backspace, up, down, left, right, ok, cancel, calendar, address, mail, home, menu,
                        dictionary, jogUp, jogDown, power };
struct ZaurusKeyArt {
    const char* name;
    ZaurusPart part;
    // In the part's units: the keyboard is 600x332 (the body's width, keys as measured on the
    // SL-C3000), the icon strip 480x64 as in view style (turned a quarter anticlockwise beside the
    // clamshell LCD), the side panel 52x704.
    SDL_Rect bounds;
    // Printed on the cap: the main legend, and the shifted one at its upper left.
    const char* legend;
    const char* upper;
    // Blue legend printed on the plate above the key.
    const char* blue;
    ZaurusMark mark;
    int row, column;
};
struct ZaurusArt {
    const ZaurusKeyArt* keys;
    size_t count;
};
const ZaurusArt& zaurusArt();
constexpr int zaurusKeyboardWidth=600, zaurusKeyboardHeight=332;
constexpr int zaurusIconsLength=480, zaurusIconsDepth=64, zaurusSideWidth=52;
inline KeyId zaurusArtKey(const ZaurusKeyArt& key, DeviceType5 device = deviceTypeSpitz) {
    if (key.mark == ZaurusMark::power) return keyIdPower;
    if (key.row < 0) return keyInvalid;
    if (!deviceTypeIsCorgi5(device)) return spitzKey(key.row, key.column);
    if (key.part == ZaurusPart::side) {
        switch (key.mark) {
            case ZaurusMark::ok: return corgiKey(7, 1);
            case ZaurusMark::cancel: return corgiKey(7, 2);
            case ZaurusMark::jogDown: return corgiKey(7, 3);
            case ZaurusMark::jogUp: return corgiKey(7, 4);
            default: return keyInvalid;
        }
    }
    const bool moved = (key.row == 4 && key.column == 9) || (key.row == 5 && key.column == 10);
    return corgiKey(key.row, key.column + moved);
}
inline int zaurusKeyIndex(std::string_view name) {
    const auto& art=zaurusArt();
    for(size_t i=0;i<art.count;++i) if(name==art.keys[i].name) return int(i);
    return -1;
}
// Held keys by art index, any number at once.
class ZaurusKeysHeld {
    std::bitset<128> held;
  public:
    bool Set(std::string_view name, bool down) {
        const int index=zaurusKeyIndex(name);
        if(index<0) return false;
        held.set(size_t(index),down);
        return true;
    }
    bool Held(size_t index) const { return index<held.size() && held.test(index); }
    void Set(size_t index, bool down) { held.set(index, down); }
    size_t Count() const { return held.count(); }
    void Clear() { held.reset(); }
};
// Window rectangles of the LCD and the parts shown with it, w 0 for a part not shown. The view
// style's side panel runs the LCD's and the icon strip's height together.
struct ZaurusLayout {
    ZaurusStyle style;
    SDL_Rect screen, icons, keyboard, side;
};
// As large as fits the view, centred.
inline ZaurusLayout zaurusLayout(int viewWidth, int viewHeight, ZaurusStyle style) {
    const bool clam=style==ZaurusStyle::clamshell;
    // Total size in LCD pixels.
    const float lcdW=clam ? 640.f : 480.f,lcdH=clam ? 480.f : 640.f;
    const float totalW=clam ? lcdW+zaurusIconsDepth : zaurusSideWidth+lcdW;
    const float totalH=clam ? lcdH+totalW*zaurusKeyboardHeight/zaurusKeyboardWidth : lcdH+zaurusIconsDepth;
    const float k=std::max(0.f,std::min(viewWidth/totalW,viewHeight/totalH));
    const int w=int(std::floor(totalW*k)),h=int(std::floor(totalH*k));
    const int x=(viewWidth-w)/2,y=(viewHeight-h)/2;
    ZaurusLayout l{style,{},{},{},{}};
    if(clam) {
        const int sw=int(std::lround(lcdW*k)),sh=int(std::lround(lcdH*k));
        l.screen={x,y,sw,sh};
        l.icons={x+sw,y,w-sw,sh};
        l.keyboard={x,y+sh,w,h-sh};
    } else {
        const int side=int(std::lround(zaurusSideWidth*k)),sh=int(std::lround(lcdH*k));
        l.side={x,y,side,h};
        l.screen={x+side,y,w-side,sh};
        l.icons={x+side,y+sh,w-side,h-sh};
    }
    return l;
}
inline ZaurusLayout zaurusDeviceLayout(int screenWidth, int screenHeight, ZaurusStyle style, float scale = 1) {
    const auto rect = [scale](int x, int y, int w, int h) {
        return SDL_Rect{int(x * scale), int(y * scale), int(w * scale), int(h * scale)};
    };
    if (style == ZaurusStyle::clamshell) {
        const int bodyWidth = screenWidth + zaurusIconsDepth;
        return {style, rect(0, 0, screenWidth, screenHeight),
                rect(screenWidth, (screenHeight - zaurusIconsLength) / 2, zaurusIconsDepth, zaurusIconsLength),
                rect(0, screenHeight, bodyWidth, bodyWidth * zaurusKeyboardHeight / zaurusKeyboardWidth), {}};
    }
    return {style, rect(zaurusSideWidth, 0, screenWidth, screenHeight),
            rect(zaurusSideWidth + (screenWidth - zaurusIconsLength) / 2, screenHeight, zaurusIconsLength, zaurusIconsDepth),
            {}, rect(0, 0, zaurusSideWidth, screenHeight + zaurusIconsDepth)};
}

inline SDL_Point deviceControlSize(const DeviceControlProfile& controls, int screenWidth, int screenHeight,
                                   const DeviceControlView& view) {
    if (view.zaurus && !view.bare) {
        const auto layout = zaurusDeviceLayout(screenWidth, screenHeight, *view.zaurus);
        return *view.zaurus == ZaurusStyle::clamshell
            ? SDL_Point{layout.keyboard.w, layout.keyboard.y + layout.keyboard.h}
            : SDL_Point{layout.screen.x + layout.screen.w, layout.side.h};
    }
    if (view.revo && !view.bare) return revoDeviceSize(view.keyboard, *view.revo);
    if (view.sibo && !view.bare) return siboDeviceSize(view.keyboard, *view.sibo);
    if (deviceCaseSideways(view)) return {screenWidth + deviceControlsWidth(controls, screenWidth, view), screenHeight};
    return {deviceControlsWidth(controls, screenWidth, view),
            screenHeight + deviceControlsHeight(controls, screenWidth, view)};
}

// A key's window rectangle in a layout, w 0 when its part isn't shown.
inline SDL_Rect zaurusKeyRect(const ZaurusLayout& layout, const ZaurusKeyArt& key) {
    const auto& b=key.bounds;
    auto scaled=[](const SDL_Rect& dest,float kx,float ky,float x,float y,float w,float h) {
        const int x0=dest.x+int(std::lround(x*kx)),y0=dest.y+int(std::lround(y*ky));
        return SDL_Rect{x0,y0,dest.x+int(std::lround((x+w)*kx))-x0,dest.y+int(std::lround((y+h)*ky))-y0};
    };
    switch(key.part) {
        case ZaurusPart::keyboard: {
            const auto& d=layout.keyboard;
            if(d.w<=0)return {0,0,0,0};
            return scaled(d,float(d.w)/zaurusKeyboardWidth,float(d.h)/zaurusKeyboardHeight,b.x,b.y,b.w,b.h);
        }
        case ZaurusPart::icons: {
            const auto& d=layout.icons;
            if(d.w<=0)return {0,0,0,0};
            if(layout.style==ZaurusStyle::view)
                return scaled(d,float(d.w)/zaurusIconsLength,float(d.h)/zaurusIconsDepth,b.x,b.y,b.w,b.h);
            // Turned a quarter anticlockwise: the strip's left end at the bottom.
            return scaled(d,float(d.w)/zaurusIconsDepth,float(d.h)/zaurusIconsLength,b.y,
                          zaurusIconsLength-b.x-b.w,b.h,b.w);
        }
        case ZaurusPart::side: {
            const auto& d=layout.side;
            if(d.w<=0)return {0,0,0,0};
            const float k=float(d.w)/zaurusSideWidth;
            return scaled(d,k,k,b.x,b.y,b.w,b.h);
        }
    }
    return {0,0,0,0};
}
// Key under a window point, or -1 in the gaps, on the body and on the LCD.
inline int zaurusKeyAt(const ZaurusLayout& layout, int x, int y) {
    const auto& art=zaurusArt();
    const SDL_Point p{x,y};
    for(size_t i=0;i<art.count;++i) {
        const auto r=zaurusKeyRect(layout,art.keys[i]);
        if(r.w>0 && SDL_PointInRect(&p,&r))return int(i);
    }
    return -1;
}
// Draws every part the layout shows except the LCD.
void drawZaurusControls(SDL_Renderer* renderer, const ZaurusLayout& layout, const ZaurusKeysHeld& held,
                        DeviceType5 device = deviceTypeSpitz);

// Printed silkscreen under the LCD. Taps on it reach the guest as pen input; these
// rectangles only place the artwork.
enum class SilkscreenIcon { home, menu, favorites, find, clock, brightness, letters, numbers, calc, contrast, hotSync, pilotApplications, service,
                            chinese, handwriting, zhuyin, dictionary };
// E2 and Zire 72: two Graffiti areas between full-height lines; the 68k Palms: one rounded box.
enum class SilkscreenStyle { e2, zire72, m515, iiix, m125, v, iiic, t415, m500, iii, zire31, pilot, pilotEarly, palmZ22, visor, visorPrism,
                             tungstenT, clieMono, acerS11, zire21, m130, i705, m520 };
struct SilkscreenButton {
    SDL_Rect bounds;
    const char* label;
    SilkscreenIcon icon;
};
struct DeviceSilkscreen {
    int width, height;
    const SilkscreenButton* buttons;
    size_t count;
    // Graffiti letter and number areas.
    SDL_Rect letters, numbers;
    SilkscreenStyle style{SilkscreenStyle::e2};
    // Silkscreen units per LCD pixel, as for the strip.
    int unit{1};
    // The Graffiti box is a filled dark grey pane on the panel, not only an outline (T615C).
    bool filledGraffiti{false};
    // The older Home, Menu and Find marks instead of Sony's own.
    bool plainMarks{false};
    // No name round each disc (some Pilots).
    bool unnamed{false};
    // Calc's fourth key is equals, not minus (N610C, N710C).
    bool calcEquals{false};
};
inline const DeviceSilkscreen& deviceSilkscreen(DeviceArt art) {
    // The E2 ROM's 'aslk' 19000 rectangles, in LCD pixels (twice the Palm OS
    // coordinates) from the top of the silkscreen. Menu, Find, abc and 123 run
    // past the 120 rows the digitizer reaches, as in the ROM.
    static const SilkscreenButton e2[] = {
        {{0,8,46,56}, "Home", SilkscreenIcon::home},
        {{0,68,46,56}, "Menu", SilkscreenIcon::menu},
        {{274,8,46,56}, "Favorites", SilkscreenIcon::favorites},
        {{274,68,46,56}, "Find", SilkscreenIcon::find},
        {{50,8,22,38}, "Clock", SilkscreenIcon::clock},
        {{250,8,22,38}, "Brightness", SilkscreenIcon::brightness},
        {{50,100,36,40}, "Letter keyboard", SilkscreenIcon::letters},
        {{236,100,36,40}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen e2Silkscreen{320,120,e2,std::size(e2),{54,4,124,112},{178,4,88,112}};
    // Zire 72: the NOR's 'aslk' 19000 (at 0x7c340), doubled from row 320 as for the E2.
    // Favorites and Find run to x 330 in the ROM; kept to the panel's width here.
    static const SilkscreenButton zire72[] = {
        {{0,4,46,56}, "Home", SilkscreenIcon::home},
        {{0,64,46,56}, "Menu", SilkscreenIcon::menu},
        {{276,8,44,56}, "Favorites", SilkscreenIcon::favorites},
        {{276,64,44,56}, "Find", SilkscreenIcon::find},
        {{46,4,22,38}, "Clock", SilkscreenIcon::clock},
        {{242,4,32,38}, "Brightness", SilkscreenIcon::brightness},
        {{46,92,36,40}, "Letter keyboard", SilkscreenIcon::letters},
        {{230,92,46,40}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen zire72Silkscreen{320,120,zire72,std::size(zire72),{54,4,124,132},{178,4,88,132},
                                                   SilkscreenStyle::zire72};
    // m515: 'silk' 10002 of the ROM's device resources (clock and brightness), in units of half
    // an LCD pixel from row 160, so Palm OS coordinates doubled as above. Home and Menu start at
    // x -6 and Calc and Find run to 324 in the ROM; kept to the panel's width here.
    static const SilkscreenButton m515[] = {
        {{0,6,42,54}, "Home", SilkscreenIcon::home},
        {{0,62,42,56}, "Menu", SilkscreenIcon::menu},
        {{280,6,40,60}, "Calc", SilkscreenIcon::calc},
        {{280,62,40,76}, "Find", SilkscreenIcon::find},
        {{44,6,22,38}, "Clock", SilkscreenIcon::clock},
        {{254,6,22,38}, "Brightness", SilkscreenIcon::brightness},
        {{44,92,28,46}, "Letter keyboard", SilkscreenIcon::letters},
        {{248,88,30,50}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen m515Silkscreen{320,120,m515,std::size(m515),{54,8,124,112},{178,8,88,112},
                                                 SilkscreenStyle::m515,2};
    // IIIx: System 'silk' 10000 of the ROM, doubled from row 160 as for the m515.
    static const SilkscreenButton iiix[] = {
        {{0,8,54,56}, "Home", SilkscreenIcon::home},
        {{0,64,54,56}, "Menu", SilkscreenIcon::menu},
        {{266,8,54,56}, "Calc", SilkscreenIcon::calc},
        {{266,64,54,56}, "Find", SilkscreenIcon::find},
        {{54,92,36,28}, "Letter keyboard", SilkscreenIcon::letters},
        {{230,92,36,28}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen iiixSilkscreen{320,120,iiix,std::size(iiix),{54,8,124,112},{178,8,88,112},
                                                 SilkscreenStyle::iiix,2};
    // m125: 'silk' 10000 of the ROM's DeviceResources (clock and contrast), doubled from row 160 as
    // for the m515. Home and Menu start at x -6 in the ROM; kept to the panel's width here.
    static const SilkscreenButton m125[] = {
        {{0,6,42,54}, "Home", SilkscreenIcon::home},
        {{0,62,42,56}, "Menu", SilkscreenIcon::menu},
        {{274,6,44,60}, "Calc", SilkscreenIcon::calc},
        {{274,62,44,76}, "Find", SilkscreenIcon::find},
        {{44,6,22,38}, "Clock", SilkscreenIcon::clock},
        {{254,6,22,38}, "Contrast", SilkscreenIcon::contrast},
        {{44,92,28,46}, "Letter keyboard", SilkscreenIcon::letters},
        {{242,88,30,50}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen m125Silkscreen{320,120,m125,std::size(m125),{54,8,124,112},{178,8,88,112},
                                                 SilkscreenStyle::m125,2};
    // V and Vx: the IIIx's table, the same in the Vx 4.1 ROM; printed like the m125's.
    static const DeviceSilkscreen vSilkscreen{320,120,iiix,std::size(iiix),{54,8,124,112},{178,8,88,112},
                                              SilkscreenStyle::v,2};
    // m500 and WorkPad c500: 'silk' 10000 of the ROM's DeviceResources (clock and contrast), the
    // m515's rectangles with contrast in place of brightness, printed light with dark icons. The
    // c500 ROM's table is the same.
    static const SilkscreenButton m500[] = {
        {{0,6,42,54}, "Home", SilkscreenIcon::home},
        {{0,62,42,56}, "Menu", SilkscreenIcon::menu},
        {{280,6,40,60}, "Calc", SilkscreenIcon::calc},
        {{280,62,40,76}, "Find", SilkscreenIcon::find},
        {{44,6,22,38}, "Clock", SilkscreenIcon::clock},
        {{254,6,22,38}, "Contrast", SilkscreenIcon::contrast},
        {{44,92,28,46}, "Letter keyboard", SilkscreenIcon::letters},
        {{248,88,30,50}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen m500Silkscreen{320,120,m500,std::size(m500),{54,8,124,112},{178,8,88,112},
                                                 SilkscreenStyle::m500,2};
    // m505: 'silk' 10000 of the ROM's DeviceResources, the m125's rectangles with clock
    // and contrast, printed like the m515's.
    static const DeviceSilkscreen m505Silkscreen{320,120,m125,std::size(m125),{54,8,124,112},{178,8,88,112},
                                                 SilkscreenStyle::m515,2};
    // m520: the ROM has the m505's table on a 320-wide screen. Its upper right key sends Calc and is printed as a
    // star, and its contrast corner as a sun.
    static const SilkscreenButton m520[] = {
        {{0,6,42,54}, "Home", SilkscreenIcon::home},
        {{0,62,42,56}, "Menu", SilkscreenIcon::menu},
        {{274,6,44,60}, "Calculator", SilkscreenIcon::favorites},
        {{274,62,44,76}, "Find", SilkscreenIcon::find},
        {{44,6,22,38}, "Clock", SilkscreenIcon::clock},
        {{254,6,22,38}, "Brightness", SilkscreenIcon::brightness},
        {{44,92,28,46}, "Letter keyboard", SilkscreenIcon::letters},
        {{242,88,30,50}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen m520Silkscreen{320,120,m520,std::size(m520),{54,8,124,112},{178,8,88,112},
                                                 SilkscreenStyle::m520,1};
    // m130: the m125's, printed light on black.
    static const DeviceSilkscreen m130Silkscreen=[] {auto s=m125Silkscreen;s.style=SilkscreenStyle::m130;return s;}();
    // IIIc: the IIIx's table, the same in the IIIc ROM, printed light on dark.
    static const DeviceSilkscreen iiicSilkscreen{320,120,iiix,std::size(iiix),{54,8,124,112},{178,8,88,112},
                                                 SilkscreenStyle::iiic,2};
    // Palm III: the IIIx's table. The 3.0 ROM's pen button list (EvtGetPenBtnList) has the same Home,
    // Menu, Calc and Find, EvtSysInit the same writing area (27,164,106,56), and GrfProcessStroke
    // splits it at x 89 and opens the keyboards on taps below y 206 left of x 45 and right of x 115.
    // Printed on a mint panel, with the Applications arrow for Home and a label round each disc.
    static const DeviceSilkscreen palmIIISilkscreen{320,120,iiix,std::size(iiix),{54,8,124,112},{178,8,88,112},
                                                    SilkscreenStyle::iii,2};
    // T415: the ROM's SilkScreenVenice 'silk' 10000 (19000 is the same), doubled from row 160 into
    // LCD pixels under the 320x320 screen. Calc and Find run to x 326 in the ROM; kept to the
    // panel's width here. The contrast spot is key 0x123 at the bottom left; the panel ends at
    // Palm OS row 224, just below the lowest rectangle.
    static const SilkscreenButton t415[] = {
        {{0,16,34,40}, "Home", SilkscreenIcon::home},
        {{0,66,34,38}, "Menu", SilkscreenIcon::menu},
        {{286,16,34,40}, "Calc", SilkscreenIcon::calc},
        {{286,72,34,40}, "Find", SilkscreenIcon::find},
        {{54,106,22,18}, "Letter keyboard", SilkscreenIcon::letters},
        {{252,108,22,18}, "Number keyboard", SilkscreenIcon::numbers},
        {{0,110,4,16}, "Contrast", SilkscreenIcon::contrast},
    };
    static const DeviceSilkscreen t415Silkscreen{320,128,t415,std::size(t415),{52,16,122,106},{174,16,94,108},
                                                 SilkscreenStyle::t415,1};
    // Zire 31: the NOR's 'aslk' (at 0x7f0c0), in units of half an LCD pixel from row 160, 64 rows
    // deep. HotSync and Find run to x 162 in the ROM and the keyboards to row 228; kept to the
    // panel here.
    static const SilkscreenButton zire31[] = {
        {{0,4,48,60}, "Home", SilkscreenIcon::home},
        {{0,64,48,64}, "Menu", SilkscreenIcon::menu},
        {{276,4,44,60}, "HotSync", SilkscreenIcon::hotSync},
        {{276,64,44,64}, "Find", SilkscreenIcon::find},
        {{48,4,24,22}, "Clock", SilkscreenIcon::clock},
        {{252,4,24,22}, "Display", SilkscreenIcon::contrast},
        {{48,108,32,28}, "Letter keyboard", SilkscreenIcon::letters},
        {{244,108,32,28}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen zire31Silkscreen{320,128,zire31,std::size(zire31),{54,4,124,112},{178,4,88,112},
                                                   SilkscreenStyle::zire31,2};
    // Palm Z22's aslk rectangles, doubled from Palm coordinates with row 160 as the origin.
    static const SilkscreenButton palmZ22[] = {
        {{4,10,40,40}, "Home", SilkscreenIcon::home},
        {{4,68,40,40}, "Menu", SilkscreenIcon::menu},
        {{272,10,40,40}, "HotSync", SilkscreenIcon::hotSync},
        {{272,68,40,40}, "Find", SilkscreenIcon::find},
        {{52,10,30,30}, "Clock", SilkscreenIcon::clock},
        {{244,10,20,30}, "Display", SilkscreenIcon::contrast},
        {{48,96,30,36}, "Letter keyboard", SilkscreenIcon::letters},
        {{236,96,30,36}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen palmZ22Silkscreen{320,136,palmZ22,std::size(palmZ22),{50,16,126,118},{176,16,96,118},
                                                    SilkscreenStyle::palmZ22,2};
    // Pilot Professional: the ROM's pen button list (at 0x1da8e) has the IIIx's rectangles, with
    // Applications in place of Home. The keyboard areas are the IIIx's too.
    static const SilkscreenButton pilot[] = {
        {{0,8,54,56}, "Applications", SilkscreenIcon::pilotApplications},
        {{0,64,54,56}, "Menu", SilkscreenIcon::menu},
        {{266,8,54,56}, "Calculator", SilkscreenIcon::calc},
        {{266,64,54,56}, "Find", SilkscreenIcon::find},
        {{54,92,36,28}, "Letter keyboard", SilkscreenIcon::letters},
        {{230,92,36,28}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen pilotSilkscreen{320,120,pilot,std::size(pilot),{54,8,124,112},{178,8,88,112},
                                                  SilkscreenStyle::pilot,2};
    // OS 1.0 opens the keyboard from Edit. The original silkscreen has only the four side buttons.
    static const DeviceSilkscreen pilotEarlySilkscreen{320,120,pilot,4,{54,8,124,112},{178,8,88,112},
                                                       SilkscreenStyle::pilotEarly,2};
    // T615C: its own SilkScreenVenice 'silk' 10000, doubled from row 160 as for the T415, with
    // Brightness (key 0x122) at the bottom left in place of Contrast. The panel ends at Palm OS row
    // 220, below the lowest rectangle (216).
    static const SilkscreenButton t615c[] = {
        {{0,14,40,40}, "Home", SilkscreenIcon::home},
        {{2,66,38,40}, "Menu", SilkscreenIcon::menu},
        {{280,14,40,40}, "Calc", SilkscreenIcon::calc},
        {{280,66,40,40}, "Find", SilkscreenIcon::find},
        {{56,94,16,18}, "Letter keyboard", SilkscreenIcon::letters},
        {{246,94,16,18}, "Number keyboard", SilkscreenIcon::numbers},
        {{0,94,4,18}, "Brightness", SilkscreenIcon::brightness},
    };
    static const DeviceSilkscreen t615cSilkscreen{320,120,t615c,std::size(t615c),{54,14,118,94},{174,14,88,94},
                                                  SilkscreenStyle::t415,1,true};
    // N710C: the 4.1 ROM's own 'silk' 10000, doubled from row 160, printed like the T415's with the
    // Brightness spot (key 0x122) under Menu. abc and 123 sit below the writing area, at Palm OS
    // row 220, and the panel ends at row 232, just below them.
    static const SilkscreenButton n710c[] = {
        {{8,10,38,38}, "Home", SilkscreenIcon::home},
        {{8,64,38,40}, "Menu", SilkscreenIcon::menu},
        {{272,10,38,38}, "Calc", SilkscreenIcon::calc},
        {{272,64,38,40}, "Find", SilkscreenIcon::find},
        {{52,120,24,22}, "Letter keyboard", SilkscreenIcon::letters},
        {{256,120,20,22}, "Number keyboard", SilkscreenIcon::numbers},
        {{8,108,16,16}, "Brightness", SilkscreenIcon::brightness},
    };
    static const DeviceSilkscreen n710cSilkscreen{320,144,n710c,std::size(n710c),{54,10,116,112},{174,10,90,112},
                                                  SilkscreenStyle::t415,1,false,false,false,true};
    // Visor, Visor Deluxe and Visor Solo: the 3.1H ROMs' pen button list (Home, Menu, Calc and Find,
    // as the IIIx's) and the Visor 3.52 ROM's 'silk' table, which adds abc, 123 and four 6x6 corner
    // spots (0x1600-0x1603); only the lower left one, contrast, is printed. Doubled from row 160.
    // Printed straight on the light panel: no discs, the side columns closed by full-height lines.
    static const SilkscreenButton visor[] = {
        {{0,8,54,56}, "Home", SilkscreenIcon::home},
        {{0,64,54,56}, "Menu", SilkscreenIcon::menu},
        {{266,8,54,56}, "Calc", SilkscreenIcon::calc},
        {{266,64,54,56}, "Find", SilkscreenIcon::find},
        {{54,92,36,28}, "Letter keyboard", SilkscreenIcon::letters},
        {{230,92,36,28}, "Number keyboard", SilkscreenIcon::numbers},
        {{0,108,12,12}, "Contrast", SilkscreenIcon::contrast},
    };
    static const DeviceSilkscreen visorSilkscreen{320,120,visor,std::size(visor),{54,8,124,112},{178,8,88,112},
                                                  SilkscreenStyle::visor,2};
    // The Platinum, Neo, Pro and Edge ROMs carry the same table as resource 19000; the Neo, Pro and
    // Edge add variants with the cells moved by a pixel or two. The Prism's ROM has only that table
    // and its glass is the same print in a bluer grey on a cooler panel.
    static const DeviceSilkscreen visorPrismSilkscreen{320,120,visor,std::size(visor),{54,8,124,112},{178,8,88,112},
                                                       SilkscreenStyle::visorPrism,2};
    // Tungsten T and T2: the DAL's 'aslk' 19000 (the same in both), doubled from row 160. The upper
    // right key sends the Calc key, which Preferences can reassign; it's printed as a star.
    static const SilkscreenButton tungstenT[] = {
        {{0,8,54,56}, "Home", SilkscreenIcon::home},
        {{0,64,54,56}, "Menu", SilkscreenIcon::menu},
        {{266,8,54,56}, "Calculator", SilkscreenIcon::favorites},
        {{266,64,54,56}, "Find", SilkscreenIcon::find},
        {{44,6,22,38}, "Clock", SilkscreenIcon::clock},
        {{254,6,22,38}, "Brightness", SilkscreenIcon::brightness},
        {{54,92,36,28}, "Letter keyboard", SilkscreenIcon::letters},
        {{230,92,36,28}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen tungstenTSilkscreen{320,120,tungstenT,std::size(tungstenT),{54,8,124,112},{178,8,88,112},
                                                      SilkscreenStyle::tungstenT};
    // Zire 21 (160x160): its DAL's 'aslk' 19000 is the Tungsten T's byte for byte, here at 2 units
    // per pixel. It has no backlight, so the upper right spot is printed as contrast. Pale panel,
    // dark discs with light glyphs.
    static const SilkscreenButton zire21[] = {
        {{0,8,54,56}, "Home", SilkscreenIcon::home},
        {{0,64,54,56}, "Menu", SilkscreenIcon::menu},
        {{266,8,54,56}, "Calculator", SilkscreenIcon::favorites},
        {{266,64,54,56}, "Find", SilkscreenIcon::find},
        {{44,6,22,38}, "Clock", SilkscreenIcon::clock},
        {{254,6,22,38}, "Contrast", SilkscreenIcon::contrast},
        {{54,92,36,28}, "Letter keyboard", SilkscreenIcon::letters},
        {{230,92,36,28}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen zire21Silkscreen{320,120,zire21,std::size(zire21),{54,8,124,112},{178,8,88,112},
                                                   SilkscreenStyle::zire21,2};
    // CLIE PEG-S300, S320 and S360 (160x160): the ROMs' SilkScreen 'silk' 19000 (the same in all
    // three), doubled from row 160. Contrast (key 0x123) is the spot at the bottom left; the panel
    // ends at Palm OS row 236, below it. Printed dark on a pale panel.
    static const SilkscreenButton clieS3xx[] = {
        {{4,22,40,40}, "Home", SilkscreenIcon::home},
        {{4,82,40,40}, "Menu", SilkscreenIcon::menu},
        {{280,20,40,40}, "Calc", SilkscreenIcon::calc},
        {{280,80,40,40}, "Find", SilkscreenIcon::find},
        {{52,120,24,22}, "Letter keyboard", SilkscreenIcon::letters},
        {{256,120,20,22}, "Number keyboard", SilkscreenIcon::numbers},
        {{2,136,16,12}, "Contrast", SilkscreenIcon::contrast},
    };
    static const DeviceSilkscreen clieS3xxSilkscreen{320,152,clieS3xx,std::size(clieS3xx),{52,22,122,126},{178,22,102,126},
                                                     SilkscreenStyle::clieMono,2};
    // N600C and N610C: the ROMs' SilkScreenYose_enUS 'silk' 19000, doubled from row 160, with
    // Brightness (key 0x122) under Menu. The panel ends at Palm OS row 224.
    static const SilkscreenButton n6xx[] = {
        {{10,10,42,38}, "Home", SilkscreenIcon::home},
        {{10,64,42,40}, "Menu", SilkscreenIcon::menu},
        {{276,10,40,38}, "Calc", SilkscreenIcon::calc},
        {{276,64,40,40}, "Find", SilkscreenIcon::find},
        {{58,106,20,18}, "Letter keyboard", SilkscreenIcon::letters},
        {{250,106,20,20}, "Number keyboard", SilkscreenIcon::numbers},
        {{8,110,16,16}, "Brightness", SilkscreenIcon::brightness},
    };
    static const DeviceSilkscreen n6xxSilkscreen{320,128,n6xx,std::size(n6xx),{58,8,112,116},{174,8,96,116},
                                                 SilkscreenStyle::t415,1};
    // i705: the DAL's 'Silkscreen i705' table (rsrc pdvc 19000), doubled from row 160. The upper right
    // key sends Calc and is printed as a star; key 0x118 at the top left is taken as the clock
    // (ASSUMPTION) and 0x20b at the top right is contrast.
    static const SilkscreenButton i705[] = {
        {{0,8,44,56}, "Home", SilkscreenIcon::home},
        {{0,64,44,56}, "Menu", SilkscreenIcon::menu},
        {{276,8,44,56}, "Calculator", SilkscreenIcon::favorites},
        {{276,64,44,56}, "Find", SilkscreenIcon::find},
        {{44,16,22,22}, "Clock", SilkscreenIcon::clock},
        {{254,16,22,22}, "Contrast", SilkscreenIcon::contrast},
        {{44,92,28,46}, "Letter keyboard", SilkscreenIcon::letters},
        {{242,88,30,50}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen i705Silkscreen{320,120,i705,std::size(i705),{54,8,124,112},{178,8,88,112},
                                                 SilkscreenStyle::i705,2};
    // Acer s11: the ROM's SilkScreenSC 'silk' 19000, doubled from row 160: narrow Home, Menu, Service and Find
    // columns, contrast (0x123) in the writing area's top left corner and four boxes beside it (0x1801-0x1803 and
    // 0x1805: Chinese keyboard, handwriting, Zhuyin input and dictionary). The panel ends at Palm OS row 230.
    static const SilkscreenButton acerS11[] = {
        {{0,22,34,42}, "Home", SilkscreenIcon::home},
        {{0,90,34,42}, "Menu", SilkscreenIcon::menu},
        {{286,22,34,42}, "Service", SilkscreenIcon::service},
        {{286,90,34,42}, "Find", SilkscreenIcon::find},
        {{40,20,32,24}, "Chinese keyboard", SilkscreenIcon::chinese},
        {{40,50,32,24}, "Handwriting", SilkscreenIcon::handwriting},
        {{40,80,32,24}, "Zhuyin input", SilkscreenIcon::zhuyin},
        {{40,110,32,24}, "Dictionary", SilkscreenIcon::dictionary},
        {{76,16,18,16}, "Contrast", SilkscreenIcon::contrast},
        {{76,120,18,16}, "Letter keyboard", SilkscreenIcon::letters},
        {{262,120,18,16}, "Number keyboard", SilkscreenIcon::numbers},
    };
    static const DeviceSilkscreen acerS11Silkscreen{320,140,acerS11,std::size(acerS11),{76,16,118,120},{194,16,86,120},
                                                    SilkscreenStyle::acerS11,2};
    static const DeviceSilkscreen tjSilkscreen=[] {auto s=t615cSilkscreen;s.plainMarks=true;return s;}();
    static const DeviceSilkscreen n610cSilkscreen=[] {auto s=n6xxSilkscreen;s.calcEquals=true;return s;}();
    // The photographed 1000 and Professional have no names on the glass, the 5000 and Personal do.
    static const DeviceSilkscreen pilotProfessionalSilkscreen=[] {auto s=pilotSilkscreen;s.unnamed=true;return s;}();
    static const DeviceSilkscreen pilot1000Silkscreen=[] {auto s=pilotEarlySilkscreen;s.unnamed=true;return s;}();
    static const DeviceSilkscreen none{0,0,nullptr,0,{0,0,0,0},{0,0,0,0}};
    switch(art) {
        case DeviceArt::s300: case DeviceArt::s320: case DeviceArt::s360: return clieS3xxSilkscreen;
        case DeviceArt::n600c: return n6xxSilkscreen;
        case DeviceArt::n610c: return n610cSilkscreen;
        // The T600C, T625C and SJ22 ROMs carry the T615C's table byte for byte.
        case DeviceArt::t600c: case DeviceArt::t625c: case DeviceArt::sj22: return t615cSilkscreen;
        // The Palm VII, VIIx and TRGpro ROMs carry the IIIx's table.
        case DeviceArt::palmVII: case DeviceArt::palmVIIx: case DeviceArt::trgPro: return iiixSilkscreen;
        case DeviceArt::palmI705: return i705Silkscreen;
        case DeviceArt::acerS11: return acerS11Silkscreen;
        case DeviceArt::e2: return e2Silkscreen;
        case DeviceArt::zire72: return zire72Silkscreen;
        case DeviceArt::m515: return m515Silkscreen;
        case DeviceArt::iiix: case DeviceArt::iiie: case DeviceArt::iiixe: return iiixSilkscreen;
        // The m100, m105 and m130 ROMs carry the m125's rectangles, with clock and contrast.
        case DeviceArt::m125: case DeviceArt::m100: case DeviceArt::m105: return m125Silkscreen;
        case DeviceArt::m130: return m130Silkscreen;
        case DeviceArt::m505: return m505Silkscreen;
        case DeviceArt::m520: return m520Silkscreen;
        case DeviceArt::iiic: return iiicSilkscreen;
        case DeviceArt::iii: return palmIIISilkscreen;
        case DeviceArt::v: case DeviceArt::vx: return vSilkscreen;
        case DeviceArt::m500: case DeviceArt::c500: return m500Silkscreen;
        // The SL10's SilkScreenVenice_enUS is the T400's (the T415's ROM) byte for byte.
        case DeviceArt::t415: case DeviceArt::sl10: return t415Silkscreen;
        // The two 'silk' 10000 records match the T615C in each Naples ROM.
        case DeviceArt::t650c: case DeviceArt::t675c: case DeviceArt::sj33: return t615cSilkscreen;
        // The TJs' SilkCord 'aslk' 10000 (the same in all four) has the T615C's rectangles.
        case DeviceArt::tj25: case DeviceArt::tj27: case DeviceArt::tj35: case DeviceArt::tj37: return tjSilkscreen;
        case DeviceArt::zire31: return zire31Silkscreen;
        case DeviceArt::palmZ22: return palmZ22Silkscreen;
        case DeviceArt::pilotProfessional: return pilotProfessionalSilkscreen;
        case DeviceArt::pilotPersonal: return pilotSilkscreen;
        case DeviceArt::pilot1000: return pilot1000Silkscreen;
        case DeviceArt::pilot5000: return pilotEarlySilkscreen;
        case DeviceArt::t615c: return t615cSilkscreen;
        case DeviceArt::n710c: return n710cSilkscreen;
        case DeviceArt::visor: case DeviceArt::visorDeluxe: case DeviceArt::visorSolo:
        case DeviceArt::visorPlatinum: case DeviceArt::visorNeo: case DeviceArt::visorPro:
        case DeviceArt::visorEdge: return visorSilkscreen;
        // Treo 180g: its ROMs' 'silk' resource 19000 is the Visor 3.52 table byte for byte.
        case DeviceArt::treo180g: return visorSilkscreen;
        case DeviceArt::visorPrism: return visorPrismSilkscreen;
        case DeviceArt::tungstenT: case DeviceArt::tungstenT2: return tungstenTSilkscreen;
        // The Tungsten E's and Zire 71's DALs carry the Tungsten T's 'aslk' 19000 byte for byte.
        case DeviceArt::tungstenE: case DeviceArt::zire71: return tungstenTSilkscreen;
        case DeviceArt::zire21: return zire21Silkscreen;
        default: return none;
    }
}
// Whether the silkscreen is in the window: the Tungsten T's and T2's slider covers it when closed.
inline bool deviceSilkscreenShown(DeviceArt art, const DeviceControlView& view) {
    return !view.sliderClosed || (art!=DeviceArt::tungstenT && art!=DeviceArt::tungstenT2);
}
inline const DeviceSilkscreen& deviceSilkscreen(DeviceType5 device) {
    const auto* profile = deviceProfile5(device);
    return deviceSilkscreen(profile && profile->frontend.width > 0 && !profile->frontend.silkscreenHeight
                                ? DeviceArt::none : deviceArt(device));
}
// Draws the silkscreen at scale (device pixels per LCD pixel) into a new texture the caller owns.
SDL_Texture* createDeviceSilkscreen(SDL_Renderer* renderer, const DeviceSilkscreen& silkscreen, float scale);
// The Treo 180g's closed lid over its Graffiti silkscreen, the silkscreen's size.
SDL_Texture* createTreoLid(SDL_Renderer* renderer, DeviceArt art, float scale);
// The closed Treo lid's clear window over the screen, in render coordinates: a faint wash and a
// hairline round it.
void drawTreoLidWindow(SDL_Renderer* renderer, DeviceArt art, const SDL_Rect& screen);
// Where the silkscreen goes in the window, screenHeight being the LCD's height plus its own as for
// the strip: under the LCD at its width, or beside the side tab at the strip's scale, as many rows
// as the strip's top moved up.
inline SDL_Rect deviceSilkscreenRect(const DeviceControlProfile& profile, const DeviceSilkscreen& silkscreen,
                                     int screenWidth, int screenHeight, const DeviceControlView& view={}) {
    const int height=silkscreen.height/silkscreen.unit;
    if(!deviceSideTabBesideButtons(profile,view))return {deviceScreenLeft(profile,view),screenHeight-height,screenWidth,height};
    const DeviceControlTransform transform(profile,screenWidth,view);
    const int left=int(transform.left);
    return {left,screenHeight-height,screenWidth-left,height+transform.top};
}
// A window point on the silkscreen drawn in rect, in LCD pixels from the silkscreen's top left:
// what the digitizer reads there.
inline SDL_Point deviceSilkscreenPoint(const SDL_Rect& rect, const DeviceSilkscreen& silkscreen, int x, int y) {
    const int width=silkscreen.width/silkscreen.unit,height=silkscreen.height/silkscreen.unit;
    return {int(std::floor((x+0.5f-rect.x)*width/rect.w)),int(std::floor((y+0.5f-rect.y)*height/rect.h))};
}
#endif
