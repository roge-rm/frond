package com.rm.frond

import kotlinx.coroutines.runBlocking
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

    @Test fun importValidatesReplacesAndChecksTheActiveSetAgain() = runBlocking {
        val folder = System.getenv("FROND_P900_IMAGES")
        assumeTrue(folder != null)
        val source = File(checkNotNull(folder))
        val picks = listOf("P900_R5A09_CXC162024.pd1", "P900_R5A07_CDA162003_1_img.pd2",
            "P900_R5A07_CDA162003_1_bin.pd3").map { File(source, it) }
        val device = checkNotNull(Device.byId("sonyericsson-p900"))
        val language = picks[1]
        val drive = picks[2]
        val choosePhone = "Choose the P-series phone first, then add its core, language pack and C: drive image."
        assertEquals(choosePhone, P900FirmwareNative.rejection(language.path, false, false))
        assertEquals(choosePhone, P900FirmwareNative.rejection(drive.path, false, false))
        suspend fun install(files: List<File> = picks, confirm: suspend () -> Boolean = { error("Unexpected confirmation") }) =
            RitaFirmware.import(tmp.root, device, files, false, { it.name }, File::inputStream, confirm)

        val invalid = install(listOf(language, language, drive))
        assertTrue(checkNotNull(invalid).contains("language pack"))
        assertTrue(tmp.root.listFiles().orEmpty().isEmpty())

        assertNull(install())
        val first = checkNotNull(RitaFirmware.active(tmp.root))
        assertTrue(first.complete)
        val orphan = tmp.newFolder("set-orphan")
        val other = tmp.newFolder("set-abcdef-extra")
        assertNull(install { true })
        assertFalse(first.directory.exists())
        assertFalse(orphan.exists())
        assertTrue(other.isDirectory)

        val replacement = checkNotNull(RitaFirmware.active(tmp.root))
        assertTrue(replacement.complete)
        val result = install {
            assertNull(install { true })
            true
        }
        assertEquals(RitaFirmware.IN_USE, result)
        val active = checkNotNull(RitaFirmware.active(tmp.root))
        assertTrue(active.complete)
        assertFalse(replacement.directory.exists())
        assertEquals(setOf(active.directory, other), tmp.root.listFiles().orEmpty().filter { it.isDirectory }.toSet())
    }

    @Test fun selectorRejectsLinksAndChecksFamily() {
        val target = tmp.root
        val set = RitaFirmware.Set(tmp.newFolder("set-x1ABc2"))
        for (image in listOf(set.core, set.language, set.drive)) image.writeText(image.name)
        assertEquals(32L shl 20, RitaFirmware.LIMIT)
        assertEquals(40L shl 20, FirmwareStore.ritaLimit("nokia-s80-flash"))
        assertTrue(FirmwareStore.ritaActivate(target.path, set.directory.name, "nokia-s80-flash"))
        assertEquals(set.directory, RitaFirmware.active(target, "nokia-s80-flash")?.directory)
        val selection = File(target, "active-set")
        selection.appendText("\n")
        assertNull(RitaFirmware.active(target))
        selection.writeText(set.directory.name)
        val outside = tmp.newFile("outside")
        outside.writeText("keep")
        assertTrue(set.core.delete())
        java.nio.file.Files.createSymbolicLink(set.core.toPath(), outside.toPath())
        assertNull(RitaFirmware.active(target, "nokia-s80-flash"))
        assertFalse(FirmwareStore.ritaActivate(target.path, set.directory.name, "nokia-s80-flash"))
        assertNull(RitaFirmware.remove(target))
        assertEquals("keep", outside.readText())
    }

    @Test fun nokiaE90RejectsUnrelatedFilesEvenWithOtherFirmwareAllowed() = runBlocking {
        val device = checkNotNull(Device.byId("nokia-e90"))
        assertEquals(96L shl 20, Firmware.pickLimit(device))
        val file = tmp.newFile("wrong.c00").apply { writeText("wrong") }
        val error = RitaFirmware.import(tmp.root, device, listOf(file, null, null), true,
            { it.name }, File::inputStream, { error("Unexpected confirmation") })
        assertTrue(checkNotNull(error).contains("Nokia E90"))
        assertNull(RitaFirmware.active(tmp.root, device.cohort))
    }

    @Test fun nokiaE90OrdersTheFilesAndKeepsThePreviousSetOnFailure() = runBlocking {
        val old = System.getenv("FROND_NOKIA_E90_IMAGES")
        val newer = System.getenv("FROND_NOKIA_E90_400_IMAGES")
        assumeTrue(old != null && newer != null)
        val device = checkNotNull(Device.byId("nokia-e90"))
        suspend fun install(files: List<File?>) = RitaFirmware.import(tmp.root, device, files, false,
            { it.name }, File::inputStream, { true })
        val oldPack = File(old, "ra6_300.34.84_prd.v16")
        assertNull(install(listOf(File(old, "ra6_300.34.84_prd.c00"), oldPack, File(old, "ra6_300.34.84.01U"))))
        val first = checkNotNull(RitaFirmware.active(tmp.root, device.cohort))
        val core = File(newer, "ra6_400.34.93_prd.c00")
        val pack = File(newer, "ra6_400.34.93_prd.v15")
        val user = File(newer, "ra6_400.34.93.01U")
        for (file in listOf(core, pack, user)) assertEquals(device.id, P900FirmwareNative.detectNokia(file.path))
        assertTrue(checkNotNull(install(listOf(core, oldPack, user))).contains("language pack"))
        assertEquals(first.directory, RitaFirmware.active(tmp.root, device.cohort)?.directory)
        assertNull(install(listOf(pack, user, core)))
        val set = checkNotNull(RitaFirmware.active(tmp.root, device.cohort))
        assertFalse(first.directory.exists())
        assertEquals(listOf(core.length(), pack.length(), user.length()),
            listOf(set.core.length(), set.language.length(), set.drive.length()))
        assertEquals(listOf(set.core.path, "--nokia-language", set.language.path, "--nokia-user", set.drive.path),
            set.arguments)
    }

    @Test fun nokia9300UsesTheSameImportAndLaunchFiles() = checkNokia("nokia-9300", "FROND_NOKIA_9300_IMAGES", "RAE6n5221")

    @Test fun nokia9500UsesTheSameImportAndLaunchFiles() = checkNokia("nokia-9500", "FROND_NOKIA_9500_IMAGES", "RA2n6270")

    @Test fun nokia9300iUsesTheSameImportAndLaunchFiles() = checkNokia("nokia-9300i", "FROND_NOKIA_9300I_IMAGES", "RA8n6270")

    private fun checkNokia(id: String, imageFolder: String, stem: String) = runBlocking {
        val folder = System.getenv(imageFolder)
        assumeTrue(folder != null)
        val source = File(checkNotNull(folder))
        val files = listOf("c01", "l18", "u18").map { File(source, "$stem.$it") }
        val device = checkNotNull(Device.byId(id))
        assertTrue(files[0].length() <= Firmware.pickLimit(device))
        assertEquals(device.id, P900FirmwareNative.detectNokia(files[0].path))
        val rejected = RitaFirmware.import(tmp.root, device, listOf(files[0], null, files[2]), false,
            { it.name }, File::inputStream, { error("Unexpected confirmation") })
        assertTrue(checkNotNull(rejected).contains("language pack"))
        val other = checkNotNull(Device.byId(if (id == "nokia-9500") "nokia-9300i" else "nokia-9500"))
        val wrong = RitaFirmware.import(tmp.root, other, files, false,
            { it.name }, File::inputStream, { error("Unexpected confirmation") })
        assertTrue(checkNotNull(wrong).contains("another Nokia"))
        assertEquals(id == "nokia-9500", device.camera)
        if (id == "nokia-9300i") {
            assertTrue(device in Device.shown)
            assertTrue(device.coreDefaultsFast && device.folds && device.splitFirmware && device.hardResetWorks)
            assertTrue(device.bluetooth && device.infrared && device.usbNetwork)
            assertEquals(SyncProtocol.PC_LINK, SyncProtocol.forDevice(device))
            assertEquals("MMC", device.cardLabel)
        }
        assertNull(RitaFirmware.import(tmp.root, device, files, false,
            { it.name }, File::inputStream, { error("Unexpected confirmation") }))
        val set = checkNotNull(RitaFirmware.active(tmp.root, device.cohort))
        assertTrue(set.complete)
        assertEquals(listOf(set.core.path, "--nokia-language", set.language.path, "--nokia-user", set.drive.path),
            set.arguments)
    }

    @Test fun removalHonoursTheWriterLockAndRemovesTheActiveDirectory() {
        val root = tmp.root
        val set = RitaFirmware.Set(tmp.newFolder("set-abcdef"))
        for (image in listOf(set.core, set.language, set.drive)) image.writeText(image.name)
        val orphan = tmp.newFolder("set-orphan")
        val selection = File(root, "active-set").apply { writeText(set.directory.name) }
        checkNotNull(FileLocks.tryLock(File(root, "active-set.lock"))).use {
            assertEquals("The firmware set is in use. Try again.", RitaFirmware.remove(root))
            assertEquals(set.directory, RitaFirmware.active(root)?.directory)
        }
        assertNull(RitaFirmware.remove(root))
        assertFalse(selection.exists())
        assertFalse(set.directory.exists())
        assertFalse(orphan.exists())
        assertNull(RitaFirmware.active(root))
    }
}
