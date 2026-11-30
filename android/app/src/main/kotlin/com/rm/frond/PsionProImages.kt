package com.rm.frond

import android.content.ContentResolver
import android.net.Uri
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile

object PsionProImages {
    enum class Source(val label: String, val inputLabel: String, val file: String, val option: String) {
        OS_IMAGE("OS image", "OS image (SYS\$ROM.BIN)", "psion-pro-os.bin", "--psion-os"),
        BOOT_CARD("CompactFlash boot card", "CompactFlash boot card image", "psion-pro-boot.img", "--cf"),
    }

    data class Pick(val source: Source = Source.OS_IMAGE, val uri: String? = null) {
        fun putInto(json: JSONObject) = json.put("psionBootSource", source.name).put("psionBootUri", uri)

        companion object {
            fun from(json: JSONObject): Pick {
                val source = Source.entries.firstOrNull { it.name == json.optString("psionBootSource") } ?: Source.OS_IMAGE
                return Pick(source, json.optString("psionBootUri").takeIf(String::isNotEmpty))
            }
        }
    }

    fun arguments(folder: File): List<String> {
        val source = Source.entries.singleOrNull { File(folder, it.file).isFile } ?: return emptyList()
        return listOf(source.option, File(folder, source.file).path)
    }

    fun discard(folder: File) = Source.entries.forEach { File(folder, it.file).delete() }

    internal fun imageError(source: Source, image: File): String? = when (source) {
        Source.OS_IMAGE -> if (Firmware.matches(image, psionProGermanOs) || Firmware.matches(image, psionProEnglishOs)) null
            else "Choose an intact Series 5mx Pro 1.05 (319) OS image."
        Source.BOOT_CARD -> {
            val raw = image.isFile && image.length() in 512..ZaurusImages.MAX_EXTERNAL_CF_BYTES && image.length() % 512 == 0L &&
                RandomAccessFile(image, "r").use {
                    val header = ByteArray(7).also(it::readFully).toString(Charsets.US_ASCII)
                    header != "FRONDCF" && header != "FRONDSD"
                }
            if (raw) null else "Choose a raw CompactFlash image with 512-byte sectors, up to 2 GiB."
        }
    }

    internal fun stage(resolver: ContentResolver, pick: Pick, folder: File, cancelled: () -> Boolean,
                       progress: (Long, Long) -> Unit) {
        val uri = Uri.parse(requireNotNull(pick.uri))
        val image = File(folder, pick.source.file)
        val card = pick.source == Source.BOOT_CARD
        val max = if (card) ZaurusImages.MAX_EXTERNAL_CF_BYTES else maxOf(psionProGermanOs.bytes, psionProEnglishOs.bytes)
        val length = HostFiles.size(resolver, uri)?.takeIf { it >= 0 }
        val limitError = if (card) "Choose a raw CompactFlash image no larger than 2 GiB."
            else "Choose an intact Series 5mx Pro 1.05 (319) OS image."
        if (length != null && length > max) throw IOException(limitError)
        val input = resolver.openInputStream(uri) ?: throw IOException("Couldn't read the selected file.")
        input.use { ZaurusImages.copyImage(it, image, max, length, card, limitError, cancelled, progress) }
        imageError(pick.source, image)?.let { throw IOException(it) }
    }
}
