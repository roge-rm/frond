package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class Rx5915FirmwareTest {
    @get:Rule val tmp = TemporaryFolder()

    private val device = Device.byId("hp-ipaq-rx5915")!!

    @Test fun offered() {
        assertTrue(stagedFirmwareDevices.none { it.id == device.id })
        assertTrue(Device.shown.any { it.id == device.id })
        assertTrue(device.installsToCard && device.headphonesSupported && !device.hasSecondaryNand && !device.gdbServer)
        assertEquals(Engine.FAST, device.defaultEngine)
        assertEquals("Firmware image (DSK1 dump)", device.firmwareLabel)
        assertTrue(!RunningSheets.internalFiles(device))
        assertEquals(SyncProtocol.ACTIVE_SYNC, SyncProtocol.forDevice(device))
        assertTrue(Firmware.pickLimit(device) > 50_282_496)
    }

    @Test fun languageKept() {
        val english = MachineSettings(romLanguage = "english")
        assertEquals("english", english.forDevice(device, device).romLanguage)
        assertEquals("", english.forDevice(device, Device.byId("hp-ipaq-rx1950")!!).romLanguage)
    }

    // An import has no settings, so the language comes from the "rom-language english" its session records.
    @Test fun importKeepsRecordedLanguage() {
        fun put(n: Long, bytes: Int) = ByteArray(bytes) { (n shr 8 * it).toByte() }
        fun session(device: String, metadata: String): java.io.File {
            val nor = ByteArray(4096) { 1 }
            val body = java.io.ByteArrayOutputStream()
            java.util.zip.DeflaterOutputStream(body).use { it.write(metadata.toByteArray()); it.write(nor) }
            return tmp.newFile().also {
                it.writeBytes(put(0x19800819, 4) + put(9, 4) + device.toByteArray().copyOf(32) + ByteArray(8) +
                    put(metadata.length.toLong(), 8) + put(nor.size.toLong(), 8) + ByteArray(24) + put(0, 4) + body.toByteArray())
            }
        }
        val english = "saved-at 1\nloader-language 1036\nrom-language english\n"
        val imported = Sessions.importedSettings(session(device.id, english), device)
        assertEquals(MachineSettings.defaults(device).copy(romLanguage = "english"), imported)
        assertEquals(MachineSettings.defaults(device), Sessions.importedSettings(session(device.id, "saved-at 1\n"), device))
        val rx1950 = Device.byId("hp-ipaq-rx1950")!!
        assertEquals(MachineSettings.defaults(rx1950), Sessions.importedSettings(session(rx1950.id, english), rx1950))
    }

    // FROND_RX5915_DUMP names a dsk1-raw.bin. Skips without it.
    @Test fun dumpAccepted() {
        val path = System.getenv("FROND_RX5915_DUMP")
        org.junit.Assume.assumeTrue(path != null)
        val dump = java.io.File(path!!)
        assertEquals(device, Firmware.detect(dump))
        assertTrue(Firmware.ready(device, dump, tmp.root.resolve("none")))
        assertNull(Firmware.check(device, dump, null))
        assertEquals("The HP iPAQ rx5915 takes one firmware image.", Firmware.check(device, dump, tmp.newFile()))
        assertEquals("This is an HP iPAQ rx5915 ROM (French). Choose HP iPAQ rx5915.",
            Firmware.check(Device.byId("hp-ipaq-210")!!, dump, null))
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
