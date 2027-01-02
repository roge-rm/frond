package com.rm.frond

import android.content.Context
import android.net.Uri
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.security.MessageDigest
import java.util.zip.ZipFile

// Firmware images in app storage, one folder per device: files/firmware/<device id>/.
object Firmware {
    fun folder(context: Context, device: Device) = File(File(context.filesDir, "firmware"), device.id)
    fun primaryFirmware(context: Context, device: Device) =
        when {
            device.splitFirmware -> RitaFirmware.active(folder(context, device), device.cohort)?.core ?: File(folder(context, device), "core.bin")
            device.treo650 -> TreoFirmware.pair(context).first
            device.deviceEmulator -> {
                val directory = folder(context, device)
                DeviceEmulator.installed(directory).firstOrNull()?.let { File(directory, "${it.id}.bin") }
                    ?: File(directory, "nor.bin")
            }
            else -> File(folder(context, device), FirmwareStore.primary(device.id))
        }
    fun nand(context: Context, device: Device) = if (device.treo650) TreoFirmware.pair(context).second else File(folder(context, device), "nand.bin")
    // Present when the machine was added with "Allow unsupported ROMs" on and the ROM needed it (an rx1950 gets it whenever
    // the setting is on); launches then pass --any-firmware, and it keeps opening with the setting off.
    fun anyFirmwareMarker(context: Context, device: Device) = File(folder(context, device), "any-firmware")
    fun storedAnyFirmware(context: Context, device: Device): Boolean = when {
        device.treo650 -> TreoFirmware.current(context) == TreoFirmware.other
        device.splitFirmware -> RitaFirmware.active(folder(context, device), device.cohort)?.any == true
        else -> anyFirmwareMarker(context, device).isFile
    }

    // With allowed on, a ROM that fails the identity checks is taken once a device is chosen; used says one was.
    class Unsupported(val allowed: Boolean) {
        var used = false
        fun tolerate(): Boolean {
            if (allowed) used = true
            return allowed
        }
    }
    const val UNSUPPORTED_WARNING = "Frond doesn't recognize this ROM. It may not start."

    // The rx1950's files are checked by SHA-256 at import only (HP's size alone with other firmware allowed);
    // here by size, and the core checks their CRC-32 at start.
    fun ready(context: Context, device: Device): Boolean =
        if (device.treo650) TreoFirmware.ready(context)
        else if (device.splitFirmware) RitaFirmware.active(folder(context, device), device.cohort)?.complete == true
        else if (device.deviceEmulator) DeviceEmulator.installed(folder(context, device)).isNotEmpty()
        else ready(device, primaryFirmware(context, device), nand(context, device), storedAnyFirmware(context, device))

    // anyFirmware: the machine has the any-firmware marker, so the identity checks are let through.
    internal fun ready(device: Device, primary: File, secondary: File, anyFirmware: Boolean = false): Boolean {
        if (device.treo650) return TreoFirmware.valid(primary, secondary, anyFirmware)
        if (device.rx1950) return primary.length() == RX1950_CEBL.bytes && rx1950SizeFits(secondary.length())
        // The import and native runner both hash the iPAQ update. Checking readiness just reads the header.
        if (device.ipaq210) return ipaq210Update(primary)
        if (device.clieSplit) return clieHheZip(primary)
        if (device.palmUpdater) return PalmUpdater.stored(primary)
        if (device.aximX51v) return x51vStoredImage(primary, anyFirmware)
        // Checked whole at import and by the core at start.
        if (device.rx5915) return Rx5915FirmwareNative.accepted(primary.path, false)
        if (device.jornada) {
            if (secondary.isFile) return false
            return when (JornadaFirmwareNative.inspectStored(device, primary)) {
                JornadaFirmwareNative.Status.ACCEPTED_720 -> device.jornada720
                JornadaFirmwareNative.Status.OTHER_720 -> device.jornada720 && anyFirmware
                JornadaFirmwareNative.Status.ACCEPTED_820 -> device.jornada820
                else -> false
            }
        }
        val nand = secondary.takeIf { !device.singleNand && it.isFile }
        return primary.isFile && (!FirmwareStore.required(device.id) || nand != null) &&
            check(device, primary, nand, unsupported = Unsupported(anyFirmware), stored = true) == null
    }

    // A firmware file Frond takes only as it is, by size and SHA-256 (core/src/common/device_profile5.h).
    data class KnownFile(val name: String, val bytes: Long, val sha256: String)

    val RX1950_CEBL = KnownFile("CEBL.nbf", 264794L, "33807007a49ab40e8190f2fdb20080d1d7efe6d3a56a6b551422373271a94b3f")
    val RX1950_CEOS = KnownFile("CEOS.nbf", 67095130L, "764807c7aacd780876462b62a9ca2555226d2f11acccc69e0785fc159be20f6e")
    internal val IPAQ210_IMAGE = KnownFile("HPImage.bin", 56_365_056L, "63307c8532f515389ac830d39d9bd5f05bc57fcc60800fc928566bce6c29f121")
    // rx5915_image.h's maxInputBytes.
    private const val RX5915_MAX_IMAGE_BYTES = 256L shl 20
    private const val RX5915_CHOOSE = "Choose the DSK1 dump of the HP iPAQ rx5915."
    private const val IPAQ210_CHOOSE = "Choose HPImage.bin from the HP iPAQ 210 firmware archive."
    private const val IPAQ210_EXTRACT = "Extract HPImage.bin from the iPAQ 210 firmware archive first."
    private const val IPAQ210_OTHER = "HPImage.bin doesn't match the supported HP iPAQ 210 update."

    // The stock update starts with the PXA310 TIM 3.1 header.
    private val IPAQ210_TIM = byteArrayOf(1, 1, 3, 0, 0x48, 0x4d, 0x49, 0x54)
    private const val CLIE_HHE_MAX_ARCHIVE = 32L shl 20
    private const val CLIE_HHE_CHOOSE = "Choose a Sony CLIÉ split ROM ZIP archive."
    private val ZIP_MAGIC = byteArrayOf(0x50, 0x4b, 3, 4)
    private fun clieHheZip(file: File) = file.length() in 4..CLIE_HHE_MAX_ARCHIVE && startsWith(file, ZIP_MAGIC)
    private fun clieHheImage(file: File) = if (clieHheZip(file)) ClieHheFirmwareNative.inspect(file) else null
    internal fun clieHheBluetooth(file: File): Boolean? = clieHheImage(file)?.bluetooth

    private val RAR_MAGIC = byteArrayOf(0x52, 0x61, 0x72, 0x21, 0x1a, 7)

    private fun startsWith(file: File, prefix: ByteArray, offset: Long = 0): Boolean = try {
        RandomAccessFile(file, "r").use {
            it.seek(offset)
            val bytes = ByteArray(prefix.size)
            it.readFully(bytes)
            bytes.contentEquals(prefix)
        }
    } catch (_: IOException) {
        false
    }

    private const val X51V_DISK_BYTES = 40L shl 20
    private val X51V_DISK_MAGIC = "MSFLSH50".encodeToByteArray()
    private const val X51V_MAX_IMAGE_BYTES = 48L shl 20
    private const val X51V_UPDATER_IMG_BYTES = 0x201202L + X51V_DISK_BYTES
    private val EXE_MAGIC = "MZ".encodeToByteArray()
    private const val X51V_CHOOSE = "Choose a full Dell Axim X51v disk image (.nb0 or ZIP) or Dell's updater."
    private const val X51V_UPDATER = "This Dell updater is damaged or isn't for the Axim X51v."
    private const val X51V_OTHER = "This Axim X51v image needs Allow unsupported ROMs in Settings."

    // Import and native start validate the image. Readiness only reads the stored header.
    private fun x51vStoredImage(file: File, anyFirmware: Boolean): Boolean {
        val size = file.length()
        if (size !in 4..X51V_MAX_IMAGE_BYTES) return false
        if (startsWith(file, ZIP_MAGIC)) return true
        // The updater IMG or EXE, which the core turns into the disk at start.
        if (size == X51V_UPDATER_IMG_BYTES || startsWith(file, EXE_MAGIC)) return X51vFirmwareNative.isCandidate(file.path)
        return (size == X51V_DISK_BYTES || (anyFirmware && size < X51V_DISK_BYTES)) &&
            startsWith(file, X51V_DISK_MAGIC, 512) && X51vFirmwareNative.isCandidate(file.path)
    }

    private fun x51vStatus(file: File): X51vFirmwareNative.Status = when {
        file.length() in 4..X51V_MAX_IMAGE_BYTES &&
            (file.length() >= (32L shl 20) || startsWith(file, ZIP_MAGIC) || startsWith(file, EXE_MAGIC) || startsWith(file, X51V_DISK_MAGIC, 512)) ->
            X51vFirmwareNative.inspect(file)
        else -> X51vFirmwareNative.Status.UNRELATED
    }

    private fun jornadaUnavailable(id: String): String =
        if (id == JornadaFirmwareNative.J820) "The HP Jornada 820 isn't available yet."
        else "The HP Jornada 720/728 isn't available yet."

    private fun ipaq210Update(file: File): Boolean =
        file.length() == IPAQ210_IMAGE.bytes && startsWith(file, IPAQ210_TIM)

    fun matches(file: File, expected: KnownFile): Boolean =
        file.length() == expected.bytes && sha256(file) == expected.sha256

    fun sha256(file: File): String? = digest(file, "SHA-256")

    // The core also accepts the original netBook ZIPs, with one exact copy of the named member.
    internal fun matchesNetBookImage(file: File, expected: KnownFile): Boolean {
        if (matches(file, expected)) return true
        if (file.length() !in 4..(expected.bytes + (1L shl 20))) return false
        return try {
            val header = ByteArray(4)
            RandomAccessFile(file, "r").use { it.readFully(header) }
            if (!header.contentEquals(byteArrayOf(0x50, 0x4b, 0x03, 0x04))) return false
            ZipFile(file).use { zip ->
                val entries = zip.entries().asSequence().filter { !it.isDirectory && it.name == expected.name }.toList()
                val entry = entries.singleOrNull()?.takeIf { it.size == expected.bytes } ?: return false
                val digest = MessageDigest.getInstance("SHA-256")
                val buffer = ByteArray(65536)
                zip.getInputStream(entry).use { input ->
                    var remaining = expected.bytes
                    while (remaining > 0) {
                        val count = input.read(buffer, 0, minOf(buffer.size.toLong(), remaining).toInt())
                        if (count <= 0) return false
                        digest.update(buffer, 0, count)
                        remaining -= count
                    }
                    if (input.read() != -1) return false
                }
                digest.digest().joinToString("") { "%02x".format(it.toInt() and 255) } == expected.sha256
            }
        } catch (_: IOException) {
            false
        }
    }

    // The NBF layout rx1950NandImage takes: a header, then 512-byte sectors each with 8 bytes of SectorInfo,
    // at most as many as the NAND holds after its reserved blocks.
    private const val NBF_HEADER = 0xa5aL
    private const val NBF_SECTOR = 520L
    private const val NBF_MAX_SECTORS = (4096L - 21) * 32
    internal const val RX1950_NBF_MAX = NBF_HEADER + NBF_MAX_SECTORS * NBF_SECTOR
    internal fun rx1950SizeFits(size: Long) =
        size >= NBF_HEADER && (size - NBF_HEADER) % NBF_SECTOR == 0L && (size - NBF_HEADER) / NBF_SECTOR <= NBF_MAX_SECTORS

    // Whether every sector's logical sector number is erased or inside the NAND, which a raw dump's isn't.
    private fun rx1950SectorInfoFits(file: File): Boolean = try {
        file.inputStream().buffered(1 shl 20).use { input ->
            var ok = input.skip(NBF_HEADER) == NBF_HEADER
            val sector = ByteArray(NBF_SECTOR.toInt())
            var sectors = 0L
            while (ok && sectors < NBF_MAX_SECTORS) {
                var n = 0
                while (n < sector.size) {
                    val got = input.read(sector, n, sector.size - n)
                    if (got < 0) break
                    n += got
                }
                if (n == 0) break
                val logical = (sector[512].toLong() and 0xff) or ((sector[513].toLong() and 0xff) shl 8) or
                    ((sector[514].toLong() and 0xff) shl 16) or ((sector[515].toLong() and 0xff) shl 24)
                ok = n == sector.size && (logical == 0xffffffffL || logical < NBF_MAX_SECTORS)
                sectors++
            }
            ok
        }
    } catch (e: IOException) {
        false
    }

