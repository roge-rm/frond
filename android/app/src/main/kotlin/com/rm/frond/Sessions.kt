package com.rm.frond

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.util.UUID
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

// A saved Palm in files/sessions/<id>/. The core saves to the .frond sessionFile finds there,
// or <id>.frond when there's none yet; <id>.json in that folder holds its name, device and
// times. A session that hasn't been saved yet starts from the device's firmware. An old one was saved by an earlier Frond (a numbered
// session file or a device name this version doesn't know, then device is null); it can
// only be deleted.
data class Session(
    val id: String,
    val name: String,
    val device: Device?,
    val created: Long,
    val used: Long,
    val folder: File,
    val old: Boolean = false,
    val settings: MachineSettings = MachineSettings(),
) {
    // Looked up each time, as the first save names the file.
    val file: File get() = sessionPathIn(folder)
    val saved: Boolean get() = file.isFile
    val savedAt: Long get() = file.lastModified()
    val size: Long get() = packableSize(folder, device = device)
}

object Sessions {
    // SessionFile5's magic and newest version, in common/session/session_file5.cpp. Version 6 is the
    // first to name the device; earlier ones are refused. Versions 7 to 9 are readable here.
    private const val MAGIC = 0x19800819L
    private const val VERSION = 9L
    private const val FIRST_NAMED_VERSION = 6L
    private const val DEVICE_NAME_SIZE = 32

    fun folder(context: Context) = File(context.filesDir, "sessions").also { it.mkdirs() }
    fun machine(context: Context, id: String) = File(folder(context), id)

    private fun meta(context: Context, id: String) = File(machine(context, id), "$id.json")
    // Where Android puts a session file it creates (imports, migration, recovery).
    private fun data(context: Context, id: String) = File(machine(context, id), "session.frond")

    fun list(context: Context): List<Session> {
        removeStaleSaves(context)
        migrate(context)
        return folder(context).listFiles { f -> f.isDirectory }.orEmpty()
            .mapNotNull { read(context, it.name) }
            .sortedByDescending { maxOf(it.used, if (it.saved) it.savedAt else 0L) }
    }

    // Loose <id>.frond + <id>.json become sessions/<id>/session.frond and <id>.json.
    private fun migrate(context: Context) {
        val root = folder(context)
        root.listFiles { f -> f.isFile && f.name.endsWith(".json") }.orEmpty().forEach { json ->
            val id = json.name.removeSuffix(".json")
            if (id.isEmpty() || id.startsWith(".")) return@forEach
            val dest = File(root, id)
            dest.mkdirs()
            File(root, "$id.frond").takeIf { it.isFile && sessionFile(dest) == null }?.let { it.renameTo(File(dest, "session.frond")) }
            val target = File(dest, json.name)
            if (json.canonicalFile != target.canonicalFile) json.renameTo(target)
        }
        root.listFiles { f -> f.isFile && f.name.endsWith(".frond") && !ignoredName(f.name) }.orEmpty().forEach { frond ->
            val id = frond.name.removeSuffix(".frond")
            if (id.isEmpty()) return@forEach
            val dest = File(root, id)
            dest.mkdirs()
            if (sessionFile(dest) == null) frond.renameTo(File(dest, "session.frond"))
        }
    }

    private fun removeStaleSaves(context: Context) = removeStaleTemps(folder(context), System.currentTimeMillis())

    // Reads a named SessionFile5 and inflates as far as its embedded NOR.
    // metadata, if given, gets the session's metadata records before read runs.
    private fun <T> withNor(file: File, device: Device? = null, supportedSizes: Set<Long>? = null,
                            metadata: java.io.ByteArrayOutputStream? = null,
                            read: (java.io.InputStream, Long) -> T?): T? = try {
        val frond = if (file.isDirectory) sessionFile(file) ?: return null else file
        val offset = if (DanaSession.wrapped(frond)) DanaSession.inspect(frond)?.offset ?: return null else 0L
        java.io.DataInputStream(java.io.BufferedInputStream(frond.inputStream())).use { input ->
            var wrapperLeft = offset
            while (wrapperLeft > 0) { val n = input.skip(wrapperLeft); if (n <= 0) return null; wrapperLeft -= n }
            fun read32(): Long {
                val b = ByteArray(4)
                input.readFully(b)
                return (b[0].toLong() and 0xff) or ((b[1].toLong() and 0xff) shl 8) or
                    ((b[2].toLong() and 0xff) shl 16) or ((b[3].toLong() and 0xff) shl 24)
            }
            fun read64(): Long {
                val lo = read32()
                val hi = read32()
                return lo or (hi shl 32)
            }
            if (read32() != MAGIC) return null
            val version = read32()
            if (version !in FIRST_NAMED_VERSION..VERSION) return null
            val name = ByteArray(DEVICE_NAME_SIZE).also { input.readFully(it) }
            if (device != null && String(name, Charsets.US_ASCII).substringBefore('\u0000') != device.id) return null
            read32(); read32() // display mode, RAM size
            val metadataSize: Long
            val norSize: Long
            val otherSizes: List<Long>
            if (version >= 7L) {
                metadataSize = read64()
                norSize = read64()
                otherSizes = List(3) { read64() } // NAND, memory, savestate
                val mediaCount = read32()
                if (mediaCount > 3) return null
                val mediaBytes = mediaCount * (if (version == 7L) 92L else 100L)
                var descriptors = mediaBytes
                while (descriptors > 0) {
                    val skipped = input.skip(descriptors)
                    if (skipped <= 0) return null
                    descriptors -= skipped
                }
            } else {
                metadataSize = read32()
                norSize = read32()
                otherSizes = List(4) { read32() } // NAND, memory, savestate, SD
                if (otherSizes.last() > (128L shl 20) || otherSizes.last() % 512L != 0L) return null
            }
            val sizes = listOf(metadataSize, norSize) + otherSizes
            val maximum = 512L shl 20 // SessionFile5's maximum inflated payload.
            if (sizes.any { it < 0 || it > maximum } || sizes.sum() > maximum ||
                metadataSize > (1L shl 20) || norSize <= 0 ||
                (supportedSizes != null && norSize !in supportedSizes)) return null
            // Reading a prefix cannot consume an unbounded series of empty deflate blocks.
            val compressed = object : java.io.FilterInputStream(input) {
                var left = 2 * (metadataSize + norSize) + 65536
                override fun read(): Int {
                    if (left <= 0) return -1
                    return super.read().also { if (it >= 0) left-- }
                }
                override fun read(bytes: ByteArray, offset: Int, count: Int): Int {
                    if (left <= 0) return -1
                    return input.read(bytes, offset, minOf(count.toLong(), left).toInt()).also { if (it > 0) left -= it }
                }
            }
            val inflater = java.util.zip.Inflater()
            try {
                val inflated = java.util.zip.InflaterInputStream(compressed, inflater, 1 shl 16)
                val buffer = ByteArray(1 shl 16)
                var skip = metadataSize
                while (skip > 0) {
                    val n = inflated.read(buffer, 0, minOf(skip, buffer.size.toLong()).toInt())
                    if (n < 0) return null
                    metadata?.write(buffer, 0, n)
                    skip -= n
                }
                read(inflated, norSize)
            } finally {
                inflater.end()
            }
        }
    } catch (e: Exception) {
        null
    }

    // folder: the installed images, for one with no profile that this process hasn't read yet.
    internal fun deviceEmulatorImage(file: File, folder: File? = null): DeviceEmulator.Image? =
        withNor(file, device = Device.byId(DeviceEmulator.ID)) { input, size ->
            if (size > DeviceEmulator.MAX_IMAGE_BYTES) return@withNor null
            val digest = java.security.MessageDigest.getInstance("SHA-256")
            val buffer = ByteArray(65536)
            var left = size
            while (left > 0) {
                val count = input.read(buffer, 0, minOf(left, buffer.size.toLong()).toInt())
                if (count <= 0) return@withNor null
                digest.update(buffer, 0, count)
                left -= count
            }
            val hash = digest.digest().joinToString("") { "%02x".format(it.toInt() and 255) }
            DeviceEmulator.lookupHash(hash) ?: DeviceEmulator.lookup("other-" + hash.take(16), folder)
        }

    // A machine made on other firmware has the session's "any-firmware" record (core MachineSession.h) and is
    // TreoFirmware.other, even with a stock IPL; old sessions without the record go by the IPL.
    internal fun treoVariant(file: File): TreoFirmware.Variant? {
        val metadata = java.io.ByteArrayOutputStream()
        return withNor(file, supportedSizes = setOf(2048L), metadata = metadata) { input, _ ->
            val ipl = ByteArray(2048)
            java.io.DataInputStream(input).readFully(ipl)
            if ("any-firmware" in metadata.toString(Charsets.US_ASCII.name()).split('\n')) TreoFirmware.other
            else TreoFirmware.identify(ipl)
        }
    }

    internal fun emateDiagnostics(file: File, device: Device): Boolean {
        val metadata = java.io.ByteArrayOutputStream()
        return withNor(file, device, setOf(device.norSize), metadata) { _, _ ->
            "any-firmware" in metadata.toString(Charsets.US_ASCII.name()).lineSequence()
        } == true
    }

    // The rx5915's Language setting as a saved session has it ("rom-language english", core MachineSession.h), or "" for
    // the ROM's own.
    internal fun romLanguage(file: File, device: Device): String {
        if (!device.rx5915) return ""
        val metadata = java.io.ByteArrayOutputStream()
        return withNor(file, device, metadata = metadata) { _, _ ->
            "english".takeIf { "rom-language $it" in metadata.toString(Charsets.US_ASCII.name()).lineSequence() }
        }.orEmpty()
    }

    fun norMd5(file: File, supportedSizes: Set<Long>? = null): String? = withNor(file, supportedSizes = supportedSizes) { input, size ->
        val digest = java.security.MessageDigest.getInstance("MD5")
        val buffer = ByteArray(1 shl 16)
        var left = size
        while (left > 0) {
            val count = input.read(buffer, 0, minOf(left, buffer.size.toLong()).toInt())
            if (count < 0) return@withNor null
            digest.update(buffer, 0, count)
            left -= count
        }
        digest.digest().joinToString("") { "%02x".format(it) }
    }

