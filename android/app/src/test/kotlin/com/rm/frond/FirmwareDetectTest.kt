package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.RandomAccessFile

class FirmwareDetectTest {

    @Test fun poodleSetupUsesOneNandAndNoUsbHost() {
        val device = checkNotNull(Device.byId("sharp-zaurus-sl-b500"))
        val picks = ZaurusImages.Picks(nand = "content://frond.test/poodle")
        assertTrue(picks.ready(device))
        assertFalse(picks.copy(nand = null).ready(device))
        assertFalse(device.zaurusUsbHost)
        assertFalse(device.zaurusHasInternalCf)
        assertTrue(device.hardResetWorks)
        assertEquals(Engine.FAST, device.defaultEngine)
        val rows = RunningMenu.rows(device, RunningMenu.State(zaurusUpdateMode = true))
        val update = rows.single { it.id == RunningMenu.Id.UPDATE_MODE }
        assertFalse(update.enabled)
        assertEquals(RunningMenu.NO_UPDATE_MODE, update.note)
    }

    @Test fun poodleAcceptsStockNand() {
        val stock = System.getenv("FROND_TEST_POODLE_NAND")?.let(::File)
        assumeTrue("Set FROND_TEST_POODLE_NAND to a private stock NAND image", stock != null)
        assertTrue(checkNotNull(stock).isFile)
        val device = checkNotNull(Device.byId("sharp-zaurus-sl-b500"))
        val machine = tmp.newFolder()
        stock.copyTo(File(machine, ZaurusImages.NAND))
        assertNull(ZaurusImages.portableError(machine, saved = false, device))
    }

    @Test fun collieTakesOneCompleteNorImage() {
        val device = checkNotNull(Device.byId(Device.COLLIE_ID)
            ?: stagedFirmwareDevices.firstOrNull { it.collie })
        assertTrue(device.sdSlot && device.sdWriteProtection)
        val available = Device.byId(Device.COLLIE_ID) != null
        val image = tmp.newFile("OSPACK")
        RandomAccessFile(image, "rw").use { flash ->
            flash.setLength(16L shl 20)
            flash.seek(0x1d64)
            flash.writeBytes("SHARP-ROMIMAGE00")
            flash.seek(0xc0024)
            flash.writeInt(0x18286f01)
            flash.seek(0x1c0000)
            flash.writeInt(0x453dcd28)
        }
        assertTrue(ZaurusImages.collieNor(image.path))
        assertEquals(device.takeIf { available }, Firmware.detect(image))
        assertEquals(if (available) null else "The Sharp Zaurus SL-5500 isn't available yet.",
            Firmware.check(device, image, null))
        assertNotNull(Firmware.check(device, image, image))
        assertEquals("This firmware is for the Sharp Zaurus SL-5500.",
            Firmware.check(Device.TX, image, null))
        assertEquals("NOR image (OSPACK)", device.firmwareLabel)
        assertEquals(Engine.FAST, device.defaultEngine)
        assertTrue(device.engineChoice)
        assertFalse(device.zaurus)
        assertTrue(device.hardResetWorks)
        assertTrue(device.keyboardChoice)
        assertTrue(device.headphonesSupported)
        assertTrue(device.externalPower)
        assertTrue(device.zaurusPcLink)
        fun pcLink(mode: RunningSheets.ZaurusUsbMode): RunningMenu.Row =
            RunningMenu.rows(device, RunningMenu.State(zaurusUsbCable = mode)).single { it.id == RunningMenu.Id.PC_LINK }
        assertTrue(pcLink(RunningSheets.ZaurusUsbMode.OFF).enabled)
        assertFalse(pcLink(RunningSheets.ZaurusUsbMode.PC_LINK).enabled)
        assertFalse(device.usbNetwork)
        assertFalse(device.gdbServer)
        RandomAccessFile(image, "rw").use { flash ->
            flash.seek(0x1c0000)
            flash.writeInt(0)
        }
        assertFalse(ZaurusImages.collieNor(image.path))
        assertNotNull(Firmware.check(device, image, null))
        RandomAccessFile(image, "rw").use { flash -> flash.setLength(image.length() - 1) }
        assertFalse(ZaurusImages.collieNor(image.path))
        val unsupported = Firmware.Unsupported(true)
        assertNotNull(Firmware.check(device, image, null, unsupported = unsupported))
        assertFalse(unsupported.used)
    }

    @Test fun tosaTakesOneStockNandImage() {
        val device = checkNotNull(Device.byId(Device.ZAURUS_TOSA_ID))
        assertTrue(device.zaurusTosa)
        assertFalse(device.zaurusHasInternalCf)
        assertFalse(ZaurusImages.Picks().ready(device))
        assertTrue(ZaurusImages.Picks(nand = "content://fixture/SYST0006.DBK").ready(device))
    }

    @Test fun a300Nor() {
        val device = checkNotNull(Device.byId(Device.A300_ID))
        assertTrue(device.coreDefaultsFast)
        assertTrue(device.hardResetWorks)
        assertTrue(device.sdWriteProtection)
        assertTrue(device.headphonesSupported)
        assertTrue(device.compactFlash)
        val unknown = tmp.newFile("unknown-a300.nb0")
        RandomAccessFile(unknown, "rw").use { it.setLength(a300UpdaterBytes) }
        assertFalse(Firmware.a300Stock(unknown))
        assertNotNull(Firmware.check(device, unknown, null))

        val directory = System.getenv("FROND_ZAURUS_A300_IMAGES") ?: return
        val rom = File(directory, "all.nb0")
        assertTrue(Firmware.a300Stock(rom))
        assertNull(Firmware.check(device, rom, null))
        assertNotNull(Firmware.check(device, rom, rom))
        assertEquals(device, Firmware.detect(rom))
    }

    @Test fun nokia770TakesOnePreparedNandImage() {
        val device = checkNotNull(Device.byId("nokia-770"))
        val flash = tmp.newFile("nokia-nand.bin")
        RandomAccessFile(flash, "rw").use { image ->
            image.setLength(2112L * 65536)
            image.seek(64L * 2112)
            image.writeBytes("ConF")
            image.seek(64L * 2112 + 8)
            image.writeBytes("product")
            image.seek(64L * 2112 + 36)
            image.writeBytes("SU-18")
            image.seek(256L * 2112 + 36)
            image.writeInt(Integer.reverseBytes(0x016f2818))
            image.writeInt(0)
            image.writeInt(Integer.reverseBytes(1 shl 20))
        }
        assertEquals(device, Firmware.detect(flash))
        assertNull(Firmware.check(device, flash, null))
        assertNotNull(Firmware.check(device, flash, flash))
        assertEquals("mmc", device.storageSlot)
        assertTrue(CardChoices.fits(device, "mmc", 64))
        assertTrue(CardChoices.mmcImageFits(512L shl 20, listOf(device)))
        assertFalse(CardChoices.fits(device, "sd", 64))
        RandomAccessFile(flash, "rw").use { it.setLength(flash.length() - 1) }
        assertNotNull(Firmware.check(device, flash, null))
    }

