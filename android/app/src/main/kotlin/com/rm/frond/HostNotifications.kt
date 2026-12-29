package com.rm.frond

internal object HostNotifications {
    init { System.loadLibrary("frondcard") }
    private external fun flags(id: String): Int
    fun motor(id: String) = flags(id) and 1 != 0
    fun colours(id: String) = flags(id) shr 1
    external fun active(requested: Boolean, enabled: Boolean, foreground: Boolean): Boolean
    private external fun update(last: Long, newest: Long): Boolean

    class Incoming {
        private var last = -1L
        fun refresh(number: String, rows: List<MessagingCentre.Message>): Boolean {
            val newest = rows.asSequence().filter { it.recipient == number && it.sender != number && it.sender != MessagingCentre.centreNumber }
                .maxOfOrNull { it.id } ?: 0L
            val cue = update(last, newest)
            last = maxOf(last, newest)
            return cue
        }
    }
}