    enum class Rx1950Os { UNUSABLE, HP, OTHER }

    // The OS image: HP's CEOS.nbf by size and SHA-256, any other .nbf rx1950NandImage can lay out, or neither.
    internal fun rx1950Os(file: File, hp: KnownFile = RX1950_CEOS): Rx1950Os = when {
        !rx1950SizeFits(file.length()) -> Rx1950Os.UNUSABLE
        matches(file, hp) -> Rx1950Os.HP
        rx1950SectorInfoFits(file) -> Rx1950Os.OTHER
        else -> Rx1950Os.UNUSABLE
    }

    const val RX1950_OS_MISSING = "Choose the OS image (CEOS.nbf) for the HP iPAQ rx1950."
    const val RX1950_OS_UNUSABLE = "The OS image isn't a usable .nbf (512-byte sectors with SectorInfo). Choose CEOS.nbf or another OS .nbf."
    const val RX1950_ANY_SIZE = "The NOR image must be a 264,794-byte CEBL.nbf."
    const val RX1950_ANY_NO_NOR = "Choose a NOR image (CEBL.nbf). There's no earlier one to reuse."
    const val RX1950_OS_WARNING = "This OS image isn't HP's tested CEOS.nbf, so it may not boot."

    // The warning for the rx1950's stored OS image when it isn't HP's, or null. Hashes 67 MB, so off the main thread.
    fun importWarning(context: Context, device: Device, anyFirmware: Boolean = false): String? =
        if (!anyFirmware && device.rx1950 && rx1950Os(nand(context, device)) == Rx1950Os.OTHER) RX1950_OS_WARNING else null

    // The rx1950 takes HP's WM5 ROM 1.01.00 ENG CEBL.nbf as the NOR and an OS .nbf as the NAND, HP's CEOS.nbf
    // or another that lays out the same. An OS image picked as the NOR is caught before the NAND is asked for.
    // cebl and hp are for tests, which have no firmware.
    // With anyFirmware on, a NOR of HP's size is enough.
    internal fun checkRx1950(nor: File, nand: File?, cebl: KnownFile = RX1950_CEBL, hp: KnownFile = RX1950_CEOS,
                             anyFirmware: Boolean = false): String? {
        if (!anyFirmware && nor.length() != cebl.bytes && rx1950Os(nor, hp) != Rx1950Os.UNUSABLE) return RX1950_SWAPPED
        if (nand == null) return RX1950_OS_MISSING
        if (anyFirmware && nor.length() != cebl.bytes) return RX1950_ANY_SIZE
        if (!anyFirmware && !matches(nor, cebl)) return "The NOR image must be CEBL.nbf from HP's WM5 ROM 1.01.00 ENG."
        if (rx1950Os(nand, hp) == Rx1950Os.UNUSABLE) return RX1950_OS_UNUSABLE
        return null
    }

    // What the NOR's Palm card header says, found the way the core looks for it: every 32 KiB.
    // A Zire 72 NOR has a small card at 0x0 and a big card at 0x20000 to the end, both PalmCard aZ72.
    enum class Header { NONE, E2, E2_WRONG_PLACE, ZIRE72, ZIRE72_BAD_LAYOUT, OTHER }

    data class NorInfo(val device: Device? = null, val hasHeader: Boolean = false, val validLayout: Boolean = true,
                       val variant: FirmwareVariant? = null)

    fun inspect(nor: File, devices: List<Device> = Device.entries): NorInfo = RandomAccessFile(nor, "r").use { file ->
        inspect(file.length(), devices) { at, count ->
            if (at < 0 || at > file.length() - count) null else {
                file.seek(at)
                ByteArray(count).also { file.readFully(it) }
            }
        }
    }

    internal fun inspect(size: Long, devices: List<Device> = Device.entries,
                         read: (Long, Int) -> ByteArray?): NorInfo {
        fun read32(at: Long): Long? {
            if (at < 0 || at > size - 4) return null
            val bytes = read(at, 4) ?: return null
            return bytes.indices.fold(0L) { value, i -> value or ((bytes[i].toLong() and 0xff) shl (8 * i)) }
        }
        fun palmCard(at: Long): Boolean {
            if (at < 0 || at > size - 0x19) return false
            val bytes = read(at + 0x10, 9) ?: return false
            return bytes.contentEquals("PalmCard\u0000".toByteArray(Charsets.US_ASCII))
        }
        fun text(at: Long, expected: String): Boolean {
            if (at < 0 || at > size - 32) return false
            val bytes = read(at, 32) ?: return false
            val wanted = (expected + "\u0000").toByteArray(Charsets.US_ASCII)
            return wanted.size <= bytes.size && bytes.copyOfRange(0, wanted.size).contentEquals(wanted)
        }
        var offset = 0L
        // Palm's shared small card, 'palm' and 'arm0', says nothing about the device. The big card after it does.
        var sharedSmallCard = false
        while (offset + 12 <= size) {
            var at = offset
            if (read32(at + 8) == 0xfeedbeefL) {
                val company = read32(at + 0x80) ?: return NorInfo()
                val hal = read32(at + 0x84) ?: return NorInfo()
                if (at == 0L && company == 0x70616c6dL && hal == 0x61726d30L) {
                    sharedSmallCard = true
                    offset += 32768
                    continue
                }
                val idCard = at
                if (sharedSmallCard) at = 0L
                val device = devices.firstOrNull {
                    it.detectKind == 0 && (it.companyId == 0L || it.companyId == company) && it.halId == hal
                } ?: return NorInfo(hasHeader = true)
                var valid = device.norLayout == 0 || at == device.headerOffset
                if (device.norLayout == 2) {
                    val big = device.bigCardOffset
                    val length = read32(big + 0x6c)
                    valid = valid && (!sharedSmallCard || idCard == big) && palmCard(at) && palmCard(big) && read32(big + 8) == 0xfeedbeefL &&
                        read32(big + 0x80) == company && read32(big + 0x84) == hal &&
                        // The Zire 21's dump stops before the blank end of its big card.
                        length != null && (big + length == size || (device.flashTail && size == device.norSize && big + length < size) ||
                            device.id == "palm-zire-21" && size == device.norSize && big + length == 0x320000L)
                }
                val variant = device.firmwareVariants.firstOrNull {
                    it.norSize == size && it.headerOffset == at &&
                        it.companyId == company && it.halId == hal &&
                        text(at + 0x10, it.cardName) && text(at + 0x30, it.manufacturer) &&
                        (!it.cardEndsAtEof || read32(at + 0x6c)?.let { length -> at + length == size } == true)
                }
                return NorInfo(device, true, valid, variant)
            }
            offset += 32768
        }
        return NorInfo(hasHeader = sharedSmallCard)
    }

    // Compatibility diagnostics for the original devices; detection uses the profile inventory.
    fun header(nor: File): Header {
        val info = inspect(nor)
        return when (info.device) {
            Device.E2 -> if (info.validLayout) Header.E2 else Header.E2_WRONG_PLACE
            Device.ZIRE72 -> if (info.validLayout) Header.ZIRE72 else Header.ZIRE72_BAD_LAYOUT
            else -> if (info.hasHeader) Header.OTHER else Header.NONE
        }
    }

    private const val Z22_NAND_BYTES = 65_536L * 528
    // The IPL and SPL signatures include the spare bytes in their raw offsets.
    private fun z22Nand(image: File): Boolean = image.length() == Z22_NAND_BYTES && z22Header(image)

    // The boot signatures end at 0x14a10 + 8. With the unsupported setting on the core pads or cuts other sizes.
    private const val Z22_HEADER_BYTES = 0x14a18L
    private fun z22Header(image: File): Boolean {
        if (image.length() < Z22_HEADER_BYTES) return false
        return try {
            RandomAccessFile(image, "r").use { file ->
                fun matches(at: Long, bytes: ByteArray): Boolean {
                    file.seek(at)
                    val found = ByteArray(bytes.size)
                    file.readFully(found)
                    return found.contentEquals(bytes)
                }
                matches(0, byteArrayOf(0x18, 0xf0.toByte(), 0x9f.toByte(), 0xe5.toByte())) &&
                    matches(0x40, "sectIPL1".toByteArray()) && matches(0x58, "TIGA".toByteArray()) &&
                    matches(0x1a0, byteArrayOf(0x04, 0, 0, 0x4c)) &&
                    matches(0x5a4, byteArrayOf(0x0c, 0, 0, 0x4e)) &&
                    matches(0x14a10, "sectSPL1".toByteArray())
            }
        } catch (e: IOException) { false }
    }

    private const val HP360LX_ROM_BYTES = 0x9086a8L

    // The chosen SIBO model's ROM size and a V30 far jump in the reset vector, 16 bytes from the end (sibo_firmware.h).
    private fun siboLayout(device: Device, rom: File): Boolean {
        val size = siboFirmware[device.id]?.bytes ?: return false
        if (rom.length() != size) return false
        return try {
            RandomAccessFile(rom, "r").use { it.seek(size - 16); it.read() == 0xea }
        } catch (_: IOException) { false }
    }

    // The Windows CE reset stub and ROMHDR match the native HP flash check.
    private fun hp360lxRom(image: File): Boolean {
        val romBytes = HP360LX_ROM_BYTES
        val header = 0x9066acL
        val base = 0x80000000L
        if (image.length() != romBytes && image.length() != (32L shl 20)) return false
        return try {
            RandomAccessFile(image, "r").use { file ->
                fun word(at: Long): Long {
                    file.seek(at)
                    return Integer.reverseBytes(file.readInt()).toLong() and 0xffffffffL
                }
                if (word(0) != 0x00090009L || word(4) != 0x0009d001L || word(8) != 0x0009402bL ||
                    word(12) != 0x8000b578L || word(header + 8) != base || word(header + 12) != base + romBytes ||
                    word(header + 16) != 125L || word(header + 48) != 146L)
                    return false
                val boardModule = "hplib.dll\u0000".toByteArray(Charsets.US_ASCII)
                val nameBytes = ByteArray(boardModule.size)
                for (i in 0 until 125) {
                    val entry = header + 0x54 + i * 32L
                    val name = word(entry + 16) - base
                    if (name !in 0L..(romBytes - boardModule.size)) continue
                    file.seek(name)
                    file.readFully(nameBytes)
                    if (!nameBytes.contentEquals(boardModule)) continue
                    if (word(entry + 20) - base !in 0L..(romBytes - 0x60) ||
                        word(entry + 24) - base !in 0L..(romBytes - 24))
                        return false
                    file.seek(romBytes)
                    val padding = ByteArray(32 * 1024)
                    while (true) {
                        val count = file.read(padding)
                        if (count < 0) return true
                        for (at in 0 until count) if (padding[at] != (-1).toByte()) return false
                    }
                }
                false
            }
        } catch (_: IOException) { false }
    }

    private const val H4350_DOC_BYTES = 34_603_008L
    private const val H4350_DOC_REQUIRED = "Choose the DiskOnChip image you made from HP's SP28375.exe updater. The steps are under HP iPAQ h4350 in Using Frond, at github.com/roge-rm/frond."
    private fun h4350ImageError(image: File): String? = if (image.length() != H4350_DOC_BYTES) {
        H4350_DOC_REQUIRED
    } else H4350FirmwareNative.imageError(image.path).takeIf { it.isNotEmpty() }

    private const val NOKIA_770_NAND_BYTES = 2112L * 65536
    private const val NOKIA_770_CHOOSE = "Choose the Nokia 770 nand.bin made by tools/nokia-770-import.py."

    private const val NOKIA_N900_CHOOSE = "Prepare the Nokia N900 machine with frond --prepare-n900, then use Import machine."

