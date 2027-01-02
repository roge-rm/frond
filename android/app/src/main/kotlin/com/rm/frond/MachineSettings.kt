package com.rm.frond

import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.io.IOException

// Where the CLIE jog controls go; arg is the saved name and the core's --jog-controls value.
enum class JogControls(val label: String, val arg: String) {
    HIDDEN("Hidden", "hidden"),
    SCREEN("Left of screen", "screen"),
    KEYBOARD("Left of keyboard", "keyboard"),
    ;

    // A CLIE without a keyboard puts KEYBOARD's jog controls beside its silkscreen and buttons.
    fun label(besideButtons: Boolean) = if (this == KEYBOARD && besideButtons) "Beside the buttons" else label
}

// Where the CLIE jog controls go in landscape with the game controller; arg is the saved name and
// the core's --jog-controls-landscape value.
enum class JogLandscape(val label: String, val arg: String) {
    HIDDEN("Hidden", "hidden"),
    BESIDE("Left of controller", "beside"),
    UNDER("Under screen", "under"),
    OVER("Over screen", "over"),
}

// Psion Revo Plus model; arg is the saved name and the core's --psion-model value. The Diamond Mako is a Revo Plus
// with the US locale in its EEPROM.
enum class PsionModel(val label: String, val arg: String) {
    REVO_PLUS("Revo Plus", "revo-plus"),
    MAKO("Diamond Mako", "mako"),
}

// CPU engine; arg is the saved name and the core's --engine value. Fast falls back to Exact
// where the core has no JIT.
enum class Engine(val label: String, val arg: String, val line: String) {
    EXACT("Exact", "exact", "Matches the real device's timing."),
    FAST("Fast", "fast", "Faster; timing can differ a little from the real device."),
}

// A device's speed; arg is the saved name and both cores' --speed value. Original runs at the real
// clock (an ARM device follows the clock its guest sets), a multiplier at that many times it, Uncapped
// as fast as the host can. An older Frond reads a multiplier as Original.
enum class CpuSpeed(val label: String, val arg: String) {
    ORIGINAL("Original", "original"),
    X1_5("1.5x", "1.5x"),
    X2("2x", "2x"),
    X3("3x", "3x"),
    X4("4x", "4x"),
    X8("8x", "8x"),
    UNCAPPED("Uncapped", "uncapped");

    val line: String get() = when (this) {
        ORIGINAL -> "The real device's speed."
        UNCAPPED -> "As fast as this phone or tablet can go."
        else -> "${label.removeSuffix("x")} times the real device's speed."
    }

    companion object {
        // The 68k core has no 8x; its Uncapped is the same speed.
        fun options(m68k: Boolean) = entries.filter { !(m68k && it == X8) }

        // What the core is given for this device.
        fun forCore(speed: CpuSpeed, m68k: Boolean) = if (m68k && speed == X8) UNCAPPED else speed
    }
}

// Zodiac: where the games' music goes; arg is the saved name. The game's own FM sound, a SoundFont the core plays in
// the app, or a MIDI device through MidiManager.
enum class MusicOutput(val label: String, val arg: String) {
    FM("Built-in FM Synth", "fm"),
    SOUNDFONT("SoundFont", "soundfont"),
    MIDI("MIDI device", "midi"),
}

// When the on-screen controls show. Hidden covers the bar handle, keyboard button, jog panels and drawn keyboards.
enum class TouchControls(val label: String, val arg: String) {
    SHOW("Show", "show"), HIDE("Hide", "hide"), CONTROLLER("Hide with a controller", "controller");

    companion object {
        fun fromArg(arg: String?): TouchControls? = entries.firstOrNull { it.arg == arg }
    }
}

// Android: whether the bar over the running machine hides by itself over the Palm or takes its own space.
// arg is the saved name.
enum class BarMode(val label: String, val arg: String) {
    AUTO_HIDE("Auto-hide", "autohide"),
    OWN_SPACE("Own space", "space"),
}

