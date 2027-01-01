package com.rm.frond

import android.content.Context
import android.net.Uri
import java.io.File
import java.io.FilterInputStream
import java.io.FilterOutputStream
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream

internal object MachineBackup {
    private const val MAX_COUNT = 4096
    private const val MAX_NAME = 1024
    private const val MAX_SETTINGS = 1 shl 20
    private const val MAX_PACK = 256L shl 30

    // A machine to back up. One that isn't saved is left out and named afterwards.
    internal class Item(val name: String, val saved: Boolean, val write: (Int, ZipOutputStream) -> Unit)

    fun save(context: Context, uri: Uri, progress: (Long, Long) -> Unit): String? {
        // Made first, to note what the document already holds.
        val document = ExportDocument(context.contentResolver, uri)
        return save(document, context.cacheDir, progress) {
            Sessions.list(context).map { s ->
                Item(s.name, s.saved && !s.old) { index, zip ->
                    val settings = SettingsTransfer.machineText(context, s) ?: throw IOException("Couldn't read settings for ${s.name}.")
                    add(zip, index, s.name, settings) { out ->
                        Sessions.pack(context, s, bulk = true) { out }?.let { throw IOException("${s.name}: $it") }
                    }
                }
            }
        }
    }

    internal fun save(document: ExportDocument, cacheDir: File, progress: (Long, Long) -> Unit, list: () -> List<Item>): String? {
        var note: String? = null
        val error = document.guard {
            try {
                val all = list()
                val saved = all.filter { it.saved }
                if (saved.isEmpty()) return@guard "There are no saved machines to back up."
                if (saved.size > MAX_COUNT) return@guard "A backup can contain up to $MAX_COUNT machines."
                // Never replace a file that's known to hold something.
                if ((document.size ?: 0) > 0) return@guard "Choose a new file for the backup."
                document.write(cacheDir, "Couldn't open the backup.") { stream ->
                    write(stream, saved.size) { index, zip ->
                        saved[index].write(index, zip)
                        progress(index + 1L, saved.size.toLong())
                    }
                }
                val skipped = all - saved.toSet()
                if (skipped.isNotEmpty()) note =
                    "Backed up ${saved.size}. Skipped unsaved or older machines: " + skipped.take(10).joinToString { it.name } +
                        if (skipped.size > 10) " and ${skipped.size - 10} more." else "."
                null
            } catch (e: ExportMessage) {
                throw e
            } catch (e: ExportUnopened) {
                e.message
            } catch (e: Exception) {
                "Backup failed. " + (e.message ?: "Couldn't write the file.")
            }
        }
        return error ?: note
    }

    fun restore(context: Context, uri: Uri, progress: (Long, Long) -> Unit): String? {
        val file = File.createTempFile("machine-backup-", ".zip", context.cacheDir)
        try {
            val input = context.contentResolver.openInputStream(uri) ?: return "Couldn't open the backup."
            input.use { source ->
                file.outputStream().use { copyLimited(source, it, (file.usableSpace - (16L shl 20)).coerceAtLeast(0)) }
            }
            return read(file, progress) { name, text, stream, verify ->
                val parsed = SettingsFile.parse(text)
                val entry = parsed.machines.singleOrNull() ?: return@read "Invalid machine settings."
                if (parsed.error != null || entry.optJSONObject("settings") == null || entry.optString("name") != name) return@read "Invalid machine settings."
                Sessions.unpack(context, { name }, entry, verify) { stream }
            }
        } catch (e: Exception) {
            return "Couldn't read the backup. " + (e.message ?: "")
        } finally {
            file.delete()
        }
    }

    internal fun write(output: OutputStream, count: Int, writeOne: (Int, ZipOutputStream) -> Unit) {
        ZipOutputStream(output.buffered()).use { zip ->
            require(count in 1..MAX_COUNT) { "A backup must contain 1 to $MAX_COUNT machines." }
            // The session ZIP is already compressed.
            zip.setLevel(0)
            repeat(count) { writeOne(it, zip) }
        }
    }

