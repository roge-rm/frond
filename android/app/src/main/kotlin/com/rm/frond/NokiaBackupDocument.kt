package com.rm.frond

import java.io.FileOutputStream
import java.io.IOException

internal object NokiaBackupDocument {
    fun discardEmpty(size: Long?, delete: () -> Unit) {
        if (size == 0L) delete()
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
