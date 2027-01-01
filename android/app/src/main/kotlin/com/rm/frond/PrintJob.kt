package com.rm.frond

// The Dana's USB printer in the app: the core's status line, when a job counts as received, and the
// Generic (6.0) text renderer (the same rules as shared/print/PrintText.h).
object PrintJob {
    // What the core's usb-port-state says: "off", "printer STATUS" or "wifi powered|unpowered link=up|down ip=ADDRESS ...".
    data class Port(val valid: Boolean = false, val port: String = "", val powered: Boolean = false, val linkUp: Boolean = false, val ip: String = "")

    fun parsePort(message: String): Port {
        val words = message.trim().split(' ').filter { it.isNotEmpty() }
        val port = words.firstOrNull() ?: return Port()
        if (port != UsbPort.OFF && port != UsbPort.PRINTER && port != UsbPort.WIFI) return Port()
        if (port != UsbPort.WIFI) return Port(true, port)
        // The core says ip=none until the guest has sent from its address.
        val ip = words.firstOrNull { it.startsWith("ip=") }?.substring(3)?.takeIf { it != "none" } ?: ""
        return Port(true, port, words.getOrNull(1) == "powered", "link=up" in words, ip)
    }

    // The Wi-Fi adapter's readout in the Connections sheet.
    fun wifiReadout(state: Port): String? = when {
        !state.valid || state.port != UsbPort.WIFI -> null
        state.linkUp -> if (state.ip.isEmpty()) "Connected" else "Connected, ${state.ip}"
        state.powered -> "Not connected"
        else -> "Waiting for the Dana"
    }

    const val COLUMNS = 80
    const val LINES_PER_PAGE = 66
    const val NOT_TEXT = "Only the Generic printer profile can be shown as pages"
    const val NOT_WPRT_TEXT = "This Printer via PC job can be saved as raw data"

    // A job counts as received when bytes have come in and then stopped for this long.
    const val PAUSE_MS = 3000L

    // "[error text ]attached|off STATE bytes=N [receiving=R ]last=LAST idle=MS"; valid is false for anything else.
    // R, the bytes of a job still coming in, is only on the infrared printer's line.
    data class Status(
        val valid: Boolean = false, val attached: Boolean = false, val state: String = "", val last: String = "",
        val error: String = "", val bytes: Long = 0, val idleMs: Long = -1, val receiving: Long = 0,
    ) {
        val received get() = valid && Printing.ready(attached, bytes, idleMs)
    }

    private val pattern = Regex("""(attached|off) (\S+) bytes=(\d+)(?: receiving=(\d+))? last=(\S+) idle=(-?\d+)\s*$""")

    fun parseStatus(message: String): Status {
        val m = pattern.find(message) ?: return Status()
        val (attached, state, bytes, receiving, last, idle) = m.destructured
        return Status(true, attached == "attached", state, last, message.substring(0, m.range.first).trim(),
            bytes.toLongOrNull() ?: 0, idle.toLongOrNull() ?: -1, receiving.toLongOrNull() ?: 0)
    }

    // The Dana has a printer or a Wi-Fi adapter to plug into its USB port.
    fun rowShown(device: Device) = device.usbPrinter || device.usbWifi

    // The Dana Wireless's built-in module, from wifi-module-state: "off" while its radio is off, or the usb-port-state
    // fields without the leading word, "unpowered" while the Dana hasn't powered it.
    fun moduleReadout(state: String, radioOn: Boolean): String? = when {
        !radioOn -> "Off"
        state.trim() == "off" -> "Waiting for the Dana"
        else -> wifiReadout(parsePort("wifi $state"))
    }

    data class Clip(val left: Int, val top: Int, val right: Int, val bottom: Int)
    data class Run(val font: String, val text: String, val x: Int, val y: Int, val width: Int,
        val fontSize: Int, val alignment: Int, val rgb: Int, val flags: Int, val clip: Clip?)
    data class PositionedPage(val width: Int, val height: Int, val runs: List<Run>)
    class Pages(val renderable: Boolean, val reason: String, val pages: List<List<String>>,
        val positioned: List<PositionedPage> = emptyList())

    fun render(data: ByteArray, size: Int = data.size): Pages = Printing.preview(data, size)

    // The monospaced text size that fits 80 columns by 66 lines on a page of the given size in points,
    // for a font whose advance is `advance` and line spacing `spacing` times its size.
    fun fontSize(widthPt: Float, heightPt: Float, advance: Float = 0.6f, spacing: Float = 1.2f): Float =
        minOf(widthPt / (COLUMNS * advance), heightPt / (LINES_PER_PAGE * spacing))
}

// The Dana's one USB host port: nothing, the printer or the Wi-Fi adapter. Kept per machine and applied at every start.
object UsbPort {
    const val OFF = "off"
    const val PRINTER = "printer"
    const val WIFI = "wifi"

    fun label(port: String) = when (port) {
        PRINTER -> "Printer"
        WIFI -> "Wi-Fi adapter"
        else -> "Off"
    }

    // The choices a device offers, Off first.
    fun choices(device: Device): List<String> = buildList {
        add(OFF)
        if (Printing.command(device, Printing.Source.Usb) != null) add(PRINTER)
        if (device.usbWifi) add(WIFI)
    }

    // The core's command for the Dana Wireless's built-in Wi-Fi radio; null on a device without the module.
    fun moduleRequest(device: Device, on: Boolean): Pair<String, String>? =
        if (device.builtInWifi) "network-mode" to (if (on) "wireless" else "disabled") else null

    // A saved value; the older printer switch counts as Printer. Anything unknown is Off.
    fun normalise(port: String?, legacyPrinter: Boolean = false) =
        if (port == PRINTER || port == WIFI) port else if (port == null && legacyPrinter) PRINTER else OFF

    // The port a machine starts with: what it saved, if the device has it.
    fun forStart(device: Device, saved: String) = if (saved in choices(device)) saved else OFF

    // The core's command for a choice at start or on a change. Off is sent too, since a session brings the
    // device it was saved with. Null when the device has no USB host port.
    fun startRequest(device: Device, port: String): Pair<String, String>? = when {
        choices(device).size < 2 -> null
        port == PRINTER -> "printer" to "attach on"
        port == WIFI -> "usb-port" to "wifi"
        else -> "usb-port" to "off"
    }
}