    internal const val NOKIA_N8X0_NAND_BYTES = 2112L * 131072
    private const val NOKIA_N8X0_CHOOSE = "Choose the Nokia N800 or N810 onenand.bin made by tools/nokia-n8x0-import.py."

    // The CAL product and embedded zImage identify the prepared image.
    private fun nokiaModel(image: File): String? {
        if (image.length() !in listOf(NOKIA_770_NAND_BYTES, NOKIA_N8X0_NAND_BYTES)) return null
        return try {
            java.io.RandomAccessFile(image, "r").use { file ->
                file.seek(64L * 2112)
                val cal = ByteArray(42)
                file.readFully(cal)
                val product = cal.decodeToString(36, 42)
                file.seek((if (product == "RX-51\u0000") 384L else 256L) * 2112 + 36)
                val magic = Integer.reverseBytes(file.readInt())
                val start = Integer.reverseBytes(file.readInt())
                val end = Integer.reverseBytes(file.readInt())
                if (magic != 0x016f2818 || (end - start) !in 49..(2 shl 20) ||
                    cal.decodeToString(0, 4) != "ConF" || cal.decodeToString(8, 16) != "product\u0000")
                    return null
                when (product) {
                    "RX-51\u0000" -> "nokia-n900".takeIf { image.length() == NOKIA_N8X0_NAND_BYTES }
                    "SU-18\u0000" -> "nokia-770".takeIf { image.length() == NOKIA_770_NAND_BYTES }
                    "RX-34\u0000" -> "nokia-n800".takeIf { image.length() == NOKIA_N8X0_NAND_BYTES }
                    "RX-44\u0000" -> "nokia-n810".takeIf { image.length() == NOKIA_N8X0_NAND_BYTES }
                    else -> null
                }
            }
        } catch (_: IOException) {
            null
        }
    }

    internal fun a300Stock(nor: File): Boolean {
        if (nor.length() != a300UpdaterBytes && nor.length() != 16L * 1024 * 1024) return false
        return try {
            RandomAccessFile(nor, "r").use { image ->
                if (image.readInt() != 0xfe0300ea.toInt()) return false
                image.seek(0x60024)
                if (image.readInt() != 0x18286f01) return false
                image.seek(0x160000)
                if (image.readInt() != 0x453dcd28) return false
                image.seek(0)
                val digest = MessageDigest.getInstance("SHA-256")
                val buffer = ByteArray(32 * 1024)
                var remaining = a300UpdaterBytes
                while (remaining > 0) {
                    val length = minOf(remaining, buffer.size.toLong()).toInt()
                    image.readFully(buffer, 0, length)
                    digest.update(buffer, 0, length)
                    remaining -= length
                }
                while (image.filePointer < image.length()) {
                    val length = minOf(image.length() - image.filePointer, buffer.size.toLong()).toInt()
                    image.readFully(buffer, 0, length)
                    if ((0 until length).any { buffer[it] != 0xff.toByte() }) return false
                }
                digest.digest().toHexString() in a300UpdaterHashes
            }
        } catch (_: IOException) {
            false
        }
    }

    private const val COLLIE_CHOOSE = "Choose a complete 16 MiB Sharp SL-5500 NOR image."
    private const val COLLIE_UNAVAILABLE = "The Sharp Zaurus SL-5500 isn't available yet."
    private const val COLLIE_WRONG_DEVICE = "This firmware is for the Sharp Zaurus SL-5500."

    private fun collieImage(file: File): Boolean =
        file.length() == (16L shl 20) && ZaurusImages.collieNor(file.path)

    private val treoArchives = listOf(
        "palm-treo680" to KnownFile("Treo680_2_11_ATT_SDupdater.zip", 19243365L, "fc295cd2f8ad48a705731daa54276f7a4b91a7ca80c959ee08a7f1085b23de6f"),
        "palm-treo680" to KnownFile("Treo680_2_12_ROW_SDupdater.zip", 23895615L, "5551f3672b5ba0df8e4bd7a7f2e8d1f08fdb452d77d336cdd7201f67a75cd1ed"),
        "palm-treo700p" to KnownFile("SprintTreo700pSDUpdate.zip", 17692276L, "1c51bd293b8b5e0ecb5f5c9ad66b8ef7faa32543fddfa25d9881b8660452a280"),
        "palm-treo755p" to KnownFile("Treo755p_1_07_SPNT_SDupdater.zip", 18859886L, "801bc93aca64896d463652a6b020452e7f6b02c13804dfc9001cc7b0d944948c"),
        "palm-centro" to KnownFile("Palm-CentroCDMA.split_.zip", 15647246L, "b1534375edbffbb5fa7ea834ae12042617e9f4aaad482262dbd594cc995bea25"),
        "palm-centro" to KnownFile("Palm-CentroGSM.split_.zip", 15991642L, "c67e0202cd7d86b18231c8ac35555487d16ec1a0e3b3d9bfc4c54acb87c749fa"),
    )
    private fun treoArchive(file: File) = treoArchives.firstOrNull { matches(file, it.second) }?.first

    // Match Nokia9210Firmware.h without loading the whole image to check readiness.
    private fun lindaModel(image: File): String? {
        val size = image.length()
        val id = when (size) {
            12L shl 20 -> "nokia-9210"
            16L shl 20 -> "nokia-9210i"
            else -> return null
        }
        return try {
            RandomAccessFile(image, "r").use { file ->
                file.seek(3)
                if (file.read() != 0xea) return null
                file.seek(size - 0x30000)
                val marker = ByteArray(6)
                file.readFully(marker)
                id.takeIf { marker.contentEquals("\u0000MPPV ".toByteArray()) }
            }
        } catch (_: IOException) {
            null
        }
    }

    fun detect(nor: File): Device? {
        lindaModel(nor)?.let { return Device.byId(it) }
        if (nor.length() == 16384L && FirmwareStore.be300(nor.path, "")) return Device.byId("casio-be300")
        treoArchive(nor)?.let { return Device.byId(it) }
        PalmUpdater.inspect(nor)?.let { return Device.byId(it.id) }
        if (collieImage(nor)) return Device.byId(Device.COLLIE_ID)
        if (a300Stock(nor)) return Device.byId(Device.A300_ID)
        P900FirmwareNative.detect(nor.path)?.let { return Device.byId(it) }
        P900FirmwareNative.detectNokia(nor.path)?.let { return Device.byId(it) }
        NewtonFirmwareNative.device(nor)?.let { return it }
        communicatorDevice(nor)?.let { return it }
        magicCapDevice(nor)?.let { return it }
        nokiaModel(nor)?.let { return Device.byId(it) }
        val jornada = JornadaFirmwareNative.inspect(nor)
        if (jornada != JornadaFirmwareNative.Status.UNRELATED) return jornada.deviceId?.let { Device.byId(it) }
        if (x51vStatus(nor) in setOf(X51vFirmwareNative.Status.ACCEPTED, X51vFirmwareNative.Status.OTHER_FIRMWARE))
            return Device.byId("dell-axim-x51v")
        if (ipaq210Update(nor)) return Device.byId("hp-ipaq-210")
        if (Rx5915FirmwareNative.accepted(nor.path, true)) return Device.byId("hp-ipaq-rx5915")
        clieHheImage(nor)?.let { return it.device }
        if (DeviceEmulator.identify(nor, other = true) != null) return Device.byId(DeviceEmulator.ID)
        if (siboFirmware.values.any { it.bytes == nor.length() }) {
            val hash = sha256(nor)
            siboFirmware.entries.firstOrNull { it.value.bytes == nor.length() && it.value.sha256 == hash }?.let { return Device.byId(it.key) }
        }
        if (TreoFirmware.updater(nor)) return Device.byId("palm-treo650")
        if (hp360lxRom(nor)) return Device.shown.firstOrNull { it.hp360lx }
        if (z22Nand(nor)) return Device.byId("palm-z22")
        if (h4350ImageError(nor) == null) return Device.byId(Device.H4350_ID)
        when (val kind = try { epocRom(nor) } catch (e: IOException) { return null }) {
            EpocRom.REVO -> return Device.byId(EPOC_REVO)
            EpocRom.SIXTEEN -> return Device.byId(EPOC_618C)
            EpocRom.GEOFOX, EpocRom.OSARIS, EpocRom.SERIES_5, EpocRom.SERIES_5_EARLY_REPAIRED, EpocRom.SERIES_5MX, EpocRom.MC218, EpocRom.SERIES_5MX_PRO, EpocRom.SERIES_7, EpocRom.NET_BOOK, EpocRom.NET_PAD ->
                return Device.shown.firstOrNull { takesEpocRom(it, kind) }
            EpocRom.SERIES_5_EARLY, EpocRom.SERIES_7_PATCH -> return null
            EpocRom.NONE -> {}
        }
        val info = try { inspect(nor) } catch (e: IOException) { return null }
        info.device?.let { return it }
        val rom = try { inspectRom68k(nor) } catch (e: IOException) { return null }
        if (rom.hasHeader) return rom.device
        return Device.entries.firstOrNull { it.detectKind == 1 && nor.length() == it.norSize }
    }

    const val NOT_DETECTED = "Frond can't tell which device this firmware is for. Choose the device."

    // The EPOC ROM header follows deviceProfileEpocRom5.
    enum class EpocRom { NONE, REVO, SIXTEEN, SERIES_5MX, MC218, SERIES_5MX_PRO, SERIES_5, SERIES_5_EARLY, SERIES_5_EARLY_REPAIRED, OSARIS, GEOFOX, SERIES_7, SERIES_7_PATCH, NET_BOOK, NET_PAD }
    private const val SERIES_5_EARLY_MESSAGE = "This Series 5 build 113 dump can't start. Its loader code is damaged and Frond only repairs the supported dump."
    private val SERIES_5_BUILD_113 = KnownFile("S5_v1.00(113)_eng.bin", 6L shl 20,
        "37fbd91093dfe80b49d7925da54d945eb1ee5126618aecbdd931c217d46552ce")
    private val SERIES_7_ROM_HASHES = setOf(
        "803c3d8a14c01fa11f4da616508695680415c21d6e6d9af9a9ecc86a296032ba",
        "b9aaf76dac7307e0db4f6180d67c260e2faebbc6eb987f1d621b4c153b605c23",
        "756ea663606334d445fab027ddef521a6bf9bb1f704738c08e51630d82d5a413",
        "8372c3f6ed3f496d0b0bd9dd37f69036c00c8211fa947d524dc17cd02763fc0e",
        "5f49edaba610a0847b81ac7b03c5bc7039f0431b7e880857d742899769b2a142",
        "df24e89155008f172aa6dcb3acdaf958ab156ba1ccbda2306eb4dfac45b3f07e",
    )
    private val SERIES_7_ROM_PATCH = KnownFile("patch.img", (4L shl 20) + 0x100,
        "f29f6455a3673c62a91800db2d45aed071565bb99d12c3dfff468774387e9e5a")
    private val NET_PAD_UPDATER = KnownFile("Netpad.img", 0xbba004,
        "094ca2458b1c63864feeb01b3ead5c9008948830f86da21f5da567cfecc64e5f")
    private val NET_PAD_FLASH_174 = KnownFile("netPad_v1.40(174)_ger.bin", 16L shl 20,
        "ba901d548cabe801033d9827adb1cfb48937bd308b015af1b4968ef8acb84a02")
    private val NET_PAD_FLASH_247 = KnownFile("netPad_v1.75(247)_eng.bin", 16L shl 20,
        "ee5b2aa7090994505ed70d0e500f808f47eea63cbf609609a6390c32ab6454e6")
    private const val EPOC_REVO = "psion-revo"
    private const val EPOC_PLUS = "psion-revo-plus"
    private const val EPOC_618C = "psion-revo-618c"
    fun takesEpocRom(device: Device, rom: EpocRom): Boolean = when (rom) {
        EpocRom.REVO -> device.id == EPOC_REVO || device.id == EPOC_PLUS
        EpocRom.SIXTEEN -> device.id == EPOC_618C
        EpocRom.SERIES_5MX -> device.id == Device.PSION_5MX_ID
        EpocRom.MC218 -> device.id == Device.PSION_MC218_ID
        EpocRom.SERIES_5MX_PRO -> device.psion5mxPro
        EpocRom.SERIES_5, EpocRom.SERIES_5_EARLY_REPAIRED -> device.psionSeries5
        EpocRom.OSARIS -> device.osaris
        EpocRom.GEOFOX -> device.geofox
        EpocRom.SERIES_7 -> device.series7
        EpocRom.NET_BOOK -> device.netBook
        EpocRom.NET_PAD -> device.netPad
        EpocRom.NONE, EpocRom.SERIES_5_EARLY, EpocRom.SERIES_7_PATCH -> false
    }

