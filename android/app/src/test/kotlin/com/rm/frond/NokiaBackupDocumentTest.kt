package com.rm.frond

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import org.junit.Assert.*
import org.junit.Test

class NokiaBackupDocumentTest {
    @Test fun preflightRefusesExistingUnknownAndInaccessibleDocuments() {
        for (size in listOf(15L, -1L, null)) {
            val problem = assertThrows(IOException::class.java) {
                NokiaBackupDocument.preflight { size }
            }
            assertTrue(problem.message!!.contains(if (size == 15L) "new file" else "another location"))
        }
        for (problem in listOf(SecurityException("rw denied"), IOException("Illegal seek"))) {
            val error = assertThrows(IOException::class.java) {
                NokiaBackupDocument.preflight { throw problem }
            }
            assertSame(problem, error.cause)
        }
    }

    @Test fun fileFilledDuringTransferSurvives() {
        val file = File.createTempFile("nokia", ".zip")
        try {
            NokiaBackupDocument.preflight { file.length() }
            file.writeText("another backup")
            FileOutputStream(file, true).use { output ->
                assertThrows(IOException::class.java) {
                    NokiaBackupDocument.write(file.length(), output) { fail("Overwrote another backup") }
                }
            }
            assertEquals("another backup", file.readText())
        } finally {
            file.delete()
        }
    }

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
