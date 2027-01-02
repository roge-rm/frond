package com.rm.frond

import android.app.AlertDialog
import android.content.Context
import android.content.pm.ApplicationInfo
import android.content.res.Configuration
import android.hardware.camera2.CameraCharacteristics
import android.hardware.input.InputManager
import android.view.InputDevice
import android.view.WindowManager
import android.media.AudioManager
import android.system.Os
import android.view.Gravity
import android.view.Surface
import android.view.SurfaceHolder
import android.view.View
import android.widget.RelativeLayout
import android.widget.TextView
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Build
import android.os.Bundle
import android.os.Process
import android.content.pm.ActivityInfo
import android.util.Log
import android.window.OnBackInvokedDispatcher
import androidx.core.view.ViewCompat
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.setViewTreeLifecycleOwner
import androidx.lifecycle.setViewTreeViewModelStoreOwner
import androidx.savedstate.setViewTreeSavedStateRegistryOwner
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import org.libsdl.app.SDLActivity
import java.io.File

// Runs the native core through SDL in its own process (":emulator"), so every start gets
// fresh native state. libmain.so holds SDL_main. HomeActivity starts it with the extras
// below; back saves the session through the core's control socket and returns home. Going to
// the background pauses the core (patch 0088) and saves the session, so a process kill keeps it.
open class FrondActivity : SDLActivity() {
    private lateinit var link: ControlLink
    private val palmNetRequests = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private var sessionPath: String? = null
    // The running machine's session id, for its controller map.
    private var machineId: String? = null
    @Volatile private var messagingCapable = false
    @Volatile private var leaving = false
    @Volatile private var quitSent = false
    // Set when the final save on leaving succeeded: a linked card then goes back to Cards.
    @Volatile private var finalSaveOk = false
    private lateinit var settings: Settings
    private var machineSettings = MachineSettings()
    private var savingNote: TextView? = null
    // The bar's and keyboard button's visibility as leave() found them, for Keep running after a failed save.
    private var shownBeforeLeave: Pair<Int, Int>? = null
    private var mipsNote: TextView? = null
    private val mipsGeneration = java.util.concurrent.atomic.AtomicInteger(0)
    private var mipsLayout: MipsReadout.Layout? = null
    // The core's loopback gdb port while the debugger is on (Settings), else null, and the socket holding it.
    private var debugPort: Int? = null
    private var debugReservation: java.net.Socket? = null
    // Set once DebugLink is stopped for good, so a late start can't open it again. Under debugLock.
    private var debugStopped = false
    private val debugLock = Any()
    // Set in onDestroy; ends the wait to release the core's gdb port.
    @Volatile private var destroyed = false
    // Why the core wasn't started, for the home screen.
    @Volatile private var startRefused: String? = null
    private var launchCards = emptyList<String>()
    private var keyboardButton: View? = null
    // The running bar over the Palm: its state, view and the owner its ComposeView needs.
    private val bar = com.rm.frond.ui.RunningBarState()
    private var barView: androidx.compose.ui.platform.ComposeView? = null
    private var barOwner: BarOwner? = null
    private var barResults: BarResults? = null
    // The menu's and sheets' model, on the control link.
    private var menuModel: RunningModel? = null
    // The core's USB port state read after the start request, for a running bar made after it came back.
    private var startUsbPort: PrintJob.Port? = null
    private var imeVisible = false
    // The setting is on and a game controller is connected: the on-screen controls are away.
    private var touchHidden = false
    // The bar is open over the Palm only because Back asked for it while touchHidden.
    private var barPeek = false
    private var barShownBeforePeek = true
    @Volatile private var pendingMicrophone = false
    @Volatile private var foreground = false
    @Volatile private var microphoneResume = 0L
    // Over the Palm (the menu in the bar) the request starts at once; behind another screen it waits for the return.
    fun microphoneOnReturn(on: Boolean) {
        if (!on) microphoneResume++
        pendingMicrophone = on
        if (on && foreground) runOnUiThread { startPendingMicrophone() }
    }

