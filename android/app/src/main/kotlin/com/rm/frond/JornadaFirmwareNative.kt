package com.rm.frond

import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.attribute.BasicFileAttributes
import java.nio.file.attribute.FileTime

internal object JornadaFirmwareNative {
    const val J720 = "hp-jornada-720"
    const val J820 = "hp-jornada-820"
    const val CHOOSE_720 = "Choose an HP Jornada 720/728 flash image (.bin or ZIP)."
    const val CHOOSE_820 = "Choose the stock English HP Jornada 820 ROM dump."
    const val OTHER_720 = "This HP Jornada 720/728 image needs Allow unsupported ROMs in Settings."

    // The order matches Status in JornadaFirmwareJni.cpp.
    enum class Status(val deviceId: String? = null, val error: String? = null) {
        UNRELATED,
        INVALID_720(error = "The HP Jornada 720/728 ROM header is damaged or the ZIP contains conflicting images."),
        WRONG_SIZE_720(error = "The HP Jornada 720/728 needs the full 32 MiB flash image."),
        JORNADA_680(error = "This firmware is for the HP Jornada 680."),
        OTHER_720(J720),
        ACCEPTED_720(J720),
        INVALID_820(error = "The file doesn't match the stock English HP Jornada 820 ROM."),
        WRONG_SIZE_820(error = "The HP Jornada 820 ROM dump needs to be 15,680,824 bytes."),
        ACCEPTED_820(J820),
        ZIP_820(error = "ZIPs aren't accepted for the HP Jornada 820. Choose the raw ROM dump."),
    }

    fun inspect(file: File): Status = Status.entries[imageStatus(file.path)]

    private data class StoredFile(val path: String, val size: Long, val modified: FileTime, val identity: Any?)
    private val stored = mutableMapOf<String, Pair<StoredFile, Status>>()

    private fun storedFile(file: File): StoredFile? = try {
        val attrs = Files.readAttributes(file.toPath(), BasicFileAttributes::class.java)
        if (attrs.isRegularFile) StoredFile(file.absolutePath, attrs.size(), attrs.lastModifiedTime(), attrs.fileKey()) else null
    } catch (_: IOException) {
        null
    }

    // The home screen can check the same stored ZIP repeatedly. Imports and launches validate the image again.
    fun inspectStored(device: Device, file: File): Status {
        val key = storedFile(file) ?: return Status.UNRELATED
        synchronized(stored) {
            stored[device.id]?.let { (previous, status) -> if (previous == key) return status }
        }
        val status = inspect(file)
        if (storedFile(file) == key) synchronized(stored) { stored[device.id] = key to status }
        return status
    }

    init { System.loadLibrary("frondcard") }

    @JvmStatic private external fun imageStatus(path: String): Int
}
