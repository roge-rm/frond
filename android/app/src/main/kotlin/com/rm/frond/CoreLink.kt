package com.rm.frond

import android.content.Context
import android.net.wifi.WifiManager
import android.system.Os
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import org.json.JSONObject
import java.io.File

// The running machine's infrared or serial port over a connection, in the emulator's process. The core
// listens on a Unix socket in a private folder (irda-mode or serial-mode unix:PATH); the link engine joins it
// to the chosen connection as the desktop hub does. Set at every start from the machine's settings and when
// changed while it runs. key is the hub's name for the kind (ir-attach, serial-attach, its events).
// A listen choice (InfraredChoice.listen) instead runs the core on a loopback TCP port that `relay` joins
// to peers on the chosen port, as USB HotSync's Wait for a peer does.
open class CoreLink(
    private val key: String, private val title: String, private val socketName: String,
    private val relay: NetRelay? = null,
) {
    data class Status(
        // The machine's setting: off or link:<id>.
        val choice: String = InfraredChoice.OFF,
        // The core's port is on a connection.
        val active: Boolean = false,
        val ir: LinkWire.IrStatus? = null,
        val error: String? = null,
        val title: String = "Infrared",
        val native: String = "",
    ) {
        val text: String get() = when {
            error != null -> "Off. $error"
            choice == InfraredChoice.MODEM -> callText("Modem")
            choice == InfraredChoice.PPP -> if (native.startsWith("ppp ")) "Direct PPP: ${native.substringAfter(' ')}" else "Direct PPP"
            choice == InfraredChoice.SYNC_MANAGER -> "Sync Manager"
            choice == InfraredChoice.LOCAL_TALK -> "LocalTalk over UDP"
            choice == InfraredChoice.KEYBOARD -> when (native.substringAfter(' ', "")) {
                "ready" -> "Keyboard: ready"
                "pulsing" -> "Keyboard: waking the driver"
                "asleep" -> "Keyboard: no driver answered"
                "" -> "Palm Portable Keyboard"
                else -> "Keyboard: low power"
            }
            choice == InfraredChoice.PHONE -> callText("Mobile phone")
            choice == InfraredChoice.PRINTER && error == null && title == "Infrared" -> "Printer"
            choice == InfraredChoice.PLP_PRINTER -> "Printer via PC"
            choice == InfraredChoice.PRINTER && title == "Serial" -> "Printer"
            InfraredChoice.listen(choice) != null -> "$title: Wait for a peer"
            InfraredChoice.direct(choice) != null ->
                if ("connected" in native.split(' ')) "$title: connected" else "$title: waiting"
            !active && InfraredChoice.linkId(choice) != null -> "$title: Unknown connection"
            !active -> "Off"
            ir != null -> LinkWire.channelText(title, ir)
            else -> "$title: connecting"
        }

        private fun callText(label: String): String {
            val call = native.substringBefore(';').split(' ')
            return when (call.getOrNull(1)) {
                "online" -> "$label: online at ${call.getOrNull(2).orEmpty()}"
                "idle", "linked", "dialling" -> "$label: ${call[1]}"
                else -> label
            }
        }
    }

    // The serial port's Printer choice; the infrared port's is the core's own printer through irda-mode.
    private val serialPrinter: String? = InfraredChoice.PRINTER.takeIf { key == "serial" }

    private val state = MutableStateFlow(Status(title = title))
    val status: StateFlow<Status> get() = state

    fun acceptNativeState(value: String) {
        state.update { current ->
            if (value.startsWith("${current.choice} ")) current.copy(native = value) else current
        }
    }

    private val lock = Any()
    private var connection: LinkConnection? = null
    private var paused = false
    private val hub = HubPort(key)
    private var attach: JSONObject? = null
    private var localTalkMulticast: WifiManager.MulticastLock? = null

    fun socketPath(context: Context): String? = linkRunSocket(context, socketName)

    // Sets the core's port and the link for choice. Blocks on the control link, so never on the main
    // thread. Returns an error to show, or null.
    fun apply(context: Context, control: ControlLink, choice: String, machine: String, device: Device,
              attachedSync: Boolean = false, modemSync: Boolean = false): String? {
        synchronized(lock) {
            val port = if (key == "ir") Device.INFRARED else Device.SERIAL
            val command = ConnectionRoute.mode(device, port, choice) ?: return "$title is unavailable."
            val before = state.value
            if (choice == InfraredChoice.LOCAL_TALK && key == "serial") {
                if (Links.needsPermission(context)) return "Allow local network access to use LocalTalk over UDP."
                if (before.choice == choice) return null
                val multicast = try {
                    context.getSystemService(WifiManager::class.java)?.createMulticastLock("frond-localtalk")
                        ?.apply { setReferenceCounted(false); acquire() }
                } catch (e: SecurityException) {
                    return "Couldn't receive LocalTalk multicast traffic."
                }
                val reply = control.request(command, choice, timeoutSeconds = 30)
                if (!reply.ok) {
                    multicast?.release()
                    return reply.message
                }
                relay?.stop()
                detach()
                localTalkMulticast = multicast
                state.value = Status(choice, title = title, native = reply.message)
                return null
            }
            fun modeFailure(error: String): Status {
                if (before.choice == InfraredChoice.LOCAL_TALK) {
                    val serial = control.request("serial-state", timeoutSeconds = 5)
                    if ((serial.ok && serial.message == InfraredChoice.LOCAL_TALK) ||
                        control.request(command, InfraredChoice.LOCAL_TALK, timeoutSeconds = 5).ok) return before
                    stopLocalTalkMulticast()
                }
                if (before.choice == InfraredChoice.PLP_PRINTER || before.choice == serialPrinter) {
                    val serial = control.request("serial-state", timeoutSeconds = 5)
                    if (serial.ok && serial.message.startsWith("${before.choice} ")) return before
                }
                return Status(choice, error = error, title = title)
            }
            val listen = InfraredChoice.listen(choice)
            val wasListening = InfraredChoice.listen(state.value.choice) != null
            // The relay lets go of its port; the mode command below moves the core.
            if (listen == null && relay != null) relay.stop()
            if (key == "serial") {
                val syncMode = modemSyncMode(choice, state.value.choice, modemSync)
                if (syncMode != null) {
                    val reply = control.request("modem-sync", syncMode, timeoutSeconds = 30)
                    if (!reply.ok) return reply.message
                }
            }
            // The modem, the phone and the printer are the core's own: no link, no socket.
            val own = ConnectionRoute.service(port, choice)
            if (listen != null && relay != null) {
                detach()
                val error = relay.set(context, control, listen)
                if (error == null) stopLocalTalkMulticast()
                state.value = if (error == null) Status(choice, title = title) else modeFailure(error)
                return error
            }
            if (own != null) {
                detach()
                val reply = control.request(command, own, timeoutSeconds = 30)
                if (!reply.ok && own == "modem" && modemSync)
                    control.request("modem-sync", "off", timeoutSeconds = 30)
                if (reply.ok) stopLocalTalkMulticast()
                val direct = InfraredChoice.direct(choice) != null
                val error = if (direct) "Couldn't open the infrared port." else reply.message
                state.value = if (reply.ok) Status(choice, title = title, native = reply.message)
                    else modeFailure(error)
                return if (reply.ok) null else error
            }
            val id = InfraredChoice.active(choice, LinkStore.choices(InfraredChoice.folder(context)))
            if (id == null) {
                detach()
                val wasOn = attachedSync || wasListening || state.value.active || InfraredChoice.direct(before.choice) != null ||
                    state.value.choice in
                    listOf(InfraredChoice.MODEM, InfraredChoice.PPP, InfraredChoice.PHONE, InfraredChoice.PRINTER, InfraredChoice.SYNC_MANAGER,
                        InfraredChoice.KEYBOARD, InfraredChoice.PLP_PRINTER, InfraredChoice.LOCAL_TALK)
                state.value = Status(choice, title = title)
                if (wasOn) {
                    val reply = control.request(command, "off", timeoutSeconds = 30)
                    if (!reply.ok) {
                        if (before.choice == InfraredChoice.PLP_PRINTER || before.choice == serialPrinter ||
                            before.choice == InfraredChoice.LOCAL_TALK) state.value = modeFailure(reply.message)
                        return reply.message
                    }
                }
                stopLocalTalkMulticast()
                return null
            }
            val path = socketPath(context)
                ?: return "Couldn't make a folder for the ${title.lowercase()} socket.".also { state.value = modeFailure(it) }
            detach()
            val c = hub.open(context, ::onEvent) ?: return "The port is busy."
            connection = c
            val reply = try {
                control.request(command, "unix:$path", timeoutSeconds = 30)
            } catch (e: Exception) {
                detach()
                throw e
            }
            if (!reply.ok) {
                detach()
                val error = "Couldn't open the link socket."
                state.value = modeFailure(error)
                return error
            }
            stopLocalTalkMulticast()
            state.value = Status(choice, active = true, title = title)
            val op = JSONObject().put("op", "$key-attach").put("machine", machine).put("device", device.label)
                .put("link", id).put("socket", path).put("paused", paused)
            attach = op
            c.setSticky(key, op)
            return null
        }
    }

    private fun onEvent(generation: Long, event: JSONObject) {
        if (event.optString("type") != key) return
        synchronized(lock) {
            if (connection == null || !hub.current(generation)) return
            val ir = LinkWire.IrStatus(
                state = event.optString("state"), peer = event.optString("peer"), machine = event.optString("machine"),
                device = event.optString("device"), busyBy = event.optString("busyBy"), far = event.optString("far", "running"),
                core = event.optBoolean("core"),
            )
            state.value = state.value.copy(ir = ir)
        }
    }

    // The app went to the background: the core pauses and the far side sees the Palm paused.
    fun setPaused(on: Boolean) {
        synchronized(lock) {
            if (paused == on) return
            paused = on
            attach = attach?.put("paused", on)
            connection?.send(JSONObject().put("op", "$key-state").put("state", if (on) "paused" else "running"))
        }
    }

    private fun detach() {
        hub.release()
        attach = null
        connection?.let {
            it.setSticky(key, null)
            it.close()
        }
        connection = null
    }

    private fun stopLocalTalkMulticast() {
        localTalkMulticast?.release()
        localTalkMulticast = null
    }

    // The emulator is ending: the link closes, the core goes with the process.
    fun stop() {
        synchronized(lock) {
            relay?.stop()
            detach()
            stopLocalTalkMulticast()
            state.value = Status(title = title)
        }
    }
}

