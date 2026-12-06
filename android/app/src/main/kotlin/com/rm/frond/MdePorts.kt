package com.rm.frond

// The Device Emulator's port settings as choices. The saved strings are the ones the core takes (off, tcp:PORT, local,
// LOCAL:PEER); pty, unix: and bad ports aren't offered here and read as Off, at launch too.
internal object MdePorts {
    sealed interface Serial {
        object Off : Serial
        object ActiveSync : Serial
        data class Wait(val port: Int) : Serial
    }

    sealed interface Radio {
        object Off : Radio
        object Local : Radio
        data class Linked(val local: Int, val peer: Int) : Radio
    }

    fun port(text: String): Int? = text.trim().toIntOrNull()?.takeIf { it in 1..65535 }

    // com1 and sync are the saved COM1 and ActiveSync strings. Only COM1 can be ActiveSync.
    fun parseSerial(value: String): Serial {
        val v = value.trim()
        if (v.startsWith("tcp:")) port(v.substring(4))?.let { return Serial.Wait(it) }
        return Serial.Off
    }

    fun formatSerial(choice: Serial): String = when (choice) {
        is Serial.Wait -> "tcp:${choice.port}"
        else -> "off"
    }

    fun parseCom1(com1: String, sync: String): Serial = if (sync == "serial") Serial.ActiveSync else parseSerial(com1)

    // The COM1 and ActiveSync settings after COM1 is set to a choice: ActiveSync sets sync=serial and com1 off, any
    // other choice takes serial sync back to off and leaves DMA alone.
    fun withCom1(choice: Serial, sync: String): Pair<String, String> =
        if (choice == Serial.ActiveSync) "off" to "serial"
        else formatSerial(choice) to (if (sync == "serial") "off" else sync)

    fun parseRadio(value: String): Radio {
        val v = value.trim()
        if (v == "local") return Radio.Local
        val parts = v.split(':')
        if (parts.size == 2) {
            val local = port(parts[0])
            val peer = port(parts[1])
            if (local != null && peer != null && local != peer) return Radio.Linked(local, peer)
        }
        return Radio.Off
    }

    fun formatRadio(choice: Radio): String = when (choice) {
        Radio.Local -> "local"
        is Radio.Linked -> "${choice.local}:${choice.peer}"
        Radio.Off -> "off"
    }

    fun linkedValid(local: Int?, peer: Int?): Boolean = local != null && peer != null && local != peer
}
