package com.rm.frond

import android.content.ContentResolver
import android.database.Cursor
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.StatFs
import android.provider.DocumentsContract
import android.provider.DocumentsContract.Document
import android.provider.DocumentsContract.Root
import java.io.FileNotFoundException
import java.io.IOException

// The Device Emulator's folder share over the Storage Access Framework. The core calls these static methods through
// JNI (ShareDocumentsJni.cpp), on its emulation thread. Each returns a Win32 status, with LOST added when the tree can
// no longer be reached; no exception gets back to native code. Document IDs are the provider's own.
object ShareDocuments {
    const val OK = 0
    const val FILE_NOT_FOUND = 2
    const val PATH_NOT_FOUND = 3
    const val ACCESS_DENIED = 5
    const val NOT_READY = 21
    const val GEN_FAILURE = 31
    const val DISK_FULL = 112
    const val ALREADY_EXISTS = 183
    // Added to a status: the share is gone (access withdrawn or its folder deleted).
    const val LOST = 0x10000

    // Set by FrondActivity before the core starts.
    @Volatile @JvmStatic var resolver: ContentResolver? = null
    @Volatile internal var testCalls: DocumentCalls? = null

    private val calls: DocumentCalls?
        get() = testCalls ?: resolver?.let { ResolverCalls(it) }

    // What a failing call was aimed at, which decides the "missing" status.
    enum class Target { ROOT, FOLDER, DOCUMENT }

    data class Entry(val id: String, val name: String, val directory: Boolean, val size: Long, val modified: Long)

    // A listing as JNI reads it: names, IDs and three longs per entry {directory 0/1, size, modified ms}.
    class Packed(val names: Array<String>, val ids: Array<String>, val info: LongArray)

    fun pack(entries: List<Entry>): Packed = Packed(
        Array(entries.size) { entries[it].name },
        Array(entries.size) { entries[it].id },
        LongArray(entries.size * 3).also { info ->
            entries.forEachIndexed { i, e ->
                info[i * 3] = if (e.directory) 1 else 0
                info[i * 3 + 1] = e.size
                info[i * 3 + 2] = e.modified
            }
        })

    fun unpack(packed: Packed): List<Entry> = packed.names.indices.map {
        Entry(packed.ids[it], packed.names[it], packed.info[it * 3] != 0L, packed.info[it * 3 + 1], packed.info[it * 3 + 2])
    }

    // The status for a failed SAF call. A null error is a call that gave nothing back.
    fun status(error: Throwable?, target: Target): Int {
        val missing = when (target) {
            Target.ROOT -> NOT_READY or LOST
            Target.FOLDER -> PATH_NOT_FOUND
            Target.DOCUMENT -> FILE_NOT_FOUND
        }
        return when (error) {
            null -> GEN_FAILURE
            is SecurityException ->
                if (error.message?.contains("not a descendant") == true) missing
                else ACCESS_DENIED or LOST
            is FileNotFoundException, is IllegalArgumentException -> missing
            is UnsupportedOperationException -> ACCESS_DENIED
            else -> when {
                noSpace(error) -> DISK_FULL
                error is IllegalStateException && error.message?.contains("exists") == true -> ALREADY_EXISTS
                else -> GEN_FAILURE
            }
        }
    }

    private fun noSpace(error: Throwable): Boolean {
        var e: Throwable? = error
        while (e != null) {
            val text = e.message.orEmpty()
            if (text.contains("ENOSPC") || text.contains("No space", ignoreCase = true)) return true
            e = e.cause
        }
        return false
    }

    // Runs a call; a missing folder or document whose root is gone too reads as the root being gone. A refused call
    // on a document is only lost when the grant is gone or the root stops answering; else it's just refused (a file
    // the provider won't open for writing, say).
    private inline fun guarded(tree: String, target: Target, call: (DocumentCalls) -> Int): Int {
        val c = calls ?: return GEN_FAILURE
        return try {
            call(c)
        } catch (e: Throwable) {
            val status = status(e, target)
            val missing = status == FILE_NOT_FOUND || status == PATH_NOT_FOUND
            val refused = e is SecurityException && (status and LOST) != 0
            if (target != Target.ROOT && (missing || refused)) {
                if (refused && !(try { c.granted(tree) } catch (_: Throwable) { false })) return status
                try {
                    c.query(tree, c.rootId(tree)) ?: return NOT_READY or LOST
                } catch (rootError: Throwable) {
                    return status(rootError, Target.ROOT)
                }
                if (refused) return status and LOST.inv()
            }
            status
        }
    }

