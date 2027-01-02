package com.rm.frond

import org.json.JSONArray
import org.json.JSONObject

// The settings export file both apps read and write: JSON, "frondSettings" is the format version.
//   { "frondSettings": 1,
//     "app": { "resume", "autosaveMinutes", "allowUnsupportedRoms", "debugger", "debuggerPort", "debuggerNetwork", "touchControls",
//              "desktop": {...}, "android": {...} },
//     "machines": [ { "name", "device" (the device id), "settings": {shared keys},
//                     "desktop": {...}, "android": {...} } ] }
// Each app reads its own "desktop" or "android" part and ignores the other's, and ignores keys it doesn't know.
// The controller map and the peripheral choices are in the app's part: their text differs between the apps.
// Never holds firmware, card images, session data, folders, SoundFont or MIDI choices, or connections to other Fronds.
object SettingsFile {
    const val FORMAT = 1

    // A choice that means the same on another phone: not a port number, socket or connection.
    fun portable(value: String) = !value.contains(':') && value != "pty"

    class Parsed(val error: String?, val app: JSONObject = JSONObject(), val machines: List<JSONObject> = emptyList())

    fun appObject(settings: Settings): JSONObject = JSONObject()
        .put("autosaveMinutes", settings.autosave.minutes)
        .put("resume", settings.resume).put("allowUnsupportedRoms", settings.allowUnsupportedRoms)
        .put("debugger", settings.debugger).put("debuggerPort", settings.debuggerPort)
        .put("debuggerNetwork", settings.debuggerNetwork).put("touchControls", settings.touchControls.arg)
        .put("android", JSONObject().put("orientation", settings.orientation.name).put("immersive", settings.immersive))

    // The settings with what the file gives put on top; keys that are missing or not valid stay.
    fun applyApp(settings: Settings, file: JSONObject): Settings {
        val mine = file.optJSONObject("android") ?: JSONObject()
        val port = if (file.has("debuggerPort")) NetRelay.port(file.optInt("debuggerPort").toString()) else null
        return settings.copy(
            autosave = Autosave.from(file.opt("autosaveMinutes"), settings.autosave),
            resume = file.optBoolean("resume", settings.resume),
            allowUnsupportedRoms = file.optBoolean("allowUnsupportedRoms", settings.allowUnsupportedRoms),
            debugger = file.optBoolean("debugger", settings.debugger),
            debuggerPort = port ?: settings.debuggerPort,
            debuggerNetwork = file.optBoolean("debuggerNetwork", settings.debuggerNetwork),
            orientation = Orientation.entries.firstOrNull { it.name == mine.optString("orientation") } ?: settings.orientation,
            immersive = mine.optBoolean("immersive", settings.immersive),
            touchControls = TouchControls.fromArg(file.optString("touchControls")) ?: settings.touchControls,
        )
    }

    // The keys both apps share, from one machine's settings.
    fun sharedMachine(m: MachineSettings, includePhonePeer: Boolean = true): JSONObject {
        val o = JSONObject().put("smoothing", m.smoothing).put("sound", m.sound).put("fastAudio", m.fastAudio)
            .put("microphone", m.microphone).put("showKeyboard", m.showKeyboard).put("screenOnly", m.screenOnly)
            .put("touchControls", m.touchControls?.arg ?: "app")
            .put("jogControls", m.jogControls.arg).put("jogControlsLandscape", m.jogLandscape.arg)
            .put("engine", m.engine.arg).put("speed", m.speed.arg).put("barShown", m.barShown).put("showMips", m.showMips)
            .put("rumble", m.rumble).put("directStick", m.directStick).put("hostGpu3d", m.hostGpu3d).put("headphonesIn", m.headphonesIn)
            .put("webPages", m.webPages).put("webBlockLocal", m.webBlockLocal)
            .put("batteryMode", m.batteryMode.arg).put("batteryLevel", m.batteryLevel).put("batteryCharging", m.batteryCharging)
            .put("usbPort", m.usbPort).put("wifiModule", m.wifiModule).put("psionModel", m.psionModel.arg)
            .put("series5RamMib", m.series5RamMib).put("siboRamKib", m.siboRamKib).put("workaboutSerial", m.workaboutSerial)
            .put("workaboutNicd", m.workaboutNicd).put("sienaLanguage", m.sienaLanguage).put("romLanguage", m.romLanguage).put("osarisRamMib", m.osarisRamMib).put("geofoxRamMib", m.geofoxRamMib)
            .put("geofoxKeyboard", m.geofoxKeyboard)
        if (m.wifiSecurity != WifiSecurity.OPEN) o.put("wifiSecurity", m.wifiSecurity.id)
        if (m.network != NetworkMode.DISABLED) o.put("network", m.network.id)
        if (includePhonePeer) o.put("nokiaTestPhone", m.nokiaTestPhone)
        if (m.contrastSet) o.put("contrast", m.contrast)
        m.gamepad?.let { o.put("gamepad", it) }
        val d = m.deviceEmulatorSettings
        if (d != DeviceEmulatorSettings()) {
            // Ports can name a path, port number or connection; those go out as off.
            fun port(value: String) = if (portable(value)) value else "off"
            o.put("deviceEmulator", JSONObject().put("ram", d.ram).put("storage", d.storage).put("network", d.network)
                .put("sync", d.sync).put("com1", port(d.com1)).put("com2", port(d.com2)).put("com3", port(d.com3)).put("infrared", port(d.infrared))
                .put("cellular", port(d.cellular)).put("audioRoute", d.audioRoute).put("screen", d.screen)
                .put("edition", d.edition).put("bar", d.bar))
        }
        return o
    }