    @Test fun nokiaN8x0PreparedImagesMatchTheirSpecificDevice() {
        val n800 = checkNotNull(Device.byId("nokia-n800"))
        val n810 = checkNotNull(Device.byId("nokia-n810"))
        val image = tmp.newFile("onenand.bin")
        RandomAccessFile(image, "rw").use { flash ->
            flash.setLength(2112L * 131072)
            flash.seek(64L * 2112)
            flash.writeBytes("ConF")
            flash.seek(64L * 2112 + 8)
            flash.writeBytes("product")
            flash.seek(64L * 2112 + 36)
            flash.writeBytes("RX-34")
            flash.seek(256L * 2112 + 36)
            flash.writeInt(Integer.reverseBytes(0x016f2818))
            flash.writeInt(0)
            flash.writeInt(Integer.reverseBytes(1 shl 20))
        }
        assertEquals(n800, Firmware.detect(image))
        assertNull(Firmware.check(n800, image, null))
        assertNotNull(Firmware.check(n810, image, null))
        RandomAccessFile(image, "rw").use { flash ->
            flash.seek(64L * 2112 + 36)
            flash.writeBytes("RX-44")
        }
        assertEquals(n810, Firmware.detect(image))
        assertNull(Firmware.check(n810, image, null))
        assertNotNull(Firmware.check(n800, image, null))
        assertNotNull(Firmware.check(n810, image, image))
        for (device in listOf(n800, n810)) {
            assertEquals(2, device.storageSlots.size)
            assertEquals(Engine.FAST, device.defaultEngine)
            assertFalse(device.palmOs)
            assertTrue(device.hardResetWorks)
            for (capability in listOf(Device.NETWORK, Device.USB, Device.USB_HOST, Device.BLUETOOTH, Device.CAMERA, Device.MICROPHONE)) {
                assertTrue(device.runs(capability))
            }
        }
    }

    @Test fun nokiaN900RequiresAnImportedMachine() {
        val n900 = checkNotNull(Device.byId("nokia-n900"))
        val image = tmp.newFile("rx51-onenand.bin")
        RandomAccessFile(image, "rw").use { flash ->
            flash.setLength(2112L * 131072)
            flash.seek(64L * 2112)
            flash.writeBytes("ConF")
            flash.seek(64L * 2112 + 8)
            flash.writeBytes("product")
            flash.seek(64L * 2112 + 36)
            flash.writeBytes("RX-51")
            flash.seek(384L * 2112 + 36)
            flash.writeInt(Integer.reverseBytes(0x016f2818))
            flash.writeInt(0)
            flash.writeInt(Integer.reverseBytes(1 shl 20))
        }
        assertEquals(n900, Firmware.detect(image))
        assertTrue(Firmware.check(n900, image, null)?.contains("--prepare-n900") == true)
        assertEquals(2, n900.storageSlots.size)
        assertTrue(n900.maemoInternalStorage)
        assertTrue(n900.hardResetWorks)
        assertTrue(n900.keyboardChoice)
        assertEquals(Engine.EXACT, n900.defaultEngine)
        RandomAccessFile(image, "rw").use { flash ->
            flash.seek(384L * 2112 + 36)
            flash.writeInt(0)
        }
        assertNull(Firmware.detect(image))
    }

    @Test fun treoStockUpdatersProduceUsablePairs() {
        val directory = System.getenv("TREO650_UPDATERS")
        assumeTrue("Set TREO650_UPDATERS for the two stock Treo updater fixtures.", !directory.isNullOrEmpty())
        val root = File(checkNotNull(directory))
        val gsm = File(root, "Treo_650_Updater_1_20_LAP.zip")
        val sprint = File(root, "Treo_650_Updater_1_12.zip")
        val target = tmp.newFolder("treo-firmware")
        var selected: TreoFirmware.Variant? = null
        fun install(source: File) = TreoFirmware.install(target, source) { variant ->
            selected = variant
            null
        }
        fun assertPair(variant: TreoFirmware.Variant) {
            val folder = File(target, variant.key)
            val ipl = File(folder, "nor.bin")
            assertEquals(variant, TreoFirmware.variant(ipl))
            assertTrue(TreoFirmware.valid(ipl, File(folder, "nand.bin")))
        }
        assertTrue(TreoFirmware.updater(gsm))
        assertTrue(TreoFirmware.updater(sprint))
        assertNull(install(gsm))
        assertEquals(TreoFirmware.gsm, selected)
        assertPair(TreoFirmware.gsm)
        assertNull(install(sprint))
        assertEquals(TreoFirmware.sprint, selected)
        assertPair(TreoFirmware.sprint)

        val keep = File(target, "sprint/kept").apply { writeText("sprint") }
        assertTrue(File(target, "gsm/nand.bin").delete())
        assertNull(install(gsm))
        assertEquals(TreoFirmware.gsm, selected)
        assertPair(TreoFirmware.gsm)
        assertPair(TreoFirmware.sprint)
        assertNull(install(sprint))
        assertEquals("sprint", keep.readText())
    }

    @Test fun h4350TakesOneRawDiskOnChipImage() {
        val device = checkNotNull(Device.byId(Device.H4350_ID))
        val flash = tmp.newFile("h4350.raw")
        val secondary = File(tmp.root, "nand.bin")
        val geometry = 1056L * 32
        val first = 8
        val last = 100
        val xip = first * geometry + 2 * 1056 + 0x40
        RandomAccessFile(flash, "rw").use { image ->
            fun put(at: Long, bytes: ByteArray) { image.seek(at); image.write(bytes) }
            fun word(at: Long, value: Int) {
                put(at, ByteArray(4) { (value ushr (8 * it)).toByte() })
            }
            image.setLength(34_603_008)
            put(0, ByteArray(1024) { 0xff.toByte() })
            val header = 3 * geometry
            put(header, "BNAND".toByteArray())
            word(header + 12, 1)
            word(header + 16, 2)
            word(header + 64, last - first + 1)
            word(header + 68, first)
            word(header + 72, last)
            word(header + 76, 0x40000000)
            val mbr = first * geometry
            put(mbr + 450, byteArrayOf(0x21))
            word(mbr + 454, 4)
            word(mbr + 458, 0x180000 / 512)
            put(mbr + 510, byteArrayOf(0x55, 0xaa.toByte()))
            put(xip, "ECEC".toByteArray())
        }
        assertEquals(device, Firmware.detect(flash))
        assertNull(Firmware.check(device, flash, null))
        assertTrue(Firmware.ready(device, flash, secondary))
        assertEquals("The HP iPAQ h4350 takes one DiskOnChip image.", Firmware.check(device, flash, flash))
        assertEquals("This is an HP iPAQ h4350 DiskOnChip image. Choose HP iPAQ h4350.", Firmware.check(Device.E2, flash, null))
        assertEquals("This DiskOnChip image is for the HP iPAQ h4350.", Firmware.check(Device.E2, secondary, flash))
        RandomAccessFile(flash, "rw").use { image ->
            image.seek(xip)
            image.write("junk".toByteArray())
        }
        assertNull(Firmware.detect(flash))
        assertEquals("Missing h4350 kernel XIP signature", Firmware.check(device, flash, null))
        assertFalse(Firmware.ready(device, flash, secondary))
    }

