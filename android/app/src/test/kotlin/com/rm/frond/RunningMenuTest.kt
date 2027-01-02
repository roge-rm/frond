package com.rm.frond

import com.rm.frond.RunningSheets.ZaurusUsbMode
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class RunningMenuTest {
    private fun rows(device: Device, state: RunningMenu.State = RunningMenu.State()) = RunningMenu.rows(device, state)

    @Test fun treoPhoneControls() {
        val treo = Device.byId("palm-treo650")!!
        val rows = rows(treo, RunningMenu.State(phonePowered = true))
        assertEquals("On", rows.first { it.id == RunningMenu.Id.PHONE }.value)
        assertEquals("Silent", rows.first { it.id == RunningMenu.Id.HOLD }.label)
        assertFalse(rows.first { it.id == RunningMenu.Id.KEYBOARD }.enabled)
        assertTrue(treo.sdWriteProtection)
        for (id in listOf("palm-treo680", "palm-treo700p", "palm-treo755p", "palm-centro")) {
            val menu = rows(Device.byId(id)!!, RunningMenu.State(phonePowered = true))
            assertEquals("On", menu.first { it.id == RunningMenu.Id.PHONE }.value)
        }
        val treo600 = rows(Device.byId("palm-treo-600")!!, RunningMenu.State(phonePowered = false))
        assertEquals("Silent", treo600.first { it.id == RunningMenu.Id.HOLD }.label)
        assertEquals("Off", treo600.first { it.id == RunningMenu.Id.PHONE }.value)
        assertFalse(treo600.any { it.id == RunningMenu.Id.KEYBOARD })
        assertEquals(RunningSheets.Sheet.CONNECTIONS, RunningSheets.menuSheet(RunningMenu.Id.PHONE))
        assertEquals(PhoneRadio(false, false, 17), PhoneRadio.parse("off out 17"))
        assertEquals(PhoneRadio(true, null, 0), PhoneRadio.parse("on - 0"))
        assertNull(PhoneRadio.parse("on in 32"))
    }
    @Test fun pSeriesPhoneControls() {
        for (id in listOf("sonyericsson-p800", "sonyericsson-p900", "sonyericsson-p910")) {
            val phone = checkNotNull(Device.byId(id)) { id }
            assertTrue(phone.phoneRadio && !phone.phoneRadioSwitch)
            assertEquals("Off", rows(phone, RunningMenu.State(phonePowered = false)).first { it.id == RunningMenu.Id.PHONE }.value)
        }
    }
    private fun ids(device: Device) = rows(device).map { it.id }

    @Test fun everyDeviceGetsTheFixedRowsInOrder() {
        val fixed = listOf(
            RunningMenu.Id.DISPLAY, RunningMenu.Id.CONNECTIONS, RunningMenu.Id.SCREENSHOT, RunningMenu.Id.TOUCH_CONTROLS, RunningMenu.Id.HIDE_BAR,
            RunningMenu.Id.SAVE_COPY, RunningMenu.Id.LOG, RunningMenu.Id.RESET, RunningMenu.Id.HARD_RESET,
        )
        for (device in Device.entries) {
            assertEquals(device.id, fixed, ids(device).filter { it in fixed })
            assertEquals(device.id, device.group == "Sharp" || device.id in setOf("casio-be300", "nokia-9210", "nokia-9210i"),
                RunningMenu.Id.PC_LINK in ids(device))
        }
    }

    @Test fun lindaFiles() {
        for (id in listOf("nokia-9210", "nokia-9210i")) {
            val device = checkNotNull(Device.byId(id))
            val link = checkNotNull(DirectFileLink.forDevice(device))
            assertEquals(DirectFileLink.NOKIA_PLP, link)
            assertFalse(link.canReplace)
            assertNull(PhoneFileLink.forDevice(device))
            assertFalse(RunningMenu.Id.SYNC_MANAGER in ids(device))
            fun files(state: RunningMenu.State) = rows(device, state).single { it.id == RunningMenu.Id.PC_LINK }
            assertEquals("Files…", files(RunningMenu.State()).label)
            assertTrue(files(RunningMenu.State()).enabled)
            assertFalse(files(RunningMenu.State(busy = true)).enabled)
            assertFalse(files(RunningMenu.State(serial = InfraredChoice.PTY)).enabled)
        }
    }

    @Test fun casioFiles() {
        val device = Device.entries.first { it.id == "casio-be300" }
        val link = checkNotNull(DirectFileLink.forDevice(device))
        assertTrue(link.canReplace && link.available(InfraredChoice.PTY))
        val files = rows(device).single { it.id == RunningMenu.Id.PC_LINK }
        assertEquals("Files…", files.label)
        assertTrue(files.enabled)
        assertFalse(rows(device, RunningMenu.State(busy = true)).single { it.id == RunningMenu.Id.PC_LINK }.enabled)
    }

    @Test fun updateModeIsAZaurusRowGreyedWithoutIt() {
        for (d in Device.entries.filter { !it.zaurus || it.zaurusTosa }) assertFalse(d.id, RunningMenu.Id.UPDATE_MODE in ids(d))
        for (d in Device.entries.filter { it.zaurus && !it.zaurusTosa }) {
            fun row(s: RunningMenu.State) = rows(d, s).first { it.id == RunningMenu.Id.UPDATE_MODE }
            assertFalse(d.id, row(RunningMenu.State()).enabled)
            assertFalse(d.id, row(RunningMenu.State(zaurusUpdateMode = false)).enabled)
            assertEquals(d.id, !d.zaurusPoodle, row(RunningMenu.State(zaurusUpdateMode = true)).enabled)
            assertFalse(d.id, row(RunningMenu.State(zaurusUpdateMode = true, busy = true)).enabled)
        }
    }

    @Test fun pcLinkNeedsTheZaurusUsbPortFree() {
        val device = Device.byId(Device.ZAURUS_ID)!!
        fun row(s: RunningMenu.State) = rows(device, s).first { it.id == RunningMenu.Id.PC_LINK }
        val free = RunningMenu.State(zaurusUsbCable = ZaurusUsbMode.OFF, zaurusUsbDriveAttached = false)
        assertTrue(row(free).enabled)
        assertFalse(row(free.copy(busy = true)).enabled)
        assertFalse(row(free.copy(zaurusUsbCable = null)).enabled)
        assertFalse(row(free.copy(zaurusUsbDriveAttached = null)).enabled)
        assertFalse(row(free.copy(zaurusUsbDriveAttached = true)).enabled)
        for (mode in ZaurusUsbMode.entries.filter { it != ZaurusUsbMode.OFF })
            assertFalse(row(free.copy(zaurusUsbCable = mode)).enabled)
    }

    @Test fun tosaPcLinkCanOpenWithAnExternalUsbDrive() {
        val device = Device.byId(Device.ZAURUS_TOSA_ID)!!
        val state = RunningMenu.State(zaurusUsbCable = ZaurusUsbMode.OFF, zaurusUsbDriveAttached = true)
        val pcLink = rows(device, state).first { it.id == RunningMenu.Id.PC_LINK }
        assertTrue(pcLink.enabled)
        assertNull(pcLink.value)
        assertTrue(RunningMenu.Id.NETWORK in ids(device))
    }

    @Test fun tosaOffersHardReset() {
        val device = Device.byId(Device.ZAURUS_TOSA_ID)!!
        assertTrue(rows(device, RunningMenu.State()).first { it.id == RunningMenu.Id.HARD_RESET }.enabled)
    }

    // The rx1950 (Windows CE) has its own hard reset, a clean boot, so the row is there and on.
    @Test fun syncManagerFollowsNetworkOnSupportedDevices() {
        val tx = ids(Device.TX)
        assertEquals(tx.indexOf(RunningMenu.Id.NETWORK) + 1, tx.indexOf(RunningMenu.Id.SYNC_MANAGER))
        assertEquals(SyncProtocol.HOT_SYNC, SyncProtocol.forDevice(Device.E2))
        // The Zodiac syncs through its cradle: USB HotSync, a HotSync press and the Sync Manager.
        val zodiac = Device.byId("tapwave-zodiac-2")!!
        assertEquals(SyncProtocol.HOT_SYNC, SyncProtocol.forDevice(zodiac))
        assertTrue(RunningMenu.Id.SYNC_MANAGER in ids(zodiac))
        assertTrue(RunningSheets.ConnRow.HOTSYNC in RunningSheets.connectionRows(zodiac, NetRelay.Phase.OFF, false))
        val rx1950 = Device.entries.first { it.rx1950 }
        assertEquals("activesync-start", SyncProtocol.forDevice(rx1950)?.startCommand)
        assertTrue(RunningMenu.Id.SYNC_MANAGER in ids(rx1950))
        // The Revo syncs its Contacts and Agenda from the bar's button.
        val revo = Device.byId("psion-revo")!!
        assertEquals("psion-sync", SyncProtocol.forDevice(revo)?.startCommand)
        assertTrue(SyncProtocol.startsFromBar(revo))
        assertEquals("psion", SyncProtocol.deviceKind(SyncProtocol.forDevice(revo)))
        assertTrue(RunningMenu.Id.SYNC_MANAGER in ids(revo))
    }

    @Test fun pSeriesSyncsAndOffersCableFilesInSyncManager() {
        for (model in listOf("p800", "p900", "p910")) {
            val phone = Device.byId("sonyericsson-$model")!!
            assertEquals(SyncProtocol.PC_LINK, SyncProtocol.forDevice(phone))
            assertEquals("symbian", SyncProtocol.deviceKind(SyncProtocol.forDevice(phone)))
            assertTrue(RunningMenu.Id.SYNC_MANAGER in ids(phone))
            assertTrue(SyncProtocol.startsFromBar(phone))
            assertEquals("phone-sync", SyncProtocol.forDevice(phone)?.startCommand)
            assertFalse(RunningMenu.Id.PC_LINK in ids(phone))
        }
    }

    @Test fun windowsCeHardReset() {
        val rx1950 = Device.entries.first { it.rx1950 }
        assertFalse(rx1950.palmOs)
        assertTrue(rx1950.hardResetWorks && rx1950.installsToCard && rx1950.usbNetwork)
        assertTrue(RunningMenu.rows(rx1950, RunningMenu.State()).first { it.id == RunningMenu.Id.HARD_RESET }.enabled)
        assertTrue(RunningMenu.Id.HARD_RESET in ids(Device.entries.first { it.id == "palm-tx" }))
    }

    @Test fun maemoHardReset() {
        for (id in listOf("nokia-770", "nokia-n800", "nokia-n810", "nokia-n900")) {
            val device = Device.byId(id)!!
            assertTrue(id, device.hardResetWorks)
            assertTrue(id, rows(device).first { it.id == RunningMenu.Id.HARD_RESET }.enabled)
        }
    }

    @Test fun hp360lxHardResetAndGreyedPhone() {
        val hp = Device.entries.first { it.hp360lx }
        assertTrue(hp.hardResetWorks && !hp.installsToCard)
        assertTrue(RunningMenu.rows(hp, RunningMenu.State()).first { it.id == RunningMenu.Id.HARD_RESET }.enabled)
        // The phone is listed but greyed with a reason; the Palms' phone is usable.
        assertTrue(hp.irPhone && !hp.irPhoneUsable && hp.irPhoneGreyed != null)
        val tx = Device.entries.first { it.id == "palm-tx" }
        assertTrue(tx.irPhoneUsable && tx.irPhoneGreyed == null)
    }

    @Test fun holdShowsOnlyWhereTheDeviceHasIt() {
        for (device in Device.entries) assertEquals(device.id, device.holdPresent, RunningMenu.Id.HOLD in ids(device))
        assertTrue(Device.entries.any { it.holdPresent })
    }

    @Test fun holdFollowsTheCoreAndBusy() {
        val device = Device.entries.first { it.holdPresent && it.holdSupported }
        fun hold(s: RunningMenu.State) = rows(device, s).first { it.id == RunningMenu.Id.HOLD }
        assertFalse(hold(RunningMenu.State()).enabled)
        assertNull(hold(RunningMenu.State()).value)
        assertEquals("On", hold(RunningMenu.State(hold = true)).value)
        assertEquals("Off", hold(RunningMenu.State(hold = false)).value)
        assertTrue(hold(RunningMenu.State(hold = false)).enabled)
        assertFalse(hold(RunningMenu.State(hold = false, busy = true)).enabled)
    }

    @Test fun a68kDeviceListsOnlyItsHardware() {
        for (device in Device.entries.filter { it.runs68k }) {
            val ids = ids(device)
            assertEquals(device.id, device.has(Device.INFRARED_KEYBOARD), RunningMenu.Id.KEYBOARD in ids)
            // A row shows for hardware the device has, greyed where Frond doesn't run it.
            assertEquals(device.id, device.has(Device.MICROPHONE), RunningMenu.Id.MICROPHONE in ids)
            // The Tungsten W connects through its stock Network Preferences, so it has no Network row.
            assertEquals(device.id, device.has(Device.NETWORK) && device.id != "palm-tungsten-w", RunningMenu.Id.NETWORK in ids)
        }
    }

    // Hardware a device doesn't have isn't listed; what it has and Frond runs works, with no note.
    @Test fun absentHardwareIsHidden() {
        // These machines configure mobile data in the guest.
        val guestNetwork = setOf("palm-tungsten-w", "nokia-9300", "nokia-9300i", "nokia-9500")
        for (device in Device.entries) {
            val byId = rows(device, RunningMenu.State(keyboard = false, network = NetworkMode.DISABLED)).associateBy { it.id }
            assertEquals(device.id, device.has(Device.INFRARED_KEYBOARD), RunningMenu.Id.KEYBOARD in byId)
            assertEquals(device.id, device.has(Device.MICROPHONE), RunningMenu.Id.MICROPHONE in byId)
            assertEquals(device.id, device.has(Device.NETWORK) && device.id !in guestNetwork, RunningMenu.Id.NETWORK in byId)
            for (id in listOf(RunningMenu.Id.KEYBOARD, RunningMenu.Id.MICROPHONE, RunningMenu.Id.NETWORK))
                byId[id]?.let { assertEquals(device.id, it.enabled, it.note == null) }
        }
        assertFalse(RunningMenu.Id.MICROPHONE in ids(Device.TX))
        assertFalse(RunningMenu.Id.NETWORK in ids(Device.byId("palm-zire-31")!!))
        // Every device with infrared and no full keyboard of its own has the keyboard row, greyed where Frond doesn't run it.
        for (id in listOf("tapwave-zodiac-2", "hp-ipaq-rx1950", "palm-treo650", "palm-v")) {
            val row = rows(Device.byId(id)!!, RunningMenu.State(keyboard = false)).first { it.id == RunningMenu.Id.KEYBOARD }
            assertFalse(id, row.enabled)
            assertEquals(id, Device.HARDWARE_REASON, row.note)
        }
        for (id in listOf("sharp-zaurus-sl-c3000", "alphasmart-dana", "psion-revo", "psion-5mx", "oregon-osaris", "geofox-one", "hp-360lx"))
            assertFalse(id, RunningMenu.Id.KEYBOARD in ids(Device.byId(id)!!))
    }

    // A part the device has that Frond doesn't run yet is greyed with the reason, worded as on the desktop.
    @Test fun unsupportedIsGreyedWithReason() {
        val tg50 = Device.byId("sony-clie-tg50")!!.copy(holdSupported = false)
        val hold = rows(tg50, RunningMenu.State(hold = false)).first { it.id == RunningMenu.Id.HOLD }
        assertFalse(hold.enabled)
        assertEquals("Not emulated yet", hold.note)
        val keyboard = rows(Device.TX, RunningMenu.State(keyboard = false, beamOff = false)).first { it.id == RunningMenu.Id.KEYBOARD }
        assertFalse(keyboard.enabled)
        assertEquals("Infrared beaming is on", keyboard.note)
        val v = Device.byId("palm-v")!!
        assertTrue(v.has(Device.SERIAL_KEYBOARD) && !v.runs(Device.SERIAL_KEYBOARD))
        assertEquals("Not emulated yet", v.reasonFor(Device.SERIAL_KEYBOARD))
        assertEquals(null, Device.byId("palm-iiix")!!.reasonFor(Device.SERIAL_KEYBOARD))
        val zaurus = rows(Device.byId(Device.ZAURUS_ID)!!, RunningMenu.State(zaurusUpdateMode = false)).associateBy { it.id }
        assertEquals("Not supported yet", zaurus.getValue(RunningMenu.Id.SAVE_COPY).note)
        assertEquals("Not emulated yet", zaurus.getValue(RunningMenu.Id.HARD_RESET).note)
        assertEquals("This NAND has no update mode", zaurus.getValue(RunningMenu.Id.UPDATE_MODE).note)
    }

    @Test fun zaurusHasNoInfraredKeyboardOrNetworkRow() {
        val zaurus = Device.entries.filter { it.zaurus && !it.zaurusTosa }
        assertEquals(9, zaurus.size)
        for (device in zaurus) {
            val ids = rows(device, RunningMenu.State()).map { it.id }
            assertFalse(device.id, RunningMenu.Id.KEYBOARD in ids || RunningMenu.Id.NETWORK in ids)
            assertTrue(device.id, device.usb && !device.has(Device.NETWORK))
            val spitz = !device.zaurusCorgi && !device.zaurusPoodle
            assertEquals(device.id, spitz, device.serialAbsent)
            assertEquals(device.id, spitz, device.network)
        }
    }

    @Test fun keyboardNeedsTheCoreAndFreeInfraredPort() {
        val device = Device.entries.first { it.infraredKeyboard }
        fun row(s: RunningMenu.State) = rows(device, s).first { it.id == RunningMenu.Id.KEYBOARD }
        assertFalse(row(RunningMenu.State()).enabled)
        assertTrue(row(RunningMenu.State(keyboard = true)).enabled)
        assertEquals("On", row(RunningMenu.State(keyboard = true)).value)
        assertFalse(row(RunningMenu.State(keyboard = false, beamOff = false)).enabled)
    }

    @Test fun networkShowsItsModeOnceKnown() {
        val device = Device.entries.first { it.network && !it.zaurus }
        fun row(s: RunningMenu.State) = rows(device, s).first { it.id == RunningMenu.Id.NETWORK }
        assertFalse(row(RunningMenu.State()).enabled)
        assertEquals(NetworkMode.INTERNET.label, row(RunningMenu.State(network = NetworkMode.INTERNET)).value)
        assertTrue(row(RunningMenu.State(network = NetworkMode.INTERNET)).enabled)
    }

    @Test fun microphoneStates() {
        assertEquals("On", RunningMenu.microphoneValue("on"))
        assertEquals("On", RunningMenu.microphoneValue("pending"))
        assertEquals("Off", RunningMenu.microphoneValue("off"))
        assertEquals("Permission denied", RunningMenu.microphoneValue("off Permission denied"))
    }

    @Test fun onlyHardResetIsRedAndGroupsOnlyGrow() {
        for (device in Device.entries) {
            val rows = rows(device)
            assertEquals(listOf(RunningMenu.Id.HARD_RESET), rows.filter { it.destructive }.map { it.id })
            assertEquals(rows.map { it.group }.sorted(), rows.map { it.group })
        }
    }

    @Test fun screenshotNamesAreFileSafe() {
        assertEquals("Frond Palm TX 20261107-133000.png", RunningMenu.screenshotName("Palm TX", "20261107-133000"))
        assertEquals("Frond a_b 1.png", RunningMenu.screenshotName("a/b", "1"))
        assertEquals("Frond Dan's Palm_ 1.png", RunningMenu.screenshotName("Dan's Palm..", "1"))
        assertEquals("Frond a_b.c 1.png", RunningMenu.screenshotName("a...b.c", "1"))
        assertEquals("Frond Palm 1.png", RunningMenu.screenshotName(" ", "1"))
    }
}
