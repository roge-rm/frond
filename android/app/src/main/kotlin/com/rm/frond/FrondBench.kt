package com.rm.frond

import android.content.Context
import android.net.Uri
import java.io.InputStream

/** FrondBench, the benchmark app, bundled as an asset from the committed tools/frondbench/FrondBench.prc. */
object FrondBench {
    const val ASSET = "frondbench/FrondBench.prc"
    const val FILE_NAME = "FrondBench.prc"

    fun open(context: Context): InputStream = context.assets.open(ASSET)

    /** Writes the PRC to a file the user picked. Returns an error message or null. */
    fun save(context: Context, to: Uri): String? {
        val document = ExportDocument(context.contentResolver, to)
        return document.guard {
            try {
                document.write(context.cacheDir) { o -> open(context).use { it.copyTo(o) } }
                null
            } catch (_: java.io.IOException) {
                "Couldn't save the file."
            } catch (_: SecurityException) {
                "Couldn't save the file."
            }
        }
    }
}
