package com.rm.frond

import android.content.ContentResolver
import android.content.Context
import android.net.Uri
import java.io.DataInputStream
import java.io.File
import java.io.IOException

internal object NokiaGeosMmc {
    const val IMAGE = "nokia-geos-mmc.img"
    private const val MAX_BYTES = 1L shl 30

    fun hasCard(session: Session): Boolean = sdGenerationOf(session.file) != 0L ||
        File(session.folder, "sd.frondsd").isFile

    fun change(context: Context, session: Session, image: Uri?, outgoing: Uri?,
               progress: (Long, Long) -> Unit): String? {
        val lock = Cards.tryRunLock(session.folder) ?: return "Stop this machine before changing its MMC."
        lock.use {
            val staging = java.nio.file.Files.createTempDirectory(context.cacheDir.toPath(), "nokia-mmc-").toFile()
            try {
                if (image != null) stage(context.contentResolver, image, staging, { false }, progress)
                val source = if (image == null) "empty" else File(staging, IMAGE).path
                val backup = outgoing?.let { File(staging, "outgoing").path }
                val exporter = outgoing?.let { destination ->
                    NokiaGeosMmcNative.Exporter { path ->
                        try {
                            val output = context.contentResolver.openOutputStream(destination, "wt")
                                ?: return@Exporter false
                            output.use { target -> File(path).inputStream().use { it.copyTo(target) } }
                            true
                        } catch (_: IOException) {
                            false
                        } catch (_: SecurityException) {
                            false
                        }
                    }
                }
                return NokiaGeosMmcNative.change(session.folder.path, source, backup, exporter)
            } finally {
                staging.deleteRecursively()
            }
        }
    }

    fun stage(resolver: ContentResolver, uri: Uri, folder: File, cancelled: () -> Boolean, progress: (Long, Long) -> Unit) {
        val message = "Choose a raw MMC image with a supported capacity."
        val size = HostFiles.size(resolver, uri)?.takeIf { it >= 0 }
        if (size != null && !CommunicatorFirmwareNative.mmcImageFits(size)) throw IOException(message)
        val target = File(folder, IMAGE)
        val input = resolver.openInputStream(uri) ?: throw IOException("Couldn't read the MMC image.")
        input.use { ZaurusImages.copyImage(it, target, MAX_BYTES, size, true, message, cancelled, progress) }
        if (!CommunicatorFirmwareNative.mmcImageFits(target.length())) throw IOException(message)
        val magic = DataInputStream(target.inputStream()).use {
            ByteArray(7).also(it::readFully).toString(Charsets.US_ASCII)
        }
        if (magic == "FRONDSD" || magic == "FRONDCF") throw IOException(message)
    }
}


internal object NokiaGeosMmcNative {
    init { System.loadLibrary("main") }

    @androidx.annotation.Keep
    fun interface Exporter {
        fun copy(path: String): Boolean
    }

    @JvmStatic external fun change(folder: String, image: String, keep: String?, exporter: Exporter?): String?
}