    private fun mayArmMicrophone(resume: Long) = running === this && !leaving &&
        HostAudio.mayArm(foreground, checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) ==
            android.content.pm.PackageManager.PERMISSION_GRANTED, microphoneResume, resume)

    private fun startPendingMicrophone() {
        if (leaving || !pendingMicrophone) return
        pendingMicrophone = false
        val resume = microphoneResume
        Thread {
            val epoch = link.request("microphone-epoch", timeoutSeconds = 10)
            if (epoch.ok && mayArmMicrophone(resume))
                link.request("microphone-mode", "on-return:${epoch.message}", timeoutSeconds = 10)
            runOnUiThread { menuModel?.settleMicrophone() }
        }.apply { isDaemon = true }.start()
    }
    // The current feed and phone camera belong to the UI thread.
    private var phoneCamera: PhoneCamera? = null
    private var pendingCameraPermission: CameraFrames.Choice? = null
    private var cameraPermissionGranted: Boolean? = null
    private var cameraFeed: CameraFrames.Feed? = null
    // Counts camera choices and sends their camera-mode requests in order, so a slow one that finishes
    // after a newer one or a pause is dropped before it reaches the core.
    private val cameraModes = CameraFrames.Modes(java.util.concurrent.Executors.newSingleThreadExecutor {
        Thread(it, "FrondCameraMode").apply { isDaemon = true }
    }) { mode, timeout -> link.request("camera-mode", mode, timeoutSeconds = timeout) }

    // Picks the camera's source. The test pattern goes straight to the core; a picture is decoded here
    // and written once; the phone camera writes each frame after permission is granted.
    fun chooseCamera(choice: CameraFrames.Choice, picture: android.net.Uri?) {
        if (leaving || !(menuModel?.cameraAvailable ?: launchDevice().camera)) return
        if ((choice == CameraFrames.Choice.PHONE || choice == CameraFrames.Choice.FRONT) &&
            checkSelfPermission(android.Manifest.permission.CAMERA) != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            if (pendingCameraPermission == null) {
                pendingCameraPermission = choice
                requestPermissions(arrayOf(android.Manifest.permission.CAMERA), REQUEST_CAMERA)
            }
            return
        }
        stopCameraFeed()
        val request = cameraModes.next()
        Thread({
            val pixels = if (choice == CameraFrames.Choice.PICTURE && picture != null) decodePicture(picture) else null
            val unreadable = choice == CameraFrames.Choice.PICTURE && pixels == null
            // A picture that can't be read puts the core back on the pattern too, as an earlier one may be up.
            cameraModes.send(request, if (choice == CameraFrames.Choice.PATTERN || unreadable) "pattern" else "frames", 10) { sent ->
                if (sent != null) runOnUiThread { chosenCamera(request, choice, pixels,
                    if (unreadable) ControlLink.Reply(false, "camera", "pattern Couldn't read the picture") else sent) }
            }
        }, "FrondCamera").apply { isDaemon = true }.start()
    }

    // The core's reply to a camera choice. UI thread.
    private fun chosenCamera(request: Int, choice: CameraFrames.Choice, pixels: Triple<Int, Int, IntArray>?, reply: ControlLink.Reply) {
        if (request != cameraModes.current || leaving) return
        if (!reply.ok) { menuModel?.cameraFailed(reply.message.removePrefix("pattern ").ifEmpty { "Couldn't use the camera" }); return }
        if (choice == CameraFrames.Choice.PATTERN) { menuModel?.cameraChosen(choice); return }
        val id = reply.message.toLongOrNull()
        if (id == null || id <= 0) { cameraOff("Couldn't use the camera"); return }
        val feed = CameraFrames.Feed(id)
        cameraFeed = feed
        if (pixels != null) {
            val (w, h, argb) = pixels
            if (!feed.write(CameraFrames.FORMAT_RGBA, w, h, 0, 0) { CameraFrames.putRgba(argb, it) }) {
                cameraOff("Couldn't use the picture")
                return
            }
        } else {
            val facing = if (choice == CameraFrames.Choice.FRONT)
                CameraCharacteristics.LENS_FACING_FRONT
            else CameraCharacteristics.LENS_FACING_BACK
            val camera = PhoneCamera(this, feed, facing, ::displayDegrees) { why ->
                runOnUiThread { if (request == cameraModes.current) cameraOff(why) }
            }
            phoneCamera = camera
            camera.start()
        }
        if (request == cameraModes.current) menuModel?.cameraChosen(choice)
    }

    // The picture cut down to fit the frame buffer, as ARGB pixels.
    private fun decodePicture(uri: android.net.Uri): Triple<Int, Int, IntArray>? = try {
        val bounds = android.graphics.BitmapFactory.Options().apply { inJustDecodeBounds = true }
        contentResolver.openInputStream(uri)?.use { android.graphics.BitmapFactory.decodeStream(it, null, bounds) }
        val options = android.graphics.BitmapFactory.Options().apply { inSampleSize = CameraFrames.sampleSize(bounds.outWidth, bounds.outHeight) }
        val decoded = contentResolver.openInputStream(uri)?.use { android.graphics.BitmapFactory.decodeStream(it, null, options) }
        decoded?.let { bitmap ->
            val (w, h) = CameraFrames.pictureSize(bitmap.width, bitmap.height)
            val scaled = if (w == bitmap.width && h == bitmap.height) bitmap else android.graphics.Bitmap.createScaledBitmap(bitmap, w, h, true)
            val argb = IntArray(w * h)
            scaled.getPixels(argb, 0, w, 0, 0, w, h)
            Triple(w, h, argb)
        }
    } catch (e: Exception) {
        null
    }

    @Suppress("DEPRECATION")
    private fun displayDegrees() = windowManager.defaultDisplay.rotation * 90

    private fun stopCameraFeed() {
        cameraFeed?.close()
        cameraFeed = null
        phoneCamera?.stop()
        phoneCamera = null
    }

    // The feed stopped by itself: back to the pattern in the core too.
    private fun cameraOff(why: String) {
        stopCameraFeed()
        menuModel?.cameraFailed(why)
        cameraModes.send(cameraModes.next(), "pattern", 10)
    }

    private var keyboard: PalmKeyboard? = null
    @Volatile private var danaState: DanaViewState? = null
    private var danaEnvironment = ""
    private var lastDanaKeyboard = DanaKeyboard.AUTO
    private var inputDevices: InputManager? = null
    private var inputListener: InputManager.InputDeviceListener? = null
    // The Palm infrared keyboard, as the core last said.
    @Volatile private var keyboardAttached = false
    @Volatile private var psionKeyboardLayout: String? = null
    @Volatile private var stopped = false
    val inBackground get() = stopped
    // Serialize periodic, background and final saves.
    private val saveLock = Any()
    private val autosaveHandler = android.os.Handler(android.os.Looper.getMainLooper())
    private var autosaveFailed = false
    private val autosaveTick = Runnable { autosave() }

    private fun scheduleAutosave() {
        autosaveHandler.removeCallbacks(autosaveTick)
        if (!foreground || leaving || destroyed || autosaveFailed || !::settings.isInitialized) return
        val minutes = settings.autosave.minutes
        if (minutes > 0) autosaveHandler.postDelayed(autosaveTick, minutes * 60_000L)
    }

    private fun autosave() {
        val path = sessionPath ?: return
        val model = menuModel
        if (!foreground || leaving || destroyed || model == null || !link.connectedOnce ||
            bar.sheet != null || bar.menuOpen || bar.syncStarting || bar.syncRunning ||
            SdCard.editing != null || !model.beginAutosave()) {
            scheduleAutosave()
            return
        }
        Thread({
            val error = try {
                synchronized(saveLock) {
                    if (!foreground || leaving || destroyed) null else {
                        val reply = link.request("save", path)
                        if (reply.ok) { savedMachine(); null } else reply.message
                    }
                }
            } catch (e: Exception) {
                e.message ?: "Couldn't save the machine."
            }
            runOnUiThread {
                model.finishAutosave()
                if (error != null && !destroyed && !leaving) {
                    autosaveFailed = true
                    android.widget.Toast.makeText(this, "Autosave stopped for this session. $error",
                        android.widget.Toast.LENGTH_LONG).show()
                }
                scheduleAutosave()
            }
        }, "FrondAutosave").start()
    }
    // Sound as last sent to the core; Settings can change it while the Palm runs. UI thread only.
    @Volatile private var sound = true
    // Sends sound and display changes to the core in order.
    private val soundSender = java.util.concurrent.Executors.newSingleThreadExecutor {
        Thread(it, "FrondSound").apply { isDaemon = true }
    }
    // The display settings as last sent to the core, as its display command argument. Set on the UI thread.
    @Volatile private var display = ""
    // Game controller buttons and sticks to the Palm's buttons. UI thread only.
    private var controller = ControllerInput(ControllerMap(emptyMap())) { _, _ -> }
    // The Zodiac's controllers instead, as SDL game controller events. UI thread only.
    private var zodiacPad: ZodiacPad? = null
    private var rumble: Rumble? = null
    // The Zodiac's music to the MIDI device its Music output names, found at start (its MidiManager id).
    private var zodiacMidi: ZodiacMidi? = null
    private var midiOutId: Int? = null
    // The Battery setting sent to the core and kept current; read from the saved machine settings.
    val battery: BatteryControl by lazy {
        BatteryControl(applicationContext, link, launchDevice()) { Sessions.forPath(applicationContext, sessionPath)?.settings ?: machineSettings }
    }
    lateinit var runningDevice: Device
        private set

    // The core library SDLActivity loads, and the control socket's file name in app storage.
    protected open val coreLibrary get() = "main"
    protected open val controlSocket get() = "control.sock"
    // The core doesn't answer the control link until gdb first attaches (ARM). The 68k core does.
    protected open val gdbBlocksLink get() = true

    override fun getLibraries(): Array<String> = arrayOf("c++_shared", "SDL2", "SDL2_image", coreLibrary)

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putString(STATE_CAMERA_PERMISSION, pendingCameraPermission?.name)
        cameraPermissionGranted?.let { outState.putBoolean(STATE_CAMERA_GRANTED, it) }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        // The Device Emulator's folder share reaches its documents through this (ShareDocumentsJni.cpp).
        ShareDocuments.resolver = applicationContext.contentResolver
        val lens = savedInstanceState?.getString(STATE_CAMERA_PERMISSION)
        pendingCameraPermission = CameraFrames.Choice.entries.firstOrNull { it.name == lens }
        if (savedInstanceState?.containsKey(STATE_CAMERA_GRANTED) == true)
            cameraPermissionGranted = savedInstanceState.getBoolean(STATE_CAMERA_GRANTED)
        // The core names a new machine's file on its first save, so an older path may not be the one in use.
        sessionPath = Sessions.resolve(this, intent?.getStringExtra(EXTRA_SESSION))
        Sessions.forPath(this, sessionPath).let {
            machineSettings = it?.settings?.forDevice(launchDevice()) ?: MachineSettings()
            machineId = it?.id
        }
        recordKey = machineSettings.recordKey
        val device = launchDevice()
        runningDevice = device.unresolvedFirmware()
        settings = machineSettings.applyTo(Settings.from(this, intent))
        sound = launchDevice().hostAudio.speaker && settings.sound
        display = machineSettings.displayArgument(
            tg50Controls = device.hostInput.keyboard, jogControls = device.jogControls, gamepadSupported = device.hostInput.gamepad,
            m68k = device.runs68k, colourLcd = device.colourLcd, touchHidden = launchTouchHidden(), lowRes = device.lowRes, density = wholeDensity(resources.displayMetrics.density),
        )
        requestedOrientation = orientationRequest()
        midiOutId = midiOutDevice()
        File(filesDir, START_ERROR).delete()
        shownWindowScale.value = 0f
        link = ControlLink(File(filesDir, controlSocket)) { name, state ->
            if (name == "window-scale") shownWindowScale.value = state.toFloatOrNull() ?: 0f
            if (name == "close") leave()
            if (name == "palm-net-fetch") palmNetRequests.launch {
                PalmNetWeb.fetch(state, cacheDir, link)
            }
            if (name == "palm-net-mail") palmNetRequests.launch {
                val reply = PalmNetMail.fetch(this@FrondActivity, state)
                val path = reply.substringAfter('\n', "")
                try {
                    link.request("palm-net-mail-response", reply, 5)
                } finally {
                    if (path.startsWith(cacheDir.absolutePath + File.separator)) File(path).delete()
                }
            }
            if (name == "sync-match") {
                val match = if (state.isEmpty()) null else runCatching { SyncMatch(org.json.JSONObject(state)) }.getOrNull()
                runOnUiThread { bar.match = match }
            }
            if (name == "sync") runOnUiThread { syncState(state) }
            if (name == "winmo-apps" || name == "winmo-apps-error") runOnUiThread {
                menuModel?.acceptInstalledPrograms(name == "winmo-apps", state)
            }
            if (name == "serial" || name == "usb") runOnUiThread {
                menuModel?.acceptSyncRoute(name, state)
                if (name == "usb") menuModel?.acceptUsbCable(state)
            }
            if (name == "serial") SerialLink.acceptNativeState(state)
            if (name == "infrared") IrLink.acceptNativeState(state)
            if (name == "psion-keyboard") psionKeyboardLayout = state
            if (name == "newton-card") runOnUiThread { menuModel?.acceptNewtonCards(state) }
            if (name == "job-progress") runOnUiThread { menuModel?.phoneJobs?.progress(state) }
            if (name == "job-question") runOnUiThread { menuModel?.phoneQuestion(state) }
            if (name == "rita-flip") runOnUiThread { menuModel?.ritaFlipChanged(state) }
            if ((name == "treo-lid" || name == "fold" || name == "geos-lid") && state in listOf("open", "closed")) onTreoLid(state == "open")
            if (name == "microphone") {
                Log.i(TAG, "microphone: $state")
                // The core turns capture off and on by itself too, around a TG50 sleep.
                runOnUiThread { menuModel?.acceptMicrophone(state) }
            }
            if (name == "slider" && launchDevice().hasSlider && state in listOf("open", "closed"))
                runOnUiThread { acceptSliderState(state == "open") }
            if (name == "dana-view" && launchDevice().isDana()) {
                DanaViewState.parse(state)?.let { acceptDanaState(it) }
            }
            // A save, sleep, reset or load put the camera back to the pattern.
            if (name == "camera") runOnUiThread {
                if (!CameraFrames.stillFeeding(state)) stopCameraFeed()
                menuModel?.cameraFromCore(state)
            }
        }
        chooseAudioDriver()
        // SDL keeps its thread running while paused; the core idles itself in the background and
        // still answers the control socket, so it can save. SDL pauses the audio device.
        Os.setenv("SDL_ANDROID_BLOCK_ON_PAUSE", "0", true)
        Os.setenv("SDL_ANDROID_BLOCK_ON_PAUSE_PAUSEAUDIO", "1", true)
        setCoreTestEnvironment()
        HostDns.start(applicationContext)
        super.onCreate(savedInstanceState)
        UnbufferedInput.request(window.decorView)
        InputTrace.followFrames()
        // After the core's library loads, which ZodiacMidi tells when the device fails.
        midiOutId?.let { zodiacMidi = ZodiacMidi(this, it) }
        fitInsideSystemBars()
        requestFrameRate()
        addSavingNote()
        addMipsNote()
        startDebugger()
        addKeyboard()
        addController()
        if (device.isDana()) {
            readKeyboard()
            link.whenConnected { if (link.connectedOnce) updateDanaEnvironment() }
        }
        SdCard.clean(this)
        // An edited card kept from a kill goes back into the Palm once the core answers, which with the debugger on
        // is after gdb first connects.
        link.whenConnected {
            Thread { SdCard.restorePending(applicationContext, link, sessionPath) }.apply { isDaemon = true }.start()
        }
        // The Dana's USB port gets the machine's choice at every start, then the row shows what the core has.
        // The Dana Wireless's radio goes first, as the machine had it.
        val moduleRequest = UsbPort.moduleRequest(launchDevice(), machineSettings.wifiModule)
        UsbPort.startRequest(launchDevice(), UsbPort.forStart(launchDevice(), machineSettings.usbPort))?.let { (command, argument) ->
            link.whenConnected {
                Thread {
                    moduleRequest?.let { (c, a) -> link.request(c, a, timeoutSeconds = 30).takeIf { !it.ok }?.let { Log.w(TAG, "wifi module: ${it.message}") } }
                    link.request(command, argument, timeoutSeconds = 30).takeIf { !it.ok }?.let { Log.w(TAG, "usb port: ${it.message}") }
                    val state = PrintJob.parsePort(link.request("usb-port-state", timeoutSeconds = 5).message)
                    if (state.valid) runOnUiThread {
                        startUsbPort = state
                        menuModel?.printer?.adopt(state)
                    }
                }.apply { isDaemon = true }.start()
            }
        }
        // A 68k ROM before Palm OS 3.3 has no IR HotSync; the core says which this one is.
        IrLink.syncWorks = true
        if (launchDevice().runs68k && launchDevice().infrared && SyncProtocol.forDevice(launchDevice()) == SyncProtocol.HOT_SYNC &&
            machineSettings.infrared != InfraredChoice.SYNC_MANAGER)
            link.whenConnected { Thread { checkIrSync() }.apply { isDaemon = true }.start() }
        // Infrared, serial and Bluetooth over a connection are set from the machine's settings at every start.
        val infraredPhone = machineSettings.infrared == InfraredChoice.PHONE && (launchDevice().irPhoneUsable || launchDevice().irPcLink)
        val infraredPrinter = machineSettings.infrared == InfraredChoice.PRINTER && launchDevice().infraredPrinter
        val infraredSync = machineSettings.infrared == InfraredChoice.SYNC_MANAGER && launchDevice().infrared &&
            SyncProtocol.forDevice(launchDevice()) == SyncProtocol.HOT_SYNC
        val infraredListen = InfraredChoice.listen(machineSettings.infrared) != null && launchDevice().infrared
        val infraredLink = InfraredChoice.linkId(machineSettings.infrared) != null ||
            InfraredChoice.direct(machineSettings.infrared) != null || infraredPhone || infraredPrinter || infraredSync || infraredListen
        val serialModem = machineSettings.serial == InfraredChoice.MODEM && launchDevice().modem
        val serialPpp = machineSettings.serial == InfraredChoice.PPP && launchDevice().directPpp && launchDevice().serialPort
        val serialSync = machineSettings.serial == InfraredChoice.SYNC_MANAGER &&
            SyncProtocol.serialHotSync(launchDevice())
        val serialWired = InfraredChoice.linkId(machineSettings.serial) != null && launchDevice().serialPort
        val serialKeyboard = machineSettings.serial == InfraredChoice.KEYBOARD && launchDevice().hostInput.serialKeyboard
        val serialListen = InfraredChoice.listen(machineSettings.serial) != null && launchDevice().serialPort
        val serialPrinter = (machineSettings.serial == InfraredChoice.PLP_PRINTER && launchDevice().epoc && launchDevice().serialPort) ||
            (machineSettings.serial == InfraredChoice.PRINTER && launchDevice().serialPrinter)
        if (machineSettings.serial == InfraredChoice.LOCAL_TALK && launchDevice().runs(Device.LOCAL_TALK)) {
            askLocalNetwork {
                if (!leaving) link.whenConnected {
                    Thread({
                        val device = launchDevice()
                        val name = Sessions.forPath(applicationContext, sessionPath)?.name ?: device.label
                        SerialLink.apply(applicationContext, link, InfraredChoice.LOCAL_TALK, name, device)
                            ?.let { Log.w(TAG, "serial: connection failed") }
                    }, "FrondLocalTalk").apply { isDaemon = true }.start()
                }
            }
        }
        val serialLink = serialWired || serialModem || serialPpp || serialSync || serialKeyboard || serialListen || serialPrinter
        val bluetoothLink = machineSettings.bluetooth != BluetoothChoice.OFF && launchDevice().bluetooth
        val cfModem = RunningSheets.cfModemSlot(launchDevice()) >= 0
        if (infraredLink || serialLink || bluetoothLink || cfModem) {
            if ((infraredLink && !infraredPhone && !infraredPrinter && !infraredSync && !infraredListen) || serialWired || InfraredChoice.linkId(machineSettings.bluetooth) != null) askLocalNetwork()
            link.whenConnected {
                Thread({
                    val session = Sessions.forPath(applicationContext, sessionPath)
                    val name = session?.name ?: launchDevice().label
                    if (infraredSync && launchDevice().runs68k && !checkIrSync()) Log.w(TAG, "infrared: IR HotSync needs Palm OS 3.3 or later")
                    else if (infraredLink) IrLink.apply(applicationContext, link, machineSettings.infrared, name, launchDevice())
                        ?.let { Log.w(TAG, "infrared: connection failed") }
                    if (serialLink && (!launchDevice().threeFax || !SiboAccessories.faxFitted(sessionPath?.let { File(it).parentFile })))
                        SerialLink.apply(applicationContext, link, machineSettings.serial, name, launchDevice(),
                        modemSync = session != null && launchDevice().runs68k)
                        ?.let { Log.w(TAG, "serial: connection failed") }
                    if (cfModem && session != null) {
                        val state = link.request("cf-modem", timeoutSeconds = 10)
                        val reply = if (state.ok && state.message == "modem")
                            link.request("modem-sync", "sync", timeoutSeconds = 30) else state
                        if (!reply.ok) runOnUiThread {
                            if (!leaving) android.widget.Toast.makeText(this, reply.message, android.widget.Toast.LENGTH_LONG).show()
                        }
                    }
                    if (serialKeyboard) runOnUiThread { if (!leaving) readKeyboard() }
                    if (bluetoothLink && (!launchDevice().clieHhe ||
                            link.readBluetoothState()?.message != "unavailable")) BluetoothLink.apply(applicationContext, link, machineSettings.bluetooth, name, launchDevice(), session?.id)
                        ?.let { Log.w(TAG, "bluetooth: connection failed") }
                }, "FrondLinks").apply { isDaemon = true }.start()
            }
        }
        battery.start()
        running = this
        resolveRunningDevice()
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) logSpeed()
        applyMips()
        if (Build.VERSION.SDK_INT >= 33) {
            onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT) { back() }
        }
    }

    // The core's command line. With a saved session file the core loads it; otherwise it starts
    // the device from the NOR and NAND extras (files/firmware/palm-tx/ when they're missing).
    override fun getArguments(): Array<String> {
        val extras = intent?.extras
        val arguments = mutableListOf<String>()
        val session = sessionPath
        val device = launchDevice()
        if (device.nokiaGeos && machineSettings.nokiaTestPhone) arguments += listOf("--nokia-phone-peer", "test")
        val machineFolder = session?.let { File(it).parentFile }
        // Any session file in the machine's folder loads, so a fresh start can't save over it.
        val saved = session?.let { path ->
            File(path).takeIf { it.isFile || it.isDirectory } ?: Sessions.forPath(this, path)?.file?.takeIf { it.isFile }
        }
        val mde = machineSettings.deviceEmulatorSettings
        val deviceEmulatorFolder = if (device.deviceEmulator) Firmware.folder(this, device) else null
        val mdeRom = deviceEmulatorFolder?.let { DeviceEmulator.imageFile(it, mde.image) }
        val mdeImage = if (device.deviceEmulator) {
            DeviceEmulator.lookup(mde.image, deviceEmulatorFolder)
                ?: if (saved != null) Sessions.deviceEmulatorImage(saved, deviceEmulatorFolder)
                else extras?.getString(EXTRA_NOR)?.let { DeviceEmulator.identify(File(it)) }
                    ?: DeviceEmulator.installed(deviceEmulatorFolder!!).firstOrNull()
        } else null
        if (device.springboard && machineFolder != null) arguments += listOf("--work-folder", machineFolder.path)
        val treoPair = if (device.treo650 && saved == null) TreoFirmware.pair(this) else null
        if (saved != null) {
            arguments += saved.path
            arguments += launchCards
            // A Treo session records the flag itself; the selected firmware variant may not be the session's.
            if (!device.treo650 && !device.splitFirmware && Firmware.storedAnyFirmware(this, device)) arguments += "--any-firmware"
        } else if (device.zaurus && machineFolder != null) {
            arguments += device.coreFlags
            arguments += File(machineFolder, ZaurusImages.NAND).path
            arguments += listOf("--work-folder", machineFolder.path)
            val prom = File(machineFolder, ZaurusImages.PROM)
            if (prom.isFile) arguments += listOf("--spitz-prom", prom.path)
        } else {
            val nor = mdeRom?.path ?: extras?.getString(EXTRA_NOR) ?: treoPair?.first?.path ?: Firmware.primaryFirmware(this, device).path
            val nand = extras?.getString(EXTRA_NAND) ?: treoPair?.second?.path ?: Firmware.nand(this, device).path
            arguments += device.coreFlags
            if (device.splitFirmware) {
                val target = Firmware.folder(this, device)
                val held = try { RitaFirmware.tryLock(target) } catch (_: java.io.IOException) { null }
                if (held == null) {
                    startRefused = RitaFirmware.IN_USE
                    return device.coreFlags.toTypedArray()
                }
                val set = RitaFirmware.active(target, device.cohort)?.takeIf { it.complete }
                if (set == null) {
                    held.close()
                    startRefused = "Import the ${device.label} firmware first."
                    return device.coreFlags.toTypedArray()
                }
                // The core has read all three files by the time it connects.
                link.whenConnected { held.close() }
                arguments += set.arguments
            } else arguments += nor
            if (device.sibo && machineSettings.siboRamKib != 0 && machineSettings.siboRamKib in device.siboRamSizes) arguments += listOf("--ram-kib", machineSettings.siboRamKib.toString())
            if (device.psionSeries5) arguments += listOf("--ram-size", machineSettings.series5RamMib.toString())
            arguments += machineSettings.strongArmArguments(device)
            if (device.osaris) arguments += listOf("--ram-size", machineSettings.osarisRamMib.toString())
            if (device.geofox) arguments += listOf("--ram-size", machineSettings.geofoxRamMib.toString())
            if (!device.splitFirmware && !device.singleNand && !device.ipaq210 && !device.clieSplit && !device.palmUpdater && File(nand).isFile) arguments += listOf("--nand", nand)
            if (device.psionBootFiles && machineFolder != null) arguments += PsionProImages.arguments(machineFolder, device.netBook)
            if (device.nokiaGeosMmc && machineFolder != null) {
                val card = File(machineFolder, NokiaGeosMmc.IMAGE)
                if (card.isFile) arguments += listOf("--sd", card.path)
            }
            // The stored firmware, which Home passes as EXTRA_NOR too, takes the machine's any-firmware mark.
            if (!device.splitFirmware && File(nor).absoluteFile == Firmware.primaryFirmware(this, device).absoluteFile && Firmware.storedAnyFirmware(this, device))
                arguments += "--any-firmware"
            // A new machine runs in its own folder, where cards above 128 MB live until the first save.
            if (!device.runs68k) session?.let { File(it).parentFile }?.takeIf { (it.isDirectory || it.mkdirs()) && it.canonicalFile != Sessions.folder(this).canonicalFile }?.let {
                arguments += listOf("--work-folder", it.path)
            }
            // frond-68k links its cards by path from the machine's folder, which Add device's cards go into.
            if (device.linkedCards) session?.let { File(it).parentFile }?.takeIf { it.canonicalFile != Sessions.folder(this).canonicalFile }?.mkdirs()
        }
        if (device.deviceEmulator) {
            val share = ShareGrants.available(this, mde.folder)
            if (!share) runOnUiThread {
                AlertDialog.Builder(this).setTitle("Folder share").setMessage(ShareGrants.LAUNCH_WARNING)
                    .setPositiveButton("OK", null).show()
            }
            arguments += mde.arguments(saved == null, mdeImage?.cellular == true, share, mdeImage?.custom ?: DeviceEmulator.isOther(mde.image)).filterNot { it == "--any-firmware" && it in arguments }
        }
        if (device.workabout) {
            val connector = machineSettings.workaboutSerialFor(device)
            if (connector.isNotEmpty()) arguments += listOf("--workabout-serial", connector)
            if (machineSettings.workaboutNicd) arguments += "--workabout-nicd"
        }
        if (device.rx5915) arguments += listOf("--rom-language", machineSettings.romLanguage.ifEmpty { "original" })
        if (device.siena && machineSettings.sienaLanguage.isNotEmpty())
            arguments += listOf("--siena-language", machineSettings.sienaLanguage)
        if (device.zaurusHasInternalCf && machineFolder != null) {
            arguments += listOf("--microdrive", File(machineFolder, ZaurusImages.CF).path, "--microdrive-writable")
        }
        if (device.coreDefaultsFast && machineSettings.engine == Engine.EXACT) arguments += listOf("--engine", "exact")
        val slider = MachineControl.request(device, MachineControl.Action.Slider, machineSettings.showKeyboard)
        if (slider != null) arguments += listOf(slider.name, slider.argument)
        arguments += machineSettings.wifiSecurity.arguments(device)
        arguments += machineSettings.arguments(
            soundSupported = device.sound, tg50Controls = device.hostInput.keyboard && !device.hasSlider, jogControls = device.jogControls,
            gamepadSupported = device.hostInput.gamepad, m68k = device.runs68k, colourLcd = device.colourLcd,
            touchHidden = launchTouchHidden(), headphonesSupported = device.headphonesSupported, lowRes = device.lowRes, density = wholeDensity(resources.displayMetrics.density),
        )
        if (launchDevice().isDana()) {
            arguments += listOf("--dana-view", machineSettings.danaView.argument() + " " + currentDanaEnvironment())
        }
        Sessions.forPath(this, session)?.takeIf { it.device?.let { device -> SyncProtocol.forDevice(device) } != null }?.let {
            arguments += listOf("--sync-folder", SyncNative.root(this).path, "--sync-machine", it.id)
        }
        // A new machine on the "Other" Treo firmware has no messaging, even with a stock IPL.
        messagingCapable = device.nokiaGeos || device.treo650 && (saved != null || treoPair == null || TreoFirmware.current(this) != TreoFirmware.other) &&
            (if (saved != null) Sessions.treoVariant(saved)
            else TreoFirmware.variant(extras?.getString(EXTRA_NOR)?.let(::File) ?: treoPair!!.first)) == TreoFirmware.gsm ||
            device.deviceEmulator && mde.radioEnabled(mdeImage?.cellular == true) || device.symbianMessaging
        if (messagingCapable) machineId?.let {
            arguments += listOf("--messaging-folder", MessagingCentre.root(this).path, "--messaging-machine", it)
        }
        val spec = battery.launchSpec()
        val power = MachineControl.request(device, MachineControl.Action.BatteryLaunch, value = spec)
        if (power != null) arguments += listOf(power.name, power.argument)
        else if (spec.isNotEmpty()) Log.w(TAG, "Skipping invalid battery launch setting")
        arguments += machineSettings.psionModelArguments(launchDevice())
        if (device.geofox && machineSettings.geofoxKeyboard.isNotEmpty())
            arguments += listOf("--geofox-keyboard", machineSettings.geofoxKeyboard)
        if (launchDevice().zodiac) {
            arguments += machineSettings.musicArguments(File(machineSettings.soundFont).isFile, midiOutId)
            arguments += machineSettings.directStickArguments()
        }
        if (launchDevice().aximX51v) arguments += machineSettings.hostGpu3dArguments()
        if (launchDevice().webPages) arguments += machineSettings.webPagesArguments(machineFolder())
        arguments += listOf("--window-background", BACKGROUND_HEX)
        settings.clipboardArgument(device)?.let { arguments += it }
        // The core turns the Zodiac's view with its OS only when the app turns with it too.
        if (launchDevice().zodiac && !followsProgram()) arguments += listOf("--view-turn", "window")
        arguments += machineSettings.audioArguments(launchDevice().lowLatencyAudio, audioPeriod()) { fastAudioQualified() }
        debugPort?.let { arguments += listOf("--gdb", it.toString()) }
        arguments += listOf("--desktop-socket", link.path.path)
        return arguments.toTypedArray()
    }

    internal fun messagingSession(): String? = machineId?.takeIf { messagingCapable }

    internal fun showMessages() { messagingSession()?.let { MessagingCentre.launch(this, it) } }

    private fun launchDevice() = Device.byId(intent?.getStringExtra(EXTRA_DEVICE)) ?: Device.TX

    private fun midiOutDevice(): Int? =
        if (launchDevice().zodiac && machineSettings.musicOutput == MusicOutput.MIDI)
            ZodiacMidiChoice.deviceId(ZodiacMidiChoice.devices(this), machineSettings.midiDevice)
        else null

    // The machine's folder in the sessions folder, or null for a session elsewhere.
    private fun machineFolder(): File? = Sessions.forPath(this, sessionPath)?.folder

    // SDL asks for the main function first, on its thread. A machine in the sessions folder only
    // starts once this process holds its .run.lock (10 s wait), so the home screen leaves its slot
    // alone. Without it no core runs: SDL finds no such function, returns and ends the activity,
    // and the home screen shows startRefused.
    override fun getMainFunction(): String {
        val folder = machineFolder()
        if (folder == null) {
            launchCards = cardArguments(null)
            return super.getMainFunction()
        }
        val deadline = System.currentTimeMillis() + 10_000
        while (runLock == null) {
            runLock = Cards.tryRunLock(folder)
            if (runLock != null || System.currentTimeMillis() > deadline) break
            Thread.sleep(100)
        }
        if (runLock == null) {
            Log.w(TAG, "couldn't take ${folder.name}/${Cards.RUN_LOCK}, not starting")
            startRefused = "Couldn't start ${Sessions.forPath(this, sessionPath)?.name ?: folder.name}: Frond is still using it. Try again in a moment."
        } else {
            CameraFrames.removeLegacyFile(folder)
            launchCards = cardArguments(folder)
        }
        return if (startRefused == null) super.getMainFunction() else "frond_not_started"
    }

    // Takes a linked card if it is free and gives the core the card flags slot.json asks for, under
    // the run lock for machines in the sessions folder. frond-68k takes only --card-swap and its cards by path once
    // it runs (RunningModel); first the cards an older Frond kept in dana-cards/ move into the
    // machine and Cards. 68k devices with no card slot get nothing. Runs on SDL's thread.
    private fun cardArguments(folder: File?): List<String> {
        val device = launchDevice()
        if (folder == null) return if (device.runs68k && device.linkedCards)
            sessionPath?.let { Sessions.folder(this).let { sessions -> Cards.outsideArguments(File(it), sessions, Cards.oldCardsFor(sessions)) } }.orEmpty() else emptyList()
        if (device.runs68k && !device.linkedCards) return emptyList()
        return try {
            if (device.runs68k) {
                val sessions = Sessions.folder(this)
                Cards.moveLinkedIn(sessions, folder, Cards.oldCardsFor(sessions))
            }
            val start = Cards.takeAtStart(Sessions.folder(this), folder, device.runs68k)
            startRefused = start.error
            start.heldBy?.let { Log.i(TAG, "linked card is in $it") }
            start.heldBy2?.let { Log.i(TAG, "linked card 2 is in $it") }
            if (device.separateCompactFlash && ZaurusCfSlot.read(folder) != null && "--card-swap" !in start.arguments)
                start.arguments + "--card-swap"
            else start.arguments
        } catch (e: Exception) {
            Log.e(TAG, "card start: ${e.message}")
            startRefused = "Couldn't prepare this machine's cards."
            emptyList()
        }
    }

    // After a save of the machine that succeeded: the slot is what the .frond says again.
    fun savedMachine() {
        if (runLock == null) return
        // Not while the file view has the card out: the slot must load swapped until it's back.
        machineFolder()?.let {
            Cards.clearSwap(it, if (it.canonicalFile == SdCard.editing?.canonicalFile) SdCard.editingSlot else null)
            if (sessionFile(it) != null) {
                val device = launchDevice()
                if (device.psionBootFiles) PsionProImages.discard(it)
                if (device.nokiaGeosMmc) File(it, NokiaGeosMmc.IMAGE).delete()
            }
        }
    }

    // The core refuses to start with --fast-audio unless the NOR it runs is the qualified one for its
    // device. Runs on SDL's thread.
    private fun fastAudioQualified(): Boolean {
        val device = launchDevice()
        val nor = File(intent?.getStringExtra(EXTRA_NOR) ?: Firmware.primaryFirmware(this, device).path)
        return Firmware.fastAudioQualified(device, sessionPath?.let { File(it) }, nor)
    }

    // Draws edge to edge in the colour around the device and keeps SDL's surface inside the system
    // bars and cutout, where the core centres the device.
    private fun fitInsideSystemBars() {
        val layout = SDLActivity.getContentView() ?: return
        WindowCompat.setDecorFitsSystemWindows(window, false)
        window.setBackgroundDrawable(ColorDrawable(BACKGROUND))
        layout.setBackgroundColor(BACKGROUND)
        @Suppress("DEPRECATION")
        if (Build.VERSION.SDK_INT < 35) {
            window.statusBarColor = Color.TRANSPARENT
            window.navigationBarColor = Color.TRANSPARENT
        }
        if (Build.VERSION.SDK_INT >= 29) window.isNavigationBarContrastEnforced = false
        // With the bars hidden the window reaches into the cutout; the cutout inset below keeps the device clear of it.
        if (settings.immersive && Build.VERSION.SDK_INT >= 28) {
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode = if (Build.VERSION.SDK_INT >= 30) WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                    else WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
        }
        applyImmersive()
        WindowInsetsControllerCompat(window, window.decorView).apply {
            isAppearanceLightStatusBars = false
            isAppearanceLightNavigationBars = false
        }
        // The room for the bar is known once the layout has its new size.
        layout.addOnLayoutChangeListener { _, l, t, r, b, oldL, oldT, oldR, oldB -> if (b - t != oldB - oldT || r - l != oldR - oldL) updateSurfaceMargin() }
        ViewCompat.setOnApplyWindowInsetsListener(layout) { view, insets ->
            // The soft keyboard shrinks the surface too, and the core fits the device above it.
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout() or WindowInsetsCompat.Type.ime())
            view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            imeVisible = insets.isVisible(WindowInsetsCompat.Type.ime())
            updateSurfaceMargin()
            // The bars come back when the keyboard closes or the screen turns (below Android 11 too).
            if (!imeVisible && insets.isVisible(WindowInsetsCompat.Type.systemBars())) view.post { applyImmersive() }
            insets
        }
    }

    // Hides the status and navigation bars; a swipe from the edge shows them for a moment over the device
    // without resizing it, as hidden bars give no inset.
    private fun applyImmersive() {
        if (!settings.immersive) return
        WindowInsetsControllerCompat(window, window.decorView).apply {
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsetsCompat.Type.systemBars())
        }
    }

    // Whether a game controller is connected.
    private fun controllerConnected(): Boolean {
        val manager = inputDevices ?: getSystemService(InputManager::class.java) ?: return false
        return manager.inputDeviceIds.any { id ->
            manager.getInputDevice(id)?.let {
                RunningBar.isGameController(it.sources, it.isVirtual, it.keyboardType, Build.VERSION.SDK_INT < 29 || it.isExternal)
            } == true
        }
    }

    // The touch controls start hidden when a controller is already connected, so the art doesn't flash.
    private fun launchTouchHidden() = RunningBar.touchHidden(touchMode(), controllerConnected())

    // The machine's own Touch controls, else the app's.
    private fun touchMode() = machineSettings.touchControls ?: settings.touchControls

    // The menu's Touch controls: shows or hides them for this machine from now on, once that is saved. A machine
    // not saved yet changes the app's setting instead.
    private fun toggleTouchControls() {
        val mode = if (touchHidden) TouchControls.SHOW else TouchControls.HIDE
        val id = machineId ?: Sessions.forPath(this, sessionPath)?.id
        if (id == null) {
            settings = settings.copy(touchControls = mode)
            Settings.save(this, Settings.load(this).copy(touchControls = mode))
            machineSettings = machineSettings.copy(touchControls = null)
            applyTouchOverlay()
            return
        }
        Thread({
            val saved = try {
                Sessions.updateSettings(applicationContext, id) { it.copy(touchControls = mode) }
                true
            } catch (e: Exception) {
                Log.w(TAG, "touch controls setting: ${e.message}")
                false
            }
            runOnUiThread {
                if (leaving) return@runOnUiThread
                if (!saved) {
                    android.widget.Toast.makeText(this, "Couldn't save the setting", android.widget.Toast.LENGTH_SHORT).show()
                    return@runOnUiThread
                }
                machineSettings = machineSettings.copy(touchControls = mode)
                applyTouchOverlay()
            }
        }, "FrondTouchSetting").apply { isDaemon = true }.start()
    }

    // Once per install: how to reach the bar with the touch controls hidden.
    private fun backHint() {
        val p = getSharedPreferences(HINTS, MODE_PRIVATE)
        if (p.getBoolean(BACK_HINT, false)) return
        p.edit().putBoolean(BACK_HINT, true).apply()
        android.widget.Toast.makeText(this, "Press Back to show the bar", android.widget.Toast.LENGTH_LONG).show()
    }

    // Hides or brings back the bar, the keyboard button and the core's jog panels as controllers come and go.
    private fun applyTouchOverlay() {
        val hidden = RunningBar.touchHidden(touchMode(), controllerConnected())
        if (hidden == touchHidden) return
        if (barPeek) peekBar(false)
        touchHidden = hidden
        bar.touchHidden = hidden
        if (hidden) backHint()
        if (!leaving) barView?.visibility = if (hidden && menuModel?.pcLink == null) View.GONE else View.VISIBLE
        syncCorner()
        updateSurfaceMargin()
        applyDisplay()
    }

    // Moves the Palm's surface down for a bar that takes its own space, and for the corner keyboard button
    // while the soft keyboard is up.
    private fun updateSurfaceMargin() {
        val density = resources.displayMetrics.density
        val portrait = resources.configuration.orientation == android.content.res.Configuration.ORIENTATION_PORTRAIT
        bar.portrait = portrait
        val barPx = (RunningBar.heightDp(portrait) * density).toInt()
        val parent = SDLActivity.getContentView()
        val available = if (parent == null) 0 else parent.height - parent.paddingTop - parent.paddingBottom
        val imeButtons = if (imeVisible && keyboardButton?.visibility == View.VISIBLE) (48 * density).toInt() else 0
        val margin = RunningBar.surfaceTopMargin(bar.mode, bar.shown, barPx, available, (RunningBar.MIN_PALM_DP * density).toInt(), imeButtons, touchHidden)
        (SDLActivity.mSurface?.layoutParams as? android.view.ViewGroup.MarginLayoutParams)?.let {
            if (it.topMargin != margin) {
                it.topMargin = margin
                SDLActivity.mSurface?.layoutParams = it
            }
        }
    }

    // The core draws at most 60 frames a second. Saying so lets a 90 or 120 Hz display drop to
    // 60 Hz, so frames show evenly instead of 11 and 22 ms apart.
    private fun requestFrameRate() {
        if (Build.VERSION.SDK_INT < 30) return
        val holder = SDLActivity.mSurface?.holder ?: return
        fun request(surface: Surface) {
            if (surface.isValid) surface.setFrameRate(60f, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
        }
        holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) = request(holder.surface)
            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}
            override fun surfaceDestroyed(holder: SurfaceHolder) {}
        })
        request(holder.surface)
    }

    // SDL asks for an orientation from the window's shape; the setting decides instead.
    override fun setOrientationBis(w: Int, h: Int, resizable: Boolean, hint: String?) {
        requestedOrientation = orientationRequest()
    }

    // Only SDLSurface reads this: it holds back the core's start while the window's shape doesn't
    // match a fixed request. Android 16 and later ignore fixed requests on large screens (sw600dp and
    // up, target SDK 36+), so that shape never comes and the core never starts. The core takes any shape.
    override fun getRequestedOrientation(): Int = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED

    // Follow the program uses the orientation the core gives for the machine.
    private fun orientationRequest() =
        if (followsProgram()) Orientation.programRequest(guestOrientation)
            ?: if (launchDevice().netPad && machineSettings.netPadOrientation == "portrait") ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
            else ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        else settings.orientation.request

    private fun followsProgram() = settings.orientation == Orientation.PROGRAM &&
        launchDevice().turnsScreen

    // The guest OS's orientation, as SysGetOrientation numbers it; 0 until the core says. UI thread.
    private var guestOrientation = 0

    // From the core (android_main.cpp, by name) when the guest screen turns.
    fun onGuestOrientation(orientation: Int) = runOnUiThread {
        Log.i(TAG, "guest orientation $orientation")
        guestOrientation = orientation
        if (followsProgram()) requestedOrientation = orientationRequest()
    }

    // The guest's LED or vibrate motor changed. ledColour has bits 1 green and 2 red;
    // the core draws the LED in the button bar, so it is only kept here. lamp is a second lamp output, not shown.
    // The core's latest vibrate state, kept so rumble that is still on comes back when the app does.
    private var guestVibrate = false
    private fun updateMotor() {
        rumble?.let { it.set(HostNotifications.active(guestVibrate, it.enabled, foreground && !leaving)) }
    }
    var guestLedColour = 0
        private set
    @Suppress("UNUSED_PARAMETER")
    fun onGuestAttention(ledColour: Int, vibrate: Boolean, lamp: Boolean) = runOnUiThread {
        guestLedColour = ledColour
        guestVibrate = vibrate
        updateMotor()
    }

    // The core's guest thread: a Treo lid or a folding machine moved, from the drawn lid or a command.
    fun onTreoLid(open: Boolean) = runOnUiThread { menuModel?.treoLidChanged(open) }

    // The core's MIDI out thread: one MIDI message for the Zodiac's music, due at timestampNs (System.nanoTime).
    fun onZodiacMidi(bytes: ByteArray, timestampNs: Long) {
        zodiacMidi?.send(bytes, timestampNs)
    }

    @Deprecated("Back before Android 13")
    override fun onBackPressed() = back()

    override fun dispatchKeyEvent(event: android.view.KeyEvent): Boolean {
        InputTrace.key(event)
        if (event.keyCode == android.view.KeyEvent.KEYCODE_BACK) {
            if (event.action == android.view.KeyEvent.ACTION_UP) back()
            return true
        }
        // While the Controls sheet waits for a key, the next controller key is assigned and not sent to the Palm.
        if (event.action == android.view.KeyEvent.ACTION_UP && assignedKey != 0 && event.keyCode == assignedKey) {
            assignedKey = 0
            return true
        }
        val editor = bar.controls
        if (editor != null && editor.capturing != null && ControllerMap.fromController(event)) {
            if (event.action == android.view.KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                editor.assign(event.keyCode)
                assignedKey = event.keyCode
            }
            return true
        }
        // The phone key chosen for Record is held down for as long as it is, and is used up here.
        if (recordKey.matches(event.keyCode) && !leaving) {
            if (event.action == android.view.KeyEvent.ACTION_DOWN && event.repeatCount == 0) holdRecord(true)
            else if (event.action == android.view.KeyEvent.ACTION_UP) holdRecord(false)
            return true
        }
        // Type characters from phone keys that have no position on the Psion keyboard.
        if (launchDevice().epoc && !launchDevice().netPad && !leaving && !ControllerMap.fromController(event)) {
            val psionLayout = RevoKeys.layout(launchDevice(), machineSettings.psionModel, psionKeyboardLayout ?: machineSettings.geofoxKeyboard.takeIf { launchDevice().geofox })
            RevoKeys.hardwareKey(event.keyCode, event.metaState, event.unicodeChar, psionLayout)?.let { key ->
                if (event.action == android.view.KeyEvent.ACTION_DOWN) PalmKeyboard.press(key, RevoKeys.heldModifiers(event.metaState))
                return true
            }
        }
        // Controller keys go to the Palm here and never reach SDL, so they don't also arrive as
        // keyboard keys. Unused ones are swallowed too, or Android turns B into Back.
        if (ControllerMap.fromController(event)) {
            val pad = zodiacPad
            when (event.action) {
                android.view.KeyEvent.ACTION_DOWN -> if (event.repeatCount == 0 && !leaving) {
                    rumble?.controller = event.deviceId
                    if (pad != null) pad.key(event.deviceId, event.keyCode, true) else controller.key(event.deviceId, event.keyCode, true)
                }
                android.view.KeyEvent.ACTION_UP ->
                    if (pad != null) pad.key(event.deviceId, event.keyCode, false) else controller.key(event.deviceId, event.keyCode, false)
            }
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    private var assignedKey = 0
    private val rightStick = RightStickAxes()
    private val captureSticks = StickKeys()
    private val captureRight = RightStickAxes()
    private val captureHat = HatKeys()
    private external fun cancelSliderTouch()

    override fun createSDLSurface(context: android.content.Context): org.libsdl.app.SDLSurface =
        if (launchDevice().hasSlider) object : org.libsdl.app.SDLSurface(context) {
            override fun onTouch(view: android.view.View, event: android.view.MotionEvent): Boolean {
                if (event.actionMasked == android.view.MotionEvent.ACTION_CANCEL) cancelSliderTouch()
                return super.onTouch(view, event)
            }
        } else super.createSDLSurface(context)

    override fun dispatchTouchEvent(event: android.view.MotionEvent): Boolean {
        InputTrace.motion("touch", event)
        UnbufferedInput.touch(window.decorView, event)
        return super.dispatchTouchEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: android.view.MotionEvent): Boolean {
        if (event.isFromSource(android.view.InputDevice.SOURCE_JOYSTICK)) InputTrace.motion("joystick", event)
        val editor = bar.controls
        if (editor != null && event.isFromSource(android.view.InputDevice.SOURCE_JOYSTICK) && event.action == android.view.MotionEvent.ACTION_MOVE) {
            // A stick pushed past half travel is assigned; the Palm gets nothing while a button waits.
            val capture = editor.capturing != null
            val assign = { key: Int, down: Boolean -> if (down && capture) editor.assign(key) }
            captureSticks.update(event.deviceId, ControllerMap.STICK_LEFT,
                event.getAxisValue(android.view.MotionEvent.AXIS_X), event.getAxisValue(android.view.MotionEvent.AXIS_Y), assign)
            captureSticks.update(event.deviceId, ControllerMap.STICK_RIGHT,
                captureRight.value(event.deviceId, 0, event.getAxisValue(android.view.MotionEvent.AXIS_Z), RightStickAxes.centred(event, android.view.MotionEvent.AXIS_Z)),
                captureRight.value(event.deviceId, 1, event.getAxisValue(android.view.MotionEvent.AXIS_RZ), RightStickAxes.centred(event, android.view.MotionEvent.AXIS_RZ)), assign)
            captureHat.update(event.deviceId, event.getAxisValue(android.view.MotionEvent.AXIS_HAT_X),
                event.getAxisValue(android.view.MotionEvent.AXIS_HAT_Y), assign)
            if (capture) return true
        }
        if (event.isFromSource(android.view.InputDevice.SOURCE_JOYSTICK) && event.action == android.view.MotionEvent.ACTION_MOVE) {
            val pad = zodiacPad
            if (!leaving && pad != null) {
                rumble?.controller = event.deviceId
                pad.axes(
                    event.deviceId,
                    event.getAxisValue(android.view.MotionEvent.AXIS_X),
                    event.getAxisValue(android.view.MotionEvent.AXIS_Y),
                    event.getAxisValue(android.view.MotionEvent.AXIS_HAT_X),
                    event.getAxisValue(android.view.MotionEvent.AXIS_HAT_Y),
                    maxOf(event.getAxisValue(android.view.MotionEvent.AXIS_LTRIGGER), event.getAxisValue(android.view.MotionEvent.AXIS_BRAKE)),
                    maxOf(event.getAxisValue(android.view.MotionEvent.AXIS_RTRIGGER), event.getAxisValue(android.view.MotionEvent.AXIS_GAS)),
                    rightStick.value(event.deviceId, 0, event.getAxisValue(android.view.MotionEvent.AXIS_Z), RightStickAxes.centred(event, android.view.MotionEvent.AXIS_Z)),
                    rightStick.value(event.deviceId, 1, event.getAxisValue(android.view.MotionEvent.AXIS_RZ), RightStickAxes.centred(event, android.view.MotionEvent.AXIS_RZ)),
                )
            } else if (!leaving) {
                controller.axes(
                    event.deviceId,
                    event.getAxisValue(android.view.MotionEvent.AXIS_X),
                    event.getAxisValue(android.view.MotionEvent.AXIS_Y),
                    event.getAxisValue(android.view.MotionEvent.AXIS_HAT_X),
                    event.getAxisValue(android.view.MotionEvent.AXIS_HAT_Y),
                    rightStick.value(event.deviceId, 0, event.getAxisValue(android.view.MotionEvent.AXIS_Z), RightStickAxes.centred(event, android.view.MotionEvent.AXIS_Z)),
                    rightStick.value(event.deviceId, 1, event.getAxisValue(android.view.MotionEvent.AXIS_RZ), RightStickAxes.centred(event, android.view.MotionEvent.AXIS_RZ)),
                )
            }
            return true
        }
        return super.dispatchGenericMotionEvent(event)
    }

    // Resolve once off the UI thread. Power stays absent until the NOR is identified.
    private fun resolveRunningDevice() {
        val device = launchDevice()
        val session = sessionPath?.let { File(it) }
        val nor = File(intent?.getStringExtra(EXTRA_NOR) ?: Firmware.primaryFirmware(this, device).path)
        Thread({
            val resolved = Firmware.runningDevice(device, session, nor)
            runOnUiThread {
                if (destroyed || leaving) return@runOnUiThread
                runningDevice = resolved
                configureController(resolved)
                addBar(resolved)
            }
        }, "FrondFirmware").apply { isDaemon = true }.start()
    }

    private var palmButtons: PalmButtons? = null
    private var padAttached = false

    // The CLIE game controller went in or out; held controller keys let go first.
    fun gamepadAttached(on: Boolean) {
        runOnUiThread {
            if (padAttached == on) return@runOnUiThread
            controller.releaseAll()
            padAttached = on
            palmButtons?.padAttached = on
        }
    }

    // Asks frond-68k whether the ROM takes IR HotSync and keeps the answer in the machine's settings for the
    // home settings, which can't ask. Runs off the main thread.
    private fun checkIrSync(): Boolean {
        val works = IrLink.checkSync(link)
        if (machineSettings.irSync != works) try {
            val id = Sessions.forPath(applicationContext, sessionPath)?.id ?: return works
            Sessions.updateSettings(applicationContext, id) { it.copy(irSync = works) }
        } catch (e: Exception) {
            Log.w(TAG, "IR HotSync setting: ${e.message}")
        }
        return works
    }

    // The pad state the core reports (RunningMenu.gamepadState): the buttons follow it, and an
    // attached or detached state becomes the machine's setting, so a session loaded with its own
    // state keeps it on the next start. A busy connector leaves the setting.
    fun gamepadStateRead(state: String?) {
        gamepadAttached(state == "attached")
        runOnUiThread {
            val next = machineSettings.gamepadFromCore(state) ?: return@runOnUiThread
            machineSettings = next
            val attached = next.gamepad ?: return@runOnUiThread
            val path = sessionPath
            Thread({
                try {
                    val id = Sessions.forPath(applicationContext, path)?.id ?: return@Thread
                    Sessions.updateSettings(applicationContext, id) { it.copy(gamepad = attached) }
                } catch (e: Exception) {
                    Log.w(TAG, "game controller setting: ${e.message}")
                }
            }, "FrondGamepadSetting").apply { isDaemon = true }.start()
        }
    }

    // Picks up Settings > Controller edits made while this machine was running (onPause let go of every button).
    private fun reloadControllerMaps() {
        if (leaving || !::runningDevice.isInitialized) return
        controller.replaceMap(ControllerMap.load(this, machineId, runningDevice, launchDevice()))
        zodiacPad?.replaceMap(ControllerMap.load(this, machineId, launchDevice()))
    }

    private fun configureController(device: Device) {
        controller.releaseAll()
        val buttons = PalmButtons(device, link, cacheDir)
        buttons.padAttached = padAttached
        palmButtons = buttons
        controller = ControllerInput(ControllerMap.load(this, machineId, device, launchDevice()), buttons::press)
    }

    // Controller mapping for this device from Settings, and releases when a controller goes away.
    private fun addController() {
        configureController(runningDevice)
        if (launchDevice().hostInput.analogue) {
            zodiacPad = ZodiacPad(ControllerMap.load(this, machineId, launchDevice()), ZodiacPad::push)
        }
        if (launchDevice().vibrateOutput) {
            rumble = Rumble(this, notification = launchDevice().runs68k).also { it.enabled = machineSettings.rumble }
        }
        inputDevices = getSystemService(InputManager::class.java)
        inputListener = object : InputManager.InputDeviceListener {
            override fun onInputDeviceAdded(deviceId: Int) {
                rumble?.added(deviceId)
                applyTouchOverlay()
                updateDanaEnvironment()
            }
            override fun onInputDeviceChanged(deviceId: Int) {
                applyTouchOverlay()
                updateDanaEnvironment()
            }
            override fun onInputDeviceRemoved(deviceId: Int) {
                controller.release(deviceId)
                zodiacPad?.release(deviceId)
                rumble?.forget(deviceId)
                applyTouchOverlay()
                updateDanaEnvironment()
            }
        }
        inputDevices?.registerInputDeviceListener(inputListener!!, null)
        applyTouchOverlay()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        // Android stops sending a held controller's events to a window without focus.
        if (!hasFocus) {
            controller.releaseAll()
            zodiacPad?.releaseAll()
        }
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applyImmersive()
    }

    override fun onPause() {
        foreground = false
        autosaveHandler.removeCallbacks(autosaveTick)
        microphoneResume++
        pendingMicrophone = false
        if (launchDevice().hostAudio.microphone && link.connectedOnce) {
            Thread { link.request("microphone-mode", "off", timeoutSeconds = 2) }
                .apply { isDaemon = true }.start()
        }
        // Leaving the app stops the camera; it's back on the pattern on return.
        val paused = cameraModes.next()
        stopCameraFeed()
        if ((menuModel?.cameraAvailable ?: launchDevice().camera) && link.connectedOnce) {
            menuModel?.cameraFromCore("pattern")
            cameraModes.send(paused, "pattern", 2)
        }
        controller.releaseAll()
        zodiacPad?.releaseAll()
        rumble?.stop()
        // The menu and sheets live in this activity, so they pause with it: a waiting microphone request
        // is dropped and the Bluetooth read stops until the Connections sheet is in front again.
        menuModel?.cancelMicrophoneRequest()
        menuModel?.stopBluetoothRefresh()
        super.onPause()
    }

    // Saves the session and asks the core to quit. SDL then finishes the activity when its main
    // returns. Also runs when SDL asks the core to close (the core sends a "close" event).
    // Back closes the bar's menu first, then leaves the machine.
    private fun back() {
        menuModel?.pcLink?.let { it.back(); return }
        bar.controls?.let { if (it.capturing != null) { it.capturing = null; return } }
        when (RunningBar.backAction(touchHidden, barPeek, bar.sheet != null, bar.menuOpen)) {
            RunningBar.BackAction.CLOSE_SHEET -> openSheet(null)
            RunningBar.BackAction.CLOSE_MENU -> bar.menuOpen = false
            RunningBar.BackAction.SHOW_BAR -> peekBar(true)
            RunningBar.BackAction.HIDE_BAR -> peekBar(false)
            RunningBar.BackAction.LEAVE -> leave()
        }
    }

    // Shows the bar over the Palm while the touch controls are hidden, so the menu can be reached, and
    // puts it back as it was when closed. The shown state isn't saved.
    private fun peekBar(open: Boolean) {
        if (leaving || barPeek == open) return
        barPeek = open
        if (open) {
            barShownBeforePeek = bar.shown
            bar.shown = true
            barView?.visibility = View.VISIBLE
        } else {
            bar.menuOpen = false
            bar.shown = barShownBeforePeek
            barView?.visibility = if (touchHidden) View.GONE else View.VISIBLE
        }
        layoutBar()
    }

    // Opens a sheet over the Palm, or closes it. The view covers the screen while one is open.
    private fun openSheet(sheet: RunningSheets.Sheet?) {
        if (leaving && sheet != null) return
        if (bar.sheet == RunningSheets.Sheet.CONTROLS && sheet != RunningSheets.Sheet.CONTROLS) {
            bar.controls = null
            reloadControllerMaps()
        }
        bar.menuOpen = false
        bar.sheet = sheet
        layoutBar()
        if (sheet != null) readMenuState()
    }

    // A Memory Stick's file view covers the Palm, so the core is told its panel is up.
    private fun filesOpen(open: Boolean) {
        if (runningDevice.memoryStick) link.setPanelVisible(open)
    }

    private fun leave() {
        if (leaving) return
        menuModel?.takeIf { it.nokiaPcRestoreBusy }?.let {
            it.cancelFiles()
            return
        }
        leaving = true
        link.cancelFiles()
        runOnUiThread {
            controller.releaseAll()
            zodiacPad?.releaseAll()
            hideKeyboard()
            shownBeforeLeave = (barView?.visibility ?: View.VISIBLE) to (keyboardButton?.visibility ?: View.GONE)
            keyboardButton?.visibility = View.GONE
            barView?.visibility = View.GONE
            savingNote?.visibility = View.VISIBLE
        }
        Thread({
            letDebuggerGo()
            // A card out for the file view goes back in first, so the final save has it.
            menuModel?.putCardBackForStop()
            val path = sessionPath
            val reply = synchronized(saveLock) {
                releaseInput()
                if (path != null) link.request("save", path) else null
            }
            if (reply != null && reply.ok) {
                savedMachine()
                finalSaveOk = true
            }
            when {
                reply == null || reply.ok -> quit()
                // The core stopped during the save; SDL finishes the activity and onDestroy leaves a note.
                reply.code == "closed" -> Log.e(TAG, "core stopped while saving")
                else -> {
                    Log.e(TAG, "save failed: ${reply.code} ${reply.message}")
                    runOnUiThread { askQuit(reply.message) }
                }
            }
        }, "FrondLeave").start()
    }

    // Lifts the pen and keys in the guest before a save. The core handles the focus event before it
    // answers the next request.
    private fun releaseInput() {
        SDLActivity.nativeFocusChanged(false)
        link.request("device-state", timeoutSeconds = 10)
    }

    override fun onStart() {
        stopped = false
        super.onStart()
        IrLink.setPaused(false)
        SerialLink.setPaused(false)
        menuModel?.setGpsForeground(true)
    }

    // Hidden: SDL pauses the core and its audio. Saving here means a process kill while away keeps
    // the session; the next start loads this save.
    override fun onStop() {
        super.onStop()
        stopped = true
        // The core pauses in the background; a connection's far side sees the Palm paused.
        IrLink.setPaused(true)
        SerialLink.setPaused(true)
        menuModel?.setGpsForeground(false)
        if (isFinishing || isChangingConfigurations) return
        saveInBackground()
    }

    // Saves the session on a thread, unless back is already saving it.
    fun saveInBackground() {
        val path = sessionPath ?: return
        if (leaving || menuModel?.nokiaPcRestoreBusy == true) return
        Thread({
            synchronized(saveLock) {
                if (leaving) return@Thread
                releaseInput()
                val reply = link.request("save", path, timeoutSeconds = 60)
                if (reply.ok) savedMachine()
                Log.i(TAG, "background save: ${reply.code} ${reply.message}")
            }
        }, "FrondStopSave").start()
    }

    // Dana toggles its native keyboard. The Psion and HP 360LX send IME key presses to their
    // built-in keyboards. Palm devices use the IME when their infrared keyboard is attached.
    private fun addKeyboard() {
        val layout = SDLActivity.getContentView() as? RelativeLayout ?: return
        if (!launchDevice().isDana()) {
            val device = launchDevice()
            val input = when {
                device.siena -> PalmKeyboard(this, SiboKeys::forSienaText)
                device.workabout -> PalmKeyboard(this) {
                    SiboKeys.forWorkaboutText(it, machineSettings.workaboutSerialFor(device) == "laser")
                }
                device.sibo -> PalmKeyboard(this) { SiboKeys.forText(it, device.asic1Sibo, device.pocketBook2) }
                device.epoc -> PalmKeyboard(this) {
                    RevoKeys.forText(it, RevoKeys.layout(device, machineSettings.psionModel,
                        psionKeyboardLayout ?: machineSettings.geofoxKeyboard.takeIf { device.geofox }))
                }
                else -> PalmKeyboard(this)
            }
            layout.addView(input, RelativeLayout.LayoutParams(1, 1))
            keyboard = input
        }
        val button = android.widget.ImageButton(this).apply {
            setImageResource(R.drawable.ic_keyboard)
            contentDescription = "Keyboard"
            setBackgroundColor(Color.TRANSPARENT)
            alpha = 0.7f
            val pad = (8 * resources.displayMetrics.density).toInt()
            setPadding(pad, pad, pad, pad)
            visibility = View.GONE
            setOnClickListener { toggleKeyboard() }
        }
        layout.addView(button, RelativeLayout.LayoutParams(RelativeLayout.LayoutParams.WRAP_CONTENT, RelativeLayout.LayoutParams.WRAP_CONTENT).apply {
            addRule(RelativeLayout.ALIGN_PARENT_TOP)
            addRule(RelativeLayout.ALIGN_PARENT_END)
        })
        keyboardButton = button
    }

    private fun imeShowing(): Boolean =
        ViewCompat.getRootWindowInsets(window.decorView)?.isVisible(WindowInsetsCompat.Type.ime()) == true

    private fun toggleKeyboard() {
        if (launchDevice().isDana()) {
            val view = danaState?.view ?: machineSettings.danaView
            val mode = danaState?.toggledKeyboard(lastDanaKeyboard)
                ?: if (view.keyboard == DanaKeyboard.HIDDEN) lastDanaKeyboard else DanaKeyboard.HIDDEN
            changeDanaView(view.copy(keyboard = mode)) { _, error ->
                if (error != null && !destroyed && !leaving) AlertDialog.Builder(this)
                    .setTitle("Couldn't change keyboard").setMessage(error).setPositiveButton("OK", null).show()
            }
            return
        }
        val input = keyboard ?: return
        if (imeShowing()) hideKeyboard() else if (keyboardAttached) input.show()
    }

    private fun hideKeyboard() {
        keyboard?.hide()
        SDLActivity.mSurface?.requestFocus()
    }

    // Applies the running machine's sound preference. Off mutes the output and keeps the
    // guest's audio timing; on after a start with --no-sound opens the audio device.
    private fun applySound() {
        val wanted = launchDevice().hostAudio.speaker && (Sessions.forPath(this, sessionPath)?.settings?.sound ?: sound)
        if (wanted == sound) return
        sound = wanted
        link.whenConnected {
            if (!link.connectedOnce) return@whenConnected
            // Each send reads the setting when it goes out, so the last one carries the newest value
            // whatever order changes made before the link connected are queued in.
            soundSender.execute {
                val reply = link.request("sound-mode", if (sound) "on" else "off", timeoutSeconds = 10)
                if (!reply.ok) Log.w(TAG, "sound-mode: ${reply.code} ${reply.message}")
            }
        }
    }

    fun applyHeadphones() {
        if (!launchDevice().headphonesSupported || leaving || destroyed) return
        link.whenConnected {
            if (!link.connectedOnce) return@whenConnected
            soundSender.execute {
                synchronized(link.audioJackLock) {
                    if (leaving || destroyed) return@execute
                    val saved = Sessions.forPath(this, sessionPath)?.settings ?: return@execute
                    val command = HostAudio.jack(launchDevice().id)
                    val reply = link.request(command, if (saved.headphonesIn) "in" else "out", timeoutSeconds = 10)
                    if (!reply.ok) Log.w(TAG, "$command: ${reply.code} ${reply.message}")
                }
            }
        }
    }

    // Applies the running machine's display settings. The core changes the
    // window once the Palm shows again.
    fun applyDisplay() {
        val saved = Sessions.forPath(this, sessionPath)?.settings ?: return
        val device = launchDevice()
        if (device.isDana() && saved.danaView != (danaState?.view ?: machineSettings.danaView)) {
            changeDanaView(saved.danaView) { _, error -> if (error != null) Log.w(TAG, "dana-view: $error") }
        }
        val wanted = saved.displayArgument(
            tg50Controls = device.hostInput.keyboard, jogControls = device.jogControls, gamepadSupported = device.hostInput.gamepad,
            m68k = device.runs68k, colourLcd = device.colourLcd, touchHidden = touchHidden, lowRes = device.lowRes, density = wholeDensity(resources.displayMetrics.density),
        )
        if (wanted == display) return
        display = wanted
        link.whenConnected {
            if (!link.connectedOnce) return@whenConnected
            // As with sound, each send reads the newest value when it goes out.
            soundSender.execute {
                val sent = display
                val reply = link.request("display", sent, timeoutSeconds = 10)
                if (!reply.ok) {
                    Log.w(TAG, "display: ${reply.code} ${reply.message}")
                    // Try again on the next change or resume.
                    if (display == sent) display = ""
                }
            }
        }
    }

    // Sends the machine's saved Speed to the core, which changes it at once.
    fun applySpeed() {
        val device = launchDevice()
        val saved = Sessions.forPath(this, sessionPath)?.settings ?: return
        val wanted = CpuSpeed.forCore(saved.forDevice(device).speed, device.runs68k).arg
        Thread({
            val reply = link.request("speed", wanted, timeoutSeconds = 10)
            if (!reply.ok) Log.w(TAG, "speed: ${reply.code} ${reply.message}")
        }, "FrondSpeedSet").apply { isDaemon = true }.start()
    }

    private fun currentDanaEnvironment(): String {
        val manager = getSystemService(InputManager::class.java)
        val keyboards = manager?.inputDeviceIds?.asSequence()?.mapNotNull { id ->
            manager.getInputDevice(id)?.let {
                DanaKeyboardDevice(it.isVirtual, it.keyboardType == InputDevice.KEYBOARD_TYPE_ALPHABETIC, Build.VERSION.SDK_INT < 27 || it.isEnabled)
            }
        }?.toList() ?: emptyList()
        return danaEnvironment(resources.displayMetrics.density, hasDanaHardwareKeyboard(keyboards))
    }

    // Host changes send only host fields, preserving the core's current zoom and pan.
    private fun updateDanaEnvironment() {
        if (!launchDevice().isDana() || destroyed || leaving || !link.connectedOnce) return
        val wanted = currentDanaEnvironment()
        if (wanted == danaEnvironment) return
        danaEnvironment = wanted
        soundSender.execute {
            if (destroyed || leaving) return@execute
            val reply = link.request("dana-view", wanted, timeoutSeconds = 10)
            if (!reply.ok) {
                if (danaEnvironment == wanted) danaEnvironment = ""
                Log.w(TAG, "dana-view: ${reply.message}")
            } else readDanaState()
        }
    }

    private fun readDanaState(): DanaViewState? {
        val reply = link.request("dana-view-state", timeoutSeconds = 10)
        return if (reply.ok) DanaViewState.parse(reply.message)?.also { acceptDanaState(it) } else null
    }

    // Native notifications update preferences directly, without echoing another setter.
    private fun acceptSliderState(open: Boolean) {
        if (destroyed) return
        display = if (open) display.replace(" keyboard=off", " keyboard=on")
                  else display.replace(" keyboard=on", " keyboard=off")
        machineSettings = machineSettings.copy(showKeyboard = open)
        menuModel?.acceptSliderState(open)
        try {
            Sessions.forPath(this, sessionPath)?.let { session ->
                Sessions.updateSettings(this, session.id) { it.copy(showKeyboard = open) }
            }
        } catch (e: Exception) { Log.w(TAG, "couldn't save slider position: ${e.message}") }
    }

    private fun acceptDanaState(state: DanaViewState) {
        danaState = state
        runOnUiThread {
            if (destroyed) return@runOnUiThread
            if (state.view.keyboard != DanaKeyboard.HIDDEN) lastDanaKeyboard = state.view.keyboard
            val previous = machineSettings.danaView
            machineSettings = machineSettings.copy(danaView = state.view)
            menuModel?.acceptDanaView(state.view)
            keyboardButton?.contentDescription = if (state.resolved == DanaKeyboard.HIDDEN) "Show keyboard" else "Hide keyboard"
            if (previous != state.view) {
                // The settings file write stays off the UI thread.
                soundSender.execute {
                    try {
                        Sessions.forPath(this, sessionPath)?.let { session ->
                            Sessions.updateSettings(this, session.id) { it.copy(danaView = state.view) }
                        }
                    } catch (e: Exception) { Log.w(TAG, "couldn't save Dana view: ${e.message}") }
                }
            }
        }
    }

    // A refused command leaves the saved preference and menu at the last accepted native state.
    fun changeDanaView(view: DanaView, done: (DanaView?, String?) -> Unit) {
        if (!launchDevice().isDana() || destroyed || leaving) {
            done(null, "The emulator isn't running.")
            return
        }
        soundSender.execute {
            val reply = link.request("dana-view", view.argument(), timeoutSeconds = 10)
            val actual = readDanaState()
            runOnUiThread {
                if (!destroyed) done(actual?.view, if (!reply.ok) reply.message else if (actual == null) "Couldn't read the Dana view." else null)
            }
        }
    }

    // Asks the core whether the infrared keyboard is attached and shows the keyboard button to match. Waits for
    // the control link first, which with the debugger on can be a long time.
    fun readKeyboard() {
        if (launchDevice().isDana()) {
            keyboardButton?.visibility = if (leaving || touchHidden) View.GONE else View.VISIBLE
            return
        }
        if (launchDevice().netPad) {
            keyboardAttached = false
            bar.keyboardKey = false
            syncCorner()
            return
        }
        // The soft keyboard types on the Psion or HP 360LX's built-in keyboard.
        if (launchDevice().epoc || launchDevice().sibo || launchDevice().hp360lx) {
            keyboardAttached = true
            bar.keyboardKey = true
            syncCorner()
            return
        }
        if (!link.connectedOnce) {
            link.whenConnected { if (!leaving && link.connectedOnce) runOnUiThread { readKeyboard() } }
            return
        }
        Thread({
            if (launchDevice().clieGamepad) {
                val pad = link.request("gamepad-state", timeoutSeconds = 60)
                if (pad.ok) gamepadStateRead(RunningMenu.gamepadState(pad.message))
            }
            val reply = link.request("keyboard-state", timeoutSeconds = 60)
            if (!reply.ok) return@Thread
            val attached = reply.message == "attached"
            keyboardAttached = attached
            runOnUiThread {
                bar.keyboardKey = attached
                syncCorner()
                if (!attached && keyboard?.hasFocus() == true) hideKeyboard()
            }
        }, "FrondKeyboard").apply { isDaemon = true }.start()
    }

    override fun onResume() {
        super.onResume()
        foreground = true
        scheduleAutosave()
        finishCameraPermission()
        reloadControllerMaps()
        applyImmersive()
        applyTouchOverlay()
        updateMotor()
        startPendingMicrophone()
        if (!leaving) readKeyboard()
        if (!leaving) applySound()
        applyHeadphones()
        bar.sound = sound
        if (!leaving) applyDisplay()
        menuModel?.readMicrophone()
        if (bar.sheet == RunningSheets.Sheet.CONNECTIONS) menuModel?.startBluetoothRefresh()
        if (!leaving) updateDanaEnvironment()
    }

    override fun onConfigurationChanged(newConfig: android.content.res.Configuration) {
        super.onConfigurationChanged(newConfig)
        requestedOrientation = orientationRequest()
        layoutBar()
        updateSurfaceMargin()
        ViewCompat.requestApplyInsets(SDLActivity.getContentView() ?: window.decorView)
        updateDanaEnvironment()
    }

    // The ComposeView over the Palm: the whole width while the bar shows, just the handle when it's hidden,
    // so touches outside both reach the Palm.
    private fun addBar(device: Device) {
        val layout = SDLActivity.getContentView() as? RelativeLayout ?: return
        if (barView != null) return
        val session = Sessions.forPath(this, sessionPath)
        bar.shown = machineSettings.barShown
        bar.mode = machineSettings.barMode
        bar.name = session?.name ?: device.label
        bar.subtitle = RunningBar.subtitle(device, machineSettings, bar.name)
        bar.soundKey = RunningBar.soundKey(device)
        bar.sound = sound
        bar.powerKey = RunningBar.powerKey(device)
        bar.recordKey = RunningBar.recordKey(device)
        bar.syncMachine = session?.id
        bar.syncProtocol = session?.let { SyncProtocol.forDevice(device) }
        bar.syncButton = SyncProtocol.startsFromBar(device)
        val owner = BarOwner().also { it.create() }
        barOwner = owner
        val results = BarResults(this)
        barResults = results
        PalmDatabases.clearStage(cacheDir, device.id)
        val model = RunningModel(
            ModelHost(this, owner.lifecycleScope, { runOnUiThread(it) }, {}, ::syncState),
            device, SdCard(this, link, sessionPath, device),
            PalmDatabases(this, link, device.id, ::confirmApplication), link, session?.name ?: device.label,
        )
        menuModel = model
        // Once per launch: a recreated activity's intent no longer has them.
        intent?.getStringArrayExtra(EXTRA_START_CARDS)?.let { model.putInAtStart(it.toList()); intent.removeExtra(EXTRA_START_CARDS) }
        startUsbPort?.let { model.printer?.adopt(it) }
        bar.device = device
        bar.model = model
        model.watchGdb()
        model.watchBeam()
        model.watchBluetooth()
        model.watchLinks()
        model.setGpsForeground(!stopped)
        readMenuState()
        val view = androidx.compose.ui.platform.ComposeView(this).apply {
            setViewTreeLifecycleOwner(owner)
            setViewTreeViewModelStoreOwner(owner)
            setViewTreeSavedStateRegistryOwner(owner)
            setContent {
                androidx.compose.runtime.CompositionLocalProvider(androidx.activity.compose.LocalActivityResultRegistryOwner provides results) {
                    com.rm.frond.ui.RunningBarView(bar, com.rm.frond.ui.RunningBarActions(
                        back = { leave() }, toggleSound = { toggleSound() }, power = { pressPower() }, record = { holdRecord(it) },
                        keyboard = { toggleKeyboard() }, show = { setBarShown(true) }, hide = { setBarShown(false) }, autoHide = { setBarShown(false, remember = false) },
                        openMenu = { openMenu() }, menuRow = { menuRow(it) },
                        openSheet = { openSheet(it) }, closeSheet = { openSheet(null) }, filesOpen = { filesOpen(it) },
                        startSync = ::startSync, syncMachines = { Sessions.list(this@FrondActivity) },
                        answerPartnership = ::answerPartnership,
                        answerMatch = ::answerMatch,
                        browsePhoneFiles = { folder ->
                            menuModel?.openPcLink(false, { sound }, File(folder)) {
                                if (!leaving) barView?.visibility =
                                    if (menuModel?.pcLink != null || !touchHidden || barPeek) View.VISIBLE else View.GONE
                                layoutBar()
                            }
                        },
                    ))
                }
            }
        }
        barView = view
        if (touchHidden) view.visibility = View.GONE
        // Compose makes its window recomposer from the content view's owners, so SDL's layout needs them too.
        layout.setViewTreeLifecycleOwner(owner)
        layout.setViewTreeViewModelStoreOwner(owner)
        layout.setViewTreeSavedStateRegistryOwner(owner)
        layout.addView(view, RelativeLayout.LayoutParams(RelativeLayout.LayoutParams.MATCH_PARENT, RelativeLayout.LayoutParams.WRAP_CONTENT).apply {
            addRule(RelativeLayout.ALIGN_PARENT_TOP)
        })
        layoutBar()
        finishCameraPermission()
    }

    private fun readMenuState() {
        val model = menuModel ?: return
        model.readKeyboard()
        model.readHold()
        model.readPhone()
        model.readGamepad()
        model.readNetwork()
        model.readMicrophone()
        model.readCard()
        if (model.device.zaurusPcLink) model.loadUsbCable()
        if (model.device.zaurus) {
            model.readUsbHost()
            model.readZaurusUpdateMode()
        }
    }

    private fun openMenu() {
        if (leaving) return
        readMenuState()
        bar.menuOpen = !bar.menuOpen
    }

    // The menu's rows. Reset, Hard reset and Network ask in the bar's own dialogs.
    private fun menuRow(id: RunningMenu.Id) {
        val model = menuModel ?: return
        if (leaving) return
        when (id) {
            RunningMenu.Id.HOLD -> model.changeHold(model.hold != true)
            RunningMenu.Id.ROTATE_BUTTON -> pressRotate()
            RunningMenu.Id.KEYBOARD -> model.attachKeyboard(model.keyboard != true)
            RunningMenu.Id.GAMEPAD -> model.changeGamepad(model.gamepad != "attached")
            RunningMenu.Id.MICROPHONE -> toggleMicrophone(model)
            RunningMenu.Id.DISPLAY, RunningMenu.Id.CONNECTIONS, RunningMenu.Id.PHONE -> openSheet(RunningSheets.menuSheet(id))
            RunningMenu.Id.SYNC_MANAGER -> bar.syncManager = true
            RunningMenu.Id.PC_LINK -> model.openPcLink(machineSettings.engine == Engine.FAST, { sound }) {
                if (!leaving) barView?.visibility =
                    if (model.pcLink != null || !touchHidden || barPeek) View.VISIBLE else View.GONE
                layoutBar()
            }
            RunningMenu.Id.SCREENSHOT -> takeScreenshot()
            RunningMenu.Id.TOUCH_CONTROLS -> toggleTouchControls()
            RunningMenu.Id.HIDE_BAR -> setBarShown(false)
            RunningMenu.Id.SAVE_COPY -> saveCopy(model)
            RunningMenu.Id.LOG -> model.showLog()
            RunningMenu.Id.RESET, RunningMenu.Id.UPDATE_MODE, RunningMenu.Id.HARD_RESET, RunningMenu.Id.NETWORK, RunningMenu.Id.WIFI_SECURITY -> Unit
        }
    }

    private fun startSync() {
        val protocol = bar.syncProtocol?.takeIf { bar.syncButton } ?: return
        val machine = bar.syncMachine ?: return
        val scope = barOwner?.lifecycleScope ?: return
        val model = menuModel
        if (bar.syncStarting || bar.syncRunning || model?.busy != null || leaving) return
        bar.syncStarting = true
        var linkJob = false
        val networkHotSync = protocol == SyncProtocol.HOT_SYNC && (menuModel?.device ?: launchDevice()).supportsNetworkHotSync()
        val dock = protocol == SyncProtocol.NEWTON
        val job = protocol == SyncProtocol.PSION || protocol == SyncProtocol.PC_LINK || dock
        scope.launch {
            try {
                val reply = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                    val assigned = SyncNative.call(this@FrondActivity, "profiles", "device" to SyncNative.deviceKey(machine))
                        .optLong("assigned")
                    if (assigned == 0L) null
                    else if (networkHotSync) {
                        val connection = SyncNative.call(this@FrondActivity, "hotsync-transport",
                            "profile" to assigned, "device" to SyncNative.deviceKey(machine)).getString("connection")
                        link.request(protocol.startCommand, connection, timeoutSeconds = 10)
                    } else if (protocol == SyncProtocol.ACTIVE_SYNC) {
                        link.request(protocol.startCommand, PartnershipQuestion.START_ARGUMENT, timeoutSeconds = 10)
                    } else if (protocol == SyncProtocol.MAGIC_CAP) {
                        kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Main) {
                            bar.syncStatus = "Syncing Magic Cap"
                        }
                        link.request(protocol.startCommand, timeoutSeconds = 3600)
                    } else if (job) {
                        // The reply comes when the sync is over; Cancel in the busy dialog stops it.
                        kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Main) {
                            val status = if (dock) "Tap Connect in Connection on the Newton."
                                else if (protocol == SyncProtocol.PC_LINK) "Syncing the phone" else "Syncing Contacts"
                            bar.syncStatus = status
                            linkJob = model?.beginLinkJob(status, newtonDock = dock) { link.cancelFiles() } == true
                        }
                        if (model == null || linkJob)
                            link.request(protocol.startCommand, timeoutSeconds = 3600,
                                cancelRequested = { model?.cancellingFiles == true })
                        else ControlLink.Reply(false, "busy", "Finish the current job first.")
                    } else link.request(protocol.startCommand, timeoutSeconds = 10)
                }
                if (reply == null) bar.syncAssignment = true
                else if (job || protocol == SyncProtocol.MAGIC_CAP) {
                    bar.syncStatus = null
                    // No answer yet isn't a failure: the core may still finish, and its sync state says how it went.
                    menuModel?.note = when {
                        reply.ok -> "Sync complete. ${reply.message}"
                        reply.code == "timeout" -> "The sync is still running. Its result shows when it ends."
                        reply.code == "cancelled" -> "Sync cancelled."
                        else -> "Sync failed. ${reply.message}"
                    }
                    bar.syncRefresh++
                } else if (!reply.ok || reply.code == "network" || reply.code == "guest-start") {
                    menuModel?.note = reply.message
                } else if (bar.syncStatus == null) {
                    bar.syncStatus = "Starting ${protocol.label}"
                }
            } catch (e: kotlinx.coroutines.CancellationException) {
                throw e
            } catch (e: Exception) {
                menuModel?.note = e.message ?: "Couldn't start ${protocol.label}."
            } finally {
                if (linkJob) model?.endLinkJob()
                if (protocol == SyncProtocol.MAGIC_CAP || dock) bar.syncStatus = null
                bar.syncStarting = false
            }
        }
    }

    // Answered once per question; the core moving on (or the session ending) closes it.
    private var partnershipAnswered = false

    private fun answerMatch(id: String, choice: String) {
        if (bar.match?.id != id) return
        val scope = barOwner?.lifecycleScope ?: return
        bar.match = null
        scope.launch {
            val sent = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) { link.answerMatch(id, choice) }
            if (!sent) menuModel?.note = "Could not send your sync choice."
        }
    }

    private fun answerPartnership(setUp: Boolean) {
        if (!bar.partnershipQuestion) return
        bar.partnershipQuestion = false
        partnershipAnswered = true
        val scope = barOwner?.lifecycleScope ?: return
        scope.launch {
            val reply = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                link.request(PartnershipQuestion.ANSWER_COMMAND, PartnershipQuestion.answer(setUp), timeoutSeconds = 10)
            }
            if (!reply.ok && reply.code != "none") menuModel?.note = reply.message
        }
    }

    private fun syncState(raw: String) {
        val state = raw.substringBefore("; profile ")
        val label = bar.syncProtocol?.label ?: return
        bar.syncRunning = state.startsWith("syncing ")
        val question = PartnershipQuestion.open(state)
        if (!question) partnershipAnswered = false
        bar.partnershipQuestion = question && !partnershipAnswered
        bar.syncStatus = when {
            question -> "Waiting for an answer"
            bar.syncRunning -> state.removePrefix("syncing ")
            state.startsWith("waiting ") && bar.syncStatus != null -> "Waiting for $label"
            else -> null
        }
        if (state.startsWith("done ") || state.startsWith("failed ")) {
            val result = if (state.startsWith("done ")) "$label complete" else "$label failed"
            menuModel?.note = "$result. ${state.substringAfter(": ", "")}".trim()
            bar.syncRefresh++
            if (state.startsWith("done ") && bar.sheet == RunningSheets.Sheet.APPLICATIONS) menuModel?.loadApps()
        }
    }

    private fun toggleMicrophone(model: RunningModel) {
        val on = model.microphone != "on" && model.microphone != "pending"
        if (!on) model.changeMicrophone(false)
        else if (checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) == android.content.pm.PackageManager.PERMISSION_GRANTED) model.changeMicrophone(true)
        else requestPermissions(arrayOf(android.Manifest.permission.RECORD_AUDIO), REQUEST_MICROPHONE)
    }

    // Android 17 asks before Frond reaches the local network; Connections need it.
    private var localNetworkPermissionPending = false
    private var localNetworkAction: (() -> Unit)? = null

    fun askLocalNetwork(onAllowed: (() -> Unit)? = null) {
        runOnUiThread {
            if (!Links.needsPermission(this)) {
                onAllowed?.invoke()
                return@runOnUiThread
            }
            if (onAllowed != null) localNetworkAction = onAllowed
            if (!localNetworkPermissionPending) {
                localNetworkPermissionPending = true
                requestPermissions(arrayOf(Links.LOCAL_NETWORK), REQUEST_LOCAL_NETWORK)
            }
        }
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (barResults?.dispatchPermissions(requestCode, permissions, grantResults) == true) return
        if (requestCode == REQUEST_LOCAL_NETWORK) {
            localNetworkPermissionPending = false
            val action = localNetworkAction
            localNetworkAction = null
            if (!leaving && !Links.needsPermission(this)) action?.invoke()
            return
        }
        if (requestCode == REQUEST_CAMERA) {
            if (pendingCameraPermission != null) {
                cameraPermissionGranted = grantResults.firstOrNull() == android.content.pm.PackageManager.PERMISSION_GRANTED
                finishCameraPermission()
            }
            return
        }
        if (requestCode != REQUEST_MICROPHONE) return
        if (grantResults.firstOrNull() == android.content.pm.PackageManager.PERMISSION_GRANTED) menuModel?.changeMicrophone(true)
        else menuModel?.microphoneDenied()
    }

    private fun finishCameraPermission() {
        if (!foreground || leaving) return
        val model = menuModel ?: return
        val choice = pendingCameraPermission ?: return
        val granted = cameraPermissionGranted ?: return
        pendingCameraPermission = null
        cameraPermissionGranted = null
        if (granted) chooseCamera(choice, null) else model.cameraDenied()
    }

    private fun saveCopy(model: RunningModel) {
        @Suppress("DEPRECATION")
        startActivityForResult(
            android.content.Intent(android.content.Intent.ACTION_CREATE_DOCUMENT)
                .addCategory(android.content.Intent.CATEGORY_OPENABLE)
                .setType("application/zip")
                .putExtra(android.content.Intent.EXTRA_TITLE, "${model.name}.zip"),
            REQUEST_SAVE_COPY,
        )
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: android.content.Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        if (barResults?.dispatchResult(requestCode, resultCode, data) == true) return
        if (requestCode == REQUEST_SAVE_COPY && resultCode == RESULT_OK) data?.data?.let { menuModel?.saveCopy(it) }
    }

    // The Palm's view as a PNG in Pictures/Frond.
    private fun takeScreenshot() {
        val surface = SDLActivity.mSurface ?: return
        if (surface.width == 0 || surface.height == 0) return
        val bitmap = android.graphics.Bitmap.createBitmap(surface.width, surface.height, android.graphics.Bitmap.Config.ARGB_8888)
        android.view.PixelCopy.request(surface, bitmap, { result ->
            if (result != android.view.PixelCopy.SUCCESS) {
                android.widget.Toast.makeText(this, "Couldn't take the screenshot", android.widget.Toast.LENGTH_SHORT).show()
                return@request
            }
            val stamp = java.text.SimpleDateFormat("yyyyMMdd-HHmmss", java.util.Locale.US).format(java.util.Date())
            val name = RunningMenu.screenshotName(bar.name, stamp)
            Thread({
                val saved = name.isNotEmpty() && try { savePicture(bitmap, name); true } catch (e: Exception) { Log.w(TAG, "screenshot: ${e.message}"); false }
                runOnUiThread {
                    android.widget.Toast.makeText(this, if (saved) "Screenshot saved" else "Couldn't save the screenshot", android.widget.Toast.LENGTH_SHORT).show()
                }
            }, "FrondScreenshot").apply { isDaemon = true }.start()
        }, android.os.Handler(mainLooper))
    }

    private fun savePicture(bitmap: android.graphics.Bitmap, name: String) {
        if (Build.VERSION.SDK_INT >= 29) {
            val values = android.content.ContentValues().apply {
                put(android.provider.MediaStore.Images.Media.DISPLAY_NAME, name)
                put(android.provider.MediaStore.Images.Media.MIME_TYPE, "image/png")
                put(android.provider.MediaStore.Images.Media.RELATIVE_PATH, "Pictures/Frond")
            }
            val uri = contentResolver.insert(android.provider.MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values) ?: throw java.io.IOException("no place to save")
            contentResolver.openOutputStream(uri)!!.use { bitmap.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, it) }
        } else {
            val folder = getExternalFilesDir(android.os.Environment.DIRECTORY_PICTURES) ?: throw java.io.IOException("no place to save")
            File(folder, name).outputStream().use { bitmap.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, it) }
        }
    }

    private fun layoutBar() {
        val view = barView ?: return
        val params = view.layoutParams as RelativeLayout.LayoutParams
        val overlay = bar.sheet != null || menuModel?.pcLink != null
        val full = bar.shown || overlay
        val width = if (full) RelativeLayout.LayoutParams.MATCH_PARENT else RelativeLayout.LayoutParams.WRAP_CONTENT
        val height = if (overlay) RelativeLayout.LayoutParams.MATCH_PARENT else RelativeLayout.LayoutParams.WRAP_CONTENT
        val portrait = resources.configuration.orientation != android.content.res.Configuration.ORIENTATION_LANDSCAPE
        val centre = if (!full && RunningBar.handleCentred(portrait)) RelativeLayout.TRUE else 0
        val start = if (!full && !RunningBar.handleCentred(portrait)) RelativeLayout.TRUE else 0
        if (params.width != width || params.height != height || params.getRule(RelativeLayout.CENTER_HORIZONTAL) != centre ||
            params.getRule(RelativeLayout.ALIGN_PARENT_START) != start) {
            params.width = width
            params.height = height
            params.addRule(RelativeLayout.CENTER_HORIZONTAL, centre)
            params.addRule(RelativeLayout.ALIGN_PARENT_START, start)
            view.layoutParams = params
        }
        syncCorner()
        updateSurfaceMargin()
    }

    // The corner keyboard button shows only while the bar is hidden.
    private fun syncCorner() {
        val corner = RunningBar.cornerButtons(bar.shown) && !leaving && !touchHidden
        keyboardButton?.visibility = if (corner && bar.keyboardKey) View.VISIBLE else View.GONE
    }

    // The physical vibration setting changed in the Audio sheet.
    fun applyRumble() {
        val on = Sessions.forPath(this, sessionPath)?.settings?.rumble ?: return
        runOnUiThread {
            machineSettings = machineSettings.copy(rumble = on)
            rumble?.enabled = on
            updateMotor()
        }
    }

    fun applyBarMode() {
        val mode = Sessions.forPath(this, sessionPath)?.settings?.barMode ?: return
        runOnUiThread {
            if (bar.mode == mode) return@runOnUiThread
            bar.mode = mode
            machineSettings = machineSettings.copy(barMode = mode)
            layoutBar()
        }
    }

    // remember is false when Auto-hide hides the bar, so the machine still starts with it shown.
    private fun setBarShown(shown: Boolean, remember: Boolean = true) {
        if (barPeek) {
            if (!shown) peekBar(false)
            return
        }
        if (bar.shown == shown) return
        bar.shown = shown
        layoutBar()
        if (!remember) return
        machineSettings = machineSettings.copy(barShown = shown)
        val id = Sessions.forPath(this, sessionPath)?.id ?: return
        Thread({
            try {
                Sessions.updateSettings(applicationContext, id) { it.copy(barShown = shown) }
            } catch (e: Exception) {
                Log.w(TAG, "bar setting: ${e.message}")
            }
        }, "FrondBarSetting").apply { isDaemon = true }.start()
    }

    private fun toggleSound() {
        if (leaving) return
        val on = !bar.sound
        bar.sound = on
        val id = Sessions.forPath(this, sessionPath)?.id
        Thread({
            try {
                if (id != null) Sessions.updateSettings(applicationContext, id) { it.copy(sound = on) }
            } catch (e: Exception) {
                Log.w(TAG, "sound setting: ${e.message}")
            }
            runOnUiThread { if (!leaving) applySound() }
        }, "FrondBarSound").apply { isDaemon = true }.start()
    }

    // The phone key held to record, from the machine's settings.
    private var recordKey = RecordKey.NONE
    private var recordHeld = false
    // Key changes go to the core one at a time, in order.
    private val recordSender = java.util.concurrent.Executors.newSingleThreadExecutor { r -> Thread(r, "FrondRecordKey").apply { isDaemon = true } }

    fun applyRecordKey() {
        val key = Sessions.forPath(this, sessionPath)?.settings?.recordKey ?: return
        runOnUiThread {
            // Letting go of a key that is no longer the record key must not leave the Palm's key down.
            if (key != recordKey) holdRecord(false)
            recordKey = key
        }
    }

    // Holds the Palm's voice or record key down or lets it go; a repeat of the same state is ignored.
    private fun holdRecord(down: Boolean) {
        if (down == recordHeld) return
        recordHeld = down
        recordSender.execute {
            val reply = link.request("voice-key", if (down) "d" else "u", timeoutSeconds = 10)
            if (!reply.ok) Log.w(TAG, "record: ${reply.code} ${reply.message}")
        }
    }

    // A short press of the LifeDrive's rotate button.
    private fun pressRotate() {
        val key = PalmButtons.sdlKey(PalmButton.ROTATE)
        PalmButtons.push(key, true)
        window.decorView.postDelayed({ PalmButtons.push(key, false) }, 100)
    }

    // Presses and releases the device's power key over the control link.
    private fun pressPower() {
        if (leaving) return
        val resume = microphoneResume
        Thread({
            // A file of its own per press, so two quick presses never share one.
            val file = File.createTempFile("power", ".replay", cacheDir)
            try {
                val power = MachineControl.request(launchDevice(), MachineControl.Action.Power) ?: return@Thread
                file.writeText(power.argument)
                // The core drops the microphone for input-replay; arm it again if it was on.
                val wasOn = link.request("microphone-state", timeoutSeconds = 10).message == "on"
                val reply = link.request(power.name, file.path, timeoutSeconds = 30)
                if (!reply.ok) Log.w(TAG, "power: ${reply.code} ${reply.message}")
                if (wasOn && mayArmMicrophone(resume)) {
                    val epoch = link.request("microphone-epoch", timeoutSeconds = 10)
                    if (epoch.ok && mayArmMicrophone(resume))
                        link.request("microphone-mode", "on-return:${epoch.message}", timeoutSeconds = 10)
                }
            } finally {
                file.delete()
            }
        }, "FrondBarPower").apply { isDaemon = true }.start()
    }

    // With the debugger on in Settings: a loopback port for the core's --gdb, gdb's port on the network through
    // DebugLink, and a note over the emulator while the core waits for gdb before it runs the Palm.
    private fun startDebugger() {
        if (!settings.debugger || !launchDevice().gdbServer) return
        val reserved = DebugLink.reservePort()
        if (reserved == null) {
            Log.e(TAG, "debugger: no free loopback port")
            return
        }
        debugReservation = reserved
        val port = reserved.localPort
        debugPort = port
        val layout = SDLActivity.getContentView() as? RelativeLayout
        val note = TextView(this).apply {
            setTextColor(Color.WHITE)
            textSize = 16f
            gravity = Gravity.CENTER
            setPadding(dp(24), dp(12), dp(24), dp(12))
            setBackgroundColor(Color.argb(0xCC, 0x0B, 0x0C, 0x11))
            visibility = View.GONE
        }
        layout?.addView(note, RelativeLayout.LayoutParams(RelativeLayout.LayoutParams.WRAP_CONTENT, RelativeLayout.LayoutParams.WRAP_CONTENT).apply {
            addRule(RelativeLayout.CENTER_IN_PARENT)
        })
        Thread({
            val error = synchronized(debugLock) {
                // Back right at launch already stopped it.
                if (debugStopped) return@Thread
                DebugLink.relay(BeamMode.Listen(settings.debuggerPort, settings.debuggerNetwork), port)
            }
            val relay = DebugLink.status.value
            val addresses = if (settings.debuggerNetwork && relay.phase == NetRelay.Phase.WAITING)
                NetRelay.addresses(applicationContext) else emptyList()
            val text = error ?: if (addresses.isEmpty()) com.rm.frond.ui.debuggerText(relay)
                else "Waiting for gdb at " + addresses.joinToString(", ") { NetRelay.hostPort(it, settings.debuggerPort) }
            runOnUiThread { if (!(gdbBlocksLink && link.connectedOnce) && !leaving) { note.text = text; note.visibility = View.VISIBLE } }
            // Nothing can reach the core's gdb port, so let the Palm run without it.
            if (error != null) releaseDebugger(port)
        }, "FrondDebugger").apply { isDaemon = true }.start()
        if (gdbBlocksLink) {
            link.whenConnected { runOnUiThread { layout?.removeView(note) } }
        } else {
            // This core runs the Palm and answers the control link before gdb attaches, so the note stays until
            // gdb-state says gdb is connected.
            Thread({
                while (!leaving && !destroyed) {
                    val reply = link.request("gdb-state", timeoutSeconds = 5)
                    if (reply.ok && reply.message.startsWith("connected")) break
                    Thread.sleep(1000)
                }
                runOnUiThread { layout?.removeView(note) }
            }, "FrondGdbNote").apply { isDaemon = true }.start()
        }
    }

    // Ends any gdb session, which lets a Palm stopped in gdb run, and lets a core still waiting for its first gdb
    // go on, so the control link can save. Not on the main thread.
    private fun letDebuggerGo() {
        val port = debugPort ?: return
        stopDebugLink()
        if (!link.connectedOnce) releaseDebugger(port)
    }

    private fun stopDebugLink() {
        synchronized(debugLock) {
            debugStopped = true
            DebugLink.stop()
        }
    }

    // Until the core's control link connects or the activity is gone. The core may not be listening yet just
    // after launch; after a release it connects the control link, and is only released again if it doesn't.
    private fun releaseDebugger(port: Int) {
        while (!link.connectedOnce && !destroyed) {
            if (DebugLink.release(port)) {
                val until = System.nanoTime() + 10_000_000_000L
                while (!link.connectedOnce && !destroyed && System.nanoTime() < until) Thread.sleep(100)
            } else {
                Thread.sleep(300)
            }
        }
    }

    // The core is still waiting for its first gdb and hasn't run the Palm.
    val waitingForGdb: Boolean get() = gdbBlocksLink && debugPort != null && !link.connectedOnce

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density + 0.5f).toInt()

    // A small note over the emulator while back saves the session.
    private fun addSavingNote() {
        val layout = SDLActivity.getContentView() as? RelativeLayout ?: return
        val note = TextView(this).apply {
            text = "Saving"
            setTextColor(Color.WHITE)
            textSize = 18f
            gravity = Gravity.CENTER
            setPadding(dp(24), dp(12), dp(24), dp(12))
            setBackgroundColor(Color.argb(0xCC, 0x0B, 0x0C, 0x11))
            visibility = View.GONE
        }
        layout.addView(note, RelativeLayout.LayoutParams(RelativeLayout.LayoutParams.WRAP_CONTENT, RelativeLayout.LayoutParams.WRAP_CONTENT).apply {
            addRule(RelativeLayout.CENTER_IN_PARENT)
        })
        savingNote = note
    }

    // A small speed readout at the bottom right of the Palm as the core draws it, for ARM devices. It
    // stays hidden until the first figure arrives.
    private fun addMipsNote() {
        val layout = SDLActivity.getContentView() as? RelativeLayout ?: return
        val note = TextView(this).apply {
            setTextColor(Color.WHITE)
            textSize = 10f
            setPadding(dp(4), dp(1), dp(4), dp(1))
            setBackgroundColor(Color.argb(0x99, 0x00, 0x00, 0x00))
            visibility = View.GONE
        }
        layout.addView(note, RelativeLayout.LayoutParams(RelativeLayout.LayoutParams.WRAP_CONTENT, RelativeLayout.LayoutParams.WRAP_CONTENT).apply {
            addRule(RelativeLayout.ALIGN_PARENT_BOTTOM)
            addRule(RelativeLayout.ALIGN_PARENT_RIGHT)
        })
        layout.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeMips() }
        mipsNote = note
    }

    // Moves the box flush into the Palm's bottom right corner, from the core's last window-layout. UI thread.
    private fun placeMips() {
        val note = mipsNote ?: return
        val parent = note.parent as? View ?: return
        val surface = SDLActivity.mSurface ?: return
        val palm = mipsLayout ?: return
        if (surface.width <= 0 || parent.width <= 0) return
        val (right, bottom) = MipsReadout.margins(palm, surface.left, surface.top, surface.width, surface.height,
            parent.width, parent.height, 0)
        val params = note.layoutParams as RelativeLayout.LayoutParams
        if (params.rightMargin != right || params.bottomMargin != bottom) {
            params.rightMargin = right
            params.bottomMargin = bottom
            note.layoutParams = params
        }
    }

    // Shows or hides the readout from the saved setting. While on, a thread reads the core's speed-state and
    // window-layout once a second; each call starts a new generation, so an older thread stops and can't
    // touch the box after the setting went off.
    fun applyMips() {
        if (launchDevice().runs68k) return
        val on = Sessions.forPath(this, sessionPath)?.settings?.showMips ?: return
        val generation = mipsGeneration.incrementAndGet()
        if (!on) {
            runOnUiThread { mipsNote?.visibility = View.GONE }
            return
        }
        Thread({
            while (!leaving && !destroyed && mipsGeneration.get() == generation) {
                if (!stopped) {
                    val speed = link.request("speed-state", timeoutSeconds = 5)
                    if (speed.code == "closed") break
                    val mips = if (speed.ok) MipsReadout.parseMips(speed.message) else null
                    val unit = if (speed.ok) MipsReadout.unit(speed.message) else "MHz"
                    val palm = link.request("window-layout", timeoutSeconds = 5).takeIf { it.ok }?.let { MipsReadout.parseLayout(it.message) }
                    if (mips != null && mipsGeneration.get() == generation) runOnUiThread {
                        if (mipsGeneration.get() != generation) return@runOnUiThread
                        if (palm != null) mipsLayout = palm
                        mipsNote?.let { note ->
                            note.text = "$mips $unit"
                            note.visibility = if (mipsLayout != null && bar.sheet == null) View.VISIBLE else View.GONE
                            placeMips()
                            note.bringToFront()
                            barView?.bringToFront()
                        }
                    }
                }
                try { Thread.sleep(1000) } catch (e: InterruptedException) { break }
            }
        }, "FrondMips").apply { isDaemon = true }.start()
    }

    // Debug builds log the core's speed every 5 s while shown.
    private fun logSpeed() {
        Thread({
            while (!leaving) {
                Thread.sleep(5000)
                if (stopped || leaving) continue
                val reply = link.request("speed-state", timeoutSeconds = 5)
                if (reply.code == "closed") break
                if (reply.ok) Log.i(TAG, "speed: ${reply.message}")
            }
        }, "FrondSpeed").apply { isDaemon = true }.start()
    }

    // Debug builds set FROND_ variables for the core from files/core-env, one NAME=value a line, for speed
    // tests (FROND_JIT_SYNC, FROND_JIT_STATS and the like).
    private fun setCoreTestEnvironment() {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) return
        val lines = try { File(filesDir, "core-env").readLines() } catch (e: Exception) { return }
        for (line in lines) {
            val name = line.substringBefore('=', "").trim()
            if (!name.startsWith("FROND_")) continue
            Os.setenv(name, line.substringAfter('=').trim(), true)
            Log.i(TAG, "core-env: $name")
        }
    }

    // Debug builds read "driver period" from files/audio-test, for comparing audio setups.
    private val audioTest: List<String> by lazy {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) emptyList()
        else try { File(filesDir, "audio-test").readText().trim().split(' ') } catch (e: Exception) { emptyList() }
    }

    // SDL's audio backend: aaudio, openslES or android.
    private fun chooseAudioDriver() {
        val driver = audioTest.getOrNull(0)?.takeIf { it.isNotEmpty() } ?: defaultAudioDriver()
        Os.setenv("SDL_AUDIODRIVER", driver, true)
        Log.i(TAG, "audio driver $driver")
    }

    private fun defaultAudioDriver() = if (Build.VERSION.SDK_INT >= 27) "aaudio" else "openslES"

    // Host audio period in frames, normal and low-latency audio alike: a power of two (SDL rounds
    // to one) of at least 1024 and at least the phone's output buffer in 44.1 kHz frames. SDL's
    // AAudio and OpenSL output is filled in bursts of the mixer's period, so 512, the desktop's,
    // underran 8-13 times a second on the x86_64 AVD against 3-4 at 1024,
    // and low latency at 512 fell back on a phone within 0.2 s. The core sizes its
    // low-latency limits from this period.
    private fun audioPeriod(): Int {
        audioTest.getOrNull(1)?.toIntOrNull()?.takeIf { it in 64..8192 }?.let { return it }
        val audio = getSystemService(Context.AUDIO_SERVICE) as AudioManager
        val burst = audio.getProperty(AudioManager.PROPERTY_OUTPUT_FRAMES_PER_BUFFER)?.toIntOrNull() ?: 0
        val rate = audio.getProperty(AudioManager.PROPERTY_OUTPUT_SAMPLE_RATE)?.toIntOrNull() ?: 0
        val frames = if (burst > 0 && rate > 0) (burst.toLong() * 44100 / rate).toInt() else 0
        var period = 1024
        while (period < frames && period < 4096) period *= 2
        Log.i(TAG, "audio output $rate Hz, $burst frames per buffer; period $period")
        return period
    }

    private fun quit() {
        quitSent = true
        link.request("quit", timeoutSeconds = 10)
    }

    private fun askQuit(message: String) {
        AlertDialog.Builder(this)
            .setTitle("Couldn't save the machine")
            .setMessage(message)
            .setPositiveButton("Keep running") { _, _ -> keepRunning() }
            .setNegativeButton("Quit without saving") { _, _ -> Thread(::quit, "FrondQuit").start() }
            .setCancelable(false)
            .show()
    }

    // Back to the running machine after a failed save: the bar, the keyboard button and the Palm's
    // focus as leave() found them.
    private fun keepRunning() {
        leaving = false
        savingNote?.visibility = View.GONE
        layoutBar()
        shownBeforeLeave?.let { (bar, keyboard) ->
            barView?.visibility = bar
            keyboardButton?.visibility = keyboard
        }
        shownBeforeLeave = null
        if (hasWindowFocus()) SDLActivity.nativeFocusChanged(true)
    }

    private var replacement: AlertDialog? = null

    // Only the install worker waits. Closing the activity cancels its question.
    private fun confirmApplication(name: String): Boolean {
        val answer = java.util.concurrent.CompletableFuture<Boolean>()
        runOnUiThread {
            if (destroyed || leaving || isFinishing || replacement != null) answer.complete(false)
            else replacement = AlertDialog.Builder(this)
                .setTitle("Replace $name?")
                .setPositiveButton("Replace") { _, _ -> answer.complete(true) }
                .setNegativeButton("Cancel", null)
                .setOnDismissListener { replacement = null; answer.complete(false) }
                .show()
        }
        return answer.get()
    }

    override fun onDestroy() {
        replacement?.dismiss()
        // Android recreates the activity for a change the manifest doesn't take. SDL would quit the
        // core, and a second core can't start in this process, so save the session and end the
        // process instead; the next start loads the save.
        destroyed = true
        palmNetRequests.cancel()
        battery.stop()
        zodiacMidi?.close()
        rumble?.stop()
        menuModel?.printSources?.forEach(PrintJobs::close)
        menuModel?.closeIpaqPrint()
        stopCameraFeed()
        menuModel?.pcLink?.dispose()
        barOwner?.destroy()
        inputListener?.let { inputDevices?.unregisterInputDeviceListener(it) }
        inputListener = null
        if (!isFinishing && !leaving) {
            if (waitingForGdb) {
                // Nothing has run since the session loaded, so there's nothing to save.
                Log.w(TAG, "recreated by Android while waiting for gdb")
                Process.killProcess(Process.myPid())
            }
            // Ends a gdb session holding the Palm stopped, so the save below gets an answer.
            if (debugPort != null) Thread(::stopDebugLink, "FrondDebugger").apply { start(); join(2_000) }
            sessionPath?.let { path ->
                val reply = synchronized(saveLock) {
                    releaseInput()
                    link.request("save", path, timeoutSeconds = 20)
                }
                if (reply.ok) savedMachine()
                Log.w(TAG, "recreated by Android, saved: ${reply.code} ${reply.message}")
            }
            Process.killProcess(Process.myPid())
        }
        super.onDestroy()
        // A core that stopped by itself, before anyone asked it to quit, failed to start or crashed.
        if (isFinishing && !quitSent) {
            File(filesDir, START_ERROR).writeText(
                startRefused ?: if (link.connectedOnce) "The emulator stopped unexpectedly. The emulator log has the details."
                else CoreLog.refusal(CoreLog.read(this)) ?: "The emulator couldn't start this session.",
            )
        }
        if (running === this) running = null
        // Nothing has the card out for the file view once the machine has stopped.
        if (isFinishing) SdCard.editing = null
        // The core has quit after a good final save: a linked card goes back to Cards.
        if (isFinishing && quitSent && finalSaveOk && runLock != null && (!launchDevice().runs68k || launchDevice().linkedCards)) {
            machineFolder()?.let { folder ->
                try {
                    Cards.releaseAtClose(Sessions.folder(this), folder)?.let { Log.w(TAG, "card release: $it") }
                } catch (e: Exception) {
                    Log.e(TAG, "card release: ${e.message}")
                }
            }
        }
        HostDns.stop(applicationContext)
        IrLink.stop()
        SerialLink.stop()
        UsbLink.stop()
        stopDebugLink()
        try { debugReservation?.close() } catch (_: Exception) {}
        BluetoothLink.stop()
        link.close()
        // Native statics in the core don't reset between runs, so the process ends with the activity.
        if (isFinishing) Process.killProcess(Process.myPid())
    }

    // The control link, for the menu's model in this process.
    val control: ControlLink get() = link
    val session: String? get() = sessionPath

    companion object {
        // The emulator in this process, if it's up.
        @Volatile var running: FrondActivity? = null
        // The running machine's .run.lock, held until the process ends.
        @Volatile private var runLock: Cards.RunLock? = null
        const val TAG = "Frond"
        private const val HINTS = "hints"
        private const val BACK_HINT = "backShowsBar"
        const val EXTRA_SESSION = "session"
        private const val REQUEST_MICROPHONE = 41
        private const val REQUEST_LOCAL_NETWORK = 43
        private const val REQUEST_CAMERA = 44
        private const val STATE_CAMERA_PERMISSION = "cameraPermission"
        private const val STATE_CAMERA_GRANTED = "cameraGranted"
        private const val REQUEST_SAVE_COPY = 42
        const val EXTRA_DEVICE = "device"
        const val EXTRA_NOR = "nor"
        const val EXTRA_NAND = "nand"
        // A MidiManager device id for the Zodiac's music (int), until the machine settings choose one.
        // A new machine's cards per slot (ids, "" for none), put in once it runs.
        const val EXTRA_START_CARDS = "start-cards"
        // Written when the core stops without being asked; HomeActivity shows it once.
        const val START_ERROR = "start-error.txt"
        // Around the device and behind the system bars, the dark end of the TX button bar art.
        const val BACKGROUND_HEX = "0B0C11"
        val BACKGROUND = Color.rgb(0x0B, 0x0C, 0x11)
    }
}