    // out[0] = the tree's root document ID. Fails unless the root is a folder that can be read.
    @JvmStatic fun root(tree: String, out: Array<String?>): Int = guarded(tree, Target.ROOT) { c ->
        val id = c.rootId(tree)
        val entry = c.query(tree, id) ?: return@guarded NOT_READY or LOST
        if (!entry.directory) return@guarded NOT_READY or LOST
        out[0] = id
        OK
    }

    // out = {names, IDs, info} as in Packed.
    @JvmStatic fun list(tree: String, dir: String, root: Boolean, out: Array<Any?>): Int =
        guarded(tree, if (root) Target.ROOT else Target.FOLDER) { c ->
            val packed = pack(c.children(tree, dir))
            out[0] = packed.names
            out[1] = packed.ids
            out[2] = packed.info
            OK
        }

    // Creates exactly this name or nothing: a provider that picked another name has its copy deleted, 183.
    // out = {ID, LongArray {directory, size, modified ms}}.
    @JvmStatic fun create(tree: String, parent: String, name: String, directory: Boolean, out: Array<Any?>): Int =
        guarded(tree, Target.FOLDER) { c ->
            val mime = if (directory) Document.MIME_TYPE_DIR else "application/octet-stream"
            val id = c.create(tree, parent, mime, name) ?: return@guarded GEN_FAILURE
            val entry = c.query(tree, id)
            if (entry == null || entry.name != name) {
                try { c.delete(tree, id) } catch (_: Throwable) {}
                return@guarded if (entry == null) GEN_FAILURE else ALREADY_EXISTS
            }
            out[0] = entry.id
            out[1] = longArrayOf(if (entry.directory) 1 else 0, entry.size, entry.modified)
            OK
        }

    // Renames to exactly this name or not at all (183 and the old name restored).
    @JvmStatic fun rename(tree: String, id: String, name: String, out: Array<String?>): Int =
        guarded(tree, Target.DOCUMENT) { c ->
            val before = c.query(tree, id) ?: return@guarded FILE_NOT_FOUND
            val newId = c.rename(tree, id, name) ?: return@guarded GEN_FAILURE
            val entry = c.query(tree, newId)
            if (entry == null || entry.name != name) {
                // The provider picked another name: put the old one back.
                try { c.rename(tree, newId, before.name) } catch (_: Throwable) {}
                return@guarded if (entry == null) GEN_FAILURE else ALREADY_EXISTS
            }
            out[0] = newId
            OK
        }

    @JvmStatic fun move(tree: String, id: String, from: String, to: String, out: Array<String?>): Int =
        guarded(tree, Target.DOCUMENT) { c ->
            out[0] = c.move(tree, id, from, to) ?: return@guarded GEN_FAILURE
            OK
        }

    @JvmStatic fun remove(tree: String, id: String): Int = guarded(tree, Target.DOCUMENT) { c ->
        c.delete(tree, id)
        OK
    }

    // out[0] = a detached file descriptor the caller owns.
    @JvmStatic fun open(tree: String, id: String, write: Boolean, out: IntArray): Int =
        guarded(tree, Target.DOCUMENT) { c ->
            val fd = c.open(tree, id, if (write) "rw" else "r")
            if (fd < 0) return@guarded GEN_FAILURE
            out[0] = fd
            OK
        }

    private class SpaceCache(val tree: String, val at: Long, val available: Long, val capacity: Long)
    @Volatile private var spaceCache: SpaceCache? = null

    // out = {available, capacity} in bytes, kept for five seconds.
    @JvmStatic fun space(tree: String, out: LongArray): Int {
        val now = System.nanoTime()
        spaceCache?.let {
            if (it.tree == tree && now - it.at < 5_000_000_000L) {
                out[0] = it.available
                out[1] = it.capacity
                return OK
            }
        }
        val c = calls ?: return GEN_FAILURE
        val bytes = try { c.space(tree) } catch (_: Throwable) { null } ?: return GEN_FAILURE
        spaceCache = SpaceCache(tree, now, bytes[0], bytes[1])
        out[0] = bytes[0]
        out[1] = bytes[1]
        return OK
    }
}

// The SAF calls ShareDocuments makes, so tests can stand in for the provider. They throw what the provider throws.
internal interface DocumentCalls {
    fun rootId(tree: String): String
    fun query(tree: String, id: String): ShareDocuments.Entry?
    fun children(tree: String, dir: String): List<ShareDocuments.Entry>
    fun create(tree: String, parent: String, mime: String, name: String): String?
    fun rename(tree: String, id: String, name: String): String?
    fun move(tree: String, id: String, from: String, to: String): String?
    fun delete(tree: String, id: String)
    fun open(tree: String, id: String, mode: String): Int
    // {available, capacity}, or null when the provider doesn't say.
    fun space(tree: String): LongArray?
    // Read and write access to the tree are still kept.
    fun granted(tree: String): Boolean
}