    // What only this app reads: the window fit, the bar, the peripheral choices and the controller map text (null for the defaults).
    fun androidExtras(m: MachineSettings, controllerMap: String?): JSONObject {
        val o = JSONObject().put("size", m.size.name).put("barMode", m.barMode.arg)
        for ((key, value) in listOf("infrared" to m.infrared, "serial" to m.serial, "bluetooth" to m.bluetooth))
            o.put(key, if (portable(value)) value else "off")
        if (m.recordKey != RecordKey.NONE) o.put("recordKey", m.recordKey.arg)
        controllerMap?.let { o.put("controllerMap", it) }
        return o
    }

    fun machineEntry(name: String, deviceId: String, m: MachineSettings, controllerMap: String?): JSONObject =
        JSONObject().put("name", name).put("device", deviceId)
            .put("settings", sharedMachine(m, includePhonePeer = Device.byId(deviceId)?.nokiaGeos == true))
            .put("android", androidExtras(m, controllerMap))

    fun fileText(app: JSONObject?, machines: List<JSONObject>): String {
        val root = JSONObject().put("frondSettings", FORMAT)
        if (app != null) root.put("app", app)
        if (machines.isNotEmpty()) root.put("machines", JSONArray(machines))
        return root.toString(2)
    }

    fun parse(text: String): Parsed {
        val root = try { JSONObject(text) } catch (e: Exception) { return Parsed("That isn't a Frond settings file.") }
        if (!root.has("frondSettings")) return Parsed("That isn't a Frond settings file.")
        val version = root.optInt("frondSettings", 0)
        if (version > FORMAT) return Parsed("That settings file is from a newer Frond.")
        if (version < 1) return Parsed("That isn't a Frond settings file.")
        val app = root.optJSONObject("app") ?: JSONObject()
        val machines = root.optJSONArray("machines")?.let { list ->
            (0 until list.length()).mapNotNull { list.optJSONObject(it)?.takeIf { e -> e.optString("device").isNotEmpty() } }
        } ?: emptyList()
        if (app.length() == 0 && machines.isEmpty()) return Parsed("That file has no settings in it.")
        return Parsed(null, app, machines)
    }

    // Why one machine's entry can't go onto a machine of this device; null when it can.
    fun refuse(entry: JSONObject, device: Device): String? {
        val id = entry.optString("device")
        if (id == device.id) return null
        val theirs = Device.byId(id)?.label ?: id
        return "Those settings are for a $theirs. This machine is a ${device.label}."
    }

