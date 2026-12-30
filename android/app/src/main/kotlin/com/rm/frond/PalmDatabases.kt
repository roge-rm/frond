package com.rm.frond

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.nio.file.Files

// Installs, launches and exports Palm databases in the running core, like the desktop's File menu
// (install, launch-app, delete-db, export and export-db on the control socket). Files pass through private
// copies in the app cache, as the core only takes paths. Every call blocks; run them off the main thread.
class PalmDatabases(private val context: Context, private val link: ControlLink,
                    private val machine: String = "", confirm: (String) -> Boolean = { false }) {
    private val applications = PalmApplications({ cmd, arg -> link.request(cmd, arg) }, confirm)
    private val guarded = machine == "palm-tx" || machine == "palm-iiix"

    fun sleepingList(code: String) = code == "asleep" || (machine == "palm-tx" && applications.sleeping(code))

    fun applications() = if (machine == "palm-tx") applications.list() else RunningSheets.applications(list())

    fun remove(app: Info) {
        if (machine == "palm-tx") applications.remove(requireNotNull(app.token))
        else deleteApplication(app.name)
    }

    // code is the core's reply code, e.g. asleep, when the core refused the command.
    class Failed(message: String, val code: String = "") : Exception(message)

    // A RAM database as the core lists it, from its database header.
    data class Info(val name: String, val type: String, val creator: String, val resource: Boolean,
                    val token: String? = null, val related: List<String> = emptyList()) {
        val application get() = resource && type == "appl"
    }

    private val folder = File(context.cacheDir, "databases")

    private fun run(command: String, argument: String, timeoutSeconds: Long = 120): ControlLink.Reply {
        val reply = link.request(command, argument, timeoutSeconds = timeoutSeconds)
        if (!reply.ok) throw Failed(message(reply), reply.code)
        return reply
    }

    // Installs a picked .prc or .pdb and returns the core's result, e.g. "Application installed.". name is the
    // file's own name for a device that installs onto its SD card, where the name is kept.
    fun install(uri: Uri, name: String? = null, copyOnly: Boolean = false): String =
        install(name, copyOnly) { context.contentResolver.openInputStream(uri) }

    // The same from any stream, like a file in a picked folder.
    fun install(name: String? = null, copyOnly: Boolean = false, open: () -> java.io.InputStream?): String {
        folder.mkdirs()
        if (guarded && !copyOnly && name == null) {
            val stage = File(context.cacheDir, "install-$machine")
            stage.mkdirs()
            val copy = Files.createTempFile(stage.toPath(), "package-", ".pdb").toFile()
            try {
                copyIn(open, copy)
                return applications.install(copy)
            } finally {
                copy.delete()
            }
        }
        val copy = File(folder, name?.let { cardName(it) } ?: "install.pdb")
        try {
            copyIn(open, copy)
            return run(if (copyOnly) "install-copy" else "install", copy.path).message
        } finally {
            copy.delete()
        }
    }

    // Copy the selected files before starting the guest transaction. The list holds NUL-terminated paths.
    fun restore68k(files: List<Pair<String, () -> InputStream?>>): Boolean {
        folder.mkdirs()
        val stage = Files.createTempDirectory(folder.toPath(), "restore-").toFile()
        try {
            val list = File(stage, "restore-list")
            list.outputStream().use { output ->
                for ((index, file) in files.withIndex()) {
                    val (name, open) = file
                    val dir = File(stage, index.toString())
                    if (!dir.mkdir()) throw Failed("Couldn't prepare the restore.")
                    val copy = File(dir, cardName(name))
                    copyIn(open, copy)
                    output.write(copy.path.toByteArray(Charsets.UTF_8))
                    output.write(0)
                }
            }
            return run("restore-databases", list.path, timeoutSeconds = 600).code == "needs-reset"
        } finally {
            stage.deleteRecursively()
        }
    }

    // A picked file's name as the core gets it: no folders or characters FAT refuses, never empty.
    private fun cardName(name: String): String =
        name.substringAfterLast('/').map { if (it < ' ' || it in "\\/:*?\"<>|") '_' else it }.joinToString("").trim().trimEnd('.').ifEmpty { "file" }

    fun launch(name: String) {
        val reply = link.request("launch-app", name, timeoutSeconds = 120)
        if (!reply.ok) throw Failed(if (reply.code == "launch") launchFailed(name) else message(reply))
    }

    // Deletes a RAM database by name. The core refuses a ROM database, the running application and an open one.
    fun delete(name: String) {
        run("delete-db", name)
    }

    // Deletes an application and the RAM databases with its creator, like the Palm launcher's Delete.
    // The application goes first: if the core refuses it (ROM, running, open) nothing is touched.
    // A data database that can't go is reported after the rest were tried.
    fun deleteApplication(name: String) {
        val all = list(wake = true)
        val app = all.firstOrNull { it.name == name && it.application } ?: throw Failed("There is no application named \"$name\".")
        delete(app.name)
        val failed = dataOf(all, app).mapNotNull { data ->
            var reply = link.request("delete-db", data.name, timeoutSeconds = 120)
            // The launcher starts again once the application is gone, so this can come too soon.
            for (attempt in 1..5) {
                if (reply.code != "not-ready") break
                Thread.sleep(2000)
                reply = link.request("delete-db", data.name, timeoutSeconds = 120)
            }
            if (reply.ok) null else "${data.name}: ${message(reply)}"
        }
        if (failed.isNotEmpty()) throw Failed("${app.name} was deleted, but its data was not all: ${failed.joinToString("; ")}")
    }

    // Writes every RAM database, or the one named, as a ZIP to a picked document.
    // The picked document is removed again when the export fails, so no empty file is left.
    fun export(to: Uri, name: String? = null) {
        try {
            withExport(name) { zip ->
                val output = context.contentResolver.openOutputStream(to, "wt") ?: throw Failed("Couldn't write there.")
                output.use { o -> zip.inputStream().use { it.copyTo(o, 1 shl 16) } }
            }
        } catch (e: Exception) {
            try { DocumentsContract.deleteDocument(context.contentResolver, to) } catch (_: Exception) {}
            throw e
        }
    }

    // The RAM databases, from the core's database directory (db-list), sorted by name.
    // A sleeping Palm answers asleep and stays asleep, unless wake: a lookup for a delete you asked for.
    fun list(wake: Boolean = false): List<Info> = parseList(run("db-list", if (wake) "wake" else "").message)

    private fun <T> withExport(name: String?, use: (File) -> T): T {
        folder.mkdirs()
        val zip = File(folder, "export.zip")
        try {
            if (name == null) run("export", zip.path) else run("export-db", zip.path + "\n" + name)
            return use(zip)
        } finally {
            zip.delete()
        }
    }

    // One database as the core exports it: a ZIP holding its .prc or .pdb. The ZIP goes when use returns.
    fun <T> exported(name: String, use: (File) -> T): T = withExport(name, use)

    private fun copyIn(open: () -> java.io.InputStream?, to: File) {
        try {
            val input = open() ?: throw Failed("Couldn't read that file.")
            input.use { i -> to.outputStream().use { i.copyTo(it, 1 shl 16) } }
        } catch (e: IOException) {
            to.delete()
            throw Failed("Couldn't read that file.")
        }
    }

    companion object {
        // Each emulator process has its own staging directory.
        private val started = mutableSetOf<String>()

        @Synchronized fun clearStage(cache: File, machine: String) {
            if (machine != "palm-tx" && machine != "palm-iiix") return
            if (!started.add(machine)) return
            File(cache, "install-$machine").listFiles()?.forEach {
                if (it.name.startsWith("package-") && it.name.endsWith(".pdb") && it.isFile) it.delete()
            }
        }

        // dmHdrAttrResDB: a resource database (.prc).
        private const val RESOURCE = 0x0001

        // db-list's reply: per line, type, creator and attributes in hex, then the name's bytes in hex.
        // Lines that don't parse are left out.
        fun parseList(text: String): List<Info> {
            fun bytes(hex: String) = ByteArray(hex.length / 2) { hex.substring(it * 2, it * 2 + 2).toInt(16).toByte() }
            fun code(hex: String) = String(bytes(hex), Charsets.ISO_8859_1)
            val found = text.lineSequence().mapNotNull { line ->
                val parts = line.split(' ')
                if (parts.size != 4 || parts[0].length != 8 || parts[1].length != 8 || parts[3].isEmpty() ||
                    parts[3].length % 2 != 0) return@mapNotNull null
                try {
                    val attributes = parts[2].toInt(16)
                    Info(String(bytes(parts[3]), Charsets.ISO_8859_1), code(parts[0]), code(parts[1]), attributes and RESOURCE != 0)
                } catch (e: NumberFormatException) {
                    null
                }
            }
            return found.toList().sortedBy { it.name.lowercase() }
        }

        // Palm's Universal Wireless Keyboard driver (the Keyboard application, creator DFKB), which the
        // infrared keyboard needs in the Palm's RAM.
        fun keyboardDriverInstalled(all: List<Info>) = all.any { it.application && it.creator == "DFKB" }

        // The databases that go with an application: the others with its creator.
        fun dataOf(all: List<Info>, app: Info) = all.filter { it.creator == app.creator && it.name != app.name }

        // The core couldn't find or open the application. Built-in ones go by their database name,
        // which often isn't the name in the launcher.
        fun launchFailed(name: String) =
            "Couldn't find an application with the database name \"$name\", or Palm OS is still starting. " +
                "Built-in applications often have other database names: Memos is Memos-PMem."

        // The core's reply as a message. Not ready means the guest is in the middle of something.
        fun message(reply: ControlLink.Reply): String =
            if (reply.code == "not-ready") "Palm OS isn't ready. Go back to the device, let it finish what it's doing, then try again."
            else reply.message
    }
}
