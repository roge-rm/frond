package com.rm.frond

// The bottom sheets over the running Palm: which ones a device gets and the rows in them, apart from the drawing in
// ui/RunningSheets.kt. A 68k device or a Psion lists only the hardware it has; the others grey out what isn't done yet.
object RunningSheets {
    enum class Sheet { APPLICATIONS, CARD, DISPLAY, CONNECTIONS, CONTROLS }

    // The sheets with a button on the bar, in order.
    fun barSheets(device: Device): List<Sheet> =
        if (device.sibo || device.epoc && !device.serialPort) listOf(Sheet.CARD) else listOf(Sheet.APPLICATIONS, Sheet.CARD)

    // Storage's Internal group: Files… on these devices, and Back up… and Restore… on a Palm (desktop RunningRules.h
    // internalFiles and palmBackups; palm-panels.tsv in the tests keeps them the same).
    fun internalFiles(device: Device) = !device.sibo && !device.zaurus && !device.epoc && !device.hp360lx && !device.ipaq210 && !device.rx5915
    fun palmBackups(device: Device) = device.palmGuestServices && internalFiles(device)
    enum class InternalRow { FILES, BACK_UP, RESTORE }

    // The Internal group's rows, shown below every other Storage row (Back up and Restore wait for the database list).
    fun internalRows(device: Device): List<InternalRow> = when {
        palmBackups(device) -> listOf(InternalRow.FILES, InternalRow.BACK_UP, InternalRow.RESTORE)
        internalFiles(device) -> listOf(InternalRow.FILES)
        else -> emptyList()
    }
    // A Palm's Applications sheet lists, installs and launches through guest calls.
    fun palmApplications(device: Device) = device.palmGuestServices && Sheet.APPLICATIONS in barSheets(device)

    // The sheet a menu row opens, if any.
    fun menuSheet(id: RunningMenu.Id): Sheet? = when (id) {
        RunningMenu.Id.DISPLAY -> Sheet.DISPLAY
        RunningMenu.Id.CONNECTIONS, RunningMenu.Id.PHONE -> Sheet.CONNECTIONS
        else -> null
    }

    fun title(sheet: Sheet, device: Device) = when (sheet) {
        Sheet.APPLICATIONS -> "Applications"
        Sheet.CARD -> "Storage"
        Sheet.DISPLAY -> "Settings"
        Sheet.CONNECTIONS -> "Connections"
        Sheet.CONTROLS -> "Controls"
    }

    // Controller keys can be set from the Display sheet on every device that has Palm buttons to set, as in Settings.
    fun controlsShown(device: Device) = PalmButton.listed(device).isNotEmpty()

    // ---- Applications ----

    enum class AppAction { LAUNCH, EXPORT, DELETE }

    val appActions = listOf(AppAction.LAUNCH, AppAction.EXPORT, AppAction.DELETE)

    // A Palm database name the core takes: not blank, 31 bytes at most.
    fun validDatabaseName(name: String) = name.isNotBlank() && name.trim().toByteArray(Charsets.ISO_8859_1).size <= 31

    // The databases the by-name dialog lists, filtered by what is typed.
    fun matching(all: List<PalmDatabases.Info>, typed: String) = all.filter { it.name.contains(typed.trim(), ignoreCase = true) }

    fun applications(all: List<PalmDatabases.Info>) = all.filter { it.application }

    // ---- Card ----

    enum class CardIcon { IN, OUT, EJECTED, NONE }

    // In the Palm, ejected for the file view, out (the slot is empty and its linked card waits in Cards), or none.
    fun cardIcon(state: SdCard.State, linkedOut: Boolean) = when (state) {
        SdCard.State.INSERTED, SdCard.State.PALM_WIFI -> CardIcon.IN
        SdCard.State.EJECTED -> CardIcon.EJECTED
        SdCard.State.NONE -> if (linkedOut) CardIcon.OUT else CardIcon.NONE
        SdCard.State.UNKNOWN -> CardIcon.NONE
    }

    enum class CardRow { SLOT, LINKED, INSERT_LINKED, FILES, EJECT, INSERT, EXPORT_IMAGE, CREATE_CF, IMPORT_CF_IMAGE, CREATE_PC_CARD, IMPORT_PC_CARD, TRY_AGAIN, WRITE_PROTECT, INSERT_PALM_WIFI, EJECT_PALM_WIFI, UNLINK, INSERT_CARD, IMPORT_IMAGE }