    fun epocRom(rom: File): EpocRom = RandomAccessFile(rom, "r").use { file ->
        fun read(at: Long, count: Int): ByteArray {
            file.seek(at)
            return ByteArray(count).also { file.readFully(it) }
        }
        val size = file.length()
        if (size >= 4 && (size == psionNetBookBootFlash.bytes ||
                read(0, 4).contentEquals(byteArrayOf(0x50, 0x4b, 0x03, 0x04))) &&
            matchesNetBookImage(rom, psionNetBookBootFlash)) return@use EpocRom.NET_BOOK
        if (size in listOf(12L shl 20, 16L shl 20) &&
            read(0, 4).contentEquals(byteArrayOf(0x3e, 0, 0, 0xea.toByte())) &&
            read(12, 4).contentEquals(byteArrayOf(0x80.toByte(), 0xff.toByte(), 0xbf.toByte(), 0)) &&
            sha256(rom) in SERIES_7_ROM_HASHES) return@use EpocRom.SERIES_7
        if (matches(rom, SERIES_7_ROM_PATCH)) return@use EpocRom.SERIES_7_PATCH
        val netPad = when (size) {
            NET_PAD_UPDATER.bytes -> NET_PAD_UPDATER
            NET_PAD_FLASH_174.bytes -> when (read(0x80, 4).toList()) {
                listOf<Byte>(0x01, 0x28, 0xae.toByte(), 0x00) -> NET_PAD_FLASH_174
                listOf<Byte>(0x01, 0x4b, 0xf7.toByte(), 0x00) -> NET_PAD_FLASH_247
                else -> null
            }
            else -> null
        }
        if (netPad != null && matches(rom, netPad)) return@use EpocRom.NET_PAD
        val kind = epocRom(file.length(), ::read)
        if (kind == EpocRom.SERIES_5_EARLY && matches(rom, SERIES_5_BUILD_113)) EpocRom.SERIES_5_EARLY_REPAIRED else kind
    }

    internal fun epocRom(size: Long, read: (Long, Int) -> ByteArray): EpocRom {
        val revoSize = 8L shl 20
        val mc218Size = 12L shl 20
        val fullSize = 16L shl 20
        // The Series 5mx OEM build 254 holds only its used ROM; its header gives the 16 MiB logical ROM. Padded to
        // 16 MiB it's taken too.
        val build254Size = 0x98e000L
        fun word(at: Long) = read(at, 4).let { b -> b.indices.fold(0L) { v, i -> v or ((b[i].toLong() and 0xff) shl (8 * i)) } }
        if (size == 128L shl 10) {
            return if (word(0) == 0xea000006L && word(4) == 0xea000006L && word(0x18) == 0xea00199bL && word(0x278) == 0xeb0033edL)
                EpocRom.SERIES_5MX_PRO else EpocRom.NONE
        }
        if (size == 6L shl 20) {
            if (word(0) != 0xea00003eL || word(4) != 0L || word(0x8c) != 0x50000000L ||
                word(0x90) != size || word(0x94) !in 0x50000000L until (0x50000000L + size) ||
                word(0x98) != 0x80100000L || word(0x9c) != 0x80000000L || word(0xcc) != 0L)
                return EpocRom.NONE
            val name = "SERIES5 R1".toByteArray(Charsets.US_ASCII)
            return when {
                word(0x80) == 0x00910101L && read(0x7bab8, name.size).contentEquals(name) -> EpocRom.SERIES_5
                word(0x80) == 0x00710001L && read(0x7a454, name.size).contentEquals(name) -> EpocRom.SERIES_5_EARLY
                else -> EpocRom.NONE
            }
        }
        if (size != revoSize && size != mc218Size && size != fullSize && size != build254Size) return EpocRom.NONE
        if (size == revoSize && word(0) == 0xea00003eL && word(4) == 0L && word(0x80) == 0x00d10201L &&
            word(0x84) == 0xfe692c00L && word(0x8c) == 0x50000000L && word(0x90) == size &&
            word(0x94) == 0x50000ca0L && word(0x98) == 0x80000000L && word(0xcc) == 0x50001710L)
            return EpocRom.OSARIS
        if (size == revoSize && word(0) == 0xea00003eL && word(4) == 0L && word(0x80) == 0x00920101L &&
            word(0x84) == 0x2fc43000L && word(0x8c) == 0x50000000L && word(0x90) == size &&
            word(0x94) == 0x50001010L && word(0x98) == 0x80100000L && word(0x9c) == 0x80000000L && word(0xcc) == 0L)
            return EpocRom.GEOFOX
        val logicalSize = if (size == mc218Size || size == build254Size) fullSize else size
        if (word(0) != 0xea00003eL || word(4) != 0xea0003ccL || word(0x8c) != 0x50000000L ||
            word(0x90) != logicalSize) return EpocRom.NONE
        if (size == revoSize) return EpocRom.REVO
        if (size == build254Size)
            return if (word(0x80) == 0x00fe0501L && word(0x84) == 0x5f691000L) EpocRom.SERIES_5MX else EpocRom.NONE
        if (size == mc218Size)
            return if (word(0x80) == 0x01030501L && word(0x84) == 0xba96d000L) EpocRom.MC218 else EpocRom.NONE
        return when (word(0x80)) {
            0x000e0801L -> EpocRom.SIXTEEN
            0x01040501L -> if (word(0x84) == 0xbde61000L) EpocRom.SERIES_5MX else EpocRom.NONE
            0x00fe0501L -> if (word(0x84) == 0x5f691000L) EpocRom.SERIES_5MX else EpocRom.NONE
            else -> EpocRom.NONE
        }
    }

    private fun aOrAn(name: String) = if (name.startsWith("HP") || name.first() in "AEIOUaeiou") "an" else "a"

    // Which device to choose for an EPOC ROM another device was picked for, as the desktop says it.
    private fun fiveMxChoice(id: String): String {
        val device = checkNotNull(Device.byId(id))
        if (device.psion5mxPro) return "This bootloader is for the ${device.label}. Choose ${device.label}."
        return "This is ${aOrAn(device.label)} ${device.label} ROM image. Choose ${device.label}."
    }

    private fun epocChoice(rom: EpocRom): String = when (rom) {
        EpocRom.GEOFOX -> "This is a Geofox One ROM image. Choose Geofox One."
        EpocRom.SERIES_7 -> "This is a Psion Series 7 ROM image. Choose Psion Series 7."
        EpocRom.SERIES_7_PATCH -> "This is a Series 7 ROM patch. Apply it from CompactFlash in the Series 7."
        EpocRom.NET_BOOK -> "This is Psion netBook boot flash. Choose Psion netBook."
        EpocRom.NET_PAD -> "This is a Psion netPad ROM image. Choose Psion netPad."
        EpocRom.OSARIS -> "This is an Oregon Osaris ROM image. Choose Oregon Osaris."
        EpocRom.SERIES_5, EpocRom.SERIES_5_EARLY_REPAIRED -> "This is a Psion Series 5 ROM image. Choose Psion Series 5."
        EpocRom.SERIES_5_EARLY -> SERIES_5_EARLY_MESSAGE
        EpocRom.SIXTEEN -> "This is a Psion Revo 618c ROM image. Choose Psion Revo 618c."
        EpocRom.SERIES_5MX -> fiveMxChoice(Device.PSION_5MX_ID)
        EpocRom.MC218 -> fiveMxChoice(Device.PSION_MC218_ID)
        EpocRom.SERIES_5MX_PRO -> fiveMxChoice(Device.PSION_5MX_PRO_ID)
        else -> "This is a Psion Revo ROM image. Choose Psion Revo or Psion Revo Plus."
    }

    private fun checkEpoc(device: Device, rom: File, nand: File?, unsupported: Unsupported? = null): String? {
        if (!rom.canRead()) return "Couldn't read the ROM image. Choose the file again."
        val kind = try { epocRom(rom) } catch (e: IOException) { return "Couldn't read the ROM image. Choose the file again." }
        return when {
            device.psion5mxPro && kind in listOf(EpocRom.NONE, EpocRom.SERIES_5MX_PRO) && !matches(rom, psionProBootFlash) ->
                "Choose the Series 5mx Pro v1.09 bootloader."
            kind == EpocRom.NONE && device.psionSeries5 -> "This file isn't a Psion Series 5 ROM image. Choose another file."
            kind == EpocRom.SERIES_7_PATCH -> epocChoice(kind)
            kind == EpocRom.NONE && device.netBook -> "Choose the netBook v011 boot flash (nb_bl_v011.bin or netbook.zip)."
            kind == EpocRom.NONE && device.series7 -> "Choose a stock Psion Series 7 ROM (build 754 or 756)."
            kind == EpocRom.NONE && device.netPad -> "Choose the German netPad 1.40(174) ROM or English 1.75(247) updater."
            kind == EpocRom.NONE -> "This file isn't a ${device.label} ROM image. Choose another file."
            kind != EpocRom.NONE && kind != EpocRom.SERIES_5_EARLY && kind != EpocRom.SERIES_5MX_PRO && device.psionRamSizes.isEmpty() && !takesEpocRom(device, kind) && unsupported?.tolerate() == true && nand == null -> null
            !takesEpocRom(device, kind) -> epocChoice(kind)
            nand != null -> "The ${device.label} has no NAND. Leave the NAND image empty."
            else -> null
        }
    }
    const val RX1950_SWAPPED = "That's the OS image. Choose CEBL.nbf as the NOR image for the HP iPAQ rx1950."

    // A 68k ROM's big-endian card header, read like common/device_profile5.h's deviceProfileInspect68kRom5:
    // only the header, so frond-68k still checks the ROM properly when it starts.
    data class Rom68kInfo(val device: Device? = null, val hasHeader: Boolean = false, val visorPlatinumRom: Boolean = false)

    // Card flags: 0x0001 RAM only, 0x0020 runs on the 68EZ328. The IIIx's flash part holds 2 MiB from 0x10c00000.
    private const val ROM68K_EZ_BASE = 0x10c00000L
    private const val ROM68K_MAX_SIZE = 2L shl 20
    private const val DANA_BASE = 0x10000000L
    // VZ ROMs run from 0x10000000 too; the m5xx series has the largest, 4 MiB.
    private const val ROM68K_VZ_MAX_SIZE = 4L shl 20

