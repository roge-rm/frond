package com.rm.frond

import java.io.File
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class FirmwareStoreTest {
    @get:Rule val temp = TemporaryFolder()

    @Test fun profilesAgree() {
        for (device in Device.entries) {
            if (device.rita || device.deviceEmulator || device.treo650) continue
            val expected = when {
                device.ipaq210 -> Firmware.IPAQ210_IMAGE.name
                device.clieSplit -> "firmware.zip"
                device.palmUpdater -> "updater.bin"
                device.singleNand -> "boot-nand.bin"
                else -> "nor.bin"
            }
            assertEquals(device.id, expected, FirmwareStore.primary(device.id))
            assertEquals(device.id, device.hasSecondaryNand && device.nandRequired, FirmwareStore.required(device.id))
        }
    }

    @Test fun pairedInstall() {
        val dir = temp.newFolder()
        val nor = File(dir, "nor.bin").apply { writeText("old") }
        val nand = File(dir, "nand.bin").apply { writeText("old") }
        val marker = File(dir, "any-firmware")
        File(dir, "nor.bin.new").writeText("new")
        assertFalse(FirmwareStore.install(Device.TX.id, dir.path, false, false, true))
        assertFalse(FirmwareStore.install(Device.TX.id, dir.path, false, true, true))
        assertEquals("old", nor.readText())
        assertEquals("old", nand.readText())
        assertFalse(marker.exists())
        File(dir, "nand.bin.new").writeText("new")
        assertTrue(FirmwareStore.install(Device.TX.id, dir.path, false, true, true))
        assertEquals("new", nor.readText())
        assertEquals("new", nand.readText())
        assertTrue(marker.isFile)
        File(dir, "nor.bin.new").writeText("optional")
        assertTrue(FirmwareStore.install(Device.E2.id, dir.path, false, false, false))
        assertEquals("optional", nor.readText())
        assertFalse(nand.exists())
        assertFalse(marker.exists())
    }
}
