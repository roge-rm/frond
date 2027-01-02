package com.rm.frond

import com.rm.frond.RunningSheets.ZaurusUsbMode

// The rows of the running bar's menu for a device, and their states. Hardware the device doesn't have isn't listed;
// a row that can't be used says why in its note.
object RunningMenu {
    enum class Id { HOLD, ROTATE_BUTTON, KEYBOARD, GAMEPAD, MICROPHONE, NETWORK, WIFI_SECURITY, PHONE, SYNC_MANAGER, DISPLAY, CONNECTIONS, PC_LINK, SCREENSHOT, TOUCH_CONTROLS, HIDE_BAR, SAVE_COPY, LOG, RESET, UPDATE_MODE, HARD_RESET }

    // value is the state shown at the row's end; group sets where the dividers go.
    data class Row(
        val id: Id,
        val label: String,
        val value: String? = null,
        val enabled: Boolean = true,
        val destructive: Boolean = false,
        val group: Int = 0,
        // Why a greyed row can't be used, when it isn't a passing state.
        val note: String? = null,
    )

    // What the core and the model have said so far; null is "not known yet".
    data class State(
        val hold: Boolean? = null,
        val keyboard: Boolean? = null,
        val phonePowered: Boolean? = null,
        val beamOff: Boolean = true,
        val microphone: String = "off",
        val network: NetworkMode? = null,
        val busy: Boolean = false,
        // The CLIE game controller: "attached", "detached", "busy" (the connector is in use) or null until the core says.
        val gamepad: String? = null,
        val zaurusUsbCable: ZaurusUsbMode? = null,
        val zaurusUsbDriveAttached: Boolean? = null,
        // The Zaurus NAND has Sharp's update mode; null until the core says.
        val zaurusUpdateMode: Boolean? = null,
        val touchHidden: Boolean = false,
        val serial: String = InfraredChoice.OFF,
    )