    // linked: the empty slot has a linked card; linkedFree: that card can go in now.
    // `n` is the slot: 1 for the second SD slot. `oldPlace`: a frond-68k card not in Cards yet,
    // which doesn't open in Files. `unlinkable`: the slot is linked to a card, in or out.
    fun cardRows(device: Device, state: SdCard.State, linked: Boolean, linkedFree: Boolean, n: Int = 0, oldPlace: Boolean = false, unlinkable: Boolean = false): List<CardRow> {
        val cf = device.separateCompactFlash && n == 1
        if (!cf && (!device.cardSupported || !Cards.hasSlot(device, n))) return emptyList()
        if (state == SdCard.State.PALM_WIFI) return listOf(CardRow.SLOT, CardRow.EJECT_PALM_WIFI)
        val rows = mutableListOf(CardRow.SLOT)
        if (state == SdCard.State.NONE && linked) {
            rows += CardRow.LINKED
            if (linkedFree) rows += CardRow.INSERT_LINKED
        }
        // An empty slot says how to fill it: choose or make a card, or bring in an image.
        // The Series 7's PC Card slot has its own New card and Import image rows below.
        val pcCard = n == 0 && device.psionSeries7Family
        if (state == SdCard.State.NONE && !cf && !pcCard && !oldPlace) rows += listOf(CardRow.INSERT_CARD, CardRow.IMPORT_IMAGE)
        when (state) {
            SdCard.State.INSERTED -> rows += listOf(CardRow.FILES, CardRow.EJECT)
            SdCard.State.EJECTED -> {
                rows += CardRow.INSERT
                rows += CardRow.FILES
                rows += CardRow.EXPORT_IMAGE
            }
            SdCard.State.NONE, SdCard.State.PALM_WIFI -> Unit
            SdCard.State.UNKNOWN -> rows += CardRow.TRY_AGAIN
        }
        if (oldPlace || device.zaurus && state == SdCard.State.INSERTED) rows -= CardRow.FILES
        if (state == SdCard.State.NONE || state == SdCard.State.EJECTED) {
            if (cf) rows += listOf(CardRow.CREATE_CF, CardRow.IMPORT_CF_IMAGE)
            if (pcCard) rows += listOf(CardRow.CREATE_PC_CARD, CardRow.IMPORT_PC_CARD)
        }
        if (unlinkable && !oldPlace && state != SdCard.State.UNKNOWN) rows += CardRow.UNLINK
        // frond-68k's stick takes its protection from Cards when it goes in.
        if ((cf || (device.memoryStick && !device.runs68k && n == 0) || device.sdWriteProtection) &&
            state != SdCard.State.NONE && state != SdCard.State.UNKNOWN) rows += CardRow.WRITE_PROTECT
        if (n == 0 && device.palmWifiCard && (state == SdCard.State.NONE || state == SdCard.State.EJECTED))
            rows += CardRow.INSERT_PALM_WIFI
        return rows
    }

    fun cfModemSlot(device: Device): Int =
        if (device.runs68k && device.runs(Device.COMPACT_FLASH_MODEM)) device.storageSlots.indexOfFirst { it.kind == "pc-card" } else -1

    // A saved modem can occupy the slot until the first read after eject.
    fun takeStartPutIn(device: Device, n: Int, state: SdCard.State, done: BooleanArray, modemOff: () -> Boolean): Boolean {
        if (done[n] || state == SdCard.State.UNKNOWN) return false
        val empty = state == SdCard.State.NONE
        if (empty && n == cfModemSlot(device) && !modemOff()) return false
        done[n] = true
        return empty && (n != 0 || device.runs68k)
    }

    fun canInsertCfModem(state: SdCard.State, modem: String?) =
        modem == "off" && state == SdCard.State.NONE

    // The card row opens the picker when the card state is known and nothing is running.
    fun slotUsable(state: SdCard.State, busy: Boolean, pending: Boolean) = state != SdCard.State.UNKNOWN && state != SdCard.State.PALM_WIFI && !busy && !pending

    // ---- Display and audio ----

    enum class DisplayRow { SIZE, SMOOTH, CONTRAST, SCREEN_ONLY, SHOW_KEYBOARD, JOG, SPEED, CAMERA, PSION_CASE, SWIVEL }
    enum class AudioRow { SOUND, HEADPHONES, MICROPHONE, AUDIO_PREVIEW, RUMBLE, RECORD_KEY }

    // The groups of the settings sheet, in the desktop's order. Game controller is where the controller keys are set.
    enum class Group(val label: String) { DISPLAY("Display"), AUDIO("Audio"), GAME_CONTROLLER("Game controller"), BATTERY("Battery"), SPEED("Speed") }

    fun groups(device: Device): List<Group> {
        val groups = mutableListOf(Group.DISPLAY, Group.AUDIO)
        if (controlsShown(device)) groups += Group.GAME_CONTROLLER
        groups += Group.BATTERY
        if (DisplayRow.SPEED in displayRows(device)) groups += Group.SPEED
        return groups
    }

