#pragma once

#include <algorithm>
#include <utility>
#include <string>
#include <string_view>
#include "BatteryPower.h"
#include "device_profile5.h"

namespace frondControl {

// Pure requests. The caller owns the link, confirms destructive operations and applies successful replies.
enum class Action {
    Power, Reset, HardReset, HotSync, NetPadPower, Hold, Cradle, Flip, Case, Lid, BatteryDoor,
    Remote, Slider, ZaurusLid, ZaurusDoor, Battery, Screenshot, BatteryLaunch, BatterySet
};
enum class Result { Ready, Unsupported, Invalid };
struct Request {
    Result result;
    const char* command = "";
    std::string argument{};
    bool destructive = false;
    explicit operator bool() const { return result == Result::Ready; }
};

struct BatteryState {
    bool supported, charging;
};

class MachineControl {
public:
    explicit MachineControl(int type) : type(type), profile(deviceProfile5(type)) {}

    bool supports(Action action) const {
        if (!profile || type == deviceTypeInvalid) return false;
        switch (action) {
            case Action::BatteryLaunch: case Action::BatterySet:
            case Action::Power: case Action::Reset: case Action::Battery: case Action::Screenshot:
                return true;
            case Action::HardReset: {
                const auto os = deviceProfileOs5(*profile);
                return os == DeviceOs5::palmOs || os == DeviceOs5::windowsCe || os == DeviceOs5::epoc ||
                       os == DeviceOs5::newtonOs || profile->board == DeviceBoard5::rita || deviceTypeIsMaemo5(type) ||
                       deviceTypeIsCorgi5(type) || deviceTypeIsPoodle5(type) || type == deviceTypeA300 ||
                       type == deviceTypeTosa || type == deviceTypeZaurusCollie || deviceTypeIsNokiaS80v25(type);
            }
            case Action::Hold: return profile->frontend.holdSupported;
            case Action::Cradle: return deviceTypeIsZodiac5(type);
            case Action::HotSync: return deviceProfileHasHotSyncButton5(type);
            case Action::Flip: return profile->board == DeviceBoard5::rita;
            case Action::BatteryDoor: return type == deviceTypeH4350;
            case Action::Case: return deviceTypeIsPsionEpoc5(type) && type != deviceTypePsionNetPad && type != deviceTypeGeofoxOne;
            case Action::NetPadPower: return type == deviceTypePsionNetPad;
            case Action::Lid: return deviceProfileRuns5(*profile, DeviceHardware5::lid);
            case Action::Slider: return deviceTypeHasSlider5(type);
            case Action::ZaurusDoor: return deviceTypeIsZaurus5(type);
            case Action::ZaurusLid: case Action::Remote: return deviceTypeIsZaurusClamshell5(type);
        }
        return false;
    }

    bool externalPowerLabel() const {
        return profile && (deviceTypeIsPsion5mxFamily5(type) || type == deviceTypePsionSeries5 ||
                           type == deviceTypeOregonOsaris || type == deviceTypeGeofoxOne || type == deviceTypeHp360lx ||
                           type == deviceTypeIpaq210 || deviceTypeIsSibo5(type) || deviceTypeIsJornada5(type) ||
                           type == deviceTypeZaurusCollie);
    }

    bool chargingEmulated() const { return profile && deviceProfileChargingEmulated5(*profile); }

    Result backupBattery(unsigned level) const {
        if (!profile || !deviceTypeIsNewton5(type)) return Result::Unsupported;
        return level <= 100 ? Result::Ready : Result::Invalid;
    }

