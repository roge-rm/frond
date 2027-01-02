package com.rm.frond

import java.io.FileOutputStream
import java.io.IOException

internal object NokiaBackupDocument {
    fun discardEmpty(size: Long?, delete: () -> Unit) {
        if (size == 0L) delete()
    }

    fun preflight(openSize: () -> Long?) {
        val size = try {
            openSize()
        } catch (problem: Exception) {
            if (problem is java.util.concurrent.CancellationException) throw problem
            throw IOException("Choose a location that allows read and write access to the backup file.", problem)
        }
        if (size == null || size < 0L) throw IOException("Cannot check the file size. Choose another location.")
        if (size != 0L) throw IOException("Choose a new file for the backup.")
    }

    fun write(size: Long, output: FileOutputStream, copy: () -> Unit) {
        if (size != 0L || output.channel.size() != 0L) throw IOException("Choose a new file for the backup.")
        try {
            copy()
            output.flush()
        } catch (problem: Exception) {
            runCatching { output.channel.truncate(0) }
            throw problem
        }
    }
}