private class ResolverCalls(private val resolver: ContentResolver) : DocumentCalls {
    private val columns = arrayOf(Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE,
        Document.COLUMN_SIZE, Document.COLUMN_LAST_MODIFIED)

    private fun treeUri(tree: String) = Uri.parse(tree)
    private fun doc(tree: String, id: String) = DocumentsContract.buildDocumentUriUsingTree(treeUri(tree), id)
    private fun idOf(uri: Uri?) = uri?.let { DocumentsContract.getDocumentId(it) }

    private fun entry(cursor: Cursor) = ShareDocuments.Entry(
        id = cursor.getString(0),
        name = cursor.getString(1) ?: "",
        directory = cursor.getString(2) == Document.MIME_TYPE_DIR,
        size = if (cursor.isNull(3)) 0 else cursor.getLong(3),
        modified = if (cursor.isNull(4)) 0 else cursor.getLong(4))

    override fun rootId(tree: String): String = DocumentsContract.getTreeDocumentId(treeUri(tree))

    override fun granted(tree: String): Boolean = ShareGrants.granted(resolver.persistedUriPermissions.map {
        ShareGrants.Grant(it.uri.toString(), it.isReadPermission, it.isWritePermission)
    }, tree)

    override fun query(tree: String, id: String): ShareDocuments.Entry? =
        resolver.query(doc(tree, id), columns, null, null, null)?.use { if (it.moveToFirst()) entry(it) else null }

    override fun children(tree: String, dir: String): List<ShareDocuments.Entry> {
        val uri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri(tree), dir)
        val cursor = resolver.query(uri, columns, null, null, null) ?: throw IOException("No listing")
        return cursor.use {
            val entries = ArrayList<ShareDocuments.Entry>(it.count.coerceAtLeast(0))
            while (it.moveToNext()) entries.add(entry(it))
            entries
        }
    }

    override fun create(tree: String, parent: String, mime: String, name: String): String? =
        idOf(DocumentsContract.createDocument(resolver, doc(tree, parent), mime, name))

    override fun rename(tree: String, id: String, name: String): String? =
        idOf(DocumentsContract.renameDocument(resolver, doc(tree, id), name))

    override fun move(tree: String, id: String, from: String, to: String): String? =
        idOf(DocumentsContract.moveDocument(resolver, doc(tree, id), doc(tree, from), doc(tree, to)))

    override fun delete(tree: String, id: String) {
        if (!DocumentsContract.deleteDocument(resolver, doc(tree, id))) throw IOException("Not deleted")
    }

    override fun open(tree: String, id: String, mode: String): Int =
        resolver.openFileDescriptor(doc(tree, id), mode)?.detachFd() ?: throw IOException("No descriptor")

    // The provider's root that holds the tree, when its roots can be read; else the shared storage volume for
    // ExternalStorageProvider's primary root.
    override fun space(tree: String): LongArray? {
        val uri = treeUri(tree)
        val authority = uri.authority ?: return null
        val treeId = DocumentsContract.getTreeDocumentId(uri)
        try {
            val wanted = arrayOf(Root.COLUMN_DOCUMENT_ID, Root.COLUMN_AVAILABLE_BYTES,
                if (Build.VERSION.SDK_INT >= 29) Root.COLUMN_CAPACITY_BYTES else Root.COLUMN_AVAILABLE_BYTES)
            resolver.query(DocumentsContract.buildRootsUri(authority), wanted, null, null, null)?.use { c ->
                var best: LongArray? = null
                var bestLength = -1
                while (c.moveToNext()) {
                    val rootDoc = c.getString(0) ?: continue
                    if (!treeId.startsWith(rootDoc) || rootDoc.length <= bestLength || c.isNull(1)) continue
                    val available = c.getLong(1)
                    best = longArrayOf(available, if (c.isNull(2)) available else c.getLong(2))
                    bestLength = rootDoc.length
                }
                if (best != null) return best
            }
        } catch (_: Exception) {
            // Roots usually need MANAGE_DOCUMENTS; fall through.
        }
        if (authority == "com.android.externalstorage.documents" && treeId.startsWith("primary:")) {
            val stat = StatFs(Environment.getExternalStorageDirectory().path)
            return longArrayOf(stat.availableBytes, stat.totalBytes)
        }
        return null
    }
}
