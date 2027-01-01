package com.rm.frond

import java.nio.ByteBuffer
import java.nio.ByteOrder

internal object Printing {
    init { System.loadLibrary("frondcard") }

    enum class Source { Usb, Infrared, ViaPc, Serial }
    enum class Outcome { Received, Raw, Pdf, Printed, Discarded }
    data class Event(val version: Int, val bytes: Long, val outcome: Outcome)

    private external fun select(id: Int, usb: Boolean, infrared: Boolean, pc: Boolean, serial: Boolean,
                                usbOn: Boolean, infraredOn: Boolean): String?
    fun command(device: Device, source: Source, usbOn: Boolean = true, infraredOn: Boolean = true) =
        select(source.ordinal, device.usbPrinter, device.infraredPrinter, device.epoc && device.serialPort,
            device.serialPrinter, usbOn, infraredOn)

    external fun ready(attached: Boolean, bytes: Long, idle: Long): Boolean
    private external fun text(data: ByteArray, size: Int): ByteArray?

    fun preview(data: ByteArray, size: Int): PrintJob.Pages {
        val raw = text(data, size) ?: return PrintJob.Pages(false, PrintJob.NOT_TEXT, emptyList())
        val input = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
        val pages = List(input.int) {
            List(input.int) { ByteArray(input.int).also { input.get(it) }.toString(Charsets.UTF_8) }
        }
        return PrintJob.Pages(true, "", pages)
    }

    private external fun update(previous: LongArray, action: Int, total: Long, snapshot: Long): LongArray?

    // The store holds its spool lock across the file change and the matching update.
    class Ledger {
        private var words = longArrayOf(0, 0)
        val version get() = words[0].toInt()
        fun received(size: Long) {
            words = checkNotNull(update(words, Outcome.Received.ordinal, size, 0))
        }
        fun finish(outcome: Outcome, snapshot: Int = version): Boolean {
            words = update(words, outcome.ordinal, 0, snapshot.toLong()) ?: return false
            return true
        }
        fun history() = (2 until words.size step 3).map {
            Event(words[it].toInt(), words[it + 1], Outcome.entries[words[it + 2].toInt()])
        }
    }
}