    internal fun firmwareInfo(file: File, device: Device): Firmware.NorInfo? =
        withNor(file, device, (device.firmwareVariants.map { it.norSize } + device.norSize).toSet()) { input, size ->
            val end = (device.firmwareVariants.map { it.headerOffset } + device.headerOffset).max() + 0x100
            if (end > size || end > (1L shl 20)) return@withNor null
            val prefix = ByteArray(end.toInt())
            java.io.DataInputStream(input).readFully(prefix)
            Firmware.inspect(size, listOf(device)) { at, count ->
                if (at < 0 || at > prefix.size - count) null else prefix.copyOfRange(at.toInt(), at.toInt() + count)
            }.takeIf { it.validLayout && (size == device.norSize || it.variant != null) }
        }

    fun read(context: Context, id: String): Session? = try {
        // An empty id would name the sessions folder itself.
        if (id.isEmpty()) return null
        val jsonFile = meta(context, id)
        if (!jsonFile.isFile) return null
        val json = SessionMetadata.read(jsonFile) {
            val device = Device.byId(JSONObject(meta(context, id).readText()).optString("device"))
            Settings.legacyMachine(context, device).copy(engine = device?.defaultEngine ?: Engine.EXACT)
        }
        val folder = machine(context, id)
        val file = sessionPathIn(folder)
        val device = Device.byId(json.getString("device"))?.takeIf { file.isFile || it in Device.shown }
        val old = device == null || (file.isFile && (header(file)?.version ?: 0L) < FIRST_NAMED_VERSION)
        Session(id, json.getString("name"), device, json.getLong("created"), json.optLong("used"), folder, old,
            MachineSettings.from(json.optJSONObject("settings"), device?.let { MachineSettings.defaults(it) } ?: MachineSettings()))
    } catch (e: Exception) {
        null
    }

    private fun write(context: Context, s: Session, controls: String? = null) {
        val device = s.device ?: throw IOException("old session")
        machine(context, s.id).mkdirs()
        val json = JSONObject()
            .put("name", s.name).put("device", device.id)
            .put("created", s.created).put("used", s.used).put("settings", s.settings.json())
        if (controls != null) json.put(ControllerMap.MACHINE_KEY, controls)
        SessionMetadata.write(meta(context, s.id), json)
    }

    // "Palm TX", then "Palm TX 2" and so on.
    fun freeName(context: Context, base: String): String {
        return MachineStore.freeName(base, false, list(context).map { it.name }.toTypedArray())
    }

    fun create(context: Context, device: Device, name: String = freeName(context, device.label), settings: MachineSettings = MachineSettings.defaults(device)): Session {
        val id = UUID.randomUUID().toString()
        val now = System.currentTimeMillis()
        val dest = machine(context, id)
        if (!MachineStore.reserve(folder(context).path, id)) throw IOException("Couldn't create the machine folder.")
        try {
            return Session(id, name, device, now, 0L, dest, settings = settings).also { write(context, it) }
        } finally {
            if (!meta(context, id).isFile) dest.deleteRecursively()
        }
    }

    internal fun createZaurus(context: Context, device: Device, settings: MachineSettings, picks: ZaurusImages.Picks,
                              cancelled: () -> Boolean, progress: (Long, Long) -> Unit): Session =
        createWithImages(context, device, settings, listOf(ZaurusImages.NAND, ZaurusImages.CF, ZaurusImages.PROM), cancelled) {
            ZaurusImages.stage(context.contentResolver, device, picks, it, cancelled, progress)
        }

    internal fun createPsionBoot(context: Context, device: Device, settings: MachineSettings, pick: PsionProImages.Pick,
                                cancelled: () -> Boolean, progress: (Long, Long) -> Unit): Session =
        createWithImages(context, device, settings, if (device.netBook) buildList {
            add(PsionProImages.Source.OS_IMAGE.file)
            if (pick.existingCf != null) add(PsionProImages.Source.BOOT_CARD.file)
        } else listOf(pick.source.file), cancelled) {
            PsionProImages.stage(context.contentResolver, pick, it, cancelled, progress, device.netBook)
        }

    internal fun createNokiaGeosMmc(context: Context, device: Device, settings: MachineSettings, uri: Uri,
                                    cancelled: () -> Boolean, progress: (Long, Long) -> Unit): Session =
        createWithImages(context, device, settings, listOf(NokiaGeosMmc.IMAGE), cancelled) {
            NokiaGeosMmc.stage(context.contentResolver, uri, it, cancelled, progress)
        }

    internal fun createSibo(context: Context, device: Device, settings: MachineSettings,
                            picks: SiboAccessories.Picks, cancelled: () -> Boolean): Session =
        createWithImages(context, device, settings, listOf("cards"), cancelled) {
            if (picks.fax != null && settings.siboRamKib == 256) throw IOException("3Fax requires at least 512 KiB of RAM.")
            SiboAccessories.stage(context.contentResolver, picks.forDevice(device), File(it, "cards"))
        }

    private fun createWithImages(context: Context, device: Device, settings: MachineSettings, images: List<String>,
                                 cancelled: () -> Boolean, stage: (File) -> Unit): Session {
        val id = UUID.randomUUID().toString()
        val dest = machine(context, id)
        val staged = File(dest, ".import.part")
        if (!MachineStore.reserve(folder(context).path, id)) throw IOException("Couldn't create the machine folder.")
        activeImports.add(id)
        try {
            if (!staged.mkdir()) throw IOException("Couldn't create the machine folder.")
            stage(staged)
            if (cancelled()) throw kotlinx.coroutines.CancellationException()
            val present = images.filter { File(staged, it).exists() }.toTypedArray()
            if (!MachineStore.publish(staged.path, dest.path, present))
                throw IOException("Couldn't move the images into the machine folder.")
            val session = Session(id, freeName(context, device.label), device, System.currentTimeMillis(), 0L, dest, settings = settings)
            if (cancelled()) throw kotlinx.coroutines.CancellationException()
            write(context, session)
            return session
        } finally {
            if (!meta(context, id).isFile) dest.deleteRecursively()
            else staged.deleteRecursively()
            activeImports.remove(id)
        }
    }

    // Copies the machine under a new id and the next free numbered name, with its card as `choice`
    // says. Blocks; run it off the main thread. Returns an error message or null (COPY_CANCELLED when
    // cancelled). The copy is deleted if it fails.
    fun duplicate(context: Context, s: Session, cancelled: () -> Boolean = { false }, choice: CardChoice = CardChoice.COPY): String? {
        val device = s.device
        if (s.old || device == null) return "This machine was saved by an older Frond."
        val id = UUID.randomUUID().toString()
        val dest = machine(context, id)
        val name = copyName(s.name, list(context).map { it.name }.toSet())
        activeImports.add(id)
        try {
            val lock = Cards.tryRunLock(s.folder) ?: return "Stop ${s.name} first."
            lock.use {
                if (device.separateCompactFlash) prepareCompactFlashCopy(s)?.let { return it }
                if (device.lifeDrive && s.saved) ZaurusImages.lifeDriveError(s.folder)?.let { return it }
                val error = duplicateMachine(folder(context), s.folder, dest, cancelled, choice, device)
                if (error != null) return error
                return try {
                    write(context, Session(id, name, device, System.currentTimeMillis(), System.currentTimeMillis(), dest, settings = s.settings))
                    controllerMap(context, s.id) { null }?.let { setControllerMap(context, id, it) }
                    File(dest, COPY_PART).delete()
                    null
                } catch (e: Exception) {
                    dropDuplicate(folder(context), dest)
                    "Couldn't duplicate the session."
                }
            }
        } finally {
            activeImports.remove(id)
        }
    }

    fun rename(context: Context, s: Session, name: String) = SessionMetadata.update(meta(context, s.id)) {
        if (name.isNotBlank()) it.put("name", name.trim())
    }

    fun markUsed(context: Context, s: Session) = SessionMetadata.update(meta(context, s.id)) {
        it.put("used", System.currentTimeMillis())
    }

    fun updateSettings(context: Context, id: String, change: (MachineSettings) -> MachineSettings) {
        val device = (read(context, id) ?: throw IOException("session no longer exists")).device
        SessionMetadata.update(meta(context, id)) { json ->
            json.put("settings", change(MachineSettings.from(json.optJSONObject("settings"), device?.let { MachineSettings.defaults(it) } ?: MachineSettings())).json())
        }
    }

    // The machine's controller map text (ControllerMap.encode), or null for the defaults. A machine
    // without one takes `typeMap` once (ControllerMap.migrateMap). Null for a machine that's gone.
    fun controllerMap(context: Context, id: String, typeMap: () -> String?): String? = try {
        val file = meta(context, id)
        if (id.isEmpty() || !file.isFile) null
        else SessionMetadata.locked(file) {
            val json = JSONObject(file.readText())
            val (text, changed) = ControllerMap.migrateMap(json, typeMap)
            if (changed) SessionMetadata.writeUnlocked(file, json)
            text
        }
    } catch (e: Exception) {
        null
    }

    fun setControllerMap(context: Context, id: String, text: String) {
        if (id.isEmpty() || !meta(context, id).isFile) return
        SessionMetadata.update(meta(context, id)) { it.put(ControllerMap.MACHINE_KEY, text) }
    }

    // For a machine folder or a file in one, the session file the core reads and saves there;
    // anything else as it is.
    fun resolve(context: Context, path: String?): String? = forPath(context, path)?.file?.path ?: path

    fun forPath(context: Context, path: String?): Session? {
        migrate(context)
        val file = path?.let(::File) ?: return null
        val root = folder(context).canonicalFile
        val canon = try { file.canonicalFile } catch (e: Exception) { file.absoluteFile }
        val parent = canon.parentFile ?: return null
        if (canon.isDirectory && parent.canonicalFile == root) return read(context, canon.name)
        if (parent.canonicalFile == root && canon.extension == "frond") return read(context, canon.nameWithoutExtension)
        val grand = parent.parentFile ?: return null
        if (grand.canonicalFile == root) return read(context, parent.name)
        return null
    }

    // Deletes a machine. Its card goes back to Cards first (an unsettled one as a settled copy); if
    // that fails nothing is removed. Blocks; run it off the main thread. Returns an error or null.
    fun delete(context: Context, s: Session, cancelled: () -> Boolean = { false }, progress: ((Long, Long) -> Unit)? = null): String? {
        require(s.id.isNotEmpty())
        val error = deleteMachine(folder(context), machine(context, s.id), s.name, s.saved && !s.old, cancelled, progress) { work ->
            SessionMetadata.locked(meta(context, s.id)) { work() }
        }
        if (error == null && s.settings.deviceEmulatorSettings.treeShare) try { ShareGrants.prune(context) } catch (_: Exception) {}
        return error
    }

