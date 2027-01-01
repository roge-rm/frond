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
import java.nio.file.Files

internal object RitaFirmware {
    val LIMIT get() = FirmwareStore.ritaLimit(false)
    fun limit(device: Device) = FirmwareStore.ritaLimit(device.nokiaS80)
    private const val SAVE_ERROR = "Couldn't save the firmware set."
    const val IN_USE = "The firmware set is in use. Try again."
    private val names = listOf("core.bin", "language.bin", "c-drive.bin")

    class Set(val directory: File, private val s80: Boolean = false) {
        val core = File(directory, names[0])
        val language = File(directory, names[1])
        val drive = File(directory, names[2])
        val complete get() = core.isFile && language.isFile && drive.isFile
        val any get() = !s80 && File(directory, "any-firmware").isFile
        val arguments get() = if (s80)
            listOf(core.path, "--nokia-language", language.path, "--nokia-user", drive.path)
        else listOf(core.path, "--p900-rolf", language.path, "--p900-cdrive", drive.path) +
            if (any) listOf("--any-firmware") else emptyList()
    }

    fun active(target: File, s80: Boolean = false): Set? =
        FirmwareStore.ritaActive(target.path, s80)?.let { Set(File(target, it), s80) }

    fun tryLock(target: File) = FileLocks.tryLock(File(target, "active-set.lock"))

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
        context.contentResolver::openInputStream, confirm, s80 = device.nokiaS80)

    suspend fun <T : Any> import(
        target: File, device: Device, picks: List<T?>, any: Boolean,
        name: (T) -> String?, open: (T) -> InputStream?, confirm: suspend () -> Boolean, s80: Boolean = device.nokiaS80,
    ): String? {
        if (picks.size != names.size) return SAVE_ERROR
        val limit = FirmwareStore.ritaLimit(s80)
        var pending: File? = null
        try {
            val previous = withContext(Dispatchers.IO) { active(target, s80) }
            val prepared = withContext(Dispatchers.IO) {
                target.mkdirs()
                if (Files.isSymbolicLink(target.toPath())) return@withContext SAVE_ERROR
                // A writer cleaning up old sets must leave other imports' copies alone.
                val directory = Files.createTempDirectory(target.toPath(), ".pending-set-").toFile()
                pending = directory
                for ((index, uri) in picks.withIndex()) {
                    if (uri != null && !copy({ open(uri) }, File(directory, names[index]), limit))
                        return@withContext "Couldn't read ${name(uri) ?: uri}."
                }
                val error = P900FirmwareNative.validate(device.id, directory.path, any && !s80)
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
                    if (active(target, s80)?.directory != previous?.directory) return@withContext IN_USE
                    val published = File(target, "set-" + java.util.UUID.randomUUID().toString().take(6))
                    if (Files.exists(published.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS) ||
                        !directory.renameTo(published)) return@withContext SAVE_ERROR
                    pending = published
                    if (!FirmwareStore.ritaActivate(target.path, published.name, s80)) return@withContext SAVE_ERROR
                    pending = null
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
                if (FirmwareStore.ritaRemove(target.path)) null else error
            }
        } catch (_: IOException) {
            error
        }
    }
}
