package com.rm.frond

import android.content.ContentResolver
import android.net.Uri
import org.json.JSONObject
import java.io.File
import java.io.IOException

internal object DeviceEmulator {
    const val ID = "microsoft-device-emulator"
    const val MAX_IMAGE_BYTES = 96L shl 20
    const val NO_RADIO = "This image has no cellular radio driver"
    const val NO_MMS = "No MMS client in the SDK images"
    const val NO_BLUETOOTH = "No Bluetooth controller in the SDK images"

    // storage: a WM5 or WM 6.x image with a Storage size setting. ramMib: the image's default RAM.
    // storageReserveMib: the RAM a larger Storage has to leave (128 on WM5).
    data class Image(val id: String, val label: String, val cellular: Boolean, val storage: Boolean = false, val ramMib: Int = 0,
        val storageReserveMib: Int = 64)

    private val loaded by lazy {
        System.loadLibrary("frondcard")
        true
    }
    private external fun identifyNative(path: String): String?
    private external fun lookupNative(id: String): String?
    private external fun lookupHashNative(sha256: String): String?

    private fun image(record: String?): Image? {
        val fields = record?.split('\t') ?: return null
        return Image(fields[0], fields[1], fields[2] == "1", fields.getOrNull(3) == "1",
            fields.getOrNull(4)?.toIntOrNull() ?: 0, fields.getOrNull(5)?.toIntOrNull() ?: 64)
    }

    fun identify(file: File): Image? {
        val size = file.length()
        if (size !in 7..MAX_IMAGE_BYTES) return null
        val prefix = ByteArray(7)
        try {
            java.io.DataInputStream(file.inputStream()).use { it.readFully(prefix) }
        } catch (_: IOException) {
            return null
        }
        val candidate = prefix.contentEquals("B000FF\n".toByteArray()) ||
            (size == MAX_IMAGE_BYTES && prefix.getOrNull(3) == 0xea.toByte())
        return if (candidate && loaded) image(identifyNative(file.path)) else null
    }

    fun lookup(id: String): Image? = if (id.isNotEmpty() && loaded) image(lookupNative(id)) else null

    fun lookupHash(sha256: String): Image? = if (loaded) image(lookupHashNative(sha256)) else null

    fun installed(folder: File): List<Image> = folder.listFiles().orEmpty().mapNotNull { file ->
        if (file.isFile && file.extension == "bin") lookup(file.nameWithoutExtension) else null
    }.sortedBy { it.id }

    fun imageFile(folder: File, id: String): File? =
        lookup(id)?.let { File(folder, "${it.id}.bin") }

    fun importFiles(resolver: ContentResolver, folder: File, sources: List<Uri>) {
        if (!folder.isDirectory) throw IOException("Choose a readable folder.")
        for (uri in sources) {
            val name = HostFiles.displayName(resolver, uri)?.takeIf(FolderCard::nameUsable)
                ?: throw IOException("This file name can't be used on a Storage Card.")
            val destination = File(folder, name)
            val pending = File.createTempFile(".frond-", ".part", folder)
            try {
                val input = resolver.openInputStream(uri) ?: throw IOException("Couldn't read $name.")
                input.use { from -> pending.outputStream().use { to -> from.copyTo(to) } }
                java.nio.file.Files.move(pending.toPath(), destination.toPath())
            } finally {
                pending.delete()
            }
        }
    }

    fun exportFiles(folder: File, target: CardFiles.HostFolder) {
        val files = folder.listFiles() ?: throw IOException("Couldn't read the folder.")
        for (file in files) {
            if (java.nio.file.Files.isSymbolicLink(file.toPath())) continue
            if (file.isDirectory) exportFiles(file, target.folder(file.name))
            else if (file.isFile) file.inputStream().use { from -> target.file(file.name).use { to -> from.copyTo(to) } }
        }
    }

    fun install(folder: File, source: File): String? {
        val image = identify(source) ?: return "Choose a supported Microsoft Device Emulator image."
        if (!folder.isDirectory && !folder.mkdirs()) return "Couldn't save the firmware."
        val target = File(folder, "${image.id}.bin")
        val pending = File(folder, "${image.id}.part")
        return try {
            source.copyTo(pending, overwrite = true)
            if (!pending.renameTo(target)) "Couldn't save the firmware."
            else {
                source.delete()
                null
            }
        } catch (_: IOException) {
            "Couldn't save the firmware."
        } finally {
            pending.delete()
        }
    }
}

