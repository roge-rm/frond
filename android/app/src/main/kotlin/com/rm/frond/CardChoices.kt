package com.rm.frond

import java.io.File

// What the Cards screen, the New card and Link dialogs and the running machine's card picker
// offer, from the device profiles and the library. Plain data, so the JVM tests can check it.
object CardChoices {
    // ---- Types and sizes ----
    private val classicImageMax = Device.SD_SIZES.last().toLong() shl 20
    internal val maxImageBytes: Long get() =
        maxOf(classicImageMax + 4096, Device.entries.mapNotNull { it.sdhcFamily()?.maxBytes }.maxOrNull() ?: 0L)

    // MMC cards use the same file format as SD cards.
    fun deviceTakesKind(device: Device, kind: String): Boolean = if (device.runs68k)
        device.storageSlots.indices.any { Cards.linkedFamily(device, kind, it) != null }
    else when (kind) {
        "sd" -> device.sdSlot
        "mmc" -> device.storageSlot == "mmc"
        "pc-card" -> device.psionSeries7Family
        "ms" -> device.memoryStick && device.msSizes.isNotEmpty()
        else -> device.memoryStick && device.msProMax >= 256
    }

    // Whether `device` takes the card, and when it doesn't, whether only its size is wrong.
    // Sizes in MiB for SD and Pro, MB for a classic stick.
    fun fits(device: Device, kind: String, size: Int, n: Int = 0): Boolean = deviceTakesKind(device, kind, n) && Cards.deviceTakes(device, kind, size, n)

    // Kinds slot `n` takes: the second slot is SD only (SD or MMC on the Dana).
    fun deviceTakesKind(device: Device, kind: String, n: Int): Boolean = deviceTakesKind(device, kind) && Cards.hasRemovableSlot(device, n) &&
        if (device.runs68k) Cards.linkedFamily(device, kind, n) != null else (n == 0 || kind == "sd")

    fun tooBig(device: Device, kind: String, size: Int, n: Int = 0): Boolean {
        if (!deviceTakesKind(device, kind, n) || fits(device, kind, size, n)) return false
        return when (kind) {
            "sd" -> (size.toLong() shl 20) > device.sdMax
            "mmc" -> (size.toLong() shl 20) > (if (device.storageSlot == "mmc") device.sdMax else 256L shl 20)
            "pc-card" -> (size.toLong() shl 20) > (Cards.linkedFamily(device, kind, n)?.maxBytes ?: device.sdMax)
            "ms" -> size > (device.msSizes.maxOrNull() ?: 0)
            else -> size > device.msProMax
        }
    }

    private fun allSizes(kind: String, highCapacity: Boolean) = when (kind) {
        "sd" -> Device.SD_SIZES + if (highCapacity) Device.SDHC_SIZES else emptyList()
        "mmc", "pc-card" -> Device.SD_SIZES
        "ms" -> Device.MEMORY_STICK_SIZES
        else -> Device.MEMORY_STICK_PRO_SIZES
    }

    // Sizes some device takes, smallest first.
    fun sizesFor(kind: String, devices: List<Device> = Device.entries, highCapacity: Boolean = true): List<Int> =
        allSizes(kind, highCapacity).filter { size -> devices.any { device -> (0 until slotsOf(device)).any { fits(device, kind, size, it) } } }

    // The kinds some device takes: SD, then classic sticks, then Pro.
    fun kindsTaken(devices: List<Device> = Device.entries): List<String> =
        listOf("sd", "pc-card", "ms", "ms-pro").filter { sizesFor(it, devices).isNotEmpty() }

    // What New card offers: the kinds, with MMC after SD when some device takes it.
    fun typesTaken(devices: List<Device> = Device.entries): List<String> =
        kindsTaken(devices).toMutableList().apply { if (sizesFor("mmc", devices).isNotEmpty()) add(indexOf("sd") + 1, "mmc") }

    // The New card dialog's types: all of them, or the ones `device` takes.
    fun kindsFor(device: Device?, devices: List<Device> = Device.entries, n: Int = 0): List<String> =
        typesTaken(devices).filter { device == null || deviceTakesKind(device, it, n) }

    class SizeOption(val size: Int, val label: String, val enabled: Boolean)

