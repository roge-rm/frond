package com.rm.frond

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException

internal object SyncNative {
    init { System.loadLibrary("frondsync") }

    private external fun exchange(root: ByteArray, request: ByteArray): ByteArray

    fun root(context: Context) = File(context.filesDir, "sync")
    fun deviceKey(id: String) = "machine:$id"

    fun call(context: Context, operation: String, vararg args: Pair<String, Any>): JSONObject {
        val request = JSONObject().put("op", operation)
        args.forEach { (key, value) -> request.put(key, value) }
        val response = JSONObject(exchange(root(context).path.toByteArray(), request.toString().toByteArray()).decodeToString())
        if (response.has("error")) throw IOException(response.getString("error"))
        return response
    }
}

internal fun JSONObject.rows(): List<JSONObject> = optJSONArray("rows")?.objects().orEmpty()
internal fun JSONArray.objects() = (0 until length()).map(::getJSONObject)

internal enum class SyncProtocol(val label: String, val startCommand: String) {
    HOT_SYNC("HotSync", "sync-start"),
    ACTIVE_SYNC("ActiveSync", "activesync-start"),
    PSION("Sync", "psion-sync"),
    NEWTON("Sync", "newton-dock-sync"),
    MAGIC_CAP("Sync", "magiccap-sync"),
    PC_LINK("Sync", "phone-sync");

    companion object {
        // HotSync on a Palm OS device over USB, serial or infrared, ActiveSync on Windows Mobile. A Psion syncs its
        // Contacts and Agenda over the PLP link, a Symbian phone over the PC link.
        fun forDevice(device: Device): SyncProtocol? = when {
            serialHotSync(device) || usbHotSync(device) || device.palmOs && device.infrared -> HOT_SYNC
            device.deviceEmulator || (device.rx1950 || device.rx5915 || device.ipaq210 || device.aximX51v) && device.usb -> ACTIVE_SYNC
            device.splitFirmware -> PC_LINK
            device.epoc && device.serialPort -> PSION
            device.newtonDock -> NEWTON
            device.cohort == "magic-cap-rom" -> MAGIC_CAP
            else -> null
        }

        // HotSync over the serial or USB cradle, started with the HotSync button.
        fun cradleHotSync(device: Device): Boolean = device.palmOs && device.hotSyncButton && (device.serialPort || device.usb)

        fun serialHotSync(device: Device): Boolean =
            device.serialPort && (cradleHotSync(device) || device.id == "sony-clie-ux50")

        // The row names stay as they are; the Frond Serial helper isn't something the app can detect.
        fun serialChoiceLabel(device: Device, choice: String, label: String): String = label

        fun usbHotSync(device: Device): Boolean = device.usb && (cradleHotSync(device) || device.nandBoot || device.clieSplit)

        // Whether the device can start a sync from the bar.
        fun startsFromBar(device: Device): Boolean = cradleHotSync(device) || forDevice(device).let { it == ACTIVE_SYNC || it == PSION || it == MAGIC_CAP || it == NEWTON || it == PC_LINK }

        // The kind an assignment records for the device.
        fun deviceKind(protocol: SyncProtocol?): String = when (protocol) {
            HOT_SYNC -> "palm"
            ACTIVE_SYNC -> "winmo"
            PSION -> "psion"
            NEWTON -> "newton"
            MAGIC_CAP -> "magiccap"
            PC_LINK -> "symbian"
            null -> ""
        }
    }
}

// ActiveSync's first-connect question: the core waits at this stage until the app answers.
internal object PartnershipQuestion {
    const val START_ARGUMENT = "ask"
    const val ANSWER_COMMAND = "activesync-answer"

    fun open(syncState: String): Boolean {
        val words = syncState.substringBefore("; profile ").split(' ')
        return words.size >= 3 && words[0] == "syncing" && words[2] == "partnership-question"
    }

    fun answer(setUp: Boolean) = if (setUp) "set-up" else "guest"
}

internal fun Device.supportsNetworkHotSync() = when (id) {
    "pilot-1000", "pilot-5000", "pilot-personal", "pilot-professional" -> false
    else -> SyncProtocol.cradleHotSync(this) &&
        (id == "palm-tx" || modem || irPhone || usbWifi || builtInWifi)
}

internal enum class SyncKind(val wire: String, val label: String) {
    CONTACTS("contacts", "Contacts"),
    CALENDAR("calendar", "Calendar"),
    TASKS("tasks", "Tasks"),
    MEMOS("memos", "Memos")
}
