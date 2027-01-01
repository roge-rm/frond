package com.rm.frond

import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream

// One picked document. Opening it truncates, as "wt" does.
internal class ExportStore(var bytes: ByteArray?, var sizeKnown: Boolean = true) : ExportTarget {
    var opened = 0
    var failWrite = false
    var refuseOpen = false
    var reported: Long? = null
    override fun size() = reported?.takeIf { opened > 0 } ?: bytes?.size?.toLong()?.takeIf { sizeKnown }
    override fun open(): OutputStream? {
        if (refuseOpen) return null
        opened++
        bytes = ByteArray(0)
        return object : ByteArrayOutputStream() {
            override fun write(b: ByteArray, off: Int, len: Int) {
                super.write(b, off, if (failWrite) len / 2 else len)
                bytes = toByteArray()
                if (failWrite) throw IOException("full")
            }
        }
    }
    override fun delete() { bytes = null }
}

class ExportDocumentTest {
    private val old = "an older good copy".toByteArray()
    private val new = "the new export".toByteArray()

    private fun cache(work: (File) -> Unit) {
        val dir = java.nio.file.Files.createTempDirectory("export-test").toFile()
        try {
            work(dir)
            assertEquals(emptyList<String>(), dir.list()!!.toList())
        } finally {
            dir.deleteRecursively()
        }
    }

    private fun export(store: ExportStore, dir: File, fill: (OutputStream) -> Unit = { it.write(new) }): String? {
        val document = ExportDocument(store)
        return document.guard {
            try {
                document.write(dir, fill = fill)
                null
            } catch (e: IOException) {
                "failed"
            }
        }
    }

    @Test fun refusalKeepsAnExistingDocument() {
        val store = ExportStore(old)
        assertEquals("refused", ExportDocument(store).guard { "refused" })
        assertArrayEquals(old, store.bytes)
        assertEquals(0, store.opened)
    }

    @Test fun refusalRemovesANewDocument() {
        val store = ExportStore(ByteArray(0))
        assertEquals("refused", ExportDocument(store).guard { "refused" })
        assertNull(store.bytes)
        assertEquals(0, store.opened)
    }

    @Test fun failureBeforeWritingKeepsAnExistingDocument() = cache { dir ->
        val store = ExportStore(old)
        assertEquals("failed", export(store, dir) { it.write(1); throw IOException("no data") })
        assertArrayEquals(old, store.bytes)
        assertEquals(0, store.opened)
    }

    @Test fun failureBeforeWritingRemovesANewDocument() = cache { dir ->
        val store = ExportStore(ByteArray(0))
        assertEquals("failed", export(store, dir) { throw IOException("no data") })
        assertNull(store.bytes)
    }

    @Test fun otherExceptionsCleanUpTheSameWay() = cache { dir ->
        for (start in listOf(old, ByteArray(0))) {
            val store = ExportStore(start)
            val document = ExportDocument(store)
            assertThrows(IllegalStateException::class.java) {
                document.cleanup { document.write(dir) { error("broken") } }
            }
            if (start.isEmpty()) assertNull(store.bytes) else assertArrayEquals(old, store.bytes)
        }
    }

    @Test fun failedCopyOverAnExistingDocumentSaysItMayBeDamaged() = cache { dir ->
        val store = ExportStore(old).apply { failWrite = true }
        assertEquals("Couldn't finish writing. The file may be damaged.", export(store, dir))
        assertNotNull(store.bytes)
    }

    @Test fun failedCopyRemovesANewDocument() = cache { dir ->
        val store = ExportStore(ByteArray(0)).apply { failWrite = true }
        assertEquals("failed", export(store, dir))
        assertNull(store.bytes)
    }

    // Some providers commit after close and report the old size or none until then.
    @Test fun lateOrStaleSizeAfterCloseIsStillASuccess() = cache { dir ->
        for (start in listOf(old, ByteArray(0))) for (late in listOf(0L, 3L)) {
            val store = ExportStore(start).apply { reported = late }
            assertNull(export(store, dir))
            assertArrayEquals(new, store.bytes)
        }
    }

    @Test fun newDocumentIsWrittenStraightWithNoCacheRoom() = cache { dir ->
        val store = ExportStore(ByteArray(0))
        val document = ExportDocument(store) { 0 }
        assertNull(document.guard {
            document.write(dir, expected = 100) { out ->
                assertEquals(0, dir.list()!!.size)
                out.write(new)
                out.close()
            }
            null
        })
        assertArrayEquals(new, store.bytes)
    }

    @Test fun existingDocumentWithNoCacheRoomIsLeftAlone() = cache { dir ->
        val store = ExportStore(old)
        val document = ExportDocument(store) { 0 }
        var filled = false
        assertEquals(NO_EXPORT_SPACE, document.guard { document.write(dir, expected = 100) { filled = true }; null })
        assertFalse(filled)
        assertArrayEquals(old, store.bytes)
        assertEquals(0, store.opened)
    }

