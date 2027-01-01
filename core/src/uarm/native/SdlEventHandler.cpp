#include "SdlEventHandler.h"
#include "JornadaKeyboardMapping.h"
#include "zaurus_collie_keys.h"
#include "TosaKeyboardMapping.h"
#include "LindaKeyboardMapping.h"
#include "NokiaE90KeyboardMapping.h"
#include "NokiaS80KeyboardMapping.h"
#include "NokiaN8x0Soc.h"
#include "DeviceEmulatorKeys.h"

#include <SDL.h>
#include "HostInput.h"
#include "SdlInput.h"

#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <utility>

#include "keys.h"
#include "ShortcutKeys.h"
#include "IrKeyboardMapping.h"
#include "BuiltInKeyboardMapping.h"
#include "pxa270_OHCI.h"
#include "soc_Ipaq210.h"
#include "soc_Revo.h"

namespace {
    // The SL-5500 and SL-B500 share one key matrix.
    bool CollieKeys(DeviceType5 deviceType) {
        const auto art = deviceArt(deviceType);
        return art == DeviceArt::collie || art == DeviceArt::zaurusB500;
    }

    enum KeyId mapKey(SDL_Keycode keysym) {
        switch (keysym) {
            case SDLK_F1:
                return keyIdHard1;

            case SDLK_F2:
                return keyIdHard2;

            case SDLK_F3:
                return keyIdHard3;

            case SDLK_F4:
                return keyIdHard4;

            // Boards without a voice button ignore it.
            case SDLK_F5:
                return keyIdVoice;

            case SDLK_F6:
                return keyIdHome;

            // Zodiac Function, shoulder triggers and stick press, only on devices with those keys.
            case SDLK_F7:
                return keyIdFunction;

            case SDLK_F8:
                return keyIdTriggerLeft;

            case SDLK_F9:
                return keyIdTriggerRight;

            case SDLK_F10:
                return keyIdStickPress;

            case SDLK_LEFT:
                return keyIdLeft;

            case SDLK_RIGHT:
                return keyIdRight;

            case SDLK_UP:
                return keyIdUp;

            case SDLK_DOWN:
                return keyIdDown;

            case SDLK_RETURN:
            case SDLK_SELECT:
                return keyIdSelect;

            case SDLK_ESCAPE:
                return keyIdPower;

            default:
                return keyInvalid;
        }
    }

    KeyId zaurusKeyboardKey(SDL_Scancode scan, DeviceType5 device) {
        constexpr std::string_view letters[] = {
            "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
            "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z"
        };
        constexpr std::string_view digits[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
        std::string_view name;
        if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z) name = letters[scan - SDL_SCANCODE_A];
        else if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_0) name = digits[scan - SDL_SCANCODE_1];
        else switch (scan) {
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: name = "enter"; break;
            case SDL_SCANCODE_ESCAPE: name = "cancel"; break;
            case SDL_SCANCODE_BACKSPACE: name = "backspace"; break;
            case SDL_SCANCODE_TAB: name = "tab"; break;
            case SDL_SCANCODE_SPACE: name = "space"; break;
            case SDL_SCANCODE_MINUS: name = "minus"; break;
            case SDL_SCANCODE_COMMA: case SDL_SCANCODE_SLASH: name = "comma"; break;
            case SDL_SCANCODE_PERIOD: name = "dot"; break;
            case SDL_SCANCODE_LSHIFT: name = "lshift"; break;
            case SDL_SCANCODE_RSHIFT: name = "rshift"; break;
            case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: name = "ctrl"; break;
            case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: name = "fn"; break;
            case SDL_SCANCODE_LANG1: case SDL_SCANCODE_LANG3: name = "kana"; break;
            case SDL_SCANCODE_LANG5: case SDL_SCANCODE_GRAVE: name = "zenhan"; break;
            case SDL_SCANCODE_F1: name = "calendar"; break;
            case SDL_SCANCODE_F2: name = "address"; break;
            case SDL_SCANCODE_F3: name = "mail"; break;
            case SDL_SCANCODE_F4: case SDL_SCANCODE_APPLICATION: name = "menu"; break;
            case SDL_SCANCODE_F6: case SDL_SCANCODE_HOME: name = "home"; break;
            case SDL_SCANCODE_F10: return keyIdPower;
            case SDL_SCANCODE_UP: name = "up"; break;
            case SDL_SCANCODE_DOWN: name = "down"; break;
            case SDL_SCANCODE_LEFT: name = "left"; break;
            case SDL_SCANCODE_RIGHT: name = "right"; break;
            case SDL_SCANCODE_PAGEUP: name = "exjogup"; break;
            case SDL_SCANCODE_PAGEDOWN: name = "exjogdown"; break;
            case SDL_SCANCODE_INSERT: name = "exok"; break;
            case SDL_SCANCODE_DELETE: name = "excancel"; break;
            default: return keyInvalid;
        }
        const int index = zaurusKeyIndex(name);
        return index < 0 ? keyInvalid : zaurusArtKey(zaurusArt().keys[index], device);
    }

    KeyId collieHostKey(SDL_Scancode scan) {
        if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z)
            return zaurus::collieLetterKey('a' + scan - SDL_SCANCODE_A);
        switch (scan) {
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return zaurus::collieKeyReturn;
            case SDL_SCANCODE_ESCAPE: return keyIdBack;
            case SDL_SCANCODE_BACKSPACE: return zaurus::collieKeyBackspace;
            case SDL_SCANCODE_TAB: return zaurus::collieKeyTab;
            case SDL_SCANCODE_SPACE: return zaurus::collieKeySpace;
            case SDL_SCANCODE_COMMA: return zaurus::collieKeyComma;
            case SDL_SCANCODE_PERIOD: return zaurus::collieKeyPeriod;
            case SDL_SCANCODE_APOSTROPHE: return zaurus::collieKeyApostrophe;
            case SDL_SCANCODE_SLASH: return zaurus::collieKeySlash;
            case SDL_SCANCODE_LSHIFT: return zaurus::collieKeyShift;
            case SDL_SCANCODE_RSHIFT: return zaurus::collieKeyRightShift;
            case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return zaurus::collieKeyFn;
            case SDL_SCANCODE_F1: return keyIdHard1;
            case SDL_SCANCODE_F2: return keyIdHard2;
            case SDL_SCANCODE_F3: return keyIdHard4;
            case SDL_SCANCODE_F4: case SDL_SCANCODE_APPLICATION: return keyIdHard3;
            case SDL_SCANCODE_F6: case SDL_SCANCODE_HOME: return keyIdHome;
            case SDL_SCANCODE_F10: return keyIdPower;
            case SDL_SCANCODE_UP: return keyIdUp;
            case SDL_SCANCODE_DOWN: return keyIdDown;
            case SDL_SCANCODE_LEFT: return keyIdLeft;
            case SDL_SCANCODE_RIGHT: return keyIdRight;
            case SDL_SCANCODE_INSERT: return zaurus::collieKeyOk;
            default: return keyInvalid;
        }
    }

    KeyId zaurusControllerKey(const SDL_Keysym& key) {
        if (key.scancode != SDL_SCANCODE_UNKNOWN) return keyInvalid;
        switch (key.sym) {
            case SDLK_PAGEUP: return keyIdJogUp;
            case SDLK_PAGEDOWN: return keyIdJogDown;
            case SDLK_END: return keyIdJogPress;
            case SDLK_HOME: return keyIdBack;
            default: return mapKey(key.sym);
        }
    }

    bool hasKey(const DeviceControlProfile& controls, KeyId key) {
        for (size_t i = 0; i < controls.count; ++i) if (controls.buttons[i].key == key) return true;
        return false;
    }

    bool hasStick(const DeviceControlProfile& controls) {
        for (size_t i = 0; i < controls.count; ++i)
            if (controls.buttons[i].icon == DeviceControlIcon::stick) return true;
        return false;
    }

    // Enter is Select, or on a device with an analogue stick (the Zodiac, which has no Select) the stick's press.
    // F6 is Home, or the LifeDrive's rotate button, as its Home is F1.
    KeyId hostKey(SDL_Keycode keysym, const DeviceControlProfile& controls) {
        const KeyId key = mapKey(keysym);
        if (key == keyIdHome && controls.style == DeviceControlStyle::lifeDrive) return keyIdCameraRotate;
        if (key == keyIdVoice && controls.style == DeviceControlStyle::zire71) return keyIdCapture;
        return key == keyIdSelect && hasStick(controls) ? keyIdStickPress : key;
    }

    // Arrow keys stand in for the stick on devices that have one: bits for up, down, left, right.
    uint8_t stickKeyBit(KeyId key) {
        switch (key) {
            case keyIdUp: return 1;
            case keyIdDown: return 2;
            case keyIdLeft: return 4;
            case keyIdRight: return 8;
            default: return 0;
        }
    }
}  // namespace

SdlEventHandler::SdlEventHandler(SoC* soc, float scale,
                                 DisplayConfiguration& deviceDisplayConfiguration,
                                 Rotation rotation, DeviceControlView controlView)
    : SdlEventHandler(soc, deviceControls(soc->GetDeviceType(), controlView), scale, deviceDisplayConfiguration, rotation, controlView) {
    followsDevice = true;
    inputControls = &deviceControls(deviceArt(soc->GetDeviceType()), controlView.gamepad);
}