// The phone key held to record on a device with a voice or record key; arg is the saved name. The key is only
// used while that machine runs. keyCode is an Android KeyEvent code, 0 for none.
enum class RecordKey(val label: String, val arg: String, val keyCode: Int) {
    NONE("None", "none", 0),
    VOLUME_DOWN("Volume down", "volume-down", android.view.KeyEvent.KEYCODE_VOLUME_DOWN),
    VOLUME_UP("Volume up", "volume-up", android.view.KeyEvent.KEYCODE_VOLUME_UP),
    L3("Gamepad L3", "l3", android.view.KeyEvent.KEYCODE_BUTTON_THUMBL),
    SELECT("Gamepad Select", "select", android.view.KeyEvent.KEYCODE_BUTTON_SELECT),
    ;

    fun matches(code: Int) = keyCode != 0 && code == keyCode

    companion object {
        fun byArg(arg: String?) = entries.firstOrNull { it.arg == arg } ?: NONE
    }
}

// Which per-machine rows Edit settings and the running menu show. Every device has speed. A 68k device
// has contrast (on a grey LCD) and no engine or low-latency audio.
data class MachineRows(val contrast: Boolean, val speed: Boolean, val engine: Boolean, val audioPreview: Boolean) {
    companion object {
        fun of(device: Device) = MachineRows(
            contrast = device.lcdContrast,
            speed = true,
            engine = device.engineChoice,
            audioPreview = !device.listsPresentOnly && !device.hostAudio.refused,
        )
    }
}