    fun rows(device: Device, s: State): List<Row> {
        fun onOff(on: Boolean?) = when (on) { true -> "On"; false -> "Off"; null -> null }
        val rows = mutableListOf<Row>()
        if (device.holdPresent) rows += Row(Id.HOLD, if (device.silentSwitch) "Silent" else "Hold", onOff(s.hold),
            enabled = device.holdSupported && s.hold != null && !s.busy, note = if (device.holdSupported) null else Device.HARDWARE_REASON)
        if (PalmButton.ROTATE in PalmButton.listed(device)) rows += Row(Id.ROTATE_BUTTON, "Press the rotate button")
        // The keyboard and beaming share the Palm's infrared port.
        if (device.has(Device.INFRARED_KEYBOARD)) rows += Row(Id.KEYBOARD, "Infrared keyboard", onOff(s.keyboard),
            enabled = device.infraredKeyboard && s.keyboard != null && s.beamOff,
            note = device.reasonFor(Device.INFRARED_KEYBOARD) ?: if (s.beamOff) null else BEAMING_ON)
        if (device.clieGamepad) rows += gamepadRow(s)
        if (device.has(Device.MICROPHONE)) rows += Row(Id.MICROPHONE, "Microphone", microphoneValue(s.microphone),
            enabled = device.microphone, note = device.reasonFor(Device.MICROPHONE))
        // The Tungsten W connects through its stock Network Preferences.
        if (device.id != "palm-tungsten-w" && !device.nokiaS80 && device.has(Device.NETWORK)) rows += Row(Id.NETWORK, "Network", s.network?.label,
            enabled = device.networkSupported && s.network != null, note = device.reasonFor(Device.NETWORK))
        if (device.separateWifiSecurity) rows += Row(Id.WIFI_SECURITY, "Wi-Fi security", enabled = !s.busy)
        if (SyncProtocol.forDevice(device) != null) rows += Row(Id.SYNC_MANAGER, "Sync Manager…", group = 1)
        rows += Row(Id.DISPLAY, "Settings…", group = 1)
        if (device.phoneRadio) rows += Row(Id.PHONE, "Phone…", onOff(s.phonePowered), enabled = !s.busy, group = 1)
        rows += Row(Id.CONNECTIONS, "Connections…", group = 1)
        DirectFileLink.forDevice(device)?.let { link ->
            val free = link.available(s.serial)
            rows += Row(Id.PC_LINK, "Files…", enabled = !s.busy && free, group = 1,
                note = if (free) null else "Serial port in use")
        }
        if (device.zaurusPcLink) {
            val driveAttached = if (!device.zaurusUsbHost || device.zaurusTosa) false else s.zaurusUsbDriveAttached
            val portUse = when {
                driveAttached == true -> "USB flash drive inserted"
                s.zaurusUsbCable != null && s.zaurusUsbCable != ZaurusUsbMode.OFF -> "USB cable connected"
                else -> null
            }
            rows += Row(Id.PC_LINK, "PC Link…", portUse,
                enabled = !s.busy && ZaurusUsbMode.portFree(s.zaurusUsbCable, driveAttached), group = 1)
        }
        rows += Row(Id.SCREENSHOT, "Screenshot", group = 1)
        rows += Row(Id.TOUCH_CONTROLS, "Touch controls", if (s.touchHidden) "Hidden" else "Shown", group = 2)
        rows += Row(Id.HIDE_BAR, "Hide bar", group = 2)
        rows += Row(Id.SAVE_COPY, "Save a copy…", enabled = !device.internalDisk, group = 2, note = if (device.internalDisk) NOT_ON_DEVICE else null)
        rows += Row(Id.LOG, "Emulator log…", group = 2)
        rows += Row(Id.RESET, "Reset…", group = 3)
        if (device.zaurus && !device.zaurusTosa) rows += Row(Id.UPDATE_MODE, "Start in update mode…", enabled = !device.zaurusPoodle && s.zaurusUpdateMode == true && !s.busy, group = 3,
            note = if (device.zaurusPoodle || s.zaurusUpdateMode == false) NO_UPDATE_MODE else null)
        rows += Row(Id.HARD_RESET, "Hard reset…", enabled = device.hardResetWorks, destructive = true, group = 3,
            note = if (device.hardResetWorks) null else Device.HARDWARE_REASON)
        return rows
    }

    // Notes on greyed rows, worded as on the desktop (RunningRules.h).
    const val BEAMING_ON = "Infrared beaming is on"
    const val KEYBOARD_ON = "Infrared keyboard is attached"
    const val NOT_ON_DEVICE = Device.UNSUPPORTED_REASON
    const val NO_UPDATE_MODE = "This NAND has no update mode"

    private fun gamepadRow(s: State): Row = when (s.gamepad) {
        "busy" -> Row(Id.GAMEPAD, "Game controller (connector in use)", enabled = false)
        else -> Row(Id.GAMEPAD, "Game controller", when (s.gamepad) { "attached" -> "On"; "detached" -> "Off"; else -> null },
            enabled = s.gamepad != null && !s.busy)
    }

    // "off Permission denied" says why the microphone is off.
    fun microphoneValue(state: String) = when {
        state == "on" || state == "pending" -> "On"
        state.startsWith("off ") -> state.removePrefix("off ")
        else -> "Off"
    }

    // The file name of a screenshot, from the machine's name and the time as yyyyMMdd-HHmmss.
    fun screenshotName(machine: String, stamp: String): String {
        val safe = machine.replace(Regex("""[\\/:*?"<>|]|[.]{2,}"""), "_").trim().ifEmpty { "Palm" }
        return MachineControl.screenshotName(safe, stamp).orEmpty()
    }

    // The core's gamepad-state reply as a menu state: "attached", "detached", "busy", or null when the device has no pad.
    fun gamepadState(reply: String): String? = when {
        reply.startsWith("attached") -> "attached"
        reply.startsWith("detached busy") -> "busy"
        reply.startsWith("detached") -> "detached"
        else -> null
    }
}