SdlEventHandler::SdlEventHandler(SoC* soc, const DeviceControlProfile& controls, float scale,
                                 DisplayConfiguration& deviceDisplayConfiguration, Rotation rotation, DeviceControlView controlView)
    : soc(soc), shownControls(&controls), inputControls(&controls),
      controlView(deviceControlViewTurned(controls, controlView, int(rotation))), scale(scale),
      rotation(controlView.revo ? Rotation::portrait_0 : rotation) {
    if (const auto* profile = deviceProfile5(soc->GetDeviceType())) controllerMap = controllerDefaults(*profile);
    revo = deviceTypeIsPsionEpoc5(soc->GetDeviceType());
    padAttachedSeen = soc->GamepadAttached();
    width = deviceDisplayConfiguration.width;
    silkscreenHeight = deviceDisplayConfiguration.graffitiHeight;
    height = deviceDisplayConfiguration.height + silkscreenHeight;
}

void SdlEventHandler::HandleEvents() {
    SDL_Event event;
    while (SDL_PollEvent(&event)) HandleEvent(event);
    FollowGamepadAttach();
    ServiceHolds();
}

// The Zaurus wants Power held: the PROM's power-on waits about 2.75 s for it, so a tap holds it
// that long in guest time, as the desktop and Android toolbars' Power does.
constexpr uint64_t zaurusPowerHoldMs = 2750;

bool SdlEventHandler::TapZaurusPower(KeyId key) {
    if (key != keyIdPower || !controlView.zaurus || controlView.bare) return false;
    if (!powerTapHeld) {
        powerTapHeld = true;
        if (++builtInHolds[key] == 1 && !hardKeys[key] && pointerKey != key) soc->KeyDown(key);
    }
    powerTapAt = soc->GetTime();
    redrawRequested = true;
    return true;
}

void SdlEventHandler::ServiceHolds() {
    const uint64_t now = soc->GetTime(), seen = holdsSeenAt;
    holdsSeenAt = now;
    // A reset puts guest time back and clears the timed input.
    if (now < seen) {
        ReleaseReplayKeys();
        ReleaseTimedPower();
        return;
    }
    if (powerTapHeld && now - powerTapAt >= zaurusPowerHoldMs * 1000000) ReleaseTimedPower();
}

bool SdlEventHandler::ReplayKey(KeyId key, bool down) {
    if (key != keyIdPower) {
        if (deviceTypeIsSibo5(soc->GetDeviceType())) {
            if (siboKeyIndex(key, soc->GetDeviceType()) < 0) return false;
        } else if (CollieKeys(soc->GetDeviceType())) {
            if (!zaurus::collieScan(key)) return false;
        } else if (deviceTypeIsJornada5(soc->GetDeviceType())) {
            const bool is820 = soc->GetDeviceType() == deviceTypeHpJornada820;
            if ((!is820 || (key != jornada820PointerLeft && key != jornada820PointerRight)) &&
                !jornadaScanForKey(key, is820)) return false;
        } else {
            if (soc->GetDeviceType() != deviceTypeHp360lx) return false;
            const int index = hp360lxKeyIndex(key);
            if (index < 0) return false;
            key = hp360lxKey(index);
        }
    }
    if (down && !replayKeys[key]) {
        replayKeys.set(key);
        if (++builtInHolds[key] == 1 && !hardKeys[key] && pointerKey != key) soc->KeyDown(key);
    } else if (!down && replayKeys[key]) {
        replayKeys.reset(key);
        if (--builtInHolds[key] == 0 && !hardKeys[key] && pointerKey != key) soc->KeyUp(key);
    } else if (!down && key == keyIdPower && !builtInHolds[key] && !hardKeys[key] && pointerKey != key) {
        soc->KeyUp(key);
    }
    redrawRequested = true;
    return true;
}

void SdlEventHandler::ReleaseReplayKeys() {
    if (replayKeys.none()) return;
    for (unsigned key = 1; key < replayKeys.size(); ++key) {
        if (replayKeys[key]) ReplayKey(static_cast<KeyId>(key), false);
    }
}

void SdlEventHandler::ReleaseTimedPower() {
    if (!powerTapHeld) return;
    powerTapHeld = false;
    if (--builtInHolds[keyIdPower] == 0 && !hardKeys[keyIdPower] && pointerKey != keyIdPower)
        soc->KeyUp(keyIdPower);
    redrawRequested = true;
}

void SdlEventHandler::FollowGamepadAttach() {
    if (soc->GamepadAttached() == padAttachedSeen) return;
    padAttachedSeen = soc->GamepadAttached();
    UpdateGamepad();
}