    fun inspectRom68k(rom: File, devices: List<Device> = Device.entries): Rom68kInfo = RandomAccessFile(rom, "r").use { file ->
        var size = file.length()
        if (size < 0x100) return@use Rom68kInfo()
        val h = ByteArray(0x100)
        file.readFully(h)
        fun be16(at: Int) = ((h[at].toInt() and 0xff) shl 8) or (h[at + 1].toInt() and 0xff)
        fun be32(at: Int) = (be16(at).toLong() shl 16) or be16(at + 2).toLong()
        if (!h.copyOfRange(0x10, 0x19).contentEquals("PalmCard\u0000".toByteArray(Charsets.US_ASCII))) return@use Rom68kInfo()
        if (be32(8) != 0xfeedbeefL) return@use Rom68kInfo()
        val version = be16(0x0c)
        val flags = be16(0x0e)
        val reset = be32(4)
        val cardBytes = be32(0x6c)
        val company = if (version >= 5) be32(0x7e) else 0L
        val hal = if (version >= 5) be32(0x82) else 0L
        val header = Rom68kInfo(hasHeader = true)
        val upstream = upstream68kModel(file, size, h, version, flags)
        if (upstream != null) {
            val profile = devices.firstOrNull { it.id == upstream && it.norSize == size }
                ?: devices.firstOrNull { upstream == "sony-clie-nr70v" && it.id == "sony-clie-nr70" && it.norSize == size }
            return@use Rom68kInfo(profile, true)
        }
        // Keep an unrecognised wireless ROM out of the generic EZ picker.
        if (version == 4 && flags == 0x20 && reset == 0x10c002a2L && size == 0x200000L &&
            cardBytes == 0x4000L && (be32(0x68) and 0xfffffL) == 0x10000L &&
            hasText(file, size, "RAM NetIF".toByteArray(Charsets.US_ASCII))) return@use header
        val handspring = "Handspring, Inc.\u0000".toByteArray(Charsets.US_ASCII)
        if (h.copyOfRange(0x30, 0x30 + handspring.size).contentEquals(handspring)) {
            val id = HandspringRom.identify(rom.path)
            return@use Rom68kInfo(devices.firstOrNull { it.id == id }, true, id == "visor-3.52")
        }
        if (version == 1) {
            val manufacturer = "Palm Computing\u0000".toByteArray(Charsets.US_ASCII)
            if (flags != 0 || size > ROM68K_MAX_SIZE || size % 0x1000 != 0L ||
                reset < ROM68K_EZ_BASE || reset - ROM68K_EZ_BASE >= size ||
                !h.copyOfRange(0x30, 0x30 + manufacturer.size).contentEquals(manufacturer)) return@use header
            val id = when {
                !hasText(file, size, "PADHTAL Library".toByteArray(Charsets.US_ASCII)) -> "pilot-1000"
                hasText(file, size, "Net Library".toByteArray(Charsets.US_ASCII)) -> "pilot-professional"
                else -> "pilot-personal"
            }
            return@use Rom68kInfo(devices.firstOrNull { it.id == id }, true)
        }
        val dana = devices.firstOrNull { it.id == "alphasmart-dana" }
        if (dana != null && version == 5 && company == dana.companyId && hal == dana.halId) {
            // A VZ small card with a second card at 32 KiB and padding after it; flag 0x0040 is the VZ.
            if (flags and 0x0040 == 0 || flags and 0x0001 != 0 || size != dana.norSize ||
                cardBytes < 0x100 || cardBytes > 0x8000 ||
                reset < DANA_BASE || reset - DANA_BASE >= cardBytes) return@use header
            val big = ByteArray(0x100)
            file.seek(0x8000)
            file.readFully(big)
            fun bword(at: Int) = (0 until 4).fold(0L) { v, i -> (v shl 8) or (big[at + i].toLong() and 0xff) }
            val length = bword(0x6c)
            val bigReset = bword(4)
            if (!big.copyOfRange(0x10, 0x19).contentEquals("PalmCard\u0000".toByteArray(Charsets.US_ASCII)) ||
                bword(8) != 0xfeedbeefL || big[0x0c].toInt() != 0 || big[0x0d].toInt() != 5 ||
                big[0x0f].toInt() and 0x40 == 0 || big[0x0f].toInt() and 1 != 0 ||
                bword(0x7e) != company || bword(0x82) != hal ||
                length < 0x100 || length > size - 0x8000 ||
                bigReset < DANA_BASE + 0x8000 || bigReset - DANA_BASE - 0x8000 >= length) return@use header
            return@use Rom68kInfo(dana, true)
        }
        // 0x0040 runs on the 68VZ328: a version 5 header whose company and HAL IDs name the device.
        if (version == 5 && flags and 0x0040 != 0 && flags and 0x0021 == 0) {
            val mirroredT415 = size > ROM68K_VZ_MAX_SIZE
            if (mirroredT415) {
                val t415 = devices.firstOrNull { it.id == "sony-clie-t415" }
                if (size != 2 * ROM68K_VZ_MAX_SIZE || t415 == null ||
                    company != t415.companyId || hal != t415.halId) return@use header
                // The retail T415 dump can contain two copies of its 4 MiB flash.
                val first = ByteArray(0x10000)
                val mirror = ByteArray(first.size)
                var at = 0L
                while (at < ROM68K_VZ_MAX_SIZE) {
                    file.seek(at)
                    file.readFully(first)
                    file.seek(at + ROM68K_VZ_MAX_SIZE)
                    file.readFully(mirror)
                    if (!first.contentEquals(mirror)) return@use header
                    at += first.size
                }
                size = ROM68K_VZ_MAX_SIZE
            }
            if (size % 0x1000 != 0L || cardBytes > size) return@use header
            if (reset < DANA_BASE || reset - DANA_BASE >= size) return@use header
            // A ROM split into a small card and a big one (m515, m130, m520) names its device in the big
            // card's header; the m520's small card carries the m505's IDs.
            var vzCompany = company
            var vzHal = hal
            val bigAt = be32(0x68) - DANA_BASE
            if (bigAt >= cardBytes && bigAt <= size - 0x100) {
                val big = ByteArray(0x100)
                file.seek(bigAt)
                file.readFully(big)
                fun bword(at: Int) = (0 until 4).fold(0L) { v, i -> (v shl 8) or (big[at + i].toLong() and 0xff) }
                if (big.copyOfRange(0x10, 0x19).contentEquals("PalmCard\u0000".toByteArray(Charsets.US_ASCII)) &&
                    bword(8) == 0xfeedbeefL && big[0x0c].toInt() == 0 && big[0x0d].toInt() == 5) {
                    vzCompany = bword(0x7e)
                    vzHal = bword(0x82)
                }
            }
            val device = devices.firstOrNull {
                it.detectKind == 3 && isVzPalm(it) && (!mirroredT415 || it.id == "sony-clie-t415") && it.companyId == vzCompany && it.halId == vzHal
            }
            return@use Rom68kInfo(device, true)
        }
        // The Palm III's ROMs have no EZ, VZ or 0x0080 flag: header version 2, 3 or 5, with its HAL ID from version 5.
        // Symbol's scanner ROMs carry ScanMgr and the Palm VII's carry "RAM NetIF"; the Palm III has neither.
        if ((version == 2 || version == 3 || version == 5) && flags and 0x00e1 == 0) {
            val iii = devices.firstOrNull { it.id == PALM_III } ?: return@use header
            if (version == 5 && (company != iii.companyId || hal != iii.halId)) return@use header
            if (size > ROM68K_MAX_SIZE || size % 0x1000 != 0L || cardBytes > size) return@use header
            if (reset < ROM68K_EZ_BASE || reset - ROM68K_EZ_BASE >= size) return@use header
            if (hasText(file, size, "ScanMgr".toByteArray(Charsets.US_ASCII)) ||
                hasText(file, size, "RAM NetIF".toByteArray(Charsets.US_ASCII))) return@use header
            if (version == 2 && flags == 0 && cardBytes == 0x128000L &&
                hasText(file, size, "16C650A Serial Driver".toByteArray(Charsets.US_ASCII)) &&
                hasText(file, size, "IrSerial Library".toByteArray(Charsets.US_ASCII)))
                return@use Rom68kInfo(devices.firstOrNull { it.id == "pilot-2mb-upgrade" }, true)
            return@use Rom68kInfo(iii, true)
        }
        if (version !in 3..5 || flags and 0x0001 != 0 || flags and 0x0020 == 0) return@use header
        if (size > ROM68K_MAX_SIZE || size % 0x1000 != 0L || cardBytes > size) return@use header
        if (reset < ROM68K_EZ_BASE || reset - ROM68K_EZ_BASE >= size) return@use header
        // The m100 and m105 ROMs have a version 4 header with no HAL ID. Their family is told by the clock
        // database only they carry (as in Cloudpilot), the m100 until the m105 is chosen.
        if (version < 5 && hasText(file, size, "cclkPalmClock".toByteArray(Charsets.US_ASCII)))
            return@use Rom68kInfo(devices.firstOrNull { it.id == "palm-m100" }, true)
        val device = devices.firstOrNull { it.detectKind == 3 && isEz(it) && it.id != PALM_III && (version < 5 || (it.companyId == company && it.halId == hal)) }
        Rom68kInfo(device, true)
    }

    // The upstream fingerprints match core/src/common/upstream_68k_rom.h.
    private fun upstream68kModel(file: RandomAccessFile, size: Long, first: ByteArray, version: Int, flags: Int): String? {
        if (version !in 3..5 || flags and 1 != 0) return null
        fun word(bytes: ByteArray, at: Int): Long =
            (at until at + 4).fold(0L) { value, n -> (value shl 8) or (bytes[n].toLong() and 255) }
        fun text(bytes: ByteArray, at: Int, value: String): Boolean {
            val name = (value + "\u0000").toByteArray(Charsets.US_ASCII)
            return bytes.copyOfRange(at, at + name.size).contentEquals(name)
        }
        val address = word(first, 0x68) and 0xfffffL
        val second = if (address in first.size.toLong()..size - first.size) {
            val bytes = ByteArray(first.size)
            file.seek(address)
            file.readFully(bytes)
            bytes.takeIf { word(it, 8) == 0xfeedbeefL && text(it, 0x10, "PalmCard") }
        } else null
        val card = second ?: first
        if (word(card, 0x0c) ushr 16 == 5L) {
            when (word(card, 0x7e)) {
                0x736f6e79L -> when (word(card, 0x82)) {
                    0x6e617363L -> return "sony-clie-s320"
                    0x6e617332L -> return "sony-clie-s360"
                    0x7973746eL -> return "sony-clie-n600c"
                    0x66727461L -> return "sony-clie-sl10"
                    0x676c7073L -> return "sony-clie-sj22"
                    0x79736d74L -> {
                        if (second == null) return "sony-clie-n770c"
                        if (version == 4 && flags == 0x20 && address == 0x8000L &&
                            text(first, 0x30, "Sony Corporation US00") && word(first, 4) == 0x100002b6L)
                            return "sony-clie-n710c"
                    }
                    0x6d636e64L -> return "sony-clie-sj33"
                    0x72647764L -> return "sony-clie-nr70v"
                    0x6e706c73L -> return if (word(first, 0x52) == 0xb9072021L) "sony-clie-t650c" else "sony-clie-t675c"
                    0x6d646e61L -> return when (word(first, 0x52)) {
                        0xb81727bfL -> "sony-clie-t600c"
                        0xb82c9c91L -> "sony-clie-t615c"
                        0xb83cef11L -> "sony-clie-t625c"
                        else -> "sony-clie-t6xx"
                    }
                    else -> Unit
                }
                0x6c676e64L -> if (word(card, 0x82) == 0x70313638L) return "legend-p168"
                0x61636572L -> if (word(card, 0x82) == 0x6d6f6d6fL) return "acer-s11"
                0x70616c6dL -> when (word(card, 0x82)) {
                    0x736b7977L -> return "palm-i705"
                    0x61746c63L -> return "palm-tungsten-w"
                    else -> Unit
                }
                else -> Unit
            }
        }
        if (version != 4) return null
        if (second != null && address == 0x10000L && size == 0x200000L &&
            text(card, 0x30, "Palm Computing") && word(first, 4) == 0x10c002a2L &&
            word(first, 0x6c) == 0x4000L && word(card, 0x6c) == 0x1f0000L) {
            return when (word(card, 0x0c)) {
                0x00030010L -> if (flags == 0x10) "palm-vii" else null
                0x00030020L -> if (flags == 0x20) "palm-vii-ez" else null
                0x00040020L -> if (flags == 0x20) "palm-viix" else null
                else -> null
            }
        }
        if (flags == 0x40 && text(card, 0x30, "TRG Products")) return "handera-330"
        if (flags != 0x20) return null
        return when {
            second != null && text(card, 0x30, "TRG Products") -> "trgpro"
            text(card, 0x30, "SONY Corporation0101") -> "sony-clie-s300"
            second == null && address == 0x8000L &&
                ((word(first, 4) == 0x100091d0L && text(first, 0x30, "Sony Corporation US00")) ||
                 (word(first, 4) == 0x10009218L && text(first, 0x30, "Sony Corporation 0000"))) -> "sony-clie-n700c"
            else -> null
        }
    }

