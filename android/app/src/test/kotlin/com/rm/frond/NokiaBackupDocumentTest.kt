package com.rm.frond

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import org.junit.Assert.*
import org.junit.Test

class NokiaBackupDocumentTest {
    @Test fun existingBackupSurvivesCancelTransferFailureAndFinalWrite() {
        val file = File.createTempFile("nokia", ".zip")
        val original = byteArrayOf(80, 75, 3, 4, 99)
        try {
            file.writeBytes(original)
            fun discard(size: Long?) = NokiaBackupDocument.discardEmpty(size) { file.delete() }
            // Cancel before the cable starts, then a failed transfer.
            discard(file.length())
            assertArrayEquals(original, file.readBytes())
            discard(null)
            discard(-1)
            discard(file.length())
            assertArrayEquals(original, file.readBytes())
            for (size in listOf(file.length(), -1L, 0L)) {
                FileOutputStream(file, true).use { out ->
                    assertThrows(IOException::class.java) {
                        NokiaBackupDocument.write(size, out) { fail("Opened an existing ZIP for writing") }
                    }
                }
                discard(file.length())
                assertArrayEquals(original, file.readBytes())
            }
        } finally {
            file.delete()
        }
    }

    @Test fun failedCopyToNewDocumentRollsBack() {
        val file = File.createTempFile("nokia", ".zip")
        try {
            FileOutputStream(file, true).use { out ->
                assertThrows(IOException::class.java) {
                    NokiaBackupDocument.write(0, out) {
                        out.write(1)
                        throw IOException("No space")
                    }
                }
            }
            assertEquals(0L, file.length())
            NokiaBackupDocument.discardEmpty(file.length()) { file.delete() }
            assertFalse(file.exists())
        } finally {
            file.delete()
        }
    }
}