void SdlEventHandler::HandleEvent(const SDL_Event& polled) {
    if ((soc->GetDeviceType() == deviceTypeIpaq210 || deviceTypeIsN8x05(soc->GetDeviceType())) &&
        RouteIpaqUsbInput(polled)) return;
    SDL_Event event = polled;
    {
        switch (event.type) {
            case SDL_QUIT:
                ReleaseInputs();
                quitRequested = true;
                break;

            case SDL_USEREVENT:
                if (event.user.code == sliderTouchCancelled) {
                    for (auto& finger : fingers)
                        if (finger.slider) finger = {};
                    if (sliderPointer) ReleasePointer();
                }
                break;

            case SDL_FINGERDOWN:
            case SDL_FINGERMOTION:
            case SDL_FINGERUP:
                if (DirectTouch(event.tfinger.touchId)) HandleFinger(event.tfinger);
                break;

            case SDL_MOUSEBUTTONDOWN:
                if (frondInput::Pointer(event).duplicate) break;
                if (soc->GetDeviceType() == deviceTypeHpJornada820 && RouteJornada820Button(event.button, true)) break;
                if (Geofox() && event.button.button == SDL_BUTTON_RIGHT) {
                    MapPointer(event.button.x, event.button.y);
                    if (!pointerMenu && (OnTouchpad(event.button.x, event.button.y) ||
                                         MovePen(event.button.x, event.button.y, true))) {
                        pointerMenu = true;
                        soc->PointerMenu(true);
                        Capture(true);
                    }
                    break;
                }
                if (event.button.button != SDL_BUTTON_LEFT) break;
                if (std::any_of(fingers.begin(), fingers.end(), [](const Finger& f) { return f.active && f.pen; })) break;
                // A finger's tap then drag on the touchpad holds Touch; the screen waits for it.
                if (padHeld) break;
                MapPointer(event.button.x, event.button.y);
                ReleasePointer();
                if (SliderGripAt(event.button.x, event.button.y)) {
                    sliderPointer = SDL_Point{event.button.x, event.button.y};
                    Capture(true);
                    break;
                }
                if (MovePen(event.button.x, event.button.y)) {
                    penDown = true;
                } else if ((pointerDial = StartDial(event.button.x, event.button.y)).key) {
                    if (std::any_of(fingers.begin(), fingers.end(), [](const Finger& f) { return f.dial.key; }))
                        pointerDial = {};
                    else
                        Capture(true);
                    break;
                } else if (deviceStickGrab(StickWell(), (event.button.x + 0.5f)/scale, (event.button.y + 0.5f)/scale)) {
                    pointerStick = true;
                    pointerDownX = (event.button.x + 0.5f)/scale;
                    pointerDownY = (event.button.y + 0.5f)/scale;
                    pointerPressPending = deviceStickKnobAt(StickWell(), pointerDownX, pointerDownY);
                    pointerPosition = pointerPressPending ? DeviceStick{0, 0, true}
                                                          : TouchStick(event.button.x, event.button.y);
                    UpdateStick();
                } else if (OnTouchpad(event.button.x, event.button.y) &&
                           std::none_of(fingers.begin(), fingers.end(), [](const Finger& f) { return f.active && f.pad; })) {
                    padPointer = padTap = true;
                    padDownAt = event.button.timestamp;
                    padDownX = event.button.x;
                    padDownY = event.button.y;
                    StartTouchpad(event.button.x, event.button.y, event.button.timestamp);
                } else if (event.button.x>=0 && event.button.y>=0) {
                    const KeyId key = ControlAt(event.button.x, event.button.y);
                    pointerKey = TapZaurusPower(key) ? keyInvalid : key;
                    if (pointerKey && !hardKeys[pointerKey] && !builtInHolds[pointerKey]) soc->KeyDown(pointerKey);
                    redrawRequested=true;
                }
                if (penDown || pointerKey || pointerStick || padPointer) Capture(true);

                break;

            case SDL_MOUSEBUTTONUP:
                if (frondInput::Pointer(event).duplicate) break;
                if (soc->GetDeviceType() == deviceTypeHpJornada820 && RouteJornada820Button(event.button, false)) break;
                if (Geofox() && event.button.button == SDL_BUTTON_RIGHT) {
                    if (pointerMenu) {
                        pointerMenu = false;
                        soc->PointerMenu(false);
                        if (!penDown && !pointerKey && !pointerStick && !padPointer) Capture(false);
                    }
                    break;
                }
                if (event.button.button != SDL_BUTTON_LEFT) break;
                if (sliderPointer) {
                    int x = event.button.x, y = event.button.y;
                    MapPointer(x, y);
                    FinishSliderDrag(x - sliderPointer->x, y - sliderPointer->y);
                }
                if (padPointer) {
                    int x = event.button.x, y = event.button.y;
                    MapPointer(x, y);
                    EndTouchpad(x, y, event.button.timestamp,
                                padTap && std::hypot(x - padDownX, y - padDownY) <= 5 * scale &&
                                    event.button.timestamp - padDownAt <= touchpadTapMs);
                }
                if (pointerDial.key) {
                    int x = event.button.x, y = event.button.y;
                    MapPointer(x, y);
                    LiftDial(pointerDial, x, y);
                }
                if (pointerStick && pointerPressPending) {
                    int x = event.button.x, y = event.button.y;
                    MapPointer(x, y);
                    if (HoldStill(pointerPressPending, pointerDownX, pointerDownY, x, y)) TapControl(keyIdStickPress);
                }
                ReleasePointer();

                break;

            case SDL_MOUSEMOTION:
                if (frondInput::Pointer(event).duplicate) break;
                if (soc->GetDeviceType() == deviceTypeHpJornada820 && !pointerKey && !padPointer) {
                    soc->PointerMoveBy(event.motion.xrel, event.motion.yrel);
                    break;
                }
                if (sliderPointer) break;
                MapPointer(event.motion.x, event.motion.y);
                if (pointerDial.key) {
                    MoveDial(pointerDial, event.motion.x, event.motion.y);
                    break;
                }
                if (padPointer) {
                    if (std::hypot(event.motion.x - padDownX, event.motion.y - padDownY) > 5 * scale) padTap = false;
                    StrokeTouchpad(event.motion.x, event.motion.y);
                    break;
                }
                if (pointerStick) {
                    if (HoldStill(pointerPressPending, pointerDownX, pointerDownY, event.motion.x, event.motion.y)) break;
                    pointerPosition = TouchStick(event.motion.x, event.motion.y);
                    UpdateStick();
                    break;
                }
                if (pointerKey) {
                    if (ControlAt(event.motion.x, event.motion.y) != pointerKey)
                        ReleasePointer();
                    break;
                }
                if (penDown && !MovePen(event.motion.x, event.motion.y)) ReleasePointer();
                else if (!penDown && Geofox() &&
                         std::none_of(fingers.begin(), fingers.end(), [](const Finger& f) { return f.active && f.pen; }))
                    MovePen(event.motion.x, event.motion.y, true);

                break;

            case SDL_KEYDOWN: {
                const bool hp360lx = soc->GetDeviceType() == deviceTypeHp360lx;
                const bool collie = CollieKeys(soc->GetDeviceType());
                const bool jornada820 = soc->GetDeviceType() == deviceTypeHpJornada820;
                const bool jornada = jornada820 || jornada720Keyboard(soc->GetDeviceType());
                const bool sibo = deviceTypeIsSibo5(soc->GetDeviceType());
                const bool h4350 = soc->GetDeviceType() == deviceTypeH4350;
                const auto* profile = deviceProfile5(soc->GetDeviceType());
                const bool e3g = profile && profile->board == DeviceBoard5::intelE3g;
                const bool geos = e3g || (profile && profile->board == DeviceBoard5::elanSc400);
                const bool linda = deviceTypeIsLinda5(soc->GetDeviceType());
                const bool nokiaS80 = deviceTypeIsNokiaS80v25(soc->GetDeviceType());
                const bool nokiaE90 = soc->GetDeviceType() == deviceTypeNokiaE90;
                if (!shortcutSink && controlView.fold && event.key.keysym.scancode == SDL_SCANCODE_F11) {
                    if (!event.key.repeat) soc->SetFoldOpen(!controlView.fold->open);
                    break;
                }
                if (!shortcutSink && (geos || (profile && profile->board == DeviceBoard5::rita)) &&
                    event.key.keysym.scancode == SDL_SCANCODE_F11) {
                    if (!event.key.repeat) {
                        ReleasePointer();
                        soc->KeyDown(keyIdLid);
                        soc->KeyUp(keyIdLid);
                    }
                    break;
                }
                if (!shortcutSink && revo && !Geofox() && soc->GetDeviceType() != deviceTypePsionNetPad &&
                    event.key.keysym.scancode == SDL_SCANCODE_F11) {
                    if (!event.key.repeat) {
                        auto& machine = static_cast<SocRevo*>(soc)->Machine();
                        machine.setCaseOpen(!machine.caseOpen());
                    }
                    break;
                }
                if (shortcutSink && !(sibo && event.key.keysym.scancode == SDL_SCANCODE_F11)) {
                    if (const auto name = shortcutName(event.key.keysym.sym, event.key.keysym.mod, soc->KeyboardAttached(),
                                                       controlView.zaurus.has_value() || controlView.deviceEmulator.has_value() || revo || hp360lx || sibo ||
                                                       h4350 || jornada || geos || collie || linda || nokiaS80 || nokiaE90 || deviceTypeIsClieUx5(soc->GetDeviceType()))) {
                        if (!event.key.repeat) shortcutSink(*name);
                        break;
                    }
                } else if (controlView.zaurus) {
                    if (event.key.keysym.scancode == SDL_SCANCODE_F11) {
                        if (!event.key.repeat) soc->SetSpitzLid(!soc->SpitzLidClosed(), false);
                        break;
                    }
                    if (event.key.keysym.scancode == SDL_SCANCODE_F12) {
                        if (!event.key.repeat) soc->SetSpitzLid(false, !soc->SpitzSwivelled());
                        break;
                    }
                }
                if (event.key.repeat) break;
                // Android's controller keys for the pad (KMOD_RESERVED): none once the pad is detached.
                if ((event.key.keysym.mod & KMOD_RESERVED) && !soc->GamepadAttached()) break;
                const auto scan = event.key.keysym.scancode;
                const auto code = irKeyboardCode(scan, e3g);
                if (scan > SDL_SCANCODE_UNKNOWN && size_t(scan) < builtInHeld.size() &&
                    (builtInHeld[scan] || hostKeys[scan])) break;
                if (soc->KeyboardAttached() && code) {
                    hostKeys[scan] = true;
                    if (++codeHolds[code] == 1) soc->KeyboardKey(code, true);
                    break;
                }
                KeyId builtIn = soc->GamepadAttached() ? clieGamepadHostKey(scan) : keyInvalid;
                if (geos && !controlView.nokiaGeosClosed) {
                    if (scan == SDL_SCANCODE_F1) builtIn = communicatorKey(67);
                    else if (scan == SDL_SCANCODE_F8) builtIn = communicatorKey(e3g ? 4 : 3);
                    else if (scan == SDL_SCANCODE_F12) builtIn = communicatorKey(e3g ? 8 : 7);
                    else if (e3g && scan == SDL_SCANCODE_ESCAPE) builtIn = communicatorKey(0);
                    else if (e3g && scan == SDL_SCANCODE_PAGEUP) builtIn = communicatorKey(65);
                    else if (e3g && scan == SDL_SCANCODE_PAGEDOWN) builtIn = communicatorKey(66);
                }
                const bool treo600 = soc->GetDeviceType() == deviceTypePalmTreo600;
                const auto treo = treo600 || deviceTypeIsPxaTreo5(soc->GetDeviceType())
                    ? treoHostKey(event.key.keysym, treo600) : TreoHostKey{};
                const auto tungstenC = soc->GetDeviceType() == deviceTypePalmTungstenC
                    ? tungstenCHostKey(event.key.keysym) : TungstenCHostKey{};
                KeyId modifier = keyInvalid;
                if (!builtIn) {
                    if (soc->GetDeviceType() == deviceTypeTosa) builtIn = tosaKeyboardKey(scan);
                    else if (controlView.zaurus) builtIn = zaurusKeyboardKey(scan, soc->GetDeviceType());
                    else if (soc->GetDeviceType() == deviceTypePsionNetPad) builtIn = netPadHostKey(scan);
                    else if (revo) {
                        const bool recorder = controlView.revo && revoHasRecorder(*controlView.revo);
                        const bool osaris = controlView.revo && revoFamily(*controlView.revo) == RevoFamily::osaris;
                        builtIn = revoHostKey(scan, recorder, osaris, Geofox(), deviceTypeIsPsionThera5(soc->GetDeviceType()));
                    }
                    else if (sibo) builtIn = siboHostKey(scan, soc->GetDeviceType(),
                                                        controlView.sibo == SiboVariant::workaboutLaser,
                                                        event.key.keysym.mod & KMOD_SHIFT);
                    else if (hp360lx) builtIn = hp360lxHostKey(event.key.keysym);
                    else if (linda) builtIn = lindaHostKey(scan, !controlView.fold || controlView.fold->open);
                    else if (nokiaS80) builtIn = nokiaS80HostKey(scan, !controlView.fold || controlView.fold->open);
                    else if (nokiaE90) builtIn = nokiaE90HostKey(scan, !controlView.fold || controlView.fold->open);
                    else if (jornada) builtIn = jornadaHostKey(scan, jornada820);
                    else if (collie) builtIn = collieHostKey(scan);
                    else if (controlView.deviceEmulator) builtIn = FallbackKey(event.key.keysym);
                    else if (h4350) {
                        builtIn = h4350HostKey(event.key.keysym);
                        if (!builtIn) {
                            builtIn = h4350HostFunctionKey(scan);
                            if (builtIn) modifier = h4350Key(30);
                        }
                    } else if (tungstenC.key) {
                        builtIn = tungstenC.key;
                        modifier = tungstenC.modifier;
                    } else if (treo.key) {
                        builtIn = treo.key;
                        if (treo.option) modifier = treoKey(20);
                        else if (treo.shift) modifier = treoKey(30);
                    }
                    else builtIn = builtInKeyboardKey(*inputControls, scan);
                }
                if (scan > SDL_SCANCODE_UNKNOWN && size_t(scan) < builtInHeld.size() && builtIn) {
                    if (!builtInHeld[scan]) {
                        if (modifier) {
                            modifiersHeld[scan] = modifier;
                            if (++builtInHolds[modifier] == 1 && !hardKeys[modifier] && pointerKey != modifier)
                                soc->KeyDown(modifier);
                        }
                        builtInHeld[scan] = builtIn;
                        if (++builtInHolds[builtIn] == 1 && !hardKeys[builtIn] && pointerKey != builtIn)
                            soc->KeyDown(builtIn);
                        redrawRequested = true;
                    }
                    break;
                }
                const KeyId key = FallbackKey(event.key.keysym);
                // The LifeDrive's voice and rotate buttons are on its side, so they aren't drawn.
                const bool side = (key == keyIdCameraRotate || key == keyIdVoice) &&
                                  inputControls->style == DeviceControlStyle::lifeDrive;
                if (key >= keyIdFunction && !side && !(revo && key >= keyIdKeyboard) && !hasKey((*inputControls), key)) break;
                if (stickKeyBit(key) && hasStick(*inputControls)) {
                    stickKeys |= stickKeyBit(key);
                    UpdateStick();
                    break;
                }
                if (key == keyIdPower) {
                    if (!soc->PowerButtonSupported()) break;
                    const auto* profile = deviceProfile5(soc->GetDeviceType());
                    if (profile && profile->frontend.available &&
                        ("|" + std::string(profile->frontend.buttons) + "|").find("|power|") == std::string::npos)
                        break;
                }
                if (key && !hardKeys[key]) {
                    hardKeys[key]=true;
                    if (pointerKey!=key && !builtInHolds[key]) soc->KeyDown(key);
                    redrawRequested=true;
                }
                break;
            }

            case SDL_KEYUP: {
                const auto scan = event.key.keysym.scancode;
                if (scan > SDL_SCANCODE_UNKNOWN && size_t(scan) < builtInHeld.size() && builtInHeld[scan]) {
                    const KeyId key = builtInHeld[scan];
                    builtInHeld[scan] = keyInvalid;
                    if (--builtInHolds[key] == 0 && !hardKeys[key] && pointerKey != key) soc->KeyUp(key);
                    if (const auto modifier = std::exchange(modifiersHeld[scan], keyInvalid)) {
                        if (--builtInHolds[modifier] == 0 && !hardKeys[modifier] && pointerKey != modifier)
                            soc->KeyUp(modifier);
                    }
                    redrawRequested = true;
                    break;
                }
                const auto* profile = deviceProfile5(soc->GetDeviceType());
                const auto code = irKeyboardCode(scan, profile && profile->board == DeviceBoard5::intelE3g);
                if (code && hostKeys[scan]) {
                    hostKeys[scan] = false;
                    if (--codeHolds[code] == 0) soc->KeyboardKey(code, false);
                    break;
                }
                const KeyId key = FallbackKey(event.key.keysym);
                if (stickKeyBit(key) && hasStick(*inputControls)) {
                    stickKeys &= uint8_t(~stickKeyBit(key));
                    UpdateStick();
                    break;
                }
                if (key && hardKeys[key]) {
                    hardKeys[key]=false;
                    if (pointerKey!=key && !builtInHolds[key]) soc->KeyUp(key);
                    redrawRequested=true;
                }
                break;
            }

            // A game controller, for the Zodiac, the CLIÉ game controller and a controller map with keys. It is
            // opened so SDL reports its buttons and axes.
            case SDL_CONTROLLERDEVICEADDED:
                ScanControllers();
                break;

            case SDL_CONTROLLERDEVICEREMOVED:
                ScanControllers();
                pads.erase(event.cdevice.which);
                if (lastStickPad == event.cdevice.which) lastStickPad = -1;
                UpdateGamepad();
                break;

            case SDL_CONTROLLERAXISMOTION: {
                PadReading& one = pads[event.caxis.which];
                const int16_t value = event.caxis.value;
                PadAxis moved = PadAxis::none;
                switch (event.caxis.axis) {
                    case SDL_CONTROLLER_AXIS_LEFTX: one.leftX = value; moved = PadAxis::leftX; break;
                    case SDL_CONTROLLER_AXIS_LEFTY: one.leftY = value; moved = PadAxis::leftY; break;
                    case SDL_CONTROLLER_AXIS_RIGHTX: one.rightX = value; moved = PadAxis::rightX; break;
                    case SDL_CONTROLLER_AXIS_RIGHTY: one.rightY = value; moved = PadAxis::rightY; break;
                    case SDL_CONTROLLER_AXIS_TRIGGERLEFT: one.leftTrigger = value; moved = PadAxis::leftTrigger; break;
                    case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: one.rightTrigger = value; moved = PadAxis::rightTrigger; break;
                    default: break;
                }
                if (controllerMap.usesAxis(moved)) lastStickPad = event.caxis.which;
                UpdateGamepad();
                break;
            }

            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP: {
                // PadKey numbers the buttons as SDL does.
                static_assert(SDL_CONTROLLER_BUTTON_A == int(PadKey::a) && SDL_CONTROLLER_BUTTON_BACK == int(PadKey::back) &&
                              SDL_CONTROLLER_BUTTON_RIGHTSHOULDER == int(PadKey::rightShoulder) &&
                              SDL_CONTROLLER_BUTTON_DPAD_RIGHT == int(PadKey::dpadRight), "SDL's button numbers");
#if SDL_VERSION_ATLEAST(2, 0, 14)
                static_assert(SDL_CONTROLLER_BUTTON_TOUCHPAD == int(PadKey::touchpad), "SDL's button numbers");
#endif
                PadReading& pad = pads[event.cbutton.which];
                const int button = event.cbutton.button;
                if (button < 0 || button >= padButtonCount) break;
                if (event.type == SDL_CONTROLLERBUTTONDOWN) pad.buttons |= uint32_t(1) << button;
                else pad.buttons &= ~(uint32_t(1) << button);
                UpdateGamepad();
                break;
            }

            case SDL_APP_WILLENTERBACKGROUND:
                ReleaseInputs();
                break;

            // Mobile systems only: the app is hidden or shown again.
            case SDL_APP_DIDENTERBACKGROUND:
                ReleaseInputs();
                background = true;
                break;

            case SDL_APP_DIDENTERFOREGROUND:
                background = false;
                padFocused = true;
                UpdateGamepad();
                redrawRequested = true;
                break;

            case SDL_WINDOWEVENT:
                if (event.window.event==SDL_WINDOWEVENT_FOCUS_LOST ||
                    event.window.event==SDL_WINDOWEVENT_HIDDEN ||
                    event.window.event==SDL_WINDOWEVENT_MINIMIZED) {
                    ReleaseInputs(event.window.event==SDL_WINDOWEVENT_FOCUS_LOST);
                    // Focus moved to the desktop app's own window: controllers still count.
                    if (appActive && event.window.event==SDL_WINDOWEVENT_FOCUS_LOST) padFocused = true;
                }
                if (event.window.event==SDL_WINDOWEVENT_FOCUS_GAINED ||
                    event.window.event==SDL_WINDOWEVENT_SHOWN ||
                    event.window.event==SDL_WINDOWEVENT_RESTORED) { padFocused = true; UpdateGamepad(); }
                if (event.window.event==SDL_WINDOWEVENT_SIZE_CHANGED) { ReleaseFingers(); ReleasePointer(); resized=true; }
                if (event.window.event==SDL_WINDOWEVENT_LEAVE) ReleasePointer();
                if (event.window.event==SDL_WINDOWEVENT_EXPOSED) redrawRequested=true;
                break;

        }
    }
}