    private fun hasText(file: RandomAccessFile, size: Long, text: ByteArray): Boolean {
        val buffer = ByteArray(0x10000 + text.size)
        var at = 0L
        while (at < size) {
            val count = minOf(buffer.size.toLong(), size - at).toInt()
            file.seek(at)
            file.readFully(buffer, 0, count)
            for (i in 0..count - text.size) {
                var j = 0
                while (j < text.size && buffer[i + j] == text[j]) j++
                if (j == text.size) return true
            }
            at += 0x10000
        }
        return false
    }

    // The EZ devices (IIIx, IIIe, IIIxe, V, Vx, m100, m105) share the board and ROM format and the header
    // can't tell them all apart, so any of them takes their ROMs; frond-68k's full check decides. The IIIc
    // (its own HAL ID) takes only its own ROM and no other device takes it.
    private const val IIIC = "palm-iiic"
    private const val PALM_III = "palm-iii"
    private fun isHandspring(device: Device) = device.id == "visor" || device.id.startsWith("visor-") ||
        device.id.startsWith("treo-")
    private val upstream68kIds = setOf(
        "sony-clie-s300", "sony-clie-s320", "sony-clie-s360", "sony-clie-n600c", "sony-clie-n610c",
        "sony-clie-t600c", "sony-clie-t615c", "sony-clie-t625c", "sony-clie-sj22", "sony-clie-sl10",
        "sony-clie-nr70v", "sony-clie-nr70", "sony-clie-t650c", "sony-clie-t675c", "sony-clie-sj33",
        "sony-clie-n700c", "sony-clie-n710c", "sony-clie-n770c",
        "acer-s11", "trgpro", "handera-330", "legend-p168", "palm-vii", "palm-vii-ez", "palm-viix", "palm-i705",
        "palm-tungsten-w",
    )

    private fun isEz(device: Device) = device.cohort == "ez68k-rom" &&
        !device.id.startsWith("pilot-") && !isHandspring(device) && device.id !in upstream68kIds
    // The VZ Palms (m125, m500, WorkPad c500) take a ROM with their company and HAL IDs, so the c500 takes
    // the m500's.
    private fun isVzPalm(device: Device) = device.cohort == "vz68k-rom" &&
        !device.isDana() && !isHandspring(device) && device.id !in upstream68kIds

    // A picked NOR is copied here first, so the device can be found before the import.
    fun picked(context: Context) = File(File(context.filesDir, "firmware"), "picked-nor.bin")

    // Bigger than any NOR the app takes; anything past it is refused while copying. With the rx1950 chosen the
    // limit is the biggest OS .nbf, so one picked as the NOR gets its own message from check().
    // A Z22 NAND of another size is taken with the unsupported setting on, up to twice the chip.
    internal fun pickLimit(device: Device?, anyFirmware: Boolean = false) =
        when {
            device?.linda == true -> device.norSize
            device?.splitFirmware == true -> RitaFirmware.limit(device)
            device?.nokiaN8x0 == true -> NOKIA_N8X0_NAND_BYTES
            device?.nokia770 == true -> NOKIA_770_NAND_BYTES
            device?.ipaq210 == true -> IPAQ210_IMAGE.bytes
            device?.aximX51v == true -> X51V_MAX_IMAGE_BYTES
            device?.rx5915 == true -> RX5915_MAX_IMAGE_BYTES
            device?.collie == true -> device.norSize
            device?.clieSplit == true -> CLIE_HHE_MAX_ARCHIVE
            device?.palmUpdater == true -> PalmUpdater.MAX_BYTES
            device?.rx1950 == true -> RX1950_NBF_MAX
            device == null -> maxOf(DeviceEmulator.MAX_IMAGE_BYTES, NOKIA_N8X0_NAND_BYTES)
            device.deviceEmulator -> DeviceEmulator.MAX_IMAGE_BYTES
            device.nandBoot && anyFirmware -> Z22_NAND_BYTES * 2
            else -> Z22_NAND_BYTES
        }
    // The message for a picked file over pickLimit: the rx1950's NOR is CEBL.nbf, other devices can't be told.
    internal fun tooBig(device: Device?, anyFirmware: Boolean = false) =
        if (device?.linda == true) "Choose the packed NOR image for ${device.label}."
        else if (device?.splitFirmware == true) "Couldn't read the core firmware image."
        else if (device?.nokiaN900 == true) NOKIA_N900_CHOOSE
        else if (device?.nokiaN8x0 == true) NOKIA_N8X0_CHOOSE
        else if (device?.nokia770 == true) NOKIA_770_CHOOSE
        else if (device?.ipaq210 == true) IPAQ210_CHOOSE
        else if (device?.aximX51v == true) X51V_CHOOSE
        else if (device?.rx5915 == true) RX5915_CHOOSE
        else if (device?.collie == true) COLLIE_CHOOSE
        else if (device?.jornada720 == true) JornadaFirmwareNative.CHOOSE_720
        else if (device?.jornada820 == true) JornadaFirmwareNative.CHOOSE_820
        else if (device?.clieSplit == true) CLIE_HHE_CHOOSE
        else if (device?.palmUpdater == true) PalmUpdater.choose(device)
        else if (device?.rx1950 == true && anyFirmware) RX1950_ANY_SIZE
        else if (device?.rx1950 == true) "The NOR image must be CEBL.nbf from HP's WM5 ROM 1.01.00 ENG."
        else if (device?.h4350 == true) H4350_DOC_REQUIRED
        else if (device?.nandBoot == true) "Choose a raw 34,603,008-byte Palm Z22 NAND image with spare bytes."
        else NOT_DETECTED

    // Copies a picked NOR into picked(). Returns an error message or null. Runs off the main thread.
    // For the Zodiac (or when `device` is not chosen yet) Tapwave's Zodiac 1.1 update, the zip or the PRC, is
    // swapped for the ROM it holds; any other file is kept as it is.
    fun pick(context: Context, uri: Uri, device: Device? = null, anyFirmware: Boolean = false): String? {
        val to = picked(context)
        to.parentFile?.mkdirs()
        try {
            val input = context.contentResolver.openInputStream(uri) ?: throw IOException("no stream")
            input.use { i ->
                to.outputStream().use { o ->
                    val buffer = ByteArray(1 shl 20)
                    var total = 0L
                    val limit = pickLimit(device, anyFirmware)
                    while (true) {
                        val n = i.read(buffer)
                        if (n < 0) break
                        total += n
                        if (total > limit) {
                            to.delete()
                            return tooBig(device, anyFirmware)
                        }
                        o.write(buffer, 0, n)
                    }
                }
            }
            if (device?.linda == true || lindaModel(to) != null) return null
            if (treoArchive(to) != null) return null
            if (PalmUpdater.inspect(to) != null) {
                val error = PalmUpdater.rejection(to, device)
                if (error != null) to.delete()
                return error
            }
            if (device?.palmUpdater == true) return null
            val collie = collieImage(to)
            if (collie || device?.collie == true) {
                val error = when {
                    !collie -> COLLIE_CHOOSE
                    device != null && !device.collie -> COLLIE_WRONG_DEVICE
                    Device.byId(Device.COLLIE_ID) == null -> COLLIE_UNAVAILABLE
                    else -> null
                }
                if (error != null) to.delete()
                return error
            }
            Rx5915FirmwareNative.rejection(to.path, device?.rx5915 == true, device == null)?.let {
                to.delete()
                return it
            }
            if (device?.splitFirmware == true) return null
            if (device == null && (P900FirmwareNative.detect(to.path) != null ||
                    P900FirmwareNative.detectNokia(to.path) != null)) return null
            NewtonFirmwareNative.error(to, device?.os == "newton-os", anyFirmware)?.let {
                to.delete()
                return it
            }
            NewtonFirmwareNative.device(to)?.let {
                if (device == null || device.id == it.id) return null
                to.delete()
                return "This Newton firmware is for a different model."
            }
            if (a300Stock(to)) {
                if (device == null || device.a300) return null
                to.delete()
                return "This firmware is for the Sharp Zaurus SL-A300."
            }
            val jornada = JornadaFirmwareNative.inspect(to)
            if (jornada != JornadaFirmwareNative.Status.UNRELATED) {
                val error = jornada.error ?: jornada.deviceId?.let {
                    when {
                        Device.byId(it) == null -> jornadaUnavailable(it)
                        jornada == JornadaFirmwareNative.Status.OTHER_720 && !anyFirmware -> JornadaFirmwareNative.OTHER_720
                        else -> null
                    }
                }
                if (error != null) to.delete()
                return error
            }
            P900FirmwareNative.rejection(to.path, false, device?.rita == true)?.let {
                to.delete()
                return it
            }
            CommunicatorFirmwareNative.rejection(to.path, device?.nokiaGeos == true)?.let {
                to.delete()
                return it
            }
            communicatorDevice(to)?.let {
                val error = when {
                    stagedFirmwareDevices.any { staged -> staged.id == it.id } -> "The ${it.label} isn't supported yet."
                    device != null && device.id != it.id -> "This firmware is for the ${it.label}."
                    else -> null
                }
                if (error != null) to.delete()
                return error
            }
            MagicCapFirmwareNative.rejection(to.path, anyFirmware)?.let {
                to.delete()
                return it
            }
            if (magicCapDevice(to) != null) return null
            when (x51vStatus(to)) {
                X51vFirmwareNative.Status.ACCEPTED -> return null
                X51vFirmwareNative.Status.OTHER_FIRMWARE -> {
                    if (anyFirmware) return null
                    to.delete()
                    return X51V_OTHER
                }
                X51vFirmwareNative.Status.UPDATER -> {
                    to.delete()
                    return X51V_UPDATER
                }
                else -> if (device?.aximX51v == true) {
                    to.delete()
                    return X51V_CHOOSE
                }
            }
            if (device?.ipaq210 == true && startsWith(to, RAR_MAGIC)) {
                to.delete()
                return IPAQ210_EXTRACT
            }
            val splitRomError = TungstenRom.preparePicked(to, device) { Device.byId(it) != null }
            if (splitRomError != null) {
                to.delete()
                return splitRomError
            }
            if ((device?.zodiac == true || (device == null && !(clieHheZip(to) && ClieHheFirmwareNative.recognised(to)))) && !TreoFirmware.updater(to) &&
                !matchesNetBookImage(to, psionNetBookBootFlash)) {
                val rom = File(to.path + ".rom")
                try {
                    when (val made = ZodiacRom.make(to, rom)) {
                        is ZodiacRom.Result.Made -> if (!rom.renameTo(to)) throw IOException("rename")
                        is ZodiacRom.Result.Failed -> {
                            to.delete()
                            return made.message
                        }
                        is ZodiacRom.Result.NotUpdate -> {}
                    }
                } finally {
                    rom.delete()
                }
            }
            if (to.length() == 6L shl 20 && epocRom(to) == EpocRom.SERIES_5_EARLY) {
                to.delete()
                return SERIES_5_EARLY_MESSAGE
            }
            return null
        } catch (e: Exception) {
            to.delete()
            return "Couldn't read the ${device?.firmwareLabel ?: "firmware image"}."
        }
    }

    private fun mib(bytes: Long) = if (bytes % (1L shl 20) == 0L) "${bytes shr 20} MiB" else "%,d bytes".format(bytes)

    private fun communicatorDevice(file: File): Device? =
        if (file.length() == (4L shl 20)) CommunicatorFirmwareNative.deviceId(file.path)?.let { id ->
            Device.byId(id) ?: stagedFirmwareDevices.firstOrNull { it.id == id }
        } else null

    private fun magicCapDevice(file: File): Device? =
        if (file.length() == (4L shl 20)) MagicCapFirmwareNative.deviceId(file.path)?.let(Device::byId)
        else null

