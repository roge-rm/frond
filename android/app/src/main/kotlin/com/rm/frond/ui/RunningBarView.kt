package com.rm.frond.ui

import android.widget.Toast
import androidx.compose.foundation.background
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import kotlinx.coroutines.delay
import androidx.compose.material3.SnackbarHostState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.rm.frond.R
import com.rm.frond.BarMode
import com.rm.frond.Device
import com.rm.frond.NetRelay
import com.rm.frond.RunningModel
import com.rm.frond.RunningBar
import com.rm.frond.RunningMenu
import com.rm.frond.RunningSheets
import com.rm.frond.SdCard
import com.rm.frond.Session
import com.rm.frond.SyncMatch
import com.rm.frond.SyncProtocol
import com.rm.frond.supportsNetworkHotSync

// What the bar shows. The activity owns one and changes it on the UI thread.
class RunningBarState {
    var shown by mutableStateOf(true)
    var mode by mutableStateOf(BarMode.AUTO_HIDE)
    var portrait by mutableStateOf(true)
    // Counts touches on the bar, so Auto-hide waits from the last one.
    var touches by mutableStateOf(0)
    var name by mutableStateOf("")
    var subtitle by mutableStateOf("")
    var sound by mutableStateOf(true)
    var soundKey by mutableStateOf(false)
    var powerKey by mutableStateOf(false)
    var recordKey by mutableStateOf(false)
    // The record key is down, from a hold or from a TalkBack click.
    var recording by mutableStateOf(false)
    var keyboardKey by mutableStateOf(false)
    var menuOpen by mutableStateOf(false)
    // The touch controls are hidden (Touch controls in the menu).
    var touchHidden by mutableStateOf(false)
    // Bar buttons that don't fit the width and are listed in More instead.
    var overflow: List<BarOption> = emptyList()
    // The device and model behind the menu; null until the firmware is resolved.
    var device by mutableStateOf<Device?>(null)
    var model by mutableStateOf<RunningModel?>(null)
    // The confirm or chooser dialog open over the Palm: RESET, HARD_RESET or NETWORK.
    var dialog by mutableStateOf<RunningMenu.Id?>(null)
    // The sheet open over the Palm, if any.
    var sheet by mutableStateOf<RunningSheets.Sheet?>(null)
    // The controls editor behind the Controls sheet.
    var controls by mutableStateOf<ControlsEditor?>(null)
    internal var syncProtocol by mutableStateOf<SyncProtocol?>(null)
    // The bar's sync button: off on a device that only syncs over infrared, started from the guest.
    internal var syncButton by mutableStateOf(false)
    internal var syncMachine by mutableStateOf<String?>(null)
    internal var syncStatus by mutableStateOf<String?>(null)
    internal var syncStarting by mutableStateOf(false)
    internal var syncRunning by mutableStateOf(false)
    internal var syncRefresh by mutableStateOf(0)
    internal var syncManager by mutableStateOf(false)
    internal var syncSettings by mutableStateOf(false)
    internal var syncAssignment by mutableStateOf(false)
    internal var match by mutableStateOf<SyncMatch?>(null)
    // The core's ActiveSync partnership question is open and not yet answered.
    internal var partnershipQuestion by mutableStateOf(false)
}

// An optional bar button; `rank` is how late it goes into More (lowest first).
class BarOption(val label: String, val rank: Int, val enabled: Boolean, val onClick: () -> Unit, val icon: @Composable () -> Unit)

class RunningBarActions(
    val back: () -> Unit,
    val toggleSound: () -> Unit,
    val power: () -> Unit,
    // The Record button went down (true) or was let go (false).
    val record: (Boolean) -> Unit,
    val keyboard: () -> Unit,
    val show: () -> Unit,
    val hide: () -> Unit,
    val autoHide: () -> Unit,
    val openMenu: () -> Unit,
    val menuRow: (RunningMenu.Id) -> Unit,
    val openSheet: (RunningSheets.Sheet) -> Unit,
    val closeSheet: () -> Unit,
    val filesOpen: (Boolean) -> Unit,
    val startSync: () -> Unit,
    val syncMachines: () -> List<Session>,
    val browsePhoneFiles: (String) -> Unit,
    val answerMatch: (String, String) -> Unit,
    // true sets up an ActiveSync partnership, false connects as a guest.
    val answerPartnership: (Boolean) -> Unit,
)

