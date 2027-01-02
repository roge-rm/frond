#include "EmateKeys.h"
#include "newton_voyager.h"

#include "InputReplay.h"

#include "newton_machine.h"
#include "IrKeyboardMapping.h"
#include "WorkaboutKeys.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <unordered_map>

#include "SdlRenderer.h"
#include "SoC.h"
#include "guest_tools/ToolText.h"

bool InputReplay::Load(const std::string& path, const SoC* soc, int width, int height, std::string& error) {
    // GetDeviceType only reads the board's type.
    const auto device = soc ? const_cast<SoC*>(soc)->GetDeviceType() : deviceTypeInvalid;
    const auto* profile = deviceProfile5(device);
    if (profile && profile->board == DeviceBoard5::rita)
        return Load(path, profile->frontend.width, profile->frontend.height, error);
    int left, top, right, bottom;
    const bool revo = deviceTypeIsPsionEpoc5(device);
    if (soc && soc->PenPanel(left, top, right, bottom)) return Load(path, right + 1, bottom + 1, error, left, top, revo);
    return Load(path, width, height, error);
}

void InputReplay::Reset() {
    static uint64_t loads = 0;
    id = ++loads;
    events.clear();
    snapshots.clear();
    next = 0;
    paused = false;
}

void InputReplay::LoadKeyPress(KeyId key, KeyId modifier) {
    Reset();
    if (modifier != keyInvalid) events.push_back({0, Kind::keyDown, 0, 0, modifier, {}});
    const uint64_t press = modifier == keyInvalid ? 0 : 70;
    events.push_back({press, Kind::keyDown, 0, 0, key, {}});
    events.push_back({press + 300, Kind::keyUp, 0, 0, key, {}});
    if (modifier != keyInvalid) events.push_back({press + 370, Kind::keyUp, 0, 0, modifier, {}});
}

bool InputReplay::LoadWorkaboutText(const std::string& text, DeviceType5 type, bool laser) {
    if (text.empty() || text.size() > 256) return false;
    std::vector<WorkaboutKey> keys;
    for (size_t i = 0; i < text.size(); ++i) {
        char ch = text[i];
        if (uint8_t(ch) == 0xc2 && i + 1 < text.size() && uint8_t(text[i + 1]) == 0xa3)
            ch = text[++i];
        const auto key = workaboutCharacter(ch, type, laser);
        if (key.key == keyInvalid) return false;
        keys.push_back(key);
    }
    Reset();
    const KeyId shift = siboKey(2, 0, type);
    uint64_t at = 0;
    bool shifted = false;
    for (const auto [key, needsShift] : keys) {
        if (needsShift != shifted) {
            events.push_back({at, needsShift ? Kind::keyDown : Kind::keyUp, 0, 0, shift, {}});
            at += 100;
            shifted = needsShift;
        }
        events.push_back({at, Kind::keyDown, 0, 0, key, {}});
        events.push_back({at + 100, Kind::keyUp, 0, 0, key, {}});
        at += 200;
    }
    if (shifted) events.push_back({at, Kind::keyUp, 0, 0, shift, {}});
    return true;
}