    // The same checks as desktop/FirmwareInput.h: the header names this device and the sizes fit.
    // Returns a message to show, or null when the files are fine. nand is null when none was chosen.
    fun check(device: Device, nor: File, nand: File?, anyFirmware: Boolean = false,
              unsupported: Unsupported? = null, stored: Boolean = false): String? {
        val linda = lindaModel(nor)
        if (device.linda || linda != null) return when {
            !device.linda -> "This firmware is for a Nokia 9210 or 9210i."
            linda != device.id || nand != null -> "Choose only the packed NOR image for ${device.label}."
            else -> null
        }
        if (device.id == "casio-be300") {
            if (nand == null || !FirmwareStore.be300(nor.path, nand.path))
                return "Choose the BE-300 boot ROM and Windows CE 3.0 NAND image."
            return null
        }
        if (device.centro || device.treoSdUpdater) return when {
            treoArchive(nor) != device.id -> "Choose the ${device.firmwareLabel} for ${device.label}."
            device.centro && nand?.let { treoArchive(it) } != "palm-treo680" -> "Choose the Treo 680 SD updater ZIP for the Centro loaders."
            !device.centro && nand != null -> "Choose only the SD updater ZIP."
            else -> null
        }
        if (device.palmUpdater || PalmUpdater.inspect(nor) != null) return PalmUpdater.check(device, nor, nand, unsupported)
        val collie = (device.collie || !stored) && collieImage(nor)
        if (device.collie || collie) return when {
            !collie -> COLLIE_CHOOSE
            !device.collie -> COLLIE_WRONG_DEVICE
            Device.byId(Device.COLLIE_ID) == null -> COLLIE_UNAVAILABLE
            nand != null -> "The Sharp Zaurus SL-5500 takes one firmware image."
            else -> null
        }
        val a300Image = (device.a300 || !stored) && a300Stock(nor)
        if (device.a300 || a300Image) return when {
            !device.a300 -> "This firmware is for the Sharp Zaurus SL-A300."
            !a300Image -> "Choose the stock SL-A300 all.nb0 for Sharp 1.10, 1.20 or 1.50."
            nand != null -> "The Sharp Zaurus SL-A300 takes one NOR image."
            else -> null
        }
        if (device.os == "newton-os") {
            val allowOther = anyFirmware || unsupported?.allowed == true
            NewtonFirmwareNative.error(nor, true, allowOther)?.let { return it }
            if (NewtonFirmwareNative.device(nor)?.id != device.id || nand != null)
                return "Choose a single Newton firmware image for this model."
            if (allowOther && NewtonFirmwareNative.otherFirmware(nor)) unsupported?.tolerate()
            return null
        }
        // Reading a whole image is only worth it for a Jornada or at import: readiness checks pass stored = true.
        val jornada = if (device.jornada || !stored) JornadaFirmwareNative.inspect(nor) else JornadaFirmwareNative.Status.UNRELATED
        if (device.jornada || jornada != JornadaFirmwareNative.Status.UNRELATED) {
            jornada.error?.let { return it }
            val id = jornada.deviceId ?: return if (device.jornada820) {
                JornadaFirmwareNative.CHOOSE_820
            } else JornadaFirmwareNative.CHOOSE_720
            if (id == JornadaFirmwareNative.J820 && !device.jornada820) return "This firmware is for the HP Jornada 820."
            if (id == JornadaFirmwareNative.J720 && !device.jornada720) return "This firmware is for the HP Jornada 720/728."
            if (Device.byId(device.id) == null) return jornadaUnavailable(id)
            if (nand != null) return "This machine takes one firmware image."
            if (jornada == JornadaFirmwareNative.Status.OTHER_720 && unsupported?.tolerate() != true)
                return JornadaFirmwareNative.OTHER_720
            return null
        }
        if (device.rx5915 || !stored && Rx5915FirmwareNative.accepted(nor.path, true)) return when {
            !device.rx5915 -> Rx5915FirmwareNative.rejection(nor.path, false, false)
            nand != null -> "The HP iPAQ rx5915 takes one firmware image."
            else -> Rx5915FirmwareNative.rejection(nor.path, true, false)
        }
        if (!stored) P900FirmwareNative.rejection(nor.path, false, device.rita)?.let { return it }
        if (device.nokiaGeos || !stored) {
            CommunicatorFirmwareNative.rejection(nor.path, device.nokiaGeos)?.let { return it }
            communicatorDevice(nor)?.let {
                if (stagedFirmwareDevices.any { staged -> staged.id == it.id }) return "The ${it.label} isn't supported yet."
                if (device.id != it.id) return "This firmware is for the ${it.label}."
                if (nand != null) return "Choose one Nokia Communicator PDA flash image."
                return null
            }
        }
        val magicCap = magicCapDevice(nor)
        if (magicCap != null || device.cohort == "magic-cap-rom") {
            MagicCapFirmwareNative.rejection(nor.path, anyFirmware || unsupported?.allowed == true)?.let { return it }
            return when {
                magicCap == null -> "Choose a known Magic Cap ROM."
                device != magicCap -> "This firmware is for the ${magicCap.label}."
                nand != null -> "Magic Cap takes one firmware image."
                !stored && MagicCapFirmwareNative.rejection(nor.path, false) != null &&
                    unsupported?.tolerate() != true -> MagicCapFirmwareNative.rejection(nor.path, false)
                else -> null
            }
        }
        val axim = if (stored) X51vFirmwareNative.Status.UNRELATED else x51vStatus(nor)
        val aximDisk = axim == X51vFirmwareNative.Status.ACCEPTED || axim == X51vFirmwareNative.Status.OTHER_FIRMWARE
        if (device.aximX51v || aximDisk || axim == X51vFirmwareNative.Status.UPDATER) return when {
            axim == X51vFirmwareNative.Status.UPDATER -> X51V_UPDATER
            !device.aximX51v -> "This firmware is for the Dell Axim X51v."
            !aximDisk -> X51V_CHOOSE
            nand != null -> "The Dell Axim X51v takes one firmware image."
            axim == X51vFirmwareNative.Status.OTHER_FIRMWARE && unsupported?.tolerate() != true -> X51V_OTHER
            else -> null
        }
        val nokia = nokiaModel(nor)?.let { Device.byId(it) }
        if (device.nokiaN900 || nokia?.nokiaN900 == true) return NOKIA_N900_CHOOSE
        if (device.maemo || nokia != null) return when {
            nokia == null -> if (device.nokia770) NOKIA_770_CHOOSE else NOKIA_N8X0_CHOOSE
            nokia.id != device.id -> "This firmware is for ${nokia.label}. Choose ${nokia.label}."
            nand != null -> if (device.nokia770) "The Nokia 770 takes one NAND image."
                           else "The Nokia N800 and N810 take one OneNAND image."
            else -> null
        }
        val clieImage = clieHheImage(nor)
        if (device.clieSplit || clieImage != null) return when {
            clieImage == null -> CLIE_HHE_CHOOSE
            clieImage.device.id != device.id -> "This firmware is for the ${clieImage.device.label}. Choose ${clieImage.device.label}."
            nand != null -> "This machine takes one firmware archive."
            !clieImage.supported && unsupported?.tolerate() != true ->
                "This Sony CLIÉ archive does not match the supported firmware. Choose the original split ROM ZIP."
            else -> null
        }
        val ipaqUpdate = ipaq210Update(nor)
        if (device.ipaq210 || ipaqUpdate) return when {
            !device.ipaq210 -> "This is an HP iPAQ 210 update. Choose HP iPAQ 210."
            startsWith(nor, RAR_MAGIC) -> IPAQ210_EXTRACT
            !ipaqUpdate -> IPAQ210_CHOOSE
            !matches(nor, IPAQ210_IMAGE) -> IPAQ210_OTHER
            nand != null -> "The HP iPAQ 210 takes one firmware image."
            else -> null
        }
        if (device.treo650) return if (TreoFirmware.valid(nor, nand) || (TreoFirmware.valid(nor, nand, true) && unsupported?.tolerate() == true)) null
            else "Choose a Palm Treo 650 GSM 1.20 or Sprint 1.12 updater."
        if (device.deviceEmulator) return when {
            nand != null -> "Microsoft Device Emulator takes one image."
            DeviceEmulator.identify(nor) == null && !(DeviceEmulator.identify(nor, other = true) != null && unsupported?.tolerate() == true) ->
                "Choose a supported Microsoft Device Emulator image."
            else -> null
        }
        if (device.h4350) {
            if (nand != null) return "The HP iPAQ h4350 takes one DiskOnChip image."
            return h4350ImageError(nor)
        }
        val bootNand = z22Nand(nor)
        if (!bootNand && h4350ImageError(nor) == null) return "This is an HP iPAQ h4350 DiskOnChip image. Choose HP iPAQ h4350."
        // An unsupported ROM still needs the size (and for SIBO the reset jump) of the chosen device's own.
        if (device.nandBoot || bootNand) return when {
            !device.nandBoot -> "This is a Palm Z22 NAND image. Choose Palm Z22."
            !bootNand && !((nor.length() == Z22_NAND_BYTES || z22Header(nor)) && unsupported?.tolerate() == true) -> "Choose a raw 34,603,008-byte Palm Z22 NAND image with spare bytes."
            nand != null -> "The Palm Z22 takes one NAND image."
            else -> null
        }
        if (nand != null && z22Nand(nand)) return "This NAND image is for the Palm Z22."
        if (nand != null && h4350ImageError(nand) == null) return "This DiskOnChip image is for the HP iPAQ h4350."
        val sibo = if (siboFirmware.values.any { it.bytes == nor.length() }) {
            val hash = sha256(nor)
            siboFirmware.entries.firstOrNull { it.value.bytes == nor.length() && it.value.sha256 == hash }?.key
        } else null
        if (device.sibo || sibo != null) return when {
            sibo != device.id && device.sibo && siboLayout(device, nor) && unsupported?.tolerate() == true ->
                if (nand != null) "This machine takes one ROM image." else null
            sibo == null -> "Choose a supported stock Psion SIBO ROM."
            sibo != device.id -> "This is a ${Device.byId(sibo)?.label} ROM."
            nand != null -> "This machine takes one ROM image."
            else -> null
        }
        val hpRom = hp360lxRom(nor)
        if (hpRom || device.hp360lx) return when {
            !device.hp360lx -> "This is an HP 360LX ROM. Choose HP 360LX."
            !hpRom && !(nor.length() in setOf(HP360LX_ROM_BYTES, 32L shl 20) && unsupported?.tolerate() == true) ->
                "Choose a stock Windows CE 2.0 ROM or a full HP 360LX flash dump."
            nand != null -> "The HP 360LX takes one ROM image."
            else -> null
        }
        if (device.epoc) return checkEpoc(device, nor, nand, unsupported.takeUnless { device.psion5mxPro || device.psionRamSizes.isNotEmpty() })
        val epoc = try { epocRom(nor) } catch (e: IOException) { EpocRom.NONE }
        if (epoc != EpocRom.NONE) return epocChoice(epoc)
        if (device.runs68k) return checkRom68k(device, nor, nand, unsupported)
        if (!nor.canRead()) return "Couldn't read the NOR image."
        if (device.rx1950) return checkRx1950(nor, nand, anyFirmware = anyFirmware)
        val rom = try { inspectRom68k(nor) } catch (e: IOException) { return "Couldn't read the NOR image." }
        if (rom.device != null) return "This is ${aOrAn(rom.device.label)} ${rom.device.label} ROM. Choose ${rom.device.label}."
        val header = try { header(nor) } catch (e: IOException) { return "Couldn't read the NOR image." }
        val info = try { inspect(nor, Device.entries + device) } catch (e: IOException) { return "Couldn't read the NOR image." }
        val detected = info.device
        val takesRom = detected == device || (device.zodiac && detected?.zodiac == true)
        if (device.tungstenSlider && (!takesRom || !info.validLayout))
            return "Choose the stock ${device.label} split ROM ZIP."
        // The identity checks below stop at an unsupported ROM when the setting allows it; sizes and layout still apply.
        fun tolerated() = unsupported?.tolerate() == true
        if (rom.hasHeader && !tolerated()) return "This is an unsupported 68k Palm ROM."
        if (detected != null && !takesRom && detected != Device.E2 && detected != Device.ZIRE72 && !tolerated())
            return "This is ${aOrAn(detected.label)} ${detected.label} NOR image. Choose ${detected.label}."
        val norSize = nor.length()
        val nandSize = nand?.length()
        when (device) {
            Device.TX -> {
                if ((header == Header.E2 || header == Header.E2_WRONG_PLACE) && !tolerated())
                    return "This is a Tungsten E2 NOR image. Choose Tungsten E2."
                if ((header == Header.ZIRE72 || header == Header.ZIRE72_BAD_LAYOUT) && !tolerated())
                    return "This is a Zire 72 NOR image. Choose Zire 72."
                if (nand == null) return "Choose a NAND image for the Palm TX."
                if (norSize == device.nandSize && nandSize == device.norSize)
                    return "The NOR and NAND images are the wrong way round."
                if (norSize != device.norSize) return "The Palm TX NOR image must be ${mib(device.norSize)}. This one is ${mib(norSize)}."
                if (nandSize != device.nandSize) return "The Palm TX NAND image must be a raw ${mib(device.nandSize)} file. This one is ${mib(nandSize!!)}."
            }
            Device.E2 -> {
                if (header != Header.E2 && !tolerated()) when (header) {
                    Header.E2 -> {}
                    Header.E2_WRONG_PLACE -> return "This E2 NOR image doesn't have its header at 0x20000."
                    Header.ZIRE72, Header.ZIRE72_BAD_LAYOUT -> return "This is a Zire 72 NOR image. Choose Zire 72."
                    Header.OTHER -> return if (info.device != null) "This is ${aOrAn(info.device.label)} ${info.device.label} NOR image. Choose ${info.device.label}."
                        else "This NOR image isn't for a Tungsten E2."
                    Header.NONE -> return if (norSize == Device.TX.norSize) "This looks like a Palm TX NOR image. Choose a Tungsten E2 one."
                        else "This NOR image has no Tungsten E2 header."
                }
                if (norSize != (info.variant?.norSize ?: device.norSize)) return "Choose an 8 MiB NOR image or a supported de-NVFS image for the Tungsten E2."
                if (nandSize != null && nandSize != device.nandSize)
                    return "The Tungsten E2 NAND image must be a raw ${mib(device.nandSize)} file. This one is ${mib(nandSize)}."
            }
            Device.ZIRE72 -> {
                if (norSize != device.norSize) return "Choose a 14,942,208-byte NOR image for the Zire 72."
                if (header != Header.ZIRE72 && !tolerated()) when (header) {
                    Header.ZIRE72 -> {}
                    Header.ZIRE72_BAD_LAYOUT -> return "This Zire 72 NOR image doesn't have a small card at 0x0 and a big card at 0x20000."
                    Header.NONE -> return "This NOR image has no Zire 72 header. Check the device choice."
                    else -> return "This NOR image is not for a Zire 72."
                }
                if (nand != null) return "The Zire 72 has no NAND. Leave the NAND image empty."
            }
            else -> {
                if (info.device == Device.E2 && !tolerated()) return "This is a Tungsten E2 NOR image. Choose Tungsten E2."
                if (norSize != device.norSize) return "The ${device.label} NOR image must be ${mib(device.norSize)}."
                if (device.detectKind == 0 && !takesRom && !tolerated()) return "This NOR image has no ${device.label} header."
                if (!info.validLayout) return "This ${device.label} NOR image has an invalid card layout."
                if (!device.hasNand && nand != null) return "This device has no NAND. Leave the NAND image empty."
                if (device.nandRequired && nand == null) return "Choose a NAND image for the ${device.label}."
                if (nand != null && nandSize != device.nandSize) return "The ${device.label} NAND image must be a raw ${mib(device.nandSize)} file."
            }
        }
        return null
    }

