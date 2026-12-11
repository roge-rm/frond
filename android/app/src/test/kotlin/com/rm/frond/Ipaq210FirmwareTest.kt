package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.RandomAccessFile

class Ipaq210FirmwareTest {
    @get:Rule val tmp = TemporaryFolder()
    private val device get() = checkNotNull(Device.byId("hp-ipaq-210"))

    @Test fun pickerTakesOneUpdate() {
        assertTrue(device in Device.shown)
        assertEquals("Firmware image (HPImage.bin)", device.firmwareLabel)
        assertFalse(device.hasSecondaryNand)
        assertEquals(listOf("--device", "hp-ipaq-210"), device.coreFlags)
        assertEquals(Firmware.IPAQ210_IMAGE.bytes, Firmware.pickLimit(device))
        assertTrue(Firmware.pickLimit(null) >= Firmware.IPAQ210_IMAGE.bytes)
    }

    @Test fun headerAloneIsEnoughToDetectButCannotBeImported() {
        val file = tmp.newFile("HPImage.bin")
        RandomAccessFile(file, "rw").use {
            it.setLength(Firmware.IPAQ210_IMAGE.bytes)
            it.write(byteArrayOf(1, 1, 3, 0))
            it.writeBytes("HMIT")
        }
        val unsupported = Firmware.Unsupported(true)
        assertEquals(device, Firmware.detect(file))
        assertEquals("This is an HP iPAQ 210 update. Choose HP iPAQ 210.", Firmware.check(Device.TX, file, null))
        assertEquals("HPImage.bin doesn't match the supported HP iPAQ 210 update.", Firmware.check(device, file, null, unsupported = unsupported))
        assertFalse(unsupported.used)
    }

    @Test fun archiveGivesExtractionMessage() {
        val archive = tmp.newFile("WM6.0.rar").apply { writeBytes(byteArrayOf(0x52, 0x61, 0x72, 0x21, 0x1a, 7)) }
        assertEquals("Extract HPImage.bin from the iPAQ 210 firmware archive first.", Firmware.check(device, archive, null))
        assertFalse(Firmware.ready(device, archive, File(tmp.root, "nand.bin")))
    }

    @Test fun stockExtractedUpdateIsAccepted() {
        val path = System.getenv("IPAQ210_HPIMAGE")
        assumeTrue("Set IPAQ210_HPIMAGE to the extracted stock HPImage.bin.", !path.isNullOrEmpty())
        val image = File(checkNotNull(path))
        assertEquals(device, Firmware.detect(image))
        assertNull(Firmware.check(device, image, null))
        assertTrue(Firmware.ready(device, image, File(tmp.root, "nand.bin")))
        assertEquals("The HP iPAQ 210 takes one firmware image.", Firmware.check(device, image, image))
    }
}
