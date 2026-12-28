package com.rm.frond

import android.content.Context
import android.net.Uri
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.withContext
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.RandomAccessFile
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.StandardOpenOption

internal object RitaFirmware {
    private const val RITA_FILE_LIMIT = 32L shl 20
    // The Nokia 9300i core is larger than 32 MiB.
    private const val NOKIA_FLASH_FILE_LIMIT = 40L shl 20

    fun limit(device: Device) = if (device.nokiaS80) NOKIA_FLASH_FILE_LIMIT else RITA_FILE_LIMIT
    private const val SAVE_ERROR = "Couldn't save the firmware set."
    const val IN_USE = "The firmware set is in use. Try again."
    private val names = listOf("core.bin", "language.bin", "c-drive.bin")
    private val setName = Regex("set-[A-Za-z0-9]{6}")

    class Set(val directory: File) {
        val core = File(directory, names[0])
        val language = File(directory, names[1])
        val drive = File(directory, names[2])
        val complete get() = core.isFile && language.isFile && drive.isFile
        val any get() = File(directory, "any-firmware").isFile
        fun arguments(device: Device) = if (device.nokiaS80)
            listOf(core.path, "--nokia-language", language.path, "--nokia-user", drive.path)
        else listOf(core.path, "--p900-rolf", language.path, "--p900-cdrive", drive.path) +
            if (any) listOf("--any-firmware") else emptyList()
    }

    fun active(target: File): Set? = try {
        File(target, "active-set").takeIf { it.length() == 10L }?.readText(Charsets.US_ASCII)
            ?.takeIf(setName::matches)?.let { Set(File(target, it)) }
    } catch (_: IOException) {
        null
    }

    fun tryLock(target: File) = FileLocks.tryLock(File(target, "active-set.lock"))

    private fun syncFolder(folder: File) = try {
        FileChannel.open(folder.toPath(), StandardOpenOption.READ).use { it.force(true) }
        true
    } catch (_: IOException) {
        false
    }

    private fun prune(target: File, keep: File?): Boolean {
        val folders = target.listFiles() ?: return false
        var removed = true
        for (folder in folders) {
            if (folder != keep && setName.matches(folder.name) && folder.isDirectory &&
                !Files.isSymbolicLink(folder.toPath()) && !folder.deleteRecursively()) removed = false
        }
        return removed
    }

    private fun copy(open: () -> InputStream?, file: File, limit: Long): Boolean = try {
        val input = open() ?: throw IOException()
        input.use {
            file.outputStream().use { output ->
                val buffer = ByteArray(64 * 1024)
                var size = 0L
                while (true) {
                    val count = it.read(buffer)
                    if (count < 0) break
                    size += count
                    if (size > limit) throw IOException()
                    output.write(buffer, 0, count)
                }
                output.fd.sync()
                size > 0
            }
        }
    } catch (_: IOException) {
        false
    } catch (_: SecurityException) {
        false
    }

    // Validate private copies so the files accepted by the picker are the ones installed.
    suspend fun import(
        context: Context, device: Device, picks: List<Uri?>, any: Boolean,
        name: (Uri) -> String?, confirm: suspend () -> Boolean,
    ): String? = import(Firmware.folder(context, device), device, picks, any, name,
        context.contentResolver::openInputStream, confirm)

    suspend fun <T : Any> import(
        target: File, device: Device, picks: List<T?>, any: Boolean,
        name: (T) -> String?, open: (T) -> InputStream?, confirm: suspend () -> Boolean,
    ): String? {
        var pending: File? = null
        try {
            val previous = withContext(Dispatchers.IO) { active(target) }
            val prepared = withContext(Dispatchers.IO) {
                target.mkdirs()
                // A writer cleaning up old sets must leave other imports' copies alone.
                val directory = Files.createTempDirectory(target.toPath(), ".pending-set-").toFile()
                pending = directory
                for ((index, uri) in picks.withIndex()) {
                    if (uri != null && !copy({ open(uri) }, File(directory, names[index]), limit(device)))
                        return@withContext "Couldn't read ${name(uri) ?: uri}."
                }
                val error = P900FirmwareNative.validate(device.id, directory.path, any)
                val marker = File(directory, "any-firmware")
                if (error == null && marker.isFile) RandomAccessFile(marker, "rw").use { it.fd.sync() }
                error
            }
            if (prepared != null) return prepared
            if (previous?.complete == true && !confirm()) return ""
            return withContext(Dispatchers.IO) {
                val directory = checkNotNull(pending)
                val held = tryLock(target) ?: return@withContext IN_USE
                held.use {
                    if (active(target)?.directory != previous?.directory) return@withContext IN_USE
                    val published = File(target, "set-" + java.util.UUID.randomUUID().toString().take(6))
                    if (!syncFolder(directory) || published.exists()) return@withContext SAVE_ERROR
                    val selection = File(target, "active-set")
                    val next = Files.createTempFile(target.toPath(), ".active-set-", null).toFile()
                    var selected = false
                    try {
                        next.outputStream().use {
                            it.write(published.name.toByteArray(Charsets.US_ASCII))
                            it.fd.sync()
                        }
                        if (!directory.renameTo(published)) return@withContext SAVE_ERROR
                        pending = null
                        if (!syncFolder(target) || !next.renameTo(selection)) return@withContext SAVE_ERROR
                        selected = true
                    } finally {
                        next.delete()
                        if (!selected && pending == null) published.deleteRecursively()
                    }
                    // Keep the old set until the selection rename is durable.
                    if (syncFolder(target)) prune(target, published)
                    null
                }
            }
        } catch (_: IOException) {
            return SAVE_ERROR
        } finally {
            withContext(NonCancellable + Dispatchers.IO) { pending?.deleteRecursively() }
        }
    }

    fun remove(target: File): String? {
        val error = "Couldn't remove the firmware set."
        return try {
            val held = tryLock(target) ?: return IN_USE
            held.use {
                val selection = File(target, "active-set")
                if ((selection.exists() && !selection.delete()) || !syncFolder(target) ||
                    !prune(target, null)) error else null
            }
        } catch (_: IOException) {
            error
        }
    }
}