    // The RAM sizes, the Workabout connector, the Geofox keyboard and the Device Emulator's RAM, Storage, screen and keys are set
    // when a machine is added and can't be changed after, so an import leaves them.
    // The entry's settings put on top of m. Keys that are missing or not valid leave m's value; the device drops what it lacks.
    fun applyMachine(m: MachineSettings, entry: JSONObject, device: Device): MachineSettings {
        val s = entry.optJSONObject("settings") ?: JSONObject()
        val mine = entry.optJSONObject("android") ?: JSONObject()
        fun bool(key: String, old: Boolean) = if (s.opt(key) is Boolean) s.getBoolean(key) else old
        fun int(key: String, allowed: List<Int>, old: Int) = if (s.opt(key) is Number) s.getInt(key).takeIf { it in allowed } ?: old else old
        fun text(key: String, allowed: List<String>, old: String) = s.optString(key).takeIf { s.opt(key) is String && it in allowed } ?: old
        fun peripheral(key: String, old: String) = mine.optString(key).takeIf { mine.opt(key) is String && portable(it) } ?: old
        val engine = Engine.entries.firstOrNull { it.arg == s.optString("engine") } ?: m.engine
        var applied = m.copy(
            smoothing = bool("smoothing", m.smoothing), sound = bool("sound", m.sound), fastAudio = bool("fastAudio", m.fastAudio),
            microphone = bool("microphone", m.microphone), showKeyboard = bool("showKeyboard", m.showKeyboard),
            screenOnly = bool("screenOnly", m.screenOnly),
            touchControls = when (val t = s.optString("touchControls")) { "app" -> null; else -> TouchControls.fromArg(t) ?: m.touchControls },
            jogControls = JogControls.entries.firstOrNull { it.arg == s.optString("jogControls") } ?: m.jogControls,
            jogLandscape = JogLandscape.entries.firstOrNull { it.arg == s.optString("jogControlsLandscape") } ?: m.jogLandscape,
            engine = engine,
            speed = CpuSpeed.entries.firstOrNull { it.arg == s.optString("speed") } ?: m.speed,
            barShown = bool("barShown", m.barShown), showMips = bool("showMips", m.showMips), rumble = bool("rumble", m.rumble),
            directStick = bool("directStick", m.directStick), hostGpu3d = bool("hostGpu3d", m.hostGpu3d), headphonesIn = bool("headphonesIn", m.headphonesIn),
            network = NetworkMode.byId(s.optString("network")) ?: m.network,
            nokiaTestPhone = bool("nokiaTestPhone", m.nokiaTestPhone),
            wifiSecurity = WifiSecurity.byId(s.optString("wifiSecurity")) ?: m.wifiSecurity,
            webPages = bool("webPages", m.webPages), webBlockLocal = bool("webBlockLocal", m.webBlockLocal),
            batteryMode = BatteryMode.entries.firstOrNull { it.arg == s.optString("batteryMode") } ?: m.batteryMode,
            batteryLevel = if (s.opt("batteryLevel") is Number) s.getInt("batteryLevel").coerceIn(0, 100) else m.batteryLevel,
            batteryCharging = bool("batteryCharging", m.batteryCharging),
            usbPort = text("usbPort", listOf(UsbPort.OFF, UsbPort.PRINTER, UsbPort.WIFI), m.usbPort),
            wifiModule = bool("wifiModule", m.wifiModule), workaboutNicd = bool("workaboutNicd", m.workaboutNicd),
            sienaLanguage = text("sienaLanguage", listOf("", "us", "swedish", "spanish"), m.sienaLanguage),
            romLanguage = text("romLanguage", listOf("", "english"), m.romLanguage),
            psionModel = PsionModel.entries.firstOrNull { it.arg == s.optString("psionModel") } ?: m.psionModel,
            gamepad = if (s.opt("gamepad") is Boolean) s.getBoolean("gamepad") else m.gamepad,
            size = ScreenSize.entries.firstOrNull { it.name == mine.optString("size") } ?: m.size,
            barMode = BarMode.entries.firstOrNull { it.arg == mine.optString("barMode") } ?: m.barMode,
            infrared = peripheral("infrared", m.infrared), serial = peripheral("serial", m.serial),
            bluetooth = peripheral("bluetooth", m.bluetooth),
            recordKey = if (mine.has("recordKey")) RecordKey.byArg(mine.optString("recordKey")) else m.recordKey,
        )
        if (s.opt("contrast") is Number) applied = applied.copy(contrast = s.getInt("contrast").coerceIn(0, 100), contrastSet = true)
        s.optJSONObject("deviceEmulator")?.let { d ->
            val now = applied.deviceEmulatorSettings
            fun port(key: String, old: String) = d.optString(key).takeIf { d.opt(key) is String && portable(it) } ?: old
            fun pick(key: String, allowed: List<String>, old: String) = d.optString(key).takeIf { d.opt(key) is String && it in allowed } ?: old
            applied = applied.copy(deviceEmulatorSettings = DeviceEmulatorSettings.from(now.json()
                .put("network", pick("network", listOf("off", "ne2000", "cs8900"), now.network))
                .put("sync", pick("sync", listOf("off", "dma", "serial"), now.sync))
                .put("bar", pick("bar", DeviceEmulatorSettings.BARS, now.bar))
                .put("audioRoute", if (d.opt("audioRoute") is Number) d.getInt("audioRoute").coerceIn(0, 7) else now.audioRoute)
                .put("com1", port("com1", now.com1)).put("com2", port("com2", now.com2)).put("com3", port("com3", now.com3))
                .put("infrared", port("infrared", now.infrared)).put("cellular", port("cellular", now.cellular))))
        }
        return applied.forDevice(device)
    }