    // Packs the machine's files, its card and slot.json. Its card is moved in first.
    fun export(context: Context, s: Session, to: Uri): String? {
        val document = ExportDocument(context.contentResolver, to)
        return document.guard {
            try {
                document.attempt(context.cacheDir) { out -> pack(context, s) { out } }
            } catch (e: IOException) {
                "Couldn't export the session."
            } catch (e: SecurityException) {
                "Couldn't export the session."
            }
        }
    }

    internal fun pack(context: Context, s: Session, bulk: Boolean = false,
                      open: () -> java.io.OutputStream?): String? {
        val sessions = folder(context)
        val delete = {}
        val lock = Cards.tryRunLock(s.folder)
        if (s.device?.nokiaGeos == true) {
            if (lock == null) return "Stop ${s.name} first."
            lock.use {
                Cards.reconcile(sessions, s.folder)?.let { return it }
                return exportPackable(s.folder, open, delete, bulk = bulk, device = s.device)
            }
        }
        if (bulk && lock == null) return "Stop ${s.name} first."
        val disk = s.device?.let { it.lifeDrive || it.separateCompactFlash } == true
        val linked = !disk && s.device?.sibo != true && DanaSession.wrapped(s.file)
        if (!MachineStore.canExport(lock != null, disk, s.device?.sibo == true, linked))
            return "Stop ${s.name} first."
        if (s.device?.sibo == true) {
            lock.use { return exportPackable(s.folder, open, delete, bulk = bulk) }
        }
        return lock.use {
            if (s.device?.lifeDrive == true) ZaurusImages.lifeDriveError(s.folder)?.let { return it }
            if (s.device?.separateCompactFlash == true) prepareCompactFlashCopy(s)?.let { return it }
            val library = Cards.libraryFor(sessions)
            fun archive(drawer: Map<Int, BackupCard>): String? {
                if (!linked) return exportPackable(s.folder, open, delete, bulk = bulk, drawer = drawer)
                var staging: File? = null
                try {
                    val dir = java.nio.file.Files.createTempDirectory(context.cacheDir.toPath(), "session-export-").toFile()
                    staging = dir
                    DanaSession.stage(s.file, dir, packed = false, library = library, drawer = drawer)?.let { return it }
                    return exportPackable(dir, open, delete, linked = true, bulk = bulk)
                } catch (_: IOException) {
                    return "Couldn't export the session."
                } finally {
                    staging?.deleteRecursively()
                }
            }
            if (bulk) return withBackupCards(s.folder, library, requireNotNull(s.device), ::archive)
            if (!linked) {
                val error = Cards.reconcile(sessions, if (lock != null) s.folder else null)
                if (disk && error != null) return error
            }
            archive(emptyMap())
        }
    }

    private fun prepareCompactFlashCopy(s: Session): String? {
        val device = requireNotNull(s.device)
        if (device.zaurus) ZaurusImages.portableError(s.folder, s.saved, device)?.let { return it }
        val marker = File(s.folder, ZaurusImages.CF_SLOT)
        if (marker.exists()) {
            if (ZaurusCfSlot.read(s.folder) == null) return "The removable CF card state is invalid. Open the machine, take the card out and save, then try again."
            val settle = sdSettleOf(s.folder, cf = true)
            val cf = File(s.folder, settle.sibling)
            if (settle.full == null && settle.journal == null && (!cf.isFile || !CardFile.settle(cf)))
                return "Couldn't settle the removable CF card."
        }
        return null
    }

    // Saves the running Palm to a picked document, like the desktop's Save a Copy. The core saves to
    // a private folder first and keeps running from and saving to its own session. Blocks; run it off
    // the main thread. Returns an error message or null. The copy is a zip of packable files; SAF
    // cannot promise atomic replacement of an existing document.
    fun saveCopy(context: Context, link: ControlLink, to: Uri, session: String? = null): String? {
        val document = ExportDocument(context.contentResolver, to)
        return document.guard { saveCopyTo(context, link, document, session) }
    }

    private fun saveCopyTo(context: Context, link: ControlLink, document: ExportDocument, session: String?): String? {
        val machine = forPath(context, session)
        if (machine?.device?.zaurus == true) return "Close the Zaurus and export it from the Machines list."
        if (machine?.device?.internalDisk == true) return "Stop the machine and export it from the Machines list."
        machine?.device?.takeIf { it.linkedCards }?.let { device ->
            val cards = device.storageSlots.map { link.request(it.commandPrefix + "state") }
            LinkedCards.sessionCopyError(cards.map { if (it.ok) it.message else null }, device.storageSlots.size)
                ?.let { return it }
        }
        val folder = File(context.cacheDir, "sessions").also { it.mkdirs() }
        // A copy left by a process killed mid-save would lend its old card to this one.
        val copy = File(folder, "copy").also { it.deleteRecursively(); it.mkdirs() }
        try {
            val reply = link.request("save", copySavePath(copy, forPath(context, session)?.device?.runs68k == true), timeoutSeconds = 120)
            if (!reply.ok) throw IOException(reply.message)
            // The copy carries the machine's slot.json, as an export does.
            forPath(context, session)?.folder?.let { if (!Cards.stageSlot(it, copy)) throw IOException("slot") }
            document.write(context.cacheDir) { zipPackable(copy, it) }
            return null
        } catch (e: ExportMessage) {
            throw e
        } catch (e: Exception) {
            return "Couldn't save the copy."
        } finally {
            copy.deleteRecursively()
        }
    }


    // A session saved before an SD card exchange, like the desktop's recovery folder:
    // files/recovery/before-exchange/, and before-exchange.json with the name it came from,
    // written once the save is complete. Dropped after the exchange, kept as a session if it fails.
    fun recoveryFolder(context: Context) = File(context.filesDir, "recovery")
    fun recoveryMachine(context: Context) = File(recoveryFolder(context), "before-exchange")
    fun recoveryFile(context: Context) = sessionPathIn(recoveryMachine(context))
    private fun recoveryMeta(context: Context) = File(recoveryMachine(context), "before-exchange.json")

    private fun recoverySession(context: Context): File = recoveryFile(context)

    fun dropRecovery(context: Context) {
        recoveryFolder(context).listFiles().orEmpty().forEach { it.deleteRecursively() }
    }

    // Moves a complete recovery copy into the session list as "<name> before exchange" and returns
    // that name, or null when there was none. A save that didn't finish is dropped.
    fun adoptRecovery(context: Context): String? {
        val file = recoverySession(context)
        val meta = recoveryMeta(context)
        try {
            if (!file.isFile || !meta.isFile) return null
            val device = Device.byId(header(file)?.device) ?: return null
            val recovery = try { JSONObject(meta.readText()) } catch (e: Exception) { JSONObject() }
            val from = recovery.optString("name", device.label)
            val settings = MachineSettings.from(recovery.optJSONObject("settings"), Settings.legacyMachine(context, device).copy(engine = device.defaultEngine))
            val id = UUID.randomUUID().toString()
            activeImports.add(id)
            try {
                val dest = machine(context, id).also { it.mkdirs() }
                if (!moveRecoveryCards(recoveryMachine(context), file, dest) || !file.renameTo(data(context, id))) {
                    dest.deleteRecursively()
                    return null
                }
                // A recovery of a recovery keeps one "before exchange"; freeName numbers it.
                val name = freeName(context, "${from.removeSuffix(" before exchange")} before exchange")
                // Its card is a new card in Cards, as for an import.
                try {
                    Cards.adoptImportedCard(folder(context), dest, "$name card")?.let { throw IOException(it) }
                    write(context, Session(id, name, device, System.currentTimeMillis(), 0L, machine(context, id), settings = settings))
                } catch (e: IOException) {
                    dest.deleteRecursively()
                    return null
                }
                return name
            } finally {
                activeImports.remove(id)
            }
        } finally {
            dropRecovery(context)
        }
    }

    private class Header(val magic: Long, val version: Long, val device: String?)

    // Reads the session header: little-endian 32-bit magic and version, then the device's fixed
    // name, NUL-padded to 32 bytes. Versions before 6 have no name.
    private fun header(file: File): Header? = try {
        if (DanaSession.wrapped(file)) {
            val inspected = DanaSession.inspect(file) ?: return null
            return Header(MAGIC, inspected.version, inspected.device)
        }
        java.io.DataInputStream(file.inputStream()).use { input ->
            val b = ByteArray(8 + DEVICE_NAME_SIZE)
            input.readFully(b, 0, 8)
            fun at(i: Int) = (b[i].toLong() and 0xff) or ((b[i + 1].toLong() and 0xff) shl 8) or
                ((b[i + 2].toLong() and 0xff) shl 16) or ((b[i + 3].toLong() and 0xff) shl 24)
            val version = at(4)
            val device = if (version >= FIRST_NAMED_VERSION) {
                input.readFully(b, 8, DEVICE_NAME_SIZE)
                val name = b.copyOfRange(8, b.size)
                String(name, 0, name.indexOf(0).let { if (it < 0) name.size else it }, Charsets.US_ASCII)
            } else {
                null
            }
            Header(at(0), version, device)
        }
    } catch (e: IOException) {
        null
    }

    internal fun deviceIdOf(file: File): String? = header(file)?.takeIf { it.magic == MAGIC }?.device

    // An import has no settings of its own here, except what the session itself records.
    internal fun importedSettings(frond: File, device: Device) =
        MachineSettings.defaults(device).copy(romLanguage = romLanguage(frond, device))

    // Copies a picked .frond or a zip of packable files in as a new session. Returns an error message or null.
    fun import(context: Context, from: Uri): String? =
        unpack(context, { displayName(context, from)?.substringBeforeLast('.') }) {
            context.contentResolver.openInputStream(from)
        }