    @Test fun palmZ22TakesOneRawNandImage() {
        val device = checkNotNull(Device.byId("palm-z22"))
        assertEquals("NAND image", device.firmwareLabel)
        assertFalse(device.hasSecondaryNand)
        val nand = tmp.newFile("boot-nand.bin")
        val secondary = File(tmp.root, "nand.bin")
        RandomAccessFile(nand, "rw").use { file ->
            file.setLength(34_603_008)
            fun put(at: Long, bytes: ByteArray) { file.seek(at); file.write(bytes) }
            put(0, byteArrayOf(0x18, 0xf0.toByte(), 0x9f.toByte(), 0xe5.toByte()))
            put(0x40, "sectIPL1".toByteArray())
            put(0x58, "TIGA".toByteArray())
            put(0x1a0, byteArrayOf(4, 0, 0, 0x4c))
            put(0x5a4, byteArrayOf(0x0c, 0, 0, 0x4e))
            put(0x14a10, "sectSPL1".toByteArray())
        }
        assertEquals(device, Firmware.detect(nand))
        assertNull(Firmware.check(device, nand, null))
        assertTrue(Firmware.ready(device, nand, secondary))
        assertEquals("The Palm Z22 takes one NAND image.", Firmware.check(device, nand, nand))
        assertEquals("This is a Palm Z22 NAND image. Choose Palm Z22.", Firmware.check(Device.E2, nand, null))
        RandomAccessFile(nand, "rw").use { it.setLength(32L shl 20) }
        assertNull(Firmware.detect(nand))
        assertNotNull(Firmware.check(device, nand, null))
        assertFalse(Firmware.ready(device, nand, secondary))
    }
    @Test fun hp360lxTakesStockRomAndErasedFlashPadding() {
        val hp = Device.shown.first { it.hp360lx }
        assertEquals("ROM image", hp.firmwareLabel)
        assertTrue(hp.keyboardChoice)
        val rom = tmp.newFile()
        val header = 0x9066acL
        val size = 0x9086a8L
        val base = 0x80000000L
        val module = header + 0x54
        RandomAccessFile(rom, "rw").use { file ->
            file.setLength(size)
            listOf(0x00090009L, 0x0009d001L, 0x0009402bL, 0x8000b578L)
                .forEachIndexed { index, word -> le32(file, index * 4L, word) }
            le32(file, header + 8, base)
            le32(file, header + 12, base + size)
            le32(file, header + 16, 125)
            le32(file, header + 48, 146)
            le32(file, module + 16, base + 0x100)
            le32(file, module + 20, base + 0x200)
            le32(file, module + 24, base + 0x300)
            file.seek(0x100)
            file.write("hplib.dll\u0000".toByteArray())
        }
        assertEquals(hp, Firmware.detect(rom))
        assertNull(Firmware.check(hp, rom, null))
        assertNotNull(Firmware.check(hp, rom, rom))
        assertNotNull(Firmware.check(Device.TX, rom, null))
        RandomAccessFile(rom, "rw").use { file ->
            val dump = 32L shl 20
            val padding = ByteArray(32768) { -1 }
            file.seek(size)
            while (file.filePointer < dump) {
                file.write(padding, 0, minOf(dump - file.filePointer, padding.size.toLong()).toInt())
            }
            assertEquals(hp, Firmware.detect(rom))
            file.seek(dump - 1)
            file.write(0)
        }
        assertNotNull(Firmware.check(hp, rom, null))
    }

    @get:Rule val tmp = TemporaryFolder()

    private fun le32(file: RandomAccessFile, at: Long, value: Long) {
        file.seek(at)
        file.write(byteArrayOf(value.toByte(), (value shr 8).toByte(), (value shr 16).toByte(), (value shr 24).toByte()))
    }

    // A NOR of the given size with a Palm card header at headerAt, or none.
    private fun nor(size: Long, headerAt: Long? = null, palm: Boolean = true): File {
        val f = tmp.newFile()
        RandomAccessFile(f, "rw").use { file ->
            file.setLength(size)
            if (headerAt != null) {
                le32(file, headerAt + 8, 0xfeedbeefL)
                le32(file, headerAt + 0x80, if (palm) 0x50616c6dL else 0x48616e64L)
                le32(file, headerAt + 0x84, 0x68737072L)
            }
        }
        return f
    }

    @Test fun e2HeaderIsE2() {
        val f = nor(8L shl 20, 0x20000)
        assertEquals(Firmware.Header.E2, Firmware.header(f))
        assertEquals(Device.E2, Firmware.detect(f))
    }

    @Test fun e2HeaderInTheWrongPlaceIsStillE2() {
        val f = nor(8L shl 20, 0x40000)
        assertEquals(Firmware.Header.E2_WRONG_PLACE, Firmware.header(f))
        assertEquals(Device.E2, Firmware.detect(f))
        // The check then says what's wrong with it.
        assertEquals("This E2 NOR image doesn't have its header at 0x20000.", Firmware.check(Device.E2, f, null))
    }

    @Test fun sixteenMibWithoutE2HeaderIsTx() {
        assertEquals(Device.TX, Firmware.detect(nor(16L shl 20)))
        assertEquals(Device.TX, Firmware.detect(nor(16L shl 20, 0, palm = false)))
    }

    @Test fun e2HeaderWinsOverTxSize() {
        assertEquals(Device.E2, Firmware.detect(nor(16L shl 20, 0x20000)))
    }

    @Test fun e2DenvfsRequiresFullIdentity() {
        fun denvfs(size: Long = 6L shl 20, at: Long = 0x20000): File = nor(size, at).also { f ->
            RandomAccessFile(f, "rw").use { file ->
                file.seek(at + 0x10); file.write("rePalm\u0000".toByteArray(Charsets.US_ASCII))
                file.seek(at + 0x30); file.write("Dmitry.GR\u0000".toByteArray(Charsets.US_ASCII))
                le32(file, at + 0x6c, size - at)
            }
        }
        val f = denvfs()
        assertEquals(Device.E2, Firmware.detect(f))
        assertEquals("e2-denvfs", Firmware.inspect(f).variant?.id)
        assertNull(Firmware.check(Device.E2, f, null))
        org.junit.Assert.assertNotNull(Firmware.check(Device.TX, f, null))
        org.junit.Assert.assertNotNull(Firmware.check(Device.byId("palm-e2-franken")!!, f, null))
        val nand = tmp.newFile()
        RandomAccessFile(nand, "rw").use { it.setLength(Device.E2.nandSize) }
        assertNull(Firmware.check(Device.E2, f, nand))
        RandomAccessFile(nand, "rw").use { it.setLength(Device.E2.nandSize - 528) }
        org.junit.Assert.assertNotNull(Firmware.check(Device.E2, f, nand))
        for (offset in listOf(0x10L, 0x16L, 0x30L, 0x39L, 0x6cL, 0x80L, 0x84L)) {
            val wrong = denvfs()
            RandomAccessFile(wrong, "rw").use { it.seek(0x20000 + offset); it.writeByte(120) }
            assertNull(Firmware.inspect(wrong).variant)
            org.junit.Assert.assertNotNull(Firmware.check(Device.E2, wrong, null))
        }
        val e3 = Device.byId("palm-e2-franken")!!
        assertEquals("This is a Tungsten E2 NOR image. Choose Tungsten E2.", Firmware.check(e3, f, null))
        for (wrong in listOf(denvfs((6L shl 20) - 1), denvfs(at = 0x40000), nor(6L shl 20, 0x20000))) {
            assertNull(Firmware.inspect(wrong).variant)
            org.junit.Assert.assertNotNull(Firmware.check(Device.E2, wrong, null))
        }
    }