    // The New card sizes for `kind`; for a machine's picker, sizes past what it takes are greyed
    // "Too big for <device>" and sizes it doesn't take for another reason aren't offered.
    fun sizeOptions(kind: String, device: Device?, devices: List<Device> = Device.entries, n: Int = 0): List<SizeOption> =
        sizesFor(kind, devices, highCapacity = device == null || device.sdhcFamily() != null).mapNotNull { size ->
            val label = sizeLabel(kind, size)
            when {
                device == null || fits(device, kind, size, n) -> SizeOption(size, label, true)
                tooBig(device, kind, size, n) -> SizeOption(size, "$label · Too big for ${device.label}", false)
                else -> null
            }
        }

    // 128 MB when it can be had (a stick's default), else the smallest that fits.
    fun defaultSize(options: List<SizeOption>): Int? =
        options.firstOrNull { it.enabled && it.size == 128 }?.size ?: options.firstOrNull { it.enabled }?.size

    // "32 MB", or "Pro · 1 GB" for a Memory Stick Pro.
    fun sizeText(card: Cards.Card): String {
        val size = sizeLabel(card.kind, Cards.sizeOf(card.kind, card.bytes))
        return when {
            card.kind == "ms-pro" -> "Pro · $size"
            Cards.takeKind(card) == "mmc" -> "MMC · $size"
            Cards.takeKind(card) == "pc-card" -> "PC Card · $size"
            else -> size
        }
    }

    private fun sizeLabel(kind: String, mib: Int): String =
        if (kind == "sd" && mib == Device.SDHC_SIZES.last()) "32 GB" else Device.sizeLabel(mib)

    private fun tooBig(device: Device, card: Cards.Card, n: Int): Boolean {
        val kind = Cards.takeKind(card)
        return if (kind == "sd") card.bytes > device.sdMax
        else tooBig(device, kind, Cards.sizeOf(card.kind, card.bytes), n)
    }

    fun mmcImageFits(bytes: Long, devices: List<Device> = Device.entries): Boolean =
        netPadMmcFamily.accepts(bytes) || devices.any { device ->
            Cards.linkedFamily(device, "mmc", 0)?.accepts(bytes) == true ||
                (device.storageSlot == "mmc" &&
                    device.storageSlots.firstOrNull()?.families?.any { it.protocol == "mmc" && it.accepts(bytes) } == true)
        }

    fun pcCardImageFits(bytes: Long, devices: List<Device> = Device.entries): Boolean =
        bytes % 512 == 0L && bytes in (32L shl 20)..(1886L shl 20) &&
            devices.any {
                (it.psionSeries7Family && bytes in it.sdMin..it.sdMax) ||
                    it.storageSlots.indices.any { n -> Cards.linkedFamily(it, "pc-card", n)?.accepts(bytes) == true }
            }

    // What an image file holds from its first bytes and size: "ms" for a Frond stick file, else the
    // raw kinds some device takes at that size (SD, MMC, a PC card, a classic stick's logical image and Pro can fit).
    // Empty when none does.
    fun imageKinds(head: ByteArray, bytes: Long, devices: List<Device> = Device.entries): List<String> {
        val magic = head.copyOf(8)
        if (magic.contentEquals("FRONDMS\u0000".toByteArray(Charsets.US_ASCII))) return listOf("ms")
        if (magic.contentEquals("FRONDSD\u0000".toByteArray(Charsets.US_ASCII))) return emptyList()
        if (bytes <= 0 || bytes % 512 != 0L) return emptyList()
        val kinds = mutableListOf<String>()
        if (bytes >= (32L shl 20) && devices.any {
                if (it.sdhcFamily() != null) Cards.sdBytesFit(it, bytes)
                else deviceTakesKind(it, "sd") && bytes <= classicImageMax && bytes in it.sdMin..it.sdMax
            }) kinds += "sd"
        if (mmcImageFits(bytes, devices)) kinds += "mmc"
        if (pcCardImageFits(bytes, devices)) kinds += "pc-card"
        // An exact stick size is far more likely a stick than an SD card, so it comes first and is picked.
        val stick = stickOfLogicalBytes(bytes)
        if (stick != null && devices.any { fits(it, "ms", stick) }) kinds.add(0, "ms")
        if (bytes % (1 shl 20) == 0L && (bytes shr 20).toInt() in Device.MEMORY_STICK_PRO_SIZES &&
            devices.any { fits(it, "ms-pro", (bytes shr 20).toInt()) }) kinds += "ms-pro"
        return kinds
    }

