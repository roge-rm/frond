package com.rm.frond

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test

class ClieHheAndroidTest {
    @Test fun profilesOfferOneArchiveAndTheControlsEachModelHas() {
        val clies = Device.entries.filter { it.clieHhe }
        assertEquals(setOf("sony-clie-ux40", "sony-clie-ux50", "sony-clie-th55", "sony-clie-vz90"),
            clies.map { it.id }.toSet())
        for (device in clies) {
            assertEquals(device.id, "Split ROM ZIP", device.firmwareLabel)
            assertFalse(device.id, device.hasSecondaryNand)
            assertTrue(device.id, device.headphonesSupported)
            assertEquals(device.id, Engine.FAST, device.defaultEngine)
            assertFalse(device.id, device.gdbServer)
            assertTrue(device.id, device.palmGuestServices)
            assertEquals(device.id, listOf(RunningSheets.Sheet.APPLICATIONS, RunningSheets.Sheet.CARD), RunningSheets.barSheets(device))
            assertEquals(device.id, device.usb, SyncProtocol.usbHotSync(device))
            assertEquals(device.id, device.id == "sony-clie-ux50", SyncProtocol.serialHotSync(device))
            assertFalse(device.id, SyncProtocol.startsFromBar(device))
            assertEquals(device.id, device.id in setOf("sony-clie-ux40", "sony-clie-ux50"), device.keyboardChoice)
            assertEquals(device.id, device.id == "sony-clie-th55", device.jogControls)
        }
        val th55 = checkNotNull(Device.byId("sony-clie-th55"))
        assertEquals(listOf(JogControls.SCREEN, JogControls.HIDDEN), th55.jogChoices)
    }

    @Test fun theTjsTakeOneArchiveWithoutTheOtherModelsControls() {
        for (id in listOf("sony-clie-tj25", "sony-clie-tj27", "sony-clie-tj35", "sony-clie-tj37")) {
            val tj = checkNotNull(Device.byId(id))
            assertEquals("Split ROM ZIP", tj.firmwareLabel)
            assertFalse(tj.hasSecondaryNand)
            assertEquals(id == "sony-clie-tj35" || id == "sony-clie-tj37", tj.headphonesSupported)
            assertFalse(tj.lowLatencyAudio)
            assertFalse(MachineRows.of(tj).audioPreview)
            assertFalse(tj.gdbServer)
            assertTrue(tj.coreDefaultsFast)
            assertEquals(Engine.FAST, tj.defaultEngine)
            assertTrue(tj.palmGuestServices)
            assertEquals(id == "sony-clie-tj27" || id == "sony-clie-tj37", tj.camera)
            assertEquals(id == "sony-clie-tj37", tj.networkWifiOnly)
            assertTrue(SyncProtocol.usbHotSync(tj))
            assertFalse(SyncProtocol.serialHotSync(tj))
        }
    }

    @Test fun theNxsTakeOneArchiveAndStartOnFast() {
        val all = Device.entries + stagedDeviceInventory
        for (id in listOf("sony-clie-nx60", "sony-clie-nx70v", "sony-clie-nx73v", "sony-clie-nx80v", "sony-clie-nz90")) {
            val nx = all.first { it.id == id }
            assertEquals("Split ROM ZIP", nx.firmwareLabel)
            assertFalse(id, nx.hasSecondaryNand)
            assertTrue(id, nx.headphonesSupported)
            assertTrue(id, nx.gdbServer)
            assertFalse(id, nx.coreDefaultsFast)
            assertEquals(id, Engine.FAST, nx.defaultEngine)
            assertTrue(id, SyncProtocol.usbHotSync(nx))
        }
    }

    @Test fun stockSplitArchivesIdentifyAndValidateThroughTheAndroidImporter() {
        val directory = System.getenv("CLIE_HHE_ARCHIVES")
        assumeTrue("Set CLIE_HHE_ARCHIVES to the Sony firmware archive folder.", !directory.isNullOrEmpty())
        val root = File(checkNotNull(directory))
        val filenames = mapOf(
            "CLIE-UX40/Sony-UX40.split_.zip" to "sony-clie-ux40",
            "CLIE-UX50/Sony-UX50.split_.zip" to "sony-clie-ux50",
            "CLIE-TH55/Sony-TH55E_early.split_.zip" to "sony-clie-th55",
            "CLIE-TH55/Sony-TH55U.split_.zip" to "sony-clie-th55",
            "CLIE-VZ90/Sony-VZ90.split_.zip" to "sony-clie-vz90",
            "CLIE-TJ25/Sony-TJ25.split_.zip" to "sony-clie-tj25",
            "CLIE-TJ27/Sony-TJ27.split_.zip" to "sony-clie-tj27",
            "CLIE-TJ35/Sony-TJ35.split_.zip" to "sony-clie-tj35",
            "CLIE-TJ37/Sony-TJ37.split_.zip" to "sony-clie-tj37",
        )
        for ((filename, id) in filenames) {
            val archive = File(root, filename)
            val device = checkNotNull(Device.byId(id))
            assertEquals(filename, device, Firmware.detect(archive))
            assertNull(filename, Firmware.check(device, archive, null))
            assertNotNull(filename, Firmware.check(device, archive, archive))
            assertNotNull(filename, Firmware.check(Device.E2, archive, null))
        }
        assertEquals(true, Firmware.clieHheBluetooth(File(root, "CLIE-TH55/Sony-TH55E_early.split_.zip")))
        assertEquals(false, Firmware.clieHheBluetooth(File(root, "CLIE-TH55/Sony-TH55U.split_.zip")))
        val old = File(root, "CLIE-TH55/Sony-TH55E.split_.zip")
        val th55 = checkNotNull(Device.byId("sony-clie-th55"))
        assertEquals(th55, Firmware.detect(old))
        assertNotNull(Firmware.check(th55, old, null))
        val unsupported = Firmware.Unsupported(true)
        assertNull(Firmware.check(th55, old, null, unsupported = unsupported))
        assertTrue(unsupported.used)
    }
}