    @Test fun e3DetectionAndImportChecks() {
        val e3 = Device.byId("palm-e2-franken")!!
        fun e3Nor(size: Long = e3.norSize, at: Long = e3.headerOffset): File = nor(size, at).also { f ->
            RandomAccessFile(f, "rw").use { le32(it, at + 0x84, e3.halId) }
        }
        val f = e3Nor()
        assertEquals(e3, Firmware.detect(f))
        assertNull(Firmware.check(e3, f, null))
        val nand = tmp.newFile()
        RandomAccessFile(nand, "rw").use { it.setLength(e3.nandSize) }
        assertNull(Firmware.check(e3, f, nand))
        RandomAccessFile(nand, "rw").use { it.setLength(e3.nandSize - 528) }
        org.junit.Assert.assertNotNull(Firmware.check(e3, f, nand))
        org.junit.Assert.assertNotNull(Firmware.check(e3, e3Nor(16L shl 20), null))
        org.junit.Assert.assertNotNull(Firmware.check(e3, e3Nor(at = 0x40000), null))
        org.junit.Assert.assertNotNull(Firmware.check(e3, nor(e3.norSize), null))
        org.junit.Assert.assertNotNull(Firmware.check(e3, nor(e3.norSize, 0x20000), null))
        assertEquals("This is a Tungsten E3 NOR image. Choose Tungsten E3.", Firmware.check(Device.E2, f, null))
        assertEquals("This is a Tungsten E3 NOR image. Choose Tungsten E3.", Firmware.check(Device.TX, f, null))
        assertEquals("This is a Tungsten E2 NOR image. Choose Tungsten E2.", Firmware.check(e3, nor(16L shl 20, 0x20000), null))
    }

    private fun card(file: RandomAccessFile, at: Long, length: Long) {
        le32(file, at + 8, 0xfeedbeefL)
        file.seek(at + 0x10)
        file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
        le32(file, at + 0x6c, length)
        le32(file, at + 0x80, 0x50616c6dL)
        le32(file, at + 0x84, 0x615a3732L)
    }

    // A Zire 72 NOR: a small card at 0 and a big card at 0x20000 to the end.
    private fun zire(size: Long = Device.ZIRE72.norSize, big: Boolean = true): File {
        val f = tmp.newFile()
        RandomAccessFile(f, "rw").use { file ->
            file.setLength(size)
            card(file, 0, 0x20000)
            if (big) card(file, 0x20000, size - 0x20000)
        }
        return f
    }

    @Test fun zireCardsAreZire() {
        val f = zire()
        assertEquals(Firmware.Header.ZIRE72, Firmware.header(f))
        assertEquals(Device.ZIRE72, Firmware.detect(f))
        assertNull(Firmware.check(Device.ZIRE72, f, null))
    }

    @Test fun zireWithoutItsBigCardIsRefused() {
        val f = zire(big = false)
        assertEquals(Firmware.Header.ZIRE72_BAD_LAYOUT, Firmware.header(f))
        assertEquals(Device.ZIRE72, Firmware.detect(f))
        assertEquals("This Zire 72 NOR image doesn't have a small card at 0x0 and a big card at 0x20000.",
            Firmware.check(Device.ZIRE72, f, null))
    }

    @Test fun zireChecks() {
        val nand = tmp.newFile().apply { writeBytes(ByteArray(16)) }
        assertEquals("The Zire 72 has no NAND. Leave the NAND image empty.", Firmware.check(Device.ZIRE72, zire(), nand))
        assertEquals("This is a Zire 72 NOR image. Choose Zire 72.", Firmware.check(Device.TX, zire(), nand))
        assertEquals("This is a Zire 72 NOR image. Choose Zire 72.", Firmware.check(Device.E2, zire(), null))
        assertEquals("Choose a 14,942,208-byte NOR image for the Zire 72.", Firmware.check(Device.ZIRE72, nor(8L shl 20, 0x20000), null))
        assertEquals("Choose a 14,942,208-byte NOR image for the Zire 72.", Firmware.check(Device.ZIRE72, nor(16L shl 20), null))
        // The big card runs to the end, so a wrong size is reported before the header.
        assertEquals("Choose a 14,942,208-byte NOR image for the Zire 72.",
            Firmware.check(Device.ZIRE72, zire(16L shl 20, big = false), null))
    }

    @Test fun otherFilesAreNotDetected() {
        assertNull(Firmware.detect(nor(8L shl 20)))
        assertNull(Firmware.detect(nor(8L shl 20, 0x20000, palm = false)))
        assertNull(Firmware.detect(nor(0)))
        val text = tmp.newFile().apply { writeText("not a Palm") }
        assertNull(Firmware.detect(text))
        assertNull(Firmware.detect(File(tmp.root, "missing.bin")))
    }
    @Test fun profileHeaderAndLayoutDoNotRequireADeviceBranch() {
        val fixture = Device.E2.copy(id = "test-fixture", label = "Fixture", halId = 0x12345678L, headerOffset = 0x40000)
        val f = nor(fixture.norSize, 0x40000)
        RandomAccessFile(f, "rw").use { le32(it, 0x40084, fixture.halId) }
        val info = Firmware.inspect(f, listOf(fixture))
        assertEquals(fixture, info.device)
        assertEquals(true, info.validLayout)
        assertNull(Firmware.check(fixture, f, null))
        val wrongOffset = fixture.copy(headerOffset = 0x20000)
        assertEquals(false, Firmware.inspect(f, listOf(wrongOffset)).validLayout)
        assertEquals("This Fixture NOR image has an invalid card layout.", Firmware.check(wrongOffset, f, null))
    }


    // A Dana ROM's layout: a VZ small card at 0, a second card at 32 KiB, padding to 6 MiB.
    private fun dana(size: Long = 6L shl 20, mutate: (java.io.RandomAccessFile) -> Unit = {}): File {
        val dana = Device.byId("alphasmart-dana")!!
        fun be(file: RandomAccessFile, at: Long, value: Long, bytes: Int) {
            file.seek(at)
            for (i in bytes - 1 downTo 0) file.write(((value shr (8 * i)) and 0xff).toInt())
        }
        fun card(file: RandomAccessFile, at: Long, length: Long) {
            file.seek(at + 0x10)
            file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
            be(file, at + 4, 0x10000000L + at + 0x2a2, 4)
            be(file, at + 8, 0xfeedbeefL, 4)
            be(file, at + 0x0c, 5, 2)
            be(file, at + 0x0e, 0x0040, 2)
            be(file, at + 0x6c, length, 4)
            be(file, at + 0x7e, dana.companyId, 4)
            be(file, at + 0x82, dana.halId, 4)
        }
        val f = tmp.newFile()
        RandomAccessFile(f, "rw").use { file ->
            file.setLength(size)
            card(file, 0, 0x8000)
            card(file, 0x8000, 0x200000)
            mutate(file)
        }
        return f
    }

    @Test fun danaRomIsAcceptedForTheDanaAndTheWireless() {
        val rom = dana()
        assertEquals(Device.byId("alphasmart-dana"), Firmware.detect(rom))
        assertNull(Firmware.check(Device.byId("alphasmart-dana")!!, rom, null))
        assertNull(Firmware.check(Device.byId("alphasmart-dana-wireless")!!, rom, null))
    }