    internal fun add(zip: ZipOutputStream, index: Int, name: String, settings: String, pack: (OutputStream) -> Unit) {
        val prefix = "${index + 1}/"
        fun text(path: String, value: String, limit: Int) {
            val bytes = value.toByteArray()
            require(bytes.size in 1..limit) { "Invalid $path size." }
            zip.putNextEntry(ZipEntry(prefix + path))
            zip.write(bytes)
            zip.closeEntry()
        }
        checkName(name)
        text("name.txt", name, MAX_NAME)
        text("settings.json", settings, MAX_SETTINGS)
        zip.putNextEntry(ZipEntry(prefix + "machine.zip"))
        pack(object : FilterOutputStream(zip) {
            private var remaining = MAX_PACK
            override fun write(b: Int) {
                if (remaining == 0L) throw IOException("Machine bundle too large.")
                remaining--
                out.write(b)
            }
            override fun write(b: ByteArray, off: Int, len: Int) {
                if (len > remaining) throw IOException("Machine bundle too large.")
                remaining -= len
                out.write(b, off, len)
            }
            override fun close() {}
        })
        zip.closeEntry()
    }

    private fun checkName(name: String) {
        require(name.isNotBlank() && name.none { it.isISOControl() }) { "Invalid machine name." }
    }

    private fun copyLimited(input: InputStream, output: OutputStream, limit: Long) {
        val buffer = ByteArray(65536)
        var remaining = limit
        while (true) {
            val n = input.read(buffer)
            if (n < 0) break
            remaining -= n
            if (remaining < 0) throw IOException("Not enough space or the file is too large.")
            output.write(buffer, 0, n)
        }
    }

    private class Verified(input: InputStream, val entry: ZipEntry) : FilterInputStream(input) {
        private val crc = CRC32()
        private var count = 0L
        override fun read(): Int = super.read().also {
            if (it >= 0) { crc.update(it); account(1) }
        }
        override fun read(bytes: ByteArray, off: Int, len: Int): Int = super.read(bytes, off, len).also {
            if (it > 0) { crc.update(bytes, off, it); account(it) }
        }
        private fun account(n: Int) {
            count += n
            if (count > entry.size) throw IOException("Invalid entry size.")
        }
        fun verify() {
            // ZipInputStream stops before the inner central directory.
            val buffer = ByteArray(65536)
            while (read(buffer) >= 0) {}
            if (count != entry.size || crc.value != entry.crc) throw IOException("Damaged backup entry.")
        }
    }

    internal fun read(file: File, progress: (Long, Long) -> Unit,
                      restoreOne: (String, String, InputStream, () -> Unit) -> String?): String? = ZipFile(file).use { zip ->
        val invalid = "That isn't a Frond machine backup."
        require(zip.size() in 3..MAX_COUNT*3 && zip.size()%3 == 0) { invalid }
        val count = zip.size()/3
        val entries = mutableMapOf<String, ZipEntry>()
        for (e in zip.entries()) {
            require(!e.isDirectory && entries.put(e.name, e) == null) { invalid }
        }
        fun entry(i: Int, path: String, max: Long): ZipEntry =
            requireNotNull(entries["$i/$path"]?.takeIf { it.size in 1..max }) { invalid }
        fun text(e: ZipEntry) = Verified(zip.getInputStream(e), e).use {
            val out = java.io.ByteArrayOutputStream()
            copyLimited(it, out, e.size)
            it.verify()
            out.toByteArray().decodeToString(throwOnInvalidSequence = true)
        }
        for (i in 1..count) {
            entry(i, "name.txt", MAX_NAME.toLong())
            entry(i, "settings.json", MAX_SETTINGS.toLong())
            entry(i, "machine.zip", MAX_PACK)
        }
        var failures = 0
        val messages = mutableListOf<String>()
        for (i in 1..count) {
            var name = "Machine $i"
            try {
                name = text(entry(i, "name.txt", MAX_NAME.toLong())).also(::checkName)
                val settings = text(entry(i, "settings.json", MAX_SETTINGS.toLong()))
                val pack = entry(i, "machine.zip", MAX_PACK)
                Verified(zip.getInputStream(pack), pack).use { input ->
                    val borrowed = object : FilterInputStream(input) { override fun close() {} }
                    restoreOne(name, settings, borrowed, input::verify)?.let { throw IOException(it) }
                }
            } catch (e: Exception) {
                failures++
                if (messages.size < 10) messages += "$name: ${e.message ?: "Couldn't restore the machine."}"
            }
            progress(i.toLong(), count.toLong())
        }
        if (failures == 0) null else "Restored ${count - failures} of $count. Failed: $failures.\n" + messages.joinToString("\n")
    }
}
