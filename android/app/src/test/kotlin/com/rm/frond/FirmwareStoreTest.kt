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

    @Test fun be300Pair() {
        val id = "casio-be300"
        val device = (Device.entries + stagedFirmwareDevices).first { it.id == id }
        assertTrue(device.nandRequired && FirmwareStore.required(id))
        assertNotNull(Firmware.check(device, temp.newFile(), null))
        val dir = System.getenv("BE300_DIR") ?: return
        val boot = File(dir, "bootrom.bin")
        val nand = File(dir, "All_nand_300.bin")
        assertNull(Firmware.check(device, boot, nand))
        assertNotNull(Firmware.check(device, boot, File(dir, "300.bin"), true))
        assertNotNull(Firmware.check(device, boot, File(dir, "All_nand_Net.bin"), true))
        val folder = temp.newFolder()
        boot.copyTo(File(folder, "nor.bin.new"))
        nand.copyTo(File(folder, "nand.bin.new"))
        assertTrue(FirmwareStore.install(id, folder.path, false, true, false))
        assertNull(Firmware.check(device, File(folder, "nor.bin"), File(folder, "nand.bin")))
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