    internal fun unpack(context: Context, display: () -> String?, settings: JSONObject? = null,
                        verify: () -> Unit = {}, open: () -> java.io.InputStream?): String? {
        val id = UUID.randomUUID().toString()
        if (!MachineStore.reserve(folder(context).path, id)) return "Couldn't create the machine folder."
        activeImports.add(id)
        val dest = machine(context, id)
        val staged = File(dest, ".import.part")
        try {
            if (!staged.mkdir()) return "Couldn't create the machine folder."
            val input = open() ?: return "Couldn't read that file."
            input.use { stream ->
                val peek = stream.markSupported().let { if (it) stream else java.io.BufferedInputStream(stream) }
                peek.mark(4)
                val magic = ByteArray(4)
                val n = peek.read(magic)
                peek.reset()
                if (n >= 2 && magic[0] == 0x50.toByte() && magic[1] == 0x4b.toByte()) {
                    if (!unzipPackable(peek, staged, bulk = settings != null)) return "Couldn't read that file."
                } else {
                    if (settings != null) return "That is not a machine bundle."
                    val target = File(staged, "session.frond")
                    target.outputStream().use { peek.copyTo(it, 1 shl 20) }
                }
            }
            verify()
            var frond = sessionFile(staged) ?: return "That isn't a Frond session."
            val linked = DanaSession.wrapped(frond)
            val header = header(frond) ?: Header(0L, 0L, null)
            val device = Device.byId(header.device)
            MachineStore.importError(header.magic, header.version, device != null)?.let { return it }
            val files = if (linked) {
                val converted = File(staged, "converted").also { it.mkdir() }
                DanaSession.stage(frond, converted, packed = true)?.let { return it }
                frond = File(converted, "session.frond")
                converted
            } else staged
            device ?: return "That machine is for a device Frond can't run here yet."
            if (settings != null) SettingsFile.refuse(settings, device)?.let { return it }
            ZaurusImages.importError(files, device)?.let { return it }
            val ssds = File(files, "cards")
            if (ssds.exists()) {
                val valid = when {
                    device.sibo -> siboSlotsValid(ssds) &&
                        (device.threeLinkRom || !File(ssds, SiboAccessories.LINK_FILE).exists()) &&
                        (device.threeFax || !File(ssds, SiboAccessories.FAX_FILE).exists())
                    device.nokiaGeos -> geosPagesValid(files, device.id)
                    else -> false
                }
                if (!valid || !ssds.renameTo(File(dest, "cards")))
                    return if (device.nokiaGeos) "Couldn't import the fax pages." else "Couldn't import the SSD files."
            }
            if (device.separateCompactFlash && File(files, ZaurusImages.CF_SLOT).exists() && ZaurusCfSlot.read(files) == null)
                return "The removable CF card state is invalid. Choose another file."
            if (!linked && header.version >= 7L) {
                checkImportedSiblings(staged, frond, !device.nokiaGeosMmc && (Cards.readSlot(staged).swap || Cards.readSlot(staged, 1).swap),
                    cfSwap = device.separateCompactFlash && ZaurusCfSlot.read(staged) != null)?.let { return it }
            }
            if (frond != File(dest, "session.frond") && !frond.renameTo(File(dest, "session.frond")))
                return "Couldn't save the session."
            val siblings = listOf("sd.frondsd", "sd2.frondsd", "ms.frondms", "ms.frondmsp", NAND_FILE,
                "slot.json", "slot2.json") + ZaurusImages.companions
            val present = siblings.filter { !(device.nokiaGeosMmc && it == "slot.json") && File(files, it).isFile }.toTypedArray()
            if (!MachineStore.publish(files.path, dest.path, present)) return "Couldn't save the session."
            File(dest, "session.frond.settings.json").takeIf { it.isFile }?.delete()
            val name = freeName(context, display()?.takeIf { it.isNotBlank() } ?: device.label)
            // The packed card becomes a new card in Cards.
            Cards.adoptImportedCard(folder(context), dest, "$name card", preserveLinkedKey = linked)?.let { return it }
            val defaults = importedSettings(File(dest, "session.frond"), device)
            val restored = settings?.let { SettingsFile.applyMachine(defaults, it, device) } ?: defaults
            val controls = settings?.let { SettingsFile.controllerMapOf(it, device) }
            write(context, Session(id, name, device, System.currentTimeMillis(), 0L, dest, settings = restored), controls)
            return null
        } catch (e: Exception) {
            return "Couldn't save the session."
        } finally {
            if (!meta(context, id).isFile) dropDuplicate(folder(context), dest)
            else staged.deleteRecursively()
            activeImports.remove(id)
        }
    }

    private fun displayName(context: Context, uri: Uri): String? = try {
        context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) c.getString(0) else null
        }
    } catch (e: Exception) {
        null
    }
}

internal fun le32(bytes: ByteArray, i: Int): Long =
    (bytes[i].toLong() and 0xff) or ((bytes[i + 1].toLong() and 0xff) shl 8) or
        ((bytes[i + 2].toLong() and 0xff) shl 16) or ((bytes[i + 3].toLong() and 0xff) shl 24)

internal fun le64(bytes: ByteArray, i: Int): Long = le32(bytes, i) or (le32(bytes, i + 4) shl 32)

private fun java.io.InputStream.readExact(n: Int): ByteArray {
    val out = ByteArray(n)
    var got = 0
    while (got < n) {
        val r = read(out, got, n - got)
        if (r < 0) return out.copyOf(got)
        got += r
    }
    return out
}

// A classic stick's v2 .frondms (FRONDMS version 2): its physical size (pages x 521) from the
// payload and side region sizes, or 0 when they aren't one of the 4 to 128 MB layouts. The
// payload is the user blocks (496 a segment of 512, 2 fewer in segment 0); the side region holds
// the 2 boot blocks, 9 extra bytes a page, a u32 a block and the spare blocks.
internal fun classicV2Physical(payload: Long, side: Long): Long {
    for ((b, p) in listOf(512L to 16L, 1024L to 16L, 1024L to 32L, 2048L to 32L, 4096L to 32L, 8192L to 32L)) {
        val user = b / 512 * 496 - 2
        val block = p * 512
        if (payload == user * block && side == 2 * block + 9 * b * p + 4 * b + (b - 2 - user) * block) return b * p * 521
    }
    return 0L
}

// The sizes and generation of each v7, v8 or v9 sibling against its descriptor, and every CRC,
// through the storage library. A stub shorter than the TOC is no media. v8 descriptors are 100
// bytes and end with the card's generation, which a v2 card file must match. With `swap`
// (slot.json says the slot changed since the save) the card files are whatever is there, checked
// against their own headers. Only a v1 classic stick, which isn't a container, is read here.
internal fun checkImportedSiblings(dir: File, frond: File, swap: Boolean = false, cfSwap: Boolean = false): String? {
    val mismatch = "That machine's card files don't match."
    val bytes = try { frond.readBytes() } catch (e: IOException) { return "Couldn't read that file." }
    if (bytes.size < 8) return "Couldn't read that file."
    val version = le32(bytes, 4)
    if (version != 7L && version != 8L && version != 9L) return null
    val deviceId = frondDevice(bytes)
    val nandMax = nandRawMax(deviceId)
    val hasJacket = deviceId == Device.ZAURUS_TOSA_ID
    val hasCf = bytes.size >= 40 && Device.hasCompactFlash(String(bytes, 8, 32, Charsets.US_ASCII).substringBefore('\u0000'))
    val descSize = if (version == 7L) 92 else 100
    data class Card(val kind: Long, val physical: Long, val generation: Long)
    val cards = mutableListOf<Card>()
    var nand: Card? = null
    var cf: Card? = null
    var jacket: Card? = null
    if (bytes.size >= 40 + 52) {
        val mediaCount = le32(bytes, 88)
        val descBytes = mediaCount * descSize
        if (mediaCount > 4L || (mediaCount != 0L && (descBytes / descSize != mediaCount || bytes.size < 40 + 52 + descBytes)))
            return mismatch
        for (i in 0 until mediaCount.toInt()) {
            val at = 40 + 52 + i * descSize
            val kind = le32(bytes, at)
            val nameBytes = bytes.copyOfRange(at + 4, at + 36)
            val nameEnd = nameBytes.indexOf(0).let { if (it < 0) 32 else it }
            val name = String(nameBytes, 0, nameEnd, Charsets.US_ASCII)
            val logical = le64(bytes, at + 76)
            val physical = le64(bytes, at + 84)
            // For a classic stick, the change counter in its header (0249).
            val generation = if (descSize == 100) le64(bytes, at + 92) else 0L
            when (kind) {
                // The Zodiac's second SD card (kind 5) is an SD card file of its own.
                1L, 5L -> if (name != (if (kind == 1L) "sd.frondsd" else "sd2.frondsd") || logical != physical || physical < 512 || physical % 512 != 0L)
                    return mismatch
                2L -> if (name != "ms.frondms" || Device.MEMORY_STICK_SIZES.none {
                        logical == it.toLong() shl 20 && physical == Device.memoryStickPhysicalBytes(it) })
                    return mismatch
                // Memory Stick Pro: flat sectors in an SD-style file.
                3L -> if (name != "ms.frondmsp" || logical != physical || Device.MEMORY_STICK_PRO_SIZES.none { logical == it.toLong() shl 20 })
                    return mismatch
                // Internal NAND (v9): 528-byte units of 512 main and 16 spare bytes.
                4L -> {
                    if (version != 9L || nand != null || name != NAND_FILE || physical <= 0L || physical % 528 != 0L ||
                        physical > nandMax || logical != physical / 33 * 32)
                        return mismatch
                    nand = Card(kind, physical, generation)
                    continue
                }
                6L -> {
                    if (!hasCf || version != 9L || cf != null || name != ZaurusImages.EXTERNAL_CF || logical != physical ||
                        physical !in 512..ZaurusImages.MAX_EXTERNAL_CF_BYTES || physical % 512 != 0L)
                        return mismatch
                    cf = Card(kind, physical, generation)
                    continue
                }
                7L -> {
                    if (!hasJacket || version != 9L || jacket != null || name != ZaurusImages.JACKET_CF ||
                        logical != physical || physical !in 512..ZaurusImages.MAX_EXTERNAL_CF_BYTES || physical % 512 != 0L)
                        return mismatch
                    jacket = Card(kind, physical, generation)
                    continue
                }
                else -> return mismatch
            }
            cards.add(Card(kind, physical, generation))
        }
    }
    if (swap) {
        cards.clear()
        for ((kind, name) in listOf(1L to "sd.frondsd", 2L to "ms.frondms", 3L to "ms.frondmsp", 5L to "sd2.frondsd")) {
            val file = File(dir, name)
            if (!file.isFile) continue
            val info = CardFile.info(file)
            if (kind == 2L && info != null) {
                if (!info.classic || classicV2Physical(info.payload, info.side) == 0L) return mismatch
                cards.add(Card(kind, classicV2Physical(info.payload, info.side), info.generation))
            } else if (kind == 2L) {
                val hdr = file.inputStream().use { it.readExact(64) }
                if (hdr.size != 64) return mismatch
                if (Device.MEMORY_STICK_SIZES.none { file.length() - 64 == Device.memoryStickPhysicalBytes(it) }) return mismatch
                cards.add(Card(kind, file.length() - 64, le64(hdr, 32)))
            } else {
                if (info == null || info.kind != 0) return mismatch
                cards.add(Card(kind, info.payload, info.generation))
            }
        }
    }
    var expectSd = false
    var expectSd2 = false
    var expectMs = false
    var expectPro = false
    for (card in cards) {
        if (card.kind == 1L || card.kind == 3L || card.kind == 5L) {
            if (when (card.kind) { 1L -> expectSd; 5L -> expectSd2; else -> expectPro }) return mismatch
            when (card.kind) { 1L -> expectSd = true; 5L -> expectSd2 = true; else -> expectPro = true }
            val sd = File(dir, when (card.kind) { 1L -> "sd.frondsd"; 5L -> "sd2.frondsd"; else -> "ms.frondmsp" })
            if (!sd.isFile) return mismatch
            val info = CardFile.info(sd, checked = true) ?: return mismatch
            if (info.kind != 0 || info.side != 0L || info.payload != card.physical || info.generation != card.generation)
                return mismatch
        } else {
            if (expectMs) return mismatch
            expectMs = true
            val ms = File(dir, "ms.frondms")
            if (!ms.isFile) return mismatch
            // v2: logical blocks, then the side region, checked as SD is.
            val info = CardFile.info(ms, checked = true)
            if (info != null) {
                if (!info.classic || classicV2Physical(info.payload, info.side).let { it == 0L || it != card.physical } ||
                    info.generation != card.generation)
                    return mismatch
                continue
            }
            ms.inputStream().use { input ->
                val hdr = input.readExact(64)
                if (hdr.size != 64 || !hdr.copyOfRange(0, 8).contentEquals("FRONDMS\u0000".toByteArray(Charsets.US_ASCII)))
                    return mismatch
                // v1: the header's blocks and pages per block must make the descriptor's size.
                if (le32(hdr, 8) != 1L || le32(hdr, 12) * le32(hdr, 16) * 521 != card.physical ||
                    le32(hdr, 16) != (if (card.physical < Device.memoryStickPhysicalBytes(16)) 16L else 32L) ||
                    le32(hdr, 20) != 512L || le32(hdr, 24) != 9L || le64(hdr, 32) != card.generation)
                    return mismatch
                if (hdr.copyOfRange(40, 64).any { it != 0.toByte() }) return mismatch
                if (ms.length() != 64 + card.physical) return mismatch
            }
        }
    }
    if (!expectSd && File(dir, "sd.frondsd").isFile) return mismatch
    if (!expectSd2 && File(dir, "sd2.frondsd").isFile) return mismatch
    if (!expectMs && File(dir, "ms.frondms").isFile) return mismatch
    if (!expectPro && File(dir, "ms.frondmsp").isFile) return mismatch
    if (expectMs && expectPro) return mismatch
    val cfFile = File(dir, ZaurusImages.EXTERNAL_CF)
    if (hasCf && (cf != null || cfSwap)) {
        val info = CardFile.info(cfFile, checked = true) ?: return mismatch
        if (info.kind != 0 || info.side != 0L || info.payload !in 512..ZaurusImages.MAX_EXTERNAL_CF_BYTES ||
            info.payload % 512 != 0L || (!cfSwap && (cf == null || info.payload != cf.physical || info.generation != cf.generation)))
            return mismatch
    } else if (cfFile.isFile) return mismatch
    val jacketFile = File(dir, ZaurusImages.JACKET_CF)
    if (jacket != null) {
        val info = CardFile.info(jacketFile, checked = true) ?: return mismatch
        if (info.kind != 0 || info.side != 0L || info.payload != jacket.physical || info.generation != jacket.generation)
            return mismatch
    } else if (jacketFile.isFile) return mismatch
    val nandFile = File(dir, NAND_FILE)
    val want = nand
    if (want == null) return if (nandFile.isFile) mismatch else null
    // v2 only: main bytes, then the spare bytes from the next MiB.
    if (!nandFile.isFile) return mismatch
    val info = CardFile.info(nandFile, checked = true) ?: return mismatch
    if (!info.nand || info.payload != want.physical / 33 * 32 || info.side * 32 != info.payload || info.generation != want.generation)
        return mismatch
    return null
}

