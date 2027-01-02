package com.rm.frond

// The core's network modes (network-mode and network-state), in the desktop's order and words.
// Devices offer all of them, or only Disabled and Virtual Wi-Fi (wifiOnlyNetwork).
enum class NetworkMode(val id: String, val label: String) {
    DISABLED("disabled", "Disabled"),
    WIRELESS("wireless", "Virtual Wi-Fi (Frond)"),
    INTERNET("internet", "Internet via host"),
    CONNECTED("connected", "Simulated echo server"),
    TIMEOUT("timeout", "Simulated connection timeout"),
    DISCONNECTED("disconnected", "Simulated disconnection");

    companion object {
        fun byId(id: String?) = entries.firstOrNull { it.id == id }
        fun offered(wifiOnly: Boolean) = if (wifiOnly) listOf(DISABLED, WIRELESS) else entries
    }
}

enum class WifiSecurity(val id: String, val label: String) {
    OPEN("open", "Open"), WEP("wep", "WEP"), WPA("wpa", "WPA (TKIP)"), WPA2("wpa2", "WPA2 (CCMP)"), MIXED("mixed", "WPA + WPA2");

    val title get() = when (this) {
        OPEN -> "Wi-Fi security"
        WEP -> "Wi-Fi security (ASCII key Frond)"
        else -> "Wi-Fi security (password FrondWifi)"
    }

    fun developerOnly(device: Device) = this != OPEN && !(device.ipaq210 && (this == WPA2 || this == WPA))
    fun labelFor(device: Device) = if (developerOnly(device)) "Developer $label" else label

    fun arguments(device: Device) =
        if (this != OPEN && this in device.wifiSecurityModes) listOf("--wifi-security", id) else emptyList()

    companion object {
        const val DRIVER_WARNING = "The guest may not connect."
        val accessPointModes = listOf(OPEN, WPA2, WPA, MIXED, WEP)
        fun byId(id: String) = entries.firstOrNull { it.id == id }
    }
}

data class FirmwareVariant(
    val id: String, val norSize: Long, val headerOffset: Long,
    val cardName: String, val manufacturer: String,
    val companyId: Long, val halId: Long, val cardEndsAtEof: Boolean,
    val fastAudioNorMd5: String? = null,
    val powerSupported: Boolean = true,
)

data class CardFamily(
    val family: String, val minBytes: Long, val maxBytes: Long, val sizeRule: String,
    val runtimeSizes: List<Long> = emptyList(), val guestQualifiedSizes: List<Long> = emptyList(),
) {
    val label: String get() = when (family) {
        "legacy-mmc-spi" -> "MMC"
        "memory-stick" -> "Memory Stick"
        "ata" -> "PC Card"
        else -> "SD"
    }
    val isStick: Boolean get() = family == "memory-stick"
    val protocol: String get() = when (family) {
        "legacy-mmc-spi" -> "mmc"
        "ata" -> "pc-card"
        else -> "sd"
    }
    fun accepts(bytes: Long): Boolean {
        if (bytes <= 0 || bytes % 512 != 0L || bytes !in minBytes..maxBytes ||
            (runtimeSizes.isNotEmpty() && bytes !in runtimeSizes)) return false
        if (sizeRule == "sdhc-aligned-512k") return bytes % (512L shl 10) == 0L
        // Past 1 GiB these have 1024-byte blocks.
        if (sizeRule == "legacy-csd-512-or-1024") return bytes % 512 == 0L && listOf(bytes / 512, bytes / 1024).withIndex().any { (wide, blocks) ->
            bytes % (512L shl wide) == 0L && blocks >= 4 && (0..7).any { blocks shr (it + 2) in 1..0x1000 && ((blocks shr (it + 2)) shl (it + 2)) == blocks }
        }
        // The full rule also takes the largest size field, which some readers don't.
        val full = sizeRule == "legacy-csd-full-512"
        if (!full && sizeRule != "legacy-csd-fixed-512") return true
        val blocks = bytes / 512
        val mult = (0..7).firstOrNull { (blocks shr (it + 2)) < if (full) 0x1001 else 0x1000 } ?: return false
        return blocks >= 4 && ((blocks shr (mult + 2)) shl (mult + 2)) == blocks
    }
    val sizes: List<Int> get() = if (isStick) runtimeSizes.map { (it shr 20).toInt() }
        else (if (family == "sdhc") Device.SDHC_SIZES else Device.SD_SIZES).filter { accepts(it.toLong() shl 20) }
}

