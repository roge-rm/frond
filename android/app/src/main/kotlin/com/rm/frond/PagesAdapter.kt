package com.rm.frond

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.Typeface
import android.os.Bundle
import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.print.PageRange
import android.print.PrintAttributes
import android.print.PrintDocumentAdapter
import android.print.PrintDocumentInfo
import android.print.pdf.PrintedPdfDocument
import java.io.FileOutputStream

// Draws PrintJob pages for PrintManager. Generic text fits 80 columns by 66 lines in the printable area.
class PagesAdapter(private val context: Context, private val name: String, private val pages: PrintJob.Pages,
    // Called when the print dialog is done, with whether the pages were written out.
    private val finished: (Boolean) -> Unit = { }) : PrintDocumentAdapter() {
    private var wrote = false

    override fun onFinish() = finished(wrote)

    companion object {
        fun paper(pages: PrintJob.Pages): PrintAttributes {
            val size = pages.positioned.firstOrNull()?.let {
                PrintAttributes.MediaSize("FROND_WPRT", "Printer via PC",
                    (it.width * 1000 / 1440).coerceAtLeast(1), (it.height * 1000 / 1440).coerceAtLeast(1))
            } ?: PrintAttributes.MediaSize.NA_LETTER
            return PrintAttributes.Builder().setMediaSize(size).build()
        }
    }

    private var attributes: PrintAttributes? = null
    private val count get() = (if (pages.positioned.isEmpty()) pages.pages.size else pages.positioned.size).coerceAtLeast(1)

    override fun onLayout(old: PrintAttributes?, new: PrintAttributes, cancel: CancellationSignal, callback: LayoutResultCallback, extras: Bundle?) {
        if (cancel.isCanceled) { callback.onLayoutCancelled(); return }
        attributes = new
        callback.onLayoutFinished(
            PrintDocumentInfo.Builder(name).setContentType(PrintDocumentInfo.CONTENT_TYPE_DOCUMENT).setPageCount(count).build(),
            old != new,
        )
    }

    override fun onWrite(ranges: Array<out PageRange>, destination: ParcelFileDescriptor, cancel: CancellationSignal, callback: WriteResultCallback) {
        val attrs = attributes
        if (attrs == null) { callback.onWriteFailed("No page size."); return }
        val document = PrintedPdfDocument(context, attrs)
        try {
            val paint = Paint().apply { typeface = Typeface.MONOSPACE; textSize = 100f; isAntiAlias = true }
            val advance = paint.measureText("0") / 100f
            val spacing = paint.fontSpacing / 100f
            val ascent = -paint.ascent() / 100f
            var written = 0
            for (index in 0 until count) {
                if (cancel.isCanceled) { callback.onWriteCancelled(); return }
                if (ranges.none { index >= it.start && index <= it.end }) continue
                val page = document.startPage(written++)
                val area = page.info.contentRect
                val positioned = pages.positioned.getOrNull(index)
                if (positioned != null) {
                    drawPositioned(page.canvas, area, positioned)
                } else {
                    val size = PrintJob.fontSize(area.width().toFloat(), area.height().toFloat(), advance, spacing)
                    paint.textSize = size
                    var y = area.top + ascent * size
                    for (line in pages.pages.getOrElse(index) { emptyList() }) {
                        page.canvas.drawText(line, area.left.toFloat(), y, paint)
                        y += spacing * size
                    }
                }
                document.finishPage(page)
            }
            FileOutputStream(destination.fileDescriptor).use { document.writeTo(it) }
            wrote = true
            callback.onWriteFinished(ranges.toList().toTypedArray())
        } catch (e: Exception) {
            callback.onWriteFailed(e.message)
        } finally {
            document.close()
        }
    }

    private fun drawPositioned(canvas: Canvas, area: Rect, page: PrintJob.PositionedPage) {
        val scale = minOf(area.width().toFloat() / page.width, area.height().toFloat() / page.height)
        val x = area.left + (area.width() - page.width * scale) / 2
        val y = area.top + (area.height() - page.height * scale) / 2
        val saved = canvas.save()
        canvas.clipRect(area)
        canvas.translate(x, y)
        canvas.scale(scale, scale)
        val paint = Paint(Paint.ANTI_ALIAS_FLAG)
        for (run in page.runs) {
            val family = when (run.font) {
                "Times New Roman" -> "serif"
                "Courier New" -> "monospace"
                else -> "sans-serif"
            }
            paint.typeface = Typeface.create(family, run.flags and 3)
            paint.textSize = run.fontSize.toFloat()
            paint.color = run.rgb or 0xff000000.toInt()
            paint.isUnderlineText = run.flags and 4 != 0
            paint.isStrikeThruText = run.flags and 8 != 0
            val advance = paint.measureText(run.text)
            val left = run.x + when (run.alignment) {
                1 -> (run.width - advance) / 2
                2 -> run.width - advance
                else -> 0f
            }
            val runSaved = canvas.save()
            run.clip?.let { canvas.clipRect(it.left.toFloat(), it.top.toFloat(), it.right.toFloat(), it.bottom.toFloat()) }
            canvas.drawText(run.text, left, run.y.toFloat(), paint)
            canvas.restoreToCount(runSaved)
        }
        canvas.restoreToCount(saved)
    }
}