// The modem-sync argument for a serial change from current to choice, or null for none. modem-sync is the
// 68k core's only (modemSync is false on ARM devices), so ARM cores never get it.
internal fun modemSyncMode(choice: String, current: String, modemSync: Boolean): String? = when {
    !modemSync -> null
    choice == InfraredChoice.MODEM -> "sync"
    current == InfraredChoice.MODEM -> "off"
    else -> null
}

// <no_backup>/link-run/<name>-<pid>.sock, the folder at mode 0700 as the core's unix: endpoint and the
// engine's Bluetooth socket want it.
internal fun linkRunSocket(context: Context, name: String): String? {
    val folder = File(context.noBackupFilesDir, "link-run")
    if (!folder.isDirectory && !folder.mkdirs()) return null
    try { Os.chmod(folder.path, "700".toInt(8)) } catch (e: Exception) { return null }
    return File(folder, "$name-${android.os.Process.myPid()}.sock").path
}

object IrLink : CoreLink("ir", "Infrared", "ir", IrRelay) {
    // False once frond-68k says the running ROM can't take IR HotSync (irda-sync-support), so Infrared
    // beaming doesn't offer Sync Manager.
    @Volatile var syncWorks = true

    // Asks the core; an older core without the command keeps Sync Manager.
    fun checkSync(control: ControlLink): Boolean {
        val reply = control.request("irda-sync-support", timeoutSeconds = 10)
        syncWorks = !(reply.ok && reply.message == "no")
        return syncWorks
    }
}