    // The classic stick size in MB whose raw logical image (as CloudpilotEmu or a PC sees the stick)
    // is exactly `bytes`, or null. A stick of n segments of 512 blocks holds n * 496 - 2 logical
    // blocks of 16 pages (4 and 8 MB) or 32 pages, 512 bytes each, as frondMsLayout in the core.
    fun stickOfLogicalBytes(bytes: Long): Int? =
        listOf(Triple(4, 512, 16), Triple(8, 1024, 16), Triple(16, 1024, 32), Triple(32, 2048, 32),
            Triple(64, 4096, 32), Triple(128, 8192, 32))
            .firstOrNull { (_, blocks, pages) -> (blocks / 512 * 496 - 2).toLong() * pages * 512 == bytes }?.first

    // ---- Machines and rows ----

    // One slot of a machine: `n` 0 for the first, 1 for the Zodiac's second SD slot.
    class Machine(val dir: File, val name: String, val device: Device, val slot: Cards.Slot, val cardFile: String?, val running: Boolean,
                  val n: Int = 0, val slots: Int = 1) {
        // "Zodiac · Card 2" on a two-slot machine, else the machine's name.
        val label: String get() = if (slots > 1) "$name · Card ${n + 1}" else name
        val ref: Cards.SlotRef get() = Cards.SlotRef(dir, n)
    }

    fun slotsOf(device: Device) = (0 until Cards.SLOTS).count { Cards.hasRemovableSlot(device, it) }

    // Each slot of the saved machines with a card slot, by name. `held` is the caller's own
    // machine, which isn't running elsewhere.
    fun machines(sessions: File, held: File? = null): List<Machine> =
        sessions.listFiles { f -> f.isDirectory && !f.name.startsWith(".") }.orEmpty().flatMap { dir ->
            if (sessionFile(dir) == null) return@flatMap emptyList()
            val device = Cards.machineDevice(dir) ?: return@flatMap emptyList()
            if (listOf("sd", "mmc", "pc-card", "ms", "ms-pro").none { deviceTakesKind(device, it) }) return@flatMap emptyList()
            val own = held != null && held.canonicalFile == dir.canonicalFile
            val running = !own && (Cards.tryRunLock(dir)?.also { it.close() } == null)
            val slots = slotsOf(device)
            val name = Cards.machineName(dir)
            (0 until slots).map { n -> Machine(dir, name, device, Cards.readSlot(dir, n), Cards.cardFileIn(dir, n), running, n, slots) }
        }.sortedWith(compareBy({ it.name.lowercase() }, { it.n }))

    class Row(
        val card: Cards.Card,
        val inDrawer: Boolean,
        val holder: String?, // the name of the machine it's in, with the slot on a two-slot machine
        val holderDir: File?,
        val holderRunning: Boolean,
        val links: List<String>, // names of the machines linked to it
        val holderSlot: Int = 0,
    ) {
        val inMachine: Boolean get() = !inDrawer
    }

    fun rows(sessions: File, held: File? = null): List<Row> {
        val library = Cards.libraryFor(sessions)
        val all = machines(sessions, held)
        return Cards.entries(library).map { e ->
            val links = all.filter { it.slot.link == e.card.id }.map { it.label }
            val holder = if (e.inDrawer) null
                else all.firstOrNull { it.slot.card == e.card.id && it.cardFile == Cards.machineFileOf(e.card.kind, it.n) }
            // A machine that isn't saved yet isn't listed but still holds it.
            val hint = if (!e.inDrawer && holder == null) e.card.machine?.let { File(sessions, it) } else null
            val hintSlot = hint?.let { h -> (0 until Cards.SLOTS).firstOrNull { Cards.readSlot(h, it).card == e.card.id } } ?: 0
            Row(e.card, e.inDrawer, holder?.label ?: hint?.let { Cards.machineName(it) }, holder?.dir ?: hint,
                holder?.running ?: (hint != null && (held == null || held.canonicalFile != hint.canonicalFile) &&
                    Cards.tryRunLock(hint)?.also { it.close() } == null), links, holder?.n ?: hintSlot)
        }.sortedBy { it.card.name.lowercase() }
    }