bool SdlEventHandler::RouteIpaqUsbInput(const SDL_Event& event) {
    auto& dock = deviceTypeIsN8x05(soc->GetDeviceType()) ? static_cast<NokiaN8x0Soc*>(soc)->UsbHostAccessory()
                                                       : static_cast<SocIpaq210*>(soc)->UsbDock();
    const auto accessory = dock.AttachedAccessory();
    using Accessory = Pxa270Ohci::Accessory;
    if (accessory == Accessory::keyboard && (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) &&
        !(event.key.keysym.mod & KMOD_RESERVED)) {
        const auto scan = event.key.keysym.scancode;
        // SDL scancodes for the boot keyboard's supported keys are the USB HID usages.
        if (!frondInput::HostInput::bootKeyboard(scan)) return false;
        if (!event.key.repeat) dock.KeyboardKey(uint8_t(scan), event.type == SDL_KEYDOWN);
        return true;
    }
    if (accessory != Accessory::mouse) {
        usbMouseButtons = 0;
        return false;
    }
    if (event.type == SDL_MOUSEMOTION && !frondInput::Pointer(event).duplicate) {
        dock.Mouse(usbMouseButtons, std::clamp(event.motion.xrel, -127, 127),
                   std::clamp(event.motion.yrel, -127, 127));
        return true;
    }
    if ((event.type != SDL_MOUSEBUTTONDOWN && event.type != SDL_MOUSEBUTTONUP) ||
        frondInput::Pointer(event).duplicate) return false;
    const uint8_t bit = event.button.button == SDL_BUTTON_LEFT ? 1
        : event.button.button == SDL_BUTTON_RIGHT ? 2
        : event.button.button == SDL_BUTTON_MIDDLE ? 4 : 0;
    if (event.type == SDL_MOUSEBUTTONDOWN) usbMouseButtons |= bit;
    else usbMouseButtons &= ~bit;
    if (bit) dock.Mouse(usbMouseButtons, 0, 0);
    return true;
}