    // Allow unsupported ROMs on the 68k devices: a ROM recognised as another device is taken with the setting on.
    @Test fun palm68kRomRecognisedAsAnotherDeviceFollowsTheSetting() {
        val rom = dana()
        val other = checkNotNull(Device.byId("pilot-1000"))
        assertEquals("This is an ${Device.byId("alphasmart-dana")!!.label} ROM. Choose ${Device.byId("alphasmart-dana")!!.label}.",
            Firmware.check(other, rom, null, false, Firmware.Unsupported(false)))
        val on = Firmware.Unsupported(true)
        assertNull(Firmware.check(other, rom, null, true, on))
        assertTrue(on.used)
        assertNotNull(Firmware.check(other, rom, tmp.newFile(), true, Firmware.Unsupported(true)))
        val own = Firmware.Unsupported(true)
        assertNull(Firmware.check(Device.byId("alphasmart-dana")!!, rom, null, true, own))
        assertFalse(own.used)
    }

    // Allow unsupported ROMs on the Z22: a NAND with the boot headers at another size is taken; below the headers it isn't.
    @Test fun z22NandOfAnySizeFollowsTheSetting() {
        val z22 = checkNotNull(Device.byId("palm-z22"))
        fun image(size: Long) = tmp.newFile().apply {
            RandomAccessFile(this, "rw").use { f ->
                f.setLength(size)
                fun put(at: Long, b: ByteArray) { if (at + b.size <= size) { f.seek(at); f.write(b) } }
                put(0, byteArrayOf(0x18, 0xf0.toByte(), 0x9f.toByte(), 0xe5.toByte()))
                put(0x40, "sectIPL1".toByteArray()); put(0x58, "TIGA".toByteArray())
                put(0x1a0, byteArrayOf(0x04, 0, 0, 0x4c)); put(0x5a4, byteArrayOf(0x0c, 0, 0, 0x4e))
                put(0x14a10, "sectSPL1".toByteArray())
            }
        }
        val raw = "Choose a raw 34,603,008-byte Palm Z22 NAND image with spare bytes."
        for (size in listOf(34_603_008L - 528 * 64, 34_603_008L + 528 * 64, 0x14a18L)) {
            val f = image(size)
            assertEquals(raw, Firmware.check(z22, f, null, false, Firmware.Unsupported(false)))
            val on = Firmware.Unsupported(true)
            assertNull("$size", Firmware.check(z22, f, null, false, on))
            assertTrue(on.used)
            assertEquals("The Palm Z22 takes one NAND image.", Firmware.check(z22, f, tmp.newFile(), false, Firmware.Unsupported(true)))
        }
        // Too short to hold the boot headers, or no headers at the wrong size.
        assertEquals(raw, Firmware.check(z22, image(0x14a17L), null, false, Firmware.Unsupported(true)))
        assertEquals(raw, Firmware.check(z22, tmp.newFile().apply { writeBytes(ByteArray(40_000_000)) }, null, false, Firmware.Unsupported(true)))
        assertTrue(Firmware.pickLimit(z22, true) > Firmware.pickLimit(z22, false))
    }

    @Test fun danaRomWithABrokenSecondCardIsRefused() {
        val wrongSize = dana(5L shl 20)
        assertNull(Firmware.inspectRom68k(wrongSize).device)
        val noSecond = dana { it.seek(0x8000 + 8); it.write(ByteArray(4)) }
        assertNull(Firmware.inspectRom68k(noSecond).device)
        assertEquals("This ROM isn't one the AlphaSmart Dana can run.", Firmware.check(Device.byId("alphasmart-dana")!!, noSecond, null))
    }

