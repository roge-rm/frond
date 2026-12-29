package com.rm.frond

internal object HostInput {
    init { System.loadLibrary("frondcard") }

    private external fun flags(id: String): Int
    private external fun buttons(id: String): String?

    class Profile(device: Device) {
        private val flags = flags(device.id)
        val keyboard = flags and 1 != 0
        val serialKeyboard = flags and 2 != 0
        val infraredKeyboard = flags and 4 != 0
        val gamepad = flags and 8 != 0
        val analogue = flags and 16 != 0
        val remote = flags and 32 != 0
        val menuKey = flags and 64 != 0
        val targets = (buttons(device.id)?.split('|') ?: device.buttons).mapNotNull { PalmButton.byId(it) }
    }
}