bool SdlEventHandler::RedrawRequested() const { return redrawRequested; }

bool SdlEventHandler::QuitRequested() const { return quitRequested; }

void SdlEventHandler::ClearRedrawRequested() { redrawRequested = false; }

void SdlEventHandler::SetRotation(Rotation rotation) {
    ReleaseFingers(); ReleasePointer(); this->rotation = controlView.revo ? Rotation::portrait_0 : rotation; redrawRequested=true;
    controlView = deviceControlViewTurned(*shownControls, controlView, int(this->rotation));
}
void SdlEventHandler::SetView(DeviceControlView controlView, float scale) {
    ReleaseFingers(); ReleasePointer(); this->controlView = controlView; this->scale = scale; redrawRequested=true;
    if (controlView.deviceEmulator) {
        width = controlView.deviceEmulator->screenWidth;
        height = controlView.deviceEmulator->screenHeight;
    }
    if (controlView.fold) {
        width = controlView.fold->width;
        height = controlView.fold->height;
    }
    if (followsDevice) {
        shownControls = &deviceControls(soc->GetDeviceType(), controlView);
        inputControls = &deviceControls(deviceArt(soc->GetDeviceType()), controlView.gamepad);
    }
    this->controlView = deviceControlViewTurned(*shownControls, controlView, int(rotation));
}
void SdlEventHandler::SetLayout(const WindowLayout& layout, bool fitted) {
    ReleaseFingers(); ReleasePointer(); this->layout = layout; this->fitted = fitted;
    if (fitted) scale = 1;
    redrawRequested=true;
}
bool SdlEventHandler::TakeResized() { const bool was=resized; resized=false; return was; }
// A fitted window maps each pointer to the device pixel under its centre, so the rest
// works at scale 1.
void SdlEventHandler::MapPointer(int& x, int& y) const {
    if (!fitted) return;
    x = int(std::floor((x + 0.5f - layout.x) / layout.scaleX));
    y = int(std::floor((y + 0.5f - layout.y) / layout.scaleY));
}
int SdlEventHandler::PanelHeight() const {
    const int lcdHeight = deviceScreenShownHeight(*shownControls, controlView, height - silkscreenHeight);
    return lcdHeight + (controlView.sliderClosed ? 0 : silkscreenHeight);
}

int SdlEventHandler::ScreenWidth() const {
    return rotation==Rotation::landscape_90 || rotation==Rotation::landscape_270 ? PanelHeight() : width;
}
int SdlEventHandler::ScreenHeight() const {
    return rotation==Rotation::landscape_90 || rotation==Rotation::landscape_270 ? width : PanelHeight();
}
KeyId SdlEventHandler::FallbackKey(const SDL_Keysym& event) const {
    if (controlView.zaurus) return zaurusControllerKey(event);
    if (controlView.deviceEmulator) {
        const bool smartphone = controlView.deviceEmulator->kind == DeviceEmulatorKind::smartphone;
        if (const auto key = deviceEmulator::windowKey(event.sym, smartphone)) return key;
        if (const auto scan = deviceEmulator::typingScan(event.sym)) return deviceEmulatorScanKey(scan);
        return keyInvalid;
    }
    // Android's controller events have no physical scancode and are held separately.
    const bool osaris = controlView.revo && revoFamily(*controlView.revo) == RevoFamily::osaris;
    if (event.scancode == SDL_SCANCODE_UNKNOWN && controlView.revo && (osaris || Geofox() || revoHasRecorder(*controlView.revo)))
        if (const auto key = psionControllerKey(event.sym, osaris, Geofox())) return key;
    const auto style = inputControls->style;
    // A controller's Menu and Back.
    if (event.scancode == SDL_SCANCODE_UNKNOWN && event.sym == SDLK_APPLICATION) {
        if (style == DeviceControlStyle::tungstenC) return tungstenCKey(33);
        if (deviceTypeIsPxaTreo5(soc->GetDeviceType()) || soc->GetDeviceType() == deviceTypePalmTreo600) return treoKey(35);
    }
    if (event.scancode == SDL_SCANCODE_UNKNOWN && event.sym == SDLK_HOME && hasKey(*inputControls, keyIdBack)) return keyIdBack;
    if (style == DeviceControlStyle::nokiaN900) {
        static constexpr std::array<SDL_Scancode, 38> keyboard{
            SDL_SCANCODE_LCTRL, SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R,
            SDL_SCANCODE_T, SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I, SDL_SCANCODE_O,
            SDL_SCANCODE_P, SDL_SCANCODE_COMMA, SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_RALT,
            SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_F, SDL_SCANCODE_G,
            SDL_SCANCODE_H, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L, SDL_SCANCODE_PERIOD,
            SDL_SCANCODE_UP, SDL_SCANCODE_RETURN, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_Z, SDL_SCANCODE_X,
            SDL_SCANCODE_C, SDL_SCANCODE_V, SDL_SCANCODE_B, SDL_SCANCODE_N, SDL_SCANCODE_M,
            SDL_SCANCODE_SPACE, SDL_SCANCODE_LEFT, SDL_SCANCODE_DOWN, SDL_SCANCODE_RIGHT};
        if (event.scancode == SDL_SCANCODE_RCTRL) return maemoKey(0);
        if (event.scancode == SDL_SCANCODE_LALT) return maemoKey(13);
        if (event.scancode == SDL_SCANCODE_RSHIFT) return maemoKey(26);
        if (event.scancode == SDL_SCANCODE_KP_ENTER) return maemoKey(25);
        const auto key = std::find(keyboard.begin(), keyboard.end(), event.scancode);
        if (key != keyboard.end()) return n900KeyboardKey(int(key - keyboard.begin())).key;
        if (event.sym == SDLK_F4 || event.sym == SDLK_VOLUMEDOWN) return keyIdHard1;
        if (event.sym == SDLK_F5 || event.sym == SDLK_VOLUMEUP) return keyIdHard2;
        if (event.sym == SDLK_F6) return keyIdHard3;
        if (event.sym == SDLK_F7) return keyIdHard4;
        if (event.sym == SDLK_F10) return keyIdPower;
        return keyInvalid;
    }
    if (style == DeviceControlStyle::nokiaN810) {
        static constexpr std::array<SDL_Scancode, 40> keyboard{
            SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R, SDL_SCANCODE_T,
            SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I, SDL_SCANCODE_O, SDL_SCANCODE_P,
            SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_F,
            SDL_SCANCODE_G, SDL_SCANCODE_H, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L,
            SDL_SCANCODE_COMMA, SDL_SCANCODE_RETURN, SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_C,
            SDL_SCANCODE_V, SDL_SCANCODE_B, SDL_SCANCODE_N, SDL_SCANCODE_M, SDL_SCANCODE_SEMICOLON,
            SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS, SDL_SCANCODE_LALT, SDL_SCANCODE_LSHIFT,
            SDL_SCANCODE_RALT, SDL_SCANCODE_SPACE, SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_PERIOD,
            SDL_SCANCODE_LCTRL, SDL_SCANCODE_RSHIFT};
        const auto key = std::find(keyboard.begin(), keyboard.end(), event.scancode);
        if (key != keyboard.end()) return maemoKey(int(key - keyboard.begin()));
    }
    if (maemoStyle(style) && event.scancode != SDL_SCANCODE_UNKNOWN) {
        switch (event.sym) {
            case SDLK_F1: case SDLK_F2: case SDLK_F3: return keyInvalid;
            case SDLK_F4: return keyIdHard1;
            case SDLK_F5: return keyIdHome;
            case SDLK_F6: return keyIdHard2;
            case SDLK_F7: return keyIdHard3;
            case SDLK_F8: return keyIdHard4;
            case SDLK_F10: return keyIdPower;
            case SDLK_ESCAPE: return keyIdBack;
            default: break;
        }
    }
    if (style == DeviceControlStyle::ux50 || style == DeviceControlStyle::ux40 ||
        style == DeviceControlStyle::th55 || style == DeviceControlStyle::vz90 || deviceNxStyle(style)) {
        switch (event.sym) {
            case SDLK_PAGEUP: return keyIdJogUp;
            case SDLK_PAGEDOWN: return keyIdJogDown;
            case SDLK_END: return keyIdJogPress;
            case SDLK_HOME: return keyIdBack;
            default: break;
        }
    }
    // The jog is on the face and there's no Back.
    if (style == DeviceControlStyle::tj25 || style == DeviceControlStyle::tj27 || style == DeviceControlStyle::tj37) {
        switch (event.sym) {
            case SDLK_PAGEUP: return keyIdJogUp;
            case SDLK_PAGEDOWN: return keyIdJogDown;
            case SDLK_END: return keyIdJogPress;
            default: break;
        }
    }
    const auto key = hostKey(event.sym, *inputControls);
    // Palm hard keys can overlap the Psion matrix. Power is the one shared shortcut.
    return revo && key != keyIdPower ? keyInvalid : key;
}
bool SdlEventHandler::OnScreen(int x,int y) const {
    if (deviceTypeIsSibo5(soc->GetDeviceType()) ||
        (controlView.deviceEmulator && controlView.deviceEmulator->kind == DeviceEmulatorKind::smartphone)) return false;
    // The Revo's touch panel runs past the LCD for the icon bar.
    if (controlView.revo && !controlView.bare) {
        int penX, penY;
        return revoGuestPen(revoDeviceLayout(controlView.keyboard, scale, *controlView.revo), x, y, penX, penY);
    }
    const auto screen = ScreenRect();
    const SDL_Point point{x, y};
    return SDL_PointInRect(&point, &screen);
}
SDL_Rect SdlEventHandler::ScreenRect() const {
    if (controlView.sibo && !controlView.bare)
        return siboDeviceLayout(controlView.keyboard, scale, *controlView.sibo).screen;
    if (controlView.zaurus && !controlView.bare)
        return zaurusDeviceLayout(ScreenWidth(), ScreenHeight(), *controlView.zaurus, scale).screen;
    if (controlView.revo && !controlView.bare) return revoDeviceLayout(controlView.keyboard, scale, *controlView.revo).screen;
    return {int(scale * deviceScreenLeft(*shownControls, controlView)),
            int(scale * deviceScreenTop(*shownControls, controlView)),
            int(scale * ScreenWidth()), int(scale * ScreenHeight())};
}
KeyId SdlEventHandler::ControlAt(int x, int y, KeyId* also) const {
    if (also) *also = keyInvalid;
    if (x < 0 || y < 0) return keyInvalid;
    if (controlView.sibo && !controlView.bare) {
        const auto variant = *controlView.sibo;
        const int index = siboKeyAt(siboDeviceLayout(controlView.keyboard, scale, variant), x, y);
        if (index < 0) return keyInvalid;
        const auto& key = siboArt(variant).keys[index];
        return siboKey(key.column, key.row, soc->GetDeviceType());
    }
    if (controlView.zaurus && !controlView.bare) {
        const int index = zaurusKeyAt(zaurusDeviceLayout(ScreenWidth(), ScreenHeight(), *controlView.zaurus, scale), x, y);
        return index < 0 ? keyInvalid : zaurusArtKey(zaurusArt().keys[index], soc->GetDeviceType());
    }
    if (controlView.revo && !controlView.bare) {
        const int index = revoKeyAt(revoDeviceLayout(controlView.keyboard, scale, *controlView.revo), x, y);
        return index < 0 ? keyInvalid : revoArtKey(revoArt(revoDefaultLegends(*controlView.revo)).keys[index]);
    }
    return deviceControlAt(*shownControls, ScreenWidth(), ScreenHeight(),
                           int((x + 0.5f) / scale), int((y + 0.5f) / scale), controlView, also);
}
int SdlEventHandler::TabletKeyAt(int x, int y) const {
    if (!controlView.zaurus || controlView.bare) return -1;
    const auto layout = zaurusDeviceLayout(ScreenWidth(), ScreenHeight(), *controlView.zaurus, scale);
    const int index = zaurusKeyAt(layout, x, y);
    if (index < 0 || zaurusArt().keys[index].part != ZaurusPart::icons) return -1;
    return index - zaurusKeyIndex("icon-dictionary");
}
bool SdlEventHandler::RouteJornada820Button(const SDL_MouseButtonEvent& event, bool down) {
    if (event.button == SDL_BUTTON_RIGHT) {
        if (jornada820Right != down) soc->PointerMenu(down);
        jornada820Right = down;
        Capture(jornada820Left || jornada820Right);
        return true;
    }
    if (event.button != SDL_BUTTON_LEFT) return false;
    if (down) {
        int x = event.x, y = event.y;
        MapPointer(x, y);
        if (ControlAt(x, y) || (OnTouchpad(x, y) && !OnScreen(x, y))) return false;
    } else if (!jornada820Left) return false;
    if (jornada820Left != down) soc->PointerTouch(down);
    jornada820Left = down;
    Capture(jornada820Left || jornada820Right);
    return true;
}

