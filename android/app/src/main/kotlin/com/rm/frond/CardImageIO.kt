package com.rm.frond

import android.content.ContentResolver
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import java.io.File
import java.io.IOException

// Reading a picked card image: in place through its file descriptor when it is a plain file, else
// through a private copy.
object CardImageIO {
    const val MAX_BYTES = (1886L shl 20) + 4096
    const val NO_FIT = "No device here takes a card like that."

    // Opens the document when it's a plain file the card tool can reach as /proc/self/fd/N.
    fun openRegular(resolver: ContentResolver, uri: Uri): ParcelFileDescriptor? = try {
        resolver.openFileDescriptor(uri, "r")?.let { pfd ->
            val plain = try { OsConstants.S_ISREG(Os.fstat(pfd.fileDescriptor).st_mode) } catch (e: ErrnoException) { false }
            if (plain) pfd else { pfd.close(); null }
        }
    } catch (e: Exception) {
        null
    }

    fun readHead(pfd: ParcelFileDescriptor, head: ByteArray): Boolean = try {
        var got = 0
        while (got < head.size) {
            val n = Os.pread(pfd.fileDescriptor, head, got, head.size - got, got.toLong())
            if (n <= 0) break
            got += n
        }
        true
    } catch (e: ErrnoException) {
        false
    }

    fun sizeOf(resolver: ContentResolver, uri: Uri): Long? = try {
        resolver.openFileDescriptor(uri, "r")?.use { it.statSize.takeIf { s -> s >= 0 } }
    } catch (e: Exception) {
        null
    }

    fun displayName(resolver: ContentResolver, uri: Uri): String? = try {
        resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) c.getString(0) else null
        }
    } catch (e: Exception) {
        null
    }

    // The document copied to `temp`. Returns null when done, else the message (COPY_CANCELLED on cancel).
    fun copyTo(resolver: ContentResolver, uri: Uri, temp: File, cancelled: () -> Boolean, progress: (Long, Long) -> Unit): String? {
        temp.delete()
        val size = sizeOf(resolver, uri)
        if (size != null) {
            val free = Cards.freeSpace(temp.parentFile ?: temp)
            if (free >= 0 && free < 2 * size + Cards.SPARE_BYTES) return Cards.spaceMessage(2 * size)
        }
        try {
            resolver.openInputStream(uri)?.use { input ->
                temp.outputStream().use { out ->
                    val buffer = ByteArray(1 shl 20)
                    var done = 0L
                    while (true) {
                        if (cancelled()) { temp.delete(); return COPY_CANCELLED }
                        val n = input.read(buffer)
                        if (n < 0) break
                        out.write(buffer, 0, n)
                        done += n
                        if (done > MAX_BYTES) { temp.delete(); return NO_FIT }
                        if (size != null) progress(done, size)
                    }
                }
            } ?: return "Couldn't read the image."
        } catch (e: IOException) {
            temp.delete()
            return "Couldn't read the image."
        }
        return null
    }
}