// Serial is lossless: the engine opens the core's socket only once the channel joins, so the Palm's DSR and DCD
// mean the far port is open, and the far Palm's RTS low stops the link and drops this one's CTS.
object SerialLink : CoreLink("serial", "Serial", "serial", SerialRelay)

// The running machine's Bluetooth: This Frond's radio or a connection, in the emulator's process. The link
// engine listens on a socket in link-run and each connection the core makes there is a controller (bt-attach,
// as the desktop hub); the core is pointed at it with bluetooth-mode once the engine listens. Set at every
// start from the machine's settings and when changed while it runs.
object BluetoothLink {
    data class Status(
        val choice: String = BluetoothChoice.OFF,
        // The core's Bluetooth is on the engine's socket.
        val active: Boolean = false,
        val bt: LinkWire.BtStatus? = null,
        val error: String? = null,
        val phone: String = "",
        val phoneSync: String = "",
    ) {
        val text: String get() = when {
            error != null -> "Off. $error"
            !active && InfraredChoice.linkId(choice) != null -> "Bluetooth: Unknown connection"
            !active -> "Off"
            choice == BluetoothChoice.PHONE && bt?.state != "noradio" -> when {
                phone == "unavailable" -> "Bluetooth: Mobile phone unavailable"
                phone.startsWith("online ") -> "Mobile phone: online at ${phone.substringAfter(' ')}"
                phone == "idle" || phone == "dialling" -> "Mobile phone: $phone"
                else -> "Bluetooth: starting the mobile phone"
            }
            bt != null -> LinkWire.bluetoothText(bt)
            choice == BluetoothChoice.RADIO -> "Bluetooth: This Frond's radio"
            else -> "Bluetooth: connecting"
        }
    }

    private const val LISTEN_MS = 5000L

    private val state = MutableStateFlow(Status())
    val status: StateFlow<Status> get() = state

