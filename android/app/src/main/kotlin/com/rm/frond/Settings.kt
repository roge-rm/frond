package com.rm.frond

import android.content.Context
import android.content.Intent
import android.content.SharedPreferences
import java.io.File
import androidx.compose.runtime.mutableStateOf
import android.content.pm.ActivityInfo

// The screen's density to the nearest whole step, at least 1.
fun wholeDensity(density: Float): Int = Math.round(density).coerceAtLeast(1)

// The running core's last window-scale event: what a fixed size was brought down to, or 0.
val shownWindowScale = mutableStateOf(0f)

// How the device fills the phone screen. The core's --window-fit value is arg(); a fixed size is drawn at
// that many pixels per device pixel (twice that on a 160-pixel screen, as on the desktop), centred, and
// the core brings it down to Fit when it doesn't fit the view.
enum class ScreenSize(val label: String, private val mode: String, private val scale: Double = 0.0) {
    FIT("Fit", "fit"),
    WHOLE("Whole steps", "whole"),
    X1("1×", "fixed", 1.0),
    X1_5("1.5×", "fixed", 1.5),
    X2("2×", "fixed", 2.0),
    X3("3×", "fixed", 3.0),
    FILL("Fill", "fill");

    // density is the screen's whole-step density (see wholeDensity), so 1× is one dp per device pixel as the desktop's 1× is one logical pixel.
    fun arg(lowRes: Boolean = false, density: Int = 1): String =
        if (mode == "fixed") "fixed:${(scale * density * (if (lowRes) 2 else 1)).toString().removeSuffix(".0")}" else mode

    // The note under a fixed size the core had to bring down to fit the view, or null. shown is its window-scale event.
    fun clampedNote(shown: Float, lowRes: Boolean = false, density: Int = 1): String? {
        if (mode != "fixed" || shown <= 0f) return null
        val times = Math.round(shown / (density * (if (lowRes) 2 else 1)) * 100) / 100.0
        return if (times < scale) "Shown at ${times.toString().removeSuffix(".0")}× to fit" else null
    }
}

// PROGRAM follows the Zodiac's display orientation, the Zaurus's swivel switch or a folding machine's lid. On other devices it follows the phone.
enum class Orientation(val label: String, val request: Int) {
    PROGRAM("Follow the program", ActivityInfo.SCREEN_ORIENTATION_FULL_USER),
    PHONE("Follow the phone", ActivityInfo.SCREEN_ORIENTATION_FULL_USER),
    PORTRAIT("Portrait", ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT),
    LANDSCAPE("Landscape", ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);

    companion object {
        // The request for the guest OS's orientation (SysGetOrientation's numbers, from the core), or null
        // when unknown. The core already turns the view upright for the reverse ones, so only the shape
        // matters here, and either way up of it is fine.
        fun programRequest(guest: Int): Int? = when (guest) {
            1, 3 -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
            2, 4 -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
            else -> null
        }
    }
}

enum class Autosave(val minutes: Int, val label: String) {
    OFF(0, "Off"), ONE(1, "Every minute"), FIVE(5, "Every 5 minutes"),
    TEN(10, "Every 10 minutes"), THIRTY(30, "Every 30 minutes");

    companion object {
        fun from(value: Any?, fallback: Autosave = OFF): Autosave =
            entries.firstOrNull { it.minutes.toDouble() == (value as? Number)?.toDouble() } ?: fallback
    }
}

