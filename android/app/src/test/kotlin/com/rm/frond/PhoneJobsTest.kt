package com.rm.frond

import com.rm.frond.PhoneJobs.Question
import com.rm.frond.PhoneJobs.Question.Kind
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class PhoneJobsTest {
    private fun hex(text: String) = ControlLink.encode(text)

    @Test fun readsQuestions() {
        assertEquals(Question(Kind.CONFIRM, "Install Café 1.00?"), PhoneJobs.parse("confirm\n" + hex("Install Café 1.00?")))
        assertEquals(Question(Kind.CHOOSE, "Language", listOf("English", "French")),
            PhoneJobs.parse(listOf("choose", hex("Language"), hex("English"), hex("French")).joinToString("\n")))
        assertEquals(Question(Kind.OPTIONS, "Parts", listOf("Maps", "Help"), listOf(true, false)),
            PhoneJobs.parse(listOf("options", hex("Parts"), "1" + hex("Maps"), "0" + hex("Help")).joinToString("\n")))
        assertNull(PhoneJobs.parse("confirm"))
        assertNull(PhoneJobs.parse("other\n" + hex("Text")))
    }

    @Test fun writesAnswers() = assertEquals("yes 101", PhoneJobs.chosen(listOf(true, false, true)))

    @Test fun phoneFilesUseOnlyTheProvedLinks() {
        val phones = Device.entries.mapNotNull { device ->
            PhoneFileLink.forDevice(device)?.let { device.id to it }
        }.toMap()
        assertEquals(setOf("nokia-9300", "nokia-9300i", "nokia-9500"),
            phones.filterValues { it == PhoneFileLink.NOKIA_USB && !it.canDeleteFolders }.keys)
        assertEquals(setOf("sonyericsson-p800", "sonyericsson-p900", "sonyericsson-p910"),
            phones.filterValues { it == PhoneFileLink.MROUTER && it.canDeleteFolders }.keys)
        assertEquals(6, phones.size)
        for (id in phones.keys) assertEquals(SyncProtocol.PC_LINK, SyncProtocol.forDevice(checkNotNull(Device.byId(id))))
    }

    @Test fun onlyTheSonyEricssonPhonesHaveThem() {
        val phones = Device.entries.filter { it.rita }
        assertEquals(3, phones.size)
        for (phone in phones) assertTrue(RunningSheets.Sheet.APPLICATIONS in RunningSheets.barSheets(phone))
        assertTrue(ControlLink.FILE_COMMANDS.containsAll(listOf("phone-backup", "phone-restore")))
    }
}
