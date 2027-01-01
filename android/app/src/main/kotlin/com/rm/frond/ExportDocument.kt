package com.rm.frond

import android.content.ContentResolver
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File
import java.io.IOException
import java.io.OutputStream

// A picked document, as the exports see it.
internal interface ExportTarget {
    fun size(): Long?           // null when the provider doesn't say
    fun open(): OutputStream?   // truncates
    fun delete()
}

private class ResolverTarget(private val resolver: ContentResolver, private val uri: Uri) : ExportTarget {
    override fun size() = resolver.openFileDescriptor(uri, "r")?.use { it.statSize.takeIf { n -> n >= 0 } }
    override fun open() = resolver.openOutputStream(uri, "wt")
    override fun delete() { DocumentsContract.deleteDocument(resolver, uri) }
}

// The document couldn't be opened for writing.
internal class ExportUnopened(message: String) : IOException(message)

// Cancelled with the document unharmed.
internal class ExportCancelled : IOException("Cancelled")

// The copy into a document that had content didn't finish. Not an IOException, so the catches for
// ordinary failures don't replace its message.
internal class ExportDamaged(message: String, cause: Throwable) : Exception(message, cause)

// Runs `work` with a private file to prepare an export in.
internal fun <T> withStaging(cacheDir: File, work: (File) -> T): T {
    val file = File.createTempFile("export-", ".tmp", cacheDir)
    return try { work(file) } finally { file.delete() }
}

// The document an export goes to. The save picker can hand back an existing file, so make this before
// anything writes there: a document with content (or of unknown size) is never deleted.
internal class ExportDocument(private val target: ExportTarget) {
    constructor(resolver: ContentResolver, uri: Uri) : this(ResolverTarget(resolver, uri))

    val hadContent = runCatching { target.size() }.getOrNull() != 0L

    // Removes the new, empty document an export didn't fill.
    fun discard() {
        if (!hadContent) runCatching { target.delete() }
    }

    // Copies the finished export into the document, truncating it only now.
    fun copy(source: File, unopened: String = "Couldn't write there.", cancelled: () -> Boolean = { false }) {
        val length = source.length()
        source.inputStream().use { input ->
            if (cancelled()) throw ExportCancelled()
            val output = target.open() ?: throw ExportUnopened(unopened)
            try {
                var written = 0L
                output.use { out ->
                    val buffer = ByteArray(1 shl 20)
                    while (true) {
                        if (cancelled()) throw ExportCancelled()
                        val n = input.read(buffer)
                        if (n < 0) break
                        out.write(buffer, 0, n)
                        written += n
                    }
                    out.flush()
                }
                val size = runCatching { target.size() }.getOrNull()
                if (written != length || (size != null && size != length)) throw IOException("The file was not fully written.")
            } catch (e: Exception) {
                if (!hadContent) throw e
                val what = if (e is ExportCancelled) "Cancelled." else "Couldn't finish writing."
                throw ExportDamaged("$what The file may be damaged.", e)
            }
        }
    }

    // Prepares the export in a private file with `fill`, then copies it in.
    fun stage(cacheDir: File, unopened: String = "Couldn't write there.", fill: (OutputStream) -> Unit) {
        withStaging(cacheDir) { file ->
            file.outputStream().use(fill)
            copy(file, unopened)
        }
    }

    // Runs an export that reports failure by throwing.
    inline fun <T> cleanup(work: () -> T): T {
        var done = false
        try {
            val result = work()
            done = true
            return result
        } finally {
            if (!done) discard()
        }
    }
}

// Runs an export that reports failure as a message. Null `this` is work with no document to fill.
internal inline fun ExportDocument?.guard(work: () -> String?): String? {
    var done = false
    try {
        val error = work()
        done = error == null
        return error
    } catch (e: ExportDamaged) {
        return e.message
    } finally {
        if (!done) this?.discard()
    }
}