    // "In Palm TX", "Free" or "Not in a machine", then the machines a linked card goes with.
    fun statusText(row: Row): String {
        val where = row.holder?.let { "In $it" } ?: if (row.links.isNotEmpty()) "Free" else "Not in a machine"
        return if (row.links.isEmpty()) where else "$where · Linked to ${row.links.joinToString(", ")}"
    }

    fun sections(rows: List<Row>): List<Pair<String, List<Row>>> = buildList {
        add("SD cards" to rows.filter { it.card.kind == "sd" && Cards.takeKind(it.card) != "pc-card" })
        val pc = rows.filter { Cards.takeKind(it.card) == "pc-card" }
        if (pc.isNotEmpty()) add("PC Cards" to pc)
        add("Memory Sticks" to rows.filter { it.card.kind != "sd" })
    }

    // ---- The running machine's picker ----

    class Choice(val id: String?, val text: String, val enabled: Boolean)

    // No card, then the cards slot `n` of `device` takes; one in another machine or slot greyed
    // "In X", one too big greyed "Too big for <device>".
    fun pickerChoices(sessions: File, machineDir: File, device: Device, n: Int = 0): List<Choice> {
        val mine = machineDir.canonicalFile
        return listOf(Choice(null, "No card", true)) + rows(sessions, machineDir).mapNotNull { r ->
            val kind = Cards.takeKind(r.card)
            if (!deviceTakesKind(device, kind, n)) return@mapNotNull null
            val ok = Cards.deviceTakes(device, r.card, n)
            if (!ok && !tooBig(device, r.card, n)) return@mapNotNull null
            val here = r.holderDir?.canonicalFile == mine && r.holderSlot == n
            val text = "${r.card.name} · ${sizeText(r.card)}"
            when {
                !ok -> Choice(r.card.id, "$text · Too big for ${device.label}", false)
                r.holder != null && !here -> Choice(r.card.id, "$text · In ${r.holder}", false)
                else -> Choice(r.card.id, text, true)
            }
        }
    }

    // The choice to start on: the machine's card when it can be picked, else No card.
    fun pickerStart(choices: List<Choice>, current: String?): String? =
        choices.firstOrNull { it.id == current && it.enabled }?.id

    // ---- Add device ----

    // No card, then the drawer cards slot `n` of `device` takes, by name: (id or "", text).
    fun startCardChoices(sessions: File, device: Device, n: Int): List<Pair<String, String>> =
        listOf("" to "No card") + Cards.entries(Cards.libraryFor(sessions)).filter { e ->
            e.inDrawer && Cards.deviceTakes(device, e.card, n)
        }.sortedBy { it.card.name.lowercase() }.map { it.card.id to "${it.card.name} · ${sizeText(it.card)}" }

    // ---- Link dialog ----

    class LinkOption(val ref: Cards.SlotRef, val text: String, val enabled: Boolean, val checked: Boolean) {
        val dir: File get() = ref.dir
    }

    // Machine slots that take card `id`'s kind, "Name · Device" ("Name · Card 2 · Device" on a
    // two-slot machine), greyed when too big, when they hold another card or when they're running.
    // `tick` starts ticked if it can be.
    fun linkOptions(sessions: File, id: String, held: File? = null, tick: Cards.SlotRef? = null): List<LinkOption> {
        val library = Cards.libraryFor(sessions)
        val card = Cards.readCard(Cards.entryDir(library, id)) ?: return emptyList()
        val names = Cards.entries(library).associate { it.card.id to it.card.name }
        val kind = Cards.takeKind(card)
        return machines(sessions, held).mapNotNull { m ->
            if (!deviceTakesKind(m.device, kind, m.n)) return@mapNotNull null
            val ok = Cards.deviceTakes(m.device, card, m.n)
            if (!ok && !tooBig(m.device, card, m.n)) return@mapNotNull null
            var text = "${m.label} · ${m.device.label}"
            var enabled = true
            when {
                !ok -> { text += " · Too big for ${m.device.label}"; enabled = false }
                m.cardFile != null && m.slot.card != id -> {
                    text += " · Has ${names[m.slot.card] ?: Cards.kindName(Cards.kindOfFile(m.cardFile))}, take it out first"
                    enabled = false
                }
                m.running -> { text += " · Running"; enabled = false }
                m.slot.link != null && m.slot.link != id -> text += " · Linked to ${names[m.slot.link] ?: "another card"}"
            }
            val ticked = m.slot.link == id || (enabled && tick != null && tick.key == m.ref.key)
            LinkOption(m.ref, text, enabled, ticked)
        }
    }