// A v9 session's internal NAND, beside the .frond.
internal const val NAND_FILE = "nand.frondnand"

// The core saves to .frond.tmp-XXXXXX, .frondsd.tmp-XXXXXX, .frondms.tmp-XXXXXX and .frondnand.tmp-XXXXXX and renames
// them into place; a process killed mid-save leaves them. A running save keeps touching its
// file, so only old ones go.
internal fun saveTempName(name: String) =
    !liveCardName(name) && (name.contains(".frond.tmp-") || name.contains(".frondsd.tmp-") || name.contains(".frondms.tmp-") ||
        name.contains(".frondnand.tmp-") || name.contains(".frondcf.tmp-") ||
        (name.startsWith(".gen-") && name.contains("-tmp-")))

// A running machine's candidate card and its generation files. The core flocks the candidate and
// removes abandoned ones itself when that machine starts again.
internal fun liveCardName(name: String) = name.contains(SdCard.LIVE_CANDIDATE)

internal fun removeStaleTemps(root: File, now: Long) {
    val cutoff = now - 10 * 60 * 1000
    fun clean(dir: File) {
        dir.listFiles { f -> f.isFile && saveTempName(f.name) && f.lastModified() < cutoff }.orEmpty().forEach { it.delete() }
    }
    clean(root)
    root.listFiles { it.isDirectory }.orEmpty().forEach { clean(it) }
    removeStaleImports(root, now)
}

// Ids of the imports running in this process. Their folders are never stale, however long the
// document takes to read.
internal val activeImports: MutableSet<String> = java.util.concurrent.ConcurrentHashMap.newKeySet()

// An import stages into <id>/.import.part and a copy marks <id>/.copy.part; both write <id>.json last,
// and a process killed before that leaves a folder no session lists. Only old ones not being imported now go.
internal fun removeStaleImports(root: File, now: Long) {
    val cutoff = now - 10 * 60 * 1000
    root.listFiles { it.isDirectory }.orEmpty().forEach { dir ->
        if (dir.name in activeImports) return@forEach
        val staged = File(dir, ".import.part").isDirectory || File(dir, COPY_PART).isFile
        if (!staged || File(dir, "${dir.name}.json").exists()) return@forEach
        if (dir.walkTopDown().any { it.lastModified() >= cutoff }) return@forEach
        dir.deleteRecursively()
    }
}

internal fun ignoredName(name: String) = MachineStore.ignored(name)

// Where the core writes a Save a copy: the ARM core takes the folder, the 68k core writes one
// session file and needs its path.
internal fun copySavePath(copy: File, runs68k: Boolean): String =
    if (runs68k) File(copy, "session.frond").path else copy.path

internal fun packableName(name: String) = MachineStore.packable(name)

internal fun siboSsdName(name: String): Boolean =
    name.none { it == '/' || it == '\\' || it == '\r' || it == '\n' || it == '\u0000' } &&
        (name == SiboAccessories.LINK_FILE || name == SiboAccessories.FAX_FILE || name == "eeprom" || name == "slot-a" || name == "slot-b" || name.length > 9 && name.endsWith(".frondssd") ||
            name.length > 13 && name.endsWith(".frondssd.bak") || SiboAccessories.faxPageFile(name))

private fun siboSsdLimit(name: String): Long = when (name) {
    SiboAccessories.LINK_FILE -> SiboAccessories.LINK_BYTES
    SiboAccessories.FAX_FILE -> SiboAccessories.FAX_BYTES
    "eeprom" -> 128
    "slot-a", "slot-b" -> 256
    else -> MachineStore.faxLimit("cards/$name").takeIf { it > 0 } ?: ((8L shl 20) + 9)
}

private fun siboSlotsValid(cards: File): Boolean {
    val link = File(cards, SiboAccessories.LINK_FILE)
    val fax = File(cards, SiboAccessories.FAX_FILE)
    if (link.exists() && fax.exists()) return false
    for (image in listOf(link, fax))
        if (java.nio.file.Files.isSymbolicLink(image.toPath()) ||
            image.exists() && (!image.isFile || image.length() != siboSsdLimit(image.name))) return false
    val eeprom = File(cards, "eeprom")
    if (java.nio.file.Files.isSymbolicLink(eeprom.toPath()) || eeprom.exists() && (!eeprom.isFile || eeprom.length() != 128L))
        return false
    val used = mutableSetOf<String>()
    for (slot in listOf("slot-a", "slot-b")) {
        val marker = File(cards, slot)
        if (java.nio.file.Files.isSymbolicLink(marker.toPath())) return false
        if (!marker.exists()) continue
        if (!marker.isFile || marker.length() > 256) return false
        val name = marker.readText().removeSuffix("\n")
        if (!siboSsdName(name) || !name.endsWith(".frondssd") || !used.add(name)) return false
        val card = File(cards, name)
        if (java.nio.file.Files.isSymbolicLink(card.toPath()) || !card.isFile || card.length() > siboSsdLimit(name)) return false
    }
    return true
}

internal fun geosPagesValid(dir: File, device: String): Boolean {
    val cards = File(dir, "cards")
    return !java.nio.file.Files.isSymbolicLink(cards.toPath()) &&
        cards.listFiles()?.all { MachineStore.geosFile(dir.path, device, "cards/${it.name}", false) } == true
}

private fun portableCards(dir: File, device: Device?): List<File> {
    val cards = File(dir, "cards")
    if (!cards.exists()) return emptyList()
    if (!cards.isDirectory || java.nio.file.Files.isSymbolicLink(cards.toPath())) throw IOException("Invalid SSD directory.")
    if (device?.nokiaGeos == true) {
        return cards.listFiles()?.filter { MachineStore.geosLimit(device.id, "cards/${it.name}", false) > 0 }?.onEach {
            if (!MachineStore.geosFile(dir.path, device.id, "cards/${it.name}", false))
                throw IOException("Invalid fax page.")
        } ?: throw IOException("Couldn't read fax pages.")
    }
    return cards.listFiles()?.filter { siboSsdName(it.name) }?.onEach {
        if (!it.isFile || java.nio.file.Files.isSymbolicLink(it.toPath()) || it.length() > siboSsdLimit(it.name) ||
            it.name == "eeprom" && it.length() != 128L ||
            it.name == SiboAccessories.LINK_FILE && it.length() != SiboAccessories.LINK_BYTES ||
            it.name == SiboAccessories.FAX_FILE && it.length() != SiboAccessories.FAX_BYTES)
            throw IOException("Invalid SSD file.")
    } ?: throw IOException("Couldn't read SSD directory.")
}

