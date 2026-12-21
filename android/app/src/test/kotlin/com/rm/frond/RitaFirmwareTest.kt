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

class RitaFirmwareTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun stockSetsUseTheSameValidationAsTheNativeRunner() {
        val fixtures = listOf(
            listOf("sonyericsson-p800", "FROND_P800_IMAGES", "P800_R1C02_Cxc162001.pd1",
                "P800_R1C02_Cxc162001.pd2", "P800_R1B02_Cda162001_5.pd3"),
            listOf("sonyericsson-p900", "FROND_P900_IMAGES", "P900_R5A09_CXC162024.pd1",
                "P900_R5A07_CDA162003_1_img.pd2", "P900_R5A07_CDA162003_1_bin.pd3"),
            listOf("sonyericsson-p910", "FROND_P910_IMAGES", "P910i_R5B01_EU-EMEA-APAC_Symbian.bin",
                "EAST-EMEA_Rolf_File.bin", "EAST-EMEA_HU_RU_TR_PL_CS.bin"),
        )
        assumeTrue(fixtures.all { System.getenv(it[1]) != null })
        for ((id, variable, core, language, drive) in fixtures) {
            val source = File(checkNotNull(System.getenv(variable)))
            val set = RitaFirmware.Set(tmp.newFolder())
            assertEquals(id, P900FirmwareNative.detect(File(source, core).path))
            File(source, core).copyTo(set.core)
            File(source, language).copyTo(set.language)
            File(source, drive).copyTo(set.drive)
            assertNull(P900FirmwareNative.validate(id, set.directory.path, false))
            assertFalse(set.any)
            set.language.copyTo(set.core, overwrite = true)
            assertTrue(checkNotNull(P900FirmwareNative.validate(id, set.directory.path, false)).contains("language pack"))
            set.directory.deleteRecursively()
        }
    }

    @Test fun removalHonoursTheWriterLockAndRemovesTheActiveDirectory() {
        val root = tmp.root
        val set = RitaFirmware.Set(tmp.newFolder("set-abcdef"))
        for (image in listOf(set.core, set.language, set.drive)) image.writeText(image.name)
        val selection = File(root, "active-set").apply { writeText(set.directory.name) }
        checkNotNull(FileLocks.tryLock(File(root, "active-set.lock"))).use {
            assertEquals("The firmware set is in use. Try again.", RitaFirmware.remove(root))
            assertEquals(set.directory, RitaFirmware.active(root)?.directory)
        }
        assertNull(RitaFirmware.remove(root))
        assertFalse(selection.exists())
        assertFalse(set.directory.exists())
        assertNull(RitaFirmware.active(root))
    }
}