data class StorageSlot(val id: Int, val label: Int, val kind: String, val families: List<CardFamily> = emptyList()) {
    val title: String get() = when (kind) {
        "memory-stick" -> "Memory Stick"
        "pc-card" -> "PC Card"
        "mmc" -> "MMC"
        else -> "Card $label"
    }
    val commandPrefix: String get() = when (id) { 0 -> "sd-"; 2 -> "sd2-"; else -> "ms-" }
    val stick: Boolean get() = kind == "memory-stick"
}

// Generated inventory values come from deviceProfiles5. IDs are saved in sessions and settings.
data class Device internal constructor(
    val id: String,
    val label: String,
    // Group from deviceProfiles5: ez68k-rom and vz68k-rom are the DragonBall EZ and VZ boards.
    val group: String,
    val released: Int,
    val cohort: String = "",
    val norSize: Long,
    val nandSize: Long,
    val nandRequired: Boolean,
    val fastAudioNorMd5: String?,
    val sound: Boolean,
    val storageSlot: String,
    val sdSlot: Boolean,
    val network: Boolean,
    val serialPort: Boolean,
    val camera: Boolean,
    val keyboard: Boolean, val usb: Boolean, val infrared: Boolean, val bluetooth: Boolean,
    val detectKind: Int, val companyId: Long, val halId: Long,
    val norLayout: Int, val headerOffset: Long, val bigCardOffset: Long,
    val width: Int, val height: Int, val silkscreenHeight: Int,
    internal val appNamesText: String, internal val buttonsText: String,
    val homeX: Int, val homeY: Int, val menuX: Int, val menuY: Int,
    val rotatingStatusBar: Boolean,
    val sdMin: Long, val sdMax: Long,
    val msSizes: List<Int> = emptyList(),
    val msProMax: Int = 0,
    val sideTabWidth: Int = 0,
    val homeKey: Int = 0,
    val holdPresent: Boolean = false, val holdSupported: Boolean = false,
    val memoryStick: Boolean = false,
    val microphone: Boolean = false,
    // Set when the firmware ignores the power key (the de-NVFS E2).
    val powerKeyOff: Boolean = false,
    // A snap-on modem for the serial port, run by the core.
    val modem: Boolean = false,
    // A mobile phone on the infrared port, run by the core.
    val irPhone: Boolean = false,
    // A USB printer on the host port that collects raw print jobs, run by the core.
    val usbPrinter: Boolean = false,
    // A USB 802.11b adapter on the same port, with the network through the core's router.
    val usbWifi: Boolean = false,
    // The Dana Wireless's built-in 802.11b module, with the network through the core's router.
    val builtInWifi: Boolean = false,
    // The Network setting offers only Disabled and Virtual Wi-Fi.
    val wifiOnlyNetwork: Boolean = false,
    // Takes the CLIE game controller (PEGA-GC10) on its interface connector, run by the core.
    val clieGamepad: Boolean = false,
    // A drawn keyboard the Show keyboard setting hides (core deviceKeyboardChoice5).
    val keyboardChoice: Boolean = false,
    // The Palm Portable Keyboard on the serial port (the serial choice "keyboard"), run by the core.
    val serialKeyboard: Boolean = false,
    // The ROM has the Net Library, so the serial port offers Direct PPP.
    val directPpp: Boolean = false,
    // DragonBall devices run in libmain68k.so (Frond68kActivity), the others in libmain.so (FrondActivity).
    val runs68k: Boolean = false,
    val hotSyncButton: Boolean = false,
    // A voice or record key the frontends offer as a held button.
    val voiceKey: Boolean = false,
    // A connector the device has that isn't emulated yet, shown greyed out; empty for none.
    val pendingUsb: String = "",
    // Whether Charging reaches the guest; the core's answer for the running machine is the same.
    val chargingEmulated: Boolean = true,
    // A colour LCD, shown as the guest draws it: no contrast setting.
    val colourLcd: Boolean = false,
    // The OS it runs: "palm-os" or "windows-ce".
    val os: String = "palm-os",
    val firmwareVariants: List<FirmwareVariant> = emptyList(),
    val storageSlots: List<StorageSlot> = emptyList(),
    val vibrate: Boolean = false,
    // The peripheral rows (deviceHardware5 names): present is what the real device has, supported what Frond runs.
    // A row is hidden without the part, greyed with HARDWARE_REASON when it's present but not supported.
    val hardwarePresent: Set<String> = emptySet(),
    val hardwareSupported: Set<String> = emptySet(),
    val emateDiagnostics: Boolean = false,
    val newtonCardSlots: List<Set<String>> = emptyList(),
) {
    fun has(part: String) = part in hardwarePresent
    fun runs(part: String) = part in hardwareSupported
    // The note on a greyed row for a part the device has, or null when it works or isn't there.
    fun reasonFor(part: String): String? = when {
        h4350 && part == USB -> HARDWARE_REASON
        rita && part == INFRARED && has(part) && !runs(part) -> "Infrared contact beaming is unavailable."
        rita && part == BLUETOOTH && has(part) && !runs(part) -> "Bluetooth contact beaming is unavailable."
        has(part) && !runs(part) -> HARDWARE_REASON
        else -> null
    }
    // Palm OS device profiles use the core’s Palm guest services.
    val palmOs: Boolean get() = os == "palm-os"
    val palmGuestServices: Boolean get() = palmOs
    // Windows CE installs through the SD card.
    val installsToCard: Boolean get() = rx1950 || rx5915 || h4350 || ipaq210
    // The core refuses rotate on the Revo; the 68k Palms have no rotate either.
    val rotates: Boolean get() = !runs68k && !epoc && !sibo && os != "newton-os"
    val hardResetWorks: Boolean get() = id == "casio-be300" || a300 || zaurusCorgi || zaurusTosa || zaurusPoodle || collie || rita || nokiaS80 || palmOs || installsToCard || epoc || sibo || hp360lx || deviceEmulator || aximX51v || maemo || jornada || os == "newton-os"
    // Windows CE links to the infrared phone but its infrared dial-up isn't checked there: the choice is greyed with this.
    val irPhoneGreyed: String? get() = if (irPhone && (hp360lx || aximX51v || h4350 || rx1950 || jornada820)) HARDWARE_REASON else null
    val irPhoneUsable: Boolean get() = irPhone && irPhoneGreyed == null
    val irPcLink: Boolean get() = jornada && irPhoneGreyed != null
    // The USB link is a network (RNDIS): on or off, with no endpoint.
    val usbNetwork: Boolean get() = !palmOs && !zaurus && !collie && !a300 && !epoc && !sibo && !jornada
    // EPOC Release 5: its own keyboard and C: over the PLP link.
    val sibo: Boolean get() = cohort == "sibo-rom"
    val infraredPrinter: Boolean get() = infrared && infraredPrinterGreyed == null
    val infraredPrinterGreyed: String? get() =
        when {
            rita || linda -> HARDWARE_REASON
            os == "newton-os" && id != "apple-emate300" -> "Infrared printing is unavailable on this Newton."
            else -> null
        }
    fun newtonCardReason(slot: Int, media: String): String? = when {
        emateDiagnostics -> "PC Cards are unavailable in eMate factory diagnostics."
        media in newtonCardSlots.getOrNull(slot - 1).orEmpty() -> null
        else -> "This PC Card has not been verified for this slot."
    }
    val localTalkReason: String? get() =
        if (has(LOCAL_TALK) && !runs(LOCAL_TALK)) "LocalTalk over UDP is unavailable on this Newton." else null
    val newtonDock: Boolean get() = os == "newton-os" && serialPort && !emateDiagnostics
    val newtonDockReason: String get() =
        if (emateDiagnostics) "Newton Dock is unavailable in eMate factory diagnostics."
        else "Serial Dock is unavailable on this Newton."
    fun newtonGuestReason(action: String): String? = when {
        emateDiagnostics -> newtonDockReason
        action == "launch" -> "Open the package in Extras on the Newton."
        action == "remove" -> when (id) {
            "newton-mp130", "apple-emate300", "newton-mp2000", "newton-mp2100" ->
                "Remove the package in Extras on the Newton."
            else -> "Remove the package in Preferences → Memory on the Newton."
        }
        !newtonDock -> newtonDockReason
        else -> null
    }
    val threeLinkRom: Boolean get() = asic1Sibo || id == "psion-3a" || id == "acorn-pocket-book-2"
    val threeFax: Boolean get() = id == "psion-3a"
    val acornSpell: Boolean get() = id == "acorn-pocket-book"
    val asic1Sibo: Boolean get() = id == "psion-3" || id == "acorn-pocket-book"
    val pocketBook2: Boolean get() = id == "acorn-pocket-book-2"
    val siena: Boolean get() = id == "psion-siena"
    val workaboutLaserOption: Boolean get() = id == "psion-workabout"
    val workabout: Boolean get() = workaboutLaserOption || id == "psion-workabout-mx"
    val siboRamSizes: List<Int> get() = when (id) {
        "psion-3" -> listOf(0, 128, 256)
        "acorn-pocket-book" -> listOf(0, 256)
        "psion-siena" -> listOf(0, 512, 1024)
        "psion-3c", "psion-3mx" -> listOf(0, 1024, 2048)
        "psion-workabout" -> listOf(0, 256, 512, 1024)
        "psion-workabout-mx" -> listOf(0, 2048)
        else -> listOf(0, 256, 512, 1024, 2048)
    }
    val epoc: Boolean get() = os == "epoc" && !sibo
    // Frond Printer on the serial port: the Psions and the HP 360LX's COM1.
    val serialPrinter: Boolean get() = serialPort && (epoc || sibo || hp360lx)
    // Lists only the hardware it has; the others grey out what isn't done yet.
    val listsPresentOnly: Boolean get() = runs68k || epoc || sibo
    val phoneRadioSwitch: Boolean get() = treo650 || id == TungstenRom.treo600DeviceId || treoSdUpdater || centro
    val phoneRadio: Boolean get() = phoneRadioSwitch || rita
    // The name in the Add device and Import firmware lists.
    val listLabel: String get() = label

    val serialAbsent: Boolean get() = !has(SERIAL)
    // The Palm infrared keyboard. The Dana, Psion, HP 360LX, Zaurus and Treo have built-in keyboards.
    val infraredKeyboard: Boolean get() = runs(INFRARED_KEYBOARD)
    // A CLIE with the jog side tab gets the Jog controls choice; with a silkscreen it has no
    // keyboard, so the keyboard choice puts them beside the silkscreen and buttons.
    // A 160-pixel screen is drawn at twice its pixel size at 1×.
    val lowRes: Boolean get() = width == 160
    val jogControls: Boolean get() = sideTabWidth > 0 && !maemo
    val jogChoices: List<JogControls> get() = if (clieHhe) listOf(JogControls.SCREEN, JogControls.HIDDEN) else JogControls.entries
    val jogBesideButtons: Boolean get() = sideTabWidth > 0 && silkscreenHeight > 0
    private val pxaPalm: Boolean get() = when (id) {
        "palm-tx", "palm-e2", "palm-e2-franken", "palm-zire-72" -> true
        else -> false
    }
    val palmWifiCard: Boolean get() = pxaPalm && id != "palm-tx"
    val networkSupported: Boolean get() = runs(NETWORK)
    // Blazer 2 on these Treos reaches web pages through Frond's SPIN proxy (the Web pages setting).
    val webPages: Boolean get() = id == "treo-180" || id == "treo-180g" || id == "treo-270" || id == "treo-300"
    internal val radioSecurityModes: List<WifiSecurity> get() = when {
        id == "palm-tx" || lifeDrive || ipaq210 || rx5915 || rx1950 || h4350 || aximX51v || maemo || nokiaE90 ||
            id == "nokia-9500" || id == "nokia-9300i" || id == "sony-clie-th55" || id == "sony-clie-vz90" ||
            id == "sony-clie-tj37" -> WifiSecurity.entries
        palmWifiCard || id == "palm-tungsten-c" || id == "sony-clie-ux50" || clieNx73 || zaurus || zaurusTosa ||
            netBook || netPad || usbWifi || builtInWifi -> listOf(WifiSecurity.OPEN, WifiSecurity.WEP)
        else -> emptyList()
    }
    // The simulated access point can test a driver even when the stock driver cannot join.
    val wifiSecurityModes: List<WifiSecurity> get() =
        if (radioSecurityModes.isEmpty()) emptyList() else WifiSecurity.accessPointModes
    val separateWifiSecurity: Boolean get() = wifiSecurityModes.isNotEmpty() && networkModes.isEmpty()
    // The Network modes this device offers, none without an emulated network.
    val networkModes: List<NetworkMode> get() = when {
        !networkSupported || nokiaS80 || id == "palm-tungsten-w" -> emptyList()
        nokiaGeos -> listOf(NetworkMode.DISABLED, NetworkMode.INTERNET)
        else -> NetworkMode.offered(networkWifiOnly)
    }
    val networkWifiOnly: Boolean get() = wifiOnlyNetwork || (palmWifiCard && !network)
    private val zire31: Boolean get() = id == "palm-zire-31"
    private val tungstenC: Boolean get() = id == "palm-tungsten-c" || id == "palm-tungsten-t3"
    // The image covers the whole flash and the big card ends before it.
    val flashTail: Boolean get() = id == "palm-tungsten-t3"
    internal val hostAudio by lazy { HostAudio.Profile(id) }
    internal val hostInput by lazy { HostInput.Profile(this) }
    val headphonesSupported: Boolean get() = hostAudio.headphones
    val sdWriteProtection: Boolean get() = a300 || pxaPalm || tungstenC || zaurus || collie || zodiac || zire31 || treo650 || treoSdUpdater || centro || palmUpdater || h4350 || ipaq210 || rx5915 || tungstenSlider || (palmOmap31x && storageSlots.isNotEmpty()) || aximX51v || maemo
    // A 68k device's slots take linked card files through frond-68k's sd-, sd2- and ms- commands (SdCard, Cards).
    val linkedCards: Boolean get() = runs68k && storageSlots.isNotEmpty()
    // A 68k grey LCD has a contrast setting; a colour one is shown as the guest draws it.
    val lcdContrast: Boolean get() = runs68k && !colourLcd
    // A 68k device's Memory Stick takes the classic sizes its driver does, as one card family.
    val stickFamily: CardFamily get() = CardFamily("memory-stick", (msSizes.minOrNull() ?: 0).toLong() shl 20,
        (msSizes.maxOrNull() ?: 0).toLong() shl 20, "ms", msSizes.map { it.toLong() shl 20 })
    fun familiesOf(slot: StorageSlot): List<CardFamily> = if (slot.stick) listOf(stickFamily) else slot.families
    val series7: Boolean get() = id == "psion-series7"
    val netBook: Boolean get() = id == "psion-netbook"
    val netPad: Boolean get() = id == "psion-netpad"
    val psionSeries7Family: Boolean get() = series7 || netBook
    val psionRamSizes: List<Int> get() = when {
        series7 -> listOf(16, 32)
        netBook -> listOf(32, 64)
        netPad -> listOf(16, 32, 64)
        else -> emptyList()
    }
    val psionBootFiles: Boolean get() = psion5mxPro || netBook
    val psionWaveLan: Boolean get() = netBook || netPad
    val springboard: Boolean get() = id == "visor" || id.startsWith("visor-")
    // Visors have no motor; a vibrating Springboard card drives the same output.
    val vibrateOutput: Boolean get() = HostNotifications.motor(id)
    val cardSupported: Boolean get() = sdSlot || memoryStick || storageSlot == "mmc" || psionSeries7Family
    val cardLabel: String get() = when {
        psionSeries7Family -> "PC Card"
        storageSlot == "memory-stick" -> "Memory Stick"
        storageSlot == "mmc" -> "MMC"
        else -> "SD card"
    }
    val treoSdUpdater: Boolean get() = cohort == "treo700p-nor" || id == "palm-treo680"
    val centro: Boolean get() = id == "palm-centro"
    val treo650: Boolean get() = id == "palm-treo650"
    // Hold is the Treos' ringer switch.
    val silentSwitch: Boolean get() = treo650 || treoSdUpdater || centro || id == TungstenRom.treo600DeviceId
    val hasSlider: Boolean get() = tungstenSlider || id == "palm-tungsten-t3" || id == "palm-zire-71"
    val tungstenT5: Boolean get() = id == "palm-tungsten-t5"
    val lifeDrive: Boolean get() = id == "palm-lifedrive"
    // Takes Palm's updater, kept as it is.
    val palmUpdater: Boolean get() = tungstenT5 || lifeDrive
    val tungstenSlider: Boolean get() = id == TungstenRom.deviceId || id == TungstenRom.t2DeviceId
    val palmOmap31x: Boolean get() = cohort == "palm-omap31x-nor"
    // The Zire 71 starts with its camera covered.
    val keyboardShown: Boolean get() = id != "palm-zire-71"
    val nandBoot: Boolean get() = detectKind == 5
    val nokia770: Boolean get() = id == "nokia-770"
    val nokiaN8x0: Boolean get() = id == "nokia-n800" || id == "nokia-n810"
    val nokiaN900: Boolean get() = id == "nokia-n900"
    val maemoInternalStorage: Boolean get() = id == "nokia-n810" || nokiaN900
    val maemo: Boolean get() = nokia770 || nokiaN8x0 || nokiaN900
    val singleNand: Boolean get() = nandBoot || h4350 || maemo
    val hasNand: Boolean get() = nandSize > 0
    val clieHhe: Boolean get() = cohort == "clie-hhe"
    // Takes one Sony split ROM ZIP, kept as it is.
    val clieSplit: Boolean get() = clieHhe || cohort == "clie-tj" || clieNx
    val clieNx: Boolean get() = id in setOf("sony-clie-nx60", "sony-clie-nx70v", "sony-clie-nx73v", "sony-clie-nx80v", "sony-clie-nz90")
    val jornada720: Boolean get() = cohort == "jornada720-rom"
    val jornada820: Boolean get() = cohort == "jornada820-rom"
    val jornada: Boolean get() = jornada720 || jornada820
    val hasSecondaryNand: Boolean get() = hasNand && !singleNand && !treoSdUpdater && !treo650 && !ipaq210 && !clieSplit && !palmUpdater
    val firmwareLabel: String get() = when {
        nokiaGeos -> "PDA flash image"
        id == "casio-be300" -> "Boot ROM"
        a300 -> "NOR image (all.nb0)"
        linda -> "Packed NOR image"
        splitFirmware -> "Core firmware image"
        os == "newton-os" -> "Newton ROM or MAME ZIP"
        clieSplit -> "Split ROM ZIP"
        ipaq210 -> "Firmware image (HPImage.bin)"
        rx5915 -> "Firmware image (DSK1 dump)"
        collie -> "NOR image (OSPACK)"
        aximX51v -> "Firmware image (.nb0, ZIP or updater)"
        jornada720 -> "Flash image (.bin or ZIP)"
        jornada820 -> "ROM image"
        centro -> "Centro split ROM ZIP"
        treoSdUpdater -> "SD updater ZIP"
        treo650 || palmUpdater -> "Firmware updater (ZIP or EXE)"
        id == TungstenRom.treo600DeviceId -> "Firmware updater (ZIP or PRC)"
        tungstenSlider -> "Split ROM ZIP"
        h4350 -> "DiskOnChip image"
        nokiaN900 -> "Prepared machine"
        nokiaN8x0 -> "OneNAND image (onenand.bin)"
        nokia770 -> "NAND image (nand.bin)"
        nandBoot -> "NAND image"
        psion5mxPro -> "Bootloader image (v1.09)"
        netBook -> "Boot flash (v011)"
        deviceEmulator -> "Image file"
        netPad -> "ROM image or updater"
        runs68k || epoc || sibo || hp360lx -> "ROM image"
        else -> "NOR image"
    }
    val fastAudio: Boolean get() = fastAudioNorMd5 != null || firmwareVariants.any { it.fastAudioNorMd5 != null }
    // ARM devices use the preview on qualified firmware, otherwise the queue limits only. The core refuses
    // both on the machines left out here.
    val lowLatencyAudio: Boolean get() = hostAudio.lowLatency
    val linda: Boolean get() = cohort == "linda-nor"
    val nokiaE90: Boolean get() = cohort == "nokia-e90-flash"
    val nokiaS80: Boolean get() = cohort == "nokia-s80-flash"
    // Folds shut to a portrait cover screen, which the core's fold command opens and closes.
    val folds: Boolean get() = nokiaS80 || linda || nokiaE90
    val splitFirmware: Boolean get() = rita || nokiaS80 || nokiaE90
    val symbianMessaging: Boolean get() = rita || nokiaS80
    val lidCommand: String get() = if (nokiaGeos) "geos-lid" else if (folds) "fold" else "treo-lid"
    // The core says which way round its screen is.
    val turnsScreen: Boolean get() = zodiac || zaurus || netPad || rx5915 || folds
    val rita: Boolean get() = cohort == "p800-flash" || cohort == "p900-flash" || cohort == "p910-flash"

    val coreFlags: List<String> get() = listOf("--device", id)
    internal fun sdhcFamily(n: Int = 0): CardFamily? =
        storageSlots.getOrNull(n)?.families?.firstOrNull { it.family == "sdhc" }
    // New SD card sizes in MiB. The largest size uses the capacity of a real card.
    val sdSizes: List<Int> get() = if (!sdSlot) emptyList() else
        (storageSlots.firstOrNull()?.families?.firstOrNull { it.family == "sdsc" }?.sizes
            ?: SD_SIZES.filter { (it.toLong() shl 20) in sdMin..sdMax }) + sdhcFamily()?.sizes.orEmpty()
    val appNames: List<String> get() = appNamesText.split('|')
    // The Tapwave Zodiac: a landscape screen, an engine of its own that runs best on Fast, and an
    // analogue stick and triggers that a controller drives through the core's own mapping.
    val zodiac: Boolean get() = cohort == "zodiac-nor"
    // The cores take --gdb on the PXA devices and the 68k ones.
    val gdbServer: Boolean get() = !nokiaE90 && !linda && (!clieSplit || clieNx) && !zodiac && !rx1950 && !rx5915 && !ipaq210 && !nandBoot && !epoc && !sibo && !hp360lx && !deviceEmulator && !maemo && !jornada && !collie
    // The HP iPAQ rx1950 (Windows Mobile 5): HP's CEBL.nbf as the NOR and CEOS.nbf as the NAND.
    val deviceEmulator: Boolean get() = id == DeviceEmulator.ID
    val rx1950: Boolean get() = id == RX1950_ID
    val rx5915: Boolean get() = id == "hp-ipaq-rx5915"
    val h4350: Boolean get() = id == H4350_ID
    val ipaq210: Boolean get() = cohort == "ipaq210-nand"
    val aximX51v: Boolean get() = id == "dell-axim-x51v"
    val hp360lx: Boolean get() = id == HP360LX_ID
    val a300: Boolean get() = id == A300_ID
    val zaurus: Boolean get() = cohort == "spitz-nand"
    val zaurusTosa: Boolean get() = id == ZAURUS_TOSA_ID
    val collie: Boolean get() = id == COLLIE_ID
    val zaurusPcLink: Boolean get() = zaurus || a300 || (collie && usb)
    val clieNx73: Boolean get() = id == "sony-clie-nx73v" || id == "sony-clie-nx80v"
    val cfNetwork: Boolean get() = (zaurus && !zaurusTosa) || ipaq210 || clieNx73
    // The machine folder holds the device's internal disk, so it only copies whole and stopped.
    val internalDisk: Boolean get() = zaurus || lifeDrive
    val zaurusCorgi: Boolean get() = id == "sharp-zaurus-sl-c700" || id == "sharp-zaurus-sl-c750" ||
        id == "sharp-zaurus-sl-c760" || id == "sharp-zaurus-sl-c860"
    val zaurusPoodle: Boolean get() = id == "sharp-zaurus-sl-b500"
    val zaurusStorageProbe: Boolean get() = (zaurusUsbHost && !zaurusTosa) || id == "sharp-zaurus-sl-c860"
    val zaurusUsbHost: Boolean get() = zaurus && !zaurusCorgi && !zaurusPoodle
    val zaurusHasInternalCf: Boolean get() = zaurusUsbHost && !zaurusTosa && id != ZAURUS_C1000_ID
    val geofox: Boolean get() = id == GEOFOX_ID
    val psionContacts: Boolean get() = !(psionSeries5 || osaris || geofox)
    val externalPower: Boolean get() = MachineControl.externalPowerLabel(id)
    val compactFlashLabel: String get() = if (geofox) "PC Card" else "CompactFlash"
    val osaris: Boolean get() = id == OSARIS_ID
    val psionSeries5: Boolean get() = id == PSION_SERIES_5_ID
    val psionWithRecorder: Boolean get() = psionSeries5 || psion5mxFamily
    val psion5mxFamily: Boolean get() = isPsion5mxFamily(id)
    val psion5mxPro: Boolean get() = id == PSION_5MX_PRO_ID
    val separateCompactFlash: Boolean get() = compactFlash && !linkedCards
    val compactFlash: Boolean get() = a300 || zaurus || psionWithRecorder || psionSeries7Family || osaris || geofox || hp360lx || runs(COMPACT_FLASH)
    val defaultEngine: Engine get() =
        if (coreDefaultsFast || zodiac || rx1950 || clieNx || id in setOf("palm-tx", "palm-zire-72", "palm-e2", "palm-e2-franken", "sony-clie-tg50")) Engine.FAST else Engine.EXACT
    // A 68k device has no JIT to pick and the HP 360LX and Jornadas always run Exact.
    val engineChoice: Boolean get() = !runs68k && !hp360lx && !jornada && os != "newton-os" && cohort != "magic-cap-rom"
    // These cores need an explicit Exact override.
    val nokiaGeosMmc: Boolean get() = id == "nokia-9110" || id == "nokia-9110i"
    val nokiaGeos: Boolean get() = nokiaGeosMmc || id == "nokia-9000" || id == "nokia-9000i"
    val coreDefaultsFast: Boolean get() = nokiaGeos || a300 || splitFirmware || tungstenC || zaurus || collie || epoc || zire31 || nandBoot || h4350 || deviceEmulator || ipaq210 || treo650 || treoSdUpdater || centro || palmUpdater || tungstenSlider || palmOmap31x || (clieSplit && !clieNx) || aximX51v || nokiaN8x0 || rx5915
    val buttons: List<String> get() = buttonsText.split('|')

    internal fun unresolvedFirmware(): Device = withFirmware(firmwareVariants.firstOrNull { !it.powerSupported })

    fun withFirmware(variant: FirmwareVariant?): Device =
        if (variant?.powerSupported == false && variant in firmwareVariants)
            copy(buttonsText = buttons.filter { it != "power" }.joinToString("|"), powerKeyOff = true) else this

    companion object {
        val SD_SIZES = listOf(32, 64, 128, 256, 512, 1024, 1886)
        internal val SDHC_SIZES = listOf(4096, 8192, 16384, 30436)
        // deviceHardwareName5 and deviceHardwareReason5 in the core.
        const val NETWORK = "network"
        const val INFRARED_KEYBOARD = "infrared-keyboard"
        const val SERIAL = "serial"
        const val LOCAL_TALK = "localtalk"
        const val USB = "usb"
        const val INFRARED = "infrared"
        const val BLUETOOTH = "bluetooth"
        const val MICROPHONE = "microphone"
        const val CAMERA = "camera"
        const val SERIAL_KEYBOARD = "serial-keyboard"
        const val COMPACT_FLASH = "compact-flash"
        const val USB_HOST = "usb-host"
        const val HEADPHONES = "headphones"
        const val BACKLIGHT = "backlight"
        const val ATRAC = "atrac"
        const val SMAF = "smaf"
        const val PHS = "phs"
        const val WIRED_REMOTE = "wired-remote"
        const val MOBITEX = "mobitex"
        const val INFRARED_REMOTE = "infrared-remote"
        const val COMPACT_FLASH_MODEM = "compact-flash-modem"
        const val LID = "lid"
        const val CALL_AUDIO = "call-audio"
        // The same words as the core's deviceHardwareReason5, deviceAbsentReason5 and deviceImageReason5.
        const val HARDWARE_REASON = "Not emulated yet"
        const val UNSUPPORTED_REASON = "Not supported yet"
        const val ABSENT_REASON = "Not on this device"
        const val IMAGE_REASON = "Not in this image"
        const val ZODIAC_ID = "tapwave-zodiac-2"
        const val RX1950_ID = "hp-ipaq-rx1950"
        const val H4350_ID = "hp-ipaq-h4350"
        const val HP360LX_ID = "hp-360lx"
        const val COLLIE_ID = "sharp-zaurus-sl-5500"
        const val A300_ID = "sharp-zaurus-sl-a300"
        const val ZAURUS_ID = "sharp-zaurus-sl-c3000"
        const val ZAURUS_TOSA_ID = "sharp-zaurus-sl-6000l"
        const val ZAURUS_C1000_ID = "sharp-zaurus-sl-c1000"
        const val ZAURUS_C3200_ID = "sharp-zaurus-sl-c3200"
        const val GEOFOX_ID = "geofox-one"
        const val OSARIS_ID = "oregon-osaris"
        const val PSION_SERIES_5_ID = "psion-series5"
        const val PSION_5MX_ID = "psion-5mx"
        const val PSION_MC218_ID = "psion-mc218"
        const val PSION_5MX_PRO_ID = "psion-5mx-pro"
        private fun isPsion5mxFamily(id: String) = id == PSION_5MX_ID || id == PSION_MC218_ID || id == PSION_5MX_PRO_ID
        fun hasCompactFlash(id: String?) = byId(id)?.compactFlash == true
        fun sizeLabel(mib: Int) = if (mib >= 1024) "${(mib + 512) / 1024} GB" else "$mib MB"
        fun sizeLabel(bytes: Long) = if (bytes >= 1L shl 30) "${bytes shr 30} GB" else "${bytes shr 20} MB"
        // Classic Memory Stick physical bytes: each MB is 2048 pages of 512 + 9 bytes.
        fun memoryStickPhysicalBytes(mb: Int) = mb.toLong() * 2048 * 521
        val MEMORY_STICK_SIZES = listOf(4, 8, 16, 32, 64, 128)
        // Memory Stick Pro sizes in MiB; "2 GB" is 1886 MiB like a real 2 GB card.
        val MEMORY_STICK_PRO_SIZES = listOf(256, 512, 1024, 1886)
        val entries: List<Device> get() = deviceInventory
        val shown: List<Device> get() = entries
        fun byId(id: String?) = entries.firstOrNull { it.id == id }
        // Compatibility names for callers and saved-setting migrations.
        val TX: Device get() = byId("palm-tx")!!
        val E2: Device get() = byId("palm-e2")!!
        val ZIRE72: Device get() = byId("palm-zire-72")!!
    }
}
