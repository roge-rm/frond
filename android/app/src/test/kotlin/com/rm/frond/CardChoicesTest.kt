package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

// What the Cards screen, New card, Link and the running machine's picker offer (CardChoices).
class CardChoicesTest {
    @get:Rule val tmp = TemporaryFolder()
    private lateinit var sessions: File
    private lateinit var library: File
    private val tx = Device.TX
    private val e2 = Device.E2
    private val tg50 = Device.byId("sony-clie-tg50")!!
    private val ipaq210 = Device.byId("hp-ipaq-210")!!

    @Before fun setUp() {
        sessions = File(tmp.newFolder("files"), "sessions").apply { mkdirs() }
        library = Cards.libraryFor(sessions)
    }

    // A saved machine: <id>.json, a .frond (only its presence matters here) and slot.json.
    private fun machine(name: String, device: Device, slot: Cards.Slot? = null, cardFile: String? = null): File {
        val dir = File(sessions, name.lowercase().replace(' ', '-')).apply { mkdirs() }
        File(dir, "${dir.name}.json").writeText("""{"name":"$name","device":"${device.id}","created":1,"used":0}""")
        File(dir, "session.frond").writeBytes(ByteArray(16))
        if (slot != null) assertTrue(Cards.writeSlot(dir, slot))
        if (cardFile != null) File(dir, cardFile).writeBytes(ByteArray(64))
        return dir
    }

    // A library card of `mib` MiB (MB for a classic stick), in the drawer or in `holder`.
    private fun card(name: String, kind: String = "sd", mib: Int = 64, holder: File? = null, logicalBytes: Long? = null): Cards.Card {
        val bytes = logicalBytes ?: if (kind == "ms") Device.memoryStickPhysicalBytes(mib) / 521 * 512 else mib.toLong() shl 20
        val card = Cards.Card(Cards.newId(), name, kind, Cards.now(), holder?.name, bytes, Cards.newIdentity(), false)
        val dir = Cards.entryDir(library, card.id).apply { mkdirs() }
        assertTrue(Cards.writeCard(dir, card))
        val file = Cards.fileOfKind(kind)
        if (holder == null) File(dir, file).writeBytes(ByteArray(64))
        else {
            File(holder, file).writeBytes(ByteArray(64))
            val slot = Cards.readSlot(holder)
            assertTrue(Cards.writeSlot(holder, slot.copy(present = true, card = card.id, name = name)))
        }
        return card
    }

    // ---- Sizes ----

    @Test fun typesShowWhenSomeDeviceTakesThem() {
        assertEquals(listOf("sd", "pc-card", "ms", "ms-pro"), CardChoices.kindsTaken())
        assertEquals(listOf("sd"), CardChoices.kindsFor(tx))
        assertEquals(listOf("ms", "ms-pro"), CardChoices.kindsFor(tg50))
        assertEquals(listOf("sd"), CardChoices.kindsTaken(listOf(tx, e2)))
        assertEquals(emptyList<String>(), CardChoices.kindsFor(Device.byId("palm-iiix")))
    }

    @Test fun pSeriesCardChoices() {
        for (model in listOf("p800", "p900", "p910")) {
            val phone = checkNotNull(Device.byId("sonyericsson-$model"))
            assertEquals(listOf(16, 32, 64, 128), phone.msSizes)
            assertEquals(if (model == "p910") listOf("ms", "ms-pro") else listOf("ms"), CardChoices.kindsFor(phone))
            assertEquals(model == "p910", CardChoices.fits(phone, "ms-pro", 1024))
            assertFalse(CardChoices.fits(phone, "ms-pro", 1886))
        }
    }

