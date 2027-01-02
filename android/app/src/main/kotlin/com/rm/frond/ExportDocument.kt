package com.rm.frond

import android.content.ContentResolver
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File
import java.io.FilterOutputStream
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

// Cancelled with no content lost.
internal class ExportCancelled : IOException("Cancelled")

// A failure whose message is shown as it is. Not an IOException, so the catches for ordinary
// failures don't replace it.
internal open class ExportMessage(message: String, cause: Throwable? = null) : Exception(message, cause)

// The copy into a document that had content didn't finish.
internal class ExportDamaged(message: String, cause: Throwable) : ExportMessage(message, cause)

internal const val NO_EXPORT_SPACE = "Not enough space on this device. Choose a new file."

internal class ExportNoSpace(cause: Throwable? = null) : ExportMessage(NO_EXPORT_SPACE, cause)

// A cache with less than this left counts as full.
private const val FULL_CACHE = 1L shl 20

private fun saysFull(e: Throwable) = generateSequence(e) { it.cause }.take(8)
    .any { it.message?.let { m -> "ENOSPC" in m || "No space left" in m } == true }

// Staging files this process is using. The sweep and new files take its lock.
private val staging = HashSet<String>()
// The emulator runs in its own process, so a staging file's name says whose it is.
private val processId by lazy { runCatching { File("/proc/self").canonicalFile.name.toInt() }.getOrDefault(0) }
private val stagingName = Regex("export-(\\d+)-.*\\.tmp")

// Runs `work` with a private file to prepare an export in.
internal fun <T> withStaging(cacheDir: File, work: (File) -> T): T {
    val file = try {
        synchronized(staging) { File.createTempFile("export-$processId-", ".tmp", cacheDir).also { staging.add(it.name) } }
    } catch (e: IOException) {
        if (saysFull(e) || cacheDir.usableSpace < FULL_CACHE) throw ExportNoSpace(e)
        throw e
    }
    return try {
        work(file)
    } finally {
        file.delete()
        synchronized(staging) { staging.remove(file.name) }
    }
}

// Removes staging files left by a process that was killed.
internal fun sweepExports(cacheDir: File, running: (Int) -> Boolean = { File("/proc/$it").exists() }) {
    synchronized(staging) {
        for (file in cacheDir.listFiles().orEmpty()) {
            val owner = stagingName.matchEntire(file.name)?.groupValues?.get(1)?.toIntOrNull() ?: continue
            val used = if (owner == processId) file.name in staging else running(owner)
            if (!used) file.delete()
        }
    }
}

// Leaves the stream underneath for its owner to close.
private class Unclosed(private val under: OutputStream) : FilterOutputStream(under) {
    override fun write(b: ByteArray, off: Int, len: Int) = under.write(b, off, len)
    override fun close() = flush()
}

// The document an export goes to. The save picker can hand back an existing file, so make this before
// anything writes there: a document with content (or of unknown size) is never deleted.
internal class ExportDocument(private val target: ExportTarget,
                              private val room: (File) -> Long = { it.usableSpace }) {
    constructor(resolver: ContentResolver, uri: Uri) : this(ResolverTarget(resolver, uri))

    // As it was picked; null when unknown.
    val size = runCatching { target.size() }.getOrNull()
    val hadContent = size != 0L
    private var opened = false

    // For a writer that fills the document itself.
    fun claim() { opened = true }

    // Removes the new, empty document an export didn't fill. One this export never opened is only
    // removed while it's still empty.
    fun discard() {
        if (hadContent) return
        if (!opened && runCatching { target.size() }.getOrNull() != 0L) return
        runCatching { target.delete() }
    }

    private fun open(unopened: String): OutputStream {
        val output = target.open() ?: throw ExportUnopened(unopened)
        opened = true
        return output
    }

    // Copies a finished export into the document, truncating it only now.
    fun copy(source: File, unopened: String = "Couldn't write there.", cancelled: () -> Boolean = { false }) {
        val length = source.length()
        source.inputStream().use { input ->
            if (cancelled()) throw ExportCancelled()
            val output = open(unopened)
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
                if (written != length) throw IOException("The file was not fully written.")
            } catch (e: Exception) {
                if (!hadContent) throw e
                val what = if (e is ExportCancelled) "Cancelled." else "Couldn't finish writing."
                throw ExportDamaged("$what The file may be damaged.", e)
            }
        }
    }

    // Writes an export made by `fill`. A new document is written straight to; one with content gets a
    // private copy first. A message from `fill` is returned and an existing document isn't touched.
    // `expected` is the export's size, when known.
    fun attempt(cacheDir: File, unopened: String = "Couldn't write there.", expected: Long? = null,
                cancelled: () -> Boolean = { false }, fill: (OutputStream) -> String?): String? {
        if (!hadContent) {
            if (cancelled()) throw ExportCancelled()
            val error = open(unopened).use { out -> fill(Unclosed(out)).also { out.flush() } }
            if (error == null && cancelled()) throw ExportCancelled()
            return error
        }
        if (expected != null && room(cacheDir) < expected) throw ExportNoSpace()
        return withStaging(cacheDir) { file ->
            val error = try {
                file.outputStream().use { fill(Unclosed(it)) }
            } catch (e: Exception) {
                if (saysFull(e) || room(cacheDir) < FULL_CACHE) throw ExportNoSpace(e)
                throw e
            }
            if (error == null) copy(file, unopened, cancelled)
            else if (room(cacheDir) < FULL_CACHE) throw ExportNoSpace()
            error
        }
    }

    // `attempt` for an export that reports failure by throwing.
    fun write(cacheDir: File, unopened: String = "Couldn't write there.", expected: Long? = null,
              cancelled: () -> Boolean = { false }, fill: (OutputStream) -> Unit) {
        attempt(cacheDir, unopened, expected, cancelled) { fill(it); null }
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
    } catch (e: ExportMessage) {
        return e.message
    } finally {
        if (!done) this?.discard()
    }
}
