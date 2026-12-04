package com.rm.frond

import java.io.File
import java.io.RandomAccessFile
import java.nio.file.Files
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class MessagingFaxesTest {
    @get:Rule val temp = TemporaryFolder()

    private val tiff = byteArrayOf(0x49, 0x49, 42, 0, 8, 0, 0, 0)
    private fun session(folder: File) = Session("series3a", "Office Series 3a", null, 0, 0, folder, old = true)

    @Test fun findsPublishedPagesOnStoppedMachinesEvenWithoutTheirDeviceProfile() {
        val machine = session(temp.newFolder("machine"))
        val cards = File(machine.folder, "cards").apply { mkdir() }
        File(cards, "fax-AbCd42.tif").writeBytes(tiff)
        File(cards, ".frond-fax-AbCd42").writeBytes(tiff)
        File(cards, "fax-AbCd4.tif").writeBytes(tiff)
        File(cards, "fax-000099.tif").mkdir()
        RandomAccessFile(File(cards, "fax-999999.tif"), "rw").use { it.setLength(3L shl 20) }

        val page = MessagingFaxes.pages(machine).single()
        assertEquals(machine.id, page.machineId)
        assertEquals(machine.name, page.machineName)
        assertEquals("fax-AbCd42.tif", page.name)
        assertArrayEquals(tiff, MessagingFaxes.read(machine, page.name))
        assertNull(MessagingFaxes.read(machine, "fax-999999.tif"))
        assertNull(MessagingFaxes.read(machine, "../fax-AbCd42.tif"))

        File(cards, page.name).writeText("Image replaced with other data.")
        assertNull(MessagingFaxes.read(machine, page.name))
        assertEquals(emptyList<MessagingFaxes.Page>(), MessagingFaxes.pages(machine))
        File(cards, page.name).delete()
        assertNull(MessagingFaxes.read(machine, page.name))
    }

    @Test fun doesNotFollowLinksToOtherFilesOrFolders() {
        val machine = session(temp.newFolder("machine"))
        val cards = File(machine.folder, "cards").apply { mkdir() }
        val external = temp.newFolder("external")
        val page = File(external, "fax-AbCd42.tif").apply { writeBytes(tiff) }
        val linkedPage = File(cards, page.name)
        Files.createSymbolicLink(linkedPage.toPath(), page.toPath())

        assertEquals(emptyList<MessagingFaxes.Page>(), MessagingFaxes.pages(machine))
        assertNull(MessagingFaxes.read(machine, page.name))

        Files.delete(linkedPage.toPath())
        Files.delete(cards.toPath())
        Files.createSymbolicLink(cards.toPath(), external.toPath())

        assertEquals(emptyList<MessagingFaxes.Page>(), MessagingFaxes.pages(machine))
        assertNull(MessagingFaxes.read(machine, page.name))
    }
}