    @Test fun nokiaSeries80TakesMmcCardsUpTo2Gb() {
        for (id in listOf("nokia-9300", "nokia-9300i", "nokia-9500")) {
            val phone = checkNotNull(Device.byId(id))
            assertEquals(listOf("mmc"), listOf("sd", "mmc", "pc-card", "ms").filter { CardChoices.deviceTakesKind(phone, it) })
            assertTrue(Device.SD_SIZES.all { CardChoices.fits(phone, "mmc", it) })
            assertEquals(Device.SD_SIZES, CardChoices.sizesFor("mmc", listOf(phone)))
            val family = phone.storageSlots.single().families.single()
            assertTrue(family.accepts(2048L shl 20))
            assertFalse(family.accepts((32L shl 20) + 512))
            assertFalse(family.accepts((1886L shl 20) + 512))
            assertFalse(family.accepts(16L shl 20))
        }
        // A 1 GiB card has the largest size field with 512-byte blocks. The Nokia 770 takes it.
        assertTrue(checkNotNull(Device.byId("nokia-770")).storageSlots.single().families.single().accepts(1024L shl 20))
    }

    @Test fun sizesGoSmallestToLargest() {
        val labels = { kind: String, device: Device? -> CardChoices.sizeOptions(kind, device).map { it.label } }
        assertEquals(listOf("32 MB", "64 MB", "128 MB", "256 MB", "512 MB", "1 GB", "2 GB", "4 GB", "8 GB", "16 GB", "32 GB"), labels("sd", null))
        assertEquals(listOf("4 MB", "8 MB", "16 MB", "32 MB", "64 MB", "128 MB"), labels("ms", null))
        assertEquals(listOf("256 MB", "512 MB", "1 GB", "2 GB"), labels("ms-pro", null))
        // Classic sticks come before Pro in the type list, so the stick sizes run on into Pro.
        assertEquals(listOf(4, 8, 16, 32, 64, 128, 256, 512, 1024, 1886),
            CardChoices.kindsFor(tg50).flatMap { k -> CardChoices.sizeOptions(k, tg50).map { it.size } })
    }

    @Test fun sdhcNewCardsAreOfferedOnlyByTheIpaq210() {
        val highCapacity = listOf(4096, 8192, 16384, 30436)
        assertEquals(Device.SD_SIZES + highCapacity, ipaq210.sdSizes)
        assertEquals(highCapacity, CardChoices.sizeOptions("sd", ipaq210).takeLast(4).filter { it.enabled }.map { it.size })
        assertEquals("32 GB", CardChoices.sizeOptions("sd", ipaq210).last().label)
        assertEquals("32 GB", CardChoices.sizeText(card("Large", mib = 30436)))
        assertTrue((Device.entries - ipaq210).all { device -> highCapacity.none { CardChoices.fits(device, "sd", it) } })
        assertEquals(Device.SD_SIZES, CardChoices.sizesFor("sd", highCapacity = false))
    }

    @Test fun tooBigSizesAreGreyedForTheMachine() {
        val e2Sizes = CardChoices.sizeOptions("sd", e2)
        assertEquals("2 GB · Too big for Tungsten E2", e2Sizes.last().label)
        assertFalse(e2Sizes.last().enabled)
        assertTrue(e2Sizes.dropLast(1).all { it.enabled })
        assertTrue(CardChoices.sizeOptions("sd", tx).all { it.enabled })
        // A device with only part of the range: sizes it doesn't take for other reasons aren't listed.
        val small = tx.copy(sdMin = 128L shl 20, sdMax = 512L shl 20)
        assertEquals(listOf("128 MB", "256 MB", "512 MB", "1 GB · Too big for Palm TX", "2 GB · Too big for Palm TX"),
            CardChoices.sizeOptions("sd", small).map { it.label })
    }

    @Test fun defaultSizeIs128MbWhenItFits() {
        assertEquals(128, CardChoices.defaultSize(CardChoices.sizeOptions("ms", tg50)))
        assertEquals(128, CardChoices.defaultSize(CardChoices.sizeOptions("sd", e2)))
        assertEquals(256, CardChoices.defaultSize(CardChoices.sizeOptions("ms-pro", tg50)))
        assertNull(CardChoices.defaultSize(emptyList()))
    }

