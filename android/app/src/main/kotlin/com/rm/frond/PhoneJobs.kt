package com.rm.frond

import android.net.Uri
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

// Install, Back up and Restore on a Sony Ericsson phone over its PC link, through the core's install, phone-backup,
// phone-backups and phone-restore commands. Backups stay in the phone's sync profile. Each runs as a link job with
// Cancel. The phone's installer can ask questions while it runs, which come as job-question events.
class PhoneJobs(
    private val host: ModelHost,
    private val link: ControlLink,
    private val jobs: PsionFiles.Jobs,
) {
    // The installer's question. items to choose one of, or to turn on and off as on has them at the start.
    data class Question(val kind: Kind, val text: String, val items: List<String> = emptyList(), val on: List<Boolean> = emptyList()) {
        enum class Kind { NOTICE, CONFIRM, CHOOSE, OPTIONS }
    }

    var question by mutableStateOf<Question?>(null)
        private set
    // The profile's backups of this phone, newest first, while one is being picked.
    var backups by mutableStateOf<List<String>?>(null)
    // The phone has no sync profile yet.
    var needsProfile by mutableStateOf(false)
    var alert by mutableStateOf<Pair<String, String>?>(null)
    var note by mutableStateOf<String?>(null)
    var machine: String? = null

    @Volatile private var stopped = false

    private class Failed(message: String) : Exception(message)

    private fun run(command: String, argument: String = ""): String {
        val reply = link.request(command, argument, timeoutSeconds = 3600, cancelRequested = { stopped }, fileJob = true)
        if (reply.code == "cancelled") stopped = true
        if (!reply.ok) throw Failed(reply.message)
        return reply.message
    }

    private fun work(label: String, failTitle: String, task: () -> String?) {
        stopped = false
        if (!jobs.beginLinkJob(label) { stopped = true; question = null; link.cancelFiles() }) return
        host.lifecycleScope.launch {
            var message: String? = null
            val error = withContext(Dispatchers.IO) {
                try {
                    val assigned = machine?.let {
                        SyncNative.call(host.applicationContext, "profiles", "device" to SyncNative.deviceKey(it)).optLong("assigned")
                    } ?: 0L
                    if (assigned == 0L) host.runOnUiThread { needsProfile = true } else message = task()
                    null
                } catch (e: Exception) {
                    if (stopped) {
                        message = "Cancelled"
                        null
                    } else e.message ?: "Couldn't read or write the file."
                }
            }
            question = null
            jobs.endLinkJob()
            if (error != null) alert = failTitle to error else note = message
        }
    }

    fun progress(text: String) = jobs.relabelLinkJob(text)

    fun ask(event: String) { question = parse(event) }

    fun answer(text: String) {
        question = null
        host.lifecycleScope.launch(Dispatchers.IO) { link.answerJob(text) }
    }

    fun install(uris: List<Uri>) {
        if (uris.isEmpty()) return
        work("Installing", "Couldn't install") {
            val folder = File(host.cacheDir, "phone-install")
            var last = ""
            try {
                val result = InstallBatch.run(uris, { HostFiles.displayName(host.contentResolver, it) ?: "install.sis" }, { n, all ->
                    if (all > 1) host.runOnUiThread { jobs.relabelLinkJob("Installing $n of $all") }
                }) { uri ->
                    if (stopped) return@run
                    folder.deleteRecursively()
                    folder.mkdirs()
                    val name = HostFiles.displayName(host.contentResolver, uri) ?: "install.sis"
                    val copy = File(folder, name.map { if (it < ' ' || it in "\\/:*?\"<>|") '_' else it }.joinToString(""))
                    try {
                        (host.contentResolver.openInputStream(uri) ?: throw Failed("Couldn't read that file.")).use { i ->
                            copy.outputStream().use { i.copyTo(it, 1 shl 16) }
                        }
                        last = run("install", copy.path)
                    } catch (e: Failed) {
                        throw PalmDatabases.Failed(e.message.orEmpty(), "install")
                    }
                }
                if (stopped) return@work "Cancelled"
                result.summary()?.let { throw Failed(it) }
                if (uris.size == 1) last else "${uris.size} installed"
            } finally {
                folder.deleteRecursively()
            }
        }
    }

    fun backUp() = work("Backing up", "Couldn't back up") { run("phone-backup") }

    fun listBackups() = work("Reading", "Couldn't read the backups") {
        val names = run("phone-backups").lines().filter { it.isNotEmpty() }.map { ControlLink.decode(it) }
        if (names.isEmpty()) throw Failed("This phone's sync profile has no backup.")
        host.runOnUiThread { backups = names }
        null
    }

    fun restore(name: String) = work("Restoring", "Couldn't restore") { run("phone-restore", name) }

    companion object {
        const val YES = "yes "
        const val NO = "no"

        // job-question's text: the kind, then the question and each item in hex, a line each. An option's line starts
        // with 1 or 0.
        fun parse(event: String): Question? {
            val lines = event.split('\n')
            val kind = Question.Kind.entries.firstOrNull { it.name.lowercase() == lines[0] } ?: return null
            if (lines.size < 2) return null
            val items = lines.drop(2)
            val options = kind == Question.Kind.OPTIONS
            return Question(kind, ControlLink.decode(lines[1]), items.map { ControlLink.decode(if (options) it.drop(1) else it) },
                if (options) items.map { it.startsWith("1") } else emptyList())
        }

        fun chosen(on: List<Boolean>) = YES + on.joinToString("") { if (it) "1" else "0" }
    }
}