bool SdlEventHandler::Geofox() const { return soc->GetDeviceType() == deviceTypeGeofoxOne; }
bool SdlEventHandler::OnTouchpad(int x, int y) const {
    if (soc->GetDeviceType() == deviceTypeHpJornada820) {
        const auto pad = jornada820TouchpadRect(*shownControls, ScreenWidth(), ScreenHeight(), controlView);
        const SDL_Point point{int((x + 0.5f) / scale), int((y + 0.5f) / scale)};
        return pad.w ? SDL_PointInRect(&point, &pad) == SDL_TRUE : OnScreen(x, y);
    }
    if (!Geofox() || !controlView.revo || controlView.bare) return false;
    const auto layout = revoDeviceLayout(controlView.keyboard, scale, *controlView.revo);
    const auto pad = revoScaledRect(layout, RevoPart::keyboard, revoGeofoxTouchpadFrame);
    const SDL_Point point{x, y};
    return pad.w > 0 && SDL_PointInRect(&point, &pad);
}
void SdlEventHandler::StartTouchpad(int x, int y, Uint32 at) {
    padX = x;
    padY = y;
    padRestX = padRestY = 0;
    // The mouse holding Touch on the screen keeps it; the pad only strokes.
    if (padTapped && !penDown && at - padTapUpAt <= touchpadTapMs) {
        padHeld = true;
        soc->PointerTouch(true);
    }
    padTapped = false;
}
void SdlEventHandler::EndTouchpad(int x, int y, Uint32 at, bool tap) {
    StrokeTouchpad(x, y);
    if (padHeld) {
        // The second press of a tap then drag; lifted in place it is the double click's second click.
        DropTouchpad();
    } else if (tap && !penDown) {
        soc->PointerTouch(true);
        soc->PointerTouch(false);
        padTapped = true;
        padTapUpAt = at;
    }
}
void SdlEventHandler::DropTouchpad() {
    if (padHeld) soc->PointerTouch(false);
    padHeld = false;
}
void SdlEventHandler::StrokeTouchpad(int x, int y) {
    float k = 1;
    if (soc->GetDeviceType() == deviceTypeHpJornada820) {
        k = 1 / scale;
    } else {
        if (!controlView.revo) return;
        const auto layout = revoDeviceLayout(controlView.keyboard, scale, *controlView.revo);
        if (layout.keyboard.w <= 0) return;
        k = touchpadGain * revoGeometry(layout.variant).bodyWidth / layout.keyboard.w;
    }
    padRestX += (x - padX) * k;
    padRestY += (y - padY) * k;
    padX = x;
    padY = y;
    // Whole guest pixels go now; the fraction waits for the next move.
    const int dx = int(padRestX), dy = int(padRestY);
    padRestX -= dx;
    padRestY -= dy;
    soc->PointerMoveBy(dx, dy);
}

bool SdlEventHandler::MovePen(int x, int y, bool hover) {
    auto move = [&](int px, int py) {
        if (hover) soc->PointerMove(px, py);
        else soc->PenDown(px, py);
    };
    if (controlView.revo && !controlView.bare) {
        int penX, penY;
        const auto layout = revoDeviceLayout(controlView.keyboard, scale, *controlView.revo);
        if (!revoGuestPen(layout, x, y, penX, penY)) return false;
        revoIcon = revoKeyAt(layout, x, y);
        move(penX, penY);
        return true;
    }
    if (OnScreen(x, y)) {
        move(RotateX(x, y), RotateY(x, y));
        return true;
    }
    const int tabletKey = TabletKeyAt(x, y);
    return tabletKey >= 0 && soc->SpitzTabletKeyDown(unsigned(tabletKey));
}
bool SdlEventHandler::SliderGripAt(int x, int y) const {
    if (!sliderSink || controlView.bare) return false;
    const auto panel = ScreenRect();
    int top = panel.y + panel.h, height = 18;
    if (shownControls->sliderHeight) {
        // The Zire 71's lip under the keys, and the base below it round the shutter once it's out.
        const int strip = deviceControlsHeight(*shownControls, ScreenWidth(), controlView);
        if (controlView.sliderOpen) height += shownControls->sliderHeight;
        top += (strip - height) * scale;
        if (ControlAt(x, y)) return false;
    }
    return std::abs(x - (panel.x + panel.w / 2)) < 48 * scale &&
           y >= top && y < top + height * scale;
}

void SdlEventHandler::FinishSliderDrag(float dx, float dy) {
    // A tap, short slip or mostly sideways movement leaves the slider where it is.
    // The Tungsten T's slider opens downwards. On the Zire 71 the face goes up.
    const bool lifts = shownControls->sliderHeight;
    const bool closed = lifts ? !controlView.sliderOpen : controlView.sliderClosed;
    const float distance = closed != lifts ? dy : -dy;
    if (distance >= 24 * scale && distance >= 2 * std::abs(dx)) sliderSink(closed);
}

