package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class PalmBackupTest {
    private val memos = PalmDatabases.Info("Memos", "appl", "memo", true)
    private val data = PalmDatabases.Info("Memo Data", "DATA", "memo", false)
    private val odd = PalmDatabases.Info("a/b", "appl", "abcd", true)

    @Test fun listHasOnlyWhatWasWrittenUnderItsFile() {
        val list = PalmBackup.list(listOf(data to "Memo Data.pdb", odd to "a_b.prc"))
        assertTrue(list.startsWith("Frond Palm backup\n"))
        assertTrue(list.contains("Memo Data.pdb\tDATA\tmemo\tMemo Data\n"))
        assertTrue(list.contains("a_b.prc\tappl\tabcd\ta/b\n"))
        assertFalse(list.contains("Memos"))
    }

    @Test fun fileNamesStayUniqueIgnoringCase() {
        val taken = mutableSetOf<String>()
        assertEquals("Memos.prc", PalmBackup.uniqueFile("Memos.prc", taken))
        assertEquals("memos (2).PRC", PalmBackup.uniqueFile("memos.PRC", taken))
        assertEquals("Memos (3).prc", PalmBackup.uniqueFile("Memos.prc", taken))
    }

    @Test fun restoreTakesTheDatabaseFilesOnly() {
        assertEquals(listOf("a_b.prc", "m.pqa", "Memo Data.pdb", "Memos.PRC"),
            PalmBackup.files(listOf("notes.txt", PalmBackup.LIST, "Memo Data.pdb", "a_b.prc", "Memos.PRC", "m.pqa")))
    }

    @Test fun headerNameStopsAtTheFirstZero() {
        assertEquals("Memos", PalmBackup.headerName("Memos".toByteArray() + ByteArray(27)))
        assertEquals("x".repeat(32), PalmBackup.headerName("x".repeat(40).toByteArray()))
    }

    @Test fun whatIsOnTheMachineIsSetApartByHeaderName() {
        val names = mapOf("a_b.prc" to "a/b", "m.pqa" to "Mail", "copy of memos.prc" to "Memos")
        val files = listOf("a_b.prc", "copy of memos.prc", "m.pqa")
        val empty = PalmBackup.plan(files, { names[it] ?: "" }, emptyList())
        assertEquals(files, empty.fresh)
        val plan = PalmBackup.plan(files, { names[it] ?: "" }, listOf(memos, data, odd))
        assertEquals(listOf("a_b.prc", "copy of memos.prc"), plan.present)
        assertEquals(listOf("m.pqa"), plan.fresh)
    }

    @Test fun folderNameKeepsToSafeCharacters() {
        assertEquals("My Palm backup 20261207-101500", PalmBackup.folderName("My Palm", "20261207-101500"))
        assertEquals("a_b backup 1", PalmBackup.folderName("a/b", "1"))
        assertEquals("Palm backup 1", PalmBackup.folderName(" ", "1"))
    }
}
