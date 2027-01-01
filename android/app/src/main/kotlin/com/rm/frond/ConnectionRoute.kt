package com.rm.frond

internal object ConnectionRoute {
    init { System.loadLibrary("frondcard") }

    @JvmStatic private external fun command(device: String, port: String, scheme: String, occupied: Boolean): String?
    @JvmStatic external fun claim(key: String): Long
    @JvmStatic external fun current(key: String, generation: Long): Boolean
    @JvmStatic external fun release(key: String, generation: Long)

    fun mode(device: Device, port: String, choice: String, occupied: Boolean = false) =
        command(device.id, port, choice.substringBefore(':'), occupied)

    // The native route already checked the service against this port.
    fun service(port: String, choice: String): String? = when {
        choice == "off" || choice == "localtalk" -> null
        port == Device.INFRARED && InfraredChoice.direct(choice) != null -> InfraredChoice.direct(choice)
        ':' in choice || choice == "pty" -> null
        else -> choice
    }
}