internal fun packableSize(dir: File, allocated: (File) -> Long = ::allocatedSize, device: Device? = null): Long =
    (dir.listFiles()?.filter { it.isFile && packableName(it.name) }
        ?.sumOf { if (it.name == NAND_FILE || it.name == ZaurusImages.CF) allocated(it) else it.length() } ?: 0L) +
        (runCatching { portableCards(dir, device).sumOf { it.length() } }.getOrNull() ?: 0L)

// The machine folder's session file, as frondMachine::sessionFile in the core finds it:
// <folder name>.frond, then session.frond, then the only other .frond. Save temps and card
// journals don't count.
internal fun sessionFile(dir: File): File? {
    if (!dir.isDirectory) return null
    val named = File(dir, "${dir.name}.frond")
    if (named.isFile && !ignoredName(named.name)) return named
    val android = File(dir, "session.frond")
    if (android.isFile && !ignoredName(android.name)) return android
    return dir.listFiles { f -> f.isFile && !ignoredName(f.name) && f.name.endsWith(".frond") }?.singleOrNull()
}

// Where the core saves in `dir`: its session file, or <folder name>.frond before the first save
// (sessionPathIn in the core).
internal fun sessionPathIn(dir: File): File = sessionFile(dir) ?: File(dir, "${dir.name}.frond")

// The content generation of the file-backed card (kind 1 SD, 2 classic stick or 3 Pro) a v8 or
// v9 .frond describes, with its kind, or 0 for none. With `nand` it's the v9 internal NAND's (kind 4).
internal fun sdCardOf(frond: File?, nand: Boolean = false, second: Boolean = false,
                      cf: Boolean = false, jacket: Boolean = false): Pair<Long, Long> = try {
    val head = frond?.inputStream()?.use { it.readExact(92 + 400) } ?: ByteArray(0)
    if (head.size < 92 || (le32(head, 4) != 8L && le32(head, 4) != 9L)) 0L to 1L
    else (0 until minOf(le32(head, 88), 4L).toInt()).map { 92 + it * 100 }
        .firstOrNull { it + 100 <= head.size && le32(head, it).let { kind -> when { jacket -> kind == 7L; cf -> kind == 6L; second -> kind == 5L; nand -> kind == 4L; else -> kind in 1L..3L } } }
        ?.let { le64(head, it + 92) to le32(head, it) } ?: (0L to 1L)
} catch (e: IOException) {
    0L to 1L
}

internal fun sdGenerationOf(frond: File?): Long = sdCardOf(frond).first

// A save the core didn't finish leaves sd.frondsd behind the .frond: the card it describes is
// sd.frondsd.journal-<G>.full, or sd.frondsd one generation behind plus sd.frondsd.journal-<G>.
// Exports settle it as a load would, so they hold a plain sd.frondsd at G. Both null when
// sd.frondsd is right as it is, or nothing can settle it. A Memory Stick Pro or a v2 classic stick
// works the same way with ms.frondmsp or ms.frondms; `sibling` names the card file. With `nand`
// it's the same for a v9 nand.frondnand.
internal class SdSettle(val full: File?, val journal: File?, val sibling: String = "sd.frondsd")

internal fun sdSettleOf(dir: File, frond: File? = sessionFile(dir), nand: Boolean = false,
                        second: Boolean = false, cf: Boolean = false, jacket: Boolean = false): SdSettle {
    val (want, kind) = sdCardOf(frond, nand, second, cf, jacket)
    val sibling = when {
        jacket -> ZaurusImages.JACKET_CF
        cf -> ZaurusImages.EXTERNAL_CF
        nand -> NAND_FILE
        second -> "sd2.frondsd"
        kind == 3L -> "ms.frondmsp"
        kind == 2L -> "ms.frondms"
        else -> "sd.frondsd"
    }
    val none = SdSettle(null, null, sibling)
    if (want == 0L) return none
    val sd = File(dir, sibling)
    val info = if (sd.isFile) CardFile.info(sd) else null
    val v2 = info?.version == 2L
    val have = if (v2) info!!.generation else 0L
    if (v2 && have == want) return none
    val full = File(dir, "$sibling.journal-$want.full")
    if (full.isFile) return SdSettle(full, null, sibling)
    val journal = File(dir, "$sibling.journal-$want")
    if (v2 && have + 1 == want && journal.isFile) return SdSettle(null, journal, sibling)
    return none
}

// Writes the card file `sd` with the save journal `journal` applied (the storage library's
// writeApplied), neither file changed. Throws IOException when the journal doesn't apply, before
// anything is written.
internal fun writeSettledSd(sd: File, journal: File, out: java.io.OutputStream) = CardFile.settledCopy(sd, journal, out)

// Moves the cards `frond` needs from a recovery folder into `dest`: sd.frondsd with the journal
// an unfinished save left (the load replays it), or the full copy in its place. ms.frondmsp and a
// v2 ms.frondms move like sd.frondsd, and nand.frondnand the same. False when one won't move.
internal fun moveRecoveryCards(from: File, frond: File, dest: File): Boolean {
    val settle = sdSettleOf(from, frond)
    val nandSettle = sdSettleOf(from, frond, true)
    val sd2Settle = sdSettleOf(from, frond, second = true)
    val jacketSettle = sdSettleOf(from, frond, jacket = true)
    val moves = buildList {
        for (s in listOf(settle, nandSettle, sd2Settle, jacketSettle)) {
            val sd = s.full ?: File(from, s.sibling)
            if (sd.isFile) add(sd to s.sibling)
            s.journal?.let { add(it to it.name) }
        }
        for (other in listOf("sd.frondsd", "sd2.frondsd", "ms.frondms", "ms.frondmsp").filter { it != settle.sibling && it != sd2Settle.sibling })
            File(from, other).takeIf { it.isFile }?.let { add(it to other) }
    }
    return moves.all { (file, name) -> file.renameTo(File(dest, name)) }
}

internal data class BackupCard(val card: Cards.Card, val source: File, val sibling: String)

// Hold the drawer lock through the copy. Never take the card out or change the original slot.
internal fun withBackupCards(dir: File, library: File, device: Device,
                             archive: (Map<Int, BackupCard>) -> String?): String? {
    return Cards.LibraryLock(library).use { lock ->
        if (!lock.ok) return Cards.BUSY
        val drawer = mutableMapOf<Int, BackupCard>()
        for (n in 0 until Cards.SLOTS) {
            if (Cards.internalSlot(dir, n)) continue
            val slot = Cards.readSlot(dir, n)
            val error = "Can't back up the linked card in slot ${n + 1}. Check the card and save the machine again."
            if (!slot.present && File(dir, Cards.slotFile(n)).exists()) return error
            val id = slot.link ?: continue
            val entry = Cards.entryDir(library, id)
            if (entry.canonicalFile.parentFile != library.canonicalFile || entry.name != id) return error
            val card = Cards.readCard(entry) ?: return error
            val sibling = Cards.machineFileOf(card.kind, n)
            val source = File(entry, Cards.fileOfKind(card.kind))
            if (slot.card != null || Cards.cardFileIn(dir, n) != null) {
                if (slot.card != id || source.exists() || Cards.cardFileIn(dir, n) != sibling) return error
                continue
            }
            if (!source.isFile || card.machine != null) return "Linked card ${card.name} is missing or in another machine."
            if (!Cards.deviceTakes(device, card, n) || drawer.values.any { it.card.id == id } ||
                Cards.hasGenerations(entry, source.name) || Cards.hasJournals(entry, source.name) ||
                Cards.hasGenerations(dir, sibling) || Cards.hasJournals(dir, sibling)) return error
            CardFile.notReady(source)?.let { return "${card.name}: $it" }
            val info = CardFile.info(source, checked = true) ?: return error
            if (info.nand || info.classic != (card.kind == "ms") || Cards.cardHeader(source)?.second != card.bytes) return error
            drawer[n] = BackupCard(card, source, sibling)
        }
        archive(drawer)
    }
}

// Zips `dir` to the stream `open` gives. On any failure `delete` removes the target, which a
// damaged journal leaves half written. Returns an error message or null.
internal fun exportPackable(dir: File?, open: () -> java.io.OutputStream?, delete: () -> Unit, linked: Boolean = false, bulk: Boolean = false,
                            drawer: Map<Int, BackupCard> = emptyMap(), device: Device? = null): String? = try {
    if (dir == null) throw IOException("no folder")
    (open() ?: throw IOException("no stream")).use { zipPackable(dir, it, linked, bulk, drawer, device) }
    null
} catch (e: Exception) {
    delete()
    "Couldn't export the session."
}

internal fun zipPackable(dir: File, output: java.io.OutputStream, linked: Boolean = false, bulk: Boolean = false,
                         drawer: Map<Int, BackupCard> = emptyMap(), device: Device? = null) {
    if (!linked && sessionFile(dir)?.let { DanaSession.wrapped(it) } == true)
        throw IOException("Independent-card sessions require a native portable folder export.")
    val settles = listOf(sdSettleOf(dir), sdSettleOf(dir, nand = true), sdSettleOf(dir, second = true),
        sdSettleOf(dir, cf = true), sdSettleOf(dir, jacket = true))
    ZipOutputStream(output).use { zip ->
        val internalSlots = (0 until Cards.SLOTS).filter { Cards.internalSlot(dir, it) || (it == 0 && device?.nokiaGeosMmc == true) }.map { Cards.slotFile(it) }
        val files = dir.listFiles()?.filter { it.isFile && packableName(it.name) && it.name !in internalSlots }.orEmpty()
            .filterNot { f -> settles.any { it.full != null && f.name == it.sibling } }
        val entries = (files.map { it.name to it } + settles.mapNotNull { s -> s.full?.let { s.sibling to it } } +
            portableCards(dir, device).map { "cards/${it.name}" to it })
            .sortedBy { it.first }
        if (bulk && entries.count { it.first.endsWith(".frond") } != 1) throw IOException("Missing or ambiguous machine file.")
        for ((n, copy) in drawer) {
            if (entries.any { it.first == copy.sibling }) throw IOException("Conflicting linked card image.")
            zip.putNextEntry(ZipEntry(copy.sibling))
            copy.source.inputStream().use { it.copyTo(zip, 1 shl 20) }
            zip.closeEntry()
            zip.putNextEntry(ZipEntry(Cards.slotFile(n)))
            val slot = JSONObject().put("version", 1).put("swap", true).put("name", copy.card.name)
            zip.write(slot.toString().toByteArray())
            zip.closeEntry()
        }
        for ((name, file) in entries) {
            if (drawer.keys.any { Cards.slotFile(it) == name }) continue
            if (bulk && name.endsWith(".frond.settings.json")) continue
            zip.putNextEntry(ZipEntry(if (bulk && name.endsWith(".frond")) "session.frond" else name))
            val journal = settles.firstOrNull { it.sibling == name }?.journal
            if (journal != null) writeSettledSd(file, journal, zip)
            else file.inputStream().use { it.copyTo(zip, 1 shl 20) }
            zip.closeEntry()
        }
    }
}

