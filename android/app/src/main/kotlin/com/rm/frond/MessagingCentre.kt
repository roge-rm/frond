package com.rm.frond

import android.content.Context
import android.content.Intent
import org.json.JSONObject
import java.io.File

internal object MessagingNative {
    init { System.loadLibrary("frondcard") }
    @JvmStatic external fun faxPages(folder: String): Array<String>
    @JvmStatic external fun faxPage(folder: String, name: String): ByteArray?
    @JvmStatic external fun query(root: String, op: String, arg: String, text: ByteArray, flags: Int, bytes: ByteArray?): ByteArray?
}

internal object MessagingCentre {
    const val centreNumber = "+15550100000"
    const val maxAttachment = 306_900
    private const val EXTRA_SESSION = "message-session"
    private const val EXTRA_FAXES = "message-faxes"
    data class Recipient(val id: String, val name: String, val number: String, val sms: Boolean, val mms: Boolean)
    data class Message(val id: Long, val sender: String, val recipient: String, val text: String,
                       val kind: Int, val state: Int, val attachment: Boolean, val attachmentExpired: Boolean)

    fun root(context: Context) = File(context.filesDir, "messaging")

    fun launch(context: Context, session: String? = null, faxes: Boolean = false) = context.startActivity(
        Intent(context, MessagingActivity::class.java).putExtra(EXTRA_SESSION, session).putExtra(EXTRA_FAXES, faxes)
    )

    fun selected(intent: Intent) = intent.getStringExtra(EXTRA_SESSION)
    fun showFaxes(intent: Intent) = intent.getBooleanExtra(EXTRA_FAXES, false)

    private fun query(context: Context, op: String, arg: String = "", text: String = "", flags: Int = 0,
                      bytes: ByteArray? = null): ByteArray? =
        MessagingNative.query(root(context).path, op, arg, text.toByteArray(Charsets.UTF_8), flags, bytes)

    private fun document(context: Context, op: String, arg: String = "", text: String = "", flags: Int = 0,
                         bytes: ByteArray? = null): JSONObject =
        query(context, op, arg, text, flags, bytes)?.let { runCatching { JSONObject(it.toString(Charsets.UTF_8)) }.getOrNull() }
            ?: JSONObject()

    fun recipients(context: Context, running: String? = null): List<Recipient> = Sessions.list(context).mapNotNull { session ->
        // The transport advertises these separately. Sprint currently offers data only.
        val device = session.device ?: return@mapNotNull null
        val mde = device.deviceEmulator
        if (!device.treo650 && !device.nokiaGeos && !device.symbianMessaging && !mde) return@mapNotNull null
        val settings = session.settings.deviceEmulatorSettings
        val image = if (mde) DeviceEmulator.lookup(settings.image)
            ?: session.file.takeIf { session.saved }?.let(Sessions::deviceEmulatorImage) else null
        val sms = if (mde) session.id == running || settings.radioEnabled(image?.cellular == true)
            else device.nokiaGeos || device.symbianMessaging || session.id == running || TreoFirmware.forSession(context, session) == TreoFirmware.gsm
        val mms = !device.nokiaGeos && !mde && sms
        val number = document(context, "register", session.id,
            flags = (if (sms) 1 else 0) or (if (mms) 2 else 0)).optString("number")
        if (number.isEmpty() || (!sms && !mms && messages(context, number).isEmpty())) return@mapNotNull null
        Recipient(session.id, session.name, number, sms, mms)
    }.sortedBy { it.name.lowercase() }

    fun faxes(context: Context): List<MessagingFaxes.Page> =
        Sessions.list(context).flatMap(MessagingFaxes::pages).sortedByDescending { it.modified }

    fun faxPage(context: Context, machineId: String, name: String): ByteArray? =
        Sessions.read(context, machineId)?.let { MessagingFaxes.read(it, name) }

    fun messages(context: Context, number: String): List<Message> {
        val rows = document(context, "messages", number).optJSONArray("messages") ?: return emptyList()
        return List(rows.length()) { row ->
            val value = rows.getJSONObject(row)
            Message(value.getLong("id"), value.getString("sender"), value.getString("recipient"), value.getString("text"),
                value.getInt("kind"), value.getInt("state"), value.getBoolean("attachment"), value.getBoolean("attachmentExpired"))
        }
    }
    fun attachment(context: Context, id: Long): ByteArray? =
        query(context, "attachment", id.toString())?.takeIf { it.isNotEmpty() }

    fun send(context: Context, recipient: String, text: String, bytes: ByteArray?): Boolean =
        document(context, "send", recipient, text, bytes = bytes).optBoolean("ok")

    fun discard(context: Context, id: Long) = document(context, "discard", id.toString()).optBoolean("ok")
    fun retry(context: Context, id: Long) = document(context, "retry", id.toString()).optBoolean("ok")

    fun status(value: Int) = when (value) {
        0 -> "Queued"
        1 -> "Delivered"
        2 -> "Failed"
        3 -> "Discarded"
        4 -> "Expired"
        else -> ""
    }
}
