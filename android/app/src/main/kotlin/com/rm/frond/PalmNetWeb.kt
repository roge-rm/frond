package com.rm.frond

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URI

internal object PalmNetWeb {
    private const val MAX_DOWNLOAD = 1024 * 1024
    private const val MAX_REDIRECTS = 5

    fun fetch(message: String, cache: File, link: ControlLink) {
        val fields = message.split('\n', limit = 5)
        val id = fields.firstOrNull()?.toULongOrNull() ?: return
        if (fields.size != 5) return
        var page: File? = null
        try {
            page = File.createTempFile("palm-net-", ".page", cache)
            val method = fields[2]
            val image = method == "IMAGE"
            val form = when (method) {
                "POST" -> decodeForm(fields[3])
                "GET", "IMAGE" -> if (fields[3].isEmpty()) null else throw IOException()
                else -> throw IOException()
            }
            val (kind, url) = download(URI(fields[4]), form, page, image)
            link.request("palm-net-response", "$id\n$kind\n$url\n${page.absolutePath}", 5)
        } catch (_: IOException) {
            link.request("palm-net-response", "$id\nerror", 5)
        } catch (_: IllegalArgumentException) {
            link.request("palm-net-response", "$id\nerror", 5)
        } catch (_: java.net.URISyntaxException) {
            link.request("palm-net-response", "$id\nerror", 5)
        } finally {
            page?.delete()
        }
    }

    private fun decodeForm(hex: String): ByteArray {
        require(hex.length % 2 == 0 && hex.length <= 2 * 64 * 1024)
        return ByteArray(hex.length / 2) { at ->
            val high = hex[at * 2].digitToInt(16)
            val low = hex[at * 2 + 1].digitToInt(16)
            ((high shl 4) or low).toByte()
        }
    }

    private fun download(start: URI, body: ByteArray?, page: File, image: Boolean): Pair<String, String> {
        var url = start
        var form = body
        repeat(MAX_REDIRECTS + 1) { hop ->
            val scheme = url.scheme
            require((scheme == "http" || scheme == "https") && url.host != null && url.userInfo == null)
            val connection = (url.toURL().openConnection() as HttpURLConnection).apply {
                connectTimeout = if (image) 1500 else 8000
                readTimeout = if (image) 1500 else 8000
                instanceFollowRedirects = false
                useCaches = false
            }
            try {
                form?.let { data ->
                    connection.requestMethod = "POST"
                    connection.doOutput = true
                    connection.setFixedLengthStreamingMode(data.size)
                    connection.setRequestProperty("Content-Type", "application/x-www-form-urlencoded")
                    connection.outputStream.use { it.write(data) }
                }
                val status = connection.responseCode
                if (status in listOf(301, 302, 303, 307, 308)) {
                    if (hop == MAX_REDIRECTS) throw IOException()
                    val next = url.resolve(connection.getHeaderField("Location") ?: throw IOException())
                    if (scheme == "https" && next.scheme != "https") throw IOException()
                    if (image && (next.scheme != scheme || next.authority != url.authority)) throw IOException()
                    url = next
                    if (status == 301 || status == 302 || status == 303) form = null
                    return@repeat
                }
                if (status !in 200..299) throw IOException()
                val kind = if (image) "image" else when (connection.contentType?.substringBefore(';')?.trim()?.lowercase()) {
                    "application/cml" -> "cml"
                    "text/plain" -> "text"
                    "text/html", "application/xhtml+xml", null -> "html"
                    else -> throw IOException()
                }
                val maxSize = if (image) 256 * 1024 else MAX_DOWNLOAD
                connection.inputStream.use { input ->
                    page.outputStream().use { output ->
                        val buffer = ByteArray(8192)
                        var size = 0
                        while (true) {
                            val count = input.read(buffer)
                            if (count < 0) break
                            size += count
                            if (size > maxSize) throw IOException()
                            output.write(buffer, 0, count)
                        }
                    }
                }
                if (image) writePixels(page)
                return kind to url.toASCIIString()
            } finally {
                connection.disconnect()
            }
        }
        throw IOException()
    }

    private fun writePixels(page: File) {
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(page.absolutePath, bounds)
        val width = bounds.outWidth
        val height = bounds.outHeight
        if (width <= 0 || height <= 0 || width.toLong() * height > 8 * 1024 * 1024) throw IOException()
        val ratio = minOf(1f, 152f / width, 120f / height)
        val scaledWidth = (width * ratio).toInt().coerceAtLeast(1)
        val scaledHeight = (height * ratio).toInt().coerceAtLeast(1)
        val options = BitmapFactory.Options().apply {
            inPreferredConfig = Bitmap.Config.ARGB_8888
            inSampleSize = 1
            while (width / (inSampleSize * 2) >= scaledWidth &&
                height / (inSampleSize * 2) >= scaledHeight) {
                inSampleSize *= 2
            }
        }
        val decoded = BitmapFactory.decodeFile(page.absolutePath, options) ?: throw IOException()
        val bitmap = Bitmap.createScaledBitmap(decoded, scaledWidth, scaledHeight, true)
        val pixels = IntArray(scaledWidth * scaledHeight)
        bitmap.getPixels(pixels, 0, scaledWidth, 0, 0, scaledWidth, scaledHeight)
        val encoded = ByteArray(4 + pixels.size * 4)
        encoded[1] = scaledWidth.toByte()
        encoded[3] = scaledHeight.toByte()
        pixels.forEachIndexed { index, pixel ->
            val at = 4 + index * 4
            encoded[at] = (pixel ushr 16).toByte()
            encoded[at + 1] = (pixel ushr 8).toByte()
            encoded[at + 2] = pixel.toByte()
            encoded[at + 3] = (pixel ushr 24).toByte()
        }
        if (decoded != bitmap) decoded.recycle()
        bitmap.recycle()
        page.writeBytes(encoded)
    }

}
