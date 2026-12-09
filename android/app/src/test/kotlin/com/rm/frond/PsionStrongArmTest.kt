package com.rm.frond

import android.view.KeyEvent
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class PsionStrongArmTest {
    @get:Rule val temp = TemporaryFolder()

    @Test fun netBookBootArgumentsRequireOsAndKeepTheOptionalCard() {
        val folder = temp.newFolder()
        val os = File(folder, PsionProImages.Source.OS_IMAGE.file)
        val card = File(folder, PsionProImages.Source.BOOT_CARD.file)
        card.createNewFile()
        assertEquals(emptyList<String>(), PsionProImages.arguments(folder, netBook = true))
        assertEquals(listOf("--cf", card.path), PsionProImages.arguments(folder))
        os.createNewFile()
        assertEquals(listOf("--psion-os", os.path, "--cf", card.path), PsionProImages.arguments(folder, netBook = true))
        assertEquals(emptyList<String>(), PsionProImages.arguments(folder))
        card.delete()
        assertEquals(listOf("--psion-os", os.path), PsionProImages.arguments(folder, netBook = true))
    }

    @Test fun netBookZipValidatesTheNamedMemberAndItsContent() {
        val member = temp.newFile().apply { writeText("test payload") }
        val expected = Firmware.KnownFile("NB_450UK.IMG", member.length(), Firmware.sha256(member)!!)
        val zip = temp.newFile()
        fun write(name: String, bytes: ByteArray) {
            ZipOutputStream(zip.outputStream()).use {
                it.putNextEntry(ZipEntry(name))
                it.write(bytes)
                it.closeEntry()
            }
        }
        assertTrue(Firmware.matchesNetBookImage(member, expected))
        write(expected.name, member.readBytes())
        assertTrue(Firmware.matchesNetBookImage(zip, expected))
        write("other.img", member.readBytes())
        assertFalse(Firmware.matchesNetBookImage(zip, expected))
        write(expected.name, member.readBytes().also { it[0] = 0 })
        assertFalse(Firmware.matchesNetBookImage(zip, expected))
    }

    @Test fun newNetPadSettingsAndStorageUseTheirOwnOptions() {
        val netPad = checkNotNull(Device.byId("psion-netpad"))
        val netBook = checkNotNull(Device.byId("psion-netbook"))
        val settings = MachineSettings(strongArmRamMib = 64, netPadPanel = "transflective", netPadOrientation = "portrait")
        assertEquals(listOf("--ram-size", "64", "--netpad-panel", "transflective", "--netpad-orientation", "portrait"),
            settings.strongArmArguments(netPad))
        assertEquals(listOf("--ram-size", "64"), settings.strongArmArguments(netBook))
        assertEquals("MMC", netPad.cardLabel)
        assertEquals("PC Card", netBook.cardLabel)
        val pcRows = RunningSheets.cardRows(netBook, SdCard.State.NONE, linked = false, linkedFree = false, n = 0)
        val cfRows = RunningSheets.cardRows(netBook, SdCard.State.NONE, linked = false, linkedFree = false, n = 1)
        assertTrue(RunningSheets.CardRow.IMPORT_PC_CARD in pcRows)
        assertTrue(RunningSheets.CardRow.IMPORT_CF_IMAGE in cfRows)
        assertFalse(RunningSheets.CardRow.IMPORT_CF_IMAGE in pcRows)
    }

    @Test fun pcCardUsesAnSdContainerAndStaysInItsOwnSlots() {
        val series7 = checkNotNull(Device.byId("psion-series7"))
        val tx = checkNotNull(Device.byId("palm-tx"))
        val entry = temp.newFolder("pc-card")
        val card = Cards.Card(entry.name, "PC Card", "sd", "", null, 32L shl 20, ByteArray(32), false, "pc-card")
        assertTrue(Cards.writeCard(entry, card))
        val saved = checkNotNull(Cards.readCard(entry))
        assertEquals("sd", saved.kind)
        assertEquals("pc-card", Cards.takeKind(saved))
        assertTrue(CardChoices.fits(series7, Cards.takeKind(saved), 32))
        assertFalse(CardChoices.fits(tx, Cards.takeKind(saved), 32))
        assertFalse(CardChoices.fits(series7, "sd", 32))
    }

    @Test fun series7UsesDedicatedUkPunctuationKeys() {
        val device = checkNotNull(Device.byId("psion-series7"))
        val layout = RevoKeys.layout(device, PsionModel.REVO_PLUS)
        assertEquals(RevoKeys.Layout.SERIES_7, layout)
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_EQUALS, shift = true), RevoKeys.forChar('+', layout))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_SEMICOLON, shift = true), RevoKeys.forChar(':', layout))
        assertEquals(PalmKeys.Key(KeyEvent.KEYCODE_SLASH, shift = true), RevoKeys.forChar('?', layout))
        assertNull(RevoKeys.hardwareKey(KeyEvent.KEYCODE_SLASH, 0, '/'.code, layout))
    }
}
