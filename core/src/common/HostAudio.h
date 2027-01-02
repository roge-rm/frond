#pragma once

#include "device_profile5.h"

namespace frondAudio {

struct HostAudio {
    bool speaker{}, microphone{}, headphones{}, preferJack{}, refused{}, desktopQueue{}, androidQueue{};

    explicit HostAudio(int type) {
        const auto* p = deviceProfile5(type);
        if (!p) return;
        const auto board = p->board;
        const auto os = deviceProfileOs5(*p);
        speaker = p->capabilities.sound;
        microphone = p->capabilities.microphone;
        // Several boards expose the jack as a board input outside the hardware mask.
        headphones = deviceProfileRuns5(*p, DeviceHardware5::headphones) ||
                     deviceProfileHasPalmBoardInputs5(type) || deviceTypeIsZaurusNand5(type) ||
                     board == DeviceBoard5::pxa255H4350 || board == DeviceBoard5::pxa310Ipaq210 ||
                     board == DeviceBoard5::sa1110Jornada720;
        preferJack = p->cohort == DeviceCohort5::spitzNand;
        refused = board == DeviceBoard5::imx1Zodiac || board == DeviceBoard5::imx1ClieTj ||
                  board == DeviceBoard5::s3c2410Z22 || deviceTypeIsPalmOmap15xx5(type);
        // Other unsupported runners keep a grey row where the app lists all settings.
        androidQueue = os != DeviceOs5::geos && !deviceProfileRuns68k5(type) && os != DeviceOs5::epoc && os != DeviceOs5::magiccap &&
                       board != DeviceBoard5::sh7707HpLx && board != DeviceBoard5::s3c2410DeviceEmulator &&
                       os != DeviceOs5::symbian;
        desktopQueue = deviceProfileRunnerEligible5(type) || board == DeviceBoard5::s3c2442Rx1950 ||
                       board == DeviceBoard5::s3c2442Rx5915 || board == DeviceBoard5::pxa270Spitz ||
                       board == DeviceBoard5::pxa255H4350 || board == DeviceBoard5::pxa310Ipaq210;
    }

    // The Device Emulator stores car kit, headset and speaker as bits 0, 1 and 2.
    static constexpr int speakerphone = 4;

    bool lowLatency(bool desktop) const { return speaker && !refused && (desktop ? desktopQueue : androidQueue); }
    static const char* option(bool qualified) { return qualified ? "--fast-audio" : "--low-latency-queue"; }
    const char* jack(bool restore) const {
        return headphones ? (preferJack && restore ? "headphones-preference" : "headphones") : "";
    }
    static const char* playback(bool enabled) { return enabled ? "audio-on" : "audio-off"; }
    static const char* mode(bool enabled) { return enabled ? "on" : "off"; }
};

}  // namespace frondAudio