    @Test fun imageKindsFromHeaderAndSize() {
        val none = ByteArray(8)
        assertEquals(listOf("ms"), CardChoices.imageKinds("FRONDMS\u0000".toByteArray(), 100))
        assertEquals(emptyList<String>(), CardChoices.imageKinds("FRONDSD\u0000".toByteArray(), 32L shl 20))
        assertEquals(listOf("sd", "mmc", "pc-card"), CardChoices.imageKinds(none, 64L shl 20))
        assertEquals(listOf("sd", "mmc", "pc-card", "ms-pro"), CardChoices.imageKinds(none, 256L shl 20))
        assertEquals(listOf("mmc"), CardChoices.imageKinds(none, 16L shl 20))
        assertEquals(emptyList<String>(), CardChoices.imageKinds(none, (8L shl 20) + 512))
        assertEquals(emptyList<String>(), CardChoices.imageKinds(none, (64L shl 20) + 1))
    }

    @Test fun sdhcImportsRequireTheIpaqAndWhole512KibUnits() {
        val raw = ByteArray(8)
        val twoGib = 2L shl 30
        val unit = 512L shl 10
        val limit = ipaq210.sdMax
        assertEquals(limit, CardChoices.maxImageBytes)
        assertEquals(listOf("sd"), CardChoices.imageKinds(raw, twoGib, listOf(ipaq210)))
        assertEquals(listOf("sd"), CardChoices.imageKinds(raw, twoGib + unit))
        assertEquals(listOf("sd"), CardChoices.imageKinds(raw, limit))
        assertEquals(emptyList<String>(), CardChoices.imageKinds(raw, twoGib + unit, Device.entries - ipaq210))
        assertEquals(emptyList<String>(), CardChoices.imageKinds(raw, twoGib + 512))
        assertEquals(emptyList<String>(), CardChoices.imageKinds(raw, limit + unit))
    }

    // A raw logical classic stick image, as CloudpilotEmu or a PC sees the stick: user blocks of
    // n * 496 - 2 per 512-block segment, 16 KB blocks from 16 MB up.
    @Test fun rawLogicalStickImageIsOfferedAsAStick() {
        val none = ByteArray(8)
        assertEquals(128, CardChoices.stickOfLogicalBytes(7934L * 16384))
        assertEquals(4, CardChoices.stickOfLogicalBytes(494L * 8192))
        assertEquals(32, CardChoices.stickOfLogicalBytes(1982L * 16384))
        assertNull(CardChoices.stickOfLogicalBytes(128L shl 20))
        // The Nokia 770 takes RS-MMC up to 1 GB.
        assertEquals(listOf("ms", "sd", "mmc", "pc-card"), CardChoices.imageKinds(none, 7934L * 16384))
        assertEquals(listOf("ms", "sd", "mmc", "pc-card"), CardChoices.imageKinds(none, 3966L * 16384))
        assertEquals(listOf("ms", "mmc"), CardChoices.imageKinds(none, 1982L * 16384))
        // The 4 MB stick's logical image also fits the 9210 and 9210i MMC slots.
        val small = 494L * 8192
        assertEquals(listOf("ms", "mmc"), CardChoices.imageKinds(none, small))
        assertEquals(listOf("ms"), CardChoices.imageKinds(none, small, Device.entries.filterNot { it.linda }))
        assertEquals(listOf("sd"), CardChoices.imageKinds(none, 7934L * 16384, listOf(e2)))
    }

    @Test fun geosMmcIsSeparateFromTheLibrary() {
        for (id in listOf("nokia-9110", "nokia-9110i")) {
            val phone = checkNotNull(Device.byId(id))
            assertFalse(CardChoices.deviceTakesKind(phone, "mmc"))
            assertFalse(CardChoices.mmcImageFits(494L * 8192, listOf(phone)))
            assertTrue(CardChoices.sizesFor("mmc", listOf(phone)).isEmpty())
            assertTrue(CardChoices.typesTaken(listOf(phone)).isEmpty())
        }
    }

