package com.rm.frond

import android.content.ContentResolver
import android.net.Uri

// Back up… and Restore… on a Palm's Internal storage: every RAM database as its .prc or .pdb in a new
// folder of a picked folder, with a list beside them (the desktop's format: the file, type, creator and
// name, tab separated, after a first line that names it). Restore installs the folder's databases.
object PalmBackup {
    const val LIST = "frond-palm-backup.txt"

    // Only the databases that were exported, each with the file it was written as.
    fun list(written: List<Pair<PalmDatabases.Info, String>>): String =
        "Frond Palm backup\n" + written.joinToString("") { (d, file) -> "$file\t${d.type}\t${d.creator}\t${d.name}\n" }

    // A file name not in `taken` (compared ignoring case), with " (2)" and so on before the extension.
    fun uniqueFile(name: String, taken: MutableSet<String>): String {
        var out = name
        val dot = name.lastIndexOf('.')
        var n = 2
        while (out.lowercase() in taken) {
            out = if (dot > 0) "${name.substring(0, dot)} ($n)${name.substring(dot)}" else "$name ($n)"
            n++
        }
        taken += out.lowercase()
        return out
    }

    // The database name in a PRC or PDB header: the first 32 bytes, up to the first zero.
    fun headerName(head: ByteArray): String {
        val n = head.take(32).indexOf(0.toByte()).let { if (it < 0) minOf(32, head.size) else it }
        return String(head, 0, n, Charsets.ISO_8859_1)
    }

    // The folder a backup goes into: the machine's name and the time.
    fun folderName(machine: String, stamp: String) =
        "${machine.replace(Regex("[\\\\/:*?\"<>|]"), "_").trim().ifEmpty { "Palm" }} backup $stamp"

    // The files Restore takes: .prc, .pdb and .pqa.
    fun files(names: List<String>): List<String> =
        names.filter { n -> n.lowercase().let { it.endsWith(".prc") || it.endsWith(".pdb") || it.endsWith(".pqa") } }
            .sortedBy { it.lowercase() }

    // The backup's files that hold a database that is on the machine already, by the name in the file's header.
    class Plan(val fresh: List<String>, val present: List<String>)

    fun plan(files: List<String>, nameOf: (String) -> String, onMachine: List<PalmDatabases.Info>): Plan {
        val have = onMachine.map { it.name }.toSet()
        val (present, fresh) = files.partition { nameOf(it) in have }
        return Plan(fresh, present)
    }

    // The databases in a picked folder (not its subfolders).
    fun read(resolver: ContentResolver, tree: Uri): Map<String, () -> java.io.InputStream?> {
        val root = FolderCard.Document.root(resolver, tree)
        val here = root.children().filter { !it.isDirectory }
        val names = files(here.map { it.name })
        return here.filter { it.name in names }.associate { it.name to { it.open() as java.io.InputStream? } }
    }

    // The header name of each file read from the picked folder.
    fun namesOf(found: Map<String, () -> java.io.InputStream?>): (String) -> String = { file ->
        try {
            found[file]?.invoke()?.use { input ->
                val head = ByteArray(32)
                var got = 0
                while (got < 32) { val n = input.read(head, got, 32 - got); if (n <= 0) break; got += n }
                headerName(head.copyOf(got))
            } ?: ""
        } catch (e: java.io.IOException) {
            ""
        }
    }
}
