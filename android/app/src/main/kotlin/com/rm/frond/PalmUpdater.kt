package com.rm.frond

import java.io.File

// Palm's updaters for the Tungsten T5 and LifeDrive, kept as they are. The core makes the new machine's storage from one.
internal object PalmUpdater {
    init { System.loadLibrary("frondcard") }

    // The device id can be one the app doesn't offer yet.
    data class Found(val id: String, val label: String, val stock: Boolean)

    const val MAX_BYTES = 64L shl 20
    private val names = mapOf("palm-tungsten-t5" to "Palm Tungsten T5", "palm-lifedrive" to "Palm LifeDrive")

    // Reading and unpacking an updater is slow, so the last answer is kept for the same file.
    private data class Key(val path: String, val size: Long, val modified: Long, val other: Boolean)
    private var last: Pair<Key, Found?>? = null

    // other also takes an updater that isn't the stock one.
    @Synchronized fun inspect(file: File, other: Boolean = false): Found? {
        if (file.length() !in 4..MAX_BYTES) return null
        val key = Key(file.path, file.length(), file.lastModified(), other)
        last?.let { if (it.first == key) return it.second }
        val fields = identify(file.path, other)?.split('\t')
        val found = fields?.let { Found(it[0], names.getValue(it[0]), it[1] == "1") }
        last = key to found
        return found
    }

    // An EXE or a ZIP. It's checked whole at import and by the core at start.
    fun stored(file: File): Boolean = file.length() in 4..MAX_BYTES && runCatching {
        file.inputStream().use { input ->
            val head = ByteArray(2)
            input.read(head) == 2 && String(head, Charsets.US_ASCII).let { it == "MZ" || it == "PK" }
        }
    }.getOrDefault(false)

    fun choose(device: Device) =
        if (device.lifeDrive) "Choose Palm's LifeDrive 2.0 updater, the ZIP or the EXE."
        else "Choose Palm's Tungsten T5 1.1 updater, the ZIP or the EXE."

    // A picked file: a message when it's an updater for another device or one that isn't offered.
    fun rejection(file: File, device: Device?): String? {
        val found = inspect(file) ?: return null
        return when {
            device != null && device.id != found.id -> "This firmware is for the ${found.label}. Choose ${found.label}."
            Device.byId(found.id) == null && device == null -> "The ${found.label} isn't available yet."
            else -> null
        }
    }

    fun check(device: Device, file: File, nand: File?, unsupported: Firmware.Unsupported?): String? {
        val found = inspect(file, device.palmUpdater)
        return when {
            found == null -> choose(device)
            found.id != device.id -> "This firmware is for the ${found.label}. Choose ${found.label}."
            nand != null -> "The ${device.label} takes one firmware updater."
            !found.stock && unsupported?.tolerate() != true -> "This firmware updater needs Allow unsupported ROMs in Settings."
            else -> null
        }
    }

    @JvmStatic private external fun identify(path: String, other: Boolean): String?
}