    // ---- Cards screen ----

    @Test fun rowsSayWhereEachCardIs() {
        val holder = machine("Palm TX", tx)
        val spare = machine("Spare", tx)
        val games = card("Games", holder = holder)
        card("Books")
        val maps = card("Maps")
        assertTrue(Cards.writeSlot(spare, Cards.readSlot(spare).copy(present = true, link = maps.id)))
        assertTrue(Cards.writeSlot(holder, Cards.readSlot(holder).copy(link = games.id)))
        card("Stick", kind = "ms", mib = 16)
        val rows = CardChoices.rows(sessions)
        assertEquals(listOf("Books", "Games", "Maps", "Stick"), rows.map { it.card.name })
        assertEquals(listOf("Not in a machine", "In Palm TX · Linked to Palm TX", "Free · Linked to Spare", "Not in a machine"),
            rows.map { CardChoices.statusText(it) })
        assertEquals(listOf(false, true, false, false), rows.map { it.inMachine })
        val sections = CardChoices.sections(rows)
        assertEquals(listOf("SD cards", "Memory Sticks"), sections.map { it.first })
        assertEquals(listOf("Stick"), sections[1].second.map { it.card.name })
        assertEquals("16 MB", CardChoices.sizeText(rows.last().card))
    }

    @Test fun aRunningHolderShowsAsRunning() {
        val holder = machine("Palm TX", tx)
        card("Games", holder = holder)
        Cards.tryRunLock(holder)!!.use {
            assertTrue(CardChoices.rows(sessions).single().holderRunning)
            // Its own process holds it: not running elsewhere.
            assertFalse(CardChoices.rows(sessions, holder).single().holderRunning)
        }
        assertFalse(CardChoices.rows(sessions).single().holderRunning)
    }

    // ---- Picker ----

    @Test fun pickerGreysCardsInOtherMachinesAndTooBig() {
        val mine = machine("Tungsten", e2)
        val other = machine("Palm TX", tx)
        card("Games", holder = other)
        card("Big", mib = 1886)
        card("Books", mib = 128)
        val here = card("Here", holder = mine)
        card("Stick", kind = "ms", mib = 16)
        val choices = CardChoices.pickerChoices(sessions, mine, e2)
        assertEquals(listOf("No card", "Big · 2 GB · Too big for Tungsten E2", "Books · 128 MB", "Games · 64 MB · In Palm TX", "Here · 64 MB"),
            choices.map { it.text })
        assertEquals(listOf(true, false, true, false, true), choices.map { it.enabled })
        assertEquals(here.id, CardChoices.pickerStart(choices, here.id))
        // A card that can't be picked starts on No card.
        assertNull(CardChoices.pickerStart(choices, choices[1].id))
        // The TG50 sees only sticks.
        assertEquals(listOf("No card", "Stick · 16 MB"), CardChoices.pickerChoices(sessions, machine("Clie", tg50), tg50).map { it.text })
    }

    @Test fun libraryAndRunningPickerCheckActualSdhcBytes() {
        val image = card("Large", logicalBytes = (2L shl 30) + (512L shl 10))
        val invalid = card("Odd", logicalBytes = (2L shl 30) + 512)
        val ipaq = machine("iPAQ", ipaq210)
        val palm = machine("Palm", tx)
        assertTrue(CardChoices.pickerChoices(sessions, ipaq, ipaq210).single { it.id == image.id }.enabled)
        assertFalse(CardChoices.pickerChoices(sessions, palm, tx).single { it.id == image.id }.enabled)
        assertTrue(CardChoices.pickerChoices(sessions, ipaq, ipaq210).none { it.id == invalid.id })
        assertEquals(listOf("", image.id), CardChoices.startCardChoices(sessions, ipaq210, 0).map { it.first })
        assertEquals(listOf(""), CardChoices.startCardChoices(sessions, tx, 0).map { it.first })
    }