    @Test fun cacheThatFillsUpSaysSo() = cache { dir ->
        val store = ExportStore(old)
        val document = ExportDocument(store)
        assertEquals(NO_EXPORT_SPACE, document.guard {
            document.write(dir) { throw IOException("write failed: ENOSPC (No space left on device)") }
            null
        })
        // An export that turns the full cache into its own message.
        val full = ExportDocument(store) { 0 }
        assertEquals(NO_EXPORT_SPACE, full.guard { full.attempt(dir) { "Couldn't export the session." } })
        assertArrayEquals(old, store.bytes)
        assertEquals(0, store.opened)
    }

    @Test fun messageFromTheFillLeavesAnExistingDocument() = cache { dir ->
        val store = ExportStore(old)
        val document = ExportDocument(store)
        assertEquals("Stop it first.", document.guard { document.attempt(dir) { "Stop it first." } })
        assertArrayEquals(old, store.bytes)
        assertEquals(0, store.opened)
    }

    @Test fun documentFilledByAnotherBeforeDiscardIsKept() {
        for (filled in listOf(true, false)) {
            val store = ExportStore(ByteArray(0))
            val document = ExportDocument(store)
            if (filled) store.bytes = old else store.sizeKnown = false
            assertEquals("refused", document.guard { "refused" })
            assertNotNull(store.bytes)
        }
    }

    @Test fun documentFilledByItsOwnWriterIsRemoved() {
        val store = ExportStore(ByteArray(0))
        val document = ExportDocument(store)
        document.claim()
        store.bytes = new
        assertEquals("failed", document.guard { "failed" })
        assertNull(store.bytes)
    }

    @Test fun sweepRemovesOnlyStagingFilesNobodyUses() = cache { dir ->
        val mine = File("/proc/self").canonicalFile.name.toInt()
        val left = listOf("export-$mine-1.tmp", "export-111-2.tmp")
        val kept = listOf("export-222-3.tmp", "other.tmp")
        (left + kept).forEach { File(dir, it).writeText("x") }
        withStaging(dir) { used ->
            sweepExports(dir) { it == 222 }
            assertTrue(used.exists())
        }
        assertEquals(kept.toSet(), dir.list()!!.toSet())
        kept.forEach { File(dir, it).delete() }
    }

    @Test fun documentThatWontOpenIsLeftAlone() = cache { dir ->
        val store = ExportStore(old).apply { refuseOpen = true }
        assertEquals("failed", export(store, dir))
        assertArrayEquals(old, store.bytes)
    }

    // Cancelled while the export is prepared, and just before the copy.
    @Test fun cancelBeforeTheCopyKeepsAnExistingDocument() = cache { dir ->
        val store = ExportStore(old)
        assertEquals("cancelled", ExportDocument(store).guard { "cancelled" })
        val document = ExportDocument(store)
        assertThrows(ExportCancelled::class.java) {
            document.cleanup { withStaging(dir) { it.writeBytes(new); document.copy(it) { true } } }
        }
        assertArrayEquals(old, store.bytes)
        assertEquals(0, store.opened)
    }

    @Test fun cancelRemovesANewDocument() = cache { dir ->
        for (after in listOf(0, 1)) {
            val store = ExportStore(ByteArray(0))
            val document = ExportDocument(store)
            var checks = 0
            assertThrows(ExportCancelled::class.java) {
                document.cleanup { withStaging(dir) { it.writeBytes(new); document.copy(it) { checks++ >= after } } }
            }
            assertNull(store.bytes)
        }
    }

    @Test fun cancelDuringTheCopySaysTheFileMayBeDamaged() = cache { dir ->
        val store = ExportStore(old)
        val document = ExportDocument(store)
        var checks = 0
        assertEquals("Cancelled. The file may be damaged.", document.guard {
            withStaging(dir) { it.writeBytes(new); document.copy(it) { checks++ >= 1 }; null }
        })
        assertNotNull(store.bytes)
    }

    @Test fun successReplacesOrFillsTheDocument() = cache { dir ->
        for (start in listOf(old, ByteArray(0))) {
            val store = ExportStore(start)
            assertNull(export(store, dir))
            assertArrayEquals(new, store.bytes)
            assertEquals(1, store.opened)
        }
    }

    @Test fun unknownSizeCountsAsContent() = cache { dir ->
        val store = ExportStore(old, sizeKnown = false)
        assertEquals("refused", ExportDocument(store).guard { "refused" })
        assertArrayEquals(old, store.bytes)
        assertNull(export(store, dir))
        assertArrayEquals(new, store.bytes)
    }

    @Test fun exportsWithoutADocumentJustRun() {
        val none: ExportDocument? = null
        assertEquals("message", none.guard { "message" })
        assertNull(none.guard { null })
    }
}
