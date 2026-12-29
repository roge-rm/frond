package com.rm.frond

import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS

// Host sources for the SDL core. The core scales, crops and converts.
object CameraFrames {
    enum class Choice(val label: String) { PATTERN("Test pattern"), PICTURE("Picture"), PHONE("Back camera"), FRONT("Front camera") }

    // The choices in the camera dialog, with the picker's ellipsis.
    val choices = Choice.entries
    fun choiceLabel(choice: Choice) = if (choice == Choice.PICTURE) "Picture…" else choice.label

    // What the row says: the choice, or why the core went back to the pattern.
    fun rowText(choice: Choice, coreState: String) = when {
        choice != Choice.PATTERN -> choice.label
        coreState.startsWith("pattern ") -> coreState.removePrefix("pattern ")
        else -> Choice.PATTERN.label
    }

    // The core went back to the pattern (a save, sleep, reset or leaving the app): the app's feed stops.
    fun stillFeeding(coreState: String) = coreState == "frames"

    // Legacy frames file and the shared pixel formats.
    const val HEADER_BYTES = 64
    const val CAPACITY = 1280 * 960 * 4
    const val FORMAT_RGBA = 2
    const val FORMAT_I420 = 3
    const val FLAG_MIRROR = 1
    private val MAGIC = "FrondCam".toByteArray(Charsets.US_ASCII)

    // Bytes per packed frame.
    fun frameBytes(format: Int, width: Int, height: Int) = when (format) {
        FORMAT_RGBA -> width * height * 4
        FORMAT_I420 -> width * height * 3 / 2
        else -> 0
    }

    // Called with the lock held on the app's own machine folder.
    fun removeLegacyFile(folder: File) {
        val path = File(folder, ".camera-frames").toPath()
        try {
            if (Files.isSymbolicLink(folder.toPath()) || !Files.isRegularFile(path, NOFOLLOW_LINKS) ||
                Files.size(path) != (HEADER_BYTES + CAPACITY).toLong()) return
            val header = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN)
            Files.newByteChannel(path, NOFOLLOW_LINKS).use {
                while (header.hasRemaining()) if (it.read(header) <= 0) return
            }
            if (MAGIC.indices.all { header.get(it) == MAGIC[it] } &&
                header.getInt(8) == 1 && header.getInt(12) == CAPACITY) Files.deleteIfExists(path)
        } catch (_: java.io.IOException) {}
    }

    private external fun publish(id: Long, buffer: ByteBuffer, format: Int, width: Int, height: Int,
                                 rotation: Int, flags: Int, size: Int): Boolean
    private external fun stop(id: Long)

    // One producer thread per feed. A late write after close is refused by the core.
    class Feed(private val id: Long) : AutoCloseable {
        private val buffer = ByteBuffer.allocateDirect(CAPACITY)
        fun write(format: Int, width: Int, height: Int, rotation: Int, flags: Int, fill: (ByteBuffer) -> Unit): Boolean {
            if (width !in 1..1280 || height !in 1..960) return false
            val size = frameBytes(format, width, height)
            if (size <= 0) return false
            buffer.clear()
            buffer.limit(size)
            fill(buffer)
            return buffer.position() == size && publish(id, buffer, format, width, height, rotation, flags, size)
        }
        override fun close() = stop(id)
    }

    // ARGB pixels (Bitmap.getPixels) as R, G, B, A bytes.
    fun putRgba(pixels: IntArray, out: ByteBuffer) {
        for (p in pixels) {
            out.put((p shr 16).toByte()); out.put((p shr 8).toByte()); out.put(p.toByte()); out.put((p ushr 24).toByte())
        }
    }

    // One YUV_420_888 plane into tight rows: rowStride and pixelStride as the Image gives them.
    fun putPlane(plane: ByteBuffer, rowStride: Int, pixelStride: Int, width: Int, height: Int, out: ByteBuffer) {
        val row = ByteArray(width)
        for (y in 0 until height) {
            val start = y * rowStride
            if (pixelStride == 1) {
                plane.position(start); plane.get(row, 0, width)
            } else for (x in 0 until width) row[x] = plane.get(start + x * pixelStride)
            out.put(row)
        }
    }

    // The largest size within 1280 x 960 a picture is cut down to, keeping its shape.
    fun pictureSize(width: Int, height: Int): Pair<Int, Int> {
        if (width <= 0 || height <= 0) return 0 to 0
        val scale = minOf(1.0, 1280.0 / width, 960.0 / height)
        return maxOf(1, (width * scale).toInt()) to maxOf(1, (height * scale).toInt())
    }

    // BitmapFactory's inSampleSize: the largest power of two that keeps the picture at least the size above.
    fun sampleSize(width: Int, height: Int): Int {
        val (w, h) = pictureSize(width, height)
        var n = 1
        while (width / (n * 2) >= w && height / (n * 2) >= h) n *= 2
        return n
    }

    // Clockwise turn for a camera frame to come out upright: the sensor's orientation less the display's
    // rotation, the other way round for a front camera.
    fun rotation(sensorDegrees: Int, displayDegrees: Int, front: Boolean) =
        if (front) (sensorDegrees + displayDegrees) % 360 else (sensorDegrees - displayDegrees + 360) % 360

    // From the camera's YUV sizes: the nearest to 640 x 480, 4:3 ones first, none above 1280 x 960.
    fun phoneSize(sizes: List<Pair<Int, Int>>): Pair<Int, Int>? {
        val fit = sizes.filter { (w, h) -> w > 0 && h > 0 && w <= 1280 && h <= 960 && w % 2 == 0 && h % 2 == 0 }
        val fourThree = fit.filter { (w, h) -> w * 3 == h * 4 }
        return (fourThree.ifEmpty { fit }).minByOrNull { (w, h) -> kotlin.math.abs(w * h - 640 * 480) }
    }

    // Sends the camera-mode requests in order on one thread and drops one whose choice a newer one
    // (another choice or leaving the app) has replaced, so a slow choice can't leave the core on it.
    // next() runs on the UI thread; send's reply goes to done on the sending thread, null when dropped.
    class Modes(private val executor: java.util.concurrent.Executor, private val request: (String, Long) -> ControlLink.Reply) {
        @Volatile var current = 0
            private set
        fun next() = ++current
        fun send(choice: Int, mode: String, timeoutSeconds: Long, done: (ControlLink.Reply?) -> Unit = {}) {
            executor.execute { done(if (choice == current) request(mode, timeoutSeconds) else null) }
        }
    }
}
