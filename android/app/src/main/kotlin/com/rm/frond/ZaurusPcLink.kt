package com.rm.frond

import android.net.Uri
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream

// Nokia USB can delete a folder with hidden files the phone left out of the listing.
internal enum class PhoneFileLink(val canDeleteFolders: Boolean) {
    MROUTER(true), NOKIA_USB(false);

    companion object {
        fun forDevice(device: Device): PhoneFileLink? = when {
            device.rita -> MROUTER
            device.nokiaS80 -> NOKIA_USB
            else -> null
        }
    }
}

// These devices open Files directly, without a Sync Manager profile.
internal enum class DirectFileLink(val canReplace: Boolean) {
    CASIO(true), NOKIA_PLP(false);

    fun available(serial: String) = this != NOKIA_PLP || serial == InfraredChoice.OFF

    companion object {
        fun forDevice(device: Device): DirectFileLink? = when {
            device.id == "casio-be300" -> CASIO
            device.linda -> NOKIA_PLP
            else -> null
        }
    }
}

internal class ZaurusPcLink(
    private val host: ModelHost,
    private val link: ControlLink,
    private val pauseAudio: Boolean,
    private val soundEnabled: () -> Boolean,
    private val onClose: () -> Unit,
    private val notify: (String) -> Unit,
    private val profileFiles: File? = null,
    private val directLink: DirectFileLink? = null,
    private val phoneLink: PhoneFileLink? = null,
) {
    data class Entry(val name: String, val directory: Boolean)
    private data class Download(val file: File, val name: String, val picking: Boolean = false)

    var folder by mutableStateOf("")
        private set
    var entries by mutableStateOf<List<Entry>?>(null)
        private set
    var operation by mutableStateOf<String?>(null)
        private set
    var error by mutableStateOf<String?>(null)
        private set
    private var download by mutableStateOf<Download?>(null)
    var uploadClash by mutableStateOf<String?>(null)
        private set
    private var clashAnswer: CompletableDeferred<CardFiles.Clash>? = null
    val saveName get() = download?.takeUnless { it.picking }?.name
    val idle get() = operation == null && download == null && !closing
    private var removable by mutableStateOf(false)
    val phone get() = phoneLink != null
    val direct get() = directLink != null
    val canReplace get() = directLink?.canReplace != false
    private val usesPcFiles get() = direct || phone
    val canChange get() = idle && usesPcFiles && folder.isNotEmpty() && !folder.startsWith("Z:")
    fun canDelete(entry: Entry) = canChange && (!entry.directory || phoneLink?.canDeleteFolders == true)
    val choosingCard get() = removable && folder.isEmpty()
    val canSend get() = idle && entries != null && if (usesPcFiles) canChange else !choosingCard
    val pathLabel: String
        get() = when {
            usesPcFiles -> folder.ifEmpty { "Drives" }
            !removable -> if (folder.isEmpty()) "Internal Disk" else "Internal Disk / $folder"
            choosingCard -> "Storage"
            '/' in folder -> "${cardName(folder.substringBefore('/'))} / ${folder.substringAfter('/')}"
            else -> cardName(folder)
        }
    fun displayName(entry: Entry) = if (choosingCard) cardName(entry.name) else entry.name

    private fun cardName(name: String) = when (name) {
        "Main_Memory" -> "Main Memory"
        "SD_Card" -> "SD card"
        "CF_Card" -> "CF card"
        else -> name
    }

    private var task: Job? = null
    private var attached = false
    private var ownsCable = false
    private var pausedSound: String? = null
    private var saving = false
    var closing by mutableStateOf(false)
        private set

    fun refresh() = openFolder(folder)

    fun openFolder(path: String) = work(if (attached) "Reading folder" else "Connecting") {
        connect()
        list(path)
    }

    fun back() {
        if (folder.isEmpty() || operation != null) close()
        else openFolder(folder.substringBeforeLast('/', ""))
    }

    fun send(uri: Uri) = work("Sending file") {
        if (choosingCard || (usesPcFiles && folder.isEmpty())) return@work
        val name = withContext(Dispatchers.IO) { HostFiles.displayName(host.contentResolver, uri) }
        if (name == null || !validName(name)) throw IOException("This file needs a valid name.")
        withCacheFile { file ->
            withContext(Dispatchers.IO) {
                val input = host.contentResolver.openInputStream(uri) ?: throw IOException("Couldn't open the selected file.")
                input.use { source -> file.outputStream().use { copy(source, it) } }
            }
            connect()
            val sentName = if (usesPcFiles) upload(name, file) ?: return@withCacheFile else {
                zaurusTransfer("send", name, file)
                name
            }
            notify("$sentName sent")
            list(folder)
        }
    }

    fun answerUpload(clash: CardFiles.Clash) {
        clashAnswer?.complete(clash)
    }

    private suspend fun upload(name: String, file: File): String? {
        var target = name
        val taken = entries.orEmpty().map { it.name }.toMutableList()
        while (true) {
            val argument = phoneTransferArgument(target, file)
            val reply = requestPhoneJob("put", argument)
            if (reply.ok) return target
            if (reply.code != "exists") throw IOException(reply.message)
            val answer = CompletableDeferred<CardFiles.Clash>()
            clashAnswer = answer
            uploadClash = target
            val clash = try { answer.await() } finally {
                uploadClash = null
                clashAnswer = null
            }
            when (clash) {
                CardFiles.Clash.REPLACE -> {
                    if (!canReplace) return null
                    phoneJob("put-replace", argument)
                    return target
                }
                CardFiles.Clash.KEEP_BOTH -> {
                    taken.add(target)
                    target = CardFiles.keepBothName(name) { candidate ->
                        taken.any { it.equals(candidate, ignoreCase = true) }
                    }
                }
                CardFiles.Clash.SKIP, CardFiles.Clash.CANCEL -> return null
            }
        }
    }

    fun receive(name: String) = work("Receiving file") {
        val file = cacheFile()
        try {
            connect()
            if (usesPcFiles) phoneJob("get", phoneTransferArgument(name, file))
            else zaurusTransfer("receive", name, file)
            download = Download(file, name)
        } finally {
            // The picker owns the staged file after a successful transfer.
            if (download?.file != file) file.delete()
        }
    }

    fun makeFolder(name: String) = work("Making folder") {
        if (!phone) return@work
        if (!validName(name)) throw IOException("Enter a folder name.")
        connect()
        phoneJob("mkdir", ControlLink.encode("$folder/$name"))
        list(folder)
    }

    fun delete(entry: Entry) {
        if (!canDelete(entry)) return
        work("Deleting") {
            connect()
            val path = "$folder/${entry.name}" + if (entry.directory) "/" else ""
            phoneJob("delete", ControlLink.encode(path))
            list(folder)
        }
    }

    fun startSave(): String? {
        val picked = download?.takeUnless { it.picking } ?: return null
        download = picked.copy(picking = true)
        return picked.name
    }

    fun finishSave(uri: Uri?) {
        val picked = download?.takeIf { it.picking } ?: return
        download = null
        if (uri == null || closing) {
            if (uri != null) host.lifecycleScope.launch(Dispatchers.IO) { ExportDocument(host.contentResolver, uri).discard() }
            picked.file.delete()
            return
        }
        saving = true
        work("Saving file") {
            try {
                withContext(Dispatchers.IO) {
                    val document = ExportDocument(host.contentResolver, uri)
                    document.cleanup { document.copy(picked.file, "Couldn't open the destination file.") }
                }
                notify("${picked.name} received")
            } finally {
                picked.file.delete()
                saving = false
            }
        }
    }

    fun close() {
        if (closing) return
        closing = true
        val running = task
        val waitForSave = saving
        host.lifecycleScope.launch {
            if (waitForSave) running?.join() else {
                running?.cancel()
                if (usesPcFiles) link.cancelFiles()
                running?.join()
            }
            disconnect()
            discardDownload()
            onClose()
        }
    }

    fun dispose() {
        task?.cancel()
        discardDownload()
    }

    private fun discardDownload() {
        download?.file?.delete()
        download = null
    }

    private fun work(label: String, body: suspend () -> Unit) {
        if (!idle) return
        operation = label
        error = null
        task = host.lifecycleScope.launch {
            try {
                body()
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                error = e.message ?: "PC Link failed."
            } finally {
                operation = null
            }
        }
    }

    private suspend fun connect() {
        // Recheck the cable after a guest reset. The reply can race with cancellation.
        try {
            if (!attached && pauseAudio) holdSound()
            if (direct) {
                attached = true
                return
            }
            val reply = if (usesPcFiles) withContext(NonCancellable + Dispatchers.IO) {
                link.request("pc-link-mode", "cable-if-off", timeoutSeconds = 10).also {
                    if (it.ok) {
                        attached = true
                        ownsCable = ownsCable || it.code == "attached"
                    }
                }
            } else withContext(Dispatchers.IO) {
                attached = true
                link.request("zaurus-pc-link-open", timeoutSeconds = 10)
            }
            currentCoroutineContext().ensureActive()
            if (!reply.ok) {
                // A refused connection leaves other uses of the USB port alone.
                if (!usesPcFiles) attached = reply.code == "timeout"
                throw IOException(reply.message)
            }
            removable = reply.message == "removable"
            if (usesPcFiles && reply.message == "waiting") {
                val nokia = phoneLink == PhoneFileLink.NOKIA_USB
                operation = if (nokia) "Waiting for USB" else "Waiting for PC connect mode"
                val deadline = System.nanoTime() + 60_000_000_000L
                while (true) {
                    delay(250)
                    val state = withContext(Dispatchers.IO) { link.request("pc-link-state", timeoutSeconds = 5) }
                    if (!state.ok) throw IOException(state.message)
                    if (state.message == "off") ownsCable = false
                    if (state.message == "connected") break
                    if (System.nanoTime() >= deadline || state.message == "off")
                        throw IOException(if (nokia) "The USB connection timed out." else "Connect the phone in PC connect mode.")
                }
            }
        } catch (e: Exception) {
            disconnect()
            throw e
        }
    }

    // The stock USB link can stall while Android Fast is playing audio.
    private suspend fun holdSound() = withContext(Dispatchers.IO) {
        val sound = link.request("sound-state", timeoutSeconds = 5)
        if (sound.ok && (sound.message == "on" || sound.message == "muted")) {
            pausedSound = sound.message
            val paused = link.request("audio-off", timeoutSeconds = 5)
            if (!paused.ok) throw IOException(paused.message)
        }
    }

    private suspend fun disconnect() {
        val sound = pausedSound
        if (!attached && sound == null) return
        withContext(NonCancellable + Dispatchers.IO) {
            if (direct && attached) link.request("pc-files-close", timeoutSeconds = 10)
            if (ownsCable) link.request("pc-link-mode", "off", timeoutSeconds = 20)
            if (attached && !usesPcFiles) link.request("zaurus-pc-link-close", timeoutSeconds = 10)
            if (sound != null) {
                link.request("audio-on", timeoutSeconds = 5)
                if (sound == "muted" || !soundEnabled()) link.request("sound-mode", "off", timeoutSeconds = 5)
            }
        }
        attached = false
        ownsCable = false
        pausedSound = null
    }

    private suspend fun list(path: String) {
        val listed = if (usesPcFiles) {
            val remote = if (path.endsWith(':')) "$path/" else path
            phoneJob("list", ControlLink.encode(remote)).lineSequence().mapNotNull { line ->
                val fields = line.split('\t')
                if (fields.size != 3 || fields[0] !in listOf("d", "f")) null
                else Entry(ControlLink.decode(fields[2]), fields[0] == "d")
            }.toList()
        } else {
            val result = JSONArray(runJob("list", path))
            List(result.length()) { n ->
                val item = result.getJSONObject(n)
                Entry(item.getString("name"), item.getBoolean("directory"))
            }
        }
        folder = path
        entries = listed.filter {
            validName(it.name) && (directLink != DirectFileLink.NOKIA_PLP || path.isNotEmpty() ||
                it.directory && it.name == "C:")
        }.sortedWith(compareByDescending<Entry> { it.directory }.thenBy(String.CASE_INSENSITIVE_ORDER) { it.name })
    }

    private suspend fun zaurusTransfer(direction: String, name: String, file: File) {
        val remote = if (folder.isEmpty()) name else "$folder/$name"
        val argument = JSONObject().put("remote", remote).put("local", file.absolutePath)
        runJob(direction, argument.toString())
    }

    private fun phoneTransferArgument(name: String, file: File) =
        ControlLink.encode("$folder/$name") + "\n" + ControlLink.encode(file.absolutePath)

    private suspend fun requestPhoneJob(command: String, argument: String): ControlLink.Reply {
        val job = currentCoroutineContext()[Job]
        return withContext(Dispatchers.IO) {
            link.request("pc-files-$command", argument, cancelRequested = { job?.isCancelled == true })
        }
    }

    private suspend fun phoneJob(command: String, argument: String): String {
        val reply = requestPhoneJob(command, argument)
        if (!reply.ok) throw IOException(reply.message)
        return reply.message
    }

    private suspend fun runJob(command: String, argument: String): String {
        var finished = false
        try {
            val started = withContext(Dispatchers.IO) {
                link.request("zaurus-pc-link-$command", argument, timeoutSeconds = 10)
            }
            if (!started.ok) {
                finished = started.code != "timeout"
                throw IOException(started.message)
            }
            if (started.code != "started") throw IOException("Couldn't start the PC Link request.")
            while (true) {
                delay(200)
                val reply = withContext(Dispatchers.IO) {
                    link.request("zaurus-pc-link-result", timeoutSeconds = 10)
                }
                if (reply.ok && reply.code == "busy") continue
                finished = reply.code != "timeout"
                if (!reply.ok) throw IOException(reply.message)
                if (reply.code != "done") throw IOException("Couldn't read the PC Link result.")
                return reply.message
            }
        } finally {
            if (!finished) disconnect()
        }
    }

    private fun cacheFile(): File = File.createTempFile(".pc-link-", ".tmp", profileFiles ?: host.cacheDir)

    private suspend fun withCacheFile(operation: suspend (File) -> Unit) {
        val file = cacheFile()
        try {
            operation(file)
        } finally {
            file.delete()
        }
    }

    private suspend fun copy(source: InputStream, target: OutputStream) {
        val buffer = ByteArray(64 * 1024)
        val context = currentCoroutineContext()
        while (true) {
            context.ensureActive()
            val count = source.read(buffer)
            if (count < 0) return
            target.write(buffer, 0, count)
        }
    }

    private fun validName(name: String) =
        name.isNotBlank() && name != "." && name != ".." && name.none { it == '/' || it == '\\' || it == '\u0000' }
}
