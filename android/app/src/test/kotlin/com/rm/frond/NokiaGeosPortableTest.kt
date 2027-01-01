package com.rm.frond

import java.io.ByteArrayOutputStream
import java.io.File
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class NokiaGeosPortableTest {
    @get:Rule val temp = TemporaryFolder()
    private val page = "cards/fax-ABc123.tif"
    private val tiff = byteArrayOf(73, 73, 42, 0, 8, 0, 0, 0)

    @Test fun duplicateAndRoundTrip() {
        for (id in listOf("nokia-9000", "nokia-9000i", "nokia-9110", "nokia-9110i")) {
            val device = checkNotNull(Device.byId(id))
            val dir = temp.newFolder(id)
            File(dir, "cards").mkdir()
            File(dir, page).writeBytes(tiff)
            File(dir, "cards/eeprom").writeBytes(ByteArray(128))
            File(dir, NokiaGeosMmc.IMAGE).writeBytes(ByteArray(16384))
            val fresh = File(temp.root, "$id-new")
            assertNull(copyMachine(dir, fresh, Long.MAX_VALUE, device = device))
            assertEquals(device.nokiaGeosMmc, File(fresh, NokiaGeosMmc.IMAGE).exists())
            assertArrayEquals(tiff, File(fresh, page).readBytes())

            File(dir, "session.frond").writeText("guest")
            if (device.nokiaGeosMmc) {
                File(dir, "sd.frondsd").writeText("card")
                File(dir, "slot.json").writeText("stale")
            }
            val saved = File(temp.root, "$id-saved")
            assertNull(copyMachine(dir, saved, Long.MAX_VALUE, device = device))
            val bytes = ByteArrayOutputStream()
            zipPackable(dir, bytes, device = device)
            val imported = temp.newFolder("$id-import")
            assertTrue(unzipPackable(bytes.toByteArray().inputStream(), imported))
            val backup = ByteArrayOutputStream()
            zipPackable(dir, backup, bulk = true, device = device)
            val restored = temp.newFolder("$id-restored")
            assertTrue(unzipPackable(backup.toByteArray().inputStream(), restored, bulk = true))
            for (folder in listOf(saved, imported, restored)) {
                assertFalse(File(folder, "cards/eeprom").exists())
                assertTrue(geosPagesValid(folder, id))
                assertArrayEquals(tiff, File(folder, page).readBytes())
                assertFalse(File(folder, NokiaGeosMmc.IMAGE).exists())
                assertFalse(File(folder, "slot.json").exists())
                if (device.nokiaGeosMmc) assertEquals("card", File(folder, "sd.frondsd").readText())
            }
        }
    }

    @Test fun invalidFilesStayOut() {
        val device = checkNotNull(Device.byId("nokia-9110"))
        val dir = temp.newFolder()
        val copy = File(temp.root, "copy")
        File(dir, NokiaGeosMmc.IMAGE).writeText("bad")
        assertNotNull(copyMachine(dir, copy, Long.MAX_VALUE, device = device))
        File(dir, NokiaGeosMmc.IMAGE).delete()
        File(dir, "cards").mkdir()
        File(dir, page).writeText("invalid page")
        assertFalse(geosPagesValid(dir, device.id))
        assertNotNull(copyMachine(dir, copy, Long.MAX_VALUE, device = device))
        assertNotNull(exportPackable(dir, { ByteArrayOutputStream() }, {}, device = device))
        assertFalse(copy.exists())
    }
}
