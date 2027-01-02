package com.rm.frond

import android.net.Uri
import com.rm.frond.MachineControl.Action
import android.util.Log
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.lifecycleScope
import com.rm.frond.RunningSheets.ZaurusUsbMode
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

// What the model needs from the running bar's activity.
class ModelHost(
    context: android.content.Context,
    val lifecycleScope: kotlinx.coroutines.CoroutineScope,
    private val ui: (Runnable) -> Unit,
    private val onFinish: () -> Unit,
    val syncState: (String) -> Unit,
) {
    val applicationContext: android.content.Context = context.applicationContext
    val contentResolver: android.content.ContentResolver get() = applicationContext.contentResolver
    val cacheDir: File get() = applicationContext.cacheDir
    fun runOnUiThread(block: () -> Unit) = ui(Runnable(block))
    fun finish() = onFinish()
}

// What the running bar's menu and sheets show. Card and database work runs one job at a time off the main thread.
class RunningModel(
    private val activity: ModelHost,
    val device: Device,
    private val card: SdCard?,
    private val databases: PalmDatabases?,
    private val link: ControlLink?,
    // The running session's name, for the copy's file name.
    val name: String,
) : FilesModel {
    var state by mutableStateOf(SdCard.State.UNKNOWN)
        private set
    var writeProtected by mutableStateOf<Boolean?>(null)
        private set
    private var secondWriteProtected by mutableStateOf<Boolean?>(null)
    fun protectionOf(n: Int) = if (n == 0) writeProtected else secondWriteProtected
    override val title get() = if (device.compactFlash && cardSlot == 1) device.compactFlashLabel else device.cardLabel
    override val canWrite get() =
        (!(device.compactFlash && cardSlot == 1) && !device.memoryStick && !device.sdWriteProtection) || protectionOf(cardSlot) == false
    override val leaveLabel get() = if (device.zaurus || device.separateCompactFlash && cardSlot == 1) "Done" else "Insert"
    override val prompt = ClashPrompt()
    // The second slot takes SD on the Zodiac and Dana, and CompactFlash on the Zaurus.
    val twoSlots = Cards.hasSlot(device, 1) || device.compactFlash
    var secondState by mutableStateOf(SdCard.State.UNKNOWN)
        private set
    var secondShown by mutableStateOf(SlotShown("No card"))
        private set
    fun stateOf(n: Int) = if (n == 0) state else secondState
    fun shownOf(n: Int) = if (n == 0) slotShown else secondShown
    // The slot jobs, the picker and the file view work on, set before each starts.
    var cardSlot by mutableStateOf(0)
        private set
    // Picks slot `n` for the next card job; false while the file view has the other slot's card out.
    fun selectSlot(n: Int): Boolean {
        val c = card ?: return false
        if (busy != null || !c.select(n)) return false
        cardSlot = n
        return true
    }
    // Add device's cards per slot, put in one after another once the slots read empty.
    private val startCards = mutableListOf<String>()
    fun putInAtStart(cards: List<String>) { startCards.clear(); startCards += cards }
    private fun nextStartCard() {
        while (startCards.isNotEmpty() && busy == null && path == null) {
            val n = Cards.SLOTS - startCards.size
            // Not read yet: wait for the next read.
            if (stateOf(n) == SdCard.State.UNKNOWN) return
            val id = startCards.removeAt(0)
            if (id.isEmpty() || stateOf(n) != SdCard.State.NONE || !selectSlot(n)) continue
            changeCard(id)
            return
        }
    }
    // Slot `n`'s state. A library card the core left out at start goes in when the first read the
    // core answers finds the slot empty: the Zodiac's slot 2 card when it changed while the
    // machine was off, and either slot's card on frond-68k, which takes cards by path once it
    // runs. Not while the file view has a card out. A put-in that fails is said once.
    private val startPutIns = BooleanArray(Cards.SLOTS)
    @Volatile private var startPutInError: Pair<String, String>? = null
    private fun slotState(c: SdCard, n: Int): SdCard.State = synchronized(startPutIns) { leftOutState(c, n) }
    private fun leftOutState(c: SdCard, n: Int): SdCard.State {
        if (n != 0 && !twoSlots) return SdCard.State.UNKNOWN
        var s = c.stateOf(n)
        // Only the first read the core answers counts.
        if (s == SdCard.State.UNKNOWN || startPutIns[n] || SdCard.editing != null) return s
        if (device.separateCompactFlash && n == 1) {
            val saved = machineDir?.let { ZaurusCfSlot.read(it) }
            if (saved != null) {
                try {
                    val modemIn = device.geofox && saved.inserted &&
                        link?.request("geofox-modem-state", timeoutSeconds = 10)?.message?.startsWith("modem ") == true
                    val casioBusy = device.id == "casio-be300" && saved.inserted &&
                        listOf("cf-network", "cf-modem", "cf-camera").any { part ->
                            link?.request(part, timeoutSeconds = 5)?.let { it.ok && it.message in listOf("off", "out") } != true
                        }
                    val networkIn = (device.ipaq210 || device.clieNx73) && saved.inserted &&
                        link?.request(cfNetworkCommand, timeoutSeconds = 5)?.let { it.ok && it.message != "off" } == true
                    s = c.restoreCompactFlash(s, if (modemIn || networkIn || casioBusy) saved.copy(inserted = false) else saved)
                } catch (e: Exception) {
                    startPutInError = "Couldn't restore the removable CF card" to SdCard.message(e)
                    return SdCard.State.UNKNOWN
                }
            }
            startPutIns[n] = true
            return s
        }
        if (!RunningSheets.takeStartPutIn(device, n, s, startPutIns) {
                link?.request("cf-modem", timeoutSeconds = 10)?.let { it.ok && it.message == "off" } == true
            }) return s
        val dir = machineDir ?: return s
        val argument = if (device.runs68k) Cards.startAttachArgument(sessions, dir, n) else Cards.secondPutIn(sessions, dir)
        if (argument != null) try {
            c.putInAtStart(n, argument)
            s = c.stateOf(n)
        } catch (e: Exception) {
            Log.w(FrondActivity.TAG, "card ${n + 1} put-in: ${e.message}")
            startPutInError = (if (twoSlots) "Couldn't put card ${n + 1} in" else "Couldn't put the card in") to SdCard.message(e)
        }
        return s
    }
    private fun sayStartPutInError() {
        startPutInError?.let { alert = it }
        startPutInError = null
    }
    var memoryStickPro by mutableStateOf(false)
        private set
    var canCancelFiles by mutableStateOf(false)
        private set
    var cancellingFiles by mutableStateOf(false)
        private set
    override var busy by mutableStateOf<String?>(null)
        private set
    // How far a long SD job has got, 0 to 1, or null when it isn't known.
    var progress by mutableStateOf<Float?>(null)
        private set
    var alert by mutableStateOf<Pair<String, String>?>(null)
    var note by mutableStateOf<String?>(null)
    // The card folder open in the file view, or null when the view is closed.
    override var path by mutableStateOf<String?>(null)
        private set
    override var entries by mutableStateOf(emptyList<FatImage.Entry>())
        private set
    override var free by mutableStateOf(0L)
        private set
    override var total by mutableStateOf(0L)
        private set
    override var shortcuts by mutableStateOf(emptyList<String>())
        private set
    override var changed by mutableStateOf(false)
        private set
    // Asking whether to insert the changed card on leaving the file view.
    // Asking for a database name: "launch", "export" or "other" (the sheets' by-name dialog), with the RAM databases found for the list.
    var naming by mutableStateOf<String?>(null)
    var found by mutableStateOf(emptyList<PalmDatabases.Info>())
    // Shown for an empty list in the by-name dialog, e.g. while the Palm is asleep.
    var foundNote by mutableStateOf<String?>(null)

    val available get() = card != null

    // While the core waits for its first gdb nothing answers the control link, so work isn't started; the reads
    // run again once it connects.
    var waitingForGdb by mutableStateOf(FrondActivity.running?.waitingForGdb == true)
        private set

    fun watchGdb() {
        val l = link ?: return
        if (!waitingForGdb) return
        l.whenConnected {
            activity.runOnUiThread {
                if (!waitingForGdb) return@runOnUiThread
                waitingForGdb = false
                springboardGps?.refresh()
                readCard()
                readZaurusSdFamily()
                readCfNetworkCard()
                readUsbHost()
                loadUsbCable()
                readZaurusHardware()
                readH4350BatteryDoor()
                readZaurusRemote()
                readKeyboard()
                readHold()
                readGamepad()
                readNetwork()
                readRadio()
            }
        }
    }

    // Says so instead of starting work the core can't answer yet.
    private fun waiting(): Boolean {
        if (waitingForGdb) note = "Waiting for gdb"
        return waitingForGdb
    }

    // A job on the link the core can cancel (psion-sync, a Psion backup, restore or copy): Busy shows label, and its
    // Cancel runs cancel.
    @Volatile private var linkCancel: (() -> Unit)? = null

    fun beginAutosave(): Boolean {
        if (busy != null || waitingForGdb) return false
        busy = "Saving"
        return true
    }

    fun finishAutosave() { busy = null }

    fun beginLinkJob(label: String, newtonDock: Boolean = false, cancel: () -> Unit): Boolean {
        if (busy != null) return false
        busy = label
        progress = null
        canCancelFiles = true
        cancellingFiles = false
        linkCancel = cancel
        newtonDockBusy = newtonDock
        return true
    }

    fun endLinkJob() {
        linkCancel = null
        newtonDockBusy = false
        nokiaPcBackupBusy = false
        nokiaPcRestoreBusy = false
        busy = null
        canCancelFiles = false
        cancellingFiles = false
    }

    fun job(label: String, failTitle: String, cancellable: Boolean = false, work: (SdCard) -> Unit) {
        val c = card ?: return
        if (busy != null || waiting()) return
        c.beginJob()
        canCancelFiles = cancellable
        cancellingFiles = false
        busy = label
        progress = null
        link?.sdProgress = { done, total -> activity.runOnUiThread { if (busy != null) progress = done.toFloat() / total } }
        activity.lifecycleScope.launch {
            val error = withContext(Dispatchers.IO) {
                try {
                    work(c)
                    null
                } catch (e: Exception) {
                    if (e is SdCard.Failed && e.code == "cancelled") {
                        activity.runOnUiThread { note = "Cancelled" }; null
                    } else SdCard.message(e)
                }
            }
            val s = withContext(Dispatchers.IO) { slotState(c, 0) }
            val protection = withContext(Dispatchers.IO) { c.protection(0, s == SdCard.State.INSERTED || s == SdCard.State.EJECTED) }
            val pro = withContext(Dispatchers.IO) { c.memoryStickPro() }
            val slot = withContext(Dispatchers.IO) { slotInfo(s) }
            val second = withContext(Dispatchers.IO) { slotState(c, 1) }
            val protection2 = withContext(Dispatchers.IO) {
                if (twoSlots) c.protection(1, second == SdCard.State.INSERTED || second == SdCard.State.EJECTED) else null
            }
            val shown2 = withContext(Dispatchers.IO) { if (twoSlots) slotInfo(second, 1) else SlotShown("No card") }
            slotShown = slot
            state = s
            secondState = second
            secondShown = shown2
            writeProtected = protection
            secondWriteProtected = protection2
            memoryStickPro = pro
            changed = c.changed
            link?.sdProgress = null
            busy = null
            progress = null
            canCancelFiles = false
            cancellingFiles = false
            if (error != null) alert = failTitle to error else sayStartPutInError()
            nextStartCard()
        }
    }

    var hpCfSocket by mutableStateOf<String?>(null)
        private set
    var hpPcCard by mutableStateOf<String?>(null)
        private set

    var waveLanState by mutableStateOf<String?>(null)
        private set

    suspend fun refreshWaveLan() {
        if (!device.psionWaveLan || busy != null || waitingForGdb) return
        val l = link ?: return
        val reply = withContext(Dispatchers.IO) { l.request("wavelan-card-state", timeoutSeconds = 10) }
        if (l === link && busy == null && reply.ok) waveLanState = reply.message
    }

    fun cardChange(name: String, insert: Boolean) =
        Peripherals.card(device.id, name, insert, psionPcModem.orEmpty(), netBookEthernet.orEmpty(),
            waveLanState.orEmpty(), netPadGsmState.orEmpty(),
            stateOf(0) == SdCard.State.INSERTED || stateOf(0) == SdCard.State.UNKNOWN)

    fun changeWaveLan(insert: Boolean) {
        if (!device.psionWaveLan) return
        device("Changing WaveLAN card", "Couldn't change the WaveLAN card", false) { l ->
            val command = cardChange("wavelan", insert) ?: return@device "Card slot unavailable."
            val reply = l.request(command, if (insert) "on" else "off", timeoutSeconds = 10)
            if (!reply.ok) return@device reply.message
            activity.runOnUiThread { waveLanState = reply.message }
            null
        }
    }

    var netPadGsmState by mutableStateOf<String?>(null)
        private set

    suspend fun refreshNetPadGsm() {
        if (!device.netPad || busy != null || waitingForGdb) return
        val l = link ?: return
        val reply = withContext(Dispatchers.IO) { l.request("netpad-gsm-card-state", timeoutSeconds = 10) }
        if (busy == null && reply.ok) netPadGsmState = reply.message
    }

    fun changeNetPadGsm(insert: Boolean) {
        if (!device.netPad) return
        device("Changing the GSM/GPRS card", "Couldn't change the GSM/GPRS card", false) { l ->
            val command = cardChange("gsm", insert) ?: return@device "Card slot unavailable."
            val reply = l.request(command, if (insert) "on" else "off", timeoutSeconds = 10)
            if (!reply.ok) return@device reply.message
            activity.runOnUiThread { netPadGsmState = reply.message }
            null
        }
    }

    var psionPcModem by mutableStateOf<String?>(null)
        private set
    var netBookEthernet by mutableStateOf<String?>(null)
        private set

    val psionAccessoryInserted: Boolean get() = psionPcModem == "modem" || netBookEthernet == "ethernet" ||
        waveLanState == "inserted" || waveLanState == "connected"

    suspend fun refreshPsionPcCards() {
        if (!device.psionSeries7Family || busy != null || waitingForGdb) return
        val l = link ?: return
        val (modem, ethernet) = withContext(Dispatchers.IO) {
            l.request("series7-modem-state", timeoutSeconds = 10) to
                if (device.netBook) l.request("netbook-ethernet-state", timeoutSeconds = 10) else null
        }
        if (link !== l || busy != null) return
        if (modem.ok) psionPcModem = modem.message.substringBefore(' ')
        if (ethernet?.ok == true) netBookEthernet = ethernet.message
    }

    fun changePsionPcModem(insert: Boolean) = device("Changing PC Card", "Couldn't change the PC Card", false) { l ->
        val command = cardChange("modem", insert) ?: return@device "Card slot unavailable."
        val reply = l.request(command, if (insert) "modem" else "off", timeoutSeconds = 10)
        if (reply.ok) activity.runOnUiThread { psionPcModem = reply.message.substringBefore(' ') }
        if (reply.ok) null else reply.message
    }

    fun changeNetBookEthernet(insert: Boolean) = device("Changing PC Card", "Couldn't change the PC Card", false) { l ->
        val command = cardChange("ethernet", insert) ?: return@device "Card slot unavailable."
        val reply = l.request(command, if (insert) "ethernet" else "off", timeoutSeconds = 10)
        if (reply.ok) activity.runOnUiThread { netBookEthernet = reply.message }
        if (reply.ok) null else reply.message
    }

    var cfModem by mutableStateOf<String?>(null)
        private set

    fun readCfModem() {
        if (RunningSheets.cfModemSlot(device) < 0 || busy != null || waitingForGdb) return
        val l = link ?: return
        cfModem = null
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("cf-modem", timeoutSeconds = 10) }
            if (link !== l || busy != null) return@launch
            if (reply.ok) cfModem = reply.message
            else alert = "Couldn't read the CompactFlash modem" to reply.message
        }
    }

    fun changeCfModem(insert: Boolean) {
        val slot = RunningSheets.cfModemSlot(device)
        if (slot < 0) return
        val command = Peripherals.card(device.id, "modem", insert, cfModem.orEmpty(), "", "", "",
            stateOf(slot) != SdCard.State.NONE) ?: return
        val l = link ?: return
        // The card job reads both slots again, including a card waiting for the modem to come out.
        job("Changing CompactFlash modem", "Couldn't change the CompactFlash modem") {
            val reply = l.request(command, if (insert) "in" else "out", timeoutSeconds = 10)
            if (!reply.ok) throw SdCard.Failed(reply.message)
            activity.runOnUiThread { cfModem = reply.message }
            if (sessionId != null) {
                val sync = l.request("modem-sync", if (insert) "sync" else "off", timeoutSeconds = 30)
                if (!sync.ok) throw SdCard.Failed(sync.message)
            }
        }
    }

    var geofoxModem by mutableStateOf<String?>(null)
        private set

    fun readGeofoxModem() {
        if (!device.geofox || busy != null || waitingForGdb) return
        val l = link ?: return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("geofox-modem-state", timeoutSeconds = 10) }
            if (busy == null && reply.ok) geofoxModem = reply.message.substringBefore(' ')
        }
    }

    fun changeGeofoxModem(insert: Boolean) {
        device("Changing PC Card", "Couldn't change the PC Card", false) { l ->
            val reply = l.request("geofox-modem", if (insert) "modem" else "off", timeoutSeconds = 10)
            if (!reply.ok) return@device reply.message
            activity.runOnUiThread { geofoxModem = reply.message.substringBefore(' ') }
            null
        }
    }

    fun readHpCards() {
        if ((!device.hp360lx && !device.jornada) || busy != null || waitingForGdb) return
        val l = link ?: return
        activity.lifecycleScope.launch {
            val (socket, card) = withContext(Dispatchers.IO) {
                val socket = if (device.hp360lx) l.request("hp-cf-socket", timeoutSeconds = 10) else null
                socket to l.request("hp-pc-card", timeoutSeconds = 10)
            }
            if (busy != null) return@launch
            if (socket?.ok == true) hpCfSocket = socket.message
            if (card.ok) hpPcCard = card.message.substringBefore(' ')
        }
    }

    fun changeHpCfSocket(adapter: Boolean) {
        device("Changing CF slot", "Couldn't change the CF slot", false) { l ->
            val reply = l.request("hp-cf-socket", if (adapter) "pc-card" else "cf", timeoutSeconds = 10)
            if (!reply.ok) return@device reply.message
            val card = l.request("hp-pc-card", timeoutSeconds = 10)
            activity.runOnUiThread {
                hpCfSocket = reply.message
                if (card.ok) hpPcCard = card.message.substringBefore(' ')
            }
            null
        }
    }

    fun changeHpPcCard(insert: Boolean) = putHpPcCard(if (insert) "modem" else "off")

    fun changeHpEthernet(insert: Boolean) = putHpPcCard(if (insert) "ethernet" else "off")

    // Puts the modem or Ethernet card in the PC Card slot, or takes it out with "off".
    private fun putHpPcCard(card: String) {
        device("Changing PC Card", "Couldn't change the PC Card", false) { l ->
            val reply = l.request("hp-pc-card", card, timeoutSeconds = 10)
            if (!reply.ok) return@device reply.message
            activity.runOnUiThread { hpPcCard = reply.message.substringBefore(' ') }
            null
        }
    }

    fun pressHpPanelKey(key: String) {
        device("Pressing key", "Couldn't press the display key", false) { l ->
            val reply = l.request("hp-panel-key", key, timeoutSeconds = 10)
            if (reply.ok) null else reply.message
        }
    }

    // The card's state without a busy dialog, for the bar's icon.
    fun readCard() {
        val c = card ?: return
        if (busy != null || waitingForGdb || (!device.cardSupported && !device.compactFlash)) return
        activity.lifecycleScope.launch {
            val s = withContext(Dispatchers.IO) { slotState(c, 0) }
            val protection = withContext(Dispatchers.IO) { c.protection(0, s == SdCard.State.INSERTED || s == SdCard.State.EJECTED) }
            val pro = withContext(Dispatchers.IO) { c.memoryStickPro() }
            val slot = withContext(Dispatchers.IO) { slotInfo(s) }
            if (busy != null) return@launch
            val second = withContext(Dispatchers.IO) { slotState(c, 1) }
            val protection2 = withContext(Dispatchers.IO) {
                if (twoSlots) c.protection(1, second == SdCard.State.INSERTED || second == SdCard.State.EJECTED) else null
            }
            val shown2 = withContext(Dispatchers.IO) { if (twoSlots) slotInfo(second, 1) else SlotShown("No card") }
            if (busy != null) return@launch
            slotShown = slot
            state = s
            secondState = second
            secondShown = shown2
            writeProtected = protection
            secondWriteProtected = protection2
            memoryStickPro = pro
            sayStartPutInError()
            nextStartCard()
        }
    }

    fun cancelFiles() {
        if (!canCancelFiles || cancellingFiles) return
        linkCancel?.let {
            cancellingFiles = true
            activity.lifecycleScope.launch(Dispatchers.IO) { it() }
            return
        }
        cardCancel?.let {
            it.set(true)
            cancellingFiles = true
            usbCopyInput?.let { input ->
                activity.lifecycleScope.launch(Dispatchers.IO) { runCatching { input.close() } }
            }
            return
        }
        val cancellation = card?.cancelJob()
        if (cancellation == null) { canCancelFiles = false; return }
        cancellingFiles = true
        activity.lifecycleScope.launch(Dispatchers.IO) { try { cancellation.input?.close() } catch (_: Exception) { } }
    }

    // ---- The card in the slot, as Cards knows it ----

    // The running machine's folder, when it's one of the saved machines Cards looks after.
    private val machineDir: File?
        get() {
            val dir = FrondActivity.running?.session?.let { File(it).absoluteFile.parentFile } ?: return null
            return dir.takeIf { it.parentFile?.canonicalFile == sessions.canonicalFile }
        }
    private val sessions: File get() = Sessions.folder(activity.applicationContext)

    // What the card row says: the card's name or "No card"; a linked card the slot is empty for,
    // with where it is (null when it's free); whether an SD exchange is pending; and whether it's a
    // frond-68k card still linked from where an older Frond kept it (it couldn't be moved into
    // Cards), which can be ejected, put back and exported, but not changed or opened in Files.
    data class SlotShown(val name: String, val linked: String? = null, val linkedId: String? = null,
                         val linkedHolder: String? = null, val pending: Boolean = false, val oldPlace: Boolean = false,
                         val linkId: String? = null)
    var slotShown by mutableStateOf(SlotShown("No card"))
        private set

    private fun slotInfo(s: SdCard.State, n: Int = 0): SlotShown {
        if (device.separateCompactFlash && n == 1) return SlotShown(if (s == SdCard.State.NONE) "No card" else if (device.geofox) "PC Card" else "CompactFlash card")
        val dir = machineDir
        val pending = n == 0 && SdCard.pendingFor(activity.applicationContext, FrondActivity.running?.session) != null
        if (s == SdCard.State.PALM_WIFI) return SlotShown("Palm Wi-Fi Card")
        val label = if (n == 0) device.cardLabel else if (device.compactFlash) device.compactFlashLabel else "SD card"
        if (dir == null) return SlotShown(if (s == SdCard.State.NONE) "No card" else label, pending = pending)
        val library = Cards.libraryFor(sessions)
        val slot = Cards.readSlot(dir, n)
        val file = Cards.cardFileIn(dir, n)
        if (device.runs68k && file == null && (s == SdCard.State.INSERTED || s == SdCard.State.EJECTED)) return SlotShown(label, oldPlace = true)
        val name = when {
            s == SdCard.State.NONE -> "No card"
            file != null && slot.card != null -> Cards.readCard(Cards.entryDir(library, slot.card))?.name ?: Cards.kindName(Cards.kindOfFile(file))
            file != null -> Cards.kindName(Cards.kindOfFile(file))
            else -> label
        }
        // linkId is the slot's link whatever the card state, so Unlink shows with a card in as well.
        if (s != SdCard.State.NONE || slot.link == null) return SlotShown(name, pending = pending, linkId = slot.link)
        val card = Cards.readCard(Cards.entryDir(library, slot.link)) ?: return SlotShown(name, pending = pending, linkId = slot.link)
        val free = File(Cards.entryDir(library, slot.link), Cards.fileOfKind(card.kind)).isFile
        val holder = if (free) null else card.machine?.let { Cards.machineName(File(sessions, it)) } ?: "another machine"
        return SlotShown(name, card.name, card.id, holder, pending, linkId = slot.link)
    }

    // The picker: its choices, the one picked and the card the slot holds now.
    class Picker(val title: String, val choices: List<CardChoices.Choice>, val selected: String?, val current: String?)
    var picker by mutableStateOf<Picker?>(null)
    var pickerLinking by mutableStateOf<Pair<Cards.Card, List<CardChoices.LinkOption>>?>(null)
    var pickerMaking by mutableStateOf(false)
    // The picker's OK on an inserted card waits for the eject to be confirmed.
    var confirmingChange by mutableStateOf(false)
    @Volatile private var cardCancel: java.util.concurrent.atomic.AtomicBoolean? = null

    fun openPicker(select: String? = null, n: Int = cardSlot) {
        if (device.separateCompactFlash && n == 1) return
        val dir = machineDir ?: return
        if (busy != null || waiting() || stateOf(n) == SdCard.State.PALM_WIFI ||
            shownOf(n).pending || shownOf(n).oldPlace || !selectSlot(n)) return
        val keep = picker?.selected
        val reopening = picker != null
        activity.lifecycleScope.launch {
            val shown = withContext(Dispatchers.IO) {
                Cards.reconcile(sessions, dir)
                val slot = Cards.readSlot(dir, n)
                val current = if (Cards.cardFileIn(dir, n) != null) slot.card else null
                val choices = CardChoices.pickerChoices(sessions, dir, device, n)
                val title = if (twoSlots && !(device.memoryStick && n == 0)) "Card ${n + 1} for $name" else "${device.cardLabel} for $name"
                Picker(title, choices, CardChoices.pickerStart(choices, select ?: if (reopening) keep else current), current)
            }
            picker = shown
        }
    }

    fun pick(id: String?) {
        picker = picker?.let { Picker(it.title, it.choices, id, it.current) }
    }

    fun pickerOk() {
        val p = picker ?: return
        if (p.selected == p.current) { picker = null; return }
        if (stateOf(cardSlot) == SdCard.State.INSERTED) { confirmingChange = true; return }
        picker = null
        changeCard(p.selected)
    }

    fun confirmChange(yes: Boolean) {
        confirmingChange = false
        val p = picker ?: return
        if (!yes) return
        picker = null
        changeCard(p.selected, ejectConfirmed = true)
    }

    // Eject (confirmed), take the old card out to the drawer, then put the new one in. The old
    // card is never lost: a failed put-in sends the new one back to the drawer.
    fun changeCard(to: String?, ejectConfirmed: Boolean = false) {
        val dir = machineDir ?: return
        job("Changing the card", "Couldn't change the card") { c ->
            val state = c.state()
            if (state == SdCard.State.PALM_WIFI) throw SdCard.Failed("Eject the Palm Wi-Fi Card first.")
            if (state == SdCard.State.INSERTED) {
                if (device.zaurus && !ejectConfirmed)
                    throw SdCard.Failed("Unmount the card in Qtopia, then eject it in Frond.")
                c.eject()
            }
            val n = c.slot
            if (c.state() != SdCard.State.NONE) {
                val (identity, protected) = c.takeOut()
                Cards.tookOut(sessions, dir, identity, protected, n)?.let { throw SdCard.Failed(it) }
            }
            if (to == null) return@job
            val (card, error) = Cards.toRunning(sessions, dir, to, n)
            if (card == null) throw SdCard.Failed(error ?: "Couldn't find that card.")
            try {
                c.putIn(Cards.hex(card.identity.copyOf(32)), card.writeProtected)
            } catch (e: Exception) {
                Cards.putInFailed(sessions, dir, to, n)
                throw e
            }
        }
    }

    internal val springboardGps = if ((device.springboard || device.id == "nokia-n810" || device.rx5915) && link != null)
        SpringboardLocation(activity.applicationContext, activity.lifecycleScope, link,
            when {
                device.rx5915 -> LocationSource.Receiver.BuiltIn
                device.id == "nokia-n810" -> LocationSource.Receiver.Serial
                else -> LocationSource.Receiver.Springboard
            }) else null

    private var maemoSwitches by mutableStateOf<Map<String, Boolean>>(emptyMap())
    fun maemoSwitch(command: String): Boolean? = maemoSwitches[command]

    suspend fun readMaemoSwitch(command: String) {
        val l = link ?: return
        val reply = withContext(Dispatchers.IO) { l.request(command, timeoutSeconds = 5) }
        if (reply.ok) maemoSwitches = maemoSwitches + (command to (reply.message == "on"))
    }

    fun setMaemoSwitch(command: String, on: Boolean) = device("Changing switch", "Couldn't change the switch", false) { l ->
        val result = l.request(command, if (on) "on" else "off", timeoutSeconds = 5)
        if (!result.ok) result.message else {
            activity.runOnUiThread { maemoSwitches = maemoSwitches + (command to (result.message == "on")) }
            null
        }
    }

    fun setSensor(command: String, reading: String) = device("Setting sensor", "Couldn't set the sensor", false) { l ->
        val reply = l.request(command, reading, timeoutSeconds = 5)
        if (reply.ok) null else reply.message
    }

    fun setMaemoFm(hz: Int, uri: Uri?) = device("Changing FM station", "Couldn't use the FM station", false) { l ->
        if (uri == null) {
            val result = l.request("maemo-fm", "off", timeoutSeconds = 5)
            if (result.ok) null else result.message
        } else {
            val file = File.createTempFile("maemo-fm-", ".wav", activity.cacheDir)
            try {
                val input = activity.contentResolver.openInputStream(uri) ?: return@device "Couldn't read the WAV file."
                input.use { bytes -> file.outputStream().use { bytes.copyTo(it) } }
                val result = l.request("maemo-fm", "$hz ${file.path}", timeoutSeconds = 10)
                if (result.ok) null else result.message
            } finally {
                file.delete()
            }
        }
    }

    fun setGpsForeground(foreground: Boolean) {
        springboardGps?.setForeground(foreground)
        // A machine that is still starting answers once its core does.
        if (foreground) springboardGps?.let { gps -> link?.whenConnected { gps.refresh() } }
    }

    var springboardState by mutableStateOf<String?>(null)
        private set

    var springboardMmc by mutableStateOf<Pair<Long, Long>?>(null)
        private set

    fun readSpringboard() {
        val l = link ?: return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("springboard-state") }
            if (reply.ok) springboardState = reply.message
            val mmc = withContext(Dispatchers.IO) { l.request("springboard-mmc-state") }
            val sizes = mmc.message.split(' ')
            springboardMmc = if (mmc.ok && sizes.size >= 4) {
                (sizes[1].toLongOrNull() ?: 0L) to (sizes[3].toLongOrNull() ?: 0L)
            } else null
            val camera = withContext(Dispatchers.IO) { l.request("camera-state") }
            cameraFromCore(if (camera.ok) camera.message else "unavailable")
            springboardGps?.refresh()
        }
    }

    fun attachSpringboard(uri: Uri, replace: Boolean = false) = device("Reading image", "Couldn't attach the Springboard image", false) { l ->
        springboardImage("Couldn't read the Springboard image.") { image ->
            val copied = activity.contentResolver.openInputStream(uri)?.use {
                BoundedCardImage.copy(it, image, 8L * 1024 * 1024)
            } == true
            if (!copied) return@springboardImage "Choose a supported Springboard ROM or image."
            val reply = l.request(if (replace) "springboard-replace" else "springboard-attach", image.path)
            if (reply.ok) {
                activity.lifecycleScope.launch { readSpringboard() }
                null
            } else reply.message
        }
    }

    fun changeSpringboard(insert: Boolean) = device("Changing module", "Couldn't change the Springboard module", false) { l ->
        val reply = l.request(if (insert) "springboard-insert" else "springboard-eject")
        if (reply.ok) {
            activity.lifecycleScope.launch { readSpringboard() }
            null
        } else reply.message
    }

    fun exportSpringboard(uri: Uri) = device("Exporting image", "Couldn't export the Springboard image", false) { l ->
        val document = ExportDocument(activity.contentResolver, uri)
        document.guard {
            springboardImage("Couldn't write the Springboard image.") { image ->
                val reply = l.request("springboard-export", image.path)
                if (!reply.ok) return@springboardImage reply.message
                document.copy(image, "Couldn't open the chosen file.")
                null
            }
        }
    }

    fun mountMiniJamMmc(slot: String, uri: Uri) = device("Reading image", "Couldn't insert the MMC image", false) { l ->
        springboardImage("Couldn't read the MMC image.") { image ->
            val copied = activity.contentResolver.openInputStream(uri)?.use {
                BoundedCardImage.copy(it, image, 64L * 1024 * 1024)
            } == true
            if (!copied) return@springboardImage "Choose a raw MMC image up to 64 MiB."
            val reply = l.request("springboard-mmc-mount", "$slot ${image.path}")
            if (reply.ok) {
                activity.lifecycleScope.launch { readSpringboard() }
                null
            } else reply.message
        }
    }

    fun ejectMiniJamMmc(slot: String) = device("Ejecting MMC", "Couldn't eject the MMC", false) { l ->
        val reply = l.request("springboard-mmc-discard", slot)
        if (reply.ok) {
            activity.lifecycleScope.launch { readSpringboard() }
            null
        } else reply.message
    }

    fun exportMiniJamMmc(slot: String, uri: Uri) = device("Exporting image", "Couldn't export the MMC image", false) { l ->
        val document = ExportDocument(activity.contentResolver, uri)
        document.guard {
            springboardImage("Couldn't write the MMC image.") { image ->
                val reply = l.request("springboard-mmc-export", "$slot ${image.path}")
                if (!reply.ok) return@springboardImage reply.message
                document.copy(image, "Couldn't open the chosen file.")
                null
            }
        }
    }

    private fun springboardImage(error: String, work: (File) -> String?): String? {
        return try {
            val image = File.createTempFile("springboard-", ".img", activity.cacheDir)
            try {
                work(image)
            } finally {
                image.delete()
            }
        } catch (e: ExportUnopened) {
            e.message
        } catch (_: java.io.IOException) {
            error
        } catch (_: SecurityException) {
            error
        }
    }

    data class NewtonCardState(val media: String, val inserted: Boolean, val locked: Boolean) {
        val storage: Boolean get() = media in setOf("sram", "flash", "flash5v")
        val name: String get() = when (media) {
            "sram" -> "SRAM card"
            "flash" -> "Linear flash card"
            "flash5v" -> "5 V linear flash card"
            "modem" -> "PC Card modem"
            "ethernet" -> "Ethernet card"
            else -> ""
        }
    }

    var newtonCards by mutableStateOf<Map<Int, NewtonCardState>>(emptyMap())
        private set

    internal fun acceptNewtonCards(message: String) {
        val updates = message.lineSequence().mapNotNull { line ->
            val fields = line.split(' ')
            val slot = fields.firstOrNull()?.toIntOrNull() ?: return@mapNotNull null
            if (fields.size != 4 || slot !in 1..device.newtonCardSlots.size) return@mapNotNull null
            slot to NewtonCardState(fields[1], fields[2] == "inserted", fields[3] == "locked")
        }
        newtonCards = newtonCards + updates
    }

    fun readNewtonCards() {
        val channel = link ?: return
        if (device.newtonCardSlots.isEmpty() || waiting()) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { channel.request("newton-card-state", timeoutSeconds = 10) }
            if (reply.ok) acceptNewtonCards(reply.message)
        }
    }

    private fun newtonCardRequest(channel: ControlLink, action: String, argument: String): String? {
        val reply = channel.request("newton-card-$action", argument, timeoutSeconds = 30)
        if (!reply.ok) return reply.message
        activity.runOnUiThread { acceptNewtonCards(reply.message) }
        return null
    }

    fun newtonCardAction(slot: Int, action: String, argument: String = "") =
        device("Changing PC Card", "Couldn't change the PC Card", false) { channel ->
            newtonCardRequest(channel, action, if (argument.isEmpty()) "$slot" else "$slot $argument")
        }

    fun insertNewtonCard(slot: Int, media: String, replace: Boolean, size: Int? = null) {
        val mode = if (replace) "replace-unlocked" else "unlocked"
        if (size == null) newtonCardAction(slot, "insert", "$media $mode")
        else newtonCardAction(slot, "create", "$media $mode $size")
    }

    fun importNewtonCard(slot: Int, media: String, replace: Boolean, uri: Uri) =
        device("Importing image", "Couldn't import the PC Card image", false) { channel ->
            temporaryCardImage("newton-card-", "Couldn't read the image.") { image ->
                val copied = activity.contentResolver.openInputStream(uri)?.use {
                    BoundedCardImage.copy(it, image, 4L shl 20)
                } == true
                if (!copied) return@temporaryCardImage "Choose a raw PC Card image up to 4 MiB."
                val mode = if (replace) "replace-unlocked" else "unlocked"
                newtonCardRequest(channel, "insert", "$slot $media $mode ${image.path}")
            }
        }

    fun exportNewtonCard(slot: Int, uri: Uri) =
        device("Exporting image", "Couldn't export the PC Card image", false) { channel ->
            val document = ExportDocument(activity.contentResolver, uri)
            document.guard {
                temporaryCardImage("newton-card-", "Couldn't write the image.") { image ->
                    newtonCardRequest(channel, "export", "$slot ${image.path}")?.let { return@temporaryCardImage it }
                    document.copy(image, "Couldn't open the chosen file.")
                    null
                }
            }
        }

    private fun temporaryCardImage(prefix: String, error: String, work: (File) -> String?): String? = try {
        val image = File.createTempFile(prefix, ".img", activity.cacheDir)
        try {
            work(image)
        } finally {
            image.delete()
        }
    } catch (e: ExportUnopened) {
        e.message
    } catch (_: java.io.IOException) {
        error
    } catch (_: SecurityException) {
        error
    }

    var tosaJacketAttached by mutableStateOf<Boolean?>(null)
        private set
    var tosaJacketCard by mutableStateOf<String?>(null)
        private set

    private fun refreshTosaJacket(channel: ControlLink) {
        val jacket = channel.request("tosa-jacket-state", timeoutSeconds = 5)
        val card = channel.request("jacket-cf-state", timeoutSeconds = 5)
        activity.runOnUiThread {
            tosaJacketAttached = if (jacket.ok) jacket.message == "on" else null
            tosaJacketCard = if (card.ok) card.message else null
        }
    }

    fun readTosaJacket() {
        if (!device.zaurusTosa || waitingForGdb) return
        val channel = link ?: return
        activity.lifecycleScope.launch(Dispatchers.IO) { refreshTosaJacket(channel) }
    }

    fun setTosaJacket(attached: Boolean) =
        device("Changing jacket", "Couldn't change the expansion jacket", false) { channel ->
            val reply = channel.request("tosa-jacket", if (attached) "on" else "off", timeoutSeconds = 10)
            if (reply.ok) refreshTosaJacket(channel)
            if (reply.ok) null else reply.message
        }

    fun changeTosaJacketCard(inserted: Boolean) =
        device("Changing card", "Couldn't change the jacket card", false) { channel ->
            val reply = channel.request(if (inserted) "jacket-cf-reinsert" else "jacket-cf-eject", timeoutSeconds = 30)
            if (reply.ok) refreshTosaJacket(channel)
            if (reply.ok) null else reply.message
        }

    fun importTosaJacketCard(uri: Uri) =
        device("Copying image", "Couldn't insert the jacket card", false) { channel ->
            temporaryCardImage("jacket-card-", "Couldn't read the image.") { image ->
                val input = activity.contentResolver.openInputStream(uri)
                    ?: return@temporaryCardImage "Couldn't open the chosen file."
                input.use { ZaurusImages.copyImage(it, image, ZaurusImages.MAX_EXTERNAL_CF_BYTES) }
                val reply = channel.request("jacket-cf-insert", image.path, timeoutSeconds = 120)
                if (reply.ok) refreshTosaJacket(channel)
                if (reply.ok) null else reply.message
            }
        }

    fun exportTosaJacketCard(uri: Uri) =
        device("Exporting image", "Couldn't export the jacket card", false) { channel ->
            val document = ExportDocument(activity.contentResolver, uri)
            document.guard {
                temporaryCardImage("jacket-card-", "Couldn't write the image.") { image ->
                    val reply = channel.request("jacket-cf-export", image.path, timeoutSeconds = 120)
                    if (!reply.ok) return@temporaryCardImage reply.message
                    document.copy(image, "Couldn't open the chosen file.")
                    null
                }
            }
        }

    fun createCompactFlash(mib: Int) {
        if (!device.separateCompactFlash || !selectSlot(1)) return
        job("Creating", "Couldn't create the CompactFlash card", cancellable = true) { it.createCompactFlash(mib) }
    }

    fun insertCompactFlash(uri: Uri) {
        if (!device.separateCompactFlash || !selectSlot(1)) return
        job("Copying", "Couldn't insert the CompactFlash card", cancellable = true) { it.insertCompactFlash(uri) }
    }

    fun createPsionPcCard(mib: Int) {
        if (!device.psionSeries7Family || !selectSlot(0)) return
        job("Creating", "Couldn't create the PC Card", cancellable = true) { it.createPcCard(mib) }
    }

    fun insertPsionPcCard(uri: Uri) {
        if (!device.psionSeries7Family || !selectSlot(0)) return
        job("Copying", "Couldn't insert the PC Card", cancellable = true) { it.insertPcCard(uri) }
    }

    fun queueZaurusPackages(uris: List<Uri>, n: Int) {
        if (!device.zaurus || uris.isEmpty() || !selectSlot(n)) return
        job("Queuing packages", "Couldn't queue all packages", cancellable = true) { c ->
            val failures = mutableListOf<String>()
            var queued = 0
            for ((index, uri) in uris.withIndex()) {
                if (c.cancelled) throw SdCard.Failed("File transfer cancelled.", "cancelled")
                try {
                    c.queueZaurusPackage(uri)
                    queued++
                } catch (e: Exception) {
                    if (c.cancelled) throw SdCard.Failed("File transfer cancelled.", "cancelled")
                    failures += "${displayName(uri) ?: "IPK package"}: ${SdCard.message(e)}"
                }
                progressed((index + 1f) / uris.size)
            }
            val next = "Reinsert the card and open Add/Remove Software on the Zaurus."
            if (failures.isNotEmpty()) {
                val summary = if (queued == 0) "" else "$queued queued. $next\n\n"
                throw SdCard.Failed(summary + failures.joinToString("\n"))
            }
            activity.runOnUiThread { note = "$queued queued. $next" }
        }
    }

    // A linked card that's free goes in on a tap.
    fun insertLinked(n: Int = 0) {
        val shown = shownOf(n)
        val id = shown.linkedId ?: return
        if (shown.linkedHolder == null && selectSlot(n)) changeCard(id)
    }

    // Card work from the picker on a worker with progress and Cancel; the picker comes back with the new card chosen.
    private fun cardJob(label: String, failTitle: String,
                        work: (cancelled: () -> Boolean, progress: (Long, Long) -> Unit, made: (String) -> Unit) -> String?) {
        if (busy != null) return
        val cancel = java.util.concurrent.atomic.AtomicBoolean(false)
        cardCancel = cancel
        canCancelFiles = true
        cancellingFiles = false
        busy = label
        progress = null
        activity.lifecycleScope.launch {
            var made: String? = null
            val error = withContext(Dispatchers.IO) {
                work({ cancel.get() }, { done, total ->
                    if (total > 0) activity.runOnUiThread { if (busy != null) progress = done.toFloat() / total }
                }) { made = it }
            }
            cardCancel = null
            busy = null
            progress = null
            canCancelFiles = false
            cancellingFiles = false
            when (error) {
                null -> pendingImage?.let { pickerKinds = it.kinds } ?: openPicker(made)
                COPY_CANCELLED -> note = "Cancelled"
                else -> alert = failTitle to error
            }
        }
    }

    // A new card from the picker, made on a worker with progress and Cancel, then selected.
    fun makeCard(cardName: String, kind: String, size: Int) {
        pickerMaking = false
        cardJob("Making the card", "Couldn't make the card") { cancelled, progress, made ->
            Cards.makeCard(sessions, cardName, kind, size, cancelled, progress, made, formatUiqStick = device.rita)
        }
    }

    // Import image… in the picker: the image goes into Cards as a new card of a type this slot takes, then
    // the picker shows it chosen. A raw SD or Pro image is read in place; a classic stick and a document that
    // isn't a plain file go through a private copy. Asks for the type when more than one fits.
    private class PendingImage(val base: String, val from: android.net.Uri, val fd: android.os.ParcelFileDescriptor?, val temp: File?, val kinds: List<String>)
    private var pendingImage: PendingImage? = null
    var pickerKinds by mutableStateOf<List<String>?>(null)
    var pickerFolder by mutableStateOf<CardsModel.FolderDraft?>(null)

    fun importImage(from: android.net.Uri) {
        if (busy != null) return
        pendingImage = null
        val resolver = activity.contentResolver
        cardJob("Reading the image", "Couldn't import the image") { cancelled, progress, made ->
            val base = (CardImageIO.displayName(resolver, from) ?: "").substringBeforeLast('.')
            val direct = CardImageIO.openRegular(resolver, from)
            if (direct == null) return@cardJob copyAndImport(from, base, null, cancelled, progress, made)
            val size = direct.statSize
            val head = ByteArray(8)
            if (size < 0 || size > CardImageIO.MAX_BYTES) { direct.close(); return@cardJob CardImageIO.NO_FIT }
            if (!CardImageIO.readHead(direct, head)) { direct.close(); return@cardJob "Couldn't read the image." }
            val kinds = CardChoices.imageKinds(head, size, listOf(device)).filter { CardChoices.deviceTakesKind(device, it, cardSlot) }
            if (kinds.isEmpty()) { direct.close(); return@cardJob "This machine doesn't take a card like that." }
            if (kinds.size > 1) {
                pendingImage = PendingImage(base, from, direct, null, kinds)
                return@cardJob null
            }
            if (kinds.first() == "ms") { direct.close(); return@cardJob copyAndImport(from, base, null, cancelled, progress, made) }
            direct.use { Cards.importCard(sessions, File("/proc/self/fd/${it.fd}"), kinds.first(), base, cancelled, progress, made, fd = it.fd) }
        }
    }

    private fun copyAndImport(from: android.net.Uri, base: String, chosen: String?, cancelled: () -> Boolean,
                              progress: (Long, Long) -> Unit, made: (String) -> Unit): String? {
        val temp = File(activity.cacheDir, "card-import.img")
        CardImageIO.copyTo(activity.contentResolver, from, temp, cancelled, progress)?.let { return it }
        val head = ByteArray(8)
        temp.inputStream().use { it.read(head) }
        val kinds = chosen?.let { listOf(it) } ?: CardChoices.imageKinds(head, temp.length(), listOf(device)).filter { CardChoices.deviceTakesKind(device, it, cardSlot) }
        if (kinds.isEmpty()) { temp.delete(); return "This machine doesn't take a card like that." }
        if (kinds.size > 1) {
            pendingImage = PendingImage(base, from, null, temp, kinds)
            return null
        }
        return try { Cards.importCard(sessions, temp, kinds.first(), base, cancelled, progress, made) } finally { temp.delete() }
    }

    // The type picked for an image that fits more than one; null drops it.
    fun importImageAs(kind: String?) {
        pickerKinds = null
        val pending = pendingImage ?: return
        pendingImage = null
        if (kind == null) { pending.fd?.close(); pending.temp?.delete(); return }
        cardJob("Importing the image", "Couldn't import the image") { cancelled, progress, made ->
            val fd = pending.fd
            val temp = pending.temp
            when {
                fd != null && kind == "ms" -> { fd.close(); copyAndImport(pending.from, pending.base, kind, cancelled, progress, made) }
                fd != null -> fd.use { Cards.importCard(sessions, File("/proc/self/fd/${it.fd}"), kind, pending.base, cancelled, progress, made, fd = it.fd) }
                temp != null -> try { Cards.importCard(sessions, temp, kind, pending.base, cancelled, progress, made) } finally { temp.delete() }
                else -> "Couldn't read the image."
            }
        }
    }

    // Import folder… in the picker: measures the picked folder, then asks for the card's name, type and size.
    fun importFolder(tree: android.net.Uri) {
        if (busy != null) return
        activity.lifecycleScope.launch {
            val draft = withContext(Dispatchers.IO) {
                try {
                    val root = FolderCard.Document.root(activity.contentResolver, tree)
                    CardsModel.FolderDraft(root, FolderCard.measure(root))
                } catch (e: Exception) {
                    null
                }
            }
            val sizes = FolderCard.kinds().filter { CardChoices.deviceTakesKind(device, it, cardSlot) }.flatMap { kind -> CardChoices.sizesFor(kind) }
            when {
                draft == null -> alert = "Import folder" to "Couldn't read the folder."
                draft.plan.problem != null -> alert = "Import folder" to draft.plan.problem
                sizes.none { FolderCard.fits(draft.plan, it) } -> alert = "Import folder" to "The folder is too big for a card."
                else -> pickerFolder = draft
            }
        }
    }

    fun makeFromFolder(draft: CardsModel.FolderDraft, cardName: String, kind: String, size: Int) {
        pickerFolder = null
        cardJob("Building the card", "Couldn't build the card") { cancelled, progress, made ->
            Cards.importFolderCard(sessions, draft.root, cardName, kind, size, cancelled, progress, made)
        }
    }

    fun startPickerLink() {
        val id = picker?.selected ?: return
        val dir = machineDir ?: return
        activity.lifecycleScope.launch {
            pickerLinking = withContext(Dispatchers.IO) {
                Cards.readCard(Cards.entryDir(Cards.libraryFor(sessions), id))?.let { it to CardChoices.linkOptions(sessions, id, dir, Cards.SlotRef(dir, cardSlot)) }
            }
        }
    }

    // Takes this slot off its card's links and leaves the other machines' links. The card stays where it is:
    // in this slot if it's in, otherwise in the drawer or the machine holding it.
    fun unlink(n: Int) {
        val dir = machineDir ?: return
        val id = shownOf(n).linkId ?: return
        if (busy != null) return
        busy = "Unlinking"
        activity.lifecycleScope.launch {
            val error = withContext(Dispatchers.IO) { Cards.setLinks(sessions, id, CardChoices.linksWithout(sessions, id, Cards.SlotRef(dir, n)), dir) }
            busy = null
            if (error != null) alert = "Couldn't unlink the card" to error
            refresh()
        }
    }

    fun linkFromPicker(card: Cards.Card, machines: List<Cards.SlotRef>) {
        pickerLinking = null
        val dir = machineDir ?: return
        activity.lifecycleScope.launch {
            val moved = mutableListOf<String>()
            val error = withContext(Dispatchers.IO) { Cards.setLinks(sessions, card.id, machines, dir, moved) }
            if (error != null) alert = "Couldn't link the card" to error
            else if (moved.isNotEmpty()) note = "${moved.joinToString(", ")} now linked to ${card.name}"
            openPicker(card.id)
            refresh()
        }
    }

    // Database work through the control link; leaves the card state alone.
    fun palm(label: String, failTitle: String, work: (PalmDatabases) -> Unit) {
        val d = databases ?: return
        if (busy != null || waiting()) return
        busy = label
        activity.lifecycleScope.launch {
            val error = withContext(Dispatchers.IO) {
                try {
                    work(d)
                    null
                } catch (e: Exception) {
                    if (e is PalmDatabases.Failed || e is ExportUnopened || e is ExportMessage) e.message
                else "Couldn't read or write the file."
                }
            }
            busy = null
            if (error != null) alert = failTitle to error
        }
    }

    // Installs the picked files one after the other, in the order picked; a failure doesn't stop
    // the rest. One busy state for the batch, and one alert naming what failed.
    fun install(uris: List<android.net.Uri>) {
        val d = databases ?: return
        if (uris.isEmpty() || busy != null || waiting()) return
        busy = "Installing"
        activity.lifecycleScope.launch {
            var last = ""
            val result = withContext(Dispatchers.IO) {
                InstallBatch.run(uris, { displayName(it) ?: "A file" }, { n, total ->
                    if (total > 1) activity.runOnUiThread { busy = "Installing $n of $total" }
                }) {
                    last = d.install(it, if (device.installsToCard || device.deviceEmulator || device.aximX51v) displayName(it) ?: "file" else null,
                        copyOnly = device.installsToCard && uris.size > 1)
                }
            }
            busy = null
            val summary = result.summary()
            if (summary != null) alert = "Couldn't install" to summary
            else note = if (uris.size == 1) last else if (device.installsToCard) "${uris.size} files copied to the SD card" else "${uris.size} applications installed"
            loadApps()
        }
    }

    // The applications in RAM, as the core lists them; null until the first read.
    var apps by mutableStateOf<List<PalmDatabases.Info>?>(null)
        private set
    // Shown for an empty list instead of "No applications", e.g. while the Palm is asleep.
    var appsNote by mutableStateOf<String?>(null)
        private set

    var retrySleepingList = false
        private set

    fun loadApps(retry: Boolean = false) {
        val d = databases ?: return
        if (waitingForGdb) return
        activity.lifecycleScope.launch {
            var note: String? = null
            retrySleepingList = false
            var asleep = false
            apps = withContext(Dispatchers.IO) {
                try {
                    if (retry && device.id == "palm-tx" && d.sleepingList("busy")) {
                        asleep = true
                        note = "The device is asleep"
                        emptyList()
                    } else d.applications()
                } catch (e: Exception) {
                    val code = (e as? PalmDatabases.Failed)?.code.orEmpty()
                    Log.w(FrondActivity.TAG, "Application list failed: ${code.ifEmpty { "invalid" }}")
                    if (e is PalmDatabases.Failed && device.id == "palm-tx") note = e.message
                    asleep = d.sleepingList(code)
                    if (asleep) note = "The device is asleep"
                    emptyList()
                }
            }
            retrySleepingList = asleep
            appsNote = note
        }
    }

    var installedPrograms by mutableStateOf<List<String>>(emptyList())
        private set
    var installedProgramsNote by mutableStateOf<String?>("Installed programs haven’t been read")
        private set
    var readingInstalledPrograms by mutableStateOf(false)
        private set

    fun refreshInstalledPrograms() {
        val control = link ?: return
        if ((!device.rx1950 && !device.rx5915 && !device.ipaq210) || readingInstalledPrograms || waitingForGdb || busy != null) return
        readingInstalledPrograms = true
        installedProgramsNote = null
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { control.request("winmo-apps", timeoutSeconds = 10) }
            if (!reply.ok) acceptInstalledPrograms(false, reply.message)
        }
    }

    fun acceptInstalledPrograms(ok: Boolean, message: String) {
        if (!readingInstalledPrograms) return
        readingInstalledPrograms = false
        if (!ok) {
            installedProgramsNote = message
            return
        }
        try {
            val parser = android.util.Xml.newPullParser()
            parser.setInput(message.reader())
            val names = mutableSetOf<String>()
            var uninstall = false
            var found = false
            while (true) {
                when (parser.nextToken()) {
                    org.xmlpull.v1.XmlPullParser.END_DOCUMENT -> break
                    org.xmlpull.v1.XmlPullParser.DOCDECL -> error("Unexpected document declaration")
                    org.xmlpull.v1.XmlPullParser.START_TAG -> {
                        val type = parser.getAttributeValue(null, "type")
                        when (parser.depth) {
                            1 -> require(parser.name == "wap-provisioningdoc")
                            2 -> {
                                uninstall = parser.name == "characteristic" && type == "UnInstall"
                                found = found || uninstall
                            }
                            3 -> if (uninstall && parser.name == "characteristic" && !type.isNullOrEmpty()) names.add(type)
                        }
                    }
                }
            }
            require(found)
            installedPrograms = names.sortedWith(String.CASE_INSENSITIVE_ORDER)
            installedProgramsNote = if (names.isEmpty()) "No installed programs" else null
        } catch (e: Exception) {
            installedProgramsNote = "Windows Mobile returned an invalid program list."
        }
    }

    private fun displayName(uri: android.net.Uri): String? = try {
        activity.contentResolver.query(uri, arrayOf(android.provider.OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) c.getString(0) else null
        }
    } catch (e: Exception) {
        null
    }

    // Asks for a name at once and fills the list of RAM databases in when the core has read it.
    // A failed list still lets you type a name.
    var listing by mutableStateOf(false)
        private set
    private var asks = 0

    fun askName(what: String) {
        val d = databases ?: return
        if (busy != null || naming != null || waiting()) return
        found = emptyList()
        foundNote = null
        naming = what
        listing = true
        val asked = ++asks
        activity.lifecycleScope.launch {
            var note: String? = null
            val list = withContext(Dispatchers.IO) {
                try { d.list() } catch (e: Exception) {
                    Log.w(FrondActivity.TAG, "database list: ${e.message}")
                    if (e is PalmDatabases.Failed && e.code == "asleep") note = "The device is asleep"
                    emptyList()
                }
            }
            // A later question has its own list coming.
            if (asked != asks) return@launch
            foundNote = note
            found = if (what == "launch") list.filter { it.application } else list
            listing = false
        }
    }

    // Launching returns to the Palm, where the application opens.
    fun launch(name: String) = palm("Launching", "Couldn't launch") { d ->
        d.launch(name)
        activity.runOnUiThread { activity.finish() }
    }

    fun delete(app: PalmDatabases.Info) = palm("Deleting", "Couldn't delete") { d ->
        try {
            d.remove(app)
            activity.runOnUiThread { note = "${app.name} deleted" }
        } finally {
            activity.runOnUiThread { loadApps() }
        }
    }

    fun export(to: android.net.Uri, name: String?) = palm("Exporting", "Couldn't export") { d ->
        d.export(to, name)
        activity.runOnUiThread { note = if (name == null) "RAM databases exported" else "$name exported" }
    }

    // Saves this machine with its cards as a portable folder, zipped to `to`.
    fun exportPortable(to: android.net.Uri) = device("Exporting", "Couldn't export the portable folder", false) { l ->
        val document = ExportDocument(activity.contentResolver, to)
        document.guard {
            val temp = File.createTempFile("portable-", "", activity.cacheDir).also { it.delete() }
            try {
                val reply = l.request("export-portable", File(temp, "portable").also { temp.mkdirs() }.path, timeoutSeconds = 600)
                if (!reply.ok) return@guard reply.message
                document.write(activity.cacheDir, "Couldn't write the file.") { out ->
                    java.util.zip.ZipOutputStream(out).use { zip ->
                        for (f in File(temp, "portable").walkTopDown().filter { it.isFile }) {
                            zip.putNextEntry(java.util.zip.ZipEntry(f.relativeTo(File(temp, "portable")).path))
                            f.inputStream().use { it.copyTo(zip, 1 shl 20) }
                            zip.closeEntry()
                        }
                    }
                }
                activity.runOnUiThread { note = "Portable folder exported" }
                null
            } catch (_: java.io.IOException) {
                "Couldn't write the file."
            } catch (_: SecurityException) {
                "Couldn't write the file."
            } finally {
                temp.deleteRecursively()
            }
        }
    }

    // Device menu work through the control link; returns to the Palm when done if back is set.
    private fun device(label: String, failTitle: String, back: Boolean, work: (ControlLink) -> String?) {
        val l = link ?: return
        if (busy != null || waiting()) return
        busy = label
        activity.lifecycleScope.launch {
            val error = withContext(Dispatchers.IO) { work(l) }
            busy = null
            if (error != null) alert = failTitle to error
            else if (back) activity.finish()
        }
    }

    private fun ControlLink.control(action: Action, on: Boolean = false, value: String = "", timeout: Long = 5): ControlLink.Reply {
        val cmd = MachineControl.request(device, action, on, value)
            ?: return ControlLink.Reply(false, "unsupported", "This control is unavailable.")
        return request(cmd.name, cmd.argument, timeoutSeconds = timeout)
    }

    private fun send(l: ControlLink, command: String): String? {
        val reply = l.request(command, timeoutSeconds = 30)
        return if (reply.ok) null else reply.message
    }

    // The Palm infrared keyboard: attached or not, null until the core says.
    var keyboard by mutableStateOf<Boolean?>(null)
        private set

    fun readKeyboard() {
        if (!device.infraredKeyboard) { keyboard = false; return }
        val l = link ?: return
        if (waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("keyboard-state", timeoutSeconds = 30) }
            if (reply.ok) keyboard = reply.message == "attached"
        }
    }

    // The running machine's session id, null when it has none.
    internal val sessionId = Sessions.forPath(activity.applicationContext, FrondActivity.running?.session)?.id
    private val faxMachine: File? get() = sessionId?.takeIf { device.threeFax }?.let {
        Sessions.machine(activity.applicationContext, it)
    }
    val faxFitted: Boolean get() = SiboAccessories.faxFitted(faxMachine)

    private fun machineSettings() = sessionId?.let { Sessions.read(activity.applicationContext, it)?.settings } ?: MachineSettings()

    // The physical switch is part of the guest session, independent of machine preferences.
    var hold by mutableStateOf<Boolean?>(null)
        private set

    fun readHold() {
        val l = link ?: return
        if (!device.holdPresent || waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("hold-state", timeoutSeconds = 30) }
            hold = if (reply.ok) when (reply.message) { "on" -> true; "off" -> false; else -> null } else null
        }
    }

    fun changeHold(on: Boolean) {
        if (!device.holdSupported || hold == null) return
        device("Changing Hold", "Couldn't change Hold", false) { l ->
            val changed = l.control(Action.Hold, on, timeout = 30)
            val current = l.request("hold-state", timeoutSeconds = 30)
            val actual = if (current.ok) when (current.message) { "on" -> true; "off" -> false; else -> null } else null
            activity.runOnUiThread { hold = actual }
            if (!changed.ok) changed.message else if (!current.ok) current.message else null
        }
    }

    var phone by mutableStateOf<PhoneRadio?>(null)
        private set
    var phonePowerTarget by mutableStateOf<Boolean?>(null)
        private set
    private var phoneOperation = 0

    fun readPhone() {
        if (!device.phoneRadio || waitingForGdb) return
        activity.lifecycleScope.launch { refreshPhone() }
    }

    suspend fun refreshPhone() {
        val l = link ?: return
        if (!device.phoneRadio || waitingForGdb || busy != null) return
        val response = withContext(Dispatchers.IO) { l.request("phone-state", timeoutSeconds = 5) }
        if (response.ok) acceptPhone(response.message)
    }

    private fun acceptPhone(message: String) {
        val current = PhoneRadio.parse(message) ?: return
        phone = current
        if (phonePowerTarget == current.powered) phonePowerTarget = null
    }

    fun changePhonePower(on: Boolean) {
        val l = link ?: return
        val current = phone ?: return
        if (waitingForGdb || busy != null || phonePowerTarget != null || current.powered == on) return
        phonePowerTarget = on
        val operation = ++phoneOperation
        activity.lifecycleScope.launch {
            val response = withContext(Dispatchers.IO) { l.request("phone-power", if (on) "on" else "off", timeoutSeconds = 5) }
            if (!response.ok) {
                phonePowerTarget = null
                alert = "Couldn't change the radio" to response.message
                return@launch
            }
            acceptPhone(response.message)
            repeat(6) {
                if (operation != phoneOperation || phonePowerTarget == null) return@launch
                delay(1000)
                refreshPhone()
            }
            if (operation == phoneOperation) phonePowerTarget = null
        }
    }

    fun changePhoneSim(inserted: Boolean) {
        if (phone?.simInserted == null || phone?.powered != false || phonePowerTarget != null) return
        changePhone("phone-sim", if (inserted) "in" else "out", "Couldn't change the SIM")
    }

    fun changePhoneSignal(signal: Int) {
        if (phone?.signal == signal || phone == null) return
        changePhone("phone-signal", signal.toString(), "Couldn't change the signal")
    }

    private fun changePhone(command: String, value: String, failure: String) {
        device("Changing phone settings", failure, false) { l ->
            val response = l.request(command, value, timeoutSeconds = 5)
            if (response.ok) activity.runOnUiThread { acceptPhone(response.message) }
            if (response.ok) null else response.message
        }
    }

    // The saved machine settings. Sound applies when the Palm shows again, display changes go to the core at
    // once and show with the Palm, and the audio preview applies at the next start.
    var settings by mutableStateOf(machineSettings())
        private set

    // The one background notification for all printers.
    private val printNotices = PrintNotices(activity.applicationContext, device)

    // The Dana's USB printer; null on any other device.
    val printer: PrinterModel? = if (PrintJob.rowShown(device) && link != null)
        PrinterModel(activity, device, link, sessionId, UsbPort.forStart(device, settings.usbPort), settings.wifiModule, printNotices, { FrondActivity.running?.inBackground == true }, { settings.infrared == InfraredChoice.PRINTER }) { alert = "USB printer" to it }
    else null

    // The infrared printer's jobs, on every device with infrared; polled while the infrared choice is Printer.
    private val irPrinterCommand = Printing.command(device, Printing.Source.Infrared)
    val irPrinter: PrintJobs? = if (irPrinterCommand != null && link != null)
        PrintJobs(activity, device, link, irPrinterCommand, "print-ir", "infrared printer", printNotices, { FrondActivity.running?.inBackground == true },
            { if (printer?.plugged == true || settings.serial == InfraredChoice.PLP_PRINTER || settings.serial == InfraredChoice.PRINTER) "infrared printer" else null }) { alert = "Infrared printer" to it }
            .also { it.startPolling { settings.infrared == InfraredChoice.PRINTER } }
    else null

    // Completed jobs can still be waiting after the serial mode changes.
    private val plpPrinterCommand = Printing.command(device, Printing.Source.ViaPc)
    val plpPrinter: PrintJobs? = if (plpPrinterCommand != null && link != null)
        PrintJobs(activity, device, link, plpPrinterCommand, "print-wprt", "PC printer", printNotices,
            { FrondActivity.running?.inBackground == true },
            { if (settings.infrared == InfraredChoice.PRINTER) "PC printer" else null }) { alert = "PC printer" to it }
            .also { it.startPolling { true } }
    else null

    // Jobs from the serial port's Printer choice.
    private val serialPrinterJobsCommand = Printing.command(device, Printing.Source.Serial)
    val serialPrinterJobs: PrintJobs? = if (serialPrinterJobsCommand != null && link != null)
        PrintJobs(activity, device, link, serialPrinterJobsCommand, "print-serial", "serial printer", printNotices,
            { FrondActivity.running?.inBackground == true },
            { if (settings.infrared == InfraredChoice.PRINTER) "serial printer" else null }) { alert = "Serial printer" to it }
            .also { it.startPolling { true } }
    else null

    val printSources = listOfNotNull(printer?.jobs, irPrinter, plpPrinter, serialPrinterJobs)

    // The core's Dana view changed (keyboard button, pan, zoom); keeps the sheet's choices current.
    fun acceptSliderState(open: Boolean) {
        if (settings.showKeyboard != open) settings = settings.copy(showKeyboard = open)
    }

    fun acceptDanaView(view: DanaView) {
        if (settings.danaView != view) settings = settings.copy(danaView = view)
    }

    // Saves one field of the machine settings, leaving the others as they are on disk.
    fun changeSettings(next: MachineSettings) {
        val id = sessionId ?: return
        val old = settings
        if (device.isDana() && next.danaView != old.danaView) {
            val running = FrondActivity.running
            if (running == null) {
                alert = "Couldn't change display" to "The emulator isn't running."
                return
            }
            running.changeDanaView(next.danaView) { _, error ->
                settings = machineSettings()
                if (error != null) alert = "Couldn't change display" to error
            }
            return
        }
        try {
            Sessions.updateSettings(activity.applicationContext, id) { cur -> mergeSettingsChange(cur, old, next, device) }
            settings = machineSettings()
            FrondActivity.running?.applyDisplay()
            FrondActivity.running?.applySpeed()
            FrondActivity.running?.applyMips()
            FrondActivity.running?.applyBarMode()
            FrondActivity.running?.applyRumble()
            FrondActivity.running?.applyRecordKey()
            FrondActivity.running?.battery?.changed(settings)
            if (settings.headphonesIn != old.headphonesIn) FrondActivity.running?.applyHeadphones()
        } catch (e: Exception) {
            alert = "Couldn't save settings" to "Couldn't write the machine settings. Free some space and try again."
        }
    }

    var microphone by mutableStateOf("off")
        private set
    private val microphoneOwner = FrondActivity.running
    private var microphoneRevision = 0L

    fun readMicrophone() {
        if (!device.microphone) return
        val revision = ++microphoneRevision
        activity.lifecycleScope.launch {
            val state = withContext(Dispatchers.IO) { link?.request("microphone-state", timeoutSeconds = 10) }
            if (state?.ok == true && revision == microphoneRevision && microphone != "pending") microphone = state.message
        }
    }

    fun changeMicrophone(on: Boolean) {
        if (!device.microphone || FrondActivity.running !== microphoneOwner) return
        microphoneRevision++
        microphoneOwner?.microphoneOnReturn(on)
        val id = sessionId ?: return
        try { Sessions.updateSettings(activity.applicationContext, id) { it.copy(microphone = on) } }
        catch (e: Exception) { alert = "Couldn't save settings" to "Couldn't write the machine settings. Free some space and try again." }
        if (on) microphone = "pending"
        else {
            microphone = "off"
            activity.lifecycleScope.launch { withContext(Dispatchers.IO) { link?.request("microphone-mode", "off", timeoutSeconds = 10) } }
        }
    }

    // The core's microphone state as it changed, unless a request of ours is waiting.
    fun acceptMicrophone(state: String) {
        if (!device.microphone) return
        microphoneRevision++
        microphone = HostAudio.captureEvent(microphone, state)
    }

    // The request has gone to the core: reads what it says now.
    fun settleMicrophone() {
        if (microphone == "pending") microphone = "off"
        readMicrophone()
    }

    fun cancelMicrophoneRequest() {
        microphoneOwner?.microphoneOnReturn(false)
        if (microphone == "pending") microphone = "off"
    }

    fun microphoneDenied() { changeMicrophone(false); microphone = "off Permission denied" }

    // The camera's source as the app chose it, and the core's camera-state.
    private var springboardCameraFitted by mutableStateOf(false)
    val cameraAvailable: Boolean get() = (device.camera && (device.id != "casio-be300" || casioCamera == "in")) || springboardCameraFitted

    var camera by mutableStateOf(CameraFrames.Choice.PATTERN)
        private set
    var cameraState by mutableStateOf("pattern")
        private set

    fun readCamera() {
        if (device.id == "casio-be300") readCasioCards()
        if (!device.camera && !device.springboard) return
        activity.lifecycleScope.launch {
            val state = withContext(Dispatchers.IO) { link?.request("camera-state", timeoutSeconds = 10) }
            if (state?.ok == true) cameraFromCore(state.message)
            else if (device.springboard) cameraFromCore("unavailable")
        }
    }

    // The core's state changed; anything but frames means the feed has stopped.
    fun cameraFromCore(state: String) {
        if (device.springboard) springboardCameraFitted = state != "unavailable"
        cameraState = if (state == "unavailable") "pattern" else state
        if (!CameraFrames.stillFeeding(state)) camera = CameraFrames.Choice.PATTERN
    }

    fun chooseCamera(choice: CameraFrames.Choice, picture: android.net.Uri? = null) {
        if (!cameraAvailable || FrondActivity.running !== microphoneOwner) return
        microphoneOwner?.chooseCamera(choice, picture)
    }

    fun cameraChosen(choice: CameraFrames.Choice) {
        camera = choice
        cameraState = if (choice == CameraFrames.Choice.PATTERN) "pattern" else "frames"
    }

    fun cameraFailed(why: String) { camera = CameraFrames.Choice.PATTERN; cameraState = "pattern $why" }

    fun cameraDenied() = cameraFailed("Permission denied")

    fun attachKeyboard(on: Boolean) {
        val command = Peripherals.keyboard(device, true, on, settings.infrared != InfraredChoice.OFF) ?: return
        device(if (on) "Attaching" else "Detaching", if (on) "Couldn't attach the keyboard" else "Couldn't detach the keyboard", false) { l ->
            val reply = l.request(command, if (on) "on" else "off", timeoutSeconds = 30)
            if (reply.ok) activity.runOnUiThread { keyboard = reply.message == "attached" }
            // Without Palm's driver the keys go nowhere, so say so once the keyboard is in.
            if (reply.ok && reply.message == "attached") {
                val list = l.request("db-list", timeoutSeconds = 30)
                if (list.ok && !PalmDatabases.keyboardDriverInstalled(PalmDatabases.parseList(list.message)))
                    activity.runOnUiThread {
                        alert = "No keyboard driver" to "Install Palm's Universal Wireless Keyboard driver 1.13 in the device and turn it on in Keyboard."
                    }
            }
            if (reply.ok) null else reply.message
        }
    }

    // The CLIE game controller: see RunningMenu.State.gamepad.
    var gamepad by mutableStateOf<String?>(null)
        private set

    fun readGamepad() {
        val l = link ?: return
        if (!device.clieGamepad || waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("gamepad-state", timeoutSeconds = 30) }
            if (reply.ok) adoptGamepad(reply.message)
        }
    }

    private fun adoptGamepad(message: String) {
        gamepad = RunningMenu.gamepadState(message)
        FrondActivity.running?.gamepadStateRead(gamepad)
    }

    // Plugs the pad in or out without a reset, and keeps the choice as the machine's setting.
    fun changeGamepad(on: Boolean) {
        if (!device.clieGamepad || gamepad == null) return
        device(if (on) "Plugging in" else "Unplugging", "Couldn't change the game controller", false) { l ->
            val changed = l.request("gamepad", if (on) "on" else "off", timeoutSeconds = 30)
            val current = l.request("gamepad-state", timeoutSeconds = 30)
            if (current.ok) activity.runOnUiThread { adoptGamepad(current.message) }
            if (changed.ok) {
                sessionId?.let { id ->
                    try { Sessions.updateSettings(activity.applicationContext, id) { it.copy(gamepad = on) } } catch (_: Exception) {}
                }
            }
            if (!changed.ok) changed.message else if (!current.ok) current.message else null
        }
    }

    // The core's network mode, null until it says.
    var network by mutableStateOf<NetworkMode?>(null)
        private set

    fun readNetwork() {
        val l = link ?: return
        if (waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("network-state", timeoutSeconds = 30) }
            if (!reply.ok) return@launch
            network = NetworkMode.byId(reply.message)
            // The machine's saved mode goes on once per start (per core link, so a re-created activity doesn't resend it).
            if (networkAppliedLink?.get() !== l) {
                val wanted = machineSettings().network
                if (wanted == network || wanted !in device.networkModes) { networkAppliedLink = java.lang.ref.WeakReference(l); return@launch }
                val set = withContext(Dispatchers.IO) { l.request("network-mode", wanted.id, timeoutSeconds = 30) }
                if (set.ok) {
                    networkAppliedLink = java.lang.ref.WeakReference(l)
                    network = NetworkMode.byId(set.message)
                }
            }
        }
    }

    // Live, like the desktop's Network menu; changing it closes the Palm's connections.
    fun changeWifiSecurity(mode: WifiSecurity) = device("Changing Wi-Fi security", "Couldn't change Wi-Fi security", false) { l ->
        if (mode !in device.wifiSecurityModes) return@device "Wi-Fi security unavailable."
        val reply = l.request("wifi-security", mode.id, timeoutSeconds = 30)
        if (!reply.ok) return@device reply.message
        val now = WifiSecurity.byId(reply.message) ?: return@device "Unknown Wi-Fi security mode."
        activity.runOnUiThread { settings = settings.copy(wifiSecurity = now) }
        try {
            sessionId?.let { id ->
                Sessions.updateSettings(activity.applicationContext, id) { it.copy(wifiSecurity = now) }
            }
            null
        } catch (e: Exception) {
            "Couldn't write the machine settings. Free some space and try again."
        }
    }

    fun changeNetwork(mode: NetworkMode) = device("Changing the network", "Couldn't change the network", false) { l ->
        val reply = l.request("network-mode", mode.id, timeoutSeconds = 30)
        if (!reply.ok) return@device reply.message
        val now = NetworkMode.byId(reply.message)
        activity.runOnUiThread { network = now }
        try {
            sessionId?.let { id ->
                if (now != null && now in device.networkModes)
                    Sessions.updateSettings(activity.applicationContext, id) { it.copy(network = now) }
            }
            activity.runOnUiThread { settings = machineSettings() }
            null
        } catch (e: Exception) {
            "Couldn't write the machine settings. Free some space and try again."
        }
    }

    // Infrared over a connection, as IrLink says. Kept up to date while the menu is open.
    var beam by mutableStateOf(IrLink.status.value)
        private set

    // Infrared Wait for a peer, as its relay says.
    var beamRelay by mutableStateOf(IrRelay.status.value)
        private set

    fun watchBeam() {
        activity.lifecycleScope.launch { IrRelay.status.collect { beamRelay = it } }
        activity.lifecycleScope.launch {
            IrLink.status.collect {
                val changed = it.active != beam.active
                beam = it
                // Beaming ending can come with the core restoring the keyboard from a loaded session.
                if (changed) readKeyboard()
            }
        }
    }

    // The infrared setting is kept with the machine.
    fun changeBeam(choice: String) = device("Changing infrared beaming", "Couldn't change infrared beaming", false) { l ->
        val leftPrinter = settings.infrared == InfraredChoice.PRINTER && choice != InfraredChoice.PRINTER
        sessionId?.let { id -> Sessions.updateSettings(activity.applicationContext, id) { it.copy(infrared = choice) } }
        activity.runOnUiThread { settings = settings.copy(infrared = choice) }
        if (InfraredChoice.linkId(choice) != null) FrondActivity.running?.askLocalNetwork()
        val error = IrLink.apply(activity.applicationContext, l, choice, name, device)
        // The core throws its printer output away when the mode changes, but only if it did change.
        if (leftPrinter && error == null) irPrinter?.dropAll()
        error
    }

    // The serial port over a connection, as SerialLink says, and USB HotSync over the network, as its relay says.
    var serial by mutableStateOf(SerialLink.status.value)
        private set
    var serialRelay by mutableStateOf(SerialRelay.status.value)
        private set
    var usb by mutableStateOf(UsbLink.status.value)
        private set

    // The debugger's relay, on only when Settings turned it on for this run.
    var debugger by mutableStateOf(DebugLink.status.value)
        private set

    fun watchLinks() {
        activity.lifecycleScope.launch { SerialLink.status.collect { serial = it } }
        activity.lifecycleScope.launch { SerialRelay.status.collect { serialRelay = it } }
        activity.lifecycleScope.launch { UsbLink.status.collect { usb = it } }
        activity.lifecycleScope.launch { DebugLink.status.collect { debugger = it } }
    }

    var serialSync by mutableStateOf(false)
        private set
    var usbSync by mutableStateOf(false)
        private set

    fun acceptSyncRoute(port: String, state: String) {
        val attached = state == "sync" || state.startsWith("sync ")
        if (port == "serial" && SyncProtocol.serialHotSync(device)) serialSync = attached
        if (port == "usb" && SyncProtocol.usbHotSync(device)) usbSync = attached
    }

    fun readSyncPorts() {
        val serialSupported = SyncProtocol.serialHotSync(device)
        val usbSupported = SyncProtocol.usbHotSync(device)
        if (!serialSupported && !usbSupported) return
        val l = link ?: return
        activity.lifecycleScope.launch {
            for ((port, supported) in listOf("serial" to serialSupported, "usb" to usbSupported)) {
                if (!supported) continue
                val reply = withContext(Dispatchers.IO) { l.request("$port-state", timeoutSeconds = 5) }
                if (reply.ok) acceptSyncRoute(port, reply.message)
            }
        }
    }

    // The machine's serial setting, applied to the core and any external link.
    fun changeSerial(choice: String) {
        if (Peripherals.port(device, Device.SERIAL, faxFitted) == null) return
        if (choice == InfraredChoice.KEYBOARD && Peripherals.keyboard(device, false, true, false) == null) return
        if (choice == InfraredChoice.LOCAL_TALK) {
            if (!device.runs(Device.LOCAL_TALK)) return
            if (Links.needsPermission(activity.applicationContext)) {
                FrondActivity.running?.askLocalNetwork { changeSerial(choice) }
                return
            }
        }
        val attachedSync = serialSync
        device("Changing the serial port", "Couldn't change the serial port", false) { l ->
            val before = settings.serial
            if (InfraredChoice.linkId(choice) != null) FrondActivity.running?.askLocalNetwork()
            fun remember() {
                sessionId?.let { id -> Sessions.updateSettings(activity.applicationContext, id) { it.copy(serial = choice) } }
                activity.runOnUiThread { settings = settings.copy(serial = choice) }
            }
            val printerChange = before in setOf(InfraredChoice.PLP_PRINTER, InfraredChoice.PRINTER) || choice in setOf(InfraredChoice.PLP_PRINTER, InfraredChoice.PRINTER)
            val localTalkChange = before == InfraredChoice.LOCAL_TALK || choice == InfraredChoice.LOCAL_TALK
            if (!printerChange && !localTalkChange) remember()
            val error = SerialLink.apply(activity.applicationContext, l, choice, name, device,
                attachedSync = attachedSync, modemSync = sessionId != null && device.runs68k)
            if ((printerChange || localTalkChange) && error == null) remember()
            if (device.serialKeyboard) activity.runOnUiThread { FrondActivity.running?.readKeyboard() }
            error
        }
    }

    fun changeUsbSync() = device("Changing USB HotSync", "Couldn't change USB HotSync", false) { l ->
        val choice = "sync"
        val command = ConnectionRoute.mode(device, Device.USB, choice) ?: return@device "USB is unavailable."
        val reply = l.request(command, choice, timeoutSeconds = 30)
        if (reply.ok) UsbLink.stop()
        if (reply.ok) null else reply.message
    }

    fun changeUsb(mode: BeamMode) {
        val label = if (device.ipaq210) "USB serial" else "USB HotSync"
        device("Changing $label", "Couldn't change $label", false) { l ->
            if (ConnectionRoute.mode(device, Device.USB, mode.encode()) == null) return@device "USB is unavailable."
            UsbLink.set(activity.applicationContext, l, mode)
        }
    }

    // Windows CE: the USB cable in or out (usb-mode on or off), with the host network behind its RNDIS link.
    var usbCable by mutableStateOf(false)
        private set

    var zaurusUsbCable by mutableStateOf<ZaurusUsbMode?>(null)
        private set

    fun acceptUsbCable(state: String) {
        if (device.zaurusPcLink) zaurusUsbCable = ZaurusUsbMode.fromState(state)
        else if (device.usbNetwork) usbCable = state.startsWith("on")
    }

    fun loadUsbCable() {
        val l = link ?: return
        if ((!device.usbNetwork && !device.zaurusPcLink) || waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { runCatching { l.request("usb-state", timeoutSeconds = 5) }.getOrNull() }
            if (reply != null && reply.ok) acceptUsbCable(reply.message)
        }
    }

    fun changeZaurusUsbCable(mode: ZaurusUsbMode) {
        if (!device.zaurusPcLink || mode == zaurusUsbCable) return
        device("Changing USB cable", "Couldn't change the USB cable", false) { l ->
            val choice = mode.arg
            val command = ConnectionRoute.mode(device, Device.USB, choice) ?: return@device "USB is unavailable."
            val reply = l.request(command, choice, timeoutSeconds = 30)
            if (reply.ok) activity.runOnUiThread { acceptUsbCable(reply.message) }
            if (reply.ok) null else reply.message
        }
    }

    fun changeUsbCable(on: Boolean) = device("Changing USB", "Couldn't change USB", false) { l ->
        val choice = if (on) "on" else "off"
        val command = ConnectionRoute.mode(device, Device.USB, choice) ?: return@device "USB is unavailable."
        val reply = l.request(command, choice, timeoutSeconds = 30)
        if (reply.ok) {
            if (device.ipaq210) UsbLink.stop()
            activity.runOnUiThread { usbCable = reply.message.startsWith("on") }
        }
        if (reply.ok) null else reply.message
    }

    // Bluetooth on This Frond's radio or a connection, as BluetoothLink says, and what the core says about
    // the Palm's radio.
    var bluetooth by mutableStateOf(BluetoothLink.status.value)
        private set
    var radio by mutableStateOf<String?>(null)
        private set
    private var bluetoothWatcher: Job? = null
    private var bluetoothRefresh: Job? = null
    private var bluetoothForeground = false
    private var bluetoothEpoch = 0L
    private var radioReading = false

    fun watchBluetooth() {
        if (bluetoothWatcher != null) return
        bluetoothWatcher = activity.lifecycleScope.launch {
            BluetoothLink.status.collect {
                val before = bluetooth
                bluetooth = it
                if (it.phoneSync != before.phoneSync)
                    activity.syncState(it.phoneSync.ifEmpty { "off" })
                if (it.bt != before.bt || it.active != before.active || it.choice != before.choice) {
                    ++bluetoothEpoch
                    radio = null
                    readRadio()
                }
            }
        }
    }

    fun startBluetoothRefresh() {
        if (bluetoothForeground) return
        bluetoothForeground = true
        ++bluetoothEpoch
        radio = null
        bluetoothRefresh = activity.lifecycleScope.launch {
            while (isActive) {
                readRadio()
                delay(1000)
            }
        }
    }

    fun stopBluetoothRefresh() {
        bluetoothForeground = false
        ++bluetoothEpoch
        bluetoothRefresh?.cancel()
        bluetoothRefresh = null
    }

    fun readRadio() {
        val l = link ?: return
        if (FrondActivity.running?.control !== l) {
            radio = null
            return
        }
        if (!device.bluetooth || !bluetoothForeground || waitingForGdb || radioReading) return
        val epoch = bluetoothEpoch
        radioReading = true
        activity.lifecycleScope.launch {
            try {
                val reply = withContext(Dispatchers.IO) { l.readBluetoothState() }
                if (reply != null && bluetoothForeground && epoch == bluetoothEpoch && FrondActivity.running?.control === l) {
                    radio = if (reply.ok) reply.message else null
                }
            } finally {
                // Pausing stops the scheduler; the blocking request keeps its
                // single-flight slot until the control wait actually returns.
                radioReading = false
            }
        }
    }

    // Kept in the machine's settings, then applied to the core and the link.
    fun changeBluetooth(choice: String) = device("Changing Bluetooth", "Couldn't change Bluetooth", false) { l ->
        sessionId?.let { id -> Sessions.updateSettings(activity.applicationContext, id) { it.copy(bluetooth = choice) } }
        activity.runOnUiThread { settings = settings.copy(bluetooth = choice) }
        if (InfraredChoice.linkId(choice) != null) FrondActivity.running?.askLocalNetwork()
        BluetoothLink.apply(activity.applicationContext, l, choice, name, device, sessionId)
            .also { activity.runOnUiThread { readRadio() } }
    }

    // Both go back to the Palm, where the reset or rotation shows.
    fun reset() = device("Resetting", "Couldn't reset", true) { link ->
        val reply = link.control(Action.Reset, timeout = 30)
        if (reply.ok) null else reply.message
    }

    data class SiboSsdState(val open: Boolean, val a: String, val b: String, val cards: List<String>, val factorySpell: Boolean)
    var siboSsd by mutableStateOf<SiboSsdState?>(null)
        private set

    fun siboStorage(command: String = "state", argument: String = "") {
        if (!device.sibo) return
        device("Reading SSD slots", "Couldn't use the SSD", false) { l ->
            val reply = l.request("sibo-ssd-$command", argument, timeoutSeconds = 15)
            if (!reply.ok) return@device reply.message
            val fields = reply.message.split('\n')
            if (fields.size < 3 || fields[0] !in listOf("open", "closed")) return@device "Invalid SSD state."
            val state = SiboSsdState(fields[0] == "open", ControlLink.decode(fields[1]), ControlLink.decode(fields[2]),
                fields.drop(3).map { ControlLink.decode(it) }.sorted(), reply.code == "ssd-factory-spell")
            activity.runOnUiThread { siboSsd = state }
            null
        }
    }

    fun siboKey(key: String) {
        if (!device.sibo) return
        device("Pressing key", "Couldn't press the key", false) { l ->
            val reply = l.request("sibo-key", key, timeoutSeconds = 10)
            if (reply.ok) null else reply.message
        }
    }

    fun enterBarcode(value: String, scanner: Boolean) {
        if (!device.workabout && !(device.netPad && scanner)) return
        device("Entering barcode", "Couldn't enter the barcode", false) { l ->
            val reply = l.request(if (scanner) "scan-barcode" else "sibo-barcode", value, timeoutSeconds = 10)
            if (reply.ok) null else reply.message
        }
    }

    // Whether the Zaurus NAND has Sharp's update mode; null until the core says.
    var zaurusUpdateMode by mutableStateOf<Boolean?>(null)
        private set

    fun readZaurusUpdateMode() {
        val l = link ?: return
        if (!device.zaurus || device.zaurusTosa || waitingForGdb || busy != null) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("zaurus-update-state", timeoutSeconds = 5) }
            zaurusUpdateMode = if (reply.ok) reply.message == "available" else null
        }
    }

    fun startUpdateMode() = device("Resetting", "Couldn't start update mode", true) { send(it, "zaurus-update-mode") }

    fun rotate() = device("Rotating", "Couldn't rotate", true) { send(it, "rotate") }

    var zaurusMmc by mutableStateOf<Boolean?>(null)
        private set

    private fun showZaurusSdFamily(reply: ControlLink.Reply) {
        if (!reply.ok) return
        zaurusMmc = when (reply.message) {
            "mmc" -> true
            "sd" -> false
            else -> null
        }
    }

    fun readZaurusSdFamily() {
        val l = link ?: return
        if (!device.zaurus || device.zaurusTosa || waitingForGdb) return
        activity.lifecycleScope.launch {
            showZaurusSdFamily(withContext(Dispatchers.IO) { l.request("zaurus-sd-family", timeoutSeconds = 5) })
        }
    }

    fun changeZaurusSdFamily(mmc: Boolean) = device("Changing card type", "Couldn't change the card type", false) { l ->
        val reply = l.request("zaurus-sd-family", if (mmc) "mmc" else "sd", timeoutSeconds = 5)
        activity.runOnUiThread { showZaurusSdFamily(reply) }
        if (reply.ok) null else reply.message
    }

    private var casioCamera by mutableStateOf<String?>(null)
    private var casioModem by mutableStateOf<String?>(null)
    private var casioRequest = 0

    fun casioCommand(name: String, insert: Boolean): String? {
        val state = stateOf(1)
        return Peripherals.card(device.id, name, insert, casioModem.orEmpty(), cfNetworkCard.orEmpty(),
            "", "", state == SdCard.State.INSERTED, casioCamera.orEmpty(), state != SdCard.State.UNKNOWN)
    }

    private fun readCasioCards() {
        val l = link ?: return
        if (waitingForGdb) return
        val request = ++casioRequest
        activity.lifecycleScope.launch {
            val states = withContext(Dispatchers.IO) {
                listOf("cf-network", "cf-modem", "cf-camera").map { command ->
                    l.request(command, timeoutSeconds = 5).takeIf { it.ok }?.message?.substringBefore(' ')
                }
            }
            if (request != casioRequest) return@launch
            cfNetworkCard = states[0]
            casioModem = states[1]
            casioCamera = states[2]
            if (casioCamera == "out") cameraFromCore("unavailable")
        }
    }

    fun changeCasioCard(name: String, insert: Boolean) {
        val command = casioCommand(name, insert) ?: return
        val mode = if (name == "ethernet") (if (insert) "ne2000" else "off")
            else if (insert) "in" else "out"
        ++casioRequest
        device("Changing CF card", "Couldn't change the CF card", false) { l ->
            val reply = l.request(command, mode, timeoutSeconds = 30)
            activity.runOnUiThread {
                when (name) {
                    "modem" -> casioModem = reply.takeIf { it.ok }?.message
                    "camera" -> {
                        casioCamera = reply.takeIf { it.ok }?.message
                        if (casioCamera == "out") cameraFromCore("unavailable")
                    }
                    "ethernet" -> cfNetworkCard = reply.takeIf { it.ok }?.message
                }
                readCasioCards()
            }
            if (reply.ok) null else reply.message
        }
    }

    var cfNetworkCard by mutableStateOf<String?>(null)
        private set
    private val cfNetworkCommand get() = when {
        device.ipaq210 -> "ipaq-cf-network"
        device.clieNx73 -> "clie-cf-network"
        else -> "zaurus-cf-network"
    }

    fun readCfNetworkCard() {
        if (device.id == "casio-be300") return readCasioCards()
        val l = link ?: return
        if (!device.cfNetwork || waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request(cfNetworkCommand, timeoutSeconds = 5) }
            if (reply.ok) cfNetworkCard = reply.message
        }
    }

    fun changeCfNetworkCard(mode: String) =
        device("Changing CF card", "Couldn't change the CF card", false) { l ->
            val reply = l.request(cfNetworkCommand, mode, timeoutSeconds = 30)
            if (reply.ok) activity.runOnUiThread {
                cfNetworkCard = reply.message
                if (!device.zaurus) readCard()
            }
            if (reply.ok) null else reply.message
        }

    internal var pcLink by mutableStateOf<ZaurusPcLink?>(null)
        private set

    fun openPcLink(pauseAudio: Boolean, soundEnabled: () -> Boolean, profileFiles: File? = null,
                   onVisibilityChanged: () -> Unit) {
        val l = link ?: return
        val driveAttached = if (!device.zaurusUsbHost || device.zaurusTosa) false else zaurusUsbDriveAttached
        val directLink = DirectFileLink.forDevice(device)
        if (directLink != null && (profileFiles != null || !directLink.available(settings.serial))) return
        val phoneLink = profileFiles?.let { PhoneFileLink.forDevice(device) }
        if (!(directLink != null || device.zaurusPcLink || phoneLink != null) || pcLink != null || busy != null || waiting() ||
            device.zaurusPcLink && !ZaurusUsbMode.portFree(zaurusUsbCable, driveAttached)) return
        val browser = ZaurusPcLink(activity, l, pauseAudio && !device.linda, soundEnabled, onClose = {
            pcLink = null
            onVisibilityChanged()
        }, notify = { note = it }, profileFiles = profileFiles, directLink = directLink, phoneLink = phoneLink)
        pcLink = browser
        onVisibilityChanged()
        browser.refresh()
    }

    var zaurusUsbDriveAttached by mutableStateOf<Boolean?>(if (device.zaurus && !device.zaurusUsbHost) false else null)
        private set

    var ipaqUsbDock by mutableStateOf<String?>(null)
        private set
    private fun usbChange(choice: String): String? {
        val current = if (device.zaurus) zaurusUsbDriveAttached?.let { if (it) "drive" else "off" }
                      else ipaqUsbDock?.substringBefore(' ')
        return Peripherals.usbHost(device, choice, current, zaurusUsbCable != ZaurusUsbMode.OFF)
    }

    private var ipaqPrintFile by mutableStateOf<File?>(null)
    val ipaqPrintReady get() = ipaqPrintFile != null ||
        (ipaqUsbDock?.substringAfter(" bytes=", "0")?.toLongOrNull() ?: 0) > 0

    @Volatile private var usbCopyInput: java.io.InputStream? = null

    private fun showUsbHost(reply: ControlLink.Reply) {
        if (device.ipaq210 || device.nokiaN8x0 || device.jornada820) {
            if (reply.ok) ipaqUsbDock = reply.message
            else if (reply.code == "timeout" || reply.code == "closed") ipaqUsbDock = null
            return
        }
        if (reply.code == "timeout" || reply.code == "closed") zaurusUsbDriveAttached = null
        else if (reply.ok) zaurusUsbDriveAttached = when {
            reply.message == "off" -> false
            reply.message.startsWith("drive ") -> true
            else -> null
        }
    }

    fun readUsbHost() {
        val l = link ?: return
        if (waitingForGdb) return
        val usbHostCommand = Peripherals.usbHost(device) ?: return
        activity.lifecycleScope.launch {
            showUsbHost(withContext(Dispatchers.IO) { l.request(usbHostCommand, timeoutSeconds = 5) })
        }
    }

    fun changeIpaqUsbDock(choice: String) {
        if (choice == "drive") return
        val usbHostCommand = usbChange(choice) ?: return
        val port = if (device.nokiaN8x0 || device.jornada820) "USB host" else "USB dock"
        device("Changing $port", "Couldn't change the $port", false) { l ->
            val reply = l.request(usbHostCommand, choice, timeoutSeconds = 5)
            activity.runOnUiThread { showUsbHost(reply) }
            if (reply.ok) null else reply.message
        }
    }

    fun saveIpaqPrint(uri: Uri) {
        val held = ipaqPrintFile
        device("Saving print output", "Couldn't save print output", false) { l ->
            val document = ExportDocument(activity.contentResolver, uri)
            document.guard {
                val file = held ?: try {
                    val dir = java.nio.file.Files.createTempDirectory(activity.cacheDir.toPath(), "ipaq-print-").toFile()
                    File(dir, "print.prn")
                } catch (_: java.io.IOException) {
                    return@guard "Couldn't prepare a local copy."
                }
                if (held == null) {
                    val reply = l.request("ipaq-usb-print", file.canonicalPath, timeoutSeconds = 30)
                    if (!reply.ok) {
                        file.parentFile?.deleteRecursively()
                        return@guard reply.message
                    }
                    activity.runOnUiThread { showUsbHost(reply) }
                }
                var damaged: String? = null
                val saved = try {
                    document.copy(file)
                    true
                } catch (e: ExportDamaged) {
                    damaged = e.message
                    false
                } catch (_: java.io.IOException) {
                    false
                } catch (_: SecurityException) {
                    false
                }
                if (saved) file.parentFile?.deleteRecursively()
                activity.runOnUiThread { ipaqPrintFile = if (saved) null else file }
                if (saved) null else damaged ?: "Couldn't write to that file."
            }
        }
    }

    fun closeIpaqPrint() {
        ipaqPrintFile?.parentFile?.deleteRecursively()
        ipaqPrintFile = null
    }

    fun insertUsbDrive(uri: Uri) {
        val l = link ?: return
        if (busy != null || waiting()) return
        val cancel = java.util.concurrent.atomic.AtomicBoolean(false)
        cardCancel = cancel
        canCancelFiles = true
        cancellingFiles = false
        busy = "Opening USB flash drive"
        activity.lifecycleScope.launch {
            try {
                val reply = copyAndAttachUsbDrive(l, uri, cancel)
                if (reply == null) note = "Cancelled"
                else {
                    showUsbHost(reply)
                    if (!reply.ok) alert = "Couldn't insert the USB flash drive" to reply.message
                }
            } finally {
                cardCancel = null
                canCancelFiles = false
                cancellingFiles = false
                busy = null
            }
        }
    }

    private suspend fun copyAndAttachUsbDrive(l: ControlLink, uri: Uri, cancel: java.util.concurrent.atomic.AtomicBoolean) =
        withContext(Dispatchers.IO) {
            val cancelled = { cancel.get() || !isActive }
            val fail = { message: String -> ControlLink.Reply(false, "image", message) }
            val limit = minOf(activity.cacheDir.usableSpace, 0xffffffffL * 512)
            val image = try {
                File.createTempFile("usb-host-", ".img", activity.cacheDir)
            } catch (_: java.io.IOException) {
                return@withContext fail("Couldn't create a local copy of the image.")
            }
            try {
                val input = activity.contentResolver.openInputStream(uri)
                    ?: return@withContext fail("Couldn't open that disk image.")
                usbCopyInput = input
                val copied = input.use { BoundedCardImage.copy(it, image, limit, cancelled) }
                usbCopyInput = null
                if (!copied) return@withContext fail("Couldn't copy the image into the available space.")
                withContext(Dispatchers.Main.immediate) { canCancelFiles = false }
                val usbHostCommand = withContext(Dispatchers.Main.immediate) { usbChange("drive") }
                    ?: return@withContext fail("USB host unavailable.")
                if (cancelled()) null else l.request(usbHostCommand, image.absolutePath, timeoutSeconds = 15)
            } catch (_: java.io.IOException) {
                if (cancelled()) null else fail("Couldn't read that disk image.")
            } catch (_: SecurityException) {
                fail("Couldn't open that disk image.")
            } finally {
                usbCopyInput = null
                // The emulator holds the live read-only file descriptor after a successful insert.
                image.delete()
            }
        }

    fun ejectUsbDrive() = device("Ejecting USB flash drive", "Couldn't eject the USB flash drive", false) { l ->
        val usbHostCommand = usbChange("off") ?: return@device "USB host unavailable."
        val reply = l.request(usbHostCommand, "off", timeoutSeconds = 5)
        activity.runOnUiThread { showUsbHost(reply) }
        if (reply.ok) null else reply.message
    }

    var zaurusRemoteAttached by mutableStateOf<Boolean?>(null)
        private set

    fun readZaurusRemote() {
        val l = link ?: return
        if (!device.hostInput.remote || waitingForGdb || busy != null) return
        zaurusRemoteAttached = null
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("zaurus-remote-state", timeoutSeconds = 5) }
            zaurusRemoteAttached = if (reply.ok) when (reply.message) {
                "in" -> true
                "out" -> false
                else -> null
            } else null
        }
    }

    fun changeZaurusRemote(inserted: Boolean) = changeZaurusJack("zaurus-remote", inserted)

    fun changeZaurusHeadphones(inserted: Boolean) = changeZaurusJack("headphones", inserted)

    private fun changeZaurusJack(command: String, inserted: Boolean) =
        device("Changing audio jack", "Couldn't change the audio jack", false) { l ->
            synchronized(l.audioJackLock) {
                val reply = l.request(command, if (inserted) "in" else "out", timeoutSeconds = 5)
                if (!reply.ok) return@device reply.message
                val remote = command == "zaurus-remote" && reply.message == "in"
                val headphones = command == "headphones" && reply.message == "in"
                activity.runOnUiThread {
                    zaurusRemoteAttached = remote
                    settings = settings.copy(headphonesIn = headphones)
                }
                try {
                    sessionId?.let { id ->
                        Sessions.updateSettings(activity.applicationContext, id) { it.copy(headphonesIn = headphones) }
                    }
                    null
                } catch (e: Exception) {
                    "Couldn't write the machine settings. Free some space and try again."
                }
            }
        }

    fun tapZaurusRemote(key: String) =
        device("Pressing remote button", "Couldn't use the remote", false) { l ->
            val pressed = l.control(Action.Remote, true, key)
            val released: ControlLink.Reply
            try {
                if (pressed.ok) Thread.sleep(400)
            } finally {
                released = l.control(Action.Remote, false, key)
            }
            when {
                !pressed.ok -> pressed.message
                !released.ok -> released.message
                else -> null
            }
        }

    var psionCase by mutableStateOf<String?>(null)
        private set

    fun readPsionCase() {
        val l = link ?: return
        if (!device.epoc || device.geofox || device.netPad || waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("psion-case", timeoutSeconds = 5) }
            if (reply.ok && link === l) psionCase = reply.message
        }
    }

    var ritaFlip by mutableStateOf<String?>(null)
        private set

    fun ritaFlipChanged(position: String) {
        if (position == "open" || position == "closed") ritaFlip = position
    }

    fun readRitaFlip() {
        if (!device.rita || waitingForGdb) return
        val l = link ?: return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("rita-flip", timeoutSeconds = 5) }
            if (reply.ok && link === l) ritaFlipChanged(reply.message)
        }
    }

    fun changeRitaFlip(open: Boolean) = device("Moving flip", "Couldn't move the flip", false) { l ->
        val reply = l.control(Action.Flip, open)
        if (reply.ok) activity.runOnUiThread { ritaFlipChanged(reply.message) }
        if (reply.ok) null else reply.message
    }

    var treoLid by mutableStateOf<String?>(null)
        private set


    fun readTreoLid() {
        val l = link ?: return
        if (!device.runs(Device.LID) || waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request(device.lidCommand, timeoutSeconds = 5) }
            if (reply.ok && link === l) treoLid = reply.message
        }
    }

    fun treoLidChanged(open: Boolean) {
        treoLid = if (open) "open" else "closed"
    }

    fun changeTreoLid(open: Boolean) = device("Moving lid", "Couldn't move the lid", false) { l ->
        val reply = l.control(Action.Lid, open)
        if (reply.ok) activity.runOnUiThread { treoLid = reply.message }
        if (reply.ok) null else reply.message
    }

    fun swivelClieScreen() = device("Moving screen", "Couldn't move the screen", false) { l ->
        val reply = l.request("swivel", "toggle", timeoutSeconds = 5)
        if (reply.ok) null else reply.message
    }

    fun changePsionCase(open: Boolean) = device("Moving case", "Couldn't move the case", false) { l ->
        val reply = l.control(Action.Case, open)
        if (reply.ok) activity.runOnUiThread { psionCase = reply.message }
        if (reply.ok) null else reply.message
    }

    fun pressNetPadPower() = device("Pressing On/Off", "Couldn't press On/Off", false) { l ->
        val reply = l.control(Action.NetPadPower)
        if (reply.ok) null else reply.message
    }

    var zaurusLid by mutableStateOf<String?>(null)
        private set
    var h4350BatteryDoorOpen by mutableStateOf<Boolean?>(null)
        private set

    private fun showH4350BatteryDoor(reply: ControlLink.Reply) {
        h4350BatteryDoorOpen = if (reply.ok) when (reply.message) {
            "open" -> true
            "closed" -> false
            else -> null
        } else null
    }

    fun readH4350BatteryDoor() {
        val l = link ?: return
        if (!device.h4350 || waitingForGdb) return
        activity.lifecycleScope.launch {
            showH4350BatteryDoor(withContext(Dispatchers.IO) { l.request("ipaq-battery-door", timeoutSeconds = 5) })
        }
    }

    fun changeH4350BatteryDoor(open: Boolean) = device("Moving battery door", "Couldn't move the battery door", false) { l ->
        val reply = l.control(Action.BatteryDoor, open)
        activity.runOnUiThread { showH4350BatteryDoor(reply) }
        if (reply.ok) null else reply.message
    }

    var zaurusDoorLocked by mutableStateOf<Boolean?>(null)
        private set

    private fun showZaurusHardware(reply: ControlLink.Reply) {
        if (!reply.ok) return
        val fields = reply.message.split(' ')
        zaurusLid = fields.firstOrNull()
        zaurusDoorLocked = when (fields.getOrNull(1)) {
            "locked" -> true
            "unlocked" -> false
            else -> null
        }
    }

    fun readZaurusHardware() {
        val l = link ?: return
        if (!device.zaurus || device.zaurusTosa || waitingForGdb) return
        activity.lifecycleScope.launch {
            showZaurusHardware(withContext(Dispatchers.IO) { l.request("zaurus-hardware", timeoutSeconds = 5) })
        }
    }

    fun changeZaurusLid(mode: String) = device("Moving lid", "Couldn't move the lid", false) { l ->
        val reply = l.control(Action.ZaurusLid, value = mode)
        activity.runOnUiThread { showZaurusHardware(reply) }
        if (reply.ok) null else reply.message
    }

    fun changeZaurusDoor(locked: Boolean) = device("Moving battery switch", "Couldn't move the battery switch", false) { l ->
        val reply = l.control(Action.ZaurusDoor, locked)
        activity.runOnUiThread { showZaurusHardware(reply) }
        if (reply.ok) null else reply.message
    }

    var cradleAttached by mutableStateOf<Boolean?>(null)
        private set

    // A cradle device out of its cradle has no cable or HotSync button; network HotSync stays possible.
    val outOfCradle: Boolean get() = device.zodiac && cradleAttached == false && !device.supportsNetworkHotSync()

    private fun cradleSetting(reply: ControlLink.Reply): Boolean? = if (reply.ok) when (reply.message) {
        "attached" -> true
        "detached" -> false
        else -> null
    } else null

    fun readCradle() {
        val l = link ?: return
        if (!device.zodiac || waitingForGdb) return
        cradleAttached = null
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { l.request("cradle-setting", timeoutSeconds = 5) }
            cradleAttached = cradleSetting(reply)
        }
    }

    fun changeCradle(attached: Boolean) {
        if (!device.zodiac || cradleAttached == null) return
        device("Changing cradle", "Couldn't change the cradle", false) { l ->
            val changed = l.control(Action.Cradle, attached, timeout = 30)
            val current = l.request("cradle-setting", timeoutSeconds = 5)
            activity.runOnUiThread { cradleAttached = cradleSetting(current) }
            if (!changed.ok) changed.message else if (!current.ok) current.message else null
        }
    }

    // Presses the cradle's HotSync button and goes back to the Palm.
    fun hotSync() = device("Starting HotSync", "Couldn't start HotSync", true) { link ->
        val reply = link.control(Action.HotSync, timeout = 30)
        if (reply.ok) null else reply.message
    }

    // Saves the running session first when requested.
    fun hardReset(saveFirst: Boolean) = device(if (saveFirst) "Saving" else "Resetting", "Couldn't hard reset", true) { l ->
        runHardReset(FrondActivity.running?.session, saveFirst, onSaved = { FrondActivity.running?.savedMachine() }) { command, argument ->
            if (command == "hard-reset") l.control(Action.HardReset, timeout = 30)
            else l.request(command, argument, timeoutSeconds = 120)
        }.also { error ->
            if (error == null && (device.rx1950 || device.rx5915 || device.ipaq210 || device.aximX51v)) activity.runOnUiThread {
                installedPrograms = emptyList()
                readingInstalledPrograms = false
                installedProgramsNote = "Installed programs haven’t been read"
            }
        }
    }

    fun saveCopy(to: android.net.Uri) = device("Saving", "Couldn't save a copy", false) { l ->
        Sessions.saveCopy(activity.applicationContext, l, to, FrondActivity.running?.session).also { if (it == null) activity.runOnUiThread { note = "Copy saved" } }
    }

    // The core's log while the log view is open, or null when it's closed.
    var log by mutableStateOf<String?>(null)

    fun showLog() {
        activity.lifecycleScope.launch {
            log = withContext(Dispatchers.IO) { CoreLog.read(activity.applicationContext) }
        }
    }

    companion object {
        internal fun nokiaRestoreAvailable(device: Device, state: SdCard.State): Boolean =
            device.nokiaGeos && (!device.nokiaGeosMmc || state == SdCard.State.NONE)

        // The core link the saved Network mode has gone onto.
        private var networkAppliedLink: java.lang.ref.WeakReference<ControlLink>? = null

        // Sends hard-reset, after a save of path when saveFirst is set; a failed save erases nothing.
        // onSaved runs after a good save. Returns an error message or null.
        fun runHardReset(path: String?, saveFirst: Boolean, onSaved: () -> Unit = {}, request: (String, String) -> ControlLink.Reply): String? {
            if (saveFirst) {
                if (path == null) return "There's no machine to save."
                val saved = request("save", path)
                if (!saved.ok) return saved.message
                onSaved()
            }
            val reply = request("hard-reset", "")
            return if (reply.ok) null else reply.message
        }
    }

    fun refresh() {
        if (device.cardSupported || device.compactFlash) job("Reading", "Couldn't read the card") { }
    }

    // Lists the open folder again after a change.
    private fun relist(c: SdCard, wanted: String) {
        // The card's folders as the card names them.
        val at = c.read { CardFiles.realPath(it, wanted) }
        val listing = c.list(at)
        activity.runOnUiThread {
            path = at
            entries = listing.entries
            free = listing.free
            total = listing.total
        }
    }

    override fun open(at: String) { job("Reading", "Couldn't open the folder", cancellable = true) { c -> relist(c, at) } }

    override fun up() {
        val p = path ?: return
        if (p == "/") return
        open(p.substringBeforeLast('/').ifEmpty { "/" })
    }

    fun openFiles() = job("Ejecting", "Couldn't open the card", cancellable = true) { c ->
        c.beginEdit()
        val found = SHORTCUTS.filter { c.hasFolder(it) }
        activity.runOnUiThread { shortcuts = found }
        relist(c, "/")
    }

    private fun finishMutation(c: SdCard) {
        c.finishMutation()
        activity.runOnUiThread { canCancelFiles = false; cancellingFiles = false }
    }

    private fun resolver(several: Boolean) = CardFiles.Resolver { name -> prompt.ask(name, several) { activity.runOnUiThread(it) } }

    private fun progressed(fraction: Float) = activity.runOnUiThread { if (busy != null) progress = fraction }

    // A change to the card, then the folder listed again.
    private fun change(label: String, failTitle: String, done: String? = null, work: (SdCard, String) -> String?) {
        val at = path ?: return
        job(label, failTitle, cancellable = true) { c ->
            val text = work(c, at)
            finishMutation(c)
            relist(c, at)
            (done ?: text)?.let { activity.runOnUiThread { note = it } }
        }
    }

    private fun counted(report: CardFiles.Report, what: String): String =
        "${report.done} $what" + if (report.skipped > 0) ", ${report.skipped} skipped" else ""

    override fun addFiles(uris: List<Uri>) = change("Copying", "Couldn't add the files") { c, at ->
        val (added, skipped) = c.addFiles(at, uris, resolver(uris.size > 1), ::progressed)
        counted(CardFiles.Report(added, skipped), "added")
    }

    override fun addFolder(tree: Uri) = change("Copying", "Couldn't add the folder") { c, at ->
        val root = FolderCard.Document.root(activity.applicationContext.contentResolver, tree)
        counted(c.addTree(at, root, resolver(true), ::progressed), "files added")
    }

    override fun makeFolder(name: String) = change("Copying", "Couldn't make the folder") { c, at -> c.makeFolder(at, name); null }

    override fun renameEntry(entry: FatImage.Entry, newName: String) =
        change("Renaming", "Couldn't rename the entry") { c, at -> c.renameEntry(at, entry.name, newName); null }

    override fun deleteEntries(entries: List<FatImage.Entry>) =
        change("Deleting", "Couldn't delete", "Deleted") { c, at -> c.deleteEntries(at, entries.map { it.name }); null }

    override fun paste(sources: List<String>, move: Boolean) = change(if (move) "Moving" else "Copying", "Couldn't paste") { c, at ->
        counted(c.paste(sources, at, move, resolver(sources.size > 1), ::progressed), if (move) "moved" else "copied")
    }

    override fun exportFile(entry: FatImage.Entry, to: Uri) {
        job("Copying", "Couldn't export the file", cancellable = true) { c ->
            c.exportFile(entry, to)
            activity.runOnUiThread { note = "${entry.name} exported" }
        }
    }

    override fun exportEntries(entries: List<FatImage.Entry>, tree: Uri) {
        val at = path ?: return
        job("Copying", "Couldn't copy to the folder", cancellable = true) { c ->
            val host = DocumentHost.root(activity.applicationContext.contentResolver, tree)
            val n = c.exportEntries(at, entries, host, ::progressed)
            activity.runOnUiThread { note = "$n files copied" }
        }
    }

    // As the machine stops: a job on the card is cancelled and the card goes back in before the
    // final save. Blocks; not on the main thread.
    fun putCardBackForStop() {
        val c = card ?: return
        c.cancelJob()
        try { c.finishEdit() } catch (e: Exception) { Log.w(FrondActivity.TAG, "card put back at stop: ${e.message}") }
    }

    // Files… on Internal, while it's open.
    var internal by mutableStateOf<InternalFiles?>(null)
        private set

    var newtonDockBusy by mutableStateOf(false)
        private set

    fun newtonDock(action: String, uri: Uri? = null) {
        val channel = link ?: return
        if (device.newtonGuestReason(action) != null || waiting() ||
            !beginLinkJob("Newton Dock", newtonDock = true) { channel.cancelFiles() }) return
        note = "Tap Connect in Connection on the Newton."
        activity.lifecycleScope.launch {
            try {
                val reply = withContext(Dispatchers.IO) {
                    // Only an export's document is ours to remove.
                    val document = uri?.takeIf { action != "install" && action != "restore" }
                        ?.let { ExportDocument(activity.contentResolver, it) }
                    var exported = false
                    val staging = try {
                        uri?.let { File.createTempFile("newton-dock-", ".tmp", activity.cacheDir) }
                    } catch (e: java.io.IOException) {
                        document?.discard()
                        throw e
                    }
                    try {
                        if (uri != null && staging != null && (action == "install" || action == "restore")) {
                            val source = activity.contentResolver.openInputStream(uri) ?: error("Couldn't open the file.")
                            source.use { from ->
                                staging.outputStream().use { to ->
                                    val buffer = ByteArray(32768)
                                    var total = 0
                                    while (true) {
                                        val count = from.read(buffer)
                                        if (count < 0) break
                                        total += count
                                        if (total > 32 * 1024 * 1024) error("The file is too large.")
                                        to.write(buffer, 0, count)
                                    }
                                }
                            }
                        }
                        val result = channel.request("newton-dock-$action", staging?.absolutePath.orEmpty(), timeoutSeconds = 180,
                            cancelRequested = { cancellingFiles })
                        if (result.ok && document != null && staging != null) {
                            document.copy(staging, "Couldn't write the file.") { cancellingFiles }
                            exported = true
                        }
                        result
                    } finally {
                        if (!exported) document?.discard()
                        staging?.delete()
                    }
                }
                if (!reply.ok) alert = "Newton Dock" to reply.message
                else if (action == "applications") alert = "Installed packages" to reply.message.trim().ifEmpty { "No installed packages" }
                else note = "Newton Dock complete."
            } catch (problem: Exception) {
                if (problem is kotlinx.coroutines.CancellationException) throw problem
                alert = "Newton Dock" to (problem.message ?: "Couldn't read or write the file.")
            } finally {
                endLinkJob()
            }
        }
    }

    var nokiaPcBackupBusy by mutableStateOf(false)
        private set

    fun nokiaPcBackup(uri: Uri) {
        val resolver = activity.contentResolver
        fun discardDocument() {
            runCatching {
                NokiaBackupDocument.discardEmpty(resolver.openFileDescriptor(uri, "r")?.use { it.statSize }) {
                    android.provider.DocumentsContract.deleteDocument(resolver, uri)
                }
            }
        }

        val channel = link
        val cancelled = java.util.concurrent.atomic.AtomicBoolean()
        if (channel == null || !device.nokiaGeos || waiting() ||
            !beginLinkJob("Nokia PC Link backup") { cancelled.set(true) }) {
            activity.lifecycleScope.launch(start = kotlinx.coroutines.CoroutineStart.UNDISPATCHED) {
                withContext(kotlinx.coroutines.NonCancellable + Dispatchers.IO) { discardDocument() }
            }
            return
        }
        nokiaPcBackupBusy = true
        note = "Checking the backup file."
        activity.lifecycleScope.launch(start = kotlinx.coroutines.CoroutineStart.UNDISPATCHED) {
            var exported = false
            try {
                val reply = withContext(Dispatchers.IO) {
                    NokiaBackupDocument.preflight {
                        resolver.openFileDescriptor(uri, "rw")?.let { fd ->
                            android.os.ParcelFileDescriptor.AutoCloseOutputStream(fd).use { output ->
                                val size = fd.statSize
                                if (size != 0L) size else {
                                    output.channel.position(0)
                                    output.channel.size()
                                }
                            }
                        }
                    }
                    val start = withContext(Dispatchers.Main) {
                        if (!cancelled.get()) note = "Start a cable backup in Backup/Restore on the Nokia."
                        !cancelled.get()
                    }
                    if (!start) return@withContext ControlLink.Reply(false, "cancelled", "Nokia backup cancelled.")
                    val folder = java.nio.file.Files.createTempDirectory(activity.cacheDir.toPath(), "nokia-backup-").toFile()
                    val file = File(folder, "Nokia.zip")
                    var terminal = false
                    try {
                        var state = channel.request("geos-pccom-backup", file.path, timeoutSeconds = 10)
                        // A timed-out request may still attach the cable after the caller gives up.
                        if (!state.ok && state.code !in setOf("timeout", "closed")) {
                            terminal = true
                            return@withContext state
                        }
                        while (state.ok && state.code == "pending") {
                            kotlinx.coroutines.delay(1000)
                            val command = if (cancelled.get()) "geos-pccom-backup-cancel" else "geos-pccom-backup-state"
                            state = channel.request(command, timeoutSeconds = 10)
                        }
                        terminal = state.code in setOf("complete", "cancelled", "write")
                        if (state.ok && state.code == "complete") {
                            val export = withContext(Dispatchers.Main) {
                                canCancelFiles = false
                                !cancellingFiles
                            }
                            if (!export) return@withContext ControlLink.Reply(false, "cancelled", "Nokia backup cancelled.")
                            // Check and write through the same descriptor, opened without truncation.
                            val fd = resolver.openFileDescriptor(uri, "rw") ?: error("Could not open the backup file.")
                            android.os.ParcelFileDescriptor.AutoCloseOutputStream(fd).use { output ->
                                NokiaBackupDocument.write(fd.statSize, output) { file.inputStream().use { it.copyTo(output) } }
                            }
                            exported = true
                        }
                        state
                    } finally {
                        if (!terminal) withContext(kotlinx.coroutines.NonCancellable) {
                            channel.request("geos-pccom-backup-cancel", timeoutSeconds = 10)
                        }
                        folder.deleteRecursively()
                    }
                }
                if (reply.ok || reply.code == "cancelled") note = reply.message
                else alert = "PC Link" to reply.message
            } catch (problem: Exception) {
                if (problem is kotlinx.coroutines.CancellationException) throw problem
                alert = "PC Link" to (problem.message ?: "Could not write the backup file.")
            } finally {
                if (!exported)
                    withContext(kotlinx.coroutines.NonCancellable + Dispatchers.IO) { discardDocument() }
                endLinkJob()
            }
        }
    }

    var nokiaPcRestoreBusy by mutableStateOf(false)
        private set

    // The 9110 MMC is attached at startup, outside the card library.
    fun readNokiaMmc() {
        val channel = link ?: return
        if (!device.nokiaGeosMmc || waitingForGdb) return
        activity.lifecycleScope.launch {
            val reply = withContext(Dispatchers.IO) { channel.request("sd-state", timeoutSeconds = 5) }
            state = if (reply.ok) SdCard.parseState(reply.message, false) else SdCard.State.UNKNOWN
        }
    }

    fun nokiaPcRestore(uri: Uri) {
        val channel = link ?: return
        val cancelled = java.util.concurrent.atomic.AtomicBoolean()
        if (!nokiaRestoreAvailable(device, state) || waiting() ||
            !beginLinkJob("Nokia PC Link restore") { cancelled.set(true) }) return
        nokiaPcRestoreBusy = true
        activity.lifecycleScope.launch(start = kotlinx.coroutines.CoroutineStart.UNDISPATCHED) {
            try {
                val reply = withContext(Dispatchers.IO) {
                    val file = File.createTempFile("nokia-restore-", ".zip", activity.cacheDir)
                    var requested = false
                    var terminal = false
                    try {
                        val copied = try {
                            activity.contentResolver.openInputStream(uri)?.use {
                                BoundedCardImage.copy(it, file, 17L * 1024 * 1024) { cancelled.get() }
                            } == true
                        } catch (problem: java.io.InterruptedIOException) {
                            if (!cancelled.get()) throw problem
                            return@withContext ControlLink.Reply(false, "cancelled", "Nokia restore cancelled.")
                        }
                        if (!copied) error("Could not read the backup ZIP. Its maximum size is 17 MiB.")
                        if (cancelled.get())
                            return@withContext ControlLink.Reply(false, "cancelled", "Nokia restore cancelled.")
                        requested = true
                        var state = channel.request("geos-pccom-restore", file.path, timeoutSeconds = 10)
                        if (state.ok && state.code == "pending") withContext(Dispatchers.Main) {
                            note = state.message
                        }
                        while (state.ok && state.code == "pending") {
                            kotlinx.coroutines.delay(1000)
                            val command = if (cancelled.get()) "geos-pccom-restore-cancel" else "geos-pccom-restore-state"
                            state = channel.request(command, timeoutSeconds = 10)
                        }
                        terminal = state.code in setOf("complete", "cancelled", "restore", "rollback", "pc-link")
                        state
                    } finally {
                        if (requested && !terminal) withContext(kotlinx.coroutines.NonCancellable) {
                            channel.request("geos-pccom-restore-cancel", timeoutSeconds = 10)
                        }
                        file.delete()
                    }
                }
                if (reply.ok || reply.code == "cancelled") note = reply.message
                else alert = "PC Link" to reply.message
            } catch (problem: Exception) {
                if (problem is kotlinx.coroutines.CancellationException) throw problem
                alert = "PC Link" to (problem.message ?: "Could not read the Nokia backup ZIP.")
            } finally {
                endLinkJob()
            }
        }
    }

    fun nokiaPcLink(uri: Uri? = null) {
        if (!device.nokiaGeos) return
        device(if (uri == null) "Disconnecting" else "Sharing file", "PC Link", false) { l ->
            val reply = try {
                if (uri == null) {
                    l.request("geos-pccom-disconnect")
                } else {
                    val name = displayName(uri)
                    if (name.isNullOrEmpty() || name == "." || name == ".." || name.any { it == '/' || it == '\\' })
                        return@device "Choose a file with a DOS 8.3 filename."
                    val folder = java.nio.file.Files.createTempDirectory(activity.cacheDir.toPath(), "nokia-pc-link-").toFile()
                    try {
                        val file = File(folder, name)
                        val copied = activity.contentResolver.openInputStream(uri)?.use {
                            BoundedCardImage.copy(it, file, 16L * 1024 * 1024)
                        } == true
                        if (!copied) return@device "Could not read the file. The share holds up to 16 MiB."
                        l.request("geos-pccom-share", file.path)
                    } finally {
                        folder.deleteRecursively()
                    }
                }
            } catch (problem: Exception) {
                if (problem is kotlinx.coroutines.CancellationException) throw problem
                return@device problem.message ?: "Could not open the PC Link file."
            }
            if (!reply.ok) return@device reply.message
            activity.runOnUiThread { alert = "PC Link" to reply.message }
            null
        }
    }

    val hasMagicCapLink: Boolean get() = device.cohort == "magic-cap-rom" && link != null
    val hasMagicCapPackageRemoval: Boolean get() = device.id == "sony-magic-link-pic2000"
    var magicCapInstalled by mutableStateOf(emptyList<String>())
        private set
    var magicCapCardApps by mutableStateOf(emptyList<String>())
        private set
    var magicCapStatus by mutableStateOf<String?>(null)
        private set
    // True while the separately supplied Frond Link package is mounted in slot 1.
    var magicCapPackage by mutableStateOf(false)
        private set

    fun magicCapCommand(command: String, argument: String = "", uri: Uri? = null) {
        if (!hasMagicCapLink) return
        val label = when (command) {
            "magiccap-backup" -> "Backing up"
            "magiccap-export-card1", "magiccap-export-card2" -> "Exporting"
            else -> "Working"
        }
        device(label, "Frond Link", false) { l ->
            val document = uri?.takeIf { command == "magiccap-backup" || command.startsWith("magiccap-export-card") }
                ?.let { ExportDocument(activity.contentResolver, it) }
            document.guard {
                try {
                    val reply = if (uri == null) {
                        l.request(command, argument)
                    } else {
                        val temp = java.nio.file.Files.createTempDirectory(activity.cacheDir.toPath(), "magiccap-").toFile()
                        try {
                            val file = File(temp, "card.img")
                            if (command == "magiccap-backup" || command.startsWith("magiccap-export-card")) {
                                val result = l.request(command, file.path)
                                if (result.ok) {
                                    document!!.copy(file, "Couldn't write the chosen file.")
                                }
                                result
                            } else {
                                val copied = activity.contentResolver.openInputStream(uri)?.use {
                                    BoundedCardImage.copy(it, file, 64L * 1024 * 1024)
                                } == true
                                if (!copied) return@guard "Couldn't read the selected card or package."
                                l.request(command, file.path)
                            }
                        } finally {
                            temp.deleteRecursively()
                        }
                    }
                    if (!reply.ok) return@guard reply.message
                    activity.runOnUiThread {
                        if (command == "magiccap-package") {
                            magicCapPackage = reply.code == "present"
                            return@runOnUiThread
                        }
                        if (command == "magiccap-helper") magicCapPackage = true
                        if (command == "magiccap-eject" && argument.startsWith("1")) magicCapPackage = false
                        fun packages() = reply.message.lineSequence().filter { it.isNotEmpty() }.map { ControlLink.decode(it) }.toList()
                        when (command) {
                            "magiccap-apps" -> magicCapInstalled = packages()
                            "magiccap-card-apps" -> magicCapCardApps = packages()
                            "magiccap-install", "magiccap-delete" -> magicCapInstalled = emptyList()
                            "magiccap-stage", "magiccap-backup-card", "magiccap-backup" ->
                                magicCapCardApps = emptyList()
                            "magiccap-helper", "magiccap-eject" -> {
                                magicCapInstalled = emptyList()
                                magicCapCardApps = emptyList()
                            }
                        }
                        magicCapStatus = if (reply.code == "packages") {
                            if (reply.message.isEmpty()) "No packages." else null
                        } else reply.message
                    }
                    null
                } catch (e: java.io.IOException) {
                    e.localizedMessage ?: "Couldn't read or write the selected file."
                }
            }
        }
    }

    private fun linkJobs() = object : PsionFiles.Jobs {
        override fun beginLinkJob(label: String, cancel: () -> Unit) = this@RunningModel.beginLinkJob(label, cancel = cancel)
        override fun relabelLinkJob(label: String) { if (linkCancel != null) busy = label }
        override fun endLinkJob() = this@RunningModel.endLinkJob()
    }

    // A Sony Ericsson phone's Install, Back up and Restore over its PC link.
    val phoneJobs: PhoneJobs? = if (device.rita && link != null) PhoneJobs(activity, link, linkJobs()) else null

    // A question from the phone's installer, from an install or a sync.
    fun phoneQuestion(event: String) { if (busy != null) phoneJobs?.ask(event) }

    // A Psion's C: drive over the serial PLP link: Files…, Install, Back up and Restore.
    val psion: PsionFiles? = if (device.epoc && device.serialPort && link != null) PsionFiles(activity, link, linkJobs()) {} else null

    fun openPsion() {
        val p = psion ?: return
        if (busy != null || waiting() || p.path != null) return
        p.show()
    }

    // Back up… and Restore… for a Palm's RAM databases, in a picked folder.
    val canBackUp: Boolean get() = databases != null && RunningSheets.palmBackups(device)

    class RestoreAsk(val tree: android.net.Uri, val files: Int, val present: List<String>)
    var restoreAsk by mutableStateOf<RestoreAsk?>(null)

    fun backUpDatabases(tree: android.net.Uri, stamp: String) {
        val d = databases ?: return
        if (busy != null || waiting()) return
        busy = "Backing up"
        activity.lifecycleScope.launch {
            val failed = mutableListOf<String>()
            var files = 0
            var folder = ""
            val error = withContext(Dispatchers.IO) {
                try {
                    val all = d.list(wake = true)
                    if (all.isEmpty()) return@withContext "There are no databases to back up."
                    folder = PalmBackup.folderName(name, stamp)
                    val target = DocumentHost.root(activity.contentResolver, tree).folder(folder)
                    val taken = mutableSetOf(PalmBackup.LIST.lowercase())
                    val written = mutableListOf<Pair<PalmDatabases.Info, String>>()
                    for (db in all) {
                        try {
                            val mine = mutableListOf<Pair<PalmDatabases.Info, String>>()
                            d.exported(db.name) { zip ->
                                files += zip.inputStream().use { InternalFiles.unzip(it) { n ->
                                    val unique = PalmBackup.uniqueFile(n, taken)
                                    mine += db to unique
                                    target.file(unique)
                                } }
                            }
                            written += mine
                        } catch (e: Exception) {
                            failed += "${db.name}: ${(e as? PalmDatabases.Failed)?.message ?: "Couldn't write the file."}"
                        }
                    }
                    target.file(PalmBackup.LIST).use { it.write(PalmBackup.list(written).toByteArray()) }
                    null
                } catch (e: Exception) {
                    (e as? PalmDatabases.Failed)?.message ?: "Couldn't write the backup."
                }
            }
            busy = null
            when {
                error != null -> alert = "Couldn't back up" to error
                failed.isNotEmpty() -> alert = "Back up" to "Backed up $files files to $folder.\n\nNot backed up:\n" + failed.joinToString("\n")
                else -> note = "Backed up $files files to $folder"
            }
        }
    }

    // Reads the folder and the machine's list; asks first when some of the databases are on the machine already.
    fun restoreDatabases(tree: android.net.Uri) {
        val d = databases ?: return
        if (busy != null || waiting()) return
        busy = "Reading the backup"
        activity.lifecycleScope.launch {
            var ask: RestoreAsk? = null
            val error = withContext(Dispatchers.IO) {
                try {
                    val found = PalmBackup.read(activity.contentResolver, tree)
                    if (found.isEmpty()) return@withContext "That folder has no PRC or PDB files."
                    val plan = PalmBackup.plan(found.keys.toList(), PalmBackup.namesOf(found), d.list(wake = true))
                    ask = RestoreAsk(tree, found.size, plan.present)
                    null
                } catch (e: Exception) {
                    (e as? PalmDatabases.Failed)?.message ?: "Couldn't read the folder."
                }
            }
            busy = null
            if (error != null) alert = "Couldn't restore" to error
            else ask?.let { if (it.present.isEmpty()) restoreRun(it, false) else restoreAsk = it }
        }
    }

    // `replace` installs over the databases already there; otherwise they are left alone and listed.
    fun restoreRun(ask: RestoreAsk, replace: Boolean) {
        restoreAsk = null
        val d = databases ?: return
        if (busy != null || waiting()) return
        busy = "Restoring"
        activity.lifecycleScope.launch {
            var result: InstallBatch.Result? = null
            var installed = 0
            var needsReset = false
            val error = withContext(Dispatchers.IO) {
                try {
                    val found = PalmBackup.read(activity.contentResolver, ask.tree)
                    val names = found.keys.filter { replace || it !in ask.present }
                    if (device.runs68k && names.isNotEmpty()) {
                        needsReset = d.restore68k(names.map { it to found.getValue(it) })
                        installed = names.size
                    } else {
                        result = InstallBatch.run(names, { it }, { n, total ->
                            if (total > 1) activity.runOnUiThread { busy = "Restoring $n of $total" }
                        }) { n -> d.install(open = { found[n]?.invoke() }); installed++ }
                    }
                    null
                } catch (e: Exception) {
                    (e as? PalmDatabases.Failed)?.message ?: "Couldn't read the folder."
                }
            }
            busy = null
            val failures = result?.failures.orEmpty()
            val left = if (replace) emptyList() else ask.present
            val summary = if (installed == 1) "1 database restored" else "$installed databases restored"
            val reset = if (needsReset) ". Reset the Palm to finish installation." else ""
            if (error != null) alert = "Couldn't restore" to error
            else if (failures.isEmpty() && left.isEmpty()) note = summary + reset
            else alert = "Restore" to buildString {
                append(summary + reset.ifEmpty { "." })
                if (left.isNotEmpty()) append("\n\nLeft alone, already on the machine:\n" + left.joinToString("\n"))
                if (failures.isNotEmpty()) append("\n\nNot restored:\n" + failures.joinToString("\n") { (n, why) -> "$n: $why" })
            }
            loadApps()
        }
    }

    fun openInternal() {
        val d = databases ?: return
        if (busy != null || waiting() || internal != null) return
        internal = InternalFiles(activity, d) { internal = null }.also { it.refresh() }
    }

    // Leaving the file view puts the card back; its changes are already on it.
    override fun leaveFiles() = insertEdited()

    // Closes the file view and puts the card back in the Palm, edited or not. The insert waits for
    // the Palm to notice the card was out, up to a few seconds, so the busy label stays up.
    override fun insertEdited() { job("Inserting", "Couldn't insert the card") { c ->
        c.finishEdit()
        activity.runOnUiThread { path = null }
    } }

}