void SdlEventHandler::ReleasePointer() {
    pointerDial = {};
    sliderPointer.reset();
    if (padPointer) DropTouchpad();
    padPointer = padTap = false;
    if (pointerMenu) {
        soc->PointerMenu(false);
        pointerMenu = false;
    }
    if (pointerStick) {
        pointerStick = false;
        pointerPressPending = false;
        pointerPosition = {};
        UpdateStick();
    }
    if (pointerKey) {
        if (!hardKeys[pointerKey] && !builtInHolds[pointerKey]) soc->KeyUp(pointerKey);
        pointerKey=keyInvalid; redrawRequested=true;
    }
    if (penDown) {
        soc->PenUp();
        penDown = false;
        revoIcon = -1;
    }
    Capture(false);
}
void SdlEventHandler::Capture(bool on) {
    capture.store(on, std::memory_order_relaxed);
    if (directCapture) SDL_CaptureMouse(on ? SDL_TRUE : SDL_FALSE);
}
// Touch screens: each finger is the pen (one at most) or one held button. Track at most sixteen
// accepted contacts; excess contacts wait for a new down. SDL's touch-to-mouse copies are ignored.
void SdlEventHandler::HandleFinger(const SDL_TouchFingerEvent& event) {
    Finger* finger = nullptr;
    for (auto& item : fingers)
        if (item.active && item.touch == event.touchId && item.id == event.fingerId) finger = &item;
    const auto size = deviceControlSize(*shownControls, ScreenWidth(), ScreenHeight(), controlView);
    int windowWidth = int(scale * size.x), windowHeight = int(scale * size.y);
    if (auto* window = SDL_GetWindowFromID(event.windowID)) SDL_GetWindowSize(window, &windowWidth, &windowHeight);
    int x = int(std::floor(event.x * windowWidth)), y = int(std::floor(event.y * windowHeight));
    MapPointer(x, y);
    auto press = [&](KeyId key) {
        if (key && ++builtInHolds[key] == 1 && !hardKeys[key] && pointerKey != key) soc->KeyDown(key);
    };
    auto unpress = [&](KeyId key) {
        if (key && --builtInHolds[key] == 0 && !hardKeys[key] && pointerKey != key) soc->KeyUp(key);
    };
    auto keysAt = [&](int x, int y, KeyId& also) {
        return ControlAt(x, y, &also);
    };
    auto release = [&] {
        unpress(finger->key);
        unpress(finger->also);
        if (finger->pen) {
            if (!Geofox()) soc->PenUp();
            revoIcon = -1;
        }
        const bool stickFinger = finger->stick;
        *finger = {}; redrawRequested = true;
        if (stickFinger) UpdateStick();
    };
    auto geofoxTap = [&] {
        return finger->pressPending && std::hypot(x - finger->downX, y - finger->downY) <= 5 * scale;
    };
    if (event.type == SDL_FINGERUP) {
        if (!finger) return;
        if (finger->slider) FinishSliderDrag(x - finger->downX, y - finger->downY);
        if (Geofox() && finger->pen && geofoxTap() && !padHeld && MovePen(x, y))
            soc->PenUp();
        if (finger->dial.key) LiftDial(finger->dial, x, y);
        if (finger->stick && HoldStill(finger->pressPending, finger->downX, finger->downY, x, y))
            TapControl(keyIdStickPress);
        if (finger->pad)
            EndTouchpad(x, y, event.timestamp,
                        finger->pressPending && std::hypot(x - finger->downX, y - finger->downY) <= 5 * scale &&
                            event.timestamp - finger->downAt <= touchpadTapMs);
        release();
        return;
    }
    if (event.type == SDL_FINGERDOWN) {
        if (finger) return;
        for (auto& item : fingers) if (!item.active) { finger = &item; break; }
        if (!finger) return;
        if (SliderGripAt(x, y)) {
            *finger = {};
            finger->active = finger->slider = true;
            finger->touch = event.touchId;
            finger->id = event.fingerId;
            finger->downX = x;
            finger->downY = y;
            return;
        }
        const bool pen = (soc->GetDeviceType() != deviceTypeHpJornada820 && OnScreen(x, y)) ||
                         TabletKeyAt(x, y) >= 0;
        if (pen && padHeld) return;
        // One finger at a time strokes the Geofox touchpad, and never the screen as well.
        if (!pen && OnTouchpad(x, y)) {
            if (padPointer) return;
            for (const auto& item : fingers) if (item.active && item.pad) return;
            *finger = {};
            finger->active = finger->pad = finger->pressPending = true;
            finger->touch = event.touchId;
            finger->id = event.fingerId;
            finger->downX = x;
            finger->downY = y;
            finger->downAt = event.timestamp;
            StartTouchpad(x, y, event.timestamp);
            return;
        }
        if (!pen) {
            if (const auto dial = StartDial(x, y); dial.key) {
                if (pointerDial.key || std::any_of(fingers.begin(), fingers.end(), [](const Finger& f) { return f.dial.key; })) return;
                *finger = {};
                finger->active = true;
                finger->touch = event.touchId;
                finger->id = event.fingerId;
                finger->dial = dial;
                return;
            }
        }
        // One finger at a time holds the stick; it keeps it until it lifts, even off the well.
        if (!pen && deviceStickGrab(StickWell(), (x + 0.5f)/scale, (y + 0.5f)/scale)) {
            for (const auto& item : fingers) if (item.active && item.stick) return;
            const float downX = (x + 0.5f)/scale, downY = (y + 0.5f)/scale;
            const bool knob = deviceStickKnobAt(StickWell(), downX, downY);
            *finger = {true, false, true, event.touchId, event.fingerId, keyInvalid, keyInvalid,
                       knob ? DeviceStick{0, 0, true} : TouchStick(x, y), knob, downX, downY};
            UpdateStick();
            return;
        }
        KeyId also = keyInvalid;
        const KeyId key = keysAt(x, y, also);
        if (!key && !pen) return;
        // The tap holds Power by itself; the finger isn't tracked.
        if (!pen && TapZaurusPower(key)) return;
        if (pen) {
            if (penDown) return;
            for (const auto& item : fingers) if (item.active && item.pen) return;
            also = keyInvalid;
        }
        *finger = {true, pen, false, event.touchId, event.fingerId, key, also};
        if (Geofox() && pen) {
            finger->pressPending = true;
            finger->downX = x;
            finger->downY = y;
        }
        press(key);
        press(also);
        redrawRequested = true;
    }
    if (!finger || !finger->active || finger->slider) return;
    if (finger->dial.key) {
        MoveDial(finger->dial, x, y);
        return;
    }
    if (finger->pad) {
        if (std::hypot(x - finger->downX, y - finger->downY) > 5 * scale) finger->pressPending = false;
        StrokeTouchpad(x, y);
        return;
    }
    if (finger->stick) {
        if (HoldStill(finger->pressPending, finger->downX, finger->downY, x, y)) return;
        finger->position = TouchStick(x, y);
        UpdateStick();
        return;
    }
    if (finger->pen) {
        if (Geofox() && event.type == SDL_FINGERMOTION) finger->pressPending = geofoxTap();
        if (!MovePen(x, y, Geofox())) release();
    } else {
        // A button finger rolling onto another button lets go of the old key and presses the new
        // one; off any button it just lets go. On the pad's arrows it slides through diagonals.
        KeyId also = keyInvalid;
        const KeyId key = keysAt(x, y, also);
        if (key == finger->key && also == finger->also) return;
        if (!key) { release(); return; }
        // Rolling onto the Zaurus Power taps it: the finger lets go and the tap holds it.
        if (controlView.zaurus && !controlView.bare && key == keyIdPower) {
            TapZaurusPower(key);
            release();
            return;
        }
        const KeyId oldKey = finger->key, oldAlso = finger->also;
        finger->key = key;
        finger->also = also;
        // Press the new keys before letting go of the old so a key kept across the move stays down.
        if (key != oldKey && key != oldAlso) press(key);
        if (also && also != oldKey && also != oldAlso) press(also);
        if (oldKey != key && oldKey != also) unpress(oldKey);
        if (oldAlso && oldAlso != key && oldAlso != also) unpress(oldAlso);
        redrawRequested = true;
    }
}
void SdlEventHandler::ReleaseFingers() {
    for (auto& finger : fingers) {
        if (!finger.active) continue;
        for (const KeyId key : {finger.key, finger.also})
            if (key && --builtInHolds[key] == 0 && !hardKeys[key] && pointerKey != key) soc->KeyUp(key);
        if (finger.pen) {
            if (!Geofox()) soc->PenUp();
            revoIcon = -1;
        }
        if (finger.pad) DropTouchpad();
        finger = {};
    }
    UpdateStick();
    redrawRequested = true;
}

void SdlEventHandler::SetAppActive(bool active) {
    appActive = active;
    if (active) { padFocused = true; UpdateGamepad(); }
    else if (!SDL_GetKeyboardFocus()) ReleaseInputs(true);
}

