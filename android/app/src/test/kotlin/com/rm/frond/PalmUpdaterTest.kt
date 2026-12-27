package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assume.assumeTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class PalmUpdaterTest {
    @get:Rule val tmp = TemporaryFolder()

    private fun firmware(path: String): File {
        val root = System.getenv("FROND_DEVICE_IMAGES")
        val file = File("$root/Palm", path)
        assumeTrue("Set FROND_DEVICE_IMAGES for the stock updaters.", !root.isNullOrEmpty() && file.isFile)
        return file
    }
    private val t5 = checkNotNull(Device.byId("palm-tungsten-t5"))

    @Test fun stockUpdaterIsTheT5s() {
        val zip = firmware("Tungsten-T5/Tungsten_T5_1_1_Updater.zip")
        assertEquals(t5, Firmware.detect(zip))
        assertNull(PalmUpdater.rejection(zip, null))
        assertNull(PalmUpdater.rejection(zip, t5))
        assertNull(Firmware.check(t5, zip, null))
        assertEquals("This firmware is for the Palm Tungsten T5. Choose Palm Tungsten T5.", PalmUpdater.rejection(zip, Device.TX))
        assertEquals("The Palm Tungsten T5 takes one firmware updater.", Firmware.check(t5, zip, zip))
    }

    @Test fun stockUpdaterIsTheLifeDrives() {
        val zip = firmware("LifeDrive/LifeDrive_Update_2_0_EFIGS_win.zip")
        val lifeDrive = checkNotNull(Device.byId("palm-lifedrive"))
        assertEquals(lifeDrive, Firmware.detect(zip))
        assertNull(PalmUpdater.rejection(zip, null))
        assertNull(Firmware.check(lifeDrive, zip, null))
        assertNotNull(Firmware.check(t5, zip, null))
    }

    @Test fun otherFilesAreRefused() {
        val cut = tmp.newFile("cut.zip").apply { writeBytes(byteArrayOf(80, 75, 3, 4, 0, 0, 0, 0)) }
        assertNull(PalmUpdater.inspect(cut, true))
        assertEquals("Choose Palm's Tungsten T5 1.1 updater, the ZIP or the EXE.", Firmware.check(t5, cut, null))
    }
}
