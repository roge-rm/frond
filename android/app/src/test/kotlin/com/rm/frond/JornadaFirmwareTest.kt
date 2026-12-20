package com.rm.frond

import java.io.File
import java.io.RandomAccessFile
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class JornadaFirmwareTest {
    @get:Rule val temporary = TemporaryFolder()

    private fun device(id: String) = checkNotNull(Device.byId(id))

    @Test fun truncatedDumpsGiveTheModelSpecificError() {
        val path = temporary.newFile()
        RandomAccessFile(path, "rw").use {
            it.writeInt(Integer.reverseBytes(0xea0003fe.toInt()))
            it.seek(0x40)
            it.writeBytes("ECEC")
            it.writeInt(Integer.reverseBytes(0x81666f4c.toInt()))
        }
        assertEquals(JornadaFirmwareNative.Status.WRONG_SIZE_720, JornadaFirmwareNative.inspect(path))
        assertEquals("The HP Jornada 720/728 needs the full 32 MiB flash image.",
            Firmware.check(device("hp-jornada-728"), path, null, unsupported = Firmware.Unsupported(true)))
        assertNull(Firmware.detect(path))
        // Readiness checks for other machines don't read the image as a Jornada one.
        assertNotEquals("The HP Jornada 720/728 needs the full 32 MiB flash image.",
            Firmware.check(device("palm-tx"), path, null, stored = true))

        RandomAccessFile(path, "rw").use {
            it.seek(0x40)
            it.writeInt(Integer.reverseBytes(0x216f031d))
        }
        assertEquals(JornadaFirmwareNative.Status.WRONG_SIZE_820, JornadaFirmwareNative.inspect(path))
        assertEquals("The HP Jornada 820 ROM dump needs to be 15,680,824 bytes.",
            Firmware.check(device(JornadaFirmwareNative.J820), path, null, unsupported = Firmware.Unsupported(true)))
        assertNull(Firmware.detect(path))
    }

    @Test fun stockDumpsAndArchiveUseTheSharedContentInspectors() {
        val paths = listOf("JORNADA_720_ROM", "JORNADA_720_ZIP", "JORNADA_820_ROM").map { System.getenv(it) }
        assumeTrue("Set JORNADA_720_ROM, JORNADA_720_ZIP and JORNADA_820_ROM to the private images.",
            paths.all { !it.isNullOrEmpty() })
        val (raw720, zip720, raw820) = paths.map { File(checkNotNull(it)) }
        for (path in listOf(raw720, zip720)) {
            assertEquals(JornadaFirmwareNative.Status.ACCEPTED_720, JornadaFirmwareNative.inspect(path))
            assertEquals(device(JornadaFirmwareNative.J720), Firmware.detect(path))
            assertNull(Firmware.check(device("hp-jornada-728"), path, null))
            assertEquals("This firmware is for the HP Jornada 720/728.",
                Firmware.check(device(JornadaFirmwareNative.J820), path, null))
        }
        assertEquals(JornadaFirmwareNative.Status.ACCEPTED_820, JornadaFirmwareNative.inspect(raw820))
        assertEquals(device(JornadaFirmwareNative.J820), Firmware.detect(raw820))
        assertNull(Firmware.check(device(JornadaFirmwareNative.J820), raw820, null))
        val j728 = device("hp-jornada-728")
        assertEquals("This firmware is for the HP Jornada 820.", Firmware.check(j728, raw820, null))

        val installed = temporary.newFile()
        val noNand = File(temporary.root, "absent-nand.bin")
        zip720.copyTo(installed, overwrite = true)
        assertTrue(Firmware.ready(j728, installed, noNand))
        assertTrue(Firmware.ready(j728, installed, noNand))
        installed.writeBytes(byteArrayOf(0x50, 0x4b, 3, 4))
        assertFalse(Firmware.ready(j728, installed, noNand))
    }
}