data class Settings(
    val size: ScreenSize = ScreenSize.FIT,
    val smoothing: Boolean = false,
    val orientation: Orientation = Orientation.PROGRAM,
    val sound: Boolean = true,
    // Hides the status and navigation bars while a machine runs.
    val immersive: Boolean = true,
    // When the on-screen controls show: a machine can override it.
    val touchControls: TouchControls = TouchControls.CONTROLLER,
    // The core's gdb server, relayed by DebugLink on debuggerPort. The Palm waits for gdb before it runs.
    val debugger: Boolean = false,
    val debuggerPort: Int = DebugLink.DEFAULT_PORT,
    val debuggerNetwork: Boolean = false,
    val linkNetwork: Boolean = false,
    // Opening the app starts the machine used last.
    val resume: Boolean = false,
    // A ROM the detection doesn't recognize can be added once a device is chosen (Firmware.Unsupported).
    val allowUnsupportedRoms: Boolean = false,
    val palmClipboard: Boolean = false,
    val txClipboard: Boolean = false,
    val h4350Clipboard: Boolean = false,
    val aximX51vClipboard: Boolean = false,
    val ipaq210Clipboard: Boolean = false,
    val autosave: Autosave = Autosave.OFF,
) {
    fun clipboardArgument(device: Device): String? = when {
        device.h4350 && h4350Clipboard -> "--ce-clipboard"
        device.aximX51v && aximX51vClipboard -> "--ce-clipboard"
        device.ipaq210 && ipaq210Clipboard -> "--ce-clipboard"
        device.runs68k && palmClipboard -> "--clipboard"
        device.id == "palm-tx" && txClipboard -> "--clipboard"
        else -> null
    }

    // HomeActivity passes these to FrondActivity, which runs in its own process.
    fun putInto(intent: Intent): Intent = intent
        .putExtra(EXTRA_SIZE, size.name)
        .putExtra(AUTOSAVE, autosave.minutes)
        .putExtra(EXTRA_SMOOTHING, smoothing)
        .putExtra(EXTRA_ORIENTATION, orientation.name)
        .putExtra(EXTRA_SOUND, sound)
        .putExtra(EXTRA_IMMERSIVE, immersive)
        .putExtra(EXTRA_TOUCH, touchControls.name)
        .putExtra(EXTRA_DEBUGGER, debugger)
        .putExtra(EXTRA_DEBUGGER_PORT, debuggerPort)
        .putExtra(EXTRA_DEBUGGER_NETWORK, debuggerNetwork)

    companion object {
        private const val FILE = "settings"
        private const val EXTRA_SIZE = "size"
        private const val EXTRA_SMOOTHING = "smoothing"
        private const val EXTRA_ORIENTATION = "orientation"
        private const val EXTRA_SOUND = "sound"
        private const val EXTRA_IMMERSIVE = "immersive"
        private const val EXTRA_TOUCH = "touchControls"
        private const val LEGACY_HIDE_TOUCH = "hideTouchWithController"
        private const val EXTRA_FAST_AUDIO = "fastAudio"
        private const val FAST_AUDIO_PREFIX = "fastAudio."
        private const val FAST_AUDIO_MIGRATED = "fastAudioPerDevice"
        private const val EXTRA_DEBUGGER = "debugger"
        private const val EXTRA_DEBUGGER_PORT = "debuggerPort"
        private const val EXTRA_DEBUGGER_NETWORK = "debuggerNetwork"
        private const val LINK_NETWORK = "linkNetwork"
        private const val RESUME = "resume"
        private const val AUTOSAVE = "autosaveMinutes"
        private const val ALLOW_UNSUPPORTED_ROMS = "allowUnsupportedRoms"
        private const val PALM_CLIPBOARD = "palmClipboard"
        private const val TX_CLIPBOARD = "txClipboard"
        private const val H4350_CLIPBOARD = "h4350Clipboard"
        private const val AXIM_X51V_CLIPBOARD = "aximX51vClipboard"
        private const val IPAQ210_CLIPBOARD = "ipaq210Clipboard"

        // Reads the file again when the other process wrote it: Home and the emulator run in their own
        // processes and both change Sound.
        @Suppress("DEPRECATION")
        fun load(context: Context): Settings {
            val p = context.getSharedPreferences(FILE, Context.MODE_MULTI_PROCESS)
            return Settings(
                size = enumOr(p.getString(EXTRA_SIZE, null), ScreenSize.FIT),
                smoothing = p.getBoolean(EXTRA_SMOOTHING, false),
                orientation = enumOr(p.getString(EXTRA_ORIENTATION, null), Orientation.PROGRAM),
                sound = p.getBoolean(EXTRA_SOUND, true),
                immersive = p.getBoolean(EXTRA_IMMERSIVE, true),
                touchControls = enumOr(p.getString(EXTRA_TOUCH, null), TouchControls.CONTROLLER),
                debugger = p.getBoolean(EXTRA_DEBUGGER, false),
                debuggerPort = NetRelay.port(p.getInt(EXTRA_DEBUGGER_PORT, DebugLink.DEFAULT_PORT).toString()) ?: DebugLink.DEFAULT_PORT,
                debuggerNetwork = p.getBoolean(EXTRA_DEBUGGER_NETWORK, false),
                linkNetwork = linkNetwork(p, context.filesDir),
                resume = p.getBoolean(RESUME, false),
                autosave = Autosave.from(p.getInt(AUTOSAVE, 0)),
                allowUnsupportedRoms = p.getBoolean(ALLOW_UNSUPPORTED_ROMS, false),
                palmClipboard = p.getBoolean(PALM_CLIPBOARD, false),
                txClipboard = p.getBoolean(TX_CLIPBOARD, false),
                h4350Clipboard = p.getBoolean(H4350_CLIPBOARD, false),
                aximX51vClipboard = p.getBoolean(AXIM_X51V_CLIPBOARD, false),
                ipaq210Clipboard = p.getBoolean(IPAQ210_CLIPBOARD, false),
            )
        }

        // Before this setting existed the link service took network peers, so an install that has paired links
        // keeps that until the switch is turned off. Anyone else starts with it off.
        private fun linkNetwork(p: SharedPreferences, filesDir: File): Boolean {
            if (p.contains(LINK_NETWORK)) return p.getBoolean(LINK_NETWORK, false)
            val value = legacyLinkNetwork(filesDir)
            p.edit().putBoolean(LINK_NETWORK, value).apply()
            return value
        }

        internal fun legacyLinkNetwork(filesDir: File) = LinkStore.readPeers(LinkStore.folder(filesDir)).any { it.paired }

        // Low-latency audio per device. Read at each start: the core takes it as a start-up argument.
        @Suppress("DEPRECATION")
        fun fastAudio(context: Context, device: Device): Boolean {
            val p = context.getSharedPreferences(FILE, Context.MODE_MULTI_PROCESS)
            return device.fastAudio && p.getBoolean(FAST_AUDIO_PREFIX + device.id, false)
        }

        fun legacyMachine(context: Context, device: Device?): MachineSettings {
            migrateFastAudio(context)
            val saved = load(context)
            return MachineSettings(size = saved.size, smoothing = saved.smoothing, sound = saved.sound,
                fastAudio = device?.let { fastAudio(context, it) } ?: false, jogControls = JogControls.SCREEN)
        }

        // Once: a global switch left on turns on every device that can use it, and the old key goes.
        fun migrateFastAudio(context: Context) {
            val p = context.getSharedPreferences(FILE, Context.MODE_PRIVATE)
            if (p.getBoolean(FAST_AUDIO_MIGRATED, false)) return
            val edit = p.edit().putBoolean(FAST_AUDIO_MIGRATED, true).remove(EXTRA_FAST_AUDIO)
            if (p.getBoolean(EXTRA_FAST_AUDIO, false)) Device.entries.filter { it.fastAudio }.forEach { edit.putBoolean(FAST_AUDIO_PREFIX + it.id, true) }
            edit.apply()
        }

        fun save(context: Context, settings: Settings) {
            context.getSharedPreferences(FILE, Context.MODE_PRIVATE).edit()
                .putString(EXTRA_ORIENTATION, settings.orientation.name)
                .putBoolean(EXTRA_IMMERSIVE, settings.immersive)
                .putString(EXTRA_TOUCH, settings.touchControls.name)
                .remove(LEGACY_HIDE_TOUCH)
                .putBoolean(EXTRA_DEBUGGER, settings.debugger)
                .putInt(EXTRA_DEBUGGER_PORT, settings.debuggerPort)
                .putBoolean(EXTRA_DEBUGGER_NETWORK, settings.debuggerNetwork)
                .putBoolean(LINK_NETWORK, settings.linkNetwork)
                .putBoolean(RESUME, settings.resume)
                .putInt(AUTOSAVE, settings.autosave.minutes)
                .putBoolean(ALLOW_UNSUPPORTED_ROMS, settings.allowUnsupportedRoms)
                .putBoolean(PALM_CLIPBOARD, settings.palmClipboard)
                .putBoolean(TX_CLIPBOARD, settings.txClipboard)
                .putBoolean(H4350_CLIPBOARD, settings.h4350Clipboard)
                .putBoolean(AXIM_X51V_CLIPBOARD, settings.aximX51vClipboard)
                .putBoolean(IPAQ210_CLIPBOARD, settings.ipaq210Clipboard)
                .apply()
        }

        // Settings from FrondActivity's intent, else the saved ones.
        fun from(context: Context, intent: Intent?): Settings {
            val saved = load(context)
            val extras = intent?.extras ?: return saved
            return Settings(
                size = enumOr(extras.getString(EXTRA_SIZE), saved.size),
                smoothing = extras.getBoolean(EXTRA_SMOOTHING, saved.smoothing),
                orientation = enumOr(extras.getString(EXTRA_ORIENTATION), saved.orientation),
                sound = extras.getBoolean(EXTRA_SOUND, saved.sound),
                immersive = extras.getBoolean(EXTRA_IMMERSIVE, saved.immersive),
                touchControls = enumOr(extras.getString(EXTRA_TOUCH), saved.touchControls),
                debugger = extras.getBoolean(EXTRA_DEBUGGER, saved.debugger),
                debuggerPort = extras.getInt(EXTRA_DEBUGGER_PORT, saved.debuggerPort),
                debuggerNetwork = extras.getBoolean(EXTRA_DEBUGGER_NETWORK, saved.debuggerNetwork),
                linkNetwork = saved.linkNetwork,
                resume = saved.resume,
                autosave = Autosave.from(extras.getInt(AUTOSAVE, saved.autosave.minutes)),
                allowUnsupportedRoms = saved.allowUnsupportedRoms,
                palmClipboard = saved.palmClipboard,
                txClipboard = saved.txClipboard,
                h4350Clipboard = saved.h4350Clipboard,
                aximX51vClipboard = saved.aximX51vClipboard,
                ipaq210Clipboard = saved.ipaq210Clipboard,
            )
        }

        private inline fun <reified T : Enum<T>> enumOr(name: String?, fallback: T): T =
            enumValues<T>().firstOrNull { it.name == name } ?: fallback
    }
}