bool InputReplay::Load(const std::string& path, int width, int height, std::string& error, int left, int top,
                       bool revoKeys, bool emateKeys) {
    Reset();
    std::ifstream file(path);
    if (!file) { error = "cannot open input replay: " + path; return false; }
    const std::unordered_map<std::string, KeyId> keys = {
        // Physical app-button positions work across boards; older names are TX aliases.
        {"hard1", keyIdHard1}, {"hard2", keyIdHard2},
        {"hard3", keyIdHard3}, {"hard4", keyIdHard4},
        {"home", keyIdHard1}, {"home-key", keyIdHome}, {"calendar", keyIdHard2}, {"contacts", keyIdHard3},
        {"web", keyIdHard4}, {"up", keyIdUp}, {"down", keyIdDown},
        {"left", keyIdLeft}, {"right", keyIdRight}, {"center", keyIdSelect},
        {"power", keyIdPower}, {"lid", keyIdLid}, {"voice", keyIdVoice}, {"wireless", keyIdWireless}, {"rotate", keyIdCameraRotate}, {"capture", keyIdCapture},
        {"graffiti", keyIdGraffiti}, {"back", keyIdBack}, {"hold", keyIdHold}, {"hotsync", keyIdHotSync},
        {"jog-up", keyIdJogUp}, {"jog-down", keyIdJogDown}, {"jog-press", keyIdJogPress},
        {"pad-up", keyIdPadUp}, {"pad-down", keyIdPadDown}, {"pad-left", keyIdPadLeft}, {"pad-right", keyIdPadRight},
        {"pad-a", keyIdPadA}, {"pad-b", keyIdPadB}, {"pad-x", keyIdPadX}, {"pad-y", keyIdPadY},
        {"pad-home", keyIdPadHome}, {"pad-menu", keyIdPadMenu}, {"pad-hold", keyIdPadHold},
        {"function", keyIdFunction}, {"bluetooth", keyIdBluetooth}, {"trigger-left", keyIdTriggerLeft},
        {"trigger-right", keyIdTriggerRight}, {"stick-press", keyIdStickPress}};
    std::string line;
    size_t number = 0;
    while (std::getline(file, line)) {
        ++number;
        std::istringstream tokens(line);
        std::string time, command, extra;
        if (!(tokens >> time) || time.front() == '#') continue;
        auto fail = [&]() {
            error = path + ":" + std::to_string(number) + ": invalid replay event";
            return false;
        };
        if (!(tokens >> command) || !std::all_of(time.begin(), time.end(),
            [](unsigned char c) { return std::isdigit(c); })) return fail();
        Event event{};
        try { event.at = std::stoull(time); } catch (...) { return fail(); }
        if (!events.empty() && event.at < events.back().at) return fail();
        if (command == "pen-down" || command == "pen-move") {
            event.kind = Kind::penDown;
            if (!(tokens >> event.x >> event.y) || event.x < left || event.x >= width ||
                event.y < top || event.y >= height) return fail();
        } else if (command == "pen-up") {
            event.kind = Kind::penUp;
        } else if (command == "key-down" || command == "key-up") {
            std::string key;
            if (!(tokens >> key)) return fail();
            const auto named = keys.find(key);
            if (named != keys.end()) {
                if (revoKeys && named->second != keyIdPower) return fail();
                event.key = named->second;
            } else {
                if (key.empty() || !std::all_of(key.begin(), key.end(),
                    [](unsigned char c) { return std::isdigit(c); })) return fail();
                uint64_t id{};
                try { id = std::stoull(key); } catch (...) { return fail(); }
                if (!id || id >= keyIdCount) return fail();
                event.key = static_cast<KeyId>(id);
            }
            event.kind = command == "key-down" ? Kind::keyDown : Kind::keyUp;
        } else if (command == "keyboard-down" || command == "keyboard-up") {
            std::string name;
            if (!(tokens >> std::quoted(name))) return fail();
            const auto scan = SDL_GetScancodeFromName(name.c_str());
            event.x = emateKeys ? emateKeyCode(scan) : irKeyboardCode(scan);
            if (emateKeys ? event.x < 0 : event.x == 0) return fail();
            event.kind=command=="keyboard-down"?Kind::keyboardDown:Kind::keyboardUp;
        } else if (command == "keyboard-attach" || command == "keyboard-detach") {
            event.kind = Kind::keyboardAttach;
            event.x = command == "keyboard-attach";
        } else if (command == "gamepad-attach" || command == "gamepad-detach") {
            event.kind = Kind::gamepadAttach;
            event.x = command == "gamepad-attach";
        } else if (command == "stick") {
            // The analogue stick in hundredths of its travel, right and down positive.
            event.kind = Kind::stick;
            if (!(tokens >> event.x >> event.y) || event.x < -100 || event.x > 100 || event.y < -100 || event.y > 100)
                return fail();
        } else if (emateKeys && (command == "lid-close" || command == "lid-open")) {
            event.kind = Kind::lid;
            event.x = command == "lid-close";
        } else if (emateKeys && command == "contrast") {
            event.kind = Kind::contrast;
            if (!(tokens >> event.x) || event.x < -100 || event.x > 100) return fail();
        } else if (command == "marker") {
            // A guest profiler marker: ID [VALUE]
            event.kind = Kind::marker;
            uint32_t value[2]{};
            unsigned count = 0;
            while (count < 2 && tokens >> extra && extra.front() != '#') {
                uint64_t part;
                if (!frondTools::number(extra, part, UINT32_MAX)) return fail();
                value[count++] = uint32_t(part);
            }
            if (!count) return fail();
            if (!extra.empty() && extra.front() == '#') tokens.ignore(std::numeric_limits<std::streamsize>::max());
            event.x = int(value[0]);
            event.y = int(value[1]);
        } else if (command == "pause") {
            event.kind = Kind::pause;
        } else if (command == "snapshot") {
            event.kind = Kind::snapshot;
            if (!(tokens >> std::quoted(event.path)) || event.path.empty()) return fail();
        } else { return fail(); }
        if ((tokens >> extra) && extra.front() != '#') return fail();
        events.push_back(event);
    }
    if (file.bad()) { error = "failed reading input replay: " + path; return false; }
    return true;
}

void InputReplay::Dispatch(uint64_t elapsedMs, SoC& soc, SdlRenderer& renderer) {
    Dispatch(elapsedMs, soc, [&](const char* path, bool& blank) { return renderer.SaveFramebuffer(path, blank); });
}