    // A 68k device takes one ROM file and no NAND, as in desktop/FirmwareInput.h.
    private fun checkRom68k(device: Device, rom: File, nand: File?, unsupported: Unsupported? = null): String? {
        if (!rom.canRead()) return "Couldn't read the ROM image. Choose the file again."
        val info = try { inspectRom68k(rom, Device.entries + device) } catch (e: IOException) { return "Couldn't read the ROM image. Choose the file again." }
        if (!info.hasHeader) return "This file isn't a ${device.label} ROM."
        if (info.visorPlatinumRom) return "Choose an original Handspring Visor ROM or a full Visor Platinum dump."
        if (info.device == null) {
            if (unsupported?.tolerate() != true) return "This ROM isn't one the ${device.label} can run."
            return if (nand != null) "The ${device.label} has no NAND. Leave the NAND image empty." else null
        }
        // The Dana Wireless runs the Dana's ROM, whose header still says Dana.
        val danaRom = device.id == "alphasmart-dana-wireless" && info.device.id == "alphasmart-dana"
        val clieSharedRom = (device.id == "sony-clie-n610c" && info.device.id == "sony-clie-n600c") ||
            (device.id == "sony-clie-nr70" && info.device.id == "sony-clie-nr70v")
        val ezRom = isEz(device) && isEz(info.device) && device.id != IIIC && info.device.id != IIIC &&
            device.id != PALM_III && info.device.id != PALM_III
        val vzRom = isVzPalm(device) && isVzPalm(info.device) &&
            device.companyId == info.device.companyId && device.halId == info.device.halId
        val pilotRom = device.id == "pilot-5000" && info.device.id == "pilot-1000"
        val gordonRom = device.id == "pilot-original-2mb-upgrade" && info.device.id == "pilot-2mb-upgrade"
        val visorRom = (device.id == "visor" && info.device.id == "visor-deluxe") ||
            (device.id == "visor-pro" && info.device.id == "visor-neo")
        val treo180 = listOf("treo-180", "treo-180g")
        val treoRom = device.id in treo180 && info.device.id in treo180
        if (info.device != device && !danaRom && !clieSharedRom && !ezRom && !vzRom && !pilotRom && !gordonRom &&
            !visorRom && !treoRom && unsupported?.tolerate() != true)
            return "This is ${aOrAn(info.device.label)} ${info.device.label} ROM. Choose ${info.device.label}."
        if (nand != null) return "The ${device.label} has no NAND. Leave the NAND image empty."
        return null
    }

    // Puts back a firmware file left as *.old by an import that was stopped between its renames.
    // All or nothing per device: when any file with an .old is missing, the import was stopped, so the
    // new files go and every .old comes back. Otherwise the import finished and the .old files go.
    fun recover(context: Context) = synchronized(lock) {
        for (device in Device.shown) recover(listOf(primaryFirmware(context, device), nand(context, device)))
    }

    internal fun recover(targets: List<File>) = FirmwareStore.recover(targets.map { it.path }.toTypedArray())

    // Held by import and recover so one can't run in the middle of the other.
    private val lock = Any()

    // Puts the picked NOR (see pick) and NAND into app storage. Checks them first and keeps the old
    // ones on any error. Returns an error message, or null when the new firmware is in place. Runs off
    // the main thread.
    // With anyFirmware on for the rx1950 and no NOR chosen (norChosen false), the stored one stays.
    // A NOR that was chosen but failed to load blocks the import.
    // anyFirmware is the "Allow unsupported ROMs" setting; unsupported.used says the ROM got in only because of it.
    fun import(context: Context, device: Device, nandUri: Uri?, anyFirmware: Boolean = false, norChosen: Boolean? = null,
               unsupported: Unsupported = Unsupported(anyFirmware)): String? = synchronized(lock) {
        if (device.treo650) {
            // Only an updater that isn't a stock one lands in "other", decided from the import's own read.
            val error = TreoFirmware.install(context, picked(context), unsupported.allowed)
            if (error == null && TreoFirmware.current(context) == TreoFirmware.other) unsupported.tolerate()
            return error
        }
        if (device.deviceEmulator) return DeviceEmulator.install(folder(context, device), picked(context), unsupported)
        return importLocked(context, device, picked(context), nandUri, anyFirmware, norChosen, unsupported)
    }

    private fun importLocked(context: Context, device: Device, pickedNor: File, nandUri: Uri?, setting: Boolean = false, norChosen: Boolean? = null,
                             unsupported: Unsupported = Unsupported(setting)): String? {
        val anyFirmware = setting && device.rx1950
        val folder = folder(context, device)
        folder.mkdirs()
        if (!recover(listOf(primaryFirmware(context, device), nand(context, device))))
            return "Couldn't restore the previous firmware."
        val newNor = File(primaryFirmware(context, device).path + ".new")
        val newNand = File(folder, "nand.bin.new")
        try {
            val keepNor = anyFirmware && !(norChosen ?: pickedNor.isFile)
            if (keepNor && !primaryFirmware(context, device).isFile) return RX1950_ANY_NO_NOR
            if (!keepNor && !pickedNor.isFile) return "Couldn't read the ${device.firmwareLabel}."
            // A copy, so the pick stays for another try after an error.
            if (!keepNor && !copyFile(pickedNor, newNor)) return "Couldn't read the ${device.firmwareLabel}."
            if (nandUri != null && !copy(context, nandUri, newNand)) return "Couldn't read the NAND image."
            check(device, if (keepNor) primaryFirmware(context, device) else newNor, if (nandUri != null) newNand else null, anyFirmware, unsupported)?.let { return it }
            val marker = if (device.rx1950) anyFirmware else unsupported.used
            if (!FirmwareStore.install(device.id, folder.path, keepNor, nandUri != null, marker))
                return "Couldn't save the firmware."
            pickedNor.delete()
            return null
        } finally {
            newNor.delete()
            newNand.delete()
        }
    }

    private fun copyFile(from: File, to: File): Boolean = try {
        from.copyTo(to, overwrite = true)
        true
    } catch (e: IOException) {
        to.delete()
        false
    }

    // Resolve once at machine start. Saved machines use their embedded NOR, including older named sessions.
    fun runningDevice(device: Device, session: File?, nor: File): Device {
        if (device.id == "apple-emate300") {
            val diagnostics = if (session != null && (session.isFile || session.isDirectory)) {
                Sessions.emateDiagnostics(session, device)
            } else {
                nor.isFile && NewtonFirmwareNative.otherFirmware(nor)
            }
            return device.copy(emateDiagnostics = diagnostics)
        }
        if (device.firmwareVariants.none { !it.powerSupported }) return device
        val info = try {
            if (session != null && (session.isFile || session.isDirectory)) Sessions.firmwareInfo(session, device)
            else if (nor.length() in (device.firmwareVariants.map { it.norSize } + device.norSize))
                inspect(nor, listOf(device)).takeIf { it.validLayout && (nor.length() == device.norSize || it.variant != null) }
            else null
        } catch (e: Exception) { null }
        return if (info?.device?.id == device.id) device.withFirmware(info.variant) else device.unresolvedFirmware()
    }

    // Whether the core accepts low-latency audio: the device has a qualified NOR and the one it runs
    // (inside a saved session, else the installed one) matches. Reads the NOR, so not on the UI thread.
    fun fastAudioQualified(device: Device, session: File?, nor: File): Boolean {
        if (device.id == "sony-clie-tg50") return false
        val fingerprints = listOfNotNull(device.fastAudioNorMd5) + device.firmwareVariants.mapNotNull { it.fastAudioNorMd5 }
        if (fingerprints.isEmpty()) return false
        val md5 = if (session != null && (session.isFile || session.isDirectory)) Sessions.norMd5(session, (device.firmwareVariants.map { it.norSize } + device.norSize).toSet()) else md5(nor)
        return md5 != null && md5 in fingerprints
    }

    fun md5(file: File): String? = digest(file, "MD5")

    private fun digest(file: File, algorithm: String): String? = try {
        val digest = java.security.MessageDigest.getInstance(algorithm)
        file.inputStream().use { input ->
            val buffer = ByteArray(1 shl 20)
            while (true) {
                val n = input.read(buffer)
                if (n < 0) break
                digest.update(buffer, 0, n)
            }
        }
        digest.digest().joinToString("") { "%02x".format(it) }
    } catch (e: IOException) {
        null
    }

    fun copy(context: Context, uri: Uri, to: File): Boolean = try {
        val input = context.contentResolver.openInputStream(uri) ?: throw IOException("no stream")
        input.use { i -> to.outputStream().use { o -> i.copyTo(o, 1 shl 20) } }
        true
    } catch (e: Exception) {
        to.delete()
        false
    }
}
