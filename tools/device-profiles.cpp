// Public model inventory. This tool never opens firmware or session files.
#include <iostream>
#include <iomanip>
#include <string>
#include "device_profile5.h"
#include "sibo_firmware.h"
#include "a300_firmware.h"

// The largest standard-capacity SD card.
static constexpr uint64_t classicCardBytes = 2048ull << 20;

static const char* cohortName(DeviceCohort5 cohort) {
    switch (cohort) {
        case DeviceCohort5::txNand: return "tx-nor-nand";
        case DeviceCohort5::e2Nand: return "e2-nor-nand";
        case DeviceCohort5::patchedE2: return "patched-e2";
        case DeviceCohort5::paravirtual: return "paravirtual";
        case DeviceCohort5::zire31Nor: return "zire31-nor";
        case DeviceCohort5::tungstenCNor: return "tungsten-c-nor";
        case DeviceCohort5::tungstenT3Nor: return "tungsten-t3-nor";
        case DeviceCohort5::z22Nand: return "z22-nand";
        case DeviceCohort5::zire72Nor: return "zire72-nor";
        case DeviceCohort5::tg50Nor: return "tg50-nor";
        case DeviceCohort5::reserved: return "reserved";
        case DeviceCohort5::ez68k: return "ez68k-rom";
        case DeviceCohort5::tungstenTNor: return "tungsten-t-nor";
        case DeviceCohort5::palmOmap31xNor: return "palm-omap31x-nor";
        case DeviceCohort5::zodiacNor: return "zodiac-nor";
        case DeviceCohort5::vz68k: return "vz68k-rom";
        case DeviceCohort5::sz68k: return "sz68k-rom";
        case DeviceCohort5::rx1950Nand: return "rx1950-nand";
        case DeviceCohort5::rx5915Mdoc: return "rx5915-mdoc";
        case DeviceCohort5::ipaq210Nand: return "ipaq210-nand";
        case DeviceCohort5::nokia770Nand: return "nokia-770-nand";
        case DeviceCohort5::nokiaN8x0OneNand: return "nokia-n8x0-onenand";
        case DeviceCohort5::nokiaN900OneNand: return "nokia-n900-onenand";
        case DeviceCohort5::magiccapRom: return "magic-cap-rom";
        case DeviceCohort5::lindaNor: return "linda-nor";
        case DeviceCohort5::p900Flash: return "p900-flash";
        case DeviceCohort5::p800Flash: return "p800-flash";
        case DeviceCohort5::p910Flash: return "p910-flash";
        case DeviceCohort5::nokiaS80Flash: return "nokia-s80-flash";
        case DeviceCohort5::nokiaE90Flash: return "nokia-e90-flash";
        case DeviceCohort5::spitzNand: return "spitz-nand";
        case DeviceCohort5::collieRom: return "collie-rom";
        case DeviceCohort5::a300Nor: return "a300-nor";
        case DeviceCohort5::newtonRom: return "newton-rom";
        case DeviceCohort5::epoc: return "epoc-rom";
        case DeviceCohort5::treoDiskOnChip: return "treo-diskonchip";
        case DeviceCohort5::tungstenT5DiskOnChip: return "tungsten-t5-diskonchip";
        case DeviceCohort5::lifeDriveNor: return "lifedrive-nor";
        case DeviceCohort5::treo700pNor: return "treo700p-nor";
        case DeviceCohort5::treo680DiskOnChip: return "treo680-diskonchip";
        case DeviceCohort5::centroMdoc: return "centro-mdoc";
        case DeviceCohort5::h4350DiskOnChip: return "h4350-diskonchip";
        case DeviceCohort5::hplxRom: return "hplx-rom";
        case DeviceCohort5::siboRom: return "sibo-rom";
        case DeviceCohort5::deviceEmulator: return "device-emulator";
        case DeviceCohort5::clieHhe: return "clie-hhe";
        case DeviceCohort5::clieTj: return "clie-tj";
        case DeviceCohort5::aximX51vDiskOnChip: return "axim-x51v-diskonchip";
        case DeviceCohort5::be300Nand: return "be300-nand";
        case DeviceCohort5::jornada720Rom: return "jornada720-rom";
        case DeviceCohort5::communicatorFlash: return "communicator-flash";
        case DeviceCohort5::jornada820Rom: return "jornada820-rom";
    }
    return "unknown";
}