@Composable
fun RunningBarView(state: RunningBarState, actions: RunningBarActions) {
    FrondTheme(dark = true) {
        val menuOpen = state.menuOpen
        val pcLinkOpen = state.model?.pcLink != null
        val overlayOpen = state.sheet != null || pcLinkOpen
        val dialogOpen = state.dialog != null || state.syncManager || state.syncSettings || state.syncAssignment || state.partnershipQuestion || state.match != null ||
            state.model?.let { it.busy != null || it.path != null || it.log != null } == true
        if (RunningBar.autoHides(state.mode, state.shown, menuOpen, overlayOpen, dialogOpen)) {
            LaunchedEffect(state.touches, menuOpen, overlayOpen, dialogOpen) {
                delay(RunningBar.AUTO_HIDE_MS)
                actions.autoHide()
            }
        }
        Box(if (overlayOpen) Modifier.fillMaxSize() else Modifier) {
            if (!pcLinkOpen) {
                if (state.shown) Bar(state, actions) else Handle(actions, Modifier.align(Alignment.TopCenter))
                state.sheet?.let { SheetLayer(it, state, actions) }
                val printers = state.model?.printSources.orEmpty()
                if (printers.isNotEmpty()) PrinterPrompt(printers, if (state.shown) RunningBar.heightDp(state.portrait).dp else 24.dp) {
                    actions.openSheet(RunningSheets.Sheet.CONNECTIONS)
                }
            }
            // Keep window focus while PC Link uses the running guest.
            state.model?.takeIf { it.device.zaurus || it.device.a300 || it.device.id == "casio-be300" }?.let { ZaurusPcLinkScreen(it) }
        }
        MenuDialogs(state, actions)
        state.match?.let { match ->
            androidx.compose.runtime.key(match.id) {
                MatchDialog(match) { actions.answerMatch(match.id, it) }
            }
        }
    }
}

