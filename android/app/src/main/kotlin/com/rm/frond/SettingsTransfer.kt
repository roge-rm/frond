package com.rm.frond

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import org.json.JSONObject

// Reads and writes the settings export file (SettingsFile) for the app and for the added machines.
object SettingsTransfer {
    // What importing a file would change; `lines` is what the confirmation shows, `apply` does it.
    // `apply` returns one line per part that failed, empty when all went in.
    class Plan(val lines: List<String>, val changed: Boolean, val apply: () -> List<String>)

    private fun mapText(context: Context, s: Session): String? = Sessions.controllerMap(context, s.id) { null }

    fun entryFor(context: Context, s: Session): JSONObject? {
        val device = s.device ?: return null
        if (s.old) return null
        return SettingsFile.machineEntry(s.name, device.id, s.settings, mapText(context, s))
    }

    fun appText(context: Context): String = SettingsFile.fileText(SettingsFile.appObject(Settings.load(context)), emptyList())

    fun machineText(context: Context, s: Session): String? = entryFor(context, s)?.let { SettingsFile.fileText(null, listOf(it)) }

    fun allText(context: Context): String =
        SettingsFile.fileText(SettingsFile.appObject(Settings.load(context)), Sessions.list(context).mapNotNull { entryFor(context, it) })

    // The file name a machine's settings get in a folder.
    fun fileName(name: String) = name.replace(Regex("[\\\\/:*?\"<>|]"), "_").trim().ifEmpty { "machine" } + " settings.json"

    fun write(context: Context, uri: Uri, text: () -> String) {
        val document = ExportDocument(context.contentResolver, uri)
        document.cleanup {
            val bytes = text().toByteArray(Charsets.UTF_8)
            document.stage(context.cacheDir, "can't write") { it.write(bytes) }
        }
    }

    // Writes the app's file and one per machine into the chosen folder.
    fun writeFolder(context: Context, tree: Uri) {
        val parent = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))
        fun put(name: String, text: String) {
            val uri = DocumentsContract.createDocument(context.contentResolver, parent, "application/json", name)
                ?: throw java.io.IOException("can't write $name")
            write(context, uri) { text }
        }
        put("Frond app settings.json", appText(context))
        for (s in Sessions.list(context)) machineText(context, s)?.let { put(fileName(s.name), it) }
    }

    fun read(context: Context, uri: Uri): String =
        (context.contentResolver.openInputStream(uri) ?: throw java.io.IOException("can't read")).use { it.readBytes(8 shl 20).toString(Charsets.UTF_8) }

    private fun java.io.InputStream.readBytes(limit: Int): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        val buffer = ByteArray(8192)
        while (out.size() < limit) {
            val n = read(buffer)
            if (n < 0) break
            out.write(buffer, 0, n)
        }
        return out.toByteArray()
    }

    private fun machineLines(context: Context, s: Session, entry: JSONObject): Pair<List<String>, (() -> Unit)?> {
        // `s` is the machine's current state; the action writes it again under the metadata lock.
        val device = s.device!!
        SettingsFile.refuse(entry, device)?.let { return listOf("${s.name}: left out. $it") to null }
        val afterSettings = SettingsFile.applyMachine(s.settings, entry, device)
        val beforeMap = mapText(context, s)
        val hasOwn = entry.has("android")
        val afterMap = if (hasOwn) SettingsFile.controllerMapOf(entry, device) else beforeMap
        // The text is compared as it decodes, so a saved default and no map are the same.
        fun norm(text: String?) = ControllerMap.decode(text, device).encode()
        val mapChanged = norm(beforeMap) != norm(afterMap)
        val changes = SettingsFile.machineChanges(s.settings, afterSettings) + if (mapChanged) listOf("Controls: changed") else emptyList()
        val lines = listOf(s.name + if (changes.isEmpty()) ": no changes" else "") + changes.map { "    $it" }
        if (changes.isEmpty()) return lines to null
        return lines to {
            Sessions.updateSettings(context, s.id) { afterSettings }
            if (mapChanged) {
                if (afterMap == null) ControllerMap.reset(context, s.id, device) else Sessions.setControllerMap(context, s.id, afterMap)
            }
        }
    }

    // A file for the whole app: its app settings and the machines it names, matched by name. Returns the error or the plan.
    fun planAll(context: Context, text: String): Pair<String?, Plan?> {
        val parsed = SettingsFile.parse(text)
        parsed.error?.let { return it to null }
        val lines = mutableListOf<String>()
        val actions = mutableListOf<Pair<String, () -> Unit>>()
        if (parsed.app.length() > 0) {
            val current = Settings.load(context)
            val changes = SettingsFile.appChanges(current, parsed.app)
            lines += "App settings" + if (changes.isEmpty()) ": no changes" else ""
            lines += changes.map { "    $it" }
            if (changes.isNotEmpty()) actions += "App settings" to { Settings.save(context, SettingsFile.applyApp(Settings.load(context), parsed.app)) }
        }
        val sessions = Sessions.list(context)
        val used = mutableSetOf<String>()
        for (entry in parsed.machines) {
            val name = entry.optString("name")
            val named = sessions.filter { !it.old && it.device != null && it.name == name }
            if (named.isEmpty()) { lines += "$name: not set up here, left out"; continue }
            if (named.size > 1) { lines += "$name: more than one machine has this name, left out"; continue }
            val s = named.single()
            if (!used.add(s.id)) { lines += "$name: already given settings from this file, left out"; continue }
            val (text2, action) = machineLines(context, s, entry)
            lines += text2
            action?.let { actions += name to it }
        }
        return null to Plan(lines, actions.isNotEmpty()) {
            actions.mapNotNull { (what, action) -> try { action(); null } catch (e: Exception) { "$what: couldn't be saved" } }
        }
    }

    // One machine's settings from a file for the same device.
    fun planMachine(context: Context, s: Session, text: String): Pair<String?, Plan?> {
        val parsed = SettingsFile.parse(text)
        parsed.error?.let { return it to null }
        if (parsed.machines.isEmpty()) return "That file has no machine settings in it." to null
        val entry = parsed.machines.firstOrNull { it.optString("name") == s.name }
            ?: parsed.machines.singleOrNull()
            ?: return "That file has settings for several machines and none named ${s.name}." to null
        val device = s.device ?: return "This machine can't be changed." to null
        SettingsFile.refuse(entry, device)?.let { return it to null }
        val (lines, action) = machineLines(context, s, entry)
        return null to Plan(lines.drop(1), action != null) {
            try { action?.invoke(); emptyList() } catch (e: Exception) { listOf("${s.name}: couldn't be saved") }
        }
    }
}