void InputReplay::Dispatch(uint64_t elapsedMs, SoC& soc, const std::function<bool(const char*, bool&)>& save,
                           const std::function<bool(KeyId, bool)>& key) {
    while (!paused && next < events.size() && events[next].at <= elapsedMs) {
        const auto& event = events[next++];
        switch (event.kind) {
            case Kind::penDown: soc.PenDown(event.x, event.y); break;
            case Kind::penUp: soc.PenUp(); break;
            case Kind::keyDown: if (!key || !key(event.key, true)) soc.KeyDown(event.key); break;
            case Kind::keyUp: if (!key || !key(event.key, false)) soc.KeyUp(event.key); break;
            case Kind::lid:
            case Kind::contrast: break;
            case Kind::keyboardDown: soc.KeyboardKey(event.x,true); break;
            case Kind::keyboardUp: soc.KeyboardKey(event.x,false); break;
            case Kind::keyboardAttach: soc.AttachKeyboard(event.x); break;
            case Kind::gamepadAttach: soc.AttachGamepad(event.x); break;
            case Kind::stick: soc.AnalogStick(event.x / 100.0f, event.y / 100.0f); break;
            case Kind::marker:
                if (!soc.HostMarker(uint32_t(event.x), uint32_t(event.y)))
                    std::cerr << "replay marker: no guest profiler on this machine" << std::endl;
                break;
            case Kind::pause: paused = true; pausedAtMs = event.at; break;
            case Kind::snapshot: {
                // A failed snapshot is reported but never ends the run.
                bool blank = false;
                if (!save(event.path.c_str(), blank)) {
                    snapshots.push_back("failed");
                    std::cerr << "cannot capture replay snapshot: " << event.path << std::endl;
                } else {
                    const char* result = !blank ? "ok" : soc.LcdEnabled() ? "no-frame" : "lcd-off";
                    snapshots.push_back(result);
                    if (blank) std::cout << "replay snapshot " << result << ", saved a black frame: "
                                         << event.path << std::endl;
                }
                break;
            }
        }
        std::cout << "replay event " << next << " at " << elapsedMs << " ms" << std::endl;
    }
}

bool InputReplay::Timed(const SoC& soc, std::vector<frondTools::TimedInput::Event>& out, std::string& error) const {
    using Timed = frondTools::TimedInput::Event;
    out.clear();
    for (const auto& event : events) {
        Timed next;
        next.at = event.at;
        if (event.kind == Kind::penDown || event.kind == Kind::penUp) {
            next.kind = Timed::Kind::pen;
            next.down = event.kind == Kind::penDown;
            next.x = event.x;
            next.y = event.y;
        } else if (event.kind == Kind::marker) {
            next.kind = Timed::Kind::marker;
            next.id = uint32_t(event.x);
            next.value = uint32_t(event.y);
        } else if ((event.kind == Kind::keyDown || event.kind == Kind::keyUp) && soc.TimedKey(event.key)) {
            next.kind = Timed::Kind::key;
            next.down = event.kind == Kind::keyDown;
            next.id = event.key;
        } else {
            error = "Event " + std::to_string(out.size()) + " can't be timed: use pen, marker and this machine's own keys.";
            return false;
        }
        out.push_back(next);
    }
    return true;
}

bool InputReplay::IsNewtonReplay() const {
    return std::all_of(events.begin(), events.end(), [](const Event& e) {
        return e.kind == Kind::penDown || e.kind == Kind::penUp || e.kind == Kind::snapshot ||
               ((e.kind == Kind::keyDown || e.kind == Kind::keyUp) && e.key == keyIdPower);
    });
}

void InputReplay::DispatchNewton(uint64_t elapsedMs, NewtonMachine& machine,
                                 const std::function<bool(const char*)>& save) {
    while (next < events.size() && events[next].at <= elapsedMs) {
        const auto& e = events[next++];
        switch (e.kind) {
            case Kind::penDown: machine.setPen(e.x, e.y, true); break;
            case Kind::penUp: machine.setPen(0, 0, false); break;
            case Kind::keyDown: machine.pressPower(); break;
            case Kind::snapshot:
                snapshots.push_back(save(e.path.c_str()) ? "ok" : "failed");
                break;
            default: break;
        }
    }
}

bool InputReplay::IsEmateReplay() const {
    return std::all_of(events.begin(), events.end(), [](const Event& e) {
        return e.kind == Kind::penDown || e.kind == Kind::penUp || e.kind == Kind::snapshot ||
               e.kind == Kind::keyboardDown || e.kind == Kind::keyboardUp || e.kind == Kind::lid ||
               e.kind == Kind::contrast;
    });
}

void InputReplay::DispatchEmate(uint64_t elapsedMs, NewtonVoyagerMachine& machine,
                               const std::function<bool(const char*)>& save) {
    while (next < events.size() && events[next].at <= elapsedMs) {
        const auto& e = events[next++];
        switch (e.kind) {
            case Kind::penDown: machine.setPen(e.x, e.y, true); break;
            case Kind::penUp: machine.setPen(0, 0, false); break;
            case Kind::keyboardDown:
            case Kind::keyboardUp:
                machine.setKey(uint8_t(e.x), e.kind == Kind::keyboardDown);
                break;
            case Kind::lid: machine.setLid(e.x != 0); break;
            case Kind::contrast: machine.setContrast(e.x); break;
            case Kind::snapshot: snapshots.push_back(save(e.path.c_str()) ? "ok" : "failed"); break;
            default: break;
        }
    }
}