    // The slots linked to card `id` other than `ref`, for setLinks to keep when `ref` is unlinked.
    fun linksWithout(sessions: File, id: String, ref: Cards.SlotRef): List<Cards.SlotRef> =
        machines(sessions, ref.dir).filter { it.slot.link == id && it.ref.key != ref.key }.map { it.ref }

    // ---- Machine dialogs ----

    // What Duplicate offers for machine `dir`: nothing when it has no card (the copy is made as
    // before), Link, Copy and No card when it holds one, Link and No card when its linked card is
    // elsewhere. Link comes first.
    fun duplicateChoices(sessions: File, dir: File): List<CardChoice> {
        if (sessionFile(dir)?.let { DanaSession.independent(it) } == true)
            return listOf(CardChoice.COPY, CardChoice.NONE)
        val library = Cards.libraryFor(sessions)
        var holdsAll = true
        var any = false
        for (n in 0 until Cards.SLOTS) {
            val slot = Cards.readSlot(dir, n)
            val file = Cards.cardFileIn(dir, n)
            val holds = file != null && slot.card != null && Cards.readCard(Cards.entryDir(library, slot.card)) != null
            when {
                holds -> any = true
                file != null -> return emptyList() // a card not in Cards yet: copied with the machine
                slot.link != null && Cards.readCard(Cards.entryDir(library, slot.link)) != null -> { any = true; holdsAll = false }
            }
        }
        return when {
            !any -> emptyList()
            holdsAll -> listOf(CardChoice.LINK, CardChoice.COPY, CardChoice.NONE)
            else -> listOf(CardChoice.LINK, CardChoice.NONE)
        }
    }

    // The card Duplicate and Delete name: the one in the machine, else the one it's linked to; both
    // slots' on a two-slot machine, "A and B".
    fun cardNameOf(sessions: File, dir: File): String? = cardNamesOf(sessions, dir).takeIf { it.isNotEmpty() }?.joinToString(" and ")

    fun cardNamesOf(sessions: File, dir: File): List<String> {
        val library = Cards.libraryFor(sessions)
        return (0 until Cards.SLOTS).mapNotNull { n ->
            val slot = Cards.readSlot(dir, n)
            val id = (if (Cards.cardFileIn(dir, n) != null) slot.card else null) ?: slot.link ?: return@mapNotNull null
            Cards.readCard(Cards.entryDir(library, id))?.name
        }
    }

    fun choiceLabel(choice: CardChoice) = when (choice) {
        CardChoice.LINK -> "Link"
        CardChoice.COPY -> "Copy"
        CardChoice.NONE -> "No card"
    }

    // `copyName` is what Copy names the new card ("Games 2").
    fun duplicateClause(choice: CardChoice, card: String, copyName: String, machine: String) = when (choice) {
        CardChoice.LINK -> "The copy shares $card with $machine."
        CardChoice.COPY -> if (copyName.isEmpty()) "The copy gets its own cards." else "The copy gets its own card, $copyName."
        CardChoice.NONE -> "The copy has no card."
    }

    // The Delete machine dialog's clause, when the machine holds a card.
    fun deleteClause(sessions: File, dir: File): String? {
        if (Cards.internalSlot(dir, 0) && File(dir, "sd.frondsd").isFile) return "Its MMC image will also be deleted."
        val held = (0 until Cards.SLOTS).filter { Cards.cardFileIn(dir, it) != null }
        if (held.isEmpty()) return null
        val names = held.map { n -> Cards.readSlot(dir, n).card?.let { Cards.readCard(Cards.entryDir(Cards.libraryFor(sessions), it))?.name } }
        if (names.size > 1) return if (names.all { it != null }) "Its cards ${names.joinToString(" and ")} stay in Cards." else "Its cards stay in Cards."
        val name = names[0]
        return if (name == null) "Its card stays in Cards." else "Its card $name stays in Cards."
    }
}
