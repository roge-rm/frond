package com.rm.frond

import android.content.ContentResolver
import android.net.Uri

// Back up… and Restore… on a Palm's Internal storage: every RAM database as its .prc or .pdb in a new
// folder of a picked folder, with a list beside them (the desktop's format: the file, type, creator and
// name, tab separated, after a first line that names it). Restore installs the folder's databases.
object PalmBackup {
    const val LIST = "frond-palm-backup.txt"

    fun list(all: List<PalmDatabases.Info>): String =
        "Frond Palm backup\n" + all.joinToString("") { "${InternalFiles.fileName(it)}\t${it.type}\t${it.creator}\t${it.name}\n" }

    // The folder a backup goes into: the machine's name and the time.
    fun folderName(machine: String, stamp: String) =
        "${machine.replace(Regex("[\\\\/:*?\"<>|]"), "_").trim().ifEmpty { "Palm" }} backup $stamp"

    // The files Restore takes: .prc, .pdb and .pqa.
    fun files(names: List<String>): List<String> =
        names.filter { n -> n.lowercase().let { it.endsWith(".prc") || it.endsWith(".pdb") || it.endsWith(".pqa") } }
            .sortedBy { it.lowercase() }

    // The backup's files that are on the machine already, by the file name they export as, and the rest.
    class Plan(val fresh: List<String>, val present: List<String>)

    fun plan(files: List<String>, onMachine: List<PalmDatabases.Info>): Plan {
        val have = onMachine.map { InternalFiles.fileName(it).lowercase() }.toSet()
        val (present, fresh) = files.partition { it.lowercase() in have }
        return Plan(fresh, present)
    }

    // The databases in a picked folder (not its subfolders).
    fun read(resolver: ContentResolver, tree: Uri): Map<String, () -> java.io.InputStream?> {
        val root = FolderCard.Document.root(resolver, tree)
        val here = root.children().filter { !it.isDirectory }
        val names = files(here.map { it.name })
        return here.filter { it.name in names }.associate { it.name to { it.open() as java.io.InputStream? } }
    }
}
