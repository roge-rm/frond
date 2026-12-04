package com.rm.frond

import android.content.Context
import android.util.AtomicFile
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS

internal object TreoFirmwareNative {
    init { System.loadLibrary("frondcard") }
    // stock[0] says whether the updater read was a stock one.
    @JvmStatic external fun importUpdater(input: String, ipl: String, flash: String, anyUpdater: Boolean, stock: BooleanArray): String
    @JvmStatic external fun iplVariant(bytes: ByteArray): Int
    @JvmStatic external fun knownUpdater(size: Long, sha: String): Boolean
}

internal object TreoFirmware {
    data class Variant(val key: String, val label: String)
    val gsm = Variant("gsm", "GSM 1.20")
    val sprint = Variant("sprint", "Sprint 1.12")
    // An updater imported with "Allow unsupported ROMs" that isn't a stock one (its IPL may still be); it runs with
    // --any-firmware. Only the stock GSM 1.20 and Sprint 1.12 updaters fill gsm and sprint.
    val other = Variant("other", "Other")
    private val variants = listOf(gsm, sprint, other)
    fun identify(bytes: ByteArray) = when (TreoFirmwareNative.iplVariant(bytes)) {
        1 -> gsm
        2 -> sprint
        else -> null
    }
    fun variant(ipl: File): Variant? = runCatching {
        if (ipl.length() == 2048L) identify(ipl.readBytes()) else null
    }.getOrNull()

    fun updater(input: File): Boolean {
        val size = input.length()
        return size in setOf(15845798L, 15945263L, 9875218L, 9976547L) &&
            TreoFirmwareNative.knownUpdater(size, Firmware.sha256(input).orEmpty())
    }

    private fun root(context: Context) = File(File(context.filesDir, "firmware"), "palm-treo650")
    private fun marker(context: Context) = AtomicFile(File(root(context), "variant"))
    fun current(context: Context): Variant? {
        val root = root(context)
        if (!root.isDirectory) return null
        return runCatching {
            withLock(root) {
                val value = marker(context).openRead().bufferedReader().use { it.readLine() }
                variants.firstOrNull { it.key == value }
            }
        }.getOrNull()
    }
    fun pair(context: Context, variant: Variant? = current(context)): Pair<File, File> {
        val directory = variant?.let { File(root(context), it.key) } ?: root(context)
        return File(directory, "nor.bin") to File(directory, "nand.bin")
    }
    // anyIpl takes an IPL of the right size; the flash image is checked either way.
    fun valid(ipl: File, flash: File?, anyIpl: Boolean = false): Boolean = flash != null &&
        (if (anyIpl) ipl.length() == 2048L else variant(ipl) != null) &&
        flash.length() == 69_206_016L && runCatching {
            RandomAccessFile(flash, "r").use {
                val header = ByteArray(6)
                it.seek(13L * 128 * 528)
                it.readFully(header)
                val bipo = ByteArray(4)
                it.seek(5L * 128 * 528 + 512)
                it.readFully(bipo)
                header.contentEquals("CNAND\u0000".toByteArray(Charsets.US_ASCII)) &&
                    bipo.contentEquals("BIPO".toByteArray(Charsets.US_ASCII))
            }
        }.getOrDefault(false)
    private fun installed(root: File, expected: Variant): Boolean {
        val directory = File(root, expected.key)
        val ipl = File(directory, "nor.bin")
        val other = expected == this.other
        return (other || variant(ipl) == expected) && valid(ipl, File(directory, "nand.bin"), other)
    }

    fun ready(context: Context): Boolean =
        current(context)?.let { installed(root(context), it) } == true

    fun installed(context: Context): List<Variant> =
        variants.filter { installed(root(context), it) }

    @Synchronized
    private fun <T> withLock(root: File, work: () -> T): T =
        RandomAccessFile(File(root, ".firmware.lock"), "rw").use { lock ->
            lock.channel.lock().use { work() }
        }

    fun select(context: Context, variant: Variant): String? {
        val root = root(context)
        if (!root.isDirectory) return "Import this firmware first."
        return try {
            withLock(root) { selectLocked(context, variant) }
        } catch (_: IOException) {
            "Couldn't save the firmware choice."
        }
    }

    private fun selectLocked(context: Context, variant: Variant): String? {
        if (!installed(root(context), variant)) return "Import this firmware first."
        val marker = marker(context)
        return try {
            val out = marker.startWrite()
            try {
                out.write(variant.key.toByteArray())
                marker.finishWrite(out)
            } catch (failure: Exception) {
                marker.failWrite(out)
                throw failure
            }
            null
        } catch (_: Exception) { "Couldn't save the firmware choice." }
    }

    // anyUpdater is the "Allow unsupported ROMs" setting: an updater that isn't a stock one is taken when it holds the same pieces.
    fun install(context: Context, updater: File, anyUpdater: Boolean = false): String? =
        install(root(context), updater, anyUpdater) { selectLocked(context, it) }

    internal fun install(root: File, updater: File, anyUpdater: Boolean = false, selectVariant: (Variant) -> String?): String? {
        if (!root.mkdirs() && !root.isDirectory) return "Couldn't save the firmware."
        val stage = runCatching { Files.createTempDirectory(root.toPath(), ".import-") }.getOrNull()
            ?: return "Couldn't stage the firmware."
        val backup = stage.resolve("previous").toFile()
        var keepBackup = false
        try {
            val staged = stage.resolve("pair").toFile()
            if (!staged.mkdir()) return "Couldn't stage the firmware."
            val ipl = File(staged, "nor.bin")
            val flash = File(staged, "nand.bin")
            val stock = BooleanArray(1)
            val error = TreoFirmwareNative.importUpdater(updater.path, ipl.path, flash.path, anyUpdater, stock)
            val known = stock[0]
            if (error.isNotEmpty()) return error
            val variant = (if (known) variant(ipl) else other.takeIf { anyUpdater }) ?: return "Couldn't read the Treo 650 firmware."
            if (!valid(ipl, flash, variant == other)) return "Couldn't read the Treo 650 firmware."

            return withLock(root) {
                // A new "other" import always replaces the old one.
                if (variant == other || !installed(root, variant)) {
                    val target = File(root, variant.key)
                    val hasPrevious = Files.exists(target.toPath(), NOFOLLOW_LINKS)
                    if (hasPrevious && !target.renameTo(backup))
                        return@withLock "Couldn't save the firmware."
                    if (!staged.renameTo(target)) {
                        keepBackup = hasPrevious && !backup.renameTo(target)
                        return@withLock if (keepBackup) "Couldn't restore the previous firmware. It is in ${backup.path}."
                            else "Couldn't save the firmware."
                    }
                }
                selectVariant(variant)
            }
        } catch (_: IOException) {
            return "Couldn't save the firmware."
        } finally {
            // A damaged firmware folder can contain links. Leave their targets alone.
            if (!keepBackup) runCatching {
                Files.walk(stage).use { paths -> paths.sorted(Comparator.reverseOrder()).forEach { Files.delete(it) } }
            }
        }
    }

    fun forSession(context: Context, session: Session): Variant? =
        if (session.saved) Sessions.treoVariant(session.file) else current(context)
}
