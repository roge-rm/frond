package com.rm.frond

data class PhoneRadio(val powered: Boolean, val simInserted: Boolean?, val signal: Int) {
    companion object {
        fun parse(reply: String): PhoneRadio? {
            val parts = reply.split(' ')
            if (parts.size != 3) return null
            val powered = when (parts[0]) { "on" -> true; "off" -> false; else -> return null }
            val sim = when (parts[1]) { "in" -> true; "out" -> false; "-" -> null; else -> return null }
            val signal = parts[2].toIntOrNull()?.takeIf { it in 0..31 } ?: return null
            return PhoneRadio(powered, sim, signal)
        }
    }
}
