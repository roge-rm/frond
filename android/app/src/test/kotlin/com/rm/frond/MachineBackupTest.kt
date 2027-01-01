package com.rm.frond

import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.zip.ZipEntry

class MachineBackupTest {
    @Test fun desktopBackupRoundTrip() {
        val path = System.getenv("FROND_BACKUP_FIXTURE") ?: return
        val names = mutableSetOf<String>()
        val output = File("$path.android")
        val dirs = mutableListOf<File>()
        try {
            val error = MachineBackup.read(File(path), { _, _ -> }) { name, text, input, verify ->
                val dir = java.nio.file.Files.createTempDirectory("bulk-restore").toFile()
                dirs += dir
                assertTrue(unzipPackable(input, dir, bulk = true))
                verify()
                assertTrue(names.add(name))
                assertEquals(name, SettingsFile.parse(text).machines.single().getString("name"))
                assertEquals((1L shl 20) + 40, File(dir, "session.frond").length())
                File(dir, "settings.txt").writeText(text)
                null
            }
            assertNull(error, error)
            assertEquals(setOf("First", "Téléphone"), names)
            MachineBackup.write(output.outputStream(), dirs.size) { i, zip ->
                val text = File(dirs[i], "settings.txt").readText()
                MachineBackup.add(zip, i, SettingsFile.parse(text).machines.single().getString("name"), text) {
                    zipPackable(dirs[i], it, bulk = true)
                }
            }
        } finally {
            dirs.forEach { it.deleteRecursively() }
        }
    }

    private fun withFile(body: (File) -> Unit) {
        val file = File.createTempFile("backup-test", ".zip")
        try { body(file) } finally { file.delete() }
    }

    @Test fun namesAndPacksStayTogetherAcrossPartialRestore() = withFile { file ->
        MachineBackup.write(file.outputStream(), 3) { i, zip ->
            MachineBackup.add(zip, i, "Téléphone $i", "settings $i") { out ->
                out.use { it.write("bundle $i".toByteArray()) }
            }
        }
        var n = 0
        val error = MachineBackup.read(file, { _, _ -> }) { name, settings, stream, verify ->
            val i = n++
            assertEquals("Téléphone $i", name)
            assertEquals("settings $i", settings)
            assertEquals("bundle $i", stream.use { it.readBytes().decodeToString() })
            verify()
            if (i == 1) "Unsupported" else null
        }
        assertEquals(3, n)
        assertTrue(error!!.contains("2 of 3") && error.contains("Téléphone 1: Unsupported"))
    }

    @Test fun validatesDirectoryBeforePublishing() = withFile { file ->
        for (bad in listOf("../name.txt", "3/name.txt", "2/other")) {
            MachineBackup.write(file.outputStream(), 1) { i, zip ->
                MachineBackup.add(zip, i, "Good", "{}") { it.write(1) }
                for (path in listOf(bad, "2/settings.json", "2/machine.zip")) {
                    zip.putNextEntry(ZipEntry(path))
                    zip.write(1)
                    zip.closeEntry()
                }
            }
            val result = runCatching {
                MachineBackup.read(file, { _, _ -> }) { _, _, _, _ -> throw AssertionError() }
            }
            assertTrue(result.exceptionOrNull() is IllegalArgumentException)
        }
    }

    @Test fun detectsCorruptMachineEvenIfInnerReaderStopsEarly() = withFile { file ->
        MachineBackup.write(file.outputStream(), 1) { i, zip ->
            MachineBackup.add(zip, i, "Test", "{}") { it.write("payload".toByteArray()) }
        }
        val bytes = file.readBytes()
        val offset = String(bytes, Charsets.ISO_8859_1).indexOf("payload")
        assertTrue(offset >= 0)
        bytes[offset+4] = 0
        file.writeBytes(bytes)
        val error = MachineBackup.read(file, { _, _ -> }) { _, _, stream, verify ->
            stream.read()
            verify()
            fail()
            null
        }
        assertTrue(error!!.contains("0 of 1"))
    }

    @Test fun enforcesMetadataLimits() {
        for ((name, settings) in listOf("a".repeat(1025) to "{}", "x" to "a".repeat(1048577), "a\nb" to "{}")) {
            val result = runCatching {
                MachineBackup.write(ByteArrayOutputStream(), 1) { i, zip ->
                    MachineBackup.add(zip, i, name, settings) { it.write(1) }
                }
            }
            assertTrue(result.exceptionOrNull() is IllegalArgumentException)
        }
    }
}