void SdlEventHandler::ReleaseInputs(bool keepTimedHolds) {
    if (!keepTimedHolds) {
        ReleaseReplayKeys();
        ReleaseTimedPower();
    }
    ReleaseFingers();
    ReleasePointer();
    soc->ReleaseKeyboard();
    if (jornada820Left) soc->PointerTouch(false);
    if (jornada820Right) soc->PointerMenu(false);
    jornada820Left = jornada820Right = false;
    if (soc->GetDeviceType() == deviceTypeIpaq210 || deviceTypeIsN8x05(soc->GetDeviceType())) {
        auto& dock = deviceTypeIsN8x05(soc->GetDeviceType()) ? static_cast<NokiaN8x0Soc*>(soc)->UsbHostAccessory()
                                                       : static_cast<SocIpaq210*>(soc)->UsbDock();
        dock.ReleaseKeyboard();
        if (usbMouseButtons) dock.Mouse(0, 0, 0);
        usbMouseButtons = 0;
    }
    stickKeys = 0;
    // The controllers' buttons are let go with the built-in holds below. Their sticks are only
    // taken off the device: the axes stay, so a stick still pushed is back when focus returns.
    for (auto& entry : pads) {
        PadReading kept;
        for (const PadAxis axis : {controllerMap.stickX.axis, controllerMap.stickY.axis}) {
            switch (axis) {
                case PadAxis::leftX: kept.leftX = entry.second.leftX; break;
                case PadAxis::leftY: kept.leftY = entry.second.leftY; break;
                case PadAxis::rightX: kept.rightX = entry.second.rightX; break;
                case PadAxis::rightY: kept.rightY = entry.second.rightY; break;
                case PadAxis::leftTrigger: kept.leftTrigger = entry.second.leftTrigger; break;
                case PadAxis::rightTrigger: kept.rightTrigger = entry.second.rightTrigger; break;
                default: break;
            }
        }
        entry.second = kept;
    }
    padFocused = false;
    padKeys = 0;
    padStick = {};
    padDirections = {};
    UpdateStick();
    hostKeys.fill(false); codeHolds.fill(0);
    for (unsigned key=1;key<hardKeys.size();++key) {
        const unsigned timed = unsigned(replayKeys[key]) + unsigned(key == keyIdPower && powerTapHeld);
        if ((hardKeys[key] || builtInHolds[key]) && !timed) soc->KeyUp(static_cast<KeyId>(key));
        hardKeys[key]=false;
        builtInHolds[key]=timed;
    }
    builtInHeld.fill(keyInvalid);
    modifiersHeld.fill(keyInvalid);
    redrawRequested=true;
}
SDL_Rect SdlEventHandler::StickWell() const {
    return deviceStickRect((*shownControls), ScreenWidth(), ScreenHeight(), controlView);
}
// x and y are window pixels after MapPointer, as for the keys.
DeviceStick SdlEventHandler::TouchStick(int x, int y) const {
    return deviceStickAt(StickWell(), (x + 0.5f) / scale, (y + 0.5f) / scale);
}
bool SdlEventHandler::HoldStill(bool& pending, float downX, float downY, int x, int y) const {
    if (pending && deviceStickDragged(StickWell(), downX, downY, (x + 0.5f)/scale, (y + 0.5f)/scale)) pending = false;
    return pending;
}
SdlEventHandler::DialGesture SdlEventHandler::StartDial(int x, int y) const {
    if (shownControls->style != DeviceControlStyle::vz90) return {};
    const auto disc = deviceDialRect(*shownControls, ScreenWidth(), ScreenHeight(), controlView);
    const float px = (x + 0.5f) / scale, py = (y + 0.5f) / scale;
    if (!deviceDialRing(disc, px, py)) return {};
    return {ControlAt(x, y), px, py, deviceDialAngle(disc, px, py)};
}

void SdlEventHandler::MoveDial(DialGesture& gesture, int x, int y) {
    const auto disc = deviceDialRect(*shownControls, ScreenWidth(), ScreenHeight(), controlView);
    const float px = (x + 0.5f) / scale, py = (y + 0.5f) / scale;
    if (!gesture.dragged) {
        if (!deviceDialDragged(disc, gesture.startX, gesture.startY, px, py)) return;
        gesture.dragged = true;
    }
    const int steps = deviceDialSteps(disc, gesture.angle, px, py);
    if (!steps) return;
    const KeyId key = steps > 0 ? keyIdJogDown : keyIdJogUp;
    for (int step = 0; step < std::abs(steps); ++step) TapControl(key);
    dialTurn = std::remainder(dialTurn + steps * deviceDialNotch, 12 * deviceDialNotch);
    redrawRequested = true;
}

void SdlEventHandler::LiftDial(DialGesture& gesture, int x, int y) {
    MoveDial(gesture, x, y);
    if (!gesture.dragged) TapControl(gesture.key);
    gesture = {};
}

void SdlEventHandler::TapControl(KeyId key) {
    if (!hardKeys[key] && !builtInHolds[key] && pointerKey != key) {
        soc->KeyDown(key);
        soc->KeyUp(key);
    }
    redrawRequested = true;
}
void SdlEventHandler::UpdateStick() {
    DeviceStick now{};
    const Finger* held = nullptr;
    for (const auto& finger : fingers) if (finger.active && finger.stick) held = &finger;
    if (held) now = held->position;
    else if (pointerStick) now = pointerPosition;
    else if (padStick.held) now = padStick;
    else if (stickKeys) {
        float x = float((stickKeys & 8) != 0) - float((stickKeys & 4) != 0);
        float y = float((stickKeys & 2) != 0) - float((stickKeys & 1) != 0);
        const float length = std::hypot(x, y);
        if (length > 1) { x /= length; y /= length; }
        now = {x, y, true};
    }
    if (now == stick) return;
    stick = now;
    soc->AnalogStick(stick.x, stick.y);
}
bool SdlEventHandler::Rumble(bool on, uint64_t nowUsec) {
    controllers->SetRumble(on);
    if (controllers == &ownControllers) controllers->Service(nowUsec);
    return controllers->CanRumble();
}

void SdlEventHandler::SetHostControllers(HostControllers* shared) {
    controllers = shared ? shared : &ownControllers;
    controllers->SetWanted(ControllersWanted());
}

void SdlEventHandler::ScanControllers() {
    controllers->SetWanted(ControllersWanted());
    controllers->RequestScan();
    if (controllers == &ownControllers) controllers->ServiceScan();
}

bool SdlEventHandler::ControllersWanted() const {
    return inputControls->style == DeviceControlStyle::zodiac || soc->GamepadSupported() || !controllerMap.keys.empty();
}
// A map with keys on a device that had none opens the controllers already connected.
void SdlEventHandler::SetControllerMap(const ControllerMap& map) {
    controllerMap = map;
    if (ControllersWanted()) ScanControllers();
    else controllers->SetWanted(false);
    UpdateGamepad();
}
// A controller key is held if any controller holds it. The Zodiac's stick (the map's stick axes) is the one moved last, or while that one is at rest or gone, the first controller with it pushed.
// A key the controller holds counts with the built-in holds, so a key held some other way too goes
// down once and comes up when the last of them lets go.
void SdlEventHandler::UpdateGamepad() {
    const bool zodiac = inputControls->style == DeviceControlStyle::zodiac;
    if (!zodiac && controllerMap.keys.empty() && !padKeys) return;
    if (!padFocused) return;
    PadKeyMask held = 0;
    int16_t stickX = 0, stickY = 0;
    auto pushed = [&](const PadReading& pad) {
        int16_t x, y;
        padStickAxes(pad, controllerMap, x, y);
        if (!x && !y) return false;
        stickX = x;
        stickY = y;
        return true;
    };
    bool found = false;
    if (auto it = pads.find(lastStickPad); it != pads.end()) found = pushed(it->second);
    for (auto& entry : pads) {
        held |= padKeysHeld(entry.second);
        if (!found) found = pushed(entry.second);
    }
    const GamepadInput input = gamepadInput(controllerMap, held, stickX, stickY,
                                            zodiac, soc->GamepadAttached(), &padDirections,
                                            controlView.revo && revoHasRecorder(*controlView.revo),
                                            controlView.revo && revoFamily(*controlView.revo) == RevoFamily::osaris, Geofox());
    for (unsigned key = 1; key < keyIdCount; ++key) {
        const DeviceKeyMask bit = deviceKeyBit(KeyId(key));
        if ((input.keys & bit) == (padKeys & bit)) continue;
        const bool heldElsewhere = hardKeys[key] || pointerKey == KeyId(key);
        if (input.keys & bit) {
            if (++builtInHolds[key] == 1 && !heldElsewhere) soc->KeyDown(KeyId(key));
        } else if (--builtInHolds[key] == 0 && !heldElsewhere) {
            soc->KeyUp(KeyId(key));
        }
        redrawRequested = true;
    }
    padKeys = input.keys;
    padStick = input.stick;
    UpdateStick();
}
DeviceKeyMask SdlEventHandler::PressedButtons() const {
    DeviceKeyMask pressed=pointerKey ? deviceKeyBit(pointerKey) : 0;
    for (unsigned key=1;key<hardKeys.size();++key) if(hardKeys[key] || builtInHolds[key])pressed|=deviceKeyBit(KeyId(key));
    return pressed;
}

// Map pixel centres before truncation so fractional scales keep taps on the drawn pixel.
int SdlEventHandler::RotateX(int x, int y) {
    const auto screen = ScreenRect();
    x -= screen.x;
    y -= screen.y;
    switch (rotation) {
        case Rotation::landscape_90:
            return int((scale * width - 0.5f - y) / scale);

        case Rotation::portrait_180:
            return int((scale * width - 0.5f - x) / scale);

        case Rotation::landscape_270:
            return int((y + 0.5f) / scale);

        default:
            return int((x + 0.5f) / scale);
    }
}

int SdlEventHandler::RotateY(int x, int y) {
    const auto screen = ScreenRect();
    x -= screen.x;
    y -= screen.y;
    switch (rotation) {
        case Rotation::landscape_90:
            return int((x + 0.5f) / scale);

        case Rotation::portrait_180:
            return int((scale * PanelHeight() - 0.5f - y) / scale);

        case Rotation::landscape_270:
            return int((scale * PanelHeight() - 0.5f - x) / scale);

        default:
            return int((y + 0.5f) / scale);
    }
}
