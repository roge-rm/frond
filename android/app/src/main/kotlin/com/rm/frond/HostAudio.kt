package com.rm.frond

internal object HostAudio {
    init { System.loadLibrary("frondcard") }

    class Profile(id: String) {
        private val flags = flags(id)
        val speaker = flags and 1 != 0
        val microphone = flags and 2 != 0
        val headphones = flags and 4 != 0
        val refused = flags and 8 != 0
        val lowLatency = flags and 16 != 0
    }

    private external fun flags(device: String): Int
    external fun speakerphone(): Int
    external fun jack(device: String): String
    external fun option(qualified: Boolean): String

    fun captureEvent(current: String, event: String) =
        if (current == "pending" && !event.startsWith("off ")) current else event

    fun mayArm(foreground: Boolean, permitted: Boolean, current: Long, request: Long) =
        foreground && permitted && current == request
}