// The rx5915's flash is 2 GiB with 64 MiB of spare; no other machine's passes 256 MiB with 8 of spare.
internal fun nandRawMax(device: String?) = (if (device == "hp-ipaq-rx5915") 2112L else 264L) shl 20
// A NAND file can pad the main bytes to a MiB boundary and has one CRC per MiB.
internal fun nandFileMax(device: String?) = ((nandRawMax(device) shr 20) + 1).let { 64L + (it shl 20) + 4L * it }

// The device name in a .frond's first bytes, or null.
private fun frondDevice(head: ByteArray) =
    if (head.size < 40) null else String(head, 8, 32, Charsets.US_ASCII).substringBefore('\u0000')

private fun frondDevice(file: File): String? = file.inputStream().use {
    val head = ByteArray(40)
    var n = 0
    while (n < head.size) n += it.read(head, n, head.size - n).also { got -> if (got < 0) return null }
    frondDevice(head)
}

// `nandMax` caps an unpacked NAND, so a damaged or hostile pack can't fill the disk. Without it the limit is the
// device's, or the largest when the session comes after its NAND; checkImportedSiblings has the last word.
internal fun unzipPackable(input: java.io.InputStream, dest: File, nandMax: Long? = null, bulk: Boolean = false): Boolean = try {
    dest.mkdirs()
    ZipInputStream(input).use { zip ->
        var ssdBytes = 0L
        var ssdFiles = 0
        while (true) {
            val entry = zip.nextEntry ?: break
            val name = File(entry.name).name
            if (bulk && !entry.name.startsWith("cards/") &&
                (name != entry.name || entry.isDirectory || File(dest, name).exists() ||
                 name.endsWith(".frond") && sessionFile(dest) != null))
                throw IOException("Invalid backup path.")
            if (entry.name.startsWith("cards/")) {
                if (entry.isDirectory && entry.name == "cards/") continue
                val leaf = entry.name.removePrefix("cards/")
                if (entry.isDirectory || !siboSsdName(leaf)) throw IOException("Invalid SSD path.")
                val cards = File(dest, "cards")
                if (!cards.isDirectory && !cards.mkdir()) throw IOException("Couldn't create SSD directory.")
                val target = File(cards, leaf)
                if (target.exists()) throw IOException("Duplicate SSD file.")
                val remaining = (2L shl 30) - ssdBytes
                if (++ssdFiles > 4096 || remaining <= 0) throw IOException("Too many SSD files.")
                val limit = if (SiboAccessories.faxPageFile(leaf)) MachineStore.faxLimit(entry.name) else siboSsdLimit(leaf)
                if (limit == 0L) throw IOException("Invalid fax page.")
                ZaurusImages.copyImage(zip, target, minOf(remaining, limit), sparse = false)
                ssdBytes += target.length()
                continue
            }
            if (!entry.isDirectory && (name == NAND_FILE || name == "$NAND_FILE.gz")) {
                // A desktop export carries the NAND packed; the gzip stream checks its CRC and size.
                if (File(dest, NAND_FILE).exists()) {
                    if (bulk) throw IOException("Duplicate NAND image.")
                    continue
                }
                val part = File(dest, ".$NAND_FILE.tmp-unzip")
                val limit = nandMax ?: nandFileMax(sessionFile(dest).let { file ->
                    if (file == null) "hp-ipaq-rx5915"
                    else frondDevice(file)
                })
                try {
                    // Its runs of zeros stay holes: a large flash is mostly erased.
                    val bytes = if (name == NAND_FILE) zip else java.util.zip.GZIPInputStream(zip.nonClosing(), 1 shl 16)
                    ZaurusImages.copyImage(bytes, part, limit,
                        sparse = true, message = "The NAND is too big.")
                } catch (e: Exception) {
                    part.delete()
                    throw e
                }
                if (!part.renameTo(File(dest, NAND_FILE))) throw IOException("Couldn't unpack the NAND.")
                continue
            }
            if (entry.isDirectory || !(packableName(name) || name == "sd0.frondsd")) continue
            val target = File(dest, name)
            if (name in ZaurusImages.companions) {
                if (target.exists()) throw IOException("Duplicate Zaurus image.")
                ZaurusImages.copyImage(zip, target, ZaurusImages.limit(name), sparse = name == ZaurusImages.CF)
            } else if (name == "sd2.frondsd") {
                if (target.exists()) throw IOException("Duplicate second storage image.")
                ZaurusImages.copyImage(zip, target, (32L shl 30) + (1L shl 20), sparse = true)
            } else if (bulk) {
                val limit = if (name.endsWith(".json")) 1L shl 20 else 256L shl 30
                val available = (dest.usableSpace - (16L shl 20)).coerceAtLeast(0)
                ZaurusImages.copyImage(zip, target, minOf(limit, available), sparse = false,
                    message = "Not enough space or the file is too large.")
            } else target.outputStream().use { zip.copyTo(it, 1 shl 20) }
        }
    }
    sessionFile(dest) != null
} catch (e: Exception) {
    false
}

// The stream without close(), so a reader wrapped round one zip entry leaves the zip open.
private fun java.io.InputStream.nonClosing() = object : java.io.FilterInputStream(this) {
    override fun close() {}
}

// "Palm TX 2" gives "Palm TX" when a machine called "Palm TX" exists; "Zire 72" stays as it is.
internal fun baseName(name: String, taken: Set<String>): String {
    val match = Regex("^(.*\\S) (\\d+)$").find(name) ?: return name
    return match.groupValues[1].takeIf { it in taken } ?: name
}

// The next free "<base> N" for a copy of `name`, counting up from 2.
internal fun copyName(name: String, taken: Set<String>): String {
    return MachineStore.freeName(baseName(name, taken), true, taken.toTypedArray())
}

internal const val COPY_CANCELLED = "Copy cancelled."
// Marks a machine folder being copied into, until its <id>.json is written.
internal const val COPY_PART = ".copy.part"

// The disk space a file takes, less than its size when it has holes.
private fun allocatedSize(file: File): Long =
    runCatching { minOf(android.system.Os.stat(file.path).st_blocks * 512, file.length()) }.getOrDefault(file.length())

// The next data at or after `at`, the end when only a hole is left, or `at` where holes aren't reported.
private fun nextData(fd: java.io.FileDescriptor, at: Long, length: Long): Long = try {
    android.system.Os.lseek(fd, at, 3).coerceAtLeast(at) // SEEK_DATA
} catch (e: android.system.ErrnoException) {
    if (e.errno == android.system.OsConstants.ENXIO) length else at
} catch (_: RuntimeException) {
    at
}

// Copies a file and leaves its holes and runs of zeros as holes.
private fun copyHoled(source: File, target: File, check: () -> Unit) {
    java.io.RandomAccessFile(source, "r").use { input ->
        java.io.RandomAccessFile(target, "rw").use { output ->
            val length = input.length()
            val buffer = ByteArray(1 shl 16)
            val zeros = ByteArray(buffer.size)
            output.setLength(length)
            var at = nextData(input.fd, 0, length)
            while (at < length) {
                check()
                input.seek(at)
                val n = input.read(buffer, 0, minOf(buffer.size.toLong(), length - at).toInt())
                if (n <= 0) throw IOException("The file ended early.")
                if (n < buffer.size || !buffer.contentEquals(zeros)) {
                    output.seek(at)
                    output.write(buffer, 0, n)
                }
                at = nextData(input.fd, at + n, length)
            }
            output.fd.sync()
        }
    }
}

// Writes a file and leaves the runs of zeros in it as holes. `check` runs before each write.
private class HoledOutput(target: File, private val check: () -> Unit) : java.io.OutputStream() {
    private val file = java.io.RandomAccessFile(target, "rw").also { it.setLength(0) }

    override fun write(byte: Int) = write(byteArrayOf(byte.toByte()), 0, 1)

    override fun write(bytes: ByteArray, offset: Int, count: Int) {
        check()
        var at = offset
        val end = offset + count
        while (at < end) {
            val n = minOf(1 shl 16, end - at)
            if ((at until at + n).all { bytes[it] == 0.toByte() }) file.seek(file.filePointer + n)
            else file.write(bytes, at, n)
            at += n
        }
    }

    override fun close() = file.use {
        it.setLength(it.filePointer)
        it.fd.sync()
    }
}