    // The controller map text the entry has, checked against the device; null when it has none of the app's own.
    fun controllerMapOf(entry: JSONObject, device: Device): String? {
        val text = entry.optJSONObject("android")?.optString("controllerMap")?.takeIf { it.isNotEmpty() } ?: return null
        return ControllerMap.decode(text, device).encode()
    }

    private val labels = mapOf(
        "smoothing" to "Smooth screen", "sound" to "Sound", "fastAudio" to "Low-latency audio", "microphone" to "Microphone",
        "showKeyboard" to "Show keyboard", "screenOnly" to "Screen only", "touchControls" to "Touch controls", "jogControls" to "Jog controls",
        "jogControlsLandscape" to "Jog controls in landscape", "engine" to "Engine", "speed" to "Speed", "contrast" to "Contrast",
        "barShown" to "Bar", "showMips" to "CPU speed readout", "rumble" to "Rumble", "directStick" to "Direct stick", "hostGpu3d" to "Host GPU 3D", "webPages" to "Web pages", "webBlockLocal" to "Block local sites",
        "network" to "Network", "nokiaTestPhone" to "Phone peer", "wifiSecurity" to "Wi-Fi security", "headphonesIn" to "Headphones", "batteryMode" to "Battery", "batteryLevel" to "Battery level", "batteryCharging" to "Charging",
        "infrared" to "Infrared", "serial" to "Serial port", "bluetooth" to "Bluetooth", "usbPort" to "USB port",
        "wifiModule" to "Wi-Fi module", "psionModel" to "Model", "gamepad" to "Game controller", "controllerMap" to "Controls",
        "size" to "Screen size", "barMode" to "Top bar", "resume" to "Resume last machine on startup",
        "autosaveMinutes" to "Autosave (minutes)",
        "allowUnsupportedRoms" to "Allow unsupported ROMs", "debugger" to "Debugger", "debuggerPort" to "Debugger port",
        "debuggerNetwork" to "Debugger on the network", "orientation" to "Orientation", "immersive" to "Hide system bars",
        "recordKey" to "Record key",
        "deviceEmulator" to "Device Emulator", "com1" to "COM1", "com2" to "COM2", "com3" to "COM3",
    )

    // Any key without a label as words: "audioRoute" is "Audio route".
    private fun label(key: String): String = labels[key] ?: key.fold("") { words, ch ->
        if (ch.isUpperCase() && words.isNotEmpty()) "$words ${ch.lowercaseChar()}" else if (words.isEmpty()) ch.uppercaseChar().toString() else words + ch
    }

    private fun valueText(value: Any?): String = when (value) {
        null -> "not set"
        is Boolean -> if (value) "on" else "off"
        is JSONObject -> value.toString()
        else -> value.toString()
    }

    // "Label: old to new" for each key that differs between two objects; nested objects (Device Emulator) by their own keys.
    fun changes(before: JSONObject, after: JSONObject, prefix: String = ""): List<String> {
        val keys = (before.keys().asSequence() + after.keys().asSequence()).toSortedSet()
        val lines = mutableListOf<String>()
        for (key in keys) {
            val was = before.opt(key)
            val now = after.opt(key)
            if (was?.toString() == now?.toString()) continue
            if (was is JSONObject || now is JSONObject) {
                lines += changes(was as? JSONObject ?: JSONObject(), now as? JSONObject ?: JSONObject(), prefix + label(key) + " ")
                continue
            }
            // An object missing on one side is all defaults.
            val present = was ?: now
            if (prefix.isNotEmpty() && (was == null || now == null) && (present == "off" || present == "phone" || present == "" || present == 0)) continue
            lines += "$prefix${label(key)}: ${valueText(was)} to ${valueText(now)}"
        }
        return lines
    }

    // The map is left out; the caller says whether the controls changed.
    fun machineChanges(before: MachineSettings, after: MachineSettings): List<String> =
        changes(sharedMachine(before), sharedMachine(after)) + changes(androidExtras(before, null), androidExtras(after, null))

    fun appChanges(before: Settings, file: JSONObject): List<String> {
        val a = appObject(before)
        val b = appObject(applyApp(before, file))
        val mineBefore = a.remove("android") as JSONObject
        val mineAfter = b.remove("android") as JSONObject
        return changes(a, b) + changes(mineBefore, mineAfter)
    }
}