    // ---- Link dialog ----

    @Test fun linkOptionsGreyAsTheDesktopDoes() {
        val games = card("Games", mib = 1886)
        val other = card("Other")
        val tx1 = machine("A TX", tx)
        val e2m = machine("B E2", e2)
        val holding = machine("C TX", tx)
        card("Held", holder = holding)
        val linked = machine("D TX", tx, Cards.Slot(true, link = other.id))
        val running = machine("E TX", tx)
        machine("F Clie", tg50)
        Cards.tryRunLock(running)!!.use {
            val options = CardChoices.linkOptions(sessions, games.id, tick = Cards.SlotRef(tx1))
            assertEquals(listOf("A TX · Palm TX", "B E2 · Tungsten E2 · Too big for Tungsten E2", "C TX · Palm TX · Has Held, take it out first",
                "D TX · Palm TX · Linked to Other", "E TX · Palm TX · Running"), options.map { it.text })
            assertEquals(listOf(true, false, false, true, false), options.map { it.enabled })
            assertEquals(listOf(true, false, false, false, false), options.map { it.checked })
            assertEquals(listOf(tx1, e2m, holding, linked, running).map { it.canonicalFile }, options.map { it.dir.canonicalFile })
        }
    }

    @Test fun linkOptionsIncludeNetPadForMmc() {
        val netPad = machine("Warehouse", Device.byId("psion-netpad")!!)
        val palm = machine("Palm", tx)
        val mmc = card("Maps").copy(type = "mmc")
        assertTrue(Cards.writeCard(Cards.entryDir(library, mmc.id), mmc))

        val choice = CardChoices.linkOptions(sessions, mmc.id).single()
        assertEquals(Cards.SlotRef(netPad), choice.ref)
        assertTrue(choice.enabled)
        assertNull(Cards.setLinks(sessions, mmc.id, listOf(choice.ref)))
        assertTrue(CardChoices.linkOptions(sessions, mmc.id).single().checked)

        val sd = card("Games")
        assertEquals(Cards.SlotRef(palm), CardChoices.linkOptions(sessions, sd.id).single().ref)
    }

    // Unlinking from the running machine keeps every other machine's link and the card it holds.
    @Test fun unlinkingOneSlotKeepsTheOthers() {
        val games = card("Games")
        val a = machine("A TX", tx, Cards.Slot(true, link = games.id))
        val b = machine("B TX", tx, Cards.Slot(true, link = games.id))
        val running = machine("C TX", tx, Cards.Slot(true, link = games.id))
        Cards.tryRunLock(running)!!.use {
            val keep = CardChoices.linksWithout(sessions, games.id, Cards.SlotRef(a))
            assertEquals(listOf(b, running).map { it.canonicalFile }, keep.map { it.dir.canonicalFile })
            assertNull(Cards.setLinks(sessions, games.id, keep, a))
        }
        assertNull(Cards.readSlot(a).link)
        assertEquals(games.id, Cards.readSlot(b).link)
        assertEquals(games.id, Cards.readSlot(running).link)
        assertTrue(File(Cards.entryDir(library, games.id), Cards.fileOfKind("sd")).isFile)
    }

    @Test fun unlinkingAnInsertedCardLeavesItInTheSlot() {
        val games = card("Games")
        val holder = machine("A TX", tx)
        val inserted = card("Held", holder = holder)
        val other = machine("B TX", tx, Cards.Slot(true, link = inserted.id))
        assertTrue(Cards.writeSlot(holder, Cards.readSlot(holder).copy(link = inserted.id)))
        val keep = CardChoices.linksWithout(sessions, inserted.id, Cards.SlotRef(holder))
        assertEquals(listOf(other.canonicalFile), keep.map { it.dir.canonicalFile })
        assertNull(Cards.setLinks(sessions, inserted.id, keep, holder))
        val slot = Cards.readSlot(holder)
        assertNull(slot.link)
        assertEquals(inserted.id, slot.card)
        assertTrue(File(holder, Cards.fileOfKind("sd")).isFile)
        assertEquals(inserted.id, Cards.readSlot(other).link)
        assertEquals(null, Cards.readSlot(other).card)
        assertTrue(File(Cards.entryDir(library, games.id), Cards.fileOfKind("sd")).isFile)
    }