// Copies a machine folder's session, settings, cards and NAND file into `dest`, which must not exist,
// settling an unfinished card or NAND save on the way. The session file is named session.frond. Returns an error
// message, or null; `dest` is removed on any failure or cancel (COPY_CANCELLED). `free` is the room left on the disk.
internal fun copyMachine(from: File, dest: File, free: Long, copyCard: Boolean = true,
                         device: Device? = null, allocated: (File) -> Long = ::allocatedSize, cancelled: () -> Boolean = { false }): String? {
    if (dest.exists()) return "Couldn't duplicate the session."
    val copyFirst = copyCard || device?.nokiaGeosMmc == true
    val copySecond = copyCard || Cards.internalSlot(from, 1)
    val settles = listOfNotNull(if (copyFirst) sdSettleOf(from) else null, sdSettleOf(from, nand = true),
        if (copySecond) sdSettleOf(from, second = true) else null, sdSettleOf(from, cf = true), sdSettleOf(from, jacket = true))
    val frond = sessionFile(from)
    // Setup images are needed until the first save.
    val setupFiles = if (frond == null) PsionProImages.Source.entries.map { it.file }.toMutableList() else mutableListOf()
    if (frond == null && device?.nokiaGeosMmc == true) {
        val image = File(from, NokiaGeosMmc.IMAGE)
        if (java.nio.file.Files.exists(image.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS)) {
            if (!MachineStore.geosFile(from.path, device.id, image.name, true)) return "Invalid MMC image."
            setupFiles.add(image.name)
        }
    }
    // slot.json and slot2.json are written by the duplicate; card files only when the card is copied.
    val files = from.listFiles()?.filter { it.isFile && (it.name in setupFiles || packableName(it.name)) &&
        it.name != "slot.json" && it.name != "slot2.json" &&
        (copyFirst || it.name !in Cards.cardFiles) && (copySecond || it.name != "sd2.frondsd") }.orEmpty()
    val entries = (files.map { file ->
        val source = settles.firstOrNull { it.full != null && file.name == it.sibling }?.full ?: file
        val name = when {
            file == frond -> "session.frond"
            file.name.endsWith(".frond.settings.json") -> "session.frond.settings.json"
            else -> file.name
        }
        name to source
    } + settles.mapNotNull { s -> s.full?.takeIf { files.none { f -> f.name == s.sibling } }?.let { s.sibling to it } })
    val ssds = try { portableCards(from, device) } catch (_: IOException) {
        return if (device?.nokiaGeos == true) "Couldn't read fax pages." else "Couldn't read SSD files."
    }
    // The rx5915's 2 GB flash is mostly holes, and the copy keeps them.
    val sparseNand = frond != null && frondDevice(frond) == "hp-ipaq-rx5915"
    val nandJournal = settles.firstOrNull { it.sibling == NAND_FILE }?.journal
    val needed = entries
        .sumOf { if (it.first == ZaurusImages.CF) allocated(it.second) else if (sparseNand && it.first == NAND_FILE) allocatedSize(it.second) + (nandJournal?.length() ?: 0L)
            else it.second.length() } + ssds.sumOf { it.length() }
    if (free < needed + (16L shl 20)) return "Not enough free space to duplicate this machine. It needs ${needed / 1_000_000 + 1} MB."
    if (!MachineStore.reserve(dest.absoluteFile.parent!!, dest.name)) return "Couldn't duplicate the session."
    return try {
        if (!File(dest, COPY_PART).createNewFile()) throw IOException("no folder")
        val buffer = ByteArray(1 shl 20)
        if (ssds.isNotEmpty()) {
            val folder = File(dest, "cards")
            if (!folder.mkdir()) throw IOException("Couldn't create SSD directory.")
            for (source in ssds) {
                if (cancelled()) throw CancellationException()
                source.copyTo(File(folder, source.name))
            }
        }
        for ((name, source) in entries) {
            if (cancelled()) throw CancellationException()
            val target = File(dest, name)
            if (name == ZaurusImages.CF) {
                copyHoled(source, target) { if (cancelled()) throw CancellationException() }
                continue
            }
            if (name == PsionProImages.Source.BOOT_CARD.file) {
                source.inputStream().use {
                    ZaurusImages.copyImage(it, target, ZaurusImages.MAX_EXTERNAL_CF_BYTES, length = source.length(), cancelled = {
                        if (cancelled()) throw CancellationException()
                        false
                    })
                }
                continue
            }
            if (sparseNand && name == NAND_FILE) {
                val check = { if (cancelled()) throw CancellationException() }
                if (nandJournal == null) copyHoled(source, target, check)
                else HoledOutput(target, check).use { writeSettledSd(source, nandJournal, it) }
                continue
            }
            target.outputStream().use { out ->
                val journal = settles.firstOrNull { it.sibling == name }?.journal
                if (journal != null) writeSettledSd(source, journal, out)
                else source.inputStream().use { input ->
                    while (true) {
                        if (cancelled()) throw CancellationException()
                        val n = input.read(buffer)
                        if (n < 0) break
                        out.write(buffer, 0, n)
                    }
                }
            }
        }
        null
    } catch (e: CancellationException) {
        dest.deleteRecursively()
        COPY_CANCELLED
    } catch (e: Exception) {
        dest.deleteRecursively()
        "Couldn't duplicate the session."
    }
}

private class CancellationException : Exception()

// Deletes machine folder `dir` under its run lock, after its card (when `keepCard`) went back to
// Cards; nothing is removed if that fails. `locked` wraps the removal. Returns an error or null.
internal fun deleteMachine(sessions: File, dir: File, name: String, keepCard: Boolean, cancelled: () -> Boolean = { false },
                           progress: ((Long, Long) -> Unit)? = null, locked: (() -> Unit) -> Unit = { it() }): String? {
    val lock = Cards.tryRunLock(dir) ?: return if (dir.isDirectory) "Stop $name first." else null
    lock.use {
        if (keepCard) Cards.keepCardOf(sessions, dir, cancelled, progress, COPY_CANCELLED)?.let {
            return if (it == "Delete cancelled.") COPY_CANCELLED else it
        }
        var gone = false
        locked {
            gone = MachineStore.removeContents(dir.path, Cards.RUN_LOCK) &&
                File(dir, Cards.RUN_LOCK).delete() && dir.delete()
        }
        return if (gone) null else "Couldn't delete the session."
    }
}

// What a copy of a machine with a card gets: the same card linked to both, a copy of the card, or no card.
enum class CardChoice { LINK, COPY, NONE }

// Copies machine folder `from` into `dest` (which must not exist) with its card as `choice` says,
// as the desktop's duplicate does: Link writes the link in both and leaves the copy's slot empty,
// Copy makes the copy's card a new library card with its own serial, None leaves it out. A copy
// that had a card loads with swap. Source machine held. `dest` is removed on failure.
internal fun duplicateMachine(sessions: File, from: File, dest: File, cancelled: () -> Boolean, wanted: CardChoice, device: Device? = null): String? {
    val frond = sessionFile(from)
    if (frond?.let { DanaSession.independent(it) } == true) {
        if (wanted == CardChoice.LINK) return "Open the machine once to move its cards into Cards."
        if (!dest.mkdir()) return "Couldn't duplicate the session."
        var complete = false
        try {
            if (!File(dest, COPY_PART).createNewFile()) return "Couldn't duplicate the session."
            DanaSession.stage(frond, dest, packed = false, includeCards = wanted == CardChoice.COPY,
                cancelled = cancelled, library = Cards.libraryFor(sessions))
                ?.let { return it }
            Cards.adoptImportedCard(sessions, dest, "${Cards.machineName(from)} card", preserveLinkedKey = true)
                ?.let { return it }
            complete = true
            return null
        } catch (_: IOException) {
            return "Couldn't duplicate the session."
        } finally {
            if (!complete) dropDuplicate(sessions, dest)
        }
    }
    val failed = "Couldn't duplicate the session."
    val library = Cards.libraryFor(sessions)
    Cards.reconcile(sessions, from)?.let { return it }
    // Each slot as the first one: its card, the card the copy links to, and whether it had one.
    class SlotCopy(val slot: Cards.Slot, val card: Cards.Card?, val holds: Boolean, val linkTo: String?)
    val copies = (0 until Cards.SLOTS).map { n ->
        val slot = Cards.readSlot(from, n)
        val cardFile = Cards.cardFileIn(from, n)
        val card = if (cardFile != null) slot.card?.let { Cards.readCard(Cards.entryDir(library, it)) } else null
        val holds = cardFile != null && card != null
        if (cardFile != null && !holds) return failed
        SlotCopy(slot, card, holds, slot.link ?: if (holds) slot.card else null)
    }
    val choice = MachineStore.duplicateChoice(wanted, copies.any { it.holds || it.linkTo != null },
        copies.any { !it.holds && it.linkTo != null }) ?: return "Its card isn't in it. Link it or leave it out."
    // frond-68k's saved changes beside a card go into its file first, so the copy has them.
    if (choice == CardChoice.COPY)
        for (n in 0 until Cards.SLOTS) if (copies[n].holds) Cards.settleGenerations(library, from, n)?.let { return it }
    copyMachine(from, dest, Cards.freeSpace(sessions), copyCard = choice == CardChoice.COPY, device = device, cancelled = cancelled)?.let { return it }
    val made = mutableListOf<File>()
    val relinked = mutableListOf<Int>()  // slots of `from` whose link was rewritten
    fun undo() {
        relinked.forEach { n -> Cards.writeSlot(from, copies[n].slot, n) }
        made.forEach { it.deleteRecursively() }
        dest.deleteRecursively()
    }
    Cards.LibraryLock(library).use { lock ->
        if (!lock.ok) { dest.deleteRecursively(); return Cards.BUSY }
        copies.forEachIndexed { n, c ->
            val had = c.holds || c.linkTo != null
            // A frond-68k save links its cards by path into the first machine's folder, so each slot
            // it lists loads empty in the copy and the copy's own card goes in by path after start.
            val listed = Cards.linkedRowFor(frond, n) != null
            var copySlot = Cards.Slot(present = true, swap = c.slot.swap || had || listed, link = if (choice == CardChoice.LINK) c.linkTo else null)
            if (choice == CardChoice.COPY && c.holds && c.card != null) {
                val card = c.card.copy(id = Cards.newId(), identity = Cards.newIdentity(), name = Cards.freeCardName(library, c.card.name),
                    created = Cards.now(), machine = dest.name)
                copySlot = copySlot.copy(card = card.id, name = card.name)
                val entry = Cards.entryDir(library, card.id)
                if (!entry.mkdirs() || !Cards.writeCard(entry, card)) { entry.deleteRecursively(); undo(); return failed }
                made += entry
            }
            if ((c.slot.present || had || listed) && !Cards.writeSlot(dest, copySlot, n)) { undo(); return failed }
        }
        copies.forEachIndexed { n, c ->
            if (choice != CardChoice.LINK || c.linkTo == null || c.slot.link == c.linkTo) return@forEachIndexed
            if (!Cards.writeSlot(from, c.slot.copy(present = true, link = c.linkTo), n)) { undo(); return failed }
            relinked += n
        }
    }
    return null
}

// Removes a duplicate that failed after its card entry was made.
internal fun dropDuplicate(sessions: File, dest: File) {
    val library = Cards.libraryFor(sessions)
    for (n in 0 until Cards.SLOTS)
        Cards.readSlot(dest, n).card?.let { id -> if (Cards.readCard(Cards.entryDir(library, id))?.machine == dest.name) Cards.entryDir(library, id).deleteRecursively() }
    dest.deleteRecursively()
}
