package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class Rx5915FirmwareTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun listedGreyed() {
        assertTrue(stagedFirmwareDevices.any { it.id == "hp-ipaq-rx5915" })
        assertTrue(Device.shown.none { it.id == "hp-ipaq-rx5915" })
    }

    // A made-up root store: one FAT partition at sector 10, formatted by M-Systems' driver.
    @Test fun fileStoreRefused() {
        val disk = ByteArray(11 * 512)
        disk[0x1c2] = 0x04
        disk[0x1c6] = 10
        disk[510] = 0x55
        disk[511] = 0xaa.toByte()
        "MSystems".toByteArray().copyInto(disk, 10 * 512 + 3)
        "TFAT16".toByteArray().copyInto(disk, 10 * 512 + 54)
        val file = tmp.newFile().also { it.writeBytes(disk) }
        val message = "This is the HP iPAQ rx5915's root store (DSK3), not its ROM. Choose the DSK1 dump."
        assertEquals(message, Rx5915FirmwareNative.rejection(file.path, true, false))
        // With no device chosen too, but not while another device is being checked.
        assertEquals(message, Rx5915FirmwareNative.rejection(file.path, false, true))
        assertNull(Rx5915FirmwareNative.rejection(file.path, false, false))
    }
}