    @Test fun pilotRomDetectionDistinguishesOsVersionAndNetLibrary() {
        val pilot = Device.byId("pilot-1000")!!
        val pilot5000 = Device.byId("pilot-5000")!!
        val personal = Device.byId("pilot-personal")!!
        val professional = Device.byId("pilot-professional")!!
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use { file ->
            file.setLength(512L shl 10)
            file.seek(4)
            file.writeInt(0x10c00220)
            file.writeInt(0xfeedbeef.toInt())
            file.writeShort(1)
            file.writeShort(0)
            file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x30)
            file.write("Palm Computing\u0000".toByteArray(Charsets.US_ASCII))
            assertEquals(pilot, Firmware.detect(rom))
            assertNull(Firmware.check(pilot5000, rom, null))
            file.seek(0x200)
            file.write("PADHTAL Library\u0000".toByteArray(Charsets.US_ASCII))
            assertEquals(personal, Firmware.detect(rom))
            // A Pilot 1000 chosen for a Personal ROM is refused.
            assertEquals("This is a PalmPilot Personal ROM. Choose PalmPilot Personal.", Firmware.check(pilot, rom, null))
            file.seek(0x300)
            file.write("Net Library\u0000".toByteArray(Charsets.US_ASCII))
            assertEquals(professional, Firmware.detect(rom))
            assertNotNull(Firmware.check(pilot, rom, null))
            assertNotNull(Firmware.check(pilot5000, rom, null))
            file.seek(0x0e)
            file.writeShort(1)
            assertNull(Firmware.detect(rom))
        }
    }

    @Test fun mirroredI705RomDoesNotFallBackToThePalmTxBySize() {
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use { file ->
            file.setLength(Device.TX.norSize)
            file.seek(4)
            file.writeInt(0x100002a2)
            file.writeInt(0xfeedbeef.toInt())
            file.writeShort(5)
            file.writeShort(0x40)
            file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x68)
            file.writeInt(0x10010000)
            file.writeInt(0x6000)
            file.seek(0x7e)
            file.write("palmskyw".toByteArray(Charsets.US_ASCII))
        }
        assertNull(Firmware.detect(rom))
        assertEquals("This is an unsupported 68k Palm ROM.", Firmware.check(Device.TX, rom, null))

        val txNor = tmp.newFile()
        RandomAccessFile(txNor, "rw").use { it.setLength(Device.TX.norSize) }
        assertEquals(Device.TX, Firmware.detect(txNor))
        System.getenv("FROND_A1_ROM_ROOT")?.let { path ->
            val root = File(path)
            assertNull(Firmware.detect(File(root, "Palm/i705/Palm-i705.bin")))
            assertEquals(Device.TX, Firmware.detect(File(root, "Palm/TX/Palm-TX-5.4-nor.bin")))
        }
    }

    @Test fun handEra330UsesTheBigV4Card() {
        val handEra = checkNotNull(Device.byId("handera-330"))
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use { file ->
            file.setLength(handEra.norSize)
            file.seek(4)
            file.writeInt(0x10c08e72)
            file.writeInt(0xfeedbeef.toInt())
            file.writeShort(4)
            file.writeShort(0x40)
            file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x30)
            file.write("TRG Products\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x68)
            file.writeInt(0x10c08000)
            file.writeInt(handEra.norSize.toInt())
        }
        assertEquals(handEra, Firmware.detect(rom))
        assertNull(Firmware.check(handEra, rom, null))
        assertNotNull(Firmware.check(checkNotNull(Device.byId("trgpro")), rom, null))
    }

    @Test fun tungstenWAcceptsOnlyItsOwnCard() {
        val tungstenW = checkNotNull(Device.byId("palm-tungsten-w"))
        val i705 = checkNotNull(Device.byId("palm-i705"))
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use { file ->
            file.setLength(tungstenW.norSize)
            file.seek(4)
            file.writeInt(0x10040874)
            file.writeInt(0xfeedbeef.toInt())
            file.writeShort(5)
            file.writeShort(0x40)
            file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x7e)
            file.writeInt(0x70616c6d)
            file.writeInt(0x61746c63)
        }
        assertEquals(tungstenW, Firmware.detect(rom))
        assertNull(Firmware.check(tungstenW, rom, null))
        assertNotNull(Firmware.check(i705, rom, null))
        assertTrue(tungstenW.keyboard)
        assertTrue(tungstenW.runs("built-in-keyboard"))
        assertFalse(tungstenW.infraredKeyboard)
        assertTrue(tungstenW.linkedCards)
        assertTrue(tungstenW.networkSupported)
        assertEquals(Device.HARDWARE_REASON, tungstenW.reasonFor(Device.USB))
    }

    @Test fun legendP168AcceptsItsSzCard() {
        val legend = checkNotNull(Device.byId("legend-p168"))
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use { file ->
            file.setLength(legend.norSize)
            file.seek(4)
            file.writeInt(0x100002a2)
            file.writeInt(0xfeedbeef.toInt())
            file.writeShort(5)
            file.writeShort(0x40)
            file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x7e)
            file.writeInt(0x6c676e64)
            file.writeInt(0x70313638)
        }
        assertEquals(legend, Firmware.detect(rom))
        assertNull(Firmware.check(legend, rom, null))
        assertNotNull(Firmware.check(checkNotNull(Device.byId("palm-m515")), rom, null))
        assertTrue(legend.holdSupported)
        assertTrue(legend.linkedCards)
        assertTrue(legend.sound)
        assertTrue(legend.microphone)
        assertTrue(legend.runs("speaker"))
        assertTrue(legend.runs("microphone"))
        assertEquals(Device.HARDWARE_REASON, legend.reasonFor("headphones"))
    }

    @Test fun szClieRomIdentities() {
        val models = mapOf(
            "nr70v" to (0x72647764 to 0),
            "t650c" to (0x6e706c73 to 0xb9072021.toInt()),
            "t675c" to (0x6e706c73 to 0),
            "sj33" to (0x6d636e64 to 0)
        )
        val clies = Device.entries.filter { it.id.removePrefix("sony-clie-") in models.keys + "nr70" }
        assertEquals(5, clies.size)
        for ((model, header) in models) {
            val rom = tmp.newFile()
            RandomAccessFile(rom, "rw").use { file ->
                file.setLength(8L shl 20)
                file.seek(4)
                file.writeInt(0x100002a2)
                file.writeInt(0xfeedbeef.toInt())
                file.writeShort(5)
                file.writeShort(0x40)
                file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
                file.seek(0x52)
                file.writeInt(header.second)
                file.seek(0x7e)
                file.writeInt(0x736f6e79)
                file.writeInt(header.first)
            }

            assertEquals("sony-clie-$model", Firmware.detect(rom)?.id)
            assertEquals("sony-clie-$model", Firmware.inspectRom68k(rom, clies).device?.id)
            for (choice in clies) {
                val matches = choice.id == "sony-clie-$model" || (model == "nr70v" && choice.id == "sony-clie-nr70")
                assertEquals(choice.id, matches, Firmware.check(choice, rom, null) == null)
                assertTrue(choice.holdSupported && choice.memoryStick && !choice.usb)
            }
        }
    }

    @Test fun n7xxRomIdentities() {
        val cards = mapOf(
            "n700c" to Triple(0x340000L, 4, 0x100091d0),
            "n710c" to Triple(0x400000L, 4, 0x100002b6),
            "n770c" to Triple(0x3d8000L, 5, 0x1000c8da),
        )
        val clies = Device.entries.filter { it.id.removePrefix("sony-clie-") in cards }
        assertEquals(3, clies.size)
        for ((model, card) in cards) {
            val (size, version, reset) = card
            val rom = tmp.newFile()
            RandomAccessFile(rom, "rw").use { file ->
                fun writeCard(offset: Long, headerVersion: Int, resetVector: Int) {
                    file.seek(offset + 4)
                    file.writeInt(resetVector)
                    file.writeInt(0xfeedbeef.toInt())
                    file.writeShort(headerVersion)
                    file.writeShort(if (headerVersion == 4) 0x20 else 0x40)
                    file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
                    file.seek(offset + 0x30)
                    file.write("Sony Corporation US00\u0000".toByteArray(Charsets.US_ASCII))
                    file.seek(offset + 0x68)
                    file.writeInt(0x10008000)
                    if (headerVersion == 5) {
                        file.seek(offset + 0x7e)
                        file.writeInt(0x736f6e79)
                        file.writeInt(0x79736d74)
                    }
                }
                file.setLength(size)
                writeCard(0, version, reset)
                if (model == "n710c") writeCard(0x8000, 5, 0x1000c786)
            }
            assertEquals("sony-clie-$model", Firmware.detect(rom)?.id)
            assertEquals("sony-clie-$model", Firmware.inspectRom68k(rom, clies).device?.id)
            for (choice in clies) {
                assertEquals(choice.id == "sony-clie-$model", Firmware.check(choice, rom, null) == null)
                assertTrue(choice.runs("hold-switch") && choice.memoryStick)
                assertFalse(choice.usb)
            }
        }
    }

    @Test fun groupBStockRomsMatchThePicker() {
        val root = System.getenv("FROND_GROUP_B_ROM_ROOT")
        assumeTrue("Set FROND_GROUP_B_ROM_ROOT to the private boot library.", root != null)
        val fixtures = javaClass.getResource("/com/rm/frond/upstream-b-boot.tsv")!!.readText()
        val models = fixtures.lineSequence().filter { it.isNotBlank() }.drop(1).associate { line ->
            val (id, path) = line.split('\t')
            id to File(checkNotNull(root), path)
        }
        assertEquals(11, models.size)
        for ((id, rom) in models) {
            assertTrue(rom.path, rom.isFile)
            val choice = checkNotNull(Device.shown.firstOrNull { it.id == id }) { id }
            val detected = if (id == "sony-clie-nr70") "sony-clie-nr70v" else id
            assertEquals(id, detected, Firmware.detect(rom)?.id)
            assertNull(id, Firmware.check(choice, rom, null))
            for (wrong in models.keys + listOf("palm-iiix", "sony-clie-t415")) {
                if (wrong == id || models[wrong] == rom) continue
                assertNotNull("$id as $wrong", Firmware.check(checkNotNull(Device.byId(wrong)), rom, null))
            }
        }
    }

    @Test fun groupAStockRomsMatchThePicker() {
        val cliePath = System.getenv("FROND_CLIE_68K_IMAGES")
        val otherPath = System.getenv("FROND_A4_IMAGES")
        val wirelessPath = System.getenv("FROND_PALM_WIRELESS_IMAGES")
        assumeTrue("Set the Group A firmware roots in count-sessions/env.sh.",
            cliePath != null && otherPath != null && wirelessPath != null)
        val clie = File(checkNotNull(cliePath))
        val other = File(checkNotNull(otherPath))
        val wireless = File(checkNotNull(wirelessPath))
        val models = listOf("s300", "s320", "s360", "n600c", "n610c", "t600c", "t615c", "t625c", "sj22", "sl10")
            .associate { "sony-clie-$it" to File(clie, "$it.rom") } +
            listOf("acer-s11", "trgpro").associateWith { File(other, "$it.rom") } +
            listOf("vii", "vii-ez", "viix", "i705").associate { "palm-$it" to File(wireless, "$it.rom") }

        for ((id, rom) in models) {
            assertTrue(rom.name, rom.isFile)
            val chosen = checkNotNull(Device.byId(id))
            val detected = if (id == "sony-clie-n610c") "sony-clie-n600c" else id
            assertEquals(id, detected, Firmware.detect(rom)?.id)
            assertNull(id, Firmware.check(chosen, rom, null))
            for (wrong in models.keys + listOf("palm-iiix", "sony-clie-t415")) {
                if (wrong == id || wrong == detected || id == "sony-clie-n600c" && wrong == "sony-clie-n610c") continue
                assertNotNull("$id as $wrong", Firmware.check(checkNotNull(Device.byId(wrong)), rom, null))
            }
        }
    }

    @Test fun palmViiEzRomIsNotOfferedAsAnOlderPalm() {
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use { file ->
            file.setLength(0x200000)
            file.seek(4)
            file.writeInt(0x10c002a2)
            file.writeInt(0xfeedbeef.toInt())
            file.writeShort(4)
            file.writeShort(0x20)
            file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x68)
            file.writeInt(0x10c10000)
            file.writeInt(0x4000)
            file.seek(0x10200)
            file.write("RAM NetIF\u0000".toByteArray(Charsets.US_ASCII))
        }
        val info = Firmware.inspectRom68k(rom)
        assertTrue(info.hasHeader)
        assertNull(info.device)
    }

    @Test fun pilotUpgradeRomFitsEitherChassis() {
        val palmPilot = Device.byId("pilot-2mb-upgrade")!!
        val pilot = Device.byId("pilot-original-2mb-upgrade")!!
        val palmIII = Device.byId("palm-iii")!!
        val rom = tmp.newFile()
        RandomAccessFile(rom, "rw").use { file ->
            file.setLength(0x128000)
            file.seek(4)
            file.writeInt(0x10c08226)
            file.writeInt(0xfeedbeef.toInt())
            file.writeShort(2)
            file.writeShort(0)
            file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x6c)
            file.writeInt(0x128000)
            assertEquals(palmIII, Firmware.detect(rom))
            assertNotNull(Firmware.check(palmPilot, rom, null))
            assertNotNull(Firmware.check(pilot, rom, null))
            file.seek(0x200)
            file.write("16C650A Serial Driver\u0000".toByteArray(Charsets.US_ASCII))
            file.seek(0x300)
            file.write("IrSerial Library\u0000".toByteArray(Charsets.US_ASCII))
            assertEquals(palmPilot, Firmware.detect(rom))
            assertNull(Firmware.check(palmPilot, rom, null))
            assertNull(Firmware.check(pilot, rom, null))
            assertNotNull(Firmware.check(palmIII, rom, null))
        }
    }

    // The Zodiac 2, Zire 31 and TG50 NORs are told by their card header's IDs, the big card running to the end.
    // Each is detected, taken by its own device and refused for every other one.
    @Test fun cardHeaderNorsAreDetectedAndRefusedForOtherDevices() {
        val ids = listOf("tapwave-zodiac-2", "palm-zire-31", "sony-clie-tg50")
        fun image(device: Device): File {
            val f = tmp.newFile()
            RandomAccessFile(f, "rw").use { file ->
                file.setLength(device.norSize)
                for (at in listOf(0L, device.bigCardOffset)) {
                    file.seek(at + 0x10)
                    file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
                    le32(file, at + 8, 0xfeedbeefL)
                    le32(file, at + 0x80, device.companyId)
                    le32(file, at + 0x84, device.halId)
                }
                le32(file, device.bigCardOffset + 0x6c, device.norSize - device.bigCardOffset)
            }
            return f
        }
        for (id in ids) {
            val device = checkNotNull(Device.byId(id), { id })
            val f = image(device)
            assertEquals(id, device, Firmware.detect(f))
            assertNull(id, Firmware.check(device, f, null))
            assertNotNull(id, Firmware.check(device, f, f))
            for (wrong in listOf(Device.TX, Device.E2, Device.ZIRE72))
                assertNotNull("$id for ${wrong.id}", Firmware.check(wrong, f, null))
            for (other in ids.filter { it != id }.map { checkNotNull(Device.byId(it)) })
                assertEquals(id, "This is ${if (device.label.first() in "AEIOU") "an" else "a"} ${device.label} NOR image. Choose ${device.label}.",
                    Firmware.check(other, f, null))
            // A wrong size is refused for the device, and a card without a header is not detected.
            RandomAccessFile(f, "rw").use { it.setLength(device.norSize + 0x1000) }
            assertNotNull(id, Firmware.check(device, f, null))
            val blank = tmp.newFile().apply { RandomAccessFile(this, "rw").use { it.setLength(device.norSize) } }
            assertNull(id, Firmware.detect(blank))
            assertNotNull(id, Firmware.check(device, blank, null))
        }
    }

    // The CLIE T415 takes the m500 family's ROM format with Sony's IDs; it takes no other 68k device's ROM.
    @Test fun clieT415RomIsItsOwn() {
        val t415 = checkNotNull(Device.byId("sony-clie-t415"))
        val m500 = checkNotNull(Device.byId("palm-m500"))
        fun rom(company: Long, hal: Long, size: Long = 0x300000, reset: Long = 0x2a2): File {
            val f = tmp.newFile()
            RandomAccessFile(f, "rw").use { file ->
                file.setLength(size)
                file.writeInt(0x3000)
                file.writeInt((0x10000000L + reset).toInt())
                file.writeInt(0xfeedbeef.toInt())
                file.writeShort(5)
                file.writeShort(0x40)
                file.write("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
                file.seek(0x6c)
                file.writeInt(size.toInt())
                file.seek(0x7e)
                file.writeInt(company.toInt())
                file.seek(0x82)
                file.writeInt(hal.toInt())
            }
            return f
        }
        val sony = rom(t415.companyId, t415.halId)
        assertEquals(t415, Firmware.detect(sony))
        assertNull(Firmware.check(t415, sony, null))
        assertNotNull(Firmware.check(t415, sony, sony))
        for (wrong in listOf(m500, checkNotNull(Device.byId("palm-m125")), checkNotNull(Device.byId("palm-iiix")), Device.TX))
            assertNotNull(wrong.id, Firmware.check(wrong, sony, null))
        val palm = rom(m500.companyId, m500.halId, 0x250000, 0x14772)
        assertEquals(m500, Firmware.detect(palm))
        assertNotNull(Firmware.check(t415, palm, null))
    }

    // Allow unsupported ROMs: off refuses with the same message, on takes the ROM once a device is chosen.
    @Test fun unsupportedRomsAreTakenOnlyWhenAllowed() {
        val blank = tmp.newFile().apply { RandomAccessFile(this, "rw").use { it.setLength(Device.ZIRE72.norSize) } }
        val refused = Firmware.check(Device.ZIRE72, blank, null)
        assertEquals("This NOR image has no Zire 72 header. Check the device choice.", refused)
        val off = Firmware.Unsupported(false)
        assertEquals(refused, Firmware.check(Device.ZIRE72, blank, null, false, off))
        assertFalse(off.used)
        val on = Firmware.Unsupported(true)
        assertNull(Firmware.check(Device.ZIRE72, blank, null, false, on))
        assertTrue(on.used)
        // A wrong size and a NAND the device doesn't have are still refused.
        val short = tmp.newFile().apply { RandomAccessFile(this, "rw").use { it.setLength(Device.ZIRE72.norSize - 1) } }
        assertNotNull(Firmware.check(Device.ZIRE72, short, null, false, Firmware.Unsupported(true)))
        assertNotNull(Firmware.check(Device.ZIRE72, blank, tmp.newFile(), false, Firmware.Unsupported(true)))
        // A ROM the device takes doesn't use the setting.
        val fine = Firmware.Unsupported(true)
        assertNull(Firmware.check(Device.ZIRE72, zire(), null, false, fine))
        assertFalse(fine.used)
        // A 68k ROM no profile knows.
        val danaDevice = Device.byId("alphasmart-dana")!!
        val noSecond = dana { it.seek(0x8000 + 8); it.write(ByteArray(4)) }
        assertEquals("This ROM isn't one the AlphaSmart Dana can run.", Firmware.check(danaDevice, noSecond, null, false, Firmware.Unsupported(false)))
        val odd = Firmware.Unsupported(true)
        assertNull(Firmware.check(danaDevice, noSecond, null, false, odd))
        assertTrue(odd.used)
        assertEquals("The AlphaSmart Dana has no NAND. Leave the NAND image empty.", Firmware.check(danaDevice, noSecond, tmp.newFile(), false, Firmware.Unsupported(true)))
    }

    // The same setting for the Z22, every SIBO model, the HP 360LX and the Treo 650: identity is let through, size
    // and layout aren't.
    @Test fun unsupportedRomsForZ22SiboHpAndTreo() {
        fun blank(size: Long, edit: (RandomAccessFile) -> Unit = {}) =
            tmp.newFile().apply { RandomAccessFile(this, "rw").use { it.setLength(size); edit(it) } }
        fun on(device: Device, nor: File, nand: File? = null): Pair<String?, Boolean> {
            val unsupported = Firmware.Unsupported(true)
            return Firmware.check(device, nor, nand, false, unsupported) to unsupported.used
        }
        val z22 = checkNotNull(Device.byId("palm-z22"))
        val nand = blank(34_603_008)
        val rawMessage = "Choose a raw 34,603,008-byte Palm Z22 NAND image with spare bytes."
        assertEquals(rawMessage, Firmware.check(z22, nand, null, false, Firmware.Unsupported(false)))
        assertEquals(null to true, on(z22, nand))
        assertNotNull(on(z22, blank(34_603_008 - 528)).first)
        // A machine with the marker stays ready with the setting off.
        assertFalse(Firmware.ready(z22, nand, File(tmp.root, "none")))
        assertTrue(Firmware.ready(z22, nand, File(tmp.root, "none"), anyFirmware = true))

        val sibo = Device.entries.filter { it.sibo }
        assertEquals(9, sibo.size)
        for (device in sibo) {
            val size = checkNotNull(siboFirmware[device.id]).bytes
            val noJump = blank(size)
            assertEquals("Choose a supported stock Psion SIBO ROM.", Firmware.check(device, noJump, null, false, Firmware.Unsupported(false)))
            assertNotNull(device.id, on(device, noJump).first)
            val rom = blank(size) { it.seek(size - 16); it.write(byteArrayOf(0xea.toByte(), 0, 0, 0, 0xa0.toByte())) }
            assertEquals("Choose a supported stock Psion SIBO ROM.", Firmware.check(device, rom, null, false, Firmware.Unsupported(false)))
            assertEquals(device.id, null to true, on(device, rom))
            assertEquals("This machine takes one ROM image.", on(device, rom, tmp.newFile()).first)
        }
        val siena = blank(1L shl 20) { it.seek((1L shl 20) - 16); it.write(0xea) }
        assertNull(on(checkNotNull(Device.byId("psion-siena")), siena).first)
        assertNotNull(on(checkNotNull(Device.byId("psion-3a")), siena).first)

        val hp = Device.entries.first { it.hp360lx }
        val hpRom = blank(0x9086a8)
        assertEquals("Choose a stock Windows CE 2.0 ROM or a full HP 360LX flash dump.", Firmware.check(hp, hpRom, null, false, Firmware.Unsupported(false)))
        assertEquals(null to true, on(hp, hpRom))
        assertNotNull(on(hp, blank(0x9086a8 - 1)).first)
        assertNotNull(on(hp, hpRom, tmp.newFile()).first)

        val treo = checkNotNull(Device.byId("palm-treo650"))
        val ipl = blank(2048)
        val flash = blank(69_206_016) {
            it.seek(13L * 128 * 528); it.write("CNAND\u0000".toByteArray())
            it.seek(5L * 128 * 528 + 512); it.write("BIPO".toByteArray())
        }
        assertEquals("Choose a Palm Treo 650 GSM 1.20 or Sprint 1.12 updater.", Firmware.check(treo, ipl, flash, false, Firmware.Unsupported(false)))
        assertEquals(null to true, on(treo, ipl, flash))
        assertNotNull(on(treo, blank(2047), flash).first)
        assertNotNull(on(treo, ipl, blank(69_206_016)).first)
        assertTrue(Firmware.ready(treo, ipl, flash, anyFirmware = true))
        assertFalse(Firmware.ready(treo, ipl, flash))
    }

    // An updater Frond doesn't know (a changed byte in the EXE's DOS stub) is refused, then taken with the setting.
    @Test fun treoUnsupportedUpdaterNeedsTheSetting() {
        val directory = System.getenv("TREO650_UPDATERS")
        assumeTrue("Set TREO650_UPDATERS for the two stock Treo updater fixtures.", !directory.isNullOrEmpty())
        val zip = File(checkNotNull(directory), "Treo_650_Updater_1_20_LAP.zip")
        val exe = java.util.zip.ZipFile(zip).use { z ->
            val entry = z.entries().asSequence().first { it.name.endsWith(".exe", ignoreCase = true) }
            z.getInputStream(entry).readBytes()
        }
        exe[0x50] = (exe[0x50].toInt() xor 0x20).toByte()
        val changed = tmp.newFile("changed.exe").apply { writeBytes(exe) }
        assertFalse(TreoFirmware.updater(changed))
        val target = tmp.newFolder("treo-other")
        var selected: TreoFirmware.Variant? = null
        assertNotNull(TreoFirmware.install(target, changed) { selected = it; null })
        assertNull(selected)
        assertNull(TreoFirmware.install(target, changed, anyUpdater = true) { selected = it; null })
        // Its IPL is still the stock GSM one, but only the stock updater fills the gsm slot.
        assertEquals(TreoFirmware.other, selected)
        assertFalse(File(target, "gsm").exists())
        assertTrue(TreoFirmware.valid(File(target, "other/nor.bin"), File(target, "other/nand.bin"), true))
        // The stock updater still goes into gsm afterwards.
        assertNull(TreoFirmware.install(target, zip) { selected = it; null })
        assertEquals(TreoFirmware.gsm, selected)
        assertTrue(TreoFirmware.valid(File(target, "gsm/nor.bin"), File(target, "gsm/nand.bin")))
        // Another unsupported import replaces "other".
        val kept = File(target, "other/kept").apply { writeText("old") }
        assertNull(TreoFirmware.install(target, changed, anyUpdater = true) { selected = it; null })
        assertEquals(TreoFirmware.other, selected)
        assertFalse(kept.exists())
        assertTrue(File(target, "other/nand.bin").isFile)
    }
}
