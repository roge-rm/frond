package com.rm.frond

import java.io.File

// Tokens belong to one listing. Keep them with the row until the person confirms.
internal class PalmApplications(
    private val request: (String, String) -> ControlLink.Reply,
    private val confirm: (String) -> Boolean,
) {
    // The T|X reports both sleep and an occupied guest call as busy.
    fun sleeping(code: String): Boolean {
        if (code != "busy") return false
        val state = request("power-state", "")
        return state.ok && state.message.substringBefore(' ') == "asleep"
    }

    fun list(): List<PalmDatabases.Info> {
        val reply = request("applications-list", "")
        if (!reply.ok) throw PalmDatabases.Failed(reply.message, reply.code)
        fun decode(hex: String): String {
            require(hex.isNotEmpty() && hex.length % 2 == 0)
            return String(ByteArray(hex.length / 2) { hex.substring(it * 2, it * 2 + 2).toInt(16).toByte() }, Charsets.ISO_8859_1)
        }
        return reply.message.lineSequence().filter { it.isNotEmpty() }.mapNotNull { line ->
            val fields = line.split(' ')
            require(fields.size >= 3 && fields[0].isNotEmpty())
            if ('R' !in fields[1]) null else
                PalmDatabases.Info(decode(fields[2]), "appl", "", true, fields[0], fields.drop(3).map(::decode))
        }.sortedBy { it.name.lowercase() }.toList()
    }

    fun remove(token: String) {
        val reply = request("applications-remove", "$token confirmed")
        if (!reply.ok) throw PalmDatabases.Failed(reply.message, reply.code)
    }

    fun install(copy: File): String {
        val reply = request("applications-install", "- ${copy.path}")
        if (reply.ok) return reply.message
        if (reply.code != "alreadyExists") throw PalmDatabases.Failed(reply.message, reply.code)
        // The core matches the installed database against these exact header bytes.
        val bytes = ByteArray(32)
        copy.inputStream().use { java.io.DataInputStream(it).readFully(bytes) }
        val end = bytes.indexOf(0)
        require(end > 0 && reply.message.isNotBlank() && reply.message.none { it.isWhitespace() })
        val name = String(bytes, 0, end, Charsets.ISO_8859_1)
        if (!confirm(name)) throw PalmDatabases.Failed("Cancelled.")
        val replaced = request("applications-install", "${reply.message} ${copy.path}")
        if (replaced.ok) return replaced.message
        // A new attempt must start without a token and ask again.
        if (replaced.code in setOf("changed", "notFound", "alreadyExists")) {
            request("applications-list", "")
            throw PalmDatabases.Failed("The application changed. Choose the file again.")
        }
        throw PalmDatabases.Failed(replaced.message, replaced.code)
    }
}