    // Power and screenshot arguments are replay contents. Write them to a private file before sending.
    Request request(Action action, bool on = false, std::string_view value = {}) const {
        if (!supports(action)) return {Result::Unsupported};
        constexpr auto ready = Result::Ready;
        switch (action) {
            case Action::Power: {
                const int ms = deviceTypeIsZaurusNand5(type) ? 2750 : type == deviceTypeHp360lx ? 250 : 80;
                return {ready, "input-replay", "0 key-down power\n" + std::to_string(ms) + " key-up power\n"};
            }
            case Action::Reset: return {ready, "reset"};
            case Action::HardReset: return {ready, "hard-reset", {}, true};
            case Action::HotSync: return {ready, "hotsync"};
            case Action::NetPadPower: return {ready, "psion-power"};
            case Action::Hold: return {ready, "hold", on ? "on" : "off"};
            case Action::Cradle: return {ready, "cradle", on ? "attached" : "detached"};
            case Action::Flip: return {ready, "rita-flip", on ? "open" : "closed"};
            case Action::Case: return {ready, "psion-case", on ? "open" : "closed"};
            case Action::Lid:
                return {ready, profile->cohort == DeviceCohort5::communicatorFlash ? "geos-lid" :
                               (deviceTypeIsNokiaS80v25(type) || deviceTypeIsLinda5(type)) ? "fold" : "treo-lid", on ? "open" : "closed"};
            case Action::BatteryDoor: return {ready, "ipaq-battery-door", on ? "open" : "closed"};
            case Action::Slider: return {ready, "--slider", on ? "open" : "closed"};
            case Action::ZaurusDoor: return {ready, "zaurus-battery-door", on ? "locked" : "unlocked"};
            case Action::ZaurusLid:
                if (value == "open" || value == "closed" || value == "folded")
                    return {ready, "zaurus-lid", std::string(value)};
                break;
            case Action::Remote:
                for (const auto key : {"play", "stop", "previous", "next", "volume-down", "volume-up", "mute"})
                    if (value == key) return {ready, "zaurus-remote-key", std::string(key) + (on ? " down" : " up")};
                break;
            case Action::Battery: return {ready, "battery-state"};
            case Action::BatteryLaunch: case Action::BatterySet: {
                BatteryPower power;
                if (value.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789 ") != value.npos ||
                    !BatteryPower::Parse(std::string(value), power)) break;
                return {ready, action == Action::BatteryLaunch ? "--battery" : "battery", std::string(value)};
            }
            case Action::Screenshot: {
                auto lines = snapshotReplay(value);
                if (!lines.empty()) return {ready, "input-replay", std::move(lines)};
                break;
            }
        }
        return {Result::Invalid};
    }

    static BatteryState batteryState(std::string_view reply) {
        constexpr std::string_view end = " no-charging";
        return {reply != "unavailable", reply.size() < end.size() || reply.substr(reply.size() - end.size()) != end};
    }

    static std::string battery(std::string_view mode, int level, bool charging, int host, bool plugged, bool canCharge) {
        const auto percent = std::to_string(std::clamp(mode == "host" ? host : level, 0, 100));
        const bool on = canCharge && (mode == "host" ? plugged : charging);
        return (mode == "host" ? "host " + percent : mode == "level" ? "level " + percent : "max") +
               (on ? " charging" : " battery");
    }

    static std::string screenshotName(std::string_view name, std::string_view stamp) {
        for (auto part : {name, stamp})
            if (part.empty() || unsafe(part) || part.find_first_of("/\\:*?\"<>|") != part.npos ||
                part.find("..") != part.npos) return {};
        return "Frond " + std::string(name) + " " + std::string(stamp) + ".png";
    }

    static std::string snapshotReplay(std::string_view path) {
        // Only the app supplies a full path. Never interpret a relative label as a replay path.
        if (path.empty() || unsafe(path)) return {};
        const bool drive = path.size() > 2 && path[1] == ':' && (path[2] == '/' || path[2] == '\\');
        if (path.front() != '/' && !drive && path.substr(0, 2) != "\\\\") return {};
        const auto file = path.substr(path.find_last_of("/\\") + 1);
        if (file.empty() || file == "." || file.find("..") != file.npos) return {};
        for (auto rest = path;;) {
            const auto i = rest.find_first_of("/\\");
            if (rest.substr(0, i) == "..") return {};
            if (i == rest.npos) break;
            rest.remove_prefix(i + 1);
        }
        std::string out = "0 snapshot \"";
        for (char c : path) {
            if (c == '\\' || c == '"') out += '\\';
            out += c;
        }
        return out + "\"\n";
    }

private:
    int type;
    const DeviceProfile5* profile;
    static bool unsafe(std::string_view text) {
        return text.find_first_of("\r\n") != text.npos || text.find('\0') != text.npos;
    }
};

}
