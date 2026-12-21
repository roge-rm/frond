package com.rm.frond

import android.content.Context
import android.net.Uri
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.withContext
import java.io.File
import java.io.IOException
import java.nio.file.Files

internal object RitaFirmware {
    const val LIMIT = 32L shl 20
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
        val arguments get() = listOf(core.path, "--p900-rolf", language.path, "--p900-cdrive", drive.path) +
            if (any) listOf("--any-firmware") else emptyList()
    }

    fun active(target: File): Set? = try {
        File(target, "active-set").takeIf { it.length() == 10L }?.readText(Charsets.US_ASCII)
            ?.takeIf(setName::matches)?.let { Set(File(target, it)) }
    } catch (_: IOException) {
        null
    }

    fun tryLock(target: File) = FileLocks.tryLock(File(target, "active-set.lock"))

    private fun copy(context: Context, uri: Uri, file: File): Boolean = try {
        val input = context.contentResolver.openInputStream(uri) ?: throw IOException()
        input.use {
            file.outputStream().use { output ->
                val buffer = ByteArray(64 * 1024)
                var size = 0L
                while (true) {
                    val count = it.read(buffer)
                    if (count < 0) break
                    size += count
                    if (size > LIMIT) throw IOException()
                    output.write(buffer, 0, count)
                }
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
    ): String? {
        val target = Firmware.folder(context, device)
        var pending: File? = null
        try {
            val prepared = withContext(Dispatchers.IO) {
                target.mkdirs()
                val directory = File(target, "set-" + java.util.UUID.randomUUID().toString().take(6))
                if (!directory.mkdir()) return@withContext SAVE_ERROR
                pending = directory
                for ((index, uri) in picks.withIndex()) {
                    if (uri != null && !copy(context, uri, File(directory, names[index])))
                        return@withContext "Couldn't read ${name(uri) ?: uri}."
                }
                P900FirmwareNative.validate(device.id, directory.path, any)
            }
            if (prepared != null) return prepared
            val previous = withContext(Dispatchers.IO) { active(target) }
            if (previous?.complete == true && !confirm()) return ""
            return withContext(Dispatchers.IO) {
                val directory = checkNotNull(pending)
                val held = tryLock(target) ?: return@withContext IN_USE
                held.use {
                    if (active(target)?.directory != previous?.directory) return@withContext IN_USE
                    val selection = File(target, "active-set")
                    val next = Files.createTempFile(target.toPath(), ".active-set-", null).toFile()
                    try {
                        next.writeText(directory.name)
                        if (!next.renameTo(selection)) return@withContext SAVE_ERROR
                        pending = null
                    } finally {
                        next.delete()
                    }
                    if (previous != null && !previous.directory.deleteRecursively())
                        "The new set is active, but the previous set couldn't be removed."
                    else null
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
                val previous = active(target)
                val selection = File(target, "active-set")
                if ((selection.exists() && !selection.delete()) ||
                    (previous != null && !previous.directory.deleteRecursively())) error else null
            }
        } catch (_: IOException) {
            error
        }
    }
}
