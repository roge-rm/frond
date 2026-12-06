package com.rm.frond

import com.rm.frond.ShareDocuments.Entry
import com.rm.frond.ShareDocuments.Target
import java.io.FileNotFoundException
import java.io.IOException
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class ShareDocumentsTest {
    private val tree = "content://test/tree/root"

    // Answers from a map of documents; each call can be made to throw instead.
    private class FakeCalls : DocumentCalls {
        val documents = linkedMapOf("root" to Entry("root", "", true, 0, 0))
        val parents = mutableMapOf<String, String>()
        var fail: Throwable? = null
        var rootFail: Throwable? = null
        var renameTo: ((String) -> String)? = null
        val deleted = mutableListOf<String>()

        private fun check() { fail?.let { throw it } }
        override fun rootId(tree: String) = "root"
        override fun query(tree: String, id: String): Entry? {
            if (id == "root") rootFail?.let { throw it }
            return documents[id]
        }
        override fun children(tree: String, dir: String): List<Entry> {
            check()
            return parents.filterValues { it == dir }.keys.map { documents.getValue(it) }
        }
        override fun create(tree: String, parent: String, mime: String, name: String): String {
            check()
            val actual = renameTo?.invoke(name) ?: name
            val id = "$parent/$actual"
            documents[id] = Entry(id, actual, mime == "vnd.android.document/directory", 0, 1000)
            parents[id] = parent
            return id
        }
        val renamed = mutableListOf<String>()
        override fun rename(tree: String, id: String, name: String): String {
            check()
            val actual = renameTo?.invoke(name) ?: name
            val old = documents.getValue(id)
            documents[id] = old.copy(name = actual)
            renamed += actual
            return id
        }
        override fun move(tree: String, id: String, from: String, to: String): String { check(); return id }
        override fun delete(tree: String, id: String) {
            check()
            deleted += id
            documents.remove(id)
            parents.remove(id)
        }
        override fun open(tree: String, id: String, mode: String): Int { check(); return 42 }
        override fun space(tree: String): LongArray? { check(); return longArrayOf(10, 20) }
        var grantKept = false
        override fun granted(tree: String) = grantKept
    }

    private val calls = FakeCalls().also { ShareDocuments.testCalls = it }

    @After fun done() { ShareDocuments.testCalls = null }

    @Test fun errorsMapToWin32Statuses() {
        val lost = ShareDocuments.LOST
        assertEquals(5 or lost, ShareDocuments.status(SecurityException("Permission Denial"), Target.DOCUMENT))
        assertEquals(5 or lost, ShareDocuments.status(SecurityException(), Target.ROOT))
        assertEquals(2, ShareDocuments.status(SecurityException("Document a is not a descendant of b"), Target.DOCUMENT))
        assertEquals(2, ShareDocuments.status(FileNotFoundException("Missing file"), Target.DOCUMENT))
        assertEquals(3, ShareDocuments.status(FileNotFoundException(), Target.FOLDER))
        assertEquals(21 or lost, ShareDocuments.status(FileNotFoundException(), Target.ROOT))
        assertEquals(21 or lost, ShareDocuments.status(IllegalArgumentException(), Target.ROOT))
        assertEquals(3, ShareDocuments.status(IllegalArgumentException(), Target.FOLDER))
        assertEquals(5, ShareDocuments.status(UnsupportedOperationException("Move not supported"), Target.DOCUMENT))
        assertEquals(112, ShareDocuments.status(IOException("write failed: ENOSPC (No space left on device)"), Target.DOCUMENT))
        assertEquals(112, ShareDocuments.status(RuntimeException(IOException("No space left on device")), Target.DOCUMENT))
        assertEquals(31, ShareDocuments.status(IOException("Broken pipe"), Target.DOCUMENT))
        assertEquals(31, ShareDocuments.status(null, Target.DOCUMENT))
        assertEquals(31, ShareDocuments.status(NullPointerException(), Target.FOLDER))
    }

    @Test fun callsNeverThrow() {
        calls.fail = SecurityException("Permission Denial")
        calls.documents["root/a"] = Entry("root/a", "a", false, 0, 0)
        assertEquals(5 or ShareDocuments.LOST, ShareDocuments.remove(tree, "root/a"))
        calls.fail = UnsupportedOperationException()
        assertEquals(5, ShareDocuments.rename(tree, "root/a", "b", arrayOfNulls(1)))
        calls.fail = IllegalStateException("boom")
        assertEquals(31, ShareDocuments.open(tree, "root/a", true, IntArray(1)))
    }

    @Test fun refusedOpenWithTheGrantKeptIsNotLost() {
        calls.documents["root/a"] = Entry("root/a", "a", false, 0, 0)
        calls.fail = SecurityException("Permission Denial: writing")
        calls.grantKept = true
        assertEquals(5, ShareDocuments.open(tree, "root/a", true, IntArray(1)))
        calls.rootFail = SecurityException("Permission Denial")
        assertEquals(5 or ShareDocuments.LOST, ShareDocuments.open(tree, "root/a", true, IntArray(1)))
        calls.rootFail = null
        calls.grantKept = false
        assertEquals(5 or ShareDocuments.LOST, ShareDocuments.open(tree, "root/a", true, IntArray(1)))
    }

    @Test fun missingDocumentWithItsRootGoneIsLost() {
        calls.fail = FileNotFoundException()
        assertEquals(2, ShareDocuments.remove(tree, "root/a"))
        assertEquals(3, ShareDocuments.list(tree, "root/dir", false, arrayOfNulls(3)))
        calls.rootFail = FileNotFoundException()
        assertEquals(21 or ShareDocuments.LOST, ShareDocuments.remove(tree, "root/a"))
        assertEquals(21 or ShareDocuments.LOST, ShareDocuments.list(tree, "root", true, arrayOfNulls(3)))
        assertEquals(21 or ShareDocuments.LOST, ShareDocuments.root(tree, arrayOfNulls(1)))
    }

    @Test fun rootGivesItsId() {
        val out = arrayOfNulls<String>(1)
        assertEquals(0, ShareDocuments.root(tree, out))
        assertEquals("root", out[0])
    }

    @Test fun createKeepsOnlyTheExactName() {
        val out = arrayOfNulls<Any>(2)
        assertEquals(0, ShareDocuments.create(tree, "root", "Notes.txt", false, out))
        assertEquals("root/Notes.txt", out[0])
        assertArrayEquals(longArrayOf(0, 0, 1000), out[1] as LongArray)

        calls.renameTo = { "$it (1)" }
        assertEquals(183, ShareDocuments.create(tree, "root", "Notes.txt", false, arrayOfNulls(2)))
        assertEquals(listOf("root/Notes.txt (1)"), calls.deleted)
        assertNull(calls.documents["root/Notes.txt (1)"])

        calls.renameTo = null
        val folder = arrayOfNulls<Any>(2)
        assertEquals(0, ShareDocuments.create(tree, "root", "Folder", true, folder))
        assertEquals(1L, (folder[1] as LongArray)[0])
    }

    @Test fun renameKeepsOnlyTheExactName() {
        val out = arrayOfNulls<String>(1)
        calls.documents["root/a"] = Entry("root/a", "a", false, 0, 0)
        assertEquals(0, ShareDocuments.rename(tree, "root/a", "b", out))
        assertEquals("b", calls.documents.getValue("root/a").name)
        calls.renameTo = { if (it == "c") "c (1)" else it }
        assertEquals(ShareDocuments.ALREADY_EXISTS, ShareDocuments.rename(tree, "root/a", "c", out))
        assertEquals("b", calls.documents.getValue("root/a").name)
    }

    @Test fun packedListingRoundTrip() {
        val entries = listOf(
            Entry("primary:A/b.txt", "b.txt", false, 1234, 1_700_000_000_000),
            Entry("primary:A/Sub", "Sub", true, 0, 0),
            Entry("primary:A/été 😀", "été 😀", false, Long.MAX_VALUE, 1),
        )
        val packed = ShareDocuments.pack(entries)
        assertEquals(9, packed.info.size)
        assertEquals(entries, ShareDocuments.unpack(packed))
        assertEquals(emptyList<Entry>(), ShareDocuments.unpack(ShareDocuments.pack(emptyList())))

        ShareDocuments.create(tree, "root", "x", false, arrayOfNulls(2))
        ShareDocuments.create(tree, "root", "y", true, arrayOfNulls(2))
        val out = arrayOfNulls<Any>(3)
        assertEquals(0, ShareDocuments.list(tree, "root", true, out))
        @Suppress("UNCHECKED_CAST")
        val listed = ShareDocuments.unpack(ShareDocuments.Packed(out[0] as Array<String>, out[1] as Array<String>, out[2] as LongArray))
        assertEquals(listOf("x", "y"), listed.map { it.name })
        assertEquals(listOf(false, true), listed.map { it.directory })
    }

    @Test fun spaceIsKept() {
        val out = LongArray(2)
        assertEquals(0, ShareDocuments.space("content://test/tree/space", out))
        assertArrayEquals(longArrayOf(10, 20), out)
    }
}