    // ---- Machine dialogs ----

    @Test fun duplicateChoicesPutLinkFirst() {
        val holder = machine("Palm TX", tx)
        val games = card("Games", holder = holder)
        assertEquals(listOf(CardChoice.LINK, CardChoice.COPY, CardChoice.NONE), CardChoices.duplicateChoices(sessions, holder))
        assertEquals("Games", CardChoices.cardNameOf(sessions, holder))
        // Its linked card held elsewhere: Link or No card.
        val spare = machine("Spare", tx, Cards.Slot(true, link = games.id))
        assertEquals(listOf(CardChoice.LINK, CardChoice.NONE), CardChoices.duplicateChoices(sessions, spare))
        assertEquals("Games", CardChoices.cardNameOf(sessions, spare))
        // No card at all: no question.
        assertEquals(emptyList<CardChoice>(), CardChoices.duplicateChoices(sessions, machine("Empty", tx)))
        assertEquals(listOf("Link", "Copy", "No card"), CardChoices.duplicateChoices(sessions, holder).map { CardChoices.choiceLabel(it) })
        assertEquals("The copy shares Games with Palm TX.", CardChoices.duplicateClause(CardChoice.LINK, "Games", "Games 2", "Palm TX"))
        assertEquals("The copy gets its own card, Games 2.", CardChoices.duplicateClause(CardChoice.COPY, "Games", "Games 2", "Palm TX"))
        assertEquals("The copy has no card.", CardChoices.duplicateClause(CardChoice.NONE, "Games", "Games 2", "Palm TX"))
    }

    @Test fun deleteClauseNamesTheCard() {
        val holder = machine("Palm TX", tx)
        card("Games", holder = holder)
        assertEquals("Its card Games stays in Cards.", CardChoices.deleteClause(sessions, holder))
        assertNull(CardChoices.deleteClause(sessions, machine("Empty", tx)))
        assertEquals("Its card stays in Cards.", CardChoices.deleteClause(sessions, machine("Loose", tx, cardFile = "sd.frondsd")))
    }

    // ---- The running machine's slot ----

    @Test fun takeOutAndPutInMoveTheFile() {
        val dir = machine("Palm TX", tx)
        val games = card("Games", holder = dir)
        val reported = "ab".repeat(32)
        assertNull(Cards.tookOut(sessions, dir, reported, true))
        val back = Cards.readCard(Cards.entryDir(library, games.id))!!
        assertTrue(File(Cards.entryDir(library, games.id), "sd.frondsd").isFile)
        assertFalse(File(dir, "sd.frondsd").exists())
        assertEquals(reported, Cards.hex(back.identity))
        assertTrue(back.writeProtected)
        assertTrue(Cards.readSlot(dir).swap)
        assertNull(Cards.readSlot(dir).card)
        val (card, error) = Cards.toRunning(sessions, dir, games.id)
        assertNull(error)
        assertEquals(games.id, card!!.id)
        assertTrue(File(dir, "sd.frondsd").isFile)
        assertEquals(games.id, Cards.readSlot(dir).card)
        // A refused put-in sends it back.
        Cards.putInFailed(sessions, dir, games.id)
        assertTrue(File(Cards.entryDir(library, games.id), "sd.frondsd").isFile)
        // A card not in Cards yet gets its entry on the way out.
        val loose = machine("Loose", tx, cardFile = "sd.frondsd")
        assertNull(Cards.tookOut(sessions, loose, null, false))
        assertEquals("Loose card", Cards.entries(library).single { it.card.name.startsWith("Loose") }.card.name)
        assertFalse(File(loose, "sd.frondsd").exists())
    }
}