// The parts in a DeviceHardware5 mask as a JSON array of names.
static std::string hardwareList(uint64_t mask) {
    std::string out = "[";
    for (auto part : deviceHardwareAll5)
        if (mask & uint64_t(part)) out += std::string(out.size() > 1 ? "," : "") + '"' + deviceHardwareName5(part) + '"';
    return out + "]";
}

const char* storageKind(DeviceStorageSlot5 kind) {
    switch (kind) {
        case DeviceStorageSlot5::sd: return "sd";
        case DeviceStorageSlot5::memoryStick: return "memory-stick";
        case DeviceStorageSlot5::mmc: return "mmc";
        case DeviceStorageSlot5::pcCard: return "pc-card";
        case DeviceStorageSlot5::none: return "none";
    }
    return "none";
}

int main() {
    std::cout << "{\"validation\":\"geometry only; boot compatibility requires separate evidence\",\"groups\":[";
    for (size_t n = 0; n < sizeof(deviceGroups5) / sizeof(deviceGroups5[0]); ++n)
        std::cout << (n ? "," : "") << std::quoted(deviceGroupName5(deviceGroups5[n]));
    std::cout << "],\"psion_pro_firmware\":{";
    auto firmware = [](const char* key, const DeviceFirmwareFile5& file) {
        std::cout << std::quoted(key) << ":{\"name\":" << std::quoted(file.name) << ",\"bytes\":"
                  << file.bytes << ",\"sha256\":" << std::quoted(file.sha256) << '}';
    };
    firmware("boot_flash", psion5mxProBootFlash5);
    std::cout << ',';
    firmware("german_os", psion5mxProGermanOs5);
    std::cout << ',';
    firmware("english_os", psion5mxProEnglishOs5);
    std::cout << "},\"psion_netbook_firmware\":{";
    firmware("boot_flash", psionNetBookBootFlash5);
    std::cout << ',';
    firmware("os", psionNetBookOs5);
    std::cout << "},\"psion_series5_firmware\":{";
    bool firstFirmware = true;
    for (const auto& image : psionSeries5Firmware5) {
        if (!firstFirmware) std::cout << ',';
        firstFirmware = false;
        firmware(image.name, image);
    }
    std::cout << "},\"sibo_firmware\":{";
    firstFirmware = true;
    for (const auto& image : sibo::supported) {
        if (!firstFirmware) std::cout << ',';
        firstFirmware = false;
        const auto* profile = deviceProfile5(image.type);
        firmware(profile->name, {profile->displayName, profile->norSize, image.sha256});
    }
    std::cout << "},\"a300_firmware\":{\"bytes\":" << a300Firmware::updaterBytes << ",\"sha256\":[";
    bool firstA300Hash = true;
    for (const auto hash : a300Firmware::stockHashes) {
        if (!firstA300Hash) std::cout << ',';
        firstA300Hash = false;
        std::cout << '"' << hash << '"';
    }
    std::cout << "]},\"profiles\":[";
    bool first = true;
    for (const auto& p : deviceProfiles5) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << "{\"name\":\"" << p.name << "\",\"display_name\":\"" << p.displayName
                  << "\",\"group\":\"" << deviceGroupName5(p.group)
                  << "\",\"released\":" << p.released
                  << ",\"cohort\":\"" << cohortName(p.cohort)
                  << "\",\"status\":\""
                  << (p.support == DeviceSupport5::txDesktop ? "tx-desktop"
                      : p.support == DeviceSupport5::e2Desktop ? "e2-desktop"
                      : p.support == DeviceSupport5::zire72Desktop ? "zire72-desktop"
                      : p.support == DeviceSupport5::experimentalDesktop ? "experimental-desktop"
                      : p.support == DeviceSupport5::deviceEmulatorDesktop ? "device-emulator-desktop"
                      : p.support == DeviceSupport5::desktop ? "desktop"
                      : p.support == DeviceSupport5::staged ? "staged"
                      : p.support == DeviceSupport5::reserved ? "reserved" : "inherited-unverified")
                  << "\",\"nor_bytes\":";
        if (p.norSize) std::cout << p.norSize; else std::cout << "null";
        std::cout << ",\"raw_nand_bytes\":" << p.nandSize
                  << ",\"ram_min_bytes\":" << p.minRam << ",\"ram_max_bytes\":" << p.maxRam
                  << ",\"default_display_mode\":" << int(p.defaultDisplay)
                  << ",\"display_mode_mask\":" << p.displayModes
                  << ",\"explicit_raw_nand\":" << (p.requiresExplicitNand ? "true" : "false");
        std::cout << ",\"runner_eligible\":" << (deviceProfileRunnerEligible5(p.deviceType) ? "true" : "false")
                  << ",\"runs_68k\":" << (deviceProfileRuns68k5(p.deviceType) ? "true" : "false")
                  << ",\"hot_sync_button\":" << (deviceProfileHasHotSyncButton5(p.deviceType) ? "true" : "false")
                  << ",\"voice_key\":" << (deviceProfileHasVoiceKey5(p.deviceType) ? "true" : "false")
                  << ",\"charging_emulated\":" << (deviceProfileChargingEmulated5(p) ? "true" : "false")
                  << ",\"pending_usb\":" << std::quoted(deviceProfilePendingUsb5(p.deviceType))
                  << ",\"hardware_present\":" << hardwareList(deviceProfilePresentHardware5(p))
                  << ",\"hardware_supported\":" << hardwareList(deviceProfileSupportedHardware5(p))
                  << ",\"colour_lcd\":" << (deviceProfileColourLcd5(p.deviceType) ? "true" : "false")
                  << ",\"os\":\"" << (deviceProfileOs5(p) == DeviceOs5::linuxOs ? "linux" :
                                      deviceProfileOs5(p) == DeviceOs5::windowsCe ? "windows-ce" :
                                      deviceProfileOs5(p) == DeviceOs5::newtonOs ? "newton-os" :
                                      deviceProfileOs5(p) == DeviceOs5::epoc ? "epoc" :
                                      deviceProfileOs5(p) == DeviceOs5::symbian ? "symbian" :
                                      deviceProfileOs5(p) == DeviceOs5::geos ? "geos" :
                                      deviceProfileOs5(p) == DeviceOs5::magiccap ? "magic-cap" : "palm-os") << "\""
                  << ",\"cpu_hz\":" << p.cpuHz
                  << ",\"original_hz\":" << (p.deviceType == deviceTypeInvalid && p.cpuHz ? p.cpuHz : deviceProfileOriginalHz5(p.deviceType))
                  << ",\"sound\":" << (p.capabilities.sound ? "true" : "false")
                  << ",\"storage_slot\":" << std::quoted(storageKind(deviceProfileStorageSlot5(p)));
        // The card sockets outside storage_slots, whose cards the frontends handle on their own.
        std::cout << ",\"card_sockets\":[";
        if (deviceTypeHasCompactFlash5(p.deviceType)) std::cout << "\"compact-flash\"";
        if (deviceTypeHasPcCard5(p.deviceType) && deviceProfileStorageSlot5(p) != DeviceStorageSlot5::pcCard) std::cout << (deviceTypeHasCompactFlash5(p.deviceType) ? "," : "") << "\"pc-card\"";
        std::cout << ']';
        const auto device = static_cast<DeviceType5>(p.deviceType);
        if (const auto count = newtonCard::slotCount(device)) {
            std::cout << ",\"newton_card_slots\":[";
            for (unsigned number = 1; number <= count; ++number) {
                if (number > 1) std::cout << ',';
                std::cout << '[';
                bool firstMedia = true;
                for (const auto media : newtonCard::types) {
                    if (!newtonCard::supported(device, number, media)) continue;
                    if (!firstMedia) std::cout << ',';
                    firstMedia = false;
                    std::cout << std::quoted(newtonCard::key(media));
                }
                std::cout << ']';
            }
            std::cout << ']';
        }
        std::cout << ",\"storage_slots\":[";
        DeviceCardSlotInfo5 slot{};
        for (unsigned n=0; deviceProfileCardSlot5(p,n,slot); ++n) {
            if (n) std::cout << ',';
            std::cout << "{\"id\":" << int(slot.id) << ",\"label\":" << slot.label
                      << ",\"kind\":" << std::quoted(storageKind(slot.kind));
            if (slot.kind == DeviceStorageSlot5::memoryStick) {
                std::cout << ",\"legacy_size_fields\":[\"ms_sizes_mb\",\"ms_pro_max_mb\"]}";
                continue;
            }
            std::cout << ",\"media_families\":[";
            bool firstFamily = true;
            for (auto family : {DeviceCardFamily5::sdsc, DeviceCardFamily5::legacyMmc, DeviceCardFamily5::ata}) {
                DeviceCardRule5 rule;
                if (!deviceProfileCardRule5(p,slot.id,family,rule)) continue;
                // An SDHC slot's sdsc rule runs past 2 GiB: standard-capacity cards (CSD v1) up to
                // 2 GiB, then high-capacity ones (CSD v2, sizes in 512 KiB units) to the slot's limit.
                // ATA cards have no CSD.
                const bool ata = family == DeviceCardFamily5::ata;
                const bool sdhc = family == DeviceCardFamily5::sdsc && deviceProfileTakesSdhc5(p) && rule.maxBytes > classicCardBytes;
                auto print = [&](const char* name, const char* csd, uint64_t minBytes, uint64_t maxBytes, bool units = false) {
                    if (!firstFamily) std::cout << ',';
                    firstFamily = false;
                    std::cout << "{\"family\":" << std::quoted(name);
                    if (csd) std::cout << ",\"csd_format\":" << std::quoted(csd);
                    std::cout << ",\"min_bytes\":" << minBytes << ",\"max_bytes\":" << maxBytes
                              << ",\"block_bytes\":512,\"size_rule\":"
                              << std::quoted(ata ? "ata-aligned-512" : rule.legacyCsdWide ? "legacy-csd-512-or-1024" : rule.legacyCsdFull ? "legacy-csd-full-512" : rule.legacyCsd ? "legacy-csd-fixed-512" : units ? "sdhc-aligned-512k" : "legacy-profile-aligned-512")
                              << ",\"runtime_sizes_bytes\":[";
                    for (unsigned i=0;i<rule.sizeCount;++i) std::cout << (i ? "," : "") << rule.sizes[i];
                    std::cout << "],\"guest_qualified_sizes_bytes\":[";
                    for (unsigned i=0;i<rule.guestSizeCount;++i) std::cout << (i ? "," : "") << rule.guestSizes[i];
                    std::cout << "]}";
                };
                if (ata) print("ata", nullptr, rule.minBytes, rule.maxBytes);
                else if (family == DeviceCardFamily5::legacyMmc) print("legacy-mmc-spi", "mmc-1.2-spec-3.3", rule.minBytes, rule.maxBytes);
                else if (!sdhc) print("sdsc", "sd-v1", rule.minBytes, rule.maxBytes);
                else {
                    print("sdsc", "sd-v1", rule.minBytes, classicCardBytes);
                    print("sdhc", "sd-v2", classicCardBytes + (512 << 10), rule.maxBytes, true);
                }
            }
            std::cout << "]}";
        }
        std::cout << ']';
        const auto& f = p.frontend;
        std::cout << ",\"device_type\":" << int(p.deviceType)
                  << ",\"detect\":" << int(p.detect)
                  << ",\"company_id\":" << p.companyId << ",\"hal_id\":" << p.halId
                  << ",\"nor_layout\":" << int(p.norLayout)
                  << ",\"header_offset\":" << p.headerOffset << ",\"big_card_offset\":" << p.bigCardOffset
                  << ",\"sd_min_bytes\":" << p.sdMin << ",\"sd_max_bytes\":" << p.sdMax
                  << ",\"ms_sizes_mb\":[";
        for (uint32_t mb = 1, first = 1; mb <= 128; mb <<= 1)
            if (p.msSizes & mb) std::cout << (first ? "" : ",") << mb, first = 0;
        std::cout << "]" << ",\"ms_pro_max_mb\":" << p.msProMaxMib
                  << ",\"available\":" << (f.available ? "true" : "false")
                  << ",\"setup\":" << std::quoted(f.setup)
                  << ",\"launcher\":" << std::quoted(f.launcher)
                  << ",\"width\":" << f.width << ",\"height\":" << f.height
                  << ",\"silkscreen_height\":" << f.silkscreenHeight << ",\"strip_height\":" << f.stripHeight
                  << ",\"app_names\":" << std::quoted(f.appNames) << ",\"buttons\":" << std::quoted(f.buttons)
                  << ",\"memory_stick_supported\":" << (f.memoryStick ? "true" : "false")
                  << ",\"hold_present\":" << (f.holdPresent ? "true" : "false")
                  << ",\"hold_supported\":" << (f.holdSupported ? "true" : "false")
                  << ",\"side_tab_width\":" << f.sideTabWidth
                  << ",\"home_key\":" << f.homeKey
                  << ",\"home_x\":" << f.homeX << ",\"home_y\":" << f.homeY
                  << ",\"menu_x\":" << f.menuX << ",\"menu_y\":" << f.menuY
                  << ",\"rotating_status_bar\":" << (f.rotatingStatusBar ? "true" : "false")
                  << ",\"sd_slot\":" << (f.sdSlot ? "true" : "false")
                  << ",\"camera\":" << (f.camera ? "true" : "false")
                  << ",\"fast_audio_md5\":" << std::quoted(f.fastAudioNorMd5)
                  << ",\"network\":" << (p.capabilities.network ? "true" : "false")
                  << ",\"microphone\":" << (p.capabilities.microphone ? "true" : "false")
                  << ",\"vibrate\":" << (p.capabilities.vibrate ? "true" : "false")
                  << ",\"serial\":" << (p.capabilities.serial ? "true" : "false")
                  << ",\"keyboard\":" << (p.capabilities.keyboard ? "true" : "false")
                  << ",\"usb\":" << (p.capabilities.usb ? "true" : "false")
                  << ",\"infrared\":" << (p.capabilities.infrared ? "true" : "false")
                  << ",\"bluetooth\":" << (p.capabilities.bluetooth ? "true" : "false")
                  << ",\"modem\":" << (p.capabilities.modem ? "true" : "false")
                  << ",\"ir_phone\":" << (p.capabilities.irPhone ? "true" : "false")
                  << ",\"usb_printer\":" << (p.capabilities.usbPrinter ? "true" : "false")
                  << ",\"usb_wifi\":" << (p.capabilities.usbWifi ? "true" : "false")
                  << ",\"built_in_wifi\":" << (p.capabilities.builtInWifi ? "true" : "false")
                  << ",\"wifi_only_network\":" << (p.capabilities.wifiOnlyNetwork ? "true" : "false")
                  << ",\"clie_gamepad\":" << (f.clieGamepad ? "true" : "false")
                  << ",\"keyboard_choice\":" << (deviceKeyboardChoice5(p.deviceType) ? "true" : "false")
                  << ",\"serial_keyboard\":" << (deviceProfileSerialKeyboard5(p.deviceType) ? "true" : "false")
                  << ",\"direct_ppp\":" << (deviceProfileDirectPpp5(p.deviceType) ? "true" : "false")
                  << ",\"firmware_variants\":[";
        bool firstVariant = true;
        for (const auto& v : deviceFirmwareVariants5) {
            if (v.deviceType != p.deviceType) continue;
            if (!firstVariant) std::cout << ',';
            firstVariant = false;
            std::cout << "{\"id\":" << std::quoted(v.id)
                      << ",\"nor_bytes\":" << v.norSize << ",\"header_offset\":" << v.headerOffset
                      << ",\"card_name\":" << std::quoted(v.cardName)
                      << ",\"manufacturer\":" << std::quoted(v.manufacturer)
                      << ",\"company_id\":" << v.companyId << ",\"hal_id\":" << v.halId
                      << ",\"card_ends_at_eof\":" << (v.cardEndsAtEof ? "true" : "false")
                      << ",\"fast_audio_md5\":" << std::quoted(v.fastAudioNorMd5)
                      << ",\"power_supported\":" << (v.disableSleep ? "false" : "true") << '}';
        }
        std::cout << "]}";
    }
    std::cout << "]}\n";
}