// Card folders the file view offers a shortcut to when they exist.
private val SHORTCUTS = listOf("/PALM/Launcher", "/DCIM")

// What the running sheet changed (next against old) laid onto the saved settings.
internal fun mergeSettingsChange(cur: MachineSettings, old: MachineSettings, next: MachineSettings, device: Device): MachineSettings {
    var s = cur
    if (next.size != old.size) s = s.copy(size = next.size)
    if (next.smoothing != old.smoothing) s = s.copy(smoothing = next.smoothing)
    if (next.showMips != old.showMips) s = s.copy(showMips = next.showMips)
    if (next.contrast != old.contrast) s = s.copy(contrast = next.contrast, contrastSet = true)
    if (next.speed != old.speed) s = s.copy(speed = next.speed)
    if (next.sound != old.sound && device.sound) s = s.copy(sound = next.sound)
    if (next.showKeyboard != old.showKeyboard) s = s.copy(showKeyboard = next.showKeyboard)
    if (next.screenOnly != old.screenOnly) s = s.copy(screenOnly = next.screenOnly)
    if (next.jogControls != old.jogControls) s = s.copy(jogControls = next.jogControls)
    if (next.jogLandscape != old.jogLandscape) s = s.copy(jogLandscape = next.jogLandscape)
    if (next.barMode != old.barMode) s = s.copy(barMode = next.barMode)
    if (next.touchControls != old.touchControls) s = s.copy(touchControls = next.touchControls)
    if (next.fastAudio != old.fastAudio && device.lowLatencyAudio) s = s.copy(fastAudio = next.fastAudio)
    if (next.rumble != old.rumble) s = s.copy(rumble = next.rumble)
    if (next.psionModel != old.psionModel) s = s.copy(psionModel = next.psionModel)
    if (device.voiceKey && next.recordKey != old.recordKey) s = s.copy(recordKey = next.recordKey)
    if (next.batteryMode != old.batteryMode) s = s.copy(batteryMode = next.batteryMode)
    if (next.batteryLevel != old.batteryLevel) s = s.copy(batteryLevel = next.batteryLevel)
    if (next.batteryCharging != old.batteryCharging) s = s.copy(batteryCharging = next.batteryCharging)
    if (device.headphonesSupported && next.headphonesIn != old.headphonesIn) s = s.copy(headphonesIn = next.headphonesIn)
    return s
}
