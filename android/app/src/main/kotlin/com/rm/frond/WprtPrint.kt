package com.rm.frond

import java.nio.ByteBuffer
import java.nio.ByteOrder

// Pages from the shared decoder in libfrondcard, in twips from the top left of the paper.
internal object WprtPrint {
    init { System.loadLibrary("frondcard") }
    private external fun renderNative(data: ByteArray): ByteArray?

    fun render(data: ByteArray): PrintJob.Pages {
        val bytes = renderNative(data) ?: return PrintJob.Pages(false, PrintJob.NOT_WPRT_TEXT, emptyList())
        val input = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        fun text() = ByteArray(input.int).also { input.get(it) }.toString(Charsets.UTF_8)
        val pages = List(input.int) {
            val width = input.int
            val height = input.int
            val runs = List(input.int) {
                val x = input.int
                val y = input.int
                val lineWidth = input.int
                val size = input.int
                val alignment = input.int
                val colour = input.int
                val flags = input.int
                val clip = if (flags and 16 != 0) PrintJob.Clip(input.int, input.int, input.int, input.int) else null
                PrintJob.Run(text(), text(), x, y, lineWidth, size, alignment, colour, flags, clip)
            }
            PrintJob.PositionedPage(width, height, runs)
        }
        return PrintJob.Pages(true, "", emptyList(), pages)
    }
}
