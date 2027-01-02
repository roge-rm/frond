package com.rm.frond

import com.rm.frond.RunningSheets.AppAction
import com.rm.frond.RunningSheets.AudioRow
import com.rm.frond.RunningSheets.CardIcon
import com.rm.frond.RunningSheets.CardRow
import com.rm.frond.RunningSheets.ConnRow
import com.rm.frond.RunningSheets.DisplayRow
import com.rm.frond.RunningSheets.InternalRow
import com.rm.frond.RunningSheets.Sheet
import com.rm.frond.RunningSheets.ZaurusUsbMode
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class RunningSheetsTest {
    private val off = NetRelay.Phase.OFF
    private val gone = NetRelay.Phase.DISCONNECTED

    // Storage is on every machine, with Internal even where there's no slot.
    @Test fun serialPrinterReadoutsMatchTheDesktop() {
        assertEquals("Printer: ready", RunningSheets.serialPrinterText(""))
        assertEquals("Printer: ready", RunningSheets.serialPrinterText("waiting"))
        assertEquals("Printer: receiving", RunningSheets.serialPrinterText("receiving"))
        assertEquals("Printer via PC: waiting for Remote link", RunningSheets.pcPrinterText(""))
        assertEquals("Printer via PC: waiting for Remote link", RunningSheets.pcPrinterText("waiting"))
        assertEquals("Printer via PC: ready", RunningSheets.pcPrinterText("ready"))
        assertEquals("Printer via PC: receiving", RunningSheets.pcPrinterText("receiving"))
    }

    @Test fun newtonLocalTalkUsesTheQualifiedSerialPort() {
        val omp = checkNotNull(Device.byId("newton-omp"))
        val mp130 = checkNotNull(Device.byId("newton-mp130"))
        val emate = checkNotNull(Device.byId("apple-emate300"))
        val mode = InfraredChoice.LOCAL_TALK
        assertEquals(mode, InfraredChoice.normaliseSerial(mode))
        val settings = MachineSettings(serial = mode)
        assertNull(omp.localTalkReason)
        assertEquals(mode, settings.forDevice(omp).serial)
        assertEquals("LocalTalk over UDP is unavailable on this Newton.", mp130.localTalkReason)
        assertEquals(InfraredChoice.OFF, settings.forDevice(mp130).serial)
        assertEquals(InfraredChoice.OFF, settings.forDevice(omp, emate).serial)
        for (device in listOf(omp, mp130, emate)) {
            val choices = InfraredChoice.serialChoices(mode, emptyList(), false,
                localTalk = device.has(Device.LOCAL_TALK))
            assertEquals(device.has(Device.LOCAL_TALK), choices.any { it == (mode to "LocalTalk over UDP") })
        }
    }

    @Test fun newtonPrinterIsOnlyEnabledOnEmate() {
        val emate = checkNotNull(Device.byId("apple-emate300"))
        val settings = MachineSettings(infrared = InfraredChoice.PRINTER)
        assertTrue(emate.infraredPrinter)
        assertEquals(InfraredChoice.PRINTER, settings.forDevice(emate).infrared)
        for (id in listOf("newton-omp", "newton-mp2000")) {
            val device = checkNotNull(Device.byId(id))
            assertFalse(device.infraredPrinter)
            assertEquals("Infrared printing is unavailable on this Newton.", device.infraredPrinterGreyed)
            assertEquals(InfraredChoice.OFF, settings.forDevice(device).infrared)
        }
    }

    @Test fun newtonPcCardChoicesFollowQualifiedSlots() {
        fun device(id: String) = checkNotNull(Device.byId(id))
        assertEquals(listOf(setOf("sram", "flash", "modem")), device("newton-omp").newtonCardSlots)
        assertEquals(listOf(setOf("sram")), device("newton-mp110").newtonCardSlots)
        assertEquals(listOf(setOf("sram", "flash")), device("newton-mp130").newtonCardSlots)
        assertEquals(listOf(setOf("sram", "flash5v", "modem")), device("apple-emate300").newtonCardSlots)
        val mp2000 = device("newton-mp2000")
        assertEquals(listOf(setOf("ethernet"), emptySet()), mp2000.newtonCardSlots)
        assertNull(mp2000.newtonCardReason(1, "ethernet"))
        assertEquals("This PC Card has not been verified for this slot.", mp2000.newtonCardReason(2, "ethernet"))
        assertEquals(listOf(emptySet<String>(), emptySet()), device("newton-mp2100").newtonCardSlots)
        assertEquals(listOf(emptySet<String>()), device("siemens-notephone").newtonCardSlots)
        assertEquals("PC Cards are unavailable in eMate factory diagnostics.",
            device("apple-emate300").copy(emateDiagnostics = true).newtonCardReason(1, "sram"))
    }

    @Test fun newtonGuestServicesShowTheGuestPathsAndDockGates() {
        val omp = checkNotNull(Device.byId("newton-omp"))
        val emate = checkNotNull(Device.byId("apple-emate300"))
        val diagnostics = emate.copy(emateDiagnostics = true)
        val dockActions = listOf("install", "applications", "files", "backup", "restore", "notes", "names", "dates", "sync")
        for (action in dockActions) {
            assertNull(omp.newtonGuestReason(action))
            assertNull(emate.newtonGuestReason(action))
            assertEquals("Newton Dock is unavailable in eMate factory diagnostics.", diagnostics.newtonGuestReason(action))
            for (id in listOf("sharp-pi7000", "siemens-notephone", "newton-mp110", "motorola-marco")) {
                assertEquals("Serial Dock is unavailable on this Newton.", checkNotNull(Device.byId(id)).newtonGuestReason(action))
            }
        }
        assertEquals("Open the package in Extras on the Newton.", omp.newtonGuestReason("launch"))
        assertEquals("Remove the package in Preferences → Memory on the Newton.", omp.newtonGuestReason("remove"))
        assertEquals("Remove the package in Extras on the Newton.", emate.newtonGuestReason("remove"))
        for (action in listOf("launch", "remove")) {
            assertEquals("Newton Dock is unavailable in eMate factory diagnostics.", diagnostics.newtonGuestReason(action))
        }
    }

    @Test fun everyMachineHasStorage() {
        for (device in Device.entries) {
            val expected = if (device.sibo || device.epoc && !device.serialPort)
                listOf(Sheet.CARD) else listOf(Sheet.APPLICATIONS, Sheet.CARD)
            assertEquals(device.id, expected, RunningSheets.barSheets(device))
            assertEquals("Storage", RunningSheets.title(Sheet.CARD, device))
        }
        val slotless = Device.entries.first { !it.cardSupported }
        assertTrue(RunningSheets.cardRows(slotless, SdCard.State.NONE, false, false).isEmpty())
    }

    @Test fun x51vPickerControlsAndStorage() {
        val device = Device.shown.single { it.id == "dell-axim-x51v" }
        assertEquals("Firmware image (.nb0, ZIP or updater)", device.firmwareLabel)
        assertEquals(480, device.width)
        assertEquals(640, device.height)
        assertEquals(listOf("Calendar", "Contacts", "Inbox", "Home"), device.appNames)
        assertFalse(device.hasSecondaryNand)
        assertTrue(device.hardResetWorks && device.sdSlot && device.separateCompactFlash)
        assertTrue(device.coreDefaultsFast && device.sdWriteProtection)
        assertTrue(device.holdSupported && RunningSheets.controlsShown(device))
        assertTrue(RunningBar.recordKey(device))
        assertTrue(listOf("display", "touch", "buttons", "backlight").all { device.runs(it) })
        assertFalse(RunningSheets.palmBackups(device))
        assertTrue(DisplayRow.SCREEN_ONLY in RunningSheets.displayRows(device))
        assertFalse(DisplayRow.SHOW_KEYBOARD in RunningSheets.displayRows(device))
        assertTrue(MachineSettings().displayArgument().endsWith("buttons=on"))
        assertTrue(MachineSettings(screenOnly = true).displayArgument().endsWith("buttons=off"))
    }

    @Test fun x51vFirmwareGateRecognisesA12() {
        val input = System.getenv("X51V_BOOT_A12")
        org.junit.Assume.assumeTrue(!input.isNullOrEmpty())
        val firmware = java.io.File(checkNotNull(input))
        val device = checkNotNull(Device.byId("dell-axim-x51v"))
        assertTrue(Firmware.ready(device, firmware, firmware))
        assertFalse(Firmware.ready(device, checkNotNull(firmware.parentFile), firmware))
        assertEquals(device, Firmware.detect(firmware))
        assertNull(Firmware.check(device, firmware, null))
        assertEquals("The Dell Axim X51v takes one firmware image.", Firmware.check(device, firmware, firmware))
        val other = checkNotNull(Device.byId("palm-tx"))
        assertEquals("This firmware is for the Dell Axim X51v.", Firmware.check(other, firmware, null))
    }

    @Test fun x51vUpdaterImports() {
        val inputs = listOf("X51V_UPDATER_EXE", "X51V_UPDATER_IMG").mapNotNull { System.getenv(it)?.ifEmpty { null } }
        org.junit.Assume.assumeTrue(inputs.isNotEmpty())
        val device = checkNotNull(Device.byId("dell-axim-x51v"))
        for (input in inputs) {
            val firmware = java.io.File(input)
            assertEquals(device, Firmware.detect(firmware))
            assertNull(Firmware.check(device, firmware, null))
            assertTrue(Firmware.ready(device, firmware, firmware))
        }
    }

    @Test fun x51vShortImageNeedsCompletePartitionsAndPermission() {
        val device = checkNotNull(Device.byId("dell-axim-x51v"))
        val image = java.nio.ByteBuffer.allocate(8192).order(java.nio.ByteOrder.LITTLE_ENDIAN)
        fun partition(slot: Int, type: Int, start: Int, sectors: Int) {
            val at = 446 + 16 * slot
            image.put(at + 4, type.toByte()).putInt(at + 8, start).putInt(at + 12, sectors)
        }
        partition(0, 0x20, 2, 2)
        partition(1, 0x23, 4, 8)
        partition(2, 0x25, 12, 4)
        image.putShort(510, 0xaa55.toShort())
        "MSFLSH50".encodeToByteArray().copyInto(image.array(), 512)
        val kernel = 2048
        val base = 0x8c200000.toInt()
        "ECEC".encodeToByteArray().copyInto(image.array(), kernel + 0x40)
        image.putInt(kernel + 0x44, base + 0x100).putInt(kernel + 0x48, 0x100)
        image.putInt(kernel + 0x108, base).putInt(kernel + 0x10c, base + 0x500).putInt(kernel + 0x110, 1)
        "Dell Axim X51v \u0000A02     ENG".encodeToByteArray().copyInto(image.array(), kernel + 0x200)
        image.putInt(6144, 0x9d2cacf8.toInt()).putInt(6148, 0x4d2bd4e3)
        image.putInt(6152, 0x6e9130bd).putInt(6156, 0xdc314fd8.toInt())
        val file = java.io.File.createTempFile("x51v", ".nb0")
        try {
            file.writeBytes(image.array())
            assertEquals(device, Firmware.detect(file))
            assertFalse(Firmware.ready(device, file, file))
            assertTrue(Firmware.ready(device, file, file, anyFirmware = true))
            assertTrue(Firmware.check(device, file, null)!!.contains("Allow unsupported ROMs"))
            val unsupported = Firmware.Unsupported(true)
            assertNull(Firmware.check(device, file, null, anyFirmware = true, unsupported = unsupported))
            assertTrue(unsupported.used)
            file.writeBytes(image.array().copyOf(7680))
            assertFalse(Firmware.ready(device, file, file, anyFirmware = true))
            assertTrue(Firmware.check(device, file, null, true, Firmware.Unsupported(true)) != null)
        } finally {
            file.delete()
        }
    }

    @Test fun treoOffersApplicationsAndBackups() {
        val device = checkNotNull(Device.byId("palm-treo650"))
        assertEquals(listOf(Sheet.APPLICATIONS, Sheet.CARD), RunningSheets.barSheets(device))
        assertTrue(device.hardResetWorks)
        assertTrue(RunningSheets.palmApplications(device) && RunningSheets.palmBackups(device) && RunningSheets.internalFiles(device))
    }

    // The same table the desktop's running-rules test checks (and writes, with FROND_WRITE_FIXTURES=1).
    @Test fun palmPanelsMatchTheDesktop() {
        val rows = javaClass.getResource("/com/rm/frond/palm-panels.tsv")!!.readText().lines()
            .filter { it.isNotBlank() && !it.startsWith("#") }.drop(1)
            .associate { line -> line.split('\t').let { it[0] to it.drop(1).map { v -> v == "1" } } }
        val palms = Device.entries.filter { it.palmOs } + stagedDeviceInventory
        assertTrue(stagedDeviceInventory.none { Device.byId(it.id) != null })
        assertEquals(rows.keys.sorted(), palms.map { it.id }.sorted())
        for (device in palms) {
            val internal = RunningSheets.internalRows(device)
            assertEquals(device.id, rows.getValue(device.id),
                listOf(RunningSheets.palmApplications(device), InternalRow.BACK_UP in internal,
                    InternalRow.RESTORE in internal, InternalRow.FILES in internal))
        }
    }

    @Test fun groupBDevicePickerAndPeripherals() {
        fun shown(id: String) = checkNotNull(Device.shown.firstOrNull { it.id == id }) { id }
        fun checkPending(device: Device, part: String) {
            assertFalse(device.id, device.runs(part))
            assertEquals(device.id, Device.HARDWARE_REASON, device.reasonFor(part))
        }
        for (model in listOf("nr70", "nr70v", "t650c", "t675c", "sj33", "n700c", "n710c", "n770c")) {
            val device = shown("sony-clie-$model")
            assertTrue(device.id, device.memoryStick && device.holdSupported)
            for (part in listOf(Device.USB, Device.SERIAL, Device.INFRARED, Device.HEADPHONES,
                Device.ATRAC, Device.WIRED_REMOTE)) checkPending(device, part)
        }
        val handEra = shown("handera-330")
        val legend = shown("legend-p168")
        assertTrue(handEra.compactFlash && handEra.microphone)
        assertTrue(legend.runs("speaker") && legend.microphone)
        assertTrue(handEra.runs(Device.COMPACT_FLASH_MODEM))
        checkPending(handEra, "network")
        for (part in listOf(Device.USB, Device.INFRARED, Device.HEADPHONES)) checkPending(legend, part)
    }

    @Test fun groupADevicePicker() {
        val available = listOf(
            "sony-clie-s300", "sony-clie-s320", "sony-clie-s360", "sony-clie-n600c", "sony-clie-n610c",
            "sony-clie-t600c", "sony-clie-t615c", "sony-clie-t625c", "sony-clie-sj22", "sony-clie-sl10",
            "acer-s11", "trgpro",
        )
        val modem = setOf("sony-clie-s320", "sony-clie-s360", "sony-clie-n600c", "sony-clie-n610c")
        for (id in available) {
            val device = checkNotNull(Device.shown.firstOrNull { it.id == id }) { id }
            assertTrue(id, device.infrared && device.irPhoneUsable && device.serialPort)
            assertFalse(id, device.network || device.bluetooth)
            assertEquals(id, id != "trgpro", device.usb)
            assertEquals(id, id in modem, device.modem)
            assertTrue(id, device.hotSyncButton)
            assertEquals(id, id != "sony-clie-sl10" && id != "trgpro", device.chargingEmulated)
        }
        for (id in listOf("palm-vii", "palm-vii-ez", "palm-viix", "palm-i705")) {
            val device = checkNotNull(Device.byId(id))
            assertTrue(id, device.runs(Device.MOBITEX))
            assertNull(id, device.reasonFor(Device.MOBITEX))
            assertTrue(id, device.infrared && device.serialPort && device.modem)
            assertFalse(id, device.network || device.bluetooth)
            assertEquals(id, id == "palm-i705", device.usb)
            assertEquals(id, id == "palm-viix" || id == "palm-i705", device.irPhoneUsable)
        }
    }

    @Test fun savedModemDefersCardUntilEject() {
        for ((id, slot) in mapOf("trgpro" to 0, "handera-330" to 1)) {
            val device = checkNotNull(Device.byId(id))
            val done = BooleanArray(2)
            fun attach(off: Boolean) = RunningSheets.takeStartPutIn(device, slot, SdCard.State.NONE, done) { off }
            if (slot == 1) assertTrue(RunningSheets.takeStartPutIn(device, 0, SdCard.State.NONE, done) { error("SD") })
            assertFalse(attach(false))
            assertFalse(attach(false))
            assertTrue(attach(true))
            assertFalse(attach(true))
        }
    }

    @Test fun cfModemSharesOnlyTheCompactFlashSlot() {
        val slots = mapOf("trgpro" to 0, "handera-330" to 1)
        for (device in Device.entries + stagedDeviceInventory) {
            assertEquals(device.id, slots[device.id] ?: -1, RunningSheets.cfModemSlot(device))
            assertNull(device.id, device.reasonFor(Device.COMPACT_FLASH_MODEM))
        }
        for (state in SdCard.State.values()) {
            assertEquals(state == SdCard.State.NONE, RunningSheets.canInsertCfModem(state, "off"))
            assertFalse(RunningSheets.canInsertCfModem(state, null))
            assertFalse(RunningSheets.canInsertCfModem(state, "modem"))
        }
    }

    @Test fun deferredUpstreamPeripheralsAreGreyed() {
        val pending = mapOf(
            Device.WIRED_REMOTE to setOf(
                "sony-clie-s360", "sony-clie-nr70", "sony-clie-nr70v", "sony-clie-t650c", "sony-clie-t675c", "sony-clie-sj33",
                "sony-clie-n700c", "sony-clie-n710c", "sony-clie-n770c", "sony-clie-nx60", "sony-clie-nx70v", "sony-clie-nx73v", "sony-clie-nx80v", "sony-clie-nz90"
            ),
            Device.INFRARED_REMOTE to setOf(
                "sony-clie-t600c", "sony-clie-t615c", "sony-clie-t625c",
                "sony-clie-nr70", "sony-clie-nr70v", "sony-clie-t650c", "sony-clie-t675c"
            ),
        )
        for ((part, models) in pending) {
            for (device in Device.entries + stagedDeviceInventory) {
                if (device.id in models) {
                    assertEquals(device.id, Device.HARDWARE_REASON, device.reasonFor(part))
                    assertFalse(device.runs(part))
                } else if (device in stagedDeviceInventory) {
                    assertEquals(device.id, null, device.reasonFor(part))
                }
            }
        }
    }

    // The Storage sheet builds the Internal group after the device's own rows, outside every early return
    // (a Springboard Visor or a Tungsten slider without card support still gets Files, Back up and Restore).
    @Test fun storageSheetAlwaysEndsWithTheInternalGroup() {
        val source = java.io.File("src/main/kotlin/com/rm/frond/ui/RunningSheets.kt").readText()
        fun body(name: String) = Regex("private fun $name\\([^)]*\\) \\{\\n(.*?)\\n}\\n", RegexOption.DOT_MATCHES_ALL)
            .find(source)!!.groupValues[1]
        assertEquals(listOf("StorageRows(model, actions)", "InternalRows(model, state, actions)"), body("CardSheet").lines().map { it.trim() })
        assertFalse(body("StorageRows").contains("InternalRows("))
        assertTrue(body("InternalRows").contains("RunningSheets.internalRows(model.device)"))
        for (device in Device.entries.filter { it.springboard || it.tungstenSlider && !it.cardSupported }) {
            if (device.palmOs) assertEquals(device.id, listOf(InternalRow.FILES, InternalRow.BACK_UP, InternalRow.RESTORE),
                RunningSheets.internalRows(device))
        }
    }

    @Test fun tungstenSlidersOfferApplications() {
        for (id in listOf(TungstenRom.deviceId, TungstenRom.t2DeviceId)) {
            val device = checkNotNull(Device.byId(id))
            assertEquals(listOf(Sheet.APPLICATIONS, Sheet.CARD), RunningSheets.barSheets(device))
            assertTrue(device.palmGuestServices)
        }
    }

    @Test fun menuRowsOpenTheirSheets() {
        assertEquals(Sheet.DISPLAY, RunningSheets.menuSheet(RunningMenu.Id.DISPLAY))
        assertEquals(Sheet.CONNECTIONS, RunningSheets.menuSheet(RunningMenu.Id.CONNECTIONS))
        assertNull(RunningSheets.menuSheet(RunningMenu.Id.RESET))
    }

    // The settings sheet groups follow the desktop's: Display, Audio, Game controller, Battery, Speed.
    @Test fun settingsGroupsFollowTheDesktop() {
        for (device in Device.entries) {
            val groups = RunningSheets.groups(device)
            assertEquals(device.id, groups.sortedBy { it.ordinal }, groups)
            assertEquals(listOf(RunningSheets.Group.DISPLAY, RunningSheets.Group.AUDIO), groups.take(2))
            assertTrue(device.id, RunningSheets.Group.BATTERY in groups)
            assertEquals(device.id, RunningSheets.controlsShown(device), RunningSheets.Group.GAME_CONTROLLER in groups)
        }
        assertEquals("Settings", RunningSheets.title(Sheet.DISPLAY, Device.entries.first()))
    }

    @Test fun appsGetLaunchAndExportOnly() {
        assertEquals(listOf(AppAction.LAUNCH, AppAction.EXPORT, AppAction.DELETE), RunningSheets.appActions)
        val list = listOf(
            PalmDatabases.Info("Memos", "appl", "memo", true),
            PalmDatabases.Info("MemoDB", "DATA", "memo", false),
            PalmDatabases.Info("Hacks", "DATA", "hack", true),
        )
        assertEquals(listOf("Memos"), RunningSheets.applications(list).map { it.name })
    }

    @Test fun cardIconShowsTheState() {
        assertEquals(CardIcon.IN, RunningSheets.cardIcon(SdCard.State.INSERTED, false))
        assertEquals(CardIcon.IN, RunningSheets.cardIcon(SdCard.State.INSERTED, true))
        assertEquals(CardIcon.EJECTED, RunningSheets.cardIcon(SdCard.State.EJECTED, false))
        assertEquals(CardIcon.OUT, RunningSheets.cardIcon(SdCard.State.NONE, true))
        assertEquals(CardIcon.NONE, RunningSheets.cardIcon(SdCard.State.NONE, false))
        assertEquals(CardIcon.NONE, RunningSheets.cardIcon(SdCard.State.UNKNOWN, true))
    }

    @Test fun cardRowsFollowTheState() {
        val sd = Device.entries.first { it.sdSlot && !it.memoryStick && !it.sdWriteProtection }
        fun rows(state: SdCard.State, linked: Boolean = false, free: Boolean = false) = RunningSheets.cardRows(sd, state, linked, free)
        assertEquals(listOf(CardRow.SLOT, CardRow.FILES, CardRow.EJECT), rows(SdCard.State.INSERTED))
        assertEquals(listOf(CardRow.SLOT, CardRow.INSERT, CardRow.FILES, CardRow.EXPORT_IMAGE), rows(SdCard.State.EJECTED))
        assertEquals(listOf(CardRow.SLOT, CardRow.INSERT_CARD, CardRow.IMPORT_IMAGE), rows(SdCard.State.NONE))
        assertEquals(listOf(CardRow.SLOT, CardRow.LINKED, CardRow.INSERT_CARD, CardRow.IMPORT_IMAGE), rows(SdCard.State.NONE, linked = true))
        assertEquals(listOf(CardRow.SLOT, CardRow.LINKED, CardRow.INSERT_LINKED, CardRow.INSERT_CARD, CardRow.IMPORT_IMAGE),
            rows(SdCard.State.NONE, linked = true, free = true))
        assertEquals(listOf(CardRow.SLOT, CardRow.TRY_AGAIN), rows(SdCard.State.UNKNOWN))
        assertFalse(CardRow.WRITE_PROTECT in rows(SdCard.State.EJECTED))
    }

    @Test fun unlinkShowsForALinkedSlotInAnyState() {
        val sd = Device.entries.first { it.sdSlot && !it.memoryStick && !it.sdWriteProtection }
        fun rows(state: SdCard.State, unlinkable: Boolean = true, linked: Boolean = false) =
            RunningSheets.cardRows(sd, state, linked, false, unlinkable = unlinkable)
        assertEquals(listOf(CardRow.SLOT, CardRow.LINKED, CardRow.INSERT_CARD, CardRow.IMPORT_IMAGE, CardRow.UNLINK), rows(SdCard.State.NONE, linked = true))
        assertEquals(listOf(CardRow.SLOT, CardRow.FILES, CardRow.EJECT, CardRow.UNLINK), rows(SdCard.State.INSERTED))
        assertEquals(listOf(CardRow.SLOT, CardRow.INSERT, CardRow.FILES, CardRow.EXPORT_IMAGE, CardRow.UNLINK), rows(SdCard.State.EJECTED))
        assertFalse(CardRow.UNLINK in rows(SdCard.State.INSERTED, unlinkable = false))
        assertFalse(CardRow.UNLINK in rows(SdCard.State.UNKNOWN))
        assertFalse(CardRow.UNLINK in RunningSheets.cardRows(sd, SdCard.State.INSERTED, false, false, oldPlace = true, unlinkable = true))
    }

    @Test fun setControlsShowsWhereThereAreButtonsToSet() {
        for (device in Device.entries) assertEquals(device.id, PalmButton.listed(device).isNotEmpty(), RunningSheets.controlsShown(device))
        assertEquals("Controls", RunningSheets.title(Sheet.CONTROLS, Device.TX))
    }

    @Test fun palmWifiSharesThePrimaryMemoryCardSlot() {
        val supported = setOf("palm-e2", "palm-e2-franken", "palm-zire-72")
        for (device in Device.entries) {
            assertEquals(device.id, device.id in supported, device.palmWifiCard)
        }
        val device = Device.E2
        fun rows(state: SdCard.State) = RunningSheets.cardRows(device, state, false, false)
        assertTrue(CardRow.INSERT_PALM_WIFI in rows(SdCard.State.NONE))
        assertTrue(CardRow.INSERT_PALM_WIFI in rows(SdCard.State.EJECTED))
        assertFalse(CardRow.INSERT_PALM_WIFI in rows(SdCard.State.INSERTED))
        for (reply in listOf("inserted wifi", "inserted wifi ejected")) {
            val restored = SdCard.parseState(reply, m68k = false)
            assertEquals(SdCard.State.PALM_WIFI, restored)
            assertEquals(listOf(CardRow.SLOT, CardRow.EJECT_PALM_WIFI), rows(restored))
            assertEquals(CardIcon.IN, RunningSheets.cardIcon(restored, false))
            assertFalse(RunningSheets.slotUsable(restored, busy = false, pending = false))
        }
        assertEquals(SdCard.State.INSERTED, SdCard.parseState("inserted key writable", m68k = true))
        assertTrue(device.networkSupported)
        assertEquals(listOf(NetworkMode.DISABLED, NetworkMode.WIRELESS), NetworkMode.offered(device.networkWifiOnly))
    }

    @Test fun writeProtectIsForMemorySticksWithACard() {
        val stick = Device.entries.firstOrNull { it.memoryStick } ?: return
        assertTrue(CardRow.WRITE_PROTECT in RunningSheets.cardRows(stick, SdCard.State.EJECTED, false, false))
        assertTrue(CardRow.WRITE_PROTECT in RunningSheets.cardRows(stick, SdCard.State.INSERTED, false, false))
        assertFalse(CardRow.WRITE_PROTECT in RunningSheets.cardRows(stick, SdCard.State.NONE, false, false))
        // Files… works on an ejected stick the same as on an SD card.
        assertTrue(CardRow.FILES in RunningSheets.cardRows(stick, SdCard.State.EJECTED, false, false))
    }

    @Test fun z22UsbHotSyncStartsFromThePalm() {
        val z22 = checkNotNull(Device.byId("palm-z22"))
        assertTrue(SyncProtocol.usbHotSync(z22))
        assertFalse(SyncProtocol.cradleHotSync(z22))
        assertFalse(SyncProtocol.startsFromBar(z22))
        assertTrue(z22.serialAbsent)
        assertFalse(ConnRow.SERIAL in RunningSheets.connectionRows(z22, off, false))
    }

    @Test fun headphoneAndWriteProtectControlsFollowTheBoard() {
        val armPalms = setOf("palm-tx", "palm-e2", "palm-e2-franken", "palm-zire-31", "palm-zire-72", "palm-treo650", "palm-tungsten-c", "palm-tungsten-t3", "palm-tungsten-t5", "palm-lifedrive", "palm-treo700p", "palm-treo680", "palm-treo755p", "palm-centro", "palm-tungsten-e", "palm-zire-71", "palm-treo-600")
        for (device in Device.entries) {
            val supported = device.id in armPalms || device.h4350 || device.ipaq210 || device.rx5915 ||
                device.a300 || device.collie
            assertEquals(device.id, supported || device.zaurus || device.jornada720 ||
                ((device.clieHhe || device.clieNx || device.cohort == "clie-tj" || device.aximX51v || device.maemo) && device.runs(Device.HEADPHONES)) || device.id == "apple-emate300",
                AudioRow.HEADPHONES in RunningSheets.audioRows(device))
            assertEquals(device.id, supported || device.zodiac || device.zaurus || device.tungstenSlider || device.aximX51v || device.maemo,
                device.sdWriteProtection)
            if (supported || device.tungstenSlider) {
                val card = RunningSheets.cardRows(device, SdCard.State.EJECTED, false, false)
                assertTrue(device.id, CardRow.WRITE_PROTECT in card)
            }
        }
    }

    @Test fun zaurusHasSeparateCardRowsAndOpensFilesOnlyAfterEjecting() {
        val zaurus = Device.byId(Device.ZAURUS_ID)!!
        fun rows(n: Int, state: SdCard.State) = RunningSheets.cardRows(zaurus, state, false, false, n)
        assertTrue(zaurus.sdSlot)
        assertFalse(CardRow.IMPORT_CF_IMAGE in rows(0, SdCard.State.NONE))
        assertTrue(CardRow.IMPORT_CF_IMAGE in rows(1, SdCard.State.NONE))
        for (n in 0..1) {
            assertFalse(CardRow.FILES in rows(n, SdCard.State.INSERTED))
            assertTrue(CardRow.EJECT in rows(n, SdCard.State.INSERTED))
            assertTrue(CardRow.FILES in rows(n, SdCard.State.EJECTED))
            assertTrue(CardRow.WRITE_PROTECT in rows(n, SdCard.State.EJECTED))
        }
    }

    @Test fun fiveMxUsesTheCompactFlashSlotForStorage() {
        val fiveMx = Device.byId("psion-5mx")!!
        fun rows(n: Int, state: SdCard.State) = RunningSheets.cardRows(fiveMx, state, false, false, n)
        assertEquals(emptyList<CardRow>(), rows(0, SdCard.State.NONE))
        assertEquals(listOf(CardRow.SLOT, CardRow.CREATE_CF, CardRow.IMPORT_CF_IMAGE), rows(1, SdCard.State.NONE))
        assertTrue(CardRow.FILES in rows(1, SdCard.State.INSERTED))
        assertTrue(CardRow.WRITE_PROTECT in rows(1, SdCard.State.EJECTED))
        assertTrue(CardRow.EXPORT_IMAGE in rows(1, SdCard.State.EJECTED))
    }

    @Test fun bothZodiacSdSlotsShowWriteProtection() {
        for (id in listOf("tapwave-zodiac-1", "tapwave-zodiac-2")) {
            val zodiac = Device.byId(id)!!
            for (slot in 0..1) {
                assertTrue(CardRow.WRITE_PROTECT in RunningSheets.cardRows(zodiac, SdCard.State.EJECTED, false, false, slot))
                assertTrue(CardRow.WRITE_PROTECT in RunningSheets.cardRows(zodiac, SdCard.State.INSERTED, false, false, slot))
                assertFalse(CardRow.WRITE_PROTECT in RunningSheets.cardRows(zodiac, SdCard.State.NONE, false, false, slot))
            }
        }
    }

    @Test fun noCardSlotNoRows() {
        val none = Device.entries.first { !it.cardSupported }
        assertTrue(RunningSheets.cardRows(none, SdCard.State.INSERTED, false, false).isEmpty())
    }

    @Test fun slotOpensThePickerOnlyWhenIdle() {
        assertTrue(RunningSheets.slotUsable(SdCard.State.INSERTED, busy = false, pending = false))
        assertFalse(RunningSheets.slotUsable(SdCard.State.UNKNOWN, false, false))
        assertFalse(RunningSheets.slotUsable(SdCard.State.NONE, true, false))
        assertFalse(RunningSheets.slotUsable(SdCard.State.NONE, false, true))
    }

    @Test fun rotateIsForArmDevicesAndSpeedForAll() {
        for (device in Device.entries) {
            val rows = RunningSheets.displayRows(device)
            assertTrue(device.id, DisplayRow.SPEED in rows)
            assertEquals(device.id, device.lcdContrast, DisplayRow.CONTRAST in rows)
            assertEquals(device.id, device.id == "sony-clie-tg50" || device.clieNx, DisplayRow.SHOW_KEYBOARD in rows && DisplayRow.JOG in rows)
            assertTrue(DisplayRow.SIZE in rows && DisplayRow.SMOOTH in rows)
            assertEquals(device.id, device.camera || device.springboard, DisplayRow.CAMERA in rows)
        }
    }

    @Test fun jogControlsFollowTheSideTab() {
        val tg50 = Device.byId("sony-clie-tg50")!!
        assertTrue(tg50.jogControls && !tg50.jogBesideButtons)
        // A CLIE with a side tab and a silkscreen, like the T415: Jog controls, no Show keyboard.
        val clie = Device.byId("palm-m515")!!.copy(id = "sony-clie-t415", sideTabWidth = 38, silkscreenHeight = 128)
        assertTrue(clie.jogControls && clie.jogBesideButtons)
        val rows = RunningSheets.displayRows(clie)
        assertTrue(DisplayRow.JOG in rows && DisplayRow.SHOW_KEYBOARD !in rows)
        // A Maemo device's side tab holds its hardware keys, not a jog dial.
        for (device in Device.entries) assertEquals(device.id, device.sideTabWidth > 0 && !device.maemo, device.jogControls)
    }

    @Test fun everyPsionHasTheCaseSwitchInDisplaySettings() {
        for (id in listOf(Device.PSION_SERIES_5_ID, "psion-revo", "psion-revo-plus", "psion-revo-618c", "psion-5mx", Device.PSION_MC218_ID, Device.PSION_5MX_PRO_ID))
            assertTrue(id, DisplayRow.PSION_CASE in RunningSheets.displayRows(Device.byId(id)!!))
        for (device in Device.entries.filter { !it.epoc })
            assertFalse(device.id, DisplayRow.PSION_CASE in RunningSheets.displayRows(device))
    }

    @Test fun everyDeviceOffersScreenOnlyInDisplaySettings() {
        for (device in Device.entries)
            assertTrue(device.id, DisplayRow.SCREEN_ONLY in RunningSheets.displayRows(device))
    }

    @Test fun fiveMxUsesThePsionServicesInSavedMachines() {
        for (id in listOf(Device.PSION_SERIES_5_ID, "psion-5mx", Device.PSION_MC218_ID, Device.PSION_5MX_PRO_ID)) {
            val device = Device.byId(id)!!
            assertEquals(listOf(Sheet.APPLICATIONS, Sheet.CARD), RunningSheets.barSheets(device))
            assertEquals(SyncProtocol.PSION, SyncProtocol.forDevice(device))
            assertEquals(listOf(AudioRow.SOUND, AudioRow.MICROPHONE), RunningSheets.audioRows(device))
            assertTrue(device.serialPort && device.modem && device.infrared && device.irPhone)
            assertEquals(listOf(ConnRow.BEAM, ConnRow.SERIAL), RunningSheets.connectionRows(device, NetRelay.Phase.OFF, false))
            assertTrue(DisplayRow.SCREEN_ONLY in RunningSheets.displayRows(device))
        }
    }

    @Test fun cameraRowsFollowTheBoard() {
        val cameras = (Device.entries + stagedDeviceInventory)
            .filter { DisplayRow.CAMERA in RunningSheets.displayRows(it) }.map { it.id }.toSet()
        val visors = Device.entries.filter { it.springboard }.map { it.id }.toSet()
        assertEquals(setOf("visor", "visor-deluxe", "visor-solo", "visor-platinum", "visor-edge", "visor-prism",
            "visor-neo", "visor-pro"), visors)
        assertEquals(setOf("palm-zire-71", "palm-zire-72", "palm-treo-600", "palm-treo650", "palm-treo680", "palm-centro", "palm-treo700p", "palm-treo755p", "sony-clie-ux50", "sony-clie-ux40", "sony-clie-th55",
            "sony-clie-tj27", "sony-clie-tj37",
            "sony-clie-nr70v", "sony-clie-nx70v", "sony-clie-nx73v", "sony-clie-nx80v", "sony-clie-nz90",
            "nokia-n800", "nokia-n810", "nokia-n900", "nokia-9500", "casio-be300") + visors, cameras)
        assertEquals(DisplayRow.CAMERA, RunningSheets.displayRows(Device.ZIRE72).last())
    }

    @Test fun redwoodSwivelAndCameraFollowTheModel() {
        val redwood = (Device.entries + stagedDeviceInventory).filter {
            DisplayRow.SWIVEL in RunningSheets.displayRows(it) && !it.clieNx
        }.associateBy { it.id }
        assertEquals(setOf("sony-clie-nr70", "sony-clie-nr70v"), redwood.keys)
        for (device in (Device.entries + stagedDeviceInventory).filter { it.clieNx }) {
            assertTrue(DisplayRow.SWIVEL in RunningSheets.displayRows(device))
            assertTrue(device.has(Device.LID))
        }
        for ((id, device) in redwood) {
            assertTrue(device.runs("built-in-keyboard"))
            assertEquals(id, id.endsWith("70v"), device.runs(Device.CAMERA))
        }
    }

    @Test fun audioRowsFollowTheHardware() {
        val vibrating = setOf("palm-tungsten-w", "palm-tungsten-c", "palm-tungsten-t3", "palm-i705", "palm-m500", "palm-m505", "palm-m515", "palm-m520", "ibm-workpad-c500",
            "sony-clie-t415", "sony-clie-t600c", "sony-clie-t615c", "sony-clie-t625c",
            "tapwave-zodiac-1", "tapwave-zodiac-2", "palm-treo650", "palm-treo680", "palm-treo700p", "palm-treo755p", "palm-centro", "microsoft-device-emulator",
            "visor", "visor-deluxe", "visor-solo", "visor-platinum", "visor-edge", "visor-prism", "visor-neo", "visor-pro",
            "treo-180", "treo-180g", "treo-270", "treo-300")
        for (id in listOf("palm-tungsten-t", "palm-tungsten-t2", "palm-tungsten-e", "palm-zire-21", "palm-zire-71", "palm-treo-600"))
            assertFalse(id, AudioRow.AUDIO_PREVIEW in RunningSheets.audioRows(Device.entries.first { it.id == id }))
        // Visors have no motor; the row is for a vibrating Springboard card.
        for (device in Device.entries.filter { it.springboard }) assertFalse(device.id, device.vibrate)
        for (device in Device.entries) {
            val rows = RunningSheets.audioRows(device)
            assertEquals(AudioRow.SOUND, rows.first())
            assertEquals(device.id, device.has(Device.MICROPHONE), AudioRow.MICROPHONE in rows)
            assertEquals(device.id, MachineRows.of(device).audioPreview, AudioRow.AUDIO_PREVIEW in rows)
            assertEquals(device.id, device.id in vibrating, AudioRow.RUMBLE in rows)
        }
    }

    @Test fun connectionRowsFollowTheDevice() {
        for (device in Device.entries) {
            val rows = RunningSheets.connectionRows(device, off, false)
            assertEquals(device.id, device.has(Device.INFRARED), ConnRow.BEAM in rows)
            assertEquals(device.id, device.hotSyncButton, ConnRow.HOTSYNC in rows)
            assertEquals(device.id, device.zodiac, ConnRow.CRADLE in rows)
            assertEquals(device.id, !device.serialAbsent, ConnRow.SERIAL in rows)
            assertEquals(device.id, device.group != "Sharp" && device.has(Device.USB), ConnRow.USB in rows)
            assertEquals(device.id, device.group == "Sharp", ConnRow.ZAURUS_USB in rows)
            assertEquals(device.id, device.has(Device.USB_HOST) && !device.zaurusTosa, ConnRow.USB_HOST in rows)
            assertEquals(device.id, device.has(Device.BLUETOOTH), ConnRow.BLUETOOTH in rows)
            assertEquals(device.id, device.usbPrinter || device.usbWifi, ConnRow.USB_PORT in rows)
            assertEquals(device.id, device.builtInWifi, ConnRow.WIFI_MODULE in rows)
            assertFalse(ConnRow.DEBUGGER in rows)
            assertFalse(ConnRow.USB_RETRY in rows)
        }
    }

    @Test fun h4350ShowsTheKeyboardAndDisablesUsbActiveSync() {
        val h4350 = checkNotNull(Device.byId(Device.H4350_ID))
        assertTrue(h4350 in Device.shown)
        assertTrue(h4350.keyboardChoice && h4350.installsToCard && h4350.hardResetWorks)
        assertTrue(h4350.singleNand && !h4350.hasSecondaryNand)
        assertEquals("DiskOnChip image", h4350.firmwareLabel)
        assertEquals(Engine.FAST, h4350.defaultEngine)
        assertTrue(h4350.headphonesSupported && h4350.microphone && h4350.networkWifiOnly)
        assertTrue(h4350.bluetooth && h4350.serialPort && h4350.infrared)
        assertEquals(null, SyncProtocol.forDevice(h4350))
        assertTrue(ConnRow.USB in RunningSheets.connectionRows(h4350, off, false))
        assertFalse(h4350.runs(Device.USB))
        assertEquals("Not emulated yet", h4350.reasonFor(Device.USB))
    }

    @Test fun clamshellOffersDriveProbeOnlyOnC860() {
        val c860 = requireNotNull(Device.byId("sharp-zaurus-sl-c860"))
        assertTrue(c860.zaurusCorgi)
        assertTrue(c860.hardResetWorks)
        assertTrue(RunningSheets.ConnRow.ZAURUS_USB in RunningSheets.connectionRows(c860, NetRelay.Phase.DISCONNECTED, false))
        assertFalse(c860.zaurusUsbHost)
        assertEquals(listOf("off", "pc-link", "storage-probe"), ZaurusUsbMode.choices(c860.zaurusStorageProbe).map { it.first })
        for (model in listOf("c700", "c750", "c760")) {
            val device = requireNotNull(Device.byId("sharp-zaurus-sl-$model"))
            assertEquals(listOf("off", "pc-link"), ZaurusUsbMode.choices(device.zaurusStorageProbe).map { it.first })
        }
    }

    @Test fun zaurusUsbShowsTheActualCableMode() {
        assertEquals(ZaurusUsbMode.OFF, ZaurusUsbMode.fromState("off Cable removed"))
        assertEquals(ZaurusUsbMode.PC_LINK, ZaurusUsbMode.fromState("pc-link running"))
        assertEquals(ZaurusUsbMode.DRIVE_PROBE, ZaurusUsbMode.fromState("storage-probe detached"))
        assertNull(ZaurusUsbMode.fromState("probe running"))
        assertNull(ZaurusUsbMode.fromState("on running rndis up"))
        assertEquals(listOf("off", "pc-link", "storage-probe"), ZaurusUsbMode.choices().map { it.first })
        assertEquals(listOf("Off", "PC Link cable", "Read first sector"), ZaurusUsbMode.choices().map { it.second })
    }

    @Test fun retryAndDebuggerRowsAppearWhenNeeded() {
        val device = Device.entries.first { it.serialPort && it.usb }
        val rows = RunningSheets.connectionRows(device, gone, true)
        assertTrue(ConnRow.USB_RETRY in rows && ConnRow.DEBUGGER in rows)
        // Infrared and serial over a connection reconnect by themselves, so they have no retry row.
        assertEquals(ConnRow.BEAM, rows[0])
    }

    @Test fun beamingNeedsTheKeyboardOff() {
        val device = Device.entries.first { it.infrared && it.infraredKeyboard }
        assertTrue(RunningSheets.beamUsable(device, false))
        assertFalse(RunningSheets.beamUsable(device, true))
        assertFalse(RunningSheets.beamUsable(device, null))
    }

    @Test fun byNameDialogTakesCoreNames() {
        assertTrue(RunningSheets.validDatabaseName(" Memos-PMem "))
        assertTrue(RunningSheets.validDatabaseName("a".repeat(31)))
        assertFalse(RunningSheets.validDatabaseName("a".repeat(32)))
        assertFalse(RunningSheets.validDatabaseName("  "))
        val all = listOf(PalmDatabases.Info("Memos-PMem", "DATA", "memo", false), PalmDatabases.Info("Todo", "appl", "todo", true))
        assertEquals(listOf("Todo"), RunningSheets.matching(all, " tod ").map { it.name })
        assertEquals(2, RunningSheets.matching(all, "").size)
    }
}
