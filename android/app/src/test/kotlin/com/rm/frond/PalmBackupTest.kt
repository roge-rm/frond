package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class PalmBackupTest {
    private val memos = PalmDatabases.Info("Memos", "appl", "memo", true)
    private val data = PalmDatabases.Info("Memo Data", "DATA", "memo", false)
    private val odd = PalmDatabases.Info("a/b", "appl", "abcd", true)

    @Test fun listNamesEveryDatabaseByItsFile() {
        val list = PalmBackup.list(listOf(memos, data, odd))
        assertTrue(list.startsWith("Frond Palm backup\n"))
        assertTrue(list.contains("Memo Data.pdb\tDATA\tmemo\tMemo Data\n"))
        assertTrue(list.contains("a_b.prc\tappl\tabcd\ta/b\n"))
    }

    @Test fun restoreTakesTheDatabaseFilesOnly() {
        assertEquals(listOf("a_b.prc", "m.pqa", "Memo Data.pdb", "Memos.PRC"),
            PalmBackup.files(listOf("notes.txt", PalmBackup.LIST, "Memo Data.pdb", "a_b.prc", "Memos.PRC", "m.pqa")))
    }

    @Test fun whatIsOnTheMachineIsSetApart() {
        val files = listOf("a_b.prc", "m.pqa", "Memo Data.pdb", "Memos.PRC")
        val empty = PalmBackup.plan(files, emptyList())
        assertEquals(files, empty.fresh)
        assertTrue(empty.present.isEmpty())
        val plan = PalmBackup.plan(files, listOf(memos, data, odd))
        assertEquals(listOf("a_b.prc", "Memo Data.pdb", "Memos.PRC"), plan.present)
        assertEquals(listOf("m.pqa"), plan.fresh)
    }

    @Test fun folderNameKeepsToSafeCharacters() {
        assertEquals("My Palm backup 20261207-101500", PalmBackup.folderName("My Palm", "20261207-101500"))
        assertEquals("a_b backup 1", PalmBackup.folderName("a/b", "1"))
        assertEquals("Palm backup 1", PalmBackup.folderName(" ", "1"))
    }
}
