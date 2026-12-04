package com.rm.frond

import android.content.ContentResolver
import android.net.Uri
import java.io.DataInputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.security.MessageDigest
import org.json.JSONObject

object SiboAccessories {
    const val LINK_FILE = "3link.rom"
    const val LINK_BYTES = 128L * 1024
    const val FAX_FILE = "3fax.rom"
    const val FAX_BYTES = 1024L * 1024
    const val FAX_PAGE_BYTES = (2L shl 20) + 512
    private val faxPageName = Regex("fax-[A-Za-z0-9]{6}\\.tif")
    fun faxPageFile(name: String): Boolean = faxPageName.matches(name)
    fun faxFitted(folder: File?): Boolean = folder?.let { File(it, "cards/$FAX_FILE").isFile } == true
    private const val SPELL_FILE = "acorn-spell.frondssd"
    private const val SPELL_BYTES = 512 * 1024
    private const val SPELL_HASH = "d7209759e69162940bbcd51b1d0092629fdfd19617374df230b0832ec80924e1"

    data class Picks(val link: String? = null, val spell: String? = null, val fax: String? = null) {
        val empty: Boolean get() = link == null && spell == null && fax == null

        fun forDevice(device: Device) = Picks(
            link?.takeIf { device.threeLinkRom },
            spell?.takeIf { device.acornSpell },
            fax?.takeIf { device.threeFax },
        )

        fun putInto(json: JSONObject) {
            json.put("threeLinkRomPick", link)
            json.put("acornSpellPick", spell)
            json.put("threeFaxRomPick", fax)
        }

        companion object {
            fun from(json: JSONObject) = Picks(
                json.optString("threeLinkRomPick").takeIf(String::isNotEmpty),
                json.optString("acornSpellPick").takeIf(String::isNotEmpty),
                json.optString("threeFaxRomPick").takeIf(String::isNotEmpty),
            )
        }
    }

    internal fun readImage(input: InputStream?, size: Int, error: String): ByteArray {
        val bytes = ByteArray(size)
        try {
            DataInputStream(input ?: throw IOException(error)).use {
                it.readFully(bytes)
                if (it.read() != -1) throw IOException(error)
            }
        } catch (failure: IOException) {
            throw IOException(error, failure)
        }
        return bytes
    }

    internal fun stage(resolver: ContentResolver, picks: Picks, folder: File) {
        if (picks.empty) return
        if (picks.link != null && picks.fax != null) throw IOException("Choose either 3-Link or 3Fax.")
        if (!folder.mkdir()) throw IOException("Couldn't create the SSD directory.")
        picks.link?.let { uri ->
            val image = readImage(resolver.openInputStream(Uri.parse(uri)), LINK_BYTES.toInt(), "Choose a 128 KiB 3-Link ROM image.")
            File(folder, LINK_FILE).writeBytes(image)
        }
        picks.fax?.let { uri ->
            val image = readImage(resolver.openInputStream(Uri.parse(uri)), FAX_BYTES.toInt(), "Choose a 1 MiB 3Fax ROM image.")
            File(folder, FAX_FILE).writeBytes(image)
        }
        picks.spell?.let { uri ->
            val error = "Choose the stock 512 KiB Acorn Spell SSD image."
            val image = readImage(resolver.openInputStream(Uri.parse(uri)), SPELL_BYTES, error)
            val hash = MessageDigest.getInstance("SHA-256").digest(image).joinToString("") { "%02x".format(it) }
            if (hash != SPELL_HASH) throw IOException(error)
            File(folder, SPELL_FILE).outputStream().use {
                it.write(byteArrayOf(70, 82, 83, 83, 68, 1, 0, 3))
                it.write(image)
            }
            File(folder, "slot-a").writeText("$SPELL_FILE\n")
        }
    }
}