    private val lock = Any()
    @Volatile private var connection: LinkConnection? = null
    private var attach: JSONObject? = null
    private val hub = HubPort("bt")
    // The path the core's bluetooth-mode points at, or null while it's off.
    private var corePath: String? = null
    // The control thread waits for the listener while holding lock. Callbacks only take eventLock.
    private val eventLock = Any()

    // Sets the core's Bluetooth and the engine's attach for choice. Blocks on the control link and on the
    // engine listening, so never on the main thread. Returns an error to show, or null.
    fun apply(context: Context, control: ControlLink, choice: String, machine: String, device: Device,
              syncMachine: String? = null): String? {
        synchronized(lock) {
            val command = ConnectionRoute.mode(device, Device.BLUETOOTH, choice)
                ?: return "Bluetooth is unavailable."
            val link = BluetoothChoice.active(choice, LinkStore.choices(InfraredChoice.folder(context)))
            if (link == null) {
                detach()
                state.value = Status(choice)
                return coreOff(control)
            }
            val path = linkRunSocket(context, "bt")
                ?: return "Couldn't make a folder for the Bluetooth socket.".also { state.value = Status(choice, error = it) }
            val op = JSONObject().put("op", "bt-attach").put("machine", machine).put("device", device.label)
                .put("link", link).put("socket", path)
            if (choice == BluetoothChoice.PHONE) op.put("phone", true).put("syncMachine", syncMachine.orEmpty())
            if (op.toString() == attach?.toString() && corePath == path) {
                state.value = state.value.copy(choice = choice, error = null)
                return null
            }
            detach()
            val latch = java.util.concurrent.CountDownLatch(1)
            val c = hub.open(context) { generation, event -> onEvent(generation, event, latch) }
                ?: return "The port is busy."
            connection = c
            attach = op
            state.value = Status(choice, active = corePath == path)
            c.setSticky("bt", op)
            // The core connects as soon as it's pointed there, so the engine listens first.
            val ready = try {
                latch.await(LISTEN_MS, java.util.concurrent.TimeUnit.MILLISECONDS)
            } catch (e: InterruptedException) {
                detach()
                throw e
            }
            if (!ready) {
                detach()
                val error = "Couldn't make the Bluetooth socket."
                state.value = Status(choice, error = error)
                coreOff(control)
                return error
            }
            if (corePath != path) {
                val reply = try {
                    control.request(command, path, timeoutSeconds = 30)
                } catch (e: Exception) {
                    detach()
                    throw e
                }
                if (!reply.ok) {
                    detach()
                    val error = "Couldn't open the Bluetooth socket."
                    state.value = Status(choice, error = error)
                    return error
                }
                corePath = path
            }
            state.update { it.copy(choice = choice, active = true, error = null) }
            return null
        }
    }

    private fun coreOff(control: ControlLink): String? {
        if (corePath == null) return null
        corePath = null
        val reply = control.request("bluetooth-mode", "off", timeoutSeconds = 30)
        return if (reply.ok) null else reply.message
    }

    private fun onEvent(generation: Long, event: JSONObject, latch: java.util.concurrent.CountDownLatch) {
        if (event.optString("type") != "bt") return
        val bt = LinkWire.BtStatus(
            state = event.optString("state"), peer = event.optString("peer"), listening = event.optBoolean("listening"),
            controllers = event.optInt("controllers"),
        )
        synchronized(eventLock) {
            if (connection == null || !hub.current(generation)) return
            state.update { it.copy(bt = bt, phone = event.optString("phone"), phoneSync = event.optString("phoneSync")) }
            if (bt.listening) latch.countDown()
        }
    }

    private fun detach() {
        synchronized(eventLock) { hub.release() }
        attach = null
        connection?.let {
            it.setSticky("bt", null)
            it.close()
        }
        connection = null
    }

    // The emulator is ending: the attach and this Frond's radio go, the core goes with the process.
    fun stop() {
        synchronized(lock) {
            detach()
            corePath = null
            state.value = Status()
        }
        BtLink.stop()
    }
}

// Open and release on the control thread. Check the generation on the engine callback thread.
private class HubPort(private val key: String) {
    private var generation = 0L

    fun open(context: Context, receive: (Long, JSONObject) -> Unit): LinkConnection? {
        val claim = ConnectionRoute.claim(key)
        if (claim == 0L) return null
        generation = claim
        return try {
            Links.open(context, preferHost = true) { event -> receive(claim, event) }
        } catch (e: Exception) {
            release()
            throw e
        }
    }

    fun current(token: Long) = ConnectionRoute.current(key, token)

    fun release() {
        if (generation != 0L) ConnectionRoute.release(key, generation)
        generation = 0L
    }
}