data class DeviceEmulatorSettings(
    val image: String = "",
    val ram: Int = 0,
    // WM5 and WM 6.x Storage for a new machine, 64 or 128 MiB; 0 keeps the image's 32 MiB.
    val storage: Int = 0,
    val network: String = "off",
    val folder: String = "",
    // The picked tree's name, for display; empty for a path.
    val folderLabel: String = "",
    val sync: String = "off",
    val com1: String = "off",
    val com2: String = "off",
    val com3: String = "off",
    val infrared: String = "off",
    val cellular: String = "off",
    val audioRoute: Int = 0,
) {
    fun json(): JSONObject = JSONObject().put("image", image).put("ram", ram).put("storage", storage).put("network", network)
        .put("folder", folder).put("folderLabel", folderLabel).put("sync", sync).put("com1", com1).put("com2", com2).put("com3", com3)
        .put("infrared", infrared).put("cellular", cellular).put("audioRoute", audioRoute)

    // Ports pass as the drop-downs show them: a value they can't show (pty, unix:, a bad port) is off.
    private fun port(value: String) = MdePorts.formatSerial(MdePorts.parseSerial(value))
    private fun radioPort(value: String) = MdePorts.formatRadio(MdePorts.parseRadio(value))
    fun radioEnabled(cellularAvailable: Boolean): Boolean = cellularAvailable && radioPort(cellular) != "off"

    val treeShare: Boolean get() = ShareGrants.isTree(folder)

    internal fun ramMib(image: DeviceEmulator.Image?): Int = if (ram != 0) ram else image?.ramMib ?: 0

    // The Storage choices the image and RAM allow; empty when the image's store is fixed.
    internal fun storageChoices(image: DeviceEmulator.Image?): List<Int> =
        if (image?.storage != true) emptyList() else listOf(0) + STORAGE_SIZES.filter { it <= ramMib(image) - image.storageReserveMib }

    // Drops Storage to the largest size that still fits after the image or RAM changes. An image that
    // can't be found keeps the stored size; the core refuses it at start if it doesn't fit.
    internal fun fitStorage(image: DeviceEmulator.Image?): DeviceEmulatorSettings =
        if (image == null) this else copy(storage = storageChoices(image).lastOrNull { it <= storage } ?: 0)

    // shareAvailable: whether a tree share can still be reached (ShareGrants.available); paths always pass.
    fun arguments(cold: Boolean, cellularAvailable: Boolean, shareAvailable: Boolean = true): List<String> = buildList {
        val radio = radioEnabled(cellularAvailable)
        val syncPort = if (radio && sync == "serial") "off" else sync
        val ir = port(infrared)
        if (cold && ram in listOf(64, 128, 256)) addAll(listOf("--ram-size", ram.toString()))
        if (cold && storage in STORAGE_SIZES) addAll(listOf("--mde-storage", storage.toString()))
        addAll(listOf("--mde-network", network, "--mde-sync", syncPort, "--mde-infrared", ir,
            "--mde-cellular", if (radio) radioPort(cellular) else "off",
            "--mde-com1", if (radio || syncPort == "serial") "off" else port(com1),
            "--mde-com2", port(com2), "--mde-com3", if (ir != "off") "off" else port(com3),
            "--mde-audio-route", audioRoute.toString()))
        if (folder.isNotBlank() && (!treeShare || shareAvailable)) addAll(listOf("--mde-folder", folder.trim()))
    }

    companion object {
        val STORAGE_SIZES = listOf(64, 128)
        const val LOW_STORAGE_WARNING = "Only 2 MB of Storage with 64 MiB of RAM"

        private fun serial(value: String) = MdePorts.formatSerial(MdePorts.parseSerial(value))

        fun from(json: JSONObject?): DeviceEmulatorSettings {
            if (json == null) return DeviceEmulatorSettings()
            return DeviceEmulatorSettings(
                image = json.optString("image"),
                ram = json.optInt("ram").takeIf { it in listOf(64, 128, 256) } ?: 0,
                storage = json.optInt("storage").takeIf { it in STORAGE_SIZES } ?: 0,
                network = json.optString("network").takeIf { it in listOf("ne2000", "cs8900") } ?: "off",
                folder = json.optString("folder"), folderLabel = json.optString("folderLabel"),
                sync = json.optString("sync").takeIf { it in listOf("dma", "serial") } ?: "off",
                com1 = serial(json.optString("com1")), com2 = serial(json.optString("com2")),
                com3 = serial(json.optString("com3")), infrared = serial(json.optString("infrared")),
                cellular = MdePorts.formatRadio(MdePorts.parseRadio(json.optString("cellular"))),
                audioRoute = json.optInt("audioRoute").coerceIn(0, 7),
            )
        }
    }
}
