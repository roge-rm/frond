package com.rm.frond

import java.io.File
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class MachineStoreTest {
    @get:Rule val temp = TemporaryFolder()

    @Test fun geosPagesStayUnderCardsAndStartupMmcStaysLocal() {
        val root = temp.newFolder("machine")
        val cards = File(root, "cards").apply { mkdir() }
        val page = "cards/fax-Z9r8X1.tif"
        val model = "nokia-9110"
        val file = File(root, page)
        file.writeBytes(byteArrayOf(73, 73, 42, 0, 8, 0, 0, 0))
        assertTrue(MachineStore.geosFile(root.path, model, page, false))
        assertEquals(0L, MachineStore.geosLimit(model, "cards/../$page", false))
        java.io.RandomAccessFile(file, "rw").use { it.setLength(3L shl 20) }
        assertFalse(MachineStore.geosFile(root.path, model, page, false))
        val outside = temp.newFile("outside")
        outside.writeBytes(byteArrayOf(73, 73, 42, 0, 8, 0, 0, 0))
        file.delete()
        java.nio.file.Files.createSymbolicLink(file.toPath(), outside.toPath())
        assertFalse(MachineStore.geosFile(root.path, model, page, false))
        file.delete()
        cards.delete()
        val elsewhere = temp.newFolder("elsewhere")
        outside.copyTo(File(elsewhere, file.name))
        java.nio.file.Files.createSymbolicLink(cards.toPath(), elsewhere.toPath())
        assertFalse(MachineStore.geosFile(root.path, model, page, false))
        val mmc = "nokia-geos-mmc.img"
        File(root, mmc).writeBytes(ByteArray(16 shl 10))
        assertTrue(MachineStore.geosFile(root.path, model, mmc, true))
        assertFalse(MachineStore.geosFile(root.path, model, mmc, false))
        assertEquals(0L, MachineStore.geosLimit("nokia-9000i", mmc, true))
    }

    @Test fun acceptsKnownVersionsAndKeepsIdentityPrivate() {
        assertNull(MachineStore.importError(0x19800819, 9, true))
        assertNotNull(MachineStore.importError(0x19800819, 10, true))
        assertNotNull(MachineStore.importError(0x19800819, 9, false))
        assertFalse(packableName("Nom.frond.sync-id"))
        assertFalse(packableName("../Nom.frond"))
        assertTrue(packableName("Nom.frond.settings.json"))
        assertEquals("Café 3", MachineStore.freeName("Café", true, arrayOf("Café 2")))
        assertNull(MachineStore.duplicateChoice(CardChoice.COPY, true, true))
        assertEquals(CardChoice.LINK, MachineStore.duplicateChoice(CardChoice.LINK, true, true))
        assertEquals(CardChoice.COPY, MachineStore.duplicateChoice(CardChoice.NONE, false, false))
        assertFalse(MachineStore.canExport(false, true, false, false))
        assertTrue(MachineStore.canExport(false, false, false, false))
    }

    @Test fun stagedImagesMoveTogetherAndDeleteKeepsTheLock() {
        assertTrue(MachineStore.reserve(temp.root.path, "dest"))
        assertFalse(MachineStore.reserve(temp.root.path, "dest"))
        val dest = File(temp.root, "dest")
        val staged = temp.newFolder("staged")
        val card = File(staged, "cf.frondcf").apply { writeText("data") }
        assertFalse(MachineStore.publish(staged.path, dest.path, arrayOf(card.name, "missing")))
        assertEquals("data", card.readText())
        assertTrue(MachineStore.publish(staged.path, dest.path, arrayOf(card.name)))
        assertFalse(MachineStore.removeContents(dest.path, Cards.RUN_LOCK))
        val lock = File(dest, Cards.RUN_LOCK).apply { createNewFile() }
        assertTrue(MachineStore.removeContents(dest.path, lock.name))
        assertEquals(listOf(lock), dest.listFiles()!!.toList())
    }
}
