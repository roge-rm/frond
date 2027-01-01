package com.rm.frond

import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.CRC32

class SessionsLayoutTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun siboPortableSessionRetainsSsdImagesAndSlots() {
        val source = tmp.newFolder("sibo-source")
        val cards = File(source, "cards").apply { mkdir() }
        File(source, "session.frond").writeText("session")
        File(cards, "Work pack.frondssd").writeText("pack")
        File(cards, "Work pack.frondssd.bak").writeText("backup")
        File(cards, "slot-b").writeText("Work pack.frondssd\n")
        val eeprom = ByteArray(128) { 0x17 }
        File(cards, "eeprom").writeBytes(eeprom)
        File(cards, "Work pack.frondssd.lock").writeText("lock")
        val zip = ByteArrayOutputStream().also { zipPackable(source, it) }.toByteArray()
        val restored = tmp.newFolder("sibo-restored")
        assertTrue(unzipPackable(ByteArrayInputStream(zip), restored))
        assertEquals("pack", File(restored, "cards/Work pack.frondssd").readText())
        assertEquals("backup", File(restored, "cards/Work pack.frondssd.bak").readText())
        assertEquals("Work pack.frondssd\n", File(restored, "cards/slot-b").readText())
        assertFalse(File(restored, "cards/Work pack.frondssd.lock").exists())
        assertArrayEquals(eeprom, File(restored, "cards/eeprom").readBytes())
        assertTrue(Device.byId("psion-3a")!!.sibo)
        val pocketBook = Device.byId("acorn-pocket-book-2")!!
        assertEquals(Engine.EXACT, pocketBook.defaultEngine)
        assertTrue(pocketBook.hardResetWorks && pocketBook.serialPrinter)
        assertEquals(listOf(RunningSheets.Sheet.CARD), RunningSheets.barSheets(pocketBook))
    }

    @Test fun siboAccessoriesUseExactImageSizesAndSupportedDevices() {
        val size = SiboAccessories.LINK_BYTES.toInt()
        val rom = ByteArray(size) { it.toByte() }
        val source = tmp.newFolder("sibo-link-source")
        File(source, "session.frond").writeText("session")
        val cards = File(source, "cards").apply { mkdir() }
        val file = File(cards, SiboAccessories.LINK_FILE)
        file.writeBytes(SiboAccessories.readImage(ByteArrayInputStream(rom), size, "invalid ROM"))
        val zip = ByteArrayOutputStream().also { zipPackable(source, it) }.toByteArray()
        val restored = tmp.newFolder("sibo-link-restored")
        assertTrue(unzipPackable(ByteArrayInputStream(zip), restored))
        assertArrayEquals(rom, File(restored, "cards/${SiboAccessories.LINK_FILE}").readBytes())
        for (wrong in listOf(size - 1, size + 1)) {
            val failure = runCatching {
                SiboAccessories.readImage(ByteArrayInputStream(ByteArray(wrong)), size, "invalid ROM")
            }.exceptionOrNull()
            assertEquals("invalid ROM", failure?.message)
        }

        val picks = SiboAccessories.Picks(link = "link", spell = "spell")
        assertEquals(picks, picks.forDevice(Device.byId("acorn-pocket-book")!!))
        assertEquals(picks.copy(spell = null), picks.forDevice(Device.byId("psion-3")!!))
        assertTrue(picks.forDevice(Device.byId("psion-siena")!!).empty)
    }

    @Test fun threeFaxRomAndCompletedPagesSurvivePortableCopy() {
        val source = tmp.newFolder("fax-source")
        File(source, "session.frond").writeText("session")
        val cards = File(source, "cards").apply { mkdir() }
        val rom = ByteArray(SiboAccessories.FAX_BYTES.toInt()) { it.toByte() }
        File(cards, SiboAccessories.FAX_FILE).writeBytes(rom)
        File(cards, "fax-AbCd42.tif").writeText("page")
        File(cards, ".frond-fax-AbCd42").writeText("unfinished")
        val zip = ByteArrayOutputStream().also { zipPackable(source, it) }.toByteArray()
        val restored = tmp.newFolder("fax-restored")
        assertTrue(unzipPackable(ByteArrayInputStream(zip), restored))
        assertArrayEquals(rom, File(restored, "cards/${SiboAccessories.FAX_FILE}").readBytes())
        assertEquals("page", File(restored, "cards/fax-AbCd42.tif").readText())
        assertFalse(File(restored, "cards/.frond-fax-AbCd42").exists())

        val picks = SiboAccessories.Picks(fax = "fax")
        assertEquals(picks, picks.forDevice(Device.byId("psion-3a")!!))
        assertTrue(picks.forDevice(Device.byId("psion-3")!!).empty)
    }

    @Test fun originalSiboModelsUseMonoScreensAndTheirOwnRamAndKeys() {
        val series3 = Device.byId("psion-3")!!
        val pocketBook = Device.byId("acorn-pocket-book")!!
        for (device in listOf(series3, pocketBook)) {
            assertTrue(device.asic1Sibo && device.sibo && device.serialPort)
            assertFalse(device.infrared || device.microphone)
            assertEquals(240, device.width)
            assertEquals(80, device.height)
            assertEquals(512L shl 10, siboFirmware.getValue(device.id).bytes)
        }
        assertEquals(listOf(0, 128, 256), series3.siboRamSizes)
        assertEquals(listOf(0, 256), pocketBook.siboRamSizes)
        assertEquals(128, MachineSettings.from(MachineSettings(siboRamKib = 128).json()).siboRamKib)
        assertEquals(listOf(
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_SLASH, shift = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_9, shift = true),
        ), SiboKeys.forText("?(", asic1 = true))
    }

    @Test fun infraredSiboModelsHaveTheirOriginalRomAndRamSizes() {
        val siena = Device.byId("psion-siena")!!
        assertEquals(1L shl 20, siboFirmware.getValue(siena.id).bytes)
        assertEquals(listOf(0, 512, 1024), siena.siboRamSizes)
        assertTrue(siena.infrared)
        for (id in listOf("psion-3c", "psion-3mx")) {
            val device = Device.byId(id)!!
            assertEquals(2L shl 20, siboFirmware.getValue(id).bytes)
            assertEquals(listOf(0, 1024, 2048), device.siboRamSizes)
            assertTrue(device.infrared)
        }
    }

    @Test fun workaboutsHaveTheirOwnRomRamAndInput() {
        val original = Device.byId("psion-workabout")!!
        val mx = Device.byId("psion-workabout-mx")!!
        assertTrue(original.workabout && original.sibo && mx.workabout && mx.sibo)
        assertTrue(!original.infrared && mx.infrared)
        assertEquals(listOf(0, 256, 512, 1024), original.siboRamSizes)
        assertEquals(listOf(0, 2048), mx.siboRamSizes)
        for (device in listOf(original, mx)) assertEquals(2L shl 20, siboFirmware.getValue(device.id).bytes)
        assertEquals(listOf(
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_0, shift = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_NUMPAD_ADD, shift = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_NUMPAD_MULTIPLY, shift = true),
        ), SiboKeys.forWorkaboutText(";=:"))
        assertEquals(listOf(
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_MINUS, shift = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_SLASH, shift = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_PERIOD, shift = true),
        ), SiboKeys.forWorkaboutText("+*,", laser = true))
        val laser = MachineSettings.from(MachineSettings(workaboutSerial = "laser").json())
        assertEquals("laser", laser.workaboutSerialFor(original))
        assertEquals("", laser.workaboutSerialFor(mx))
        assertEquals("", laser.forDevice(original, mx).workaboutSerial)
    }

    @Test fun siboSoftKeyboardUsesItsOwnShiftAndPsionLayers() {
        assertEquals(listOf(
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_8, shift = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_EQUALS, shift = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_SEMICOLON),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_9, fn = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_5, fn = true),
        ), SiboKeys.forText("?=*[’"))
    }

    @Test fun pocketBook2SwapsTheApostropheAndCaret() {
        assertTrue(Device.byId("acorn-pocket-book-2")!!.pocketBook2 && !Device.byId("psion-3a")!!.pocketBook2)
        val apostrophe = PalmKeys.Key(android.view.KeyEvent.KEYCODE_6, shift = true)
        val caret = PalmKeys.Key(android.view.KeyEvent.KEYCODE_5, fn = true)
        assertEquals(listOf(apostrophe, apostrophe, caret), SiboKeys.forText("'’^", pocketBook2 = true))
        assertEquals(listOf(caret, caret, apostrophe), SiboKeys.forText("'’^"))
    }

    @Test fun sienaTypesItsApostropheQuestionAndSlashKeys() {
        assertEquals(listOf(
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_APOSTROPHE),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_APOSTROPHE),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_APOSTROPHE, shift = true),
            PalmKeys.Key(android.view.KeyEvent.KEYCODE_SLASH),
        ), SiboKeys.forSienaText("'’?/"))
    }

    @Test fun saveCopyGivesThe68kCoreAFile() {
        val copy = tmp.newFolder("copy")
        assertEquals(copy.path, copySavePath(copy, runs68k = false))
        val file = File(copySavePath(copy, runs68k = true))
        assertEquals(copy, file.parentFile)
        assertTrue(packableName(file.name))
        file.writeText("x")
        assertEquals(file, sessionFile(copy))
    }

    @Test fun packableNamesIgnoreTempsAndGenerations() {
        assertTrue(packableName("session.frond"))
        assertTrue(packableName("Palm TX.frond"))
        assertTrue(packableName("Palm TX.frond.settings.json"))
        assertTrue(packableName("sd.frondsd"))
        assertTrue(packableName("ms.frondms"))
        assertFalse(packableName("session.frond.new"))
        assertFalse(packableName(".frond.tmp-abc"))
        assertFalse(packableName("session.frond.tmp-abc"))
        assertFalse(packableName(".gen-sd.frondsd-1"))
        assertFalse(packableName("id.json"))
        assertFalse(packableName("nested/sd.frondsd"))
    }

    @Test fun staleCardTempsAreRemoved() {
        val root = tmp.newFolder("sessions")
        val dir = File(root, "id").apply { mkdirs() }
        val now = System.currentTimeMillis()
        val old = listOf(".frond.tmp-a", ".frondsd.tmp-b", ".frondms.tmp-c", ".gen-sd.frondsd-tmp-1-2")
            .map { File(dir, it).apply { writeText("tmp"); setLastModified(now - 3_600_000) } }
        val fresh = File(dir, ".frondsd.tmp-fresh").apply { writeText("tmp") }
        val card = File(dir, "sd.frondsd").apply { writeText("card"); setLastModified(now - 3_600_000) }
        val gen = File(dir, ".gen-sd.frondsd-root").apply { writeText("root"); setLastModified(now - 3_600_000) }
        // An SD exchange journal waits to be replayed.
        val journal = File(dir, "card.img.journal").apply { writeText("journal"); setLastModified(now - 3_600_000) }
        // A running machine's candidate card and its generation files stay however old they are.
        val live = listOf(".frondsd.tmp-live-Ab12Cd", ".gen-.frondsd.tmp-live-Ab12Cd-tmp-1-2")
            .map { File(dir, it).apply { writeText("live"); setLastModified(now - 3_600_000) } }
        removeStaleTemps(root, now)
        old.forEach { assertFalse(it.name, it.exists()) }
        assertTrue(fresh.exists() && card.exists() && gen.exists() && journal.exists())
        live.forEach { assertTrue(it.name, it.exists()) }
    }

    @Test fun staleImportsAreRemoved() {
        val root = tmp.newFolder("sessions")
        val now = System.currentTimeMillis()
        fun import(id: String, age: Long, json: Boolean): File {
            val dir = File(root, id).apply { mkdirs() }
            val part = File(dir, ".import.part").apply { mkdirs() }
            File(part, "session.frond").writeText("guest")
            if (json) File(dir, "$id.json").writeText("{}")
            dir.walkTopDown().forEach { it.setLastModified(now - age) }
            return dir
        }
        val killed = import("killed", 3_600_000, json = false)
        val running = import("running", 0, json = false)
        val listed = import("listed", 3_600_000, json = true)
        val stalled = import("stalled", 3_600_000, json = false)
        activeImports.add("stalled")
        try {
            removeStaleTemps(root, now)
        } finally {
            activeImports.remove("stalled")
        }
        assertFalse(killed.exists())
        assertTrue(running.exists() && listed.exists() && stalled.exists())
    }

    @Test fun zipRoundTripCopiesPackableFilesAtArchiveRoot() {
        val dir = tmp.newFolder("machine")
        File(dir, "session.frond").writeText("guest")
        File(dir, "sd.frondsd").writeText("card")
        File(dir, ".frond.tmp-leftover").writeText("tmp")
        File(dir, ".gen-sd.frondsd-1").writeText("gen")
        val zip = ByteArrayOutputStream()
        zipPackable(dir, zip)
        val dest = tmp.newFolder("unpacked")
        assertTrue(unzipPackable(ByteArrayInputStream(zip.toByteArray()), dest))
        assertEquals("guest", File(dest, "session.frond").readText())
        assertEquals("card", File(dest, "sd.frondsd").readText())
        assertFalse(File(dest, ".frond.tmp-leftover").exists())
        assertFalse(File(dest, ".gen-sd.frondsd-1").exists())
        assertEquals(File(dir, "session.frond").length() + File(dir, "sd.frondsd").length(), packableSize(dir))
        assertEquals(File(dir, "session.frond"), sessionFile(dir))
    }

    @Test fun zaurusSaveCopiesItsIdentityAndSparseMicrodrive() {
        val device = requireNotNull(Device.byId(Device.ZAURUS_ID))
        val from = tmp.newFolder("zaurus")
        File(from, "session.frond").writeText("guest")
        val drive = File(from, ZaurusImages.CF)
        java.io.RandomAccessFile(drive, "rw").use {
            it.setLength(4L shl 20)
            it.seek((4L shl 20) - 1)
            it.write(0x34)
        }
        assertNotNull(ZaurusImages.portableError(from, saved = true, device = device))
        val identity = "1234567890abcdef".repeat(2)
        File(from, ZaurusImages.CF_ID).writeText(identity)
        assertNull(ZaurusImages.portableError(from, saved = true, device = device))
        val commit = "0e".repeat(16)
        val checkpoint = File(from, ZaurusImages.CF_COMMIT).apply { writeText(commit.uppercase()) }
        assertNotNull(ZaurusImages.portableError(from, saved = true, device = device))
        checkpoint.writeText(commit)
        val journal = File(from, "microdrive.journal-$commit").apply { writeText("pending") }
        assertFalse(packableName(journal.name))
        assertNotNull(ZaurusImages.portableError(from, saved = true, device = device))
        assertTrue(journal.delete())
        val copied = File(tmp.root, "zaurus-copy")
        assertNull(copyMachine(from, copied, 32L shl 20))
        assertEquals(identity, File(copied, ZaurusImages.CF_ID).readText())
        assertEquals(commit, File(copied, ZaurusImages.CF_COMMIT).readText())
        assertArrayEquals(drive.readBytes(), File(copied, ZaurusImages.CF).readBytes())

        val archive = ByteArrayOutputStream()
        zipPackable(copied, archive)
        val imported = tmp.newFolder("zaurus-imported")
        assertTrue(unzipPackable(ByteArrayInputStream(archive.toByteArray()), imported))
        assertNull(ZaurusImages.portableError(imported, saved = true, device = device))
        assertEquals(commit, File(imported, ZaurusImages.CF_COMMIT).readText())
        assertArrayEquals(drive.readBytes(), File(imported, ZaurusImages.CF).readBytes())
    }

    @Test fun lifeDriveCopiesNeedItsWholeDisk() {
        val folder = tmp.newFolder("lifedrive")
        File(folder, "session.frond").writeText("guest")
        val token = "1234567890abcdef".repeat(2)
        assertNotNull(ZaurusImages.lifeDriveError(folder))
        java.io.RandomAccessFile(File(folder, ZaurusImages.CF), "rw").use { it.setLength(ZaurusImages.LIFEDRIVE_DISK_BYTES) }
        assertNotNull(ZaurusImages.lifeDriveError(folder))
        // The first save stopped before its ID was recorded: opening it once finishes it.
        val pending = File(folder, ".microdrive.id.pending").apply { writeText(token) }
        assertEquals("Open the LifeDrive once to finish saving its hard disk.", ZaurusImages.lifeDriveError(folder))
        assertTrue(pending.renameTo(File(folder, ZaurusImages.CF_ID)))
        assertNull(ZaurusImages.lifeDriveError(folder))
        val journal = File(folder, "microdrive.journal-$token").apply { writeText("pending") }
        assertNotNull(ZaurusImages.lifeDriveError(folder))
        assertTrue(journal.delete())
        File(folder, ZaurusImages.CF_COMMIT).writeText("short")
        assertNotNull(ZaurusImages.lifeDriveError(folder))
    }

    // The drive is 4 GB with a few MB written, so it's sized by what's written and copied with its files.
    @Test fun lifeDriveDuplicatesExportsAndImports() {
        val lifeDrive = requireNotNull(Device.byId("palm-lifedrive"))
        val from = tmp.newFolder("drive")
        File(from, "session.frond").writeText("guest")
        File(from, ZaurusImages.CF_ID).writeText("0a".repeat(16))
        File(from, ZaurusImages.CF_COMMIT).writeText("0b".repeat(16))
        val far = 3L shl 30
        fun song(dir: File) = RandomAccessFile(File(dir, ZaurusImages.CF), "r").use { it.seek(far); it.readInt() }
        RandomAccessFile(File(from, ZaurusImages.CF), "rw").use {
            it.setLength(ZaurusImages.LIFEDRIVE_DISK_BYTES)
            it.seek(far)
            it.writeInt(0x736f6e67)
        }
        val allocated = { file: File -> if (file.name == ZaurusImages.CF) 20L shl 20 else file.length() }
        assertEquals((20L shl 20) + 5 + 64, packableSize(from, allocated))
        val copy = File(tmp.root, "drive-copy")
        assertEquals("Not enough free space to duplicate this machine. It needs 21 MB.",
            copyMachine(from, copy, 30L shl 20, allocated = allocated))
        assertNull(copyMachine(from, copy, 40L shl 20, allocated = allocated))
        assertNull(ZaurusImages.lifeDriveError(copy))
        assertEquals(0x736f6e67, song(copy))

        val archive = File(tmp.root, "drive.zip")
        archive.outputStream().use { zipPackable(copy, it) }
        val imported = tmp.newFolder("drive-imported")
        assertTrue(archive.inputStream().use { unzipPackable(it, imported) })
        assertNull(ZaurusImages.importError(imported, lifeDrive))
        assertEquals("0a".repeat(16), File(imported, ZaurusImages.CF_ID).readText())
        assertEquals("0b".repeat(16), File(imported, ZaurusImages.CF_COMMIT).readText())
        assertEquals(0x736f6e67, song(imported))
        assertNotNull(ZaurusImages.importError(imported, requireNotNull(Device.byId("palm-tx"))))
        val nand = File(imported, ZaurusImages.NAND).apply { writeText("another device's") }
        assertNotNull(ZaurusImages.importError(imported, lifeDrive))
        assertTrue(nand.delete() && File(imported, ZaurusImages.CF).delete())
        assertNotNull(ZaurusImages.importError(imported, lifeDrive))
    }

    @Test fun akitaSessionValidatesItsNandWithoutRequiringAMicrodrive() {
        val device = requireNotNull(Device.byId(Device.ZAURUS_C1000_ID))
        val folder = tmp.newFolder("akita")
        assertNull(ZaurusImages.portableError(folder, saved = true, device = device))
        assertNotNull(ZaurusImages.portableError(folder, saved = false, device = device))

        val dataBytes = 2048
        val pageBytes = 2112
        val block = ByteArray(pageBytes * 64) { -1 }
        val words = ByteBuffer.wrap(block).order(ByteOrder.LITTLE_ENDIAN)
        val boot = 7 shl 20
        val rootEnd = boot + (58 shl 20)
        for ((i, part) in listOf(Triple(0, boot, "BOOT"), Triple(boot, rootEnd, "FSRO"),
            Triple(rootEnd, 128 shl 20, "FSRW")).withIndex()) {
            words.putInt(i * 16, part.first)
            words.putInt(i * 16 + 4, part.second)
            part.third.toByteArray().copyInto(block, i * 16 + 8)
        }
        val tag = 0x1000 or (3 shl 1)
        for (offset in listOf(8, 10, 12))
            words.putShort(dataBytes + offset, (tag or (Integer.bitCount(tag) and 1)).toShort())
        val modelPage = 16 * pageBytes
        "SHARP SL-series ".toByteArray().copyInto(block, modelPage)
        "SL-C1000\u0000".toByteArray().copyInto(block, modelPage + 0x30)
        val nand = File(folder, ZaurusImages.NAND)
        RandomAccessFile(nand, "rw").use {
            it.setLength(1024L * block.size)
            it.seek(3L * block.size)
            it.write(block)
        }
        assertNull(ZaurusImages.portableError(folder, saved = false, device = device))
        val rawBytes = nand.length()
        val dataBlockBytes = dataBytes * 64
        fun recordAt(physical: Int) = 16L + physical * (16L + block.size)
        RandomAccessFile(nand, "rw").use { dbk ->
            dbk.setLength(0)
            dbk.setLength(rawBytes + 1025 * 16)
            dbk.writeBytes("[I]JFFS2TOP:")
            dbk.writeInt(Integer.reverseBytes(0x680000))
            for (physical in 0 until 1024) {
                dbk.seek(recordAt(physical))
                dbk.writeInt(Integer.reverseBytes(physical * dataBlockBytes))
                dbk.writeBytes(if (physical == 3) "[GL]" else "[GP]")
            }
            dbk.seek(recordAt(3) + 16)
            for (page in 0 until 64) dbk.write(block, page * pageBytes, dataBytes)
            for (page in 0 until 64) dbk.write(block, page * pageBytes + dataBytes, pageBytes - dataBytes)
        }
        assertNull(ZaurusImages.portableError(folder, saved = false, device = device))
        RandomAccessFile(nand, "rw").use { dbk ->
            dbk.seek(recordAt(1023) + 4)
            dbk.writeBytes("JUNK")
        }
        assertNotNull(ZaurusImages.portableError(folder, saved = false, device = device))
        File(folder, ZaurusImages.CF).writeBytes(ByteArray(512))
        assertEquals("This Zaurus has no internal CF slot.", ZaurusImages.portableError(folder, saved = true, device = device))
        assertTrue(File(folder, ZaurusImages.CF).delete())
        RandomAccessFile(nand, "rw").use { dbk ->
            dbk.seek(recordAt(1023) + 4)
            dbk.writeBytes("[GP]")
            dbk.seek(recordAt(3) + 16 + 16 * dataBytes + 0x30)
            dbk.write("SL-C3200\u0000".toByteArray())
        }
        assertNotNull(ZaurusImages.portableError(folder, saved = false, device = device))
    }

    @Test fun clamshellSharedLengthUsesItsOwnNandGeometry() {
        val c860 = requireNotNull(Device.byId("sharp-zaurus-sl-c860"))
        val c760 = requireNotNull(Device.byId("sharp-zaurus-sl-c760"))
        val c1000 = requireNotNull(Device.byId(Device.ZAURUS_C1000_ID))
        val folder = tmp.newFolder("corgi")
        assertTrue(ZaurusImages.Picks(nand = "content://nand").ready(c860))
        assertFalse(c860.zaurusHasInternalCf)
        assertFalse(c860.zaurusUsbHost)
        assertTrue(c860.compactFlash)
        val pageBytes = 528
        val blockBytes = 32 * pageBytes
        val blockData = 32 * 512
        val blocks = 8192
        val boot = 7 shl 20
        val rootEnd = 60 shl 20
        fun bootBlock(logical: Int): ByteArray {
            val bytes = ByteArray(blockBytes) { -1 }
            val words = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            val tag = 0x1000 or (logical shl 1)
            for (offset in listOf(8, 10, 12))
                words.putShort(512 + offset, (tag or (Integer.bitCount(tag) and 1)).toShort())
            if (logical == 0x60000 / blockData) {
                for ((i, part) in listOf(Triple(0, boot, "BOOT"), Triple(boot, rootEnd, "FSRO"),
                    Triple(rootEnd, 64 shl 20, "FSRW")).withIndex()) {
                    words.putInt(i * 16, part.first)
                    words.putInt(i * 16 + 4, part.second)
                    part.third.toByteArray().copyInto(bytes, i * 16 + 8)
                }
            } else {
                "SHARP SL-series ".toByteArray().copyInto(bytes)
                "SL-C860\u0000".toByteArray().copyInto(bytes, 0x30)
            }
            return bytes
        }
        val nand = File(folder, ZaurusImages.NAND)
        val table = 0x60000 / blockData
        val model = 0x68000 / blockData
        RandomAccessFile(nand, "rw").use { file ->
            file.setLength(blocks.toLong() * blockBytes)
            for (logical in listOf(table, model)) {
                file.seek(logical.toLong() * blockBytes)
                file.write(bootBlock(logical))
            }
        }
        assertNull(ZaurusImages.portableError(folder, saved = false, device = c860))
        assertNotNull(ZaurusImages.portableError(folder, saved = false, device = c760))
        assertNotNull(ZaurusImages.portableError(folder, saved = false, device = c1000))
        fun recordAt(block: Int) = 16L + block * (16L + blockBytes)
        RandomAccessFile(nand, "rw").use { file ->
            file.setLength(0)
            file.setLength(recordAt(blocks))
            file.writeBytes("[I]JFFS2TOP:")
            file.writeInt(Integer.reverseBytes(0x6a0000))
            for (block in 0 until blocks) {
                file.seek(recordAt(block))
                file.writeInt(Integer.reverseBytes(block * blockData))
                file.writeBytes(if (block == table || block == model) "[GL]" else "[GP]")
            }
            for (logical in listOf(table, model)) {
                val bytes = bootBlock(logical)
                file.seek(recordAt(logical) + 16)
                for (page in 0 until 32) file.write(bytes, page * pageBytes, 512)
                for (page in 0 until 32) file.write(bytes, page * pageBytes + 512, 16)
            }
        }
        assertNull(ZaurusImages.portableError(folder, saved = false, device = c860))
        RandomAccessFile(nand, "rw").use { file ->
            file.seek(recordAt(blocks - 1) + 4)
            file.writeBytes("JUNK")
        }
        assertNotNull(ZaurusImages.portableError(folder, saved = false, device = c860))
    }

    @Test fun zaurusImportRejectsOversizedIdentity() {
        val archive = ByteArrayOutputStream()
        java.util.zip.ZipOutputStream(archive).use { zip ->
            zip.putNextEntry(java.util.zip.ZipEntry("session.frond"))
            zip.write("guest".toByteArray())
            zip.closeEntry()
            zip.putNextEntry(java.util.zip.ZipEntry(ZaurusImages.CF_ID))
            zip.write(ByteArray(33))
            zip.closeEntry()
        }
        assertFalse(unzipPackable(ByteArrayInputStream(archive.toByteArray()), tmp.newFolder("zaurus-invalid")))
    }

    @Test fun sessionPathFollowsTheCore() {
        val id = "0b6c9d7e-1111-2222-3333-444455556666"
        val dir = tmp.newFolder(id)
        // Nothing saved yet: the core's first save makes <id>.frond.
        File(dir, "$id.json").writeText("{}")
        assertNull(sessionFile(dir))
        assertEquals(File(dir, "$id.frond"), sessionPathIn(dir))
        // Save temps, journals and generation files aren't sessions.
        File(dir, "$id.frond.tmp-abc123").writeText("t")
        File(dir, "sd.frondsd.journal-4").writeText("j")
        File(dir, "x.gen-2.frond").writeText("g")
        File(dir, "ms.frondmsp.journal-3.frond").writeText("j")
        assertNull(sessionFile(dir))
        assertEquals(File(dir, "$id.frond"), sessionPathIn(dir))
        // The core's first save in a new machine folder.
        File(dir, "$id.frond").writeText("new")
        assertEquals(File(dir, "$id.frond"), sessionFile(dir))
        assertEquals(File(dir, "$id.frond"), sessionPathIn(dir))

        val migrated = tmp.newFolder("migrated")
        File(migrated, "session.frond").writeText("old")
        assertEquals(File(migrated, "session.frond"), sessionPathIn(migrated))

        val other = tmp.newFolder("other")
        File(other, "Trip.frond").writeText("a")
        assertEquals(File(other, "Trip.frond"), sessionPathIn(other))
        File(other, "Two.frond").writeText("b")
        assertNull(sessionFile(other))
        assertEquals(File(other, "other.frond"), sessionPathIn(other))

        assertNull(sessionFile(File(tmp.root, "missing")))
    }

    @Test fun sessionFilePrefersFolderNameThenSessionFrond() {
        val dir = tmp.newFolder("Trip")
        File(dir, "other.frond").writeText("a")
        File(dir, "session.frond").writeText("b")
        assertEquals(File(dir, "session.frond"), sessionFile(dir))
        File(dir, "Trip.frond").writeText("c")
        assertEquals(File(dir, "Trip.frond"), sessionFile(dir))
    }

    private fun put32(n: Long) = byteArrayOf(
        (n and 0xff).toByte(), ((n shr 8) and 0xff).toByte(),
        ((n shr 16) and 0xff).toByte(), ((n shr 24) and 0xff).toByte(),
    )
    private fun put64(n: Long) = put32(n) + put32(n ushr 32)
    private fun v7WithSd(): ByteArray {
        val name = "palm-tx".toByteArray(Charsets.US_ASCII).copyOf(32)
        val sdName = "sd.frondsd".toByteArray(Charsets.US_ASCII).copyOf(32)
        return put32(0x19800819) + put32(7) + name +
            put32(0) + put32(0) + ByteArray(40) + put32(1) +
            put32(1) + sdName + put32(1) + put32(0) + ByteArray(32) + put64(512) + put64(512)
    }
    private fun tinyFrondsd(): ByteArray {
        val payload = ByteArray(512) { 0xa5.toByte() }
        val crc = CRC32().also { it.update(payload) }.value
        return "FRONDSD".toByteArray(Charsets.US_ASCII) + byteArrayOf(0) + put32(1) + put32(512) +
            put64(512) + put32(crc) + ByteArray(36) + payload
    }

    @Test fun v7MissingSiblingIsRefused() {
        val dir = tmp.newFolder("machine")
        val frond = File(dir, "session.frond").also { it.writeBytes(v7WithSd()) }
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsd())
        assertNull(checkImportedSiblings(dir, frond))
    }

    @Test fun v7StubWithoutMediaImports() {
        val dir = tmp.newFolder("stub")
        val header = put32(0x19800819) + put32(7) + "palm-tx".toByteArray(Charsets.US_ASCII).copyOf(32) +
            "body".toByteArray()
        val frond = File(dir, "session.frond").also { it.writeBytes(header) }
        assertNull(checkImportedSiblings(dir, frond))
    }

    // v8: 100-byte descriptors ending with the SD content generation.
    private fun v8WithSd(generation: Long, sections: ByteArray = ByteArray(0), metadata: Long = 0, nor: Long = 0): ByteArray {
        val name = "palm-tx".toByteArray(Charsets.US_ASCII).copyOf(32)
        val sdName = "sd.frondsd".toByteArray(Charsets.US_ASCII).copyOf(32)
        return put32(0x19800819) + put32(8) + name +
            put32(0) + put32(0) + put64(metadata) + put64(nor) + ByteArray(24) + put32(1) +
            put32(1) + sdName + put32(1) + put32(0) + ByteArray(32) + put64(512) + put64(512) +
            put64(generation) + sections
    }
    private fun tinyFrondsdV2(generation: Long, payload: ByteArray = ByteArray(512) { 0xa5.toByte() }): ByteArray {
        val table = put32(CRC32().also { it.update(payload) }.value)
        val header = "FRONDSD".toByteArray(Charsets.US_ASCII) + byteArrayOf(0) + put32(2) + put32(512) +
            put64(512) + put32(0) + put64(generation) + put64(64 + 512) + put32(1L shl 20) + ByteArray(16)
        val crc = CRC32().also { it.update(header); it.update(table) }.value
        return header.copyOfRange(0, 24) + put32(crc) + header.copyOfRange(28, 64) + payload + table
    }

    @Test fun zaurusCfGenerationCanChangeWhileItsSdStaysAttached() {
        val dir = tmp.newFolder("zaurus-cf")
        fun card(kind: Long, name: String, generation: Long) =
            put32(kind) + name.toByteArray(Charsets.US_ASCII).copyOf(32) +
                put32(1) + put32(0) + ByteArray(32) + put64(512) + put64(512) + put64(generation)
        val header = put32(0x19800819) + put32(9) + Device.ZAURUS_ID.toByteArray(Charsets.US_ASCII).copyOf(32) +
            put32(0) + put32(0) + ByteArray(40) + put32(2)
        val frond = File(dir, "session.frond").also {
            it.writeBytes(header + card(1, "sd.frondsd", 2) + card(6, ZaurusImages.EXTERNAL_CF, 3))
        }
        val sd = File(dir, "sd.frondsd").apply { writeBytes(tinyFrondsdV2(2)) }
        val cf = File(dir, ZaurusImages.EXTERNAL_CF).apply { writeBytes(tinyFrondsdV2(3)) }
        assertNull(checkImportedSiblings(dir, frond))
        cf.writeBytes(tinyFrondsdV2(4))
        assertNotNull(checkImportedSiblings(dir, frond))
        val identity = "abcd".repeat(16)
        assertEquals("$identity protected ejected", ZaurusCfSlot.parse("$identity protected", inserted = false)?.argument)
        assertEquals("$identity writable", ZaurusCfSlot.parse("$identity writable", inserted = true)?.argument)
        ZaurusCfSlot(identity, protected = true, inserted = false).write(dir)
        assertNull(checkImportedSiblings(dir, frond, cfSwap = true))
        val pending = File(dir, "cf.frondcf.journal-3.full").apply { writeBytes(tinyFrondsdV2(3)) }
        cf.writeBytes(tinyFrondsdV2(2))
        assertEquals(pending, sdSettleOf(dir, cf = true).full)
        sd.writeBytes(tinyFrondsdV2(3))
        assertNotNull(checkImportedSiblings(dir, frond, cfSwap = true))
    }

    @Test fun tosaJacketSidecarIsIndependentOfTheMainCard() {
        val dir = tmp.newFolder("tosa-jacket")
        fun card(kind: Long, name: String, generation: Long) =
            put32(kind) + name.toByteArray(Charsets.US_ASCII).copyOf(32) +
                put32(1) + put32(0) + ByteArray(32) + put64(512) + put64(512) + put64(generation)
        fun session(device: String) = put32(0x19800819) + put32(9) +
            device.toByteArray(Charsets.US_ASCII).copyOf(32) + put32(0) + put32(0) + ByteArray(40) + put32(2) +
            card(6, ZaurusImages.EXTERNAL_CF, 2) + card(7, ZaurusImages.JACKET_CF, 3)
        val frond = File(dir, "session.frond").apply { writeBytes(session(Device.ZAURUS_TOSA_ID)) }
        File(dir, ZaurusImages.EXTERNAL_CF).writeBytes(tinyFrondsdV2(2))
        val jacket = File(dir, ZaurusImages.JACKET_CF).apply { writeBytes(tinyFrondsdV2(3)) }
        assertNull(checkImportedSiblings(dir, frond))
        jacket.writeBytes(tinyFrondsdV2(2))
        val pending = File(dir, "${ZaurusImages.JACKET_CF}.journal-3.full").apply { writeBytes(tinyFrondsdV2(3)) }
        assertEquals(pending, sdSettleOf(dir, jacket = true).full)
        assertNotNull(checkImportedSiblings(dir, frond))
        jacket.writeBytes(pending.readBytes())
        assertNull(checkImportedSiblings(dir, frond))
        frond.writeBytes(session(Device.ZAURUS_ID))
        assertNotNull(checkImportedSiblings(dir, frond))
    }

    @Test fun fiveMxCompactFlashRoundTripsAsACompactFlashSidecar() {
        val dir = tmp.newFolder("5mx-cf")
        val payload = put32(6) + ZaurusImages.EXTERNAL_CF.toByteArray(Charsets.US_ASCII).copyOf(32) +
            put32(1) + put32(1) + ByteArray(32) + put64(512) + put64(512) + put64(3)
        fun sessionFor(device: String) = put32(0x19800819) + put32(9) + device.toByteArray(Charsets.US_ASCII).copyOf(32) +
            put32(0) + put32(0) + ByteArray(40) + put32(1) + payload
        val frond = File(dir, "session.frond").also { it.writeBytes(sessionFor("psion-5mx")) }
        File(dir, ZaurusImages.EXTERNAL_CF).writeBytes(tinyFrondsdV2(3))
        val copied = tmp.newFolder("5mx-import")
        val packed = java.io.ByteArrayOutputStream().also { zipPackable(dir, it) }.toByteArray()
        assertTrue(unzipPackable(packed.inputStream(), copied))
        assertNull(checkImportedSiblings(copied, File(copied, frond.name)))
        for (id in listOf(Device.PSION_MC218_ID, Device.PSION_5MX_PRO_ID)) {
            frond.writeBytes(sessionFor(id))
            assertNull(checkImportedSiblings(dir, frond))
        }
        frond.writeBytes(sessionFor("psion-revo"))
        assertNotNull(checkImportedSiblings(dir, frond))
    }

    // v8 with one Memory Stick descriptor of mb MB.
    private fun v8WithMs(mb: Int, logical: Long = mb.toLong() shl 20): ByteArray {
        val name = "sony-clie-tg50".toByteArray(Charsets.US_ASCII).copyOf(32)
        val msName = "ms.frondms".toByteArray(Charsets.US_ASCII).copyOf(32)
        return put32(0x19800819) + put32(8) + name + put32(0) + put32(0) + put64(0) + put64(0) + ByteArray(24) +
            put32(1) + put32(2) + msName + put32(1) + put32(0) + ByteArray(32) + put64(logical) +
            put64(Device.memoryStickPhysicalBytes(mb)) + put64(0)
    }
    private fun frondms(blocks: Long, pages: Long, physical: Long) =
        "FRONDMS".toByteArray(Charsets.US_ASCII) + byteArrayOf(0) + put32(1) + put32(blocks) + put32(pages) +
            put32(512) + put32(9) + ByteArray(36) + ByteArray(physical.toInt())

    @Test fun memoryStickSizes() {
        val dir = tmp.newFolder("ms")
        val frond = File(dir, "session.frond")
        for ((mb, blocks, pages) in listOf(Triple(4, 512L, 16L), Triple(8, 1024L, 16L), Triple(16, 1024L, 32L), Triple(64, 4096L, 32L))) {
            frond.writeBytes(v8WithMs(mb))
            File(dir, "ms.frondms").writeBytes(frondms(blocks, pages, Device.memoryStickPhysicalBytes(mb)))
            assertNull(checkImportedSiblings(dir, frond))
            // Same size, other shape; then a descriptor whose logical size is another stick's.
            val (otherBlocks, otherPages) = if (pages == 16L) blocks / 2 to 32L else blocks * 2 to 16L
            File(dir, "ms.frondms").writeBytes(frondms(otherBlocks, otherPages, Device.memoryStickPhysicalBytes(mb)))
            assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
            File(dir, "ms.frondms").writeBytes(frondms(blocks, pages, Device.memoryStickPhysicalBytes(mb)))
            frond.writeBytes(v8WithMs(mb, 128L shl 20))
            assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        }
    }

    // v9 with one NAND descriptor (kind 4) of `units` 528-byte units.
    private fun v9WithNand(generation: Long, units: Long = 2048, device: String = "palm-tx"): ByteArray {
        val name = device.toByteArray(Charsets.US_ASCII).copyOf(32)
        val nandName = NAND_FILE.toByteArray(Charsets.US_ASCII).copyOf(32)
        return put32(0x19800819) + put32(9) + name +
            put32(0) + put32(0) + ByteArray(40) + put32(1) +
            put32(4) + nandName + put32(1) + put32(0) + "nand".toByteArray(Charsets.US_ASCII).copyOf(32) +
            put64(units * 512) + put64(units * 528) + put64(generation)
    }
    private fun tinyNand(generation: Long, units: Long = 2048, fill: Byte = 0x5a): ByteArray {
        val payload = units * 512
        val side = units * 16
        val stored = (payload + (1L shl 20) - 1) / (1L shl 20) * (1L shl 20) + side
        val chunks = (stored + (1L shl 20) - 1) / (1L shl 20)
        val body = ByteArray(stored.toInt()) { fill }
        val table = (0 until chunks.toInt()).fold(ByteArray(0)) { t, i ->
            val crc = java.util.zip.CRC32()
            crc.update(body, i shl 20, minOf(1 shl 20, body.size - (i shl 20)))
            t + put32(crc.value)
        }
        val header = "FRONDNA".toByteArray(Charsets.US_ASCII) + byteArrayOf(0) + put32(2) + put32(512) + put64(payload) +
            put32(0) + put64(generation) + put64(64 + stored) + put32(1L shl 20) + put64(side) + ByteArray(8)
        val crc = java.util.zip.CRC32().apply { update(header); update(table) }
        put32(crc.value).copyInto(header, 24)
        return header + body + table
    }

    @Test fun zipWithPackedNandUnpacks() {
        val nand = tinyNand(2)
        fun zipOf(packed: ByteArray): ByteArray {
            val out = ByteArrayOutputStream()
            java.util.zip.ZipOutputStream(out).use { zip ->
                zip.putNextEntry(java.util.zip.ZipEntry("session.frond")); zip.write(v9WithNand(2)); zip.closeEntry()
                zip.putNextEntry(java.util.zip.ZipEntry("$NAND_FILE.gz")); zip.write(packed); zip.closeEntry()
            }
            return out.toByteArray()
        }
        val gz = ByteArrayOutputStream().also { o -> java.util.zip.GZIPOutputStream(o).use { it.write(nand) } }.toByteArray()
        val dest = tmp.newFolder("packed")
        assertTrue(unzipPackable(ByteArrayInputStream(zipOf(gz)), dest))
        assertTrue(File(dest, NAND_FILE).readBytes().contentEquals(nand))
        assertFalse(File(dest, "$NAND_FILE.gz").exists())
        assertNull(checkImportedSiblings(dest, File(dest, "session.frond")))
        // A damaged pack is refused.
        val bad = gz.copyOf().also { it[it.size - 6] = (it[it.size - 6].toInt() xor 1).toByte() }
        assertFalse(unzipPackable(ByteArrayInputStream(zipOf(bad)), tmp.newFolder("bad")))
        // One that unpacks past the cap is refused and leaves no part file.
        val capped = tmp.newFolder("capped")
        assertFalse(unzipPackable(ByteArrayInputStream(zipOf(gz)), capped, nand.size - 1L))
        assertFalse(File(capped, NAND_FILE).exists())
        assertFalse(File(capped, ".$NAND_FILE.tmp-unzip").exists())
        assertTrue(unzipPackable(ByteArrayInputStream(zipOf(gz)), tmp.newFolder("exact"), nand.size.toLong()))
        // Container.h's maxNandRawBytes, and its file with one CRC a MiB.
        assertEquals(2112L shl 20, nandRawMax("hp-ipaq-rx5915"))
        assertEquals(64L + (2113L shl 20) + 4L * 2113, nandFileMax("hp-ipaq-rx5915"))
        // Every other device keeps the 256 MiB limit.
        for (device in listOf("hp-ipaq-rx1950", "nokia-n810", null)) assertEquals(264L shl 20, nandRawMax(device))
        assertEquals(64L + (265L shl 20) + 4L * 265, nandFileMax("hp-ipaq-rx1950"))
        // A NAND whose CRCs don't match its bytes is refused.
        val flipped = nand.copyOf().also { it[5000] = (it[5000].toInt() xor 1).toByte() }
        File(dest, NAND_FILE).writeBytes(flipped)
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dest, File(dest, "session.frond")))
    }

    @Test fun flashCopyKeepsItsHoles() {
        for (device in listOf("hp-ipaq-rx5915", "hp-ipaq-rx1950")) {
            val dir = tmp.newFolder("holes-$device")
            File(dir, "session.frond").writeBytes(ByteArray(200).also {
                "FRND".toByteArray().copyInto(it); it[4] = 6; device.toByteArray().copyInto(it, 8) })
            java.io.RandomAccessFile(File(dir, NAND_FILE), "rw").use { it.setLength(32L shl 20); it.seek(20L shl 20); it.write(ByteArray(4096) { 1 }) }
            val copy = File(tmp.root, "holes-copy-$device")
            assertNull(copyMachine(dir, copy, 64L shl 20))
            assertArrayEquals(File(dir, NAND_FILE).readBytes(), File(copy, NAND_FILE).readBytes())
            assertEquals(device, device == "hp-ipaq-rx5915", blocksOf(File(copy, NAND_FILE)) * 512 < 4L shl 20)
        }
    }

    // The rx5915's flash at its real size, plain as Android's own zip has it and packed as the desktop's export: both
    // import with their holes, before or after the session.
    @Test fun fullFlashImports() {
        val zeros = ByteArray(1 shl 20)
        val written = zeros.copyOf().also { it.fill(0x5a, 0, 2048) }
        val crcs = listOf(zeros, written).map { b -> CRC32().also { it.update(b) }.value }
        val table = ByteArrayOutputStream().also { t -> repeat(2112) { i -> t.write(put32(crcs[if (i == 1000) 1 else 0])) } }.toByteArray()
        val header = "FRONDNA".toByteArray(Charsets.US_ASCII) + byteArrayOf(0) + put32(2) + put32(512) + put64(2048L shl 20) +
            put32(0) + put64(2) + put64(64 + (2112L shl 20)) + put32(1L shl 20) + put64(64L shl 20) + ByteArray(8)
        put32(CRC32().also { it.update(header); it.update(table) }.value).copyInto(header, 24)
        fun flash(out: java.io.OutputStream) {
            out.write(header)
            repeat(2112) { out.write(if (it == 1000) written else zeros) }
            out.write(table)
        }
        val session = v9WithNand(2, 4L shl 20, "hp-ipaq-rx5915")
        val archive = File(tmp.root, "full.zip")
        for ((name, first) in listOf(NAND_FILE to true, "$NAND_FILE.gz" to true, NAND_FILE to false)) {
            java.util.zip.ZipOutputStream(archive.outputStream().buffered()).use { zip ->
                zip.setLevel(1)
                val nand = {
                    zip.putNextEntry(java.util.zip.ZipEntry(name))
                    if (name == NAND_FILE) flash(zip) else java.util.zip.GZIPOutputStream(zip).also { flash(it); it.finish() }
                    zip.closeEntry()
                }
                if (first) nand()
                zip.putNextEntry(java.util.zip.ZipEntry("session.frond")); zip.write(session); zip.closeEntry()
                if (!first) nand()
            }
            val dest = tmp.newFolder("full-$first-$name")
            assertTrue(archive.inputStream().use { unzipPackable(it, dest) })
            val got = File(dest, NAND_FILE)
            assertEquals(64 + (2112L shl 20) + 4 * 2112, got.length())
            assertTrue(name, blocksOf(got) * 512 < 8L shl 20)
            assertNull(checkImportedSiblings(dest, File(dest, "session.frond")))
            dest.deleteRecursively()
        }
        archive.delete()
        // Another machine's plain flash stops at its own limit, and leaves nothing.
        val small = tmp.newFolder("small")
        val other = ByteArrayOutputStream()
        java.util.zip.ZipOutputStream(other).use { zip ->
            zip.setLevel(1)
            zip.putNextEntry(java.util.zip.ZipEntry("session.frond")); zip.write(v9WithNand(2, 4L shl 20, "hp-ipaq-rx1950")); zip.closeEntry()
            zip.putNextEntry(java.util.zip.ZipEntry(NAND_FILE)); repeat(266) { zip.write(zeros) }; zip.closeEntry()
        }
        assertFalse(unzipPackable(ByteArrayInputStream(other.toByteArray()), small))
        assertFalse(File(small, NAND_FILE).exists() || File(small, ".$NAND_FILE.tmp-unzip").exists())
    }

    // An unfinished save's journal goes into the duplicate, which keeps the flash's holes too.
    @Test fun settledFlashCopyKeepsItsHoles() {
        val size = 32 shl 20
        fun nandOf(generation: Long, body: ByteArray): ByteArray {
            val side = body.size / 33
            val table = (0 until (body.size + (1 shl 20) - 1) / (1 shl 20)).fold(ByteArray(0)) { t, i ->
                t + put32(CRC32().also { it.update(body, i shl 20, minOf(1 shl 20, body.size - (i shl 20))) }.value) }
            val header = "FRONDNA".toByteArray(Charsets.US_ASCII) + byteArrayOf(0) + put32(2) + put32(512) +
                put64((body.size - side).toLong()) + put32(0) + put64(generation) + put64(64L + body.size) + put32(1L shl 20) +
                put64(side.toLong()) + ByteArray(8)
            put32(CRC32().also { it.update(header); it.update(table) }.value).copyInto(header, 24)
            return header + body + table
        }
        val before = ByteArray(size + (1 shl 20)).also { it.fill(1, 20 shl 20, (20 shl 20) + 4096) }
        val change = ByteArray(4096) { 7 }
        val after = before.copyOf().also { change.copyInto(it, 5 shl 20) }
        val dir = tmp.newFolder("settled-flash")
        File(dir, "session.frond").writeBytes(v9WithNand(2, size / 512L, "hp-ipaq-rx5915"))
        File(dir, NAND_FILE).writeBytes(nandOf(1, before))
        val table = nandOf(2, after).let { it.copyOfRange(64 + after.size, it.size) }
        val body = "FRONDJNL".toByteArray(Charsets.US_ASCII) + put32(2) + put32(0) + put64(after.size.toLong()) + put64(1) +
            put64(2) + put64(1) + put64(table.size / 4L) + ByteArray(8) + put64(5L shl 20) + put32(change.size.toLong()) + change + table
        File(dir, "$NAND_FILE.journal-2").writeBytes(body + "FRONDEND".toByteArray(Charsets.US_ASCII) +
            put32(CRC32().also { it.update(body) }.value) + put32(0))
        val copy = File(tmp.root, "settled-flash-copy")
        assertNull(copyMachine(dir, copy, 64L shl 20))
        assertArrayEquals(nandOf(2, after), File(copy, NAND_FILE).readBytes())
        assertFalse(File(copy, "$NAND_FILE.journal-2").exists())
        assertTrue(blocksOf(File(copy, NAND_FILE)) * 512 < 4L shl 20)
        val stopped = File(tmp.root, "settled-flash-stopped")
        var asked = 0
        assertEquals(COPY_CANCELLED, copyMachine(dir, stopped, 64L shl 20, cancelled = { ++asked > 5 }))
        assertFalse(stopped.exists())
    }

    private fun blocksOf(file: File) = ProcessBuilder("stat", "-c", "%b", file.path).start().inputStream.bufferedReader()
        .readText().trim().toLong()

    @Test fun v9NandFile() {
        val dir = tmp.newFolder("v9")
        val frond = File(dir, "session.frond").also { it.writeBytes(v9WithNand(2)) }
        val nand = File(dir, NAND_FILE).also { it.writeBytes(tinyNand(2)) }
        assertNull(checkImportedSiblings(dir, frond))
        assertTrue(packableName(NAND_FILE))
        assertTrue(ignoredName("$NAND_FILE.journal-3"))
        assertTrue(saveTempName(".x.frondnand.tmp-abc"))
        // A copy takes the full copy an unfinished save left.
        nand.writeBytes(tinyNand(1))
        File(dir, "$NAND_FILE.journal-2.full").writeBytes(tinyNand(2, fill = 0x33))
        val copy = File(tmp.root, "v9-copy")
        assertNull(copyMachine(dir, copy, Long.MAX_VALUE, copyCard = false))
        assertTrue(File(copy, NAND_FILE).readBytes().contentEquals(tinyNand(2, fill = 0x33)))
        assertNull(checkImportedSiblings(copy, File(copy, "session.frond")))
        // Behind its descriptor, missing, the wrong size or beside a session with no NAND.
        File(dir, "$NAND_FILE.journal-2.full").delete()
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        nand.delete()
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        nand.writeBytes(tinyNand(2, 4096))
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        frond.writeBytes(v8WithSd(3))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(3))
        nand.writeBytes(tinyNand(2))
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
    }

    @Test fun v8SiblingNeedsMatchingGeneration() {
        val dir = tmp.newFolder("v8")
        val frond = File(dir, "session.frond").also { it.writeBytes(v8WithSd(3)) }
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(3))
        assertNull(checkImportedSiblings(dir, frond))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(2))
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(3).also { it[64 + 7] = 1 })
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsd())
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        assertFalse(packableName("sd.frondsd.journal-4"))
        assertTrue(ignoredName("sd.frondsd.journal-4"))
        assertFalse(saveTempName("sd.frondsd.journal-4"))
    }

    // The Zodiac's second SD card is media kind 5 in sd2.frondsd.
    @Test fun secondSdCardIsKindFive() {
        val session = v8WithSd(3).also {
            it[92] = 5
            val name = "sd2.frondsd".toByteArray(Charsets.US_ASCII).copyOf(32)
            name.copyInto(it, 96)
        }
        val dir = tmp.newFolder("zodiac2")
        val frond = File(dir, "session.frond").also { it.writeBytes(session) }
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(3))
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        File(dir, "sd.frondsd").delete()
        File(dir, "sd2.frondsd").writeBytes(tinyFrondsdV2(3))
        assertNull(checkImportedSiblings(dir, frond))
        File(dir, "sd2.frondsd").writeBytes(tinyFrondsdV2(2))
        assertEquals("That machine's card files don't match.", checkImportedSiblings(dir, frond))
        assertTrue(packableName("sd2.frondsd"))
        assertTrue(ignoredName("sd2.frondsd.journal-4"))
        assertEquals(3L to 5L, sdCardOf(frond, second = true))
        assertEquals(0L to 1L, sdCardOf(frond))
        assertEquals("sd2.frondsd", sdSettleOf(dir, frond, second = true).sibling)
    }

    // A copy without the card leaves slot 2's card file out too, and a full copy takes it.
    @Test fun copyWithoutCardLeavesSecondSlotOut() {
        val dir = tmp.newFolder("zodiac-copy")
        File(dir, "session.frond").writeBytes(v8WithSd(3))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(3))
        File(dir, "sd2.frondsd").writeBytes(tinyFrondsdV2(3))
        val bare = File(tmp.root, "zodiac-bare")
        assertNull(copyMachine(dir, bare, Long.MAX_VALUE, copyCard = false))
        assertTrue(File(bare, "session.frond").isFile())
        assertFalse(File(bare, "sd.frondsd").exists())
        assertFalse(File(bare, "sd2.frondsd").exists())
        val full = File(tmp.root, "zodiac-full")
        assertNull(copyMachine(dir, full, Long.MAX_VALUE, copyCard = true))
        assertTrue(File(full, "sd.frondsd").isFile() && File(full, "sd2.frondsd").isFile())
    }

    @Test fun zodiacHasTwoCardSlots() {
        val zodiac = Device.byId(Device.ZODIAC_ID)!!
        assertEquals(listOf(0, 2), zodiac.storageSlots.map { it.id })
        assertEquals(listOf(1, 2), zodiac.storageSlots.map { it.label })
        assertFalse(zodiac.linkedCards)
        assertTrue(zodiac.storageSlots[1].families.first().sizes.isNotEmpty())
    }

    // A journal from `from` to from + 1 over a 512-byte card: one record, then the new table.
    private fun journalTo(from: Long, offset: Long, data: ByteArray, newPayload: ByteArray, version: Long = 1): ByteArray {
        val body = "FRONDJNL".toByteArray(Charsets.US_ASCII) + put32(version) + put32(0) + put64(512) + put64(from) +
            put64(from + 1) + put64(1) + put64(1) + ByteArray(8) + put64(offset) + put32(data.size.toLong()) + data +
            put32(CRC32().also { it.update(newPayload) }.value)
        return body + "FRONDEND".toByteArray(Charsets.US_ASCII) + put32(CRC32().also { it.update(body) }.value) + put32(0)
    }

    private fun unpack(dir: File, name: String): File {
        val zip = ByteArrayOutputStream()
        zipPackable(dir, zip)
        val dest = tmp.newFolder(name)
        assertTrue(unzipPackable(ByteArrayInputStream(zip.toByteArray()), dest))
        return dest
    }

    // A save the core didn't finish: the export gets sd.frondsd settled to the .frond's
    // generation, from the journal or the full copy it needs, and no journals.
    @Test fun exportSettlesUnfinishedSave() {
        val oldPayload = ByteArray(512) { 0xa5.toByte() }
        val newPayload = oldPayload.copyOf().also { "abcd".toByteArray().copyInto(it, 8) }
        val dir = tmp.newFolder("pending")
        File(dir, "session.frond").writeBytes(v8WithSd(4))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(3, oldPayload))
        val journal = File(dir, "sd.frondsd.journal-4").also { it.writeBytes(journalTo(3, 8, "abcd".toByteArray(), newPayload)) }
        File(dir, "sd.frondsd.journal-9").writeText("stale")
        val dest = unpack(dir, "settled")
        assertArrayEquals(tinyFrondsdV2(4, newPayload), File(dest, "sd.frondsd").readBytes())
        assertEquals(listOf("sd.frondsd", "session.frond"), dest.list()!!.sorted())
        assertNull(checkImportedSiblings(dest, File(dest, "session.frond")))
        // A damaged journal makes no export.
        journal.writeBytes(journalTo(3, 8, "abcd".toByteArray(), newPayload).also { it[80] = 1 })
        assertThrows(java.io.IOException::class.java) { zipPackable(dir, ByteArrayOutputStream()) }
        // A first save's full copy, with no sd.frondsd yet.
        val first = tmp.newFolder("first")
        File(first, "session.frond").writeBytes(v8WithSd(1))
        File(first, "sd.frondsd.journal-1.full").writeBytes(tinyFrondsdV2(1, newPayload))
        val copied = unpack(first, "copied")
        assertArrayEquals(tinyFrondsdV2(1, newPayload), File(copied, "sd.frondsd").readBytes())
        assertEquals(listOf("sd.frondsd", "session.frond"), copied.list()!!.sorted())
        assertNull(checkImportedSiblings(copied, File(copied, "session.frond")))
    }

    // The core's session saves write version 2 journals.
    @Test fun exportTakesVersion2Journals() {
        val oldPayload = ByteArray(512) { 0xa5.toByte() }
        val newPayload = oldPayload.copyOf().also { "abcd".toByteArray().copyInto(it, 8) }
        val dir = tmp.newFolder("pending-v2")
        File(dir, "session.frond").writeBytes(v8WithSd(4))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(3, oldPayload))
        File(dir, "sd.frondsd.journal-4").writeBytes(journalTo(3, 8, "abcd".toByteArray(), newPayload, version = 2))
        val dest = unpack(dir, "settled-v2")
        assertArrayEquals(tinyFrondsdV2(4, newPayload), File(dest, "sd.frondsd").readBytes())
        assertEquals(listOf("sd.frondsd", "session.frond"), dest.list()!!.sorted())
    }

    // A recovery left with an unfinished save: adopting it moves the journal it needs along with
    // sd.frondsd, or the full copy in place of sd.frondsd.
    @Test fun adoptRecoveryMovesUnfinishedSave() {
        val oldPayload = ByteArray(512) { 0xa5.toByte() }
        val newPayload = oldPayload.copyOf().also { "abcd".toByteArray().copyInto(it, 8) }
        val recovery = tmp.newFolder("before-exchange")
        val frond = File(recovery, "before-exchange.frond").also { it.writeBytes(v8WithSd(4)) }
        File(recovery, "sd.frondsd").writeBytes(tinyFrondsdV2(3, oldPayload))
        val journal = journalTo(3, 8, "abcd".toByteArray(), newPayload)
        File(recovery, "sd.frondsd.journal-4").writeBytes(journal)
        File(recovery, "ms.frondms").writeText("ms")
        val dest = tmp.newFolder("adopted")
        assertTrue(moveRecoveryCards(recovery, frond, dest))
        assertEquals(listOf("ms.frondms", "sd.frondsd", "sd.frondsd.journal-4"), dest.list()!!.sorted())
        assertArrayEquals(journal, File(dest, "sd.frondsd.journal-4").readBytes())
        File(dest, "session.frond").writeBytes(v8WithSd(4))
        assertArrayEquals(tinyFrondsdV2(4, newPayload), File(unpack(dest, "adoptedZip"), "sd.frondsd").readBytes())
        // A full copy goes in as sd.frondsd.
        val full = tmp.newFolder("full")
        val fullFrond = File(full, "session.frond").also { it.writeBytes(v8WithSd(5)) }
        File(full, "sd.frondsd").writeBytes(tinyFrondsdV2(4, oldPayload))
        File(full, "sd.frondsd.journal-5.full").writeBytes(tinyFrondsdV2(5, newPayload))
        val fullDest = tmp.newFolder("fullAdopted")
        assertTrue(moveRecoveryCards(full, fullFrond, fullDest))
        assertEquals(listOf("sd.frondsd"), fullDest.list()!!.sorted())
        assertArrayEquals(tinyFrondsdV2(5, newPayload), File(fullDest, "sd.frondsd").readBytes())
    }

    // An export that fails partway, here on a damaged journal, deletes its target.
    @Test fun failedExportDeletesTarget() {
        val oldPayload = ByteArray(512) { 0xa5.toByte() }
        val newPayload = oldPayload.copyOf().also { "abcd".toByteArray().copyInto(it, 8) }
        val dir = tmp.newFolder("damaged")
        File(dir, "session.frond").writeBytes(v8WithSd(4))
        File(dir, "sd.frondsd").writeBytes(tinyFrondsdV2(3, oldPayload))
        File(dir, "sd.frondsd.journal-4").writeBytes(journalTo(3, 8, "abcd".toByteArray(), newPayload).also { it[80] = 1 })
        val target = File(tmp.root, "out.zip")
        assertNotNull(exportPackable(dir, { target.outputStream() }, { target.delete() }))
        assertFalse(target.exists())
        File(dir, "sd.frondsd.journal-4").writeBytes(journalTo(3, 8, "abcd".toByteArray(), newPayload))
        var deleted = false
        assertNull(exportPackable(dir, { target.outputStream() }, { deleted = true }))
        assertFalse(deleted)
        assertTrue(target.length() > 0)
    }

    @Test fun norMd5ReadsV8() {
        val metadata = byteArrayOf(1, 2, 3)
        val nor = ByteArray(5000) { (it * 7).toByte() }
        val packed = ByteArrayOutputStream().also { out ->
            java.util.zip.DeflaterOutputStream(out).use { it.write(metadata + nor) }
        }.toByteArray()
        val frond = File(tmp.newFolder("md5"), "session.frond")
        frond.writeBytes(v8WithSd(1, packed, metadata.size.toLong(), nor.size.toLong()))
        val want = java.security.MessageDigest.getInstance("MD5").digest(nor).joinToString("") { "%02x".format(it) }
        assertEquals(want, Sessions.norMd5(frond))
    }

    @Test fun emateSavedFirmwareControlsDockEligibility() {
        val emate = checkNotNull(Device.byId("apple-emate300"))
        val nor = File(tmp.root, "installed.rom")
        val frond = File(tmp.newFolder("emate"), "session.frond")
        fun save(vararg records: String) {
            val metadata = records.joinToString("\n").toByteArray()
            val packed = ByteArrayOutputStream().also { output ->
                java.util.zip.DeflaterOutputStream(output).use { it.write(metadata + ByteArray(4096)) }
            }.toByteArray()
            val bytes = v8WithSd(1, packed, metadata.size.toLong(), emate.norSize)
            emate.id.toByteArray(Charsets.US_ASCII).copyOf(32).copyInto(bytes, 8)
            frond.writeBytes(bytes)
        }
        save()
        val stock = Firmware.runningDevice(emate, frond.parentFile, nor)
        assertTrue(stock.infraredPrinter && stock.runs(Device.LID) && stock.newtonDock)
        assertEquals(SyncProtocol.NEWTON, SyncProtocol.forDevice(stock))

        save("any-firmware")
        val diagnostics = Firmware.runningDevice(emate, frond.parentFile, nor)
        assertTrue(diagnostics.emateDiagnostics && diagnostics.runs(Device.LID))
        assertFalse(diagnostics.newtonDock)
        assertNull(SyncProtocol.forDevice(diagnostics))
        assertFalse(SyncProtocol.startsFromBar(diagnostics))
    }

    @Test fun copyCancelAndLeftovers() {
        val from = tmp.newFolder("cfrom")
        File(from, "session.frond").writeText("session")
        File(from, "sd.frondsd").writeBytes(ByteArray(3_000_000) { 1 })
        val cancelled = File(tmp.root, "cancelled")
        assertEquals(COPY_CANCELLED, copyMachine(from, cancelled, 1L shl 30) { true })
        assertFalse(cancelled.exists())
        var calls = 0
        val midway = File(tmp.root, "midway")
        assertEquals(COPY_CANCELLED, copyMachine(from, midway, 1L shl 30) { ++calls > 3 })
        assertFalse(midway.exists())
        // A first save's full card copy with no sd.frondsd still gets its card.
        val fresh = tmp.newFolder("fresh")
        File(fresh, "session.frond").writeBytes(v8WithSd(1))
        File(fresh, "sd.frondsd.journal-1.full").writeBytes(tinyFrondsdV2(1, ByteArray(512) { 2 }))
        val dest = File(tmp.root, "freshCopy")
        assertNull(copyMachine(fresh, dest, 1L shl 30))
        assertTrue(File(dest, "sd.frondsd").isFile)
        // A folder left by a crashed copy goes once old, unless a copy is running.
        val root = tmp.newFolder("root")
        val left = File(root, "abc").also { it.mkdirs() }
        File(left, COPY_PART).writeText("")
        File(left, "session.frond").writeText("x")
        val now = System.currentTimeMillis()
        removeStaleImports(root, now)
        assertTrue(left.exists())
        left.walkTopDown().forEach { it.setLastModified(now - 3_600_000) }
        activeImports.add("abc")
        removeStaleImports(root, now)
        assertTrue(left.exists())
        activeImports.remove("abc")
        removeStaleImports(root, now)
        assertFalse(left.exists())
    }
}

class SessionsDuplicateTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun copyNamesCountOnFromTheBase() {
        val taken = setOf("Palm TX", "Palm TX 2", "Zire 72")
        assertEquals("Palm TX", baseName("Palm TX", taken))
        assertEquals("Palm TX", baseName("Palm TX 2", taken))
        assertEquals("Palm TX", baseName("Palm TX 12", taken))
        assertEquals("Zire 72", baseName("Zire 72", taken))
        assertEquals("Palm TX 2", baseName("Palm TX 2", setOf("Palm TX 2")))
        assertEquals("7", baseName("7", taken))
        assertEquals("Zire 72 2", copyName("Zire 72", setOf("Zire 72")))
        assertEquals("Palm TX 2", copyName("Palm TX", setOf("Palm TX")))
        assertEquals("Palm TX 3", copyName("Palm TX", setOf("Palm TX", "Palm TX 2")))
        assertEquals("Palm TX 3", copyName("Palm TX 2", setOf("Palm TX", "Palm TX 2")))
        assertEquals("Palm TX 4", copyName("Palm TX 2", setOf("Palm TX", "Palm TX 2", "Palm TX 3")))
    }

    @Test fun copyIsIndependentAndCleanedUp() {
        val from = tmp.newFolder("from")
        File(from, "session.frond").writeText("session")
        File(from, "session.frond.settings.json").writeText("{}")
        File(from, "sd.frondsd").writeBytes(ByteArray(100_000) { 7 })
        File(from, "x.frond.tmp-1").writeText("temp")
        val dest = File(tmp.root, "to")
        assertNull(copyMachine(from, dest, 1L shl 30))
        assertEquals("session", File(dest, "session.frond").readText())
        assertEquals(100_000L, File(dest, "sd.frondsd").length())
        assertFalse(File(dest, "x.frond.tmp-1").exists())
        File(from, "sd.frondsd").writeText("changed")
        assertEquals(100_000L, File(dest, "sd.frondsd").length())
        // Not enough space leaves nothing behind.
        val full = File(tmp.root, "full")
        assertNotNull(copyMachine(from, full, 1000L))
        assertFalse(full.exists())
        // A copy that fails part way is removed.
        val blocked = File(tmp.root, "blocked")
        File(from, "sd.frondsd").setReadable(false)
        assertNotNull(copyMachine(from, blocked, 1L shl 30))
        assertFalse(blocked.exists())
    }
}
