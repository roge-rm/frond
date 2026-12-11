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

class TungstenRomTest {
    @get:Rule val tmp = TemporaryFolder()

    private fun firmware(path: String): File {
        val root = System.getenv("TUNGSTEN_FIRMWARE")
        assumeTrue("Set TUNGSTEN_FIRMWARE to the Palm firmware directory.", !root.isNullOrEmpty())
        return File(checkNotNull(root), path)
    }

    @Test fun sameSizeZipDoesNotMatchStock() {
        val fake = tmp.newFile("fake.split.zip")
        RandomAccessFile(fake, "rw").use {
            it.setLength(1948034)
            it.write(byteArrayOf(80, 75, 3, 4))
        }
        assertEquals(TungstenRom.Split.UNKNOWN, TungstenRom.identify(fake))
        assertNull(TungstenRom.preparePicked(fake, null) { true })
        assertEquals(1948034L, fake.length())
    }

    @Test fun stockSplitConvertsToNor() {
        val zip = firmware("Tungsten-T/Palm-TungstenT.split_.zip")
        val picked = zip.copyTo(File(tmp.root, "picked.bin"))
        assertEquals(TungstenRom.Split.TUNGSTEN_T, TungstenRom.identify(picked))
        assertEquals("This is Palm Tungsten T firmware. Choose Palm Tungsten T.",
            TungstenRom.preparePicked(picked, Device.ZIRE72) { true })
        assertEquals("The Palm Tungsten T isn't supported yet. Choose another device.", TungstenRom.preparePicked(picked, null) { false })
        assertNull(TungstenRom.preparePicked(picked, null) { true })
        assertEquals(8L shl 20, picked.length())
        assertFalse(File(picked.path + ".rom").exists())
        val device = checkNotNull(Device.byId(TungstenRom.deviceId))
        assertEquals(device, Firmware.detect(picked))
        assertNull(Firmware.check(device, picked, null))
    }

    @Test fun fastIsTheDefaultAndExactCanBeSelected() {
        val device = checkNotNull(Device.byId(TungstenRom.deviceId))
        val defaults = MachineSettings.defaults(device)
        assertEquals(Engine.FAST, defaults.engine)
        assertTrue(device.engineChoice)
        assertTrue(device.coreDefaultsFast)
        assertEquals(Engine.EXACT, MachineSettings.from(org.json.JSONObject().put("engine", "exact"), defaults).engine)
    }

    @Test fun earlySplitIsStillRejected() {
        val early = firmware("Tungsten-T/Palm-TungstenT_earlyOS.split_.zip")
        assertEquals("The early Tungsten T ROM is unsupported. Choose a later Tungsten T ROM.", TungstenRom.preparePicked(early, null) { true })
    }

    @Test fun t2SplitHasItsOwnFirmwareIdentity() {
        val zip = firmware("Tungsten-T2/Palm-TungstenT2.split_.zip")
        val picked = zip.copyTo(File(tmp.root, "t2.bin"))
        val t = checkNotNull(Device.byId(TungstenRom.deviceId))
        val t2 = checkNotNull(Device.byId(TungstenRom.t2DeviceId))
        assertEquals(TungstenRom.Split.TUNGSTEN_T2, TungstenRom.identify(picked))
        assertEquals("This is Palm Tungsten T2 firmware. Choose Palm Tungsten T2.",
            TungstenRom.preparePicked(picked, t) { true })
        assertNull(TungstenRom.preparePicked(picked, null) { it == t2.id })
        assertEquals(t2, Firmware.detect(picked))
        assertNull(Firmware.check(t2, picked, null))
    }
}
