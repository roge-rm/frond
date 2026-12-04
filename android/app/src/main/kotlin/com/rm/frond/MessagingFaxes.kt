package com.rm.frond

import java.io.DataInputStream
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.StandardOpenOption.READ
import java.nio.file.attribute.BasicFileAttributes

internal object MessagingFaxes {
    data class Page(val machineId: String, val machineName: String, val name: String, val modified: Long)

    fun pages(session: Session): List<Page> {
        val folder = folder(session) ?: return emptyList()
        return folder.listFiles().orEmpty().mapNotNull { file ->
            val path = file.toPath()
            val attributes = attributes(path) ?: return@mapNotNull null
            if (!hasTiffSignature(path)) return@mapNotNull null
            Page(session.id, session.name, file.name, attributes.lastModifiedTime().toMillis())
        }
    }

    fun read(session: Session, name: String): ByteArray? {
        if (!SiboAccessories.faxPageFile(name)) return null
        val path = (folder(session) ?: return null).toPath().resolve(name)
        val size = attributes(path)?.size()?.toInt() ?: return null
        return try {
            DataInputStream(Files.newInputStream(path, READ, NOFOLLOW_LINKS)).use { input ->
                val bytes = ByteArray(size)
                input.readFully(bytes)
                bytes.takeIf { isTiff(it) && input.read() == -1 }
            }
        } catch (_: IOException) {
            null
        }
    }

    private fun hasTiffSignature(path: Path): Boolean = try {
        DataInputStream(Files.newInputStream(path, READ, NOFOLLOW_LINKS)).use { input ->
            val signature = ByteArray(4)
            input.readFully(signature)
            isTiff(signature)
        }
    } catch (_: IOException) {
        false
    }

    private fun isTiff(bytes: ByteArray): Boolean =
        bytes[0] == 0x49.toByte() && bytes[1] == 0x49.toByte() && bytes[2] == 42.toByte() && bytes[3] == 0.toByte() ||
            bytes[0] == 0x4d.toByte() && bytes[1] == 0x4d.toByte() && bytes[2] == 0.toByte() && bytes[3] == 42.toByte()

    private fun folder(session: Session): File? =
        File(session.folder, "cards").takeIf {
            Files.isDirectory(session.folder.toPath(), NOFOLLOW_LINKS) &&
                Files.isDirectory(it.toPath(), NOFOLLOW_LINKS)
        }

    private fun attributes(path: Path): BasicFileAttributes? {
        if (!SiboAccessories.faxPageFile(path.fileName.toString())) return null
        return try {
            Files.readAttributes(path, BasicFileAttributes::class.java, NOFOLLOW_LINKS)
                .takeIf { it.isRegularFile && it.size() in 8L..SiboAccessories.FAX_PAGE_BYTES }
        } catch (_: IOException) {
            null
        }
    }
}