@Composable
private fun Bar(state: RunningBarState, actions: RunningBarActions) {
    val button = 48.dp
    val bigFont = LocalDensity.current.fontScale > 1.3f
    Surface(
        Modifier.fillMaxWidth().heightIn(min = RunningBar.heightDp(state.portrait).dp).pointerInput(Unit) {
            // Counts every touch on the bar without taking it from the buttons.
            awaitPointerEventScope {
                while (true) {
                    val event = awaitPointerEvent(PointerEventPass.Initial)
                    if (event.changes.any { it.pressed }) state.touches++
                }
            }
        },
        color = MaterialTheme.colorScheme.surfaceContainer,
    ) {
        BoxWithConstraints { val barWidth = maxWidth
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            BarButton(actions.back, button) { Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back") }
            Column(Modifier.weight(1f)) {
                Text(state.name, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                if (!bigFont) Text(state.syncStatus ?: state.subtitle, style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
            val device = state.device
            val syncProtocol = state.syncProtocol?.takeIf { state.syncButton }
            if (syncProtocol != null) LaunchedEffect(state.model) { state.model?.readCradle() }
            if (syncProtocol == SyncProtocol.MAGIC_CAP) LaunchedEffect(state.model) { state.model?.magicCapCommand("magiccap-package") }
            val syncEnabled = !state.syncStarting && !state.syncRunning && state.model?.busy == null && state.model?.outOfCradle != true &&
                (syncProtocol != SyncProtocol.MAGIC_CAP || state.model?.magicCapPackage == true)
            // The optional buttons in bar order, with how soon each goes into More when the bar is too narrow (lowest first).
            val options = buildList {
                if (state.keyboardKey) add(BarOption("Keyboard", 3, true, actions.keyboard) { Icon(painterResource(R.drawable.ic_keyboard), contentDescription = "Keyboard") })
                if (device != null) for (sheet in RunningSheets.barSheets(device)) when (sheet) {
                    RunningSheets.Sheet.APPLICATIONS -> add(BarOption("Applications", 6, true, { actions.openSheet(sheet) }) { Icon(painterResource(R.drawable.ic_apps), contentDescription = "Applications") })
                    RunningSheets.Sheet.CARD -> add(BarOption("Storage", 5, true, { actions.openSheet(sheet) }) {
                        val model = state.model
                        val icon = if (!device.cardSupported && !device.compactFlash) RunningSheets.CardIcon.IN
                        // Slot 1, or slot 2 when slot 1 is empty and slot 2 has a card.
                        else if (model != null && model.twoSlots && model.state == SdCard.State.NONE &&
                            (model.secondState == SdCard.State.INSERTED || model.secondState == SdCard.State.EJECTED))
                            RunningSheets.cardIcon(model.secondState, false)
                        else RunningSheets.cardIcon(model?.state ?: SdCard.State.UNKNOWN, model?.slotShown?.linked != null)
                        Icon(painterResource(cardIconRes(icon)), contentDescription = "Storage")
                    })
                    else -> Unit
                }
                val dock = state.model?.takeIf { it.newtonDockBusy }
                val nokiaLink = state.model?.takeIf { it.nokiaPcBackupBusy || it.nokiaPcRestoreBusy }
                if (dock != null) add(BarOption("Cancel Newton Dock", 7, !dock.cancellingFiles, dock::cancelFiles) {
                    Icon(Icons.Filled.Close, contentDescription = "Cancel Newton Dock")
                })
                else if (nokiaLink != null) {
                    val label = if (nokiaLink.nokiaPcRestoreBusy) "Cancel Nokia restore" else "Cancel Nokia backup"
                    add(BarOption(label, 7, nokiaLink.canCancelFiles && !nokiaLink.cancellingFiles,
                        nokiaLink::cancelFiles) {
                        Icon(Icons.Filled.Close, contentDescription = label)
                    })
                }
                else if (device?.os == "newton-os" && !device.newtonDock) add(BarOption("Sync", 2, false, {}) {
                    Icon(painterResource(R.drawable.ic_hotsync), contentDescription = device.newtonDockReason)
                })
                else if (syncProtocol != null) add(BarOption(syncProtocol.label, 2, syncEnabled, actions.startSync) {
                    Icon(painterResource(if (syncProtocol == SyncProtocol.ACTIVE_SYNC) R.drawable.ic_activesync else R.drawable.ic_hotsync), contentDescription = syncProtocol.label)
                })
                if (state.soundKey) add(BarOption(if (state.sound) "Mute" else "Unmute", 1, true, actions.toggleSound) {
                    Icon(painterResource(if (state.sound) R.drawable.ic_volume_up else R.drawable.ic_volume_off), contentDescription = if (state.sound) "Mute" else "Unmute")
                })
                if (device != null && device.rotates) add(BarOption("Rotate", 0, true, { state.model?.rotate() }) {
                    Icon(painterResource(R.drawable.ic_rotate_device), contentDescription = "Rotate")
                })
                if (state.powerKey) add(BarOption("Power", 4, true, actions.power) { Icon(painterResource(R.drawable.ic_power), contentDescription = "Power") })
            }
            val moved = RunningBar.overflow(options.map { it.rank }, RunningBar.barSlots(barWidth.value.toInt(), if (state.recordKey) 1 else 0))
            state.overflow = options.filterIndexed { i, _ -> i in moved }
            options.forEachIndexed { i, option ->
                if (i !in moved) BarButton(option.onClick, button, option.enabled, option.icon)
            }
            // Switch access and TalkBack can't hold, so a click on the button toggles recording.
            if (state.recordKey) IconButton({}, Modifier.size(button).semantics(mergeDescendants = true) {
                onClick(label = if (state.recording) "Stop recording" else "Record") {
                    state.recording = !state.recording
                    actions.record(state.recording)
                    true
                }
            }.pointerInput(Unit) {
                // Held down to record: the key is down for as long as the finger is.
                awaitEachGesture {
                    awaitFirstDown(requireUnconsumed = false)
                    state.recording = true
                    actions.record(true)
                    try {
                        do { val event = awaitPointerEvent() } while (event.changes.any { it.pressed })
                    } finally {
                        state.recording = false
                        actions.record(false)
                    }
                }
            }) { Icon(painterResource(R.drawable.ic_mic), contentDescription = "Record") }
            Box {
                BarButton(actions.openMenu, button) { Icon(Icons.Default.MoreVert, contentDescription = "More") }
                Menu(state, actions)
            }
        }
        }
    }
}

@Composable
private fun BarButton(onClick: () -> Unit, size: Dp, enabled: Boolean = true, content: @Composable () -> Unit) =
    IconButton(onClick, Modifier.size(size), enabled = enabled, content = content)

@Composable
private fun Menu(state: RunningBarState, actions: RunningBarActions) {
    val device = state.device ?: return
    val model = state.model ?: return
    val rows = RunningMenu.rows(device, RunningMenu.State(
        hold = model.hold, keyboard = model.keyboard, phonePowered = model.phone?.powered, beamOff = !model.beam.active,
        gamepad = model.gamepad, microphone = model.microphone, network = model.network, busy = model.busy != null,
        zaurusUsbCable = model.zaurusUsbCable, zaurusUsbDriveAttached = model.zaurusUsbDriveAttached,
        zaurusUpdateMode = model.zaurusUpdateMode, touchHidden = state.touchHidden,
    ))
    // The menu opens below the screen's top margin, so the full height would put its last row off the bottom.
    val menuHeight = (LocalConfiguration.current.screenHeightDp - 96).coerceAtLeast(96).dp
    DropdownMenu(state.menuOpen, { state.menuOpen = false }, Modifier.heightIn(max = menuHeight)) {
        for (option in state.overflow) DropdownMenuItem(text = { Text(option.label) }, enabled = option.enabled,
            onClick = { state.menuOpen = false; option.onClick() })
        if (state.overflow.isNotEmpty()) HorizontalDivider()
        var group = rows.first().group
        for (row in rows) {
            if (row.group != group) { HorizontalDivider(); group = row.group }
            DropdownMenuItem(
                text = {
                    Column {
                        Text(row.label, color = if (row.destructive) MaterialTheme.colorScheme.error else Color.Unspecified)
                        if (!row.enabled) row.note?.let { Text(it, style = MaterialTheme.typography.bodySmall) }
                    }
                },
                trailingIcon = row.value?.let { value ->
                    { Text(value, style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.onSurfaceVariant) }
                },
                enabled = row.enabled,
                onClick = {
                    state.menuOpen = false
                    when (row.id) {
                        RunningMenu.Id.RESET, RunningMenu.Id.UPDATE_MODE, RunningMenu.Id.HARD_RESET, RunningMenu.Id.NETWORK, RunningMenu.Id.WIFI_SECURITY -> state.dialog = row.id
                        else -> actions.menuRow(row.id)
                    }
                },
            )
        }
    }
}

// Dialogs from the menu. They show whether the bar or its handle is up.
@Composable
private fun MenuDialogs(state: RunningBarState, actions: RunningBarActions) {
    val device = state.device ?: return
    val model = state.model ?: return
    if (state.syncManager) {
        val machines = remember { actions.syncMachines() }
        Dialog({ state.syncManager = false }, DialogProperties(usePlatformDefaultWidth = false)) {
            Surface(Modifier.fillMaxSize()) {
                val start: (() -> Unit)? = if (state.syncButton &&
                    !state.syncStarting && !state.syncRunning && model.busy == null) {
                    {
                        state.syncManager = false
                        actions.startSync()
                    }
                } else null
                SyncManagerScreen(machines, refresh = state.syncRefresh, protocol = state.syncProtocol, onSync = start,
                    phoneMachine = state.syncMachine, onBrowsePhone = if (device.nokiaS80 && start == null) null else { folder ->
                        // The profile folder lookup can finish after a phone sync starts.
                        if (!device.nokiaS80 || (!state.syncStarting && !state.syncRunning && model.busy == null)) {
                            state.syncManager = false
                            actions.browsePhoneFiles(folder)
                        }
                    }) {
                    state.syncManager = false
                }
            }
        }
    }
    state.syncMachine?.let { machine ->
        if (state.syncAssignment) SyncDeviceDialog(machine, onClose = { state.syncAssignment = false }, start = actions.startSync, protocol = state.syncProtocol)
        if (state.syncSettings) SyncDeviceDialog(machine, onClose = { state.syncSettings = false },
            protocol = state.syncProtocol, networkHotSync = model.device.supportsNetworkHotSync(),
            hasContacts = model.device.psionContacts, machineTransport = model.device.deviceEmulator)
    }
    // Back connects as a guest, as cancelling desktop ActiveSync's setup did; a tap outside does nothing.
    if (state.partnershipQuestion) AlertDialog(
        onDismissRequest = { actions.answerPartnership(false) },
        properties = DialogProperties(dismissOnClickOutside = false),
        title = { Text("ActiveSync") },
        text = { Text("Set up an ActiveSync partnership with this device?") },
        confirmButton = { TextButton(onClick = { actions.answerPartnership(true) }) { Text("Set up") } },
        dismissButton = { TextButton(onClick = { actions.answerPartnership(false) }) { Text("Connect as guest") } },
    )
    if (!model.newtonDockBusy && !model.nokiaPcBackupBusy && !model.nokiaPcRestoreBusy) BusyDialog(model)
    AlertBox(model)
    CardPickerDialogs(model)
    if (model.path != null) {
        val snackbar = remember { SnackbarHostState() }
        // The file view covers the Palm; the core stays quiet while a Memory Stick is open.
        DisposableEffect(Unit) {
            actions.filesOpen(true)
            onDispose { actions.filesOpen(false) }
        }
        Dialog({ if (model.path == "/") model.leaveFiles() else model.up() }, DialogProperties(usePlatformDefaultWidth = false)) {
            Surface(Modifier.fillMaxSize()) { CardFilesScreen(model, snackbar) }
        }
    }
    LaunchedEffect(model.path != null) { if (model.path != null) actions.closeSheet() }
    model.internal?.let { files ->
        val snackbar = remember { SnackbarHostState() }
        Dialog({ files.leaveFiles() }, DialogProperties(usePlatformDefaultWidth = false)) {
            Surface(Modifier.fillMaxSize()) { CardFilesScreen(files, snackbar) }
        }
        files.alert?.let { (title, text) ->
            AlertDialog(onDismissRequest = { files.alert = null }, title = { Text(title) }, text = { Text(text) },
                confirmButton = { TextButton(onClick = { files.alert = null }) { Text("OK") } })
        }
        val context = LocalContext.current
        LaunchedEffect(files.note) {
            files.note?.let {
                Toast.makeText(context, it, Toast.LENGTH_SHORT).show()
                files.note = null
            }
        }
    }
    LaunchedEffect(model.internal != null) { if (model.internal != null) actions.closeSheet() }
    model.phoneJobs?.let { PhoneDialogs(it, model.busy != null, state) }
    model.psion?.let { files ->
        if (files.path != null) {
            val snackbar = remember { SnackbarHostState() }
            Dialog({ if (files.path == "/") files.leaveFiles() else files.up() }, DialogProperties(usePlatformDefaultWidth = false)) {
                Surface(Modifier.fillMaxSize()) { CardFilesScreen(files, snackbar) }
            }
        }
        files.alert?.let { (title, text) ->
            AlertDialog(onDismissRequest = { files.alert = null }, title = { Text(title) }, text = { Text(text) },
                confirmButton = { TextButton(onClick = { files.alert = null }) { Text("OK") } })
        }
        val context = LocalContext.current
        LaunchedEffect(files.note) {
            files.note?.let {
                Toast.makeText(context, it, Toast.LENGTH_SHORT).show()
                files.note = null
            }
        }
        LaunchedEffect(files.path != null) { if (files.path != null) actions.closeSheet() }
    }
    val context = LocalContext.current
    LaunchedEffect(model.note) {
        model.note?.let {
            Toast.makeText(context, it, Toast.LENGTH_SHORT).show()
            model.note = null
        }
    }
    when (state.dialog) {
        RunningMenu.Id.RESET -> ResetDialog(device, { state.dialog = null }) { state.dialog = null; model.reset() }
        RunningMenu.Id.UPDATE_MODE -> UpdateModeDialog(device, { state.dialog = null }) { state.dialog = null; model.startUpdateMode() }
        RunningMenu.Id.HARD_RESET -> HardResetDialog(device, { state.dialog = null }) { saveFirst ->
            state.dialog = null
            model.hardReset(saveFirst)
        }
        RunningMenu.Id.NETWORK, RunningMenu.Id.WIFI_SECURITY -> NetworkDialog(
            model.network, device.networkModes, { state.dialog = null },
            model.settings.wifiSecurity, device,
            { state.dialog = null; model.changeWifiSecurity(it) },
        ) { mode ->
            state.dialog = null
            model.changeNetwork(mode)
        }
        else -> Unit
    }
    model.log?.let { log ->
        Dialog({ model.log = null }, DialogProperties(usePlatformDefaultWidth = false)) {
            Surface(Modifier.fillMaxSize()) { LogScreen(log, onClose = { model.log = null }) }
        }
    }
}

// A small tab at the top edge; a tap or a swipe down brings the bar back. The touch area is bigger than
// the tab, and any finger lift on it counts as a tap however far the finger slid.
@Composable
private fun Handle(actions: RunningBarActions, modifier: Modifier = Modifier) {
    Box(
        modifier.width(RunningBar.HANDLE_TOUCH_WIDTH_DP.dp).height(RunningBar.HANDLE_TOUCH_HEIGHT_DP.dp)
            .semantics { contentDescription = "Show bar"; onClick { actions.show(); true } }
            .pointerInput(Unit) {
                awaitEachGesture {
                    awaitFirstDown(requireUnconsumed = false)
                    while (true) {
                        val change = awaitPointerEvent().changes.firstOrNull() ?: break
                        if (!change.pressed) { actions.show(); break }
                    }
                }
            },
        contentAlignment = Alignment.TopCenter,
    ) {
        Box(
            Modifier.width(72.dp).height(20.dp)
                .background(MaterialTheme.colorScheme.surfaceContainer.copy(alpha = 0.8f), RoundedCornerShape(bottomStart = 10.dp, bottomEnd = 10.dp)),
            contentAlignment = Alignment.Center,
        ) {
            Box(Modifier.width(28.dp).height(3.dp).background(MaterialTheme.colorScheme.onSurfaceVariant, RoundedCornerShape(2.dp)))
        }
    }
}

@Composable
private fun MatchDialog(match: SyncMatch, answer: (String) -> Unit) {
    Dialog({ answer("defer") }, DialogProperties(dismissOnClickOutside = false)) {
        Surface(shape = MaterialTheme.shapes.large) {
            Column(Modifier.verticalScroll(rememberScrollState()).padding(16.dp)) {
                Text("Possible match in ${match.kind}", style = MaterialTheme.typography.titleLarge)
                ComparisonFields(match.fields, "Handheld", "Computer")
                for ((choice, label) in listOf("handheld" to "Use handheld", "computer" to "Use computer",
                        "both" to "Keep both", "defer" to "Decide later")) {
                    if (choice == "defer" || choice in match.allowed)
                        TextButton({ answer(choice) }, Modifier.fillMaxWidth()) { Text(label) }
                }
            }
        }
    }
}

@Composable
internal fun ComparisonFields(fields: List<SyncMatch.Field>, left: String, right: String) {
    Row(Modifier.fillMaxWidth().padding(vertical = 8.dp)) {
        Text(left, Modifier.weight(1f), fontWeight = FontWeight.Bold)
        Text(right, Modifier.weight(1f), fontWeight = FontWeight.Bold)
    }
    fields.forEach { field ->
        val weight = if (field.differs) FontWeight.Bold else FontWeight.Normal
        val colour = if (field.differs) MaterialTheme.colorScheme.primaryContainer else Color.Transparent
        Column(Modifier.fillMaxWidth().background(colour).padding(4.dp)) {
            Text(field.key, style = MaterialTheme.typography.labelMedium, fontWeight = weight)
            Row {
                Text(field.device ?: "(missing)", Modifier.weight(1f).padding(end = 4.dp), fontWeight = weight)
                Text(field.computer ?: "(missing)", Modifier.weight(1f), fontWeight = weight)
            }
        }
        HorizontalDivider()
    }
}
