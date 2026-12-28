package com.rm.frond

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File

// The kept access to a Device Emulator share's folder tree. Frond takes no other persistable grants, so every
// grant that no machine's settings name is released (Android keeps 128, or 512 on newer versions).
object ShareGrants {
    const val APP_FOLDER_WARNING = "Windows Mobile can only see folders here. Choose the folder again."
    const val UNAVAILABLE = "Choose the folder again"
    const val LAUNCH_WARNING = "Folder share isn't available any more. Choose the folder again in the machine's settings. Starting without it."

    fun isTree(folder: String) = folder.trim().startsWith("content://")

    data class Grant(val uri: String, val read: Boolean, val write: Boolean)

    // The tree has both permissions kept.
    fun granted(held: List<Grant>, tree: String) = held.any { it.uri == tree.trim() && it.read && it.write }

    // The held grants no machine uses.
    fun releasable(held: List<Grant>, used: Collection<String>): List<String> {
        val keep = used.map { it.trim() }.toSet()
        return held.map { it.uri }.filter { it !in keep }
    }

    // Where Choose folder starts for an old path on shared storage, or null.
    fun initialUri(path: String): String? {
        val root = "/storage/emulated/0"
        val clean = path.trim().trimEnd('/')
        if (clean != root && !clean.startsWith("$root/")) return null
        return "content://com.android.externalstorage.documents/document/primary%3A" +
            Uri.encode(clean.removePrefix(root).trimStart('/'), "/")
    }

    private fun held(context: Context) = context.contentResolver.persistedUriPermissions.map {
        Grant(it.uri.toString(), it.isReadPermission, it.isWritePermission)
    }

    // Whether files at a path can be used without a picked folder. On shared storage and memory cards (under
    // /storage or /sdcard) Android hides other apps' files, so only the app's own folders there count.
    fun pathUsable(path: String, appFolders: List<File>): Boolean {
        val clean = path.trim()
        if (clean.isEmpty()) return true
        val file = File(clean).normalize()
        if (listOf("/storage", "/sdcard", "/mnt/sdcard").none { file.startsWith(it) }) return true
        return appFolders.any { file.startsWith(it.normalize()) }
    }

    private fun appFolders(context: Context) =
        (context.getExternalFilesDirs(null).mapNotNull { it?.parentFile } + context.externalMediaDirs.filterNotNull() +
            context.filesDir).flatMap { listOf(it, it.canonicalFile) }

    // No folder is fine. A path has to be one the app can use, and a tree needs both permissions kept and a
    // root that answers.
    fun available(context: Context, folder: String): Boolean {
        if (!isTree(folder)) {
            val own = appFolders(context)
            // /sdcard is a link into /storage.
            return pathUsable(folder, own) || pathUsable(File(folder.trim()).canonicalPath, own)
        }
        if (!granted(held(context), folder)) return false
        ShareDocuments.resolver = context.applicationContext.contentResolver
        return ShareDocuments.root(folder.trim(), arrayOfNulls(1)) == ShareDocuments.OK
    }

    // Keeps read and write on a picked tree. False when Android refuses.
    fun take(context: Context, tree: Uri): Boolean = try {
        context.contentResolver.takePersistableUriPermission(tree,
            android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION or android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
        true
    } catch (_: SecurityException) {
        false
    }

    fun label(context: Context, tree: Uri): String = try {
        val doc = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))
        context.contentResolver.query(doc, arrayOf(DocumentsContract.Document.COLUMN_DISPLAY_NAME), null, null, null)
            ?.use { if (it.moveToFirst()) it.getString(0) else null }
    } catch (_: Exception) {
        null
    } ?: tree.lastPathSegment?.substringAfterLast(':')?.substringAfterLast('/').orEmpty()

    // Releases the grants that no machine uses.
    fun prune(context: Context) {
        val used = Sessions.list(context).map { it.settings.deviceEmulatorSettings.folder }.filter(::isTree)
        for (uri in releasable(held(context), used)) {
            try {
                context.contentResolver.releasePersistableUriPermission(Uri.parse(uri),
                    android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION or android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            } catch (_: Exception) {
            }
        }
    }
}