// Preferences owned by one added machine, outside the guest's saved state.
data class MachineSettings(
    val size: ScreenSize = ScreenSize.FIT,
    val smoothing: Boolean = false,
    // ARM devices: a speed readout in the corner of the screen.
    val showMips: Boolean = false,
    val sound: Boolean = true,
    val fastAudio: Boolean = false,
    val microphone: Boolean = false,
    val showKeyboard: Boolean = true,
    val screenOnly: Boolean = false,
    // New machines put the jog controls left of the keyboard.
    val jogControls: JogControls = JogControls.KEYBOARD,
    // CLIE with the game controller: the jog controls in landscape.
    val jogLandscape: JogLandscape = JogLandscape.BESIDE,
    // Applies at next start.
    val engine: Engine = Engine.EXACT,
    // 68k devices: LCD contrast 0 to 100. Speed is for every device and applies at once.
    val contrast: Int = DEFAULT_CONTRAST,
    // False until a contrast is chosen, so a session's own saved contrast stays.
    val contrastSet: Boolean = false,
    val speed: CpuSpeed = CpuSpeed.ORIGINAL,
    // Android: whether the bar over the running machine shows.
    val barShown: Boolean = true,
    val barMode: BarMode = BarMode.AUTO_HIDE,
    // Touch controls for this machine, null for the app setting.
    val touchControls: TouchControls? = null,
    // Infrared: off, phone (the core's own mobile phone), printer (an IrDA printer), or link:<id> for a connection (InfraredChoice). Applied at every start.
    val infrared: String = InfraredChoice.OFF,
    // Serial: off, a connection, a snap-on modem or Sync Manager.
    val serial: String = InfraredChoice.OFF,
    // Bluetooth: off, radio (This Frond's radio) or link:<id> (BluetoothChoice). Applied at every start.
    val bluetooth: String = BluetoothChoice.OFF,
    val danaView: DanaView = DanaView(),
    // Dana: what is on the USB host port, off, printer or wifi (applied at every start).
    val usbPort: String = UsbPort.OFF,
    // Dana Wireless: the built-in Wi-Fi module's radio (applied at every start).
    val wifiModule: Boolean = true,
    // Psion Revo Plus: the model, applied at every start (EPOC reads the locale at its next reset).
    val psionModel: PsionModel = PsionModel.REVO_PLUS,
    // The guest motor drives the controller's or the phone's vibrator.
    val rumble: Boolean = true,
    // Zodiac in Fast: the ROM takes each stick sample as it is (the core's --direct-stick).
    val directStick: Boolean = true,
    // Dell Axim X51v in Fast: OpenGL ES drawn on the phone's GPU; off passes the core --no-host-gpu-3d.
    val hostGpu3d: Boolean = true,
    // Treo 180, 180g, 270 and 300: Blazer's web pages through Frond, and sites on this phone or the home network
    // refused. Applied at start.
    val webPages: Boolean = true,
    val webBlockLocal: Boolean = false,
    // CLIE TG50: the game controller on the connector. null leaves what the session has (nothing was chosen yet).
    val gamepad: Boolean? = null,
    // The battery the Palm reads: Maximum, a set level (0 to 100), or this phone's. Charging is the Palm on its charger,
    // used by Maximum and Set level. Applied live and at every start.
    val batteryMode: BatteryMode = BatteryMode.MAX,
    val batteryLevel: Int = DEFAULT_BATTERY_LEVEL,
    val batteryCharging: Boolean = true,
    val headphonesIn: Boolean = false,
    // The emulated network's mode, for a device that has one. Applied at every start.
    val network: NetworkMode = NetworkMode.DISABLED,
    val nokiaTestPhone: Boolean = false,
    val wifiSecurity: WifiSecurity = WifiSecurity.OPEN,
    // Zodiac: Music output, the SoundFont's copy in the app's files (SoundFonts) and the MIDI device's name. With
    // nothing picked the game's own sound plays. Applied at every start.
    val musicOutput: MusicOutput = MusicOutput.FM,
    val soundFont: String = "",
    val midiDevice: String = "",
    // A device with a voice or record key: the phone key held to record.
    val recordKey: RecordKey = RecordKey.NONE,
    // 68k: whether the machine's ROM takes IR HotSync, as frond-68k said when it last ran (irda-sync-support); null
    // until it has run. The home settings can't ask the core, so they hide Infrared Sync Manager on false.
    val irSync: Boolean? = null,
    val series5RamMib: Int = 8,
    val siboRamKib: Int = 0,
    val workaboutSerial: String = "",
    val workaboutNicd: Boolean = false,
    // Siena locale held in the ROM, read at boot: "" is UK, else us, swedish or spanish.
    val sienaLanguage: String = "",
    val romLanguage: String = "", // "english" or empty for the ROM's own
    val osarisRamMib: Int = 8,
    val geofoxRamMib: Int = 16,
    val geofoxKeyboard: String = "",
    val strongArmRamMib: Int = 0,
    val netPadPanel: String = "reflective",
    val netPadOrientation: String = "landscape",
    val deviceEmulatorSettings: DeviceEmulatorSettings = DeviceEmulatorSettings(),
) {
    fun json(): JSONObject = JSONObject().put("size", size.name).put("smoothing", smoothing).put("showMips", showMips)
        .put("sound", sound).put("fastAudio", fastAudio).put("microphone", microphone)
        .put("showKeyboard", showKeyboard).put("jogControls", jogControls.arg)
        .put("showJogControls", jogControls != JogControls.HIDDEN).put("jogControlsLandscape", jogLandscape.arg)
        .put("engine", engine.arg).put("speed", speed.arg).put("barShown", barShown).put("barMode", barMode.arg).put("infrared", infrared).put("serial", serial).put("bluetooth", bluetooth).put("danaView", danaView.json()).put("usbPort", usbPort).put("usbPrinter", usbPort == UsbPort.PRINTER).put("wifiModule", wifiModule).put("rumble", rumble).also { if (contrastSet) it.put("contrast", contrast); gamepad?.let { on -> it.put("gamepad", on) }
        // Saved only when not the default.
        if (screenOnly) it.put("screenOnly", true)
        touchControls?.let { t -> it.put("touchControls", t.arg) }
        if (batteryMode != BatteryMode.MAX) it.put("batteryMode", batteryMode.arg)
        if (batteryLevel != DEFAULT_BATTERY_LEVEL) it.put("batteryLevel", batteryLevel)
        if (!batteryCharging) it.put("batteryCharging", false)
        if (headphonesIn) it.put("headphonesIn", true)
        if (wifiSecurity != WifiSecurity.OPEN) it.put("wifiSecurity", wifiSecurity.id)
        if (network != NetworkMode.DISABLED) it.put("network", network.id)
        if (nokiaTestPhone) it.put("nokiaTestPhone", true)
        if (!directStick) it.put("directStick", false)
        if (!hostGpu3d) it.put("hostGpu3d", false)
        if (!webPages) it.put("webPages", false)
        if (webBlockLocal) it.put("webBlockLocal", true)
        if (musicOutput != MusicOutput.FM) it.put("musicOutput", musicOutput.arg)
        if (soundFont.isNotEmpty()) it.put("soundFont", soundFont)
        if (midiDevice.isNotEmpty()) it.put("midiDevice", midiDevice)
        if (recordKey != RecordKey.NONE) it.put("recordKey", recordKey.arg)
        if (psionModel != PsionModel.REVO_PLUS) it.put("psionModel", psionModel.arg)
        if (geofoxRamMib == 4) it.put("geofoxRamMib", 4)
        if (geofoxKeyboard.isNotEmpty()) it.put("geofoxKeyboard", geofoxKeyboard)
        if (strongArmRamMib != 0) it.put("strongArmRamMib", strongArmRamMib)
        if (netPadPanel != "reflective") it.put("netPadPanel", netPadPanel)
        if (netPadOrientation != "landscape") it.put("netPadOrientation", netPadOrientation)
        if (siboRamKib != 0) it.put("siboRamKib", siboRamKib)
        if (workaboutSerial.isNotEmpty()) it.put("workaboutSerial", workaboutSerial)
        if (workaboutNicd) it.put("workaboutNicd", true)
        if (sienaLanguage.isNotEmpty()) it.put("sienaLanguage", sienaLanguage)
        if (romLanguage.isNotEmpty()) it.put("romLanguage", romLanguage)
        if (series5RamMib == 4) it.put("series5RamMib", 4)
        if (osarisRamMib != 8) it.put("osarisRamMib", osarisRamMib)
        if (deviceEmulatorSettings != DeviceEmulatorSettings()) it.put("deviceEmulator", deviceEmulatorSettings.json())
        irSync?.let { on -> it.put("irSync", on) } }

    fun applyTo(settings: Settings) = settings.copy(size = size, smoothing = smoothing, sound = sound)

    // m68k: frond-68k's arguments, with contrast and speed and no engine. both: --speed unless Original.
    // tg50Controls: Show keyboard and the jog controls; jogControls: the jog controls on their own.
    fun arguments(soundSupported: Boolean = true, tg50Controls: Boolean = false, m68k: Boolean = false, colourLcd: Boolean = false,
                  jogControls: Boolean = tg50Controls, gamepadSupported: Boolean = false, touchHidden: Boolean = false,
                  headphonesSupported: Boolean = false, lowRes: Boolean = false, density: Int = 1): List<String> = buildList {
        addAll(listOf("--window-fit", this@MachineSettings.size.arg(lowRes, density)))
        if (gamepadSupported) this@MachineSettings.gamepad?.let { addAll(listOf("--gamepad", if (it) "on" else "off")) }
        if (smoothing) add("--smooth-lcd")
        if (tg50Controls && !showKeyboard) add("--hide-keyboard")
        if (jogControls) addAll(listOf("--jog-controls", if (touchHidden) JogControls.HIDDEN.arg else this@MachineSettings.jogControls.arg))
        if (gamepadSupported) addAll(listOf("--jog-controls-landscape", if (touchHidden) JogLandscape.HIDDEN.arg else jogLandscape.arg))
        if (touchHidden || screenOnly) add("--hide-buttons")
        if (!soundSupported || !sound) add("--no-sound")
        if (headphonesSupported && headphonesIn) add("--headphones-in")
        if (m68k) {
            if (contrastSet && !colourLcd) addAll(listOf("--contrast", contrast.toString()))
        } else if (engine == Engine.FAST) addAll(listOf("--engine", engine.arg))
        if (speed != CpuSpeed.ORIGINAL) addAll(listOf("--speed", CpuSpeed.forCore(speed, m68k).arg))
    }

    // A device without an engine choice runs Exact, whatever was saved. A port or microphone the device doesn't have
    // starts off, so an older session that had one on loads without it.
    fun forEditor(device: Device): MachineSettings = if (device.nokiaGeos) forDevice(device) else this

    fun forDevice(device: Device): MachineSettings = copy(
        engine = if (device.engineChoice) engine else Engine.EXACT,
        speed = if (device.jornada) CpuSpeed.ORIGINAL else speed,
        infrared = if (device.has(Device.INFRARED) &&
            (!device.nokiaGeos || infrared == InfraredChoice.PRINTER || InfraredChoice.normalise(infrared) == infrared) &&
            (!device.rita || device.infrared && infrared != InfraredChoice.PHONE && infrared != InfraredChoice.SYNC_MANAGER) &&
            (device.rita || InfraredChoice.direct(infrared) == null) &&
            (!infrared.startsWith(InfraredChoice.UNIX) || InfraredChoice.direct(infrared) != null) &&
            (infrared != InfraredChoice.PRINTER || device.infraredPrinterGreyed == null)) infrared else InfraredChoice.OFF,
        serial = when {
            !device.has(Device.SERIAL) -> InfraredChoice.OFF
            device.nokiaGeos -> InfraredChoice.normalise(serial)
            serial == InfraredChoice.LOCAL_TALK && !device.runs(Device.LOCAL_TALK) -> InfraredChoice.OFF
            serial == InfraredChoice.KEYBOARD && !device.runs(Device.SERIAL_KEYBOARD) -> InfraredChoice.OFF
            else -> serial
        },
        bluetooth = if (device.has(Device.BLUETOOTH) && (!device.rita || device.bluetooth && bluetooth != BluetoothChoice.PHONE))
            bluetooth else BluetoothChoice.OFF,
        microphone = microphone && device.has(Device.MICROPHONE),
        wifiSecurity = if (wifiSecurity in device.wifiSecurityModes) wifiSecurity else WifiSecurity.OPEN,
        network = if (network in device.networkModes) network else NetworkMode.DISABLED,
        nokiaTestPhone = nokiaTestPhone && device.nokiaGeos,
    )

    // The Revo Plus's model for the core.
    fun psionModelArguments(device: Device): List<String> =
        if (device.id == PSION_REVO_PLUS) listOf("--psion-model", psionModel.arg) else emptyList()

    fun strongArmArguments(device: Device): List<String> = buildList {
        if (strongArmRamMib in device.psionRamSizes) addAll(listOf("--ram-size", strongArmRamMib.toString()))
        if (device.netPad) addAll(listOf("--netpad-panel", netPadPanel, "--netpad-orientation", netPadOrientation))
    }

    // The Zodiac's Direct stick for the core, used only with the Fast engine.
    fun directStickArguments(): List<String> =
        if (engine == Engine.FAST && directStick) listOf("--direct-stick") else emptyList()

    // The X51v's Host GPU 3D for the core, Fast only (the core turns it on there by default).
    fun hostGpu3dArguments(): List<String> =
        if (engine == Engine.FAST && !hostGpu3d) listOf("--no-host-gpu-3d") else emptyList()

    // The Web pages settings for the core, with the cookie jar in the machine's folder (in memory only without one).
    // The caller checks the device has them (Device.webPages).
    fun webPagesArguments(machineFolder: java.io.File?): List<String> = when {
        !webPages -> listOf("--no-web-pages")
        else -> buildList {
            machineFolder?.let { addAll(listOf("--web-cookies", java.io.File(it, WEB_COOKIES).path)) }
            if (webBlockLocal) add("--web-block-local")
        }
    }

    // The Zodiac's Music output for the core: a SoundFont that is there, or a MIDI device the activity found
    // (midiDeviceId, its MidiManager id). Nothing for the game's own sound or a choice with nothing to use.
    fun musicArguments(soundFontThere: Boolean, midiDeviceId: Int?): List<String> = when {
        musicOutput == MusicOutput.SOUNDFONT && soundFont.isNotEmpty() && soundFontThere -> listOf("--music-soundfont", soundFont)
        musicOutput == MusicOutput.MIDI && midiDeviceId != null -> ZodiacMidiChoice.arguments(midiDeviceId)
        else -> emptyList()
    }

    // Audio arguments: the host period always, so low-latency limits are sized for Android's
    // bursty output like normal audio, plus --fast-audio on qualified firmware (qualified reads
    // the NOR, so it's only called with low latency on) or --low-latency-queue.
    fun audioArguments(lowLatencyAvailable: Boolean, period: Int, qualified: () -> Boolean): List<String> = buildList {
        if (fastAudio && lowLatencyAvailable) add(HostAudio.option(qualified()))
        addAll(listOf("--audio-period", period.toString()))
    }

    // The core's display command argument, for changing these while it runs.
    fun displayArgument(tg50Controls: Boolean = false, m68k: Boolean = false, colourLcd: Boolean = false,
                        jogControls: Boolean = tg50Controls, gamepadSupported: Boolean = false, touchHidden: Boolean = false,
                        lowRes: Boolean = false, density: Int = 1): String = buildString {
        append("fit=${this@MachineSettings.size.arg(lowRes, density)} smooth=${if (smoothing) "on" else "off"}")
        if (tg50Controls) append(" keyboard=${if (showKeyboard) "on" else "off"}")
        if (jogControls) append(" jog=${if (touchHidden) JogControls.HIDDEN.arg else this@MachineSettings.jogControls.arg}")
        if (gamepadSupported) append(" jog-landscape=${if (touchHidden) JogLandscape.HIDDEN.arg else jogLandscape.arg}")
        if (m68k && !colourLcd) append(" contrast=$contrast")
        append(" buttons=${if (touchHidden || screenOnly) "off" else "on"}")
    }

    // The pad state the core reports, as the setting, so a session loaded with its own state starts
    // with it next time, as on the desktop. Null when nothing changes: busy or unknown, or the setting
    // already matches.
    fun gamepadFromCore(state: String?): MachineSettings? {
        val attached = when (state) { "attached" -> true; "detached" -> false; else -> return null }
        return if (gamepad == attached) null else copy(gamepad = attached)
    }

    fun workaboutSerialFor(device: Device): String =
        workaboutSerial.takeUnless { it == "laser" && !device.workaboutLaserOption }.orEmpty()

    fun forDevice(from: Device, to: Device): MachineSettings =
        copy(
            engine = if (engine == from.defaultEngine) to.defaultEngine else engine,
            showKeyboard = if (showKeyboard == from.keyboardShown) to.keyboardShown else showKeyboard,
            strongArmRamMib = strongArmRamMib.takeIf { it in to.psionRamSizes } ?: 0,
            workaboutSerial = workaboutSerialFor(to),
            sienaLanguage = if (to.siena) sienaLanguage else "",
            romLanguage = if (to.rx5915) romLanguage else "",
            serial = when {
                serial == InfraredChoice.LOCAL_TALK && !to.runs(Device.LOCAL_TALK) -> InfraredChoice.OFF
                serial == InfraredChoice.PPP && !(to.directPpp && to.serialPort) -> InfraredChoice.OFF
                serial == InfraredChoice.SYNC_MANAGER && !SyncProtocol.serialHotSync(to) -> InfraredChoice.OFF
                serial == InfraredChoice.KEYBOARD && !to.serialKeyboard -> InfraredChoice.OFF
                serial == InfraredChoice.PLP_PRINTER && !(to.epoc && to.serialPort) -> InfraredChoice.OFF
                serial == InfraredChoice.PRINTER && !to.serialPrinter -> InfraredChoice.OFF
                else -> serial
            },
            infrared = when {
                InfraredChoice.direct(infrared) != null && !(to.rita && to.infrared) -> InfraredChoice.OFF
                infrared == InfraredChoice.SYNC_MANAGER && !(to.infrared && SyncProtocol.forDevice(to) == SyncProtocol.HOT_SYNC) -> InfraredChoice.OFF
                else -> infrared
            },
            irSync = if (from == to) irSync else null,
        ).forEditor(to)

    companion object {
        const val DEFAULT_CONTRAST = 50
        const val DEFAULT_BATTERY_LEVEL = 100
        const val PSION_REVO_PLUS = "psion-revo-plus"
        // The cookie jar's file in a machine's folder, the same name as the desktop's.
        const val WEB_COOKIES = "web-cookies.txt"

        // A new machine's settings for a device.
        fun defaults(device: Device) = MachineSettings(engine = device.defaultEngine, showKeyboard = device.keyboardShown)

        // Settings saved before the choice only had showJogControls: shown was left of the screen.
        private fun jogControls(json: JSONObject): JogControls =
            JogControls.entries.firstOrNull { it.arg == json.optString("jogControls") }
                ?: if (json.optBoolean("showJogControls", true)) JogControls.SCREEN else JogControls.HIDDEN

        fun from(json: JSONObject?, fallback: MachineSettings = MachineSettings()): MachineSettings {
            if (json == null) return fallback
            return MachineSettings(
                size = ScreenSize.entries.firstOrNull { it.name == json.optString("size") } ?: fallback.size,
                smoothing = json.optBoolean("smoothing", fallback.smoothing),
                showMips = json.optBoolean("showMips", fallback.showMips),
                sound = json.optBoolean("sound", fallback.sound),
                fastAudio = json.optBoolean("fastAudio", fallback.fastAudio),
                microphone = json.optBoolean("microphone", fallback.microphone),
                showKeyboard = json.optBoolean("showKeyboard", true),
                screenOnly = json.optBoolean("screenOnly", fallback.screenOnly),
                jogControls = jogControls(json),
                jogLandscape = JogLandscape.entries.firstOrNull { it.arg == json.optString("jogControlsLandscape") } ?: fallback.jogLandscape,
                engine = Engine.entries.firstOrNull { it.arg == json.optString("engine") } ?: fallback.engine,
                contrast = json.optInt("contrast", fallback.contrast).coerceIn(0, 100),
                contrastSet = json.has("contrast") || fallback.contrastSet,
                speed = CpuSpeed.entries.firstOrNull { it.arg == json.optString("speed") } ?: fallback.speed,
                barShown = json.optBoolean("barShown", fallback.barShown),
                barMode = BarMode.entries.firstOrNull { it.arg == json.optString("barMode") } ?: fallback.barMode,
                touchControls = if (json.has("touchControls")) TouchControls.fromArg(json.optString("touchControls")) else fallback.touchControls,
                infrared = InfraredChoice.normaliseInfrared(json.optString("infrared", fallback.infrared)),
                serial = InfraredChoice.normaliseSerial(json.optString("serial", fallback.serial)),
                bluetooth = BluetoothChoice.normalise(json.optString("bluetooth", fallback.bluetooth)),
                danaView = DanaView.from(json.optJSONObject("danaView"), fallback.danaView),
                usbPort = if (json.has("usbPort")) UsbPort.normalise(json.optString("usbPort"))
                    else if (json.has("usbPrinter")) UsbPort.normalise(null, json.optBoolean("usbPrinter")) else fallback.usbPort,
                wifiModule = json.optBoolean("wifiModule", fallback.wifiModule),
                rumble = json.optBoolean("rumble", fallback.rumble),
                directStick = json.optBoolean("directStick", fallback.directStick),
                hostGpu3d = json.optBoolean("hostGpu3d", fallback.hostGpu3d),
                webPages = json.optBoolean("webPages", fallback.webPages),
                webBlockLocal = json.optBoolean("webBlockLocal", fallback.webBlockLocal),
                gamepad = if (json.has("gamepad")) json.optBoolean("gamepad") else fallback.gamepad,
                batteryMode = BatteryMode.entries.firstOrNull { it.arg == json.optString("batteryMode") } ?: BatteryMode.MAX,
                batteryLevel = json.optInt("batteryLevel", DEFAULT_BATTERY_LEVEL).coerceIn(0, 100),
                batteryCharging = json.optBoolean("batteryCharging", true),
                headphonesIn = json.optBoolean("headphonesIn", false),
                wifiSecurity = WifiSecurity.byId(json.optString("wifiSecurity")) ?: WifiSecurity.OPEN,
                network = NetworkMode.byId(json.optString("network")) ?: NetworkMode.DISABLED,
                nokiaTestPhone = json.optBoolean("nokiaTestPhone"),
                musicOutput = MusicOutput.entries.firstOrNull { it.arg == json.optString("musicOutput") } ?: MusicOutput.FM,
                soundFont = json.optString("soundFont", ""),
                midiDevice = json.optString("midiDevice", ""),
                recordKey = RecordKey.byArg(json.optString("recordKey")),
                irSync = if (json.has("irSync")) json.optBoolean("irSync") else fallback.irSync,
                geofoxRamMib = if (json.optInt("geofoxRamMib", fallback.geofoxRamMib) == 4) 4 else 16,
                deviceEmulatorSettings = DeviceEmulatorSettings.from(json.optJSONObject("deviceEmulator")),
                geofoxKeyboard = json.optString("geofoxKeyboard", fallback.geofoxKeyboard).takeIf { it in listOf("uk", "us") } ?: "",
                strongArmRamMib = json.optInt("strongArmRamMib", fallback.strongArmRamMib)
                    .takeIf { it in listOf(16, 32, 64) } ?: 0,
                netPadPanel = json.optString("netPadPanel", fallback.netPadPanel)
                    .takeIf { it == "transflective" } ?: "reflective",
                netPadOrientation = json.optString("netPadOrientation", fallback.netPadOrientation)
                    .takeIf { it == "portrait" } ?: "landscape",
                siboRamKib = json.optInt("siboRamKib", fallback.siboRamKib).takeIf { it in listOf(128, 256, 512, 1024, 2048) } ?: 0,
                workaboutSerial = json.optString("workaboutSerial", fallback.workaboutSerial)
                    .takeIf { it in listOf("dock", "a", "b", "laser") }.orEmpty(),
                workaboutNicd = json.optBoolean("workaboutNicd", fallback.workaboutNicd),
                sienaLanguage = json.optString("sienaLanguage", fallback.sienaLanguage).takeIf { it in listOf("us", "swedish", "spanish") }.orEmpty(),
                romLanguage = json.optString("romLanguage", fallback.romLanguage).takeIf { it == "english" }.orEmpty(),
                series5RamMib = if (json.optInt("series5RamMib", fallback.series5RamMib) == 4) 4 else 8,
                osarisRamMib = json.optInt("osarisRamMib", fallback.osarisRamMib).takeIf { it in listOf(4, 8, 16) } ?: 8,
                psionModel = PsionModel.entries.firstOrNull { it.arg == json.optString("psionModel") } ?: fallback.psionModel,
            )
        }
    }
}