    // Speed has its own group, so the Display group lists the rest.
    fun displayRows(device: Device): List<DisplayRow> {
        val rows = mutableListOf(DisplayRow.SIZE, DisplayRow.SMOOTH)
        if (device.lcdContrast) rows += DisplayRow.CONTRAST
        rows += DisplayRow.SCREEN_ONLY
        if (device.keyboardChoice) rows += DisplayRow.SHOW_KEYBOARD
        if (device.jogControls) rows += DisplayRow.JOG
        rows += DisplayRow.SPEED
        // A Springboard machine shows the row while an Eyemodule2 is fitted.
        if (device.id == "sony-clie-nr70" || device.id == "sony-clie-nr70v" || device.clieNx) rows += DisplayRow.SWIVEL
        if (device.camera || device.springboard || (device.clieHhe && device.has(Device.CAMERA))) rows += DisplayRow.CAMERA
        if (device.epoc && !device.geofox && !device.netPad) rows += DisplayRow.PSION_CASE
        return rows
    }

    fun audioRows(device: Device): List<AudioRow> {
        val rows = mutableListOf(AudioRow.SOUND)
        if (device.headphonesSupported) rows += AudioRow.HEADPHONES
        if (device.has(Device.MICROPHONE)) rows += AudioRow.MICROPHONE
        if (MachineRows.of(device).audioPreview) rows += AudioRow.AUDIO_PREVIEW
        if (device.vibrateOutput) rows += AudioRow.RUMBLE
        if (device.voiceKey) rows += AudioRow.RECORD_KEY
        return rows
    }

    // ---- Connections ----

    // The serial port's printer readouts from the core's status state, worded as on the desktop.
    fun serialPrinterText(state: String) = "Printer: " + if (state == "receiving") "receiving" else "ready"
    fun pcPrinterText(state: String) = "Printer via PC: " + when (state) {
        "ready", "receiving" -> state
        else -> "waiting for Remote link"
    }

    enum class ConnRow { BEAM, BLUETOOTH, SERIAL, USB, ZAURUS_USB, USB_HOST, USB_RETRY, USB_PORT, WIFI_MODULE, DEBUGGER, CRADLE, HOTSYNC }

    enum class ZaurusUsbMode(val arg: String, val label: String) {
        OFF("off", "Off"),
        PC_LINK("pc-link", "PC Link cable"),
        DRIVE_PROBE("storage-probe", "Read first sector");

        companion object {
            fun fromState(state: String): ZaurusUsbMode? = entries.firstOrNull { it.arg == state.substringBefore(' ') }

            fun portFree(cable: ZaurusUsbMode?, driveAttached: Boolean?) = cable == OFF && driveAttached == false

            fun choices(storageProbe: Boolean = true) =
                entries.filter { storageProbe || it != DRIVE_PROBE }.map { it.arg to it.label }
        }
    }

    fun connectionRows(
        device: Device, usb: NetRelay.Phase, debuggerShown: Boolean,
    ): List<ConnRow> {
        val rows = mutableListOf<ConnRow>()
        if (device.has(Device.INFRARED)) rows += ConnRow.BEAM
        if (device.has(Device.BLUETOOTH)) rows += ConnRow.BLUETOOTH
        if (device.has(Device.SERIAL)) rows += ConnRow.SERIAL
        if (device.zaurusPcLink) rows += ConnRow.ZAURUS_USB
        else if (device.has(Device.USB)) rows += ConnRow.USB
        if (device.has(Device.USB_HOST) && !device.zaurusTosa) rows += ConnRow.USB_HOST
        if (device.runs(Device.USB) && (!device.usbNetwork || device.ipaq210) && !device.zaurusPcLink &&
            usb == NetRelay.Phase.DISCONNECTED) rows += ConnRow.USB_RETRY
        if (PrintJob.rowShown(device)) rows += ConnRow.USB_PORT
        if (device.builtInWifi) rows += ConnRow.WIFI_MODULE
        if (debuggerShown) rows += ConnRow.DEBUGGER
        if (device.zodiac) rows += ConnRow.CRADLE
        if (device.hotSyncButton) rows += ConnRow.HOTSYNC
        return rows
    }

    // The folder a Psion backup goes into: the machine's name and the time as yyyyMMdd-HHmmss.
    fun psionBackupName(machine: String, stamp: String) =
        "${machine.replace(Regex("[\\\\/:*?\"<>|]"), "_").trim().ifEmpty { "Psion" }} backup $stamp"

    // Beaming needs the infrared port and the keyboard off it.
    fun beamUsable(device: Device, keyboard: Boolean?) =
        Peripherals.port(device, Device.INFRARED, device.infraredKeyboard && keyboard != false) != null
}
