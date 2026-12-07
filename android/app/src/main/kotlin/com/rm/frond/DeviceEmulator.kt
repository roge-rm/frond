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
    // storageReserveMib: the RAM a larger Storage has to leave (128 on WM5). custom: an image with no profile, which
    // takes --any-firmware and a Screen and Keys choice. pocketPc: a Pocket PC image, which takes the Button bar choice
    // (a custom image goes by its Keys setting).
    data class Image(val id: String, val label: String, val cellular: Boolean, val storage: Boolean = false, val ramMib: Int = 0,
        val storageReserveMib: Int = 64, val custom: Boolean = false, val pocketPc: Boolean = true)

    private val loaded by lazy {
        System.loadLibrary("frondcard")
        true
    }
    private external fun identifyNative(path: String, other: Boolean): String?
    private external fun lookupNative(id: String): String?
    private external fun lookupHashNative(sha256: String): String?
    private external fun lookupOtherNative(id: String): String?

    private fun image(record: String?): Image? {
        val fields = record?.split('\t') ?: return null
        return Image(fields[0], fields[1], fields[2] == "1", fields.getOrNull(3) == "1",
            fields.getOrNull(4)?.toIntOrNull() ?: 0, fields.getOrNull(5)?.toIntOrNull() ?: 64, fields.getOrNull(6) == "1",
            fields.getOrNull(7) != "0")
    }

    // Images with no profile, "other-" and 16 hex digits of their SHA-256, are found by reading the file;
    // their records stay here for lookup.
    fun isOther(id: String) = id.startsWith("other-")
    private val others = java.util.concurrent.ConcurrentHashMap<String, Image>()

    // other: also take an image built for the Device Emulator board that has no profile ("Allow unsupported ROMs").
    fun identify(file: File, other: Boolean = false): Image? {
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
        val image = if (candidate && loaded) image(identifyNative(file.path, other)) else null
        if (image != null && isOther(image.id)) others[image.id] = image
        return image
    }

    // folder: where an other image is installed, read when this process hasn't seen it yet.
    fun lookup(id: String, folder: File? = null): Image? =
        if (isOther(id)) lookupOther(id, folder, others, ::knownOther) { identify(it, true) }
        else if (id.isNotEmpty() && loaded) image(lookupNative(id)) else null

    private fun knownOther(id: String): Image? = if (loaded) image(lookupOtherNative(id)) else null

    // An installed other-<hash> image keeps the id the machine stores. A hash that has a profile now (known) runs as
    // that image, else the file is read (read) and has to match the id.
    internal fun lookupOther(id: String, folder: File?, cache: MutableMap<String, Image>, known: (String) -> Image?,
                             read: (File) -> Image?): Image? {
        cache[id]?.let { return it }
        val image = known(id)?.copy(id = id) ?: folder?.let { otherImage(id, read(File(it, "$id.bin"))) } ?: return null
        cache[id] = image
        return image
    }

    internal fun otherImage(id: String, identified: Image?): Image? = when {
        identified == null -> null
        identified.id == id -> identified
        !isOther(identified.id) -> identified.copy(id = id)
        else -> null
    }

    fun lookupHash(sha256: String): Image? = if (loaded) image(lookupHashNative(sha256)) else null


    fun installed(folder: File): List<Image> = folder.listFiles().orEmpty().mapNotNull { file ->
        val id = file.nameWithoutExtension
        if (!file.isFile || file.extension != "bin") null else lookup(id, folder)
    }.sortedBy { it.id }

    fun imageFile(folder: File, id: String): File? =
        if (isOther(id)) File(folder, "$id.bin").takeIf { lookup(id, folder) != null }
        else lookup(id)?.let { File(folder, "${it.id}.bin") }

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

    // unsupported: "Allow unsupported ROMs", which takes an image with no profile.
    fun install(folder: File, source: File, unsupported: Firmware.Unsupported? = null): String? {
        val image = identify(source) ?: identify(source, true)?.takeIf { unsupported?.tolerate() == true }
            ?: return "Choose a supported Microsoft Device Emulator image."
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
    // An image with no profile: the new machine's screen ("240x320") and keys ("pocketpc" or "smartphone").
    val screen: String = "",
    val edition: String = "",
    // The Pocket PC button bar: "phone" (the SDK skin's), "numbered" or "numbered-below"; the core's --mde-bar.
    val bar: String = "phone",
) {
    fun json(): JSONObject = JSONObject().put("image", image).put("ram", ram).put("storage", storage).put("network", network)
        .put("screen", screen).put("edition", edition)
        .put("folder", folder).put("folderLabel", folderLabel).put("sync", sync).put("com1", com1).put("com2", com2).put("com3", com3)
        .put("infrared", infrared).put("cellular", cellular).put("audioRoute", audioRoute).put("bar", bar)

    // Whether the image takes the Button bar choice: Pocket PC images, and custom ones set to Pocket PC keys.
    internal fun barChoice(image: DeviceEmulator.Image?): Boolean =
        if (image?.custom == true || (image == null && DeviceEmulator.isOther(this.image))) edition != "smartphone"
        else image?.pocketPc ?: true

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
    // custom: the image has no profile (DeviceEmulator.Image.custom); an other id whose hash has one now runs as that image.
    fun arguments(cold: Boolean, cellularAvailable: Boolean, shareAvailable: Boolean = true,
                  custom: Boolean = DeviceEmulator.isOther(image)): List<String> = buildList {
        val radio = radioEnabled(cellularAvailable)
        val syncPort = if (radio && sync == "serial") "off" else sync
        val ir = port(infrared)
        if (cold && ram in listOf(64, 128, 256)) addAll(listOf("--ram-size", ram.toString()))
        if (cold && storage in STORAGE_SIZES) addAll(listOf("--mde-storage", storage.toString()))
        // The session records the screen and keys after the first start.
        if (custom) {
            add("--any-firmware")
            if (cold) addAll(listOf("--mde-screen", screen.takeIf { it in SCREENS } ?: SCREENS[2],
                "--mde-edition", if (edition == "smartphone") "smartphone" else "pocketpc"))
        }
        addAll(listOf("--mde-network", network, "--mde-sync", syncPort, "--mde-infrared", ir,
            "--mde-cellular", if (radio) radioPort(cellular) else "off",
            "--mde-com1", if (radio || syncPort == "serial") "off" else port(com1),
            "--mde-com2", port(com2), "--mde-com3", if (ir != "off") "off" else port(com3),
            "--mde-audio-route", audioRoute.toString()))
        if (folder.isNotBlank() && (!treeShare || shareAvailable)) addAll(listOf("--mde-folder", folder.trim()))
        if (bar != "phone") addAll(listOf("--mde-bar", bar))
    }

    companion object {
        val STORAGE_SIZES = listOf(64, 128)
        val BARS = listOf("phone", "numbered", "numbered-below")
        fun barLabel(bar: String) = when (bar) {
            "numbered" -> "Four buttons"
            "numbered-below" -> "Four buttons, soft keys below"
            else -> "Phone"
        }
        // device_emulator_firmware.cpp CustomScreenSizes.
        val SCREENS = listOf("176x220", "240x240", "240x320", "240x400", "320x240", "320x320", "480x480", "480x640", "480x800", "480x854", "800x480")
        const val LOW_STORAGE_WARNING = "Only 2 MiB of storage with 64 MiB of RAM"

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
                screen = json.optString("screen").takeIf { it in SCREENS }.orEmpty(),
                edition = json.optString("edition").takeIf { it in listOf("pocketpc", "smartphone") }.orEmpty(),
                bar = json.optString("bar").takeIf { it in BARS } ?: "phone",
            )
        }
    }
}