// The Home and emulator processes share a lock and replace metadata atomically. Keep the lock file
// in place so another process cannot lock an unlinked inode. Updates read the latest sidecar.
internal object SessionMetadata {
    @Synchronized
    fun <T> locked(file: File, work: () -> T): T {
        file.parentFile!!.mkdirs()
        return RandomAccessFile(File(file.parentFile, ".metadata.lock"), "rw").use { lock ->
            lock.channel.lock().use { work() }
        }
    }

    fun read(file: File, defaults: () -> MachineSettings): JSONObject = locked(file) {
        val json = JSONObject(file.readText())
        if (!json.has("settings")) {
            json.put("settings", defaults().json())
            writeUnlocked(file, json)
        }
        json
    }

    fun write(file: File, json: JSONObject) = locked(file) { writeUnlocked(file, json) }

    fun update(file: File, change: (JSONObject) -> Unit) = locked(file) {
        val json = JSONObject(file.readText())
        change(json)
        writeUnlocked(file, json)
    }

    // Only inside locked().
    internal fun writeUnlocked(file: File, json: JSONObject) {
        val temporary = File(file.path + ".tmp")
        try {
            temporary.outputStream().use { output ->
                output.write(json.toString().toByteArray(Charsets.UTF_8))
                output.fd.sync()
            }
            if (!temporary.renameTo(file)) throw IOException("can't write ${file.name}")
        } finally {
            temporary.delete()
        }
    }
}
