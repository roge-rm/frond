package com.rm.frond.ui

import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.PlainTooltip
import androidx.compose.material3.TooltipBox
import androidx.compose.material3.TooltipDefaults
import androidx.compose.material3.rememberTooltipState
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.semantics
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.draw.alpha
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import kotlinx.coroutines.delay
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlin.math.roundToInt
import com.rm.frond.BatteryInfo
import com.rm.frond.BeamMode
import com.rm.frond.Device
import com.rm.frond.RunningMenu
import com.rm.frond.FrondActivity
import com.rm.frond.InfraredChoice
import com.rm.frond.MessagingCentre
import com.rm.frond.NetRelay
import com.rm.frond.Peripherals
import com.rm.frond.PsionFiles
import com.rm.frond.RunningModel
import com.rm.frond.HostSensors
import com.rm.frond.R
import com.rm.frond.RunningBar
import com.rm.frond.RunningSheets
import com.rm.frond.RunningSheets.AppAction
import com.rm.frond.RunningSheets.AudioRow
import com.rm.frond.RunningSheets.CardRow
import com.rm.frond.RunningSheets.ConnRow
import com.rm.frond.RunningSheets.DisplayRow
import com.rm.frond.RunningSheets.InternalRow
import com.rm.frond.RunningSheets.Sheet
import com.rm.frond.RunningSheets.ZaurusUsbMode
import com.rm.frond.SdCard
import com.rm.frond.SpringboardLocation
import com.rm.frond.UsbLink
import com.rm.frond.wholeDensity
import com.rm.frond.shownWindowScale
import androidx.compose.ui.platform.LocalDensity

private val Faded @Composable get() = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.38f)

// The dimmed scrim and a bottom sheet (side sheet in landscape) over the Palm. A tap on the scrim closes the sheet and goes no further.
@Composable
fun BoxScope.SheetLayer(sheet: Sheet, state: RunningBarState, actions: RunningBarActions) {
    val device = state.device ?: return
    val model = state.model ?: return
    androidx.compose.foundation.layout.Box(
        Modifier.fillMaxSize().background(Color.Black.copy(alpha = 0.45f)).pointerInput(Unit) { detectTapGestures { actions.closeSheet() } },
    )
    val side = RunningBar.sideSheet(state.portrait)
    BoxWithConstraints(Modifier.fillMaxSize(), contentAlignment = if (side) Alignment.CenterEnd else Alignment.BottomCenter) {
        val shape = if (side) RoundedCornerShape(topStart = 16.dp, bottomStart = 16.dp) else RoundedCornerShape(topStart = 16.dp, topEnd = 16.dp)
        val size = if (side) Modifier.width(RunningBar.sideSheetWidthDp(maxWidth.value.toInt()).dp).fillMaxHeight()
        else Modifier.fillMaxWidth().heightIn(max = maxHeight * 0.65f)
        Surface(size.pointerInput(Unit) { detectTapGestures { } }, shape = shape, color = MaterialTheme.colorScheme.surfaceContainer) {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                Text(RunningSheets.title(sheet, device), style = MaterialTheme.typography.titleMedium,
                    modifier = Modifier.padding(horizontal = 16.dp, vertical = 12.dp))
                when (sheet) {
                    Sheet.APPLICATIONS -> ApplicationsSheet(model, state, actions)
                    Sheet.CARD -> CardSheet(model, state, actions)
                    Sheet.DISPLAY -> DisplaySheet(model, state, actions)
                    Sheet.CONNECTIONS -> ConnectionsSheet(model, state, actions)
                    Sheet.CONTROLS -> state.controls?.let { ControlsSheet(it) }
                }
            }
        }
    }
}

@Composable
private fun ApplicationsSheet(model: RunningModel, state: RunningBarState, actions: RunningBarActions) {
    if (model.device.os == "newton-os") {
        val install = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri != null) { actions.closeSheet(); model.newtonDock("install", uri) }
        }
        if (model.newtonDockBusy) SheetAction("Cancel Newton Dock") { model.cancelFiles() }
        else {
            NewtonGuestRow(model, "Install…", "install") { install.launch(arrayOf("*/*")) }
            NewtonGuestRow(model, "List installed packages", "applications") {
                actions.closeSheet()
                model.newtonDock("applications")
            }
            NewtonGuestRow(model, "Launch", "launch") {}
            NewtonGuestRow(model, "Delete", "remove") {}
        }
        return
    }
    if (model.hasMagicCapLink) { MagicCapApplications(model); return }
    if (model.device.zaurus) { ZaurusApplications(model); return }
    model.psion?.let { PsionApplications(it); return }
    model.phoneJobs?.let { phone ->
        val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris ->
            if (uris.isNotEmpty()) {
                actions.closeSheet()
                phone.machine = state.syncMachine
                phone.install(uris)
            }
        }
        SheetAction("Install…", enabled = model.busy == null) { pick.launch(arrayOf("*/*")) }
        return
    }
    if (model.device.epoc) return
    if (model.device.nokiaN8x0 || model.device.nokiaN900) {
        val maemo = if (model.device.nokiaN900) "Fremantle" else "Diablo"
        UnavailableRow("Install…", "Use ${maemo}’s Application manager.")
        return
    }
    if (!model.device.palmOs) { WindowsCeApplications(model); return }
    if (!RunningSheets.palmApplications(model.device)) {
        UnavailableRow("Install…", Device.UNSUPPORTED_REASON)
        UnavailableRow("Export all…", Device.UNSUPPORTED_REASON)
        UnavailableRow("Other databases…", Device.UNSUPPORTED_REASON)
        return
    }
    // While the list says the Palm is asleep, ask again every 2 s (a plain list never wakes it).
    LaunchedEffect(Unit) {
        model.loadApps()
        while (true) {
            delay(2000)
            if (model.retrySleepingList && model.busy == null) model.loadApps(retry = true)
        }
    }
    var exportName by rememberSaveable { mutableStateOf<String?>(null) }
    var deleting by remember { mutableStateOf<com.rm.frond.PalmDatabases.Info?>(null) }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris -> model.install(uris) }
    val save = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        if (uri != null) model.export(uri, exportName)
    }
    Row(Modifier.padding(horizontal = 8.dp)) {
        TextButton(onClick = { pick.launch(arrayOf("*/*")) }) { Text("Install…") }
        TextButton(onClick = { exportName = null; save.launch("Palm databases.zip") }) { Text("Export all…") }
        TextButton(onClick = { model.askName("other") }) { Text("Other databases…") }
    }
    val apps = model.apps
    if (apps == null) Progress()
    else if (apps.isEmpty()) EmptyNote(model.appsNote ?: "No applications")
    for (app in apps.orEmpty()) {
        ListItem(
            headlineContent = { Text(app.name, maxLines = 1, overflow = TextOverflow.Ellipsis) },
            trailingContent = {
                Row {
                    for (action in RunningSheets.appActions) when (action) {
                        AppAction.LAUNCH -> IconButton({ actions.closeSheet(); model.launch(app.name) }) {
                            Icon(Icons.Default.PlayArrow, contentDescription = "Launch ${app.name}")
                        }
                        AppAction.EXPORT -> IconButton({ exportName = app.name; save.launch("${app.name}.zip") }) {
                            Icon(painterResource(R.drawable.ic_export), contentDescription = "Export ${app.name}")
                        }
                        AppAction.DELETE -> IconButton({ deleting = app }) {
                            Icon(Icons.Default.Delete, contentDescription = "Delete ${app.name}")
                        }
                    }
                }
            },
            colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
        )
    }
    deleting?.let { app ->
        AlertDialog(
            onDismissRequest = { deleting = null },
            title = { Text("Delete ${app.name}?") },
            text = {
                Text(when {
                    app.token == null -> "Its data goes too."
                    app.related.isEmpty() -> "Only this application will be deleted."
                    else -> "Also delete:\n" + app.related.joinToString("\n")
                }, Modifier.verticalScroll(rememberScrollState()))
            },
            confirmButton = { TextButton(onClick = { deleting = null; model.delete(app) }) { Text("Delete", color = MaterialTheme.colorScheme.error) } },
            dismissButton = { TextButton(onClick = { deleting = null }) { Text("Cancel") } },
        )
    }
    if (model.naming == "other") {
        OtherDatabaseDialog(
            model,
            onLaunch = { name -> model.naming = null; actions.closeSheet(); model.launch(name) },
            onExport = { name -> model.naming = null; exportName = name; save.launch("$name.zip") },
        )
    }
}

@Composable
private fun ZaurusApplications(model: RunningModel) {
    LaunchedEffect(Unit) { model.readCard() }
    var slot by rememberSaveable { mutableStateOf(0) }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris ->
        model.queueZaurusPackages(uris, slot)
    }
    val ready = (0..1).map { model.stateOf(it) == SdCard.State.EJECTED && model.protectionOf(it) == false }
    for ((n, label) in listOf("SD card", "CompactFlash").withIndex()) {
        SheetAction("Queue IPK on $label…", enabled = ready[n] && model.busy == null) {
            slot = n
            pick.launch(arrayOf("*/*"))
        }
    }
    if (ready.none { it }) EmptyNote("Eject a writable card to queue an IPK.")
}

// A Psion installs .sis files over the dock's PLP link, each in its own checkpoint.
@Composable
private fun PsionApplications(files: PsionFiles) {
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris -> files.install(uris) }
    SheetAction("Install…", enabled = files.busy == null) { pick.launch(arrayOf("*/*")) }
    files.busy?.let { label ->
        EmptyNote(label)
        Progress()
    }
}

// The Revo's C: drive: Files…, Back up… into a new folder and Restore… from one.
@Composable
private fun PsionStorage(model: RunningModel, files: PsionFiles) {
    var confirmRestore by remember { mutableStateOf<android.net.Uri?>(null) }
    val backup = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { tree ->
        if (tree != null) files.backup(tree, RunningSheets.psionBackupName(model.name,
            java.text.SimpleDateFormat("yyyyMMdd-HHmmss", java.util.Locale.US).format(java.util.Date())))
    }
    val restore = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { tree -> confirmRestore = tree }
    Header("C: drive", Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp))
    val free = files.busy == null && model.busy == null
    SheetAction("Files…", R.drawable.ic_folder, enabled = free) { model.openPsion() }
    SheetAction("Back up…", enabled = free) { backup.launch(null) }
    SheetAction("Restore…", enabled = free) { restore.launch(null) }
    if (files.path == null) files.busy?.let { label ->
        EmptyNote(label)
        Progress()
    }
    confirmRestore?.let { tree ->
        AlertDialog(
            onDismissRequest = { confirmRestore = null },
            title = { Text("Restore C:?") },
            text = { Text("The files on C: are replaced with the backup's.") },
            confirmButton = { TextButton(onClick = { confirmRestore = null; files.restore(tree) }) { Text("Restore", color = MaterialTheme.colorScheme.error) } },
            dismissButton = { TextButton(onClick = { confirmRestore = null }) { Text("Cancel") } },
        )
    }
}

// Windows CE installs from the guest card. The iPAQs can read their program lists over ActiveSync.
@Composable
private fun WindowsCeApplications(model: RunningModel) {
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris -> model.install(uris) }
    val pickCab = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.install(listOf(uri))
    }
    Row(Modifier.padding(horizontal = 8.dp)) {
        TextButton(enabled = (model.device.installsToCard || model.device.deviceEmulator || model.device.aximX51v) && model.busy == null, onClick = {
            if (model.device.deviceEmulator || model.device.aximX51v) pickCab.launch(arrayOf("*/*")) else pick.launch(arrayOf("*/*"))
        }) { Text("Install…") }
        if (model.device.rx1950 || model.device.rx5915 || model.device.ipaq210 || model.device.aximX51v) TextButton(
            enabled = !model.readingInstalledPrograms && model.busy == null,
            onClick = model::refreshInstalledPrograms,
        ) { Text("Refresh") }
    }
    if (model.device.rx1950 || model.device.rx5915 || model.device.ipaq210 || model.device.aximX51v) {
        if (model.readingInstalledPrograms) Progress()
        model.installedProgramsNote?.let { EmptyNote(it) }
        for (name in model.installedPrograms) ListItem(
            headlineContent = { Text(name) },
            colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
        )
    } else if (!model.device.deviceEmulator && !model.device.h4350) EmptyNote(RunningMenu.NOT_ON_DEVICE)
}

// Launch or export any RAM database by name, picked from the list or typed.
@Composable
private fun OtherDatabaseDialog(model: RunningModel, onLaunch: (String) -> Unit, onExport: (String) -> Unit) {
    var name by rememberSaveable { mutableStateOf("") }
    val shown = RunningSheets.matching(model.found, name)
    val valid = RunningSheets.validDatabaseName(name)
    AlertDialog(
        onDismissRequest = { model.naming = null },
        title = { Text("Other database") },
        text = {
            Column {
                OutlinedTextField(name, { name = it }, label = { Text("Database name") }, singleLine = true, modifier = Modifier.fillMaxWidth())
                if (model.listing) Progress()
                else if (shown.isEmpty() && model.foundNote != null) EmptyNote(model.foundNote!!)
                else if (shown.isNotEmpty()) {
                    LazyColumn(Modifier.padding(top = 8.dp).heightIn(max = 240.dp)) {
                        items(shown, key = { it.name }) { db ->
                            ListItem(
                                headlineContent = { Text(db.name, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                                supportingContent = { Text(db.creator) },
                                modifier = Modifier.clickableRow { name = db.name },
                                colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
                            )
                        }
                    }
                }
            }
        },
        confirmButton = {
            Row {
                TextButton(enabled = valid, onClick = { onLaunch(name.trim()) }) { Text("Launch") }
                TextButton(enabled = valid, onClick = { onExport(name.trim()) }) { Text("Export…") }
            }
        },
        dismissButton = { TextButton(onClick = { model.naming = null }) { Text("Cancel") } },
    )
}

@Composable
private fun BarcodeRows(model: RunningModel) {
    val ready = model.busy == null && !model.waitingForGdb
    var barcode by remember { mutableStateOf<String?>(null) }
    var scanner by remember { mutableStateOf(false) }
    if (model.device.workabout) SheetAction("Type barcode…", enabled = ready) {
        scanner = false
        barcode = ""
    }
    SheetAction("Scan barcode…", enabled = ready) {
        scanner = true
        barcode = ""
    }
    barcode?.let { value ->
        AlertDialog(
            onDismissRequest = { barcode = null },
            title = { Text("Enter barcode") },
            text = { OutlinedTextField(value, { barcode = it }, singleLine = true, label = { Text("Barcode") }) },
            confirmButton = {
                TextButton(enabled = value.isNotEmpty(), onClick = {
                    barcode = null
                    model.enterBarcode(value, scanner)
                }) { Text("Enter") }
            },
            dismissButton = { TextButton(onClick = { barcode = null }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun SpringboardGpsRows(gps: SpringboardLocation, ready: Boolean, label: String = "GPS", hostLabel: String = "Phone location", offChoice: Boolean = false) {
    var editing by remember { mutableStateOf(false) }
    val ask = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        gps.useHost()
    }
    Header(label, Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp))
    if (offChoice) GpsSourceRow("Off", gps.source == SpringboardLocation.Source.OFF, ready, null) { gps.turnOff() }
    val hostEnabled = ready && gps.hostSupported
    GpsSourceRow(hostLabel, gps.source == SpringboardLocation.Source.HOST, hostEnabled,
        gps.status ?: if (!gps.hostSupported) "Unavailable" else null) {
        if (gps.hasPermission) gps.useHost() else ask.launch(arrayOf(
            android.Manifest.permission.ACCESS_FINE_LOCATION,
            android.Manifest.permission.ACCESS_COARSE_LOCATION,
        ))
    }
    val manual = gps.source == SpringboardLocation.Source.MANUAL
    GpsSourceRow("Manual position…", manual, ready,
        if (manual) "${gps.latitude}, ${gps.longitude}" else null) { editing = true }
    if (editing) {
        var latitude by remember { mutableStateOf(gps.latitude) }
        var longitude by remember { mutableStateOf(gps.longitude) }
        val lat = latitude.trim().toDoubleOrNull()
        val lon = longitude.trim().toDoubleOrNull()
        AlertDialog(
            onDismissRequest = { editing = false },
            title = { Text("Manual position") },
            text = {
                Column {
                    OutlinedTextField(latitude, { latitude = it }, singleLine = true, label = { Text("Latitude") })
                    OutlinedTextField(longitude, { longitude = it }, singleLine = true, label = { Text("Longitude") })
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    if (lat != null && lon != null) {
                        gps.useManual(lat, lon)
                        editing = false
                    }
                }, enabled = ready && lat != null && lat in -90.0..90.0 && lon != null && lon in -180.0..180.0) {
                    Text("Use position")
                }
            },
            dismissButton = { TextButton(onClick = { editing = false }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun GpsSourceRow(title: String, selected: Boolean, enabled: Boolean, status: String?, action: () -> Unit) {
    ListItem(
        headlineContent = { Text(title, color = if (enabled) Color.Unspecified else Faded) },
        supportingContent = status?.let { { Text(it) } },
        leadingContent = { RadioButton(selected = selected, onClick = null, enabled = enabled) },
        colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
        modifier = if (enabled) Modifier.clickableRow(onClick = action) else Modifier.semantics { disabled() },
    )
}

@Composable
private fun MiniJamMmcRows(model: RunningModel, slot: String, fitted: Boolean, ready: Boolean, inserted: Boolean) {
    var discard by remember { mutableStateOf(false) }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.mountMiniJamMmc(slot, uri)
    }
    val save = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri != null) model.exportMiniJamMmc(slot, uri)
    }
    if (fitted) {
        if (inserted) SheetAction("Eject MMC $slot", enabled = ready) { discard = true }
        SheetAction("Export MMC $slot…", enabled = ready) { save.launch("minijam-$slot.img") }
    } else if (inserted) {
        SheetAction("Insert MMC $slot…", enabled = ready) { pick.launch(arrayOf("*/*")) }
    }
    if (discard) {
        AlertDialog(
            onDismissRequest = { discard = false },
            title = { Text("Eject MMC $slot?") },
            text = { Text("This discards the mounted copy. Export it first to keep it.") },
            confirmButton = {
                TextButton(onClick = {
                    discard = false
                    model.ejectMiniJamMmc(slot)
                }, enabled = ready && inserted && fitted) { Text("Eject") }
            },
            dismissButton = { TextButton(onClick = { discard = false }) { Text("Cancel") } },
        )
    }
}

// Storage: the device's own rows, then the Internal group on every device that has one. StorageRows may return early,
// so the Internal group stays out here.
@Composable
private fun CardSheet(model: RunningModel, state: RunningBarState, actions: RunningBarActions) {
    StorageRows(model, actions)
    InternalRows(model, state, actions)
}

@Composable
private fun StorageRows(model: RunningModel, actions: RunningBarActions) {
    if (model.device.newtonCardSlots.isNotEmpty()) {
        LaunchedEffect(model) { model.readNewtonCards() }
        for (slot in 1..model.device.newtonCardSlots.size) key(slot) { NewtonCardRow(model, slot) }
        return
    }
    if (model.device.springboard) {
        LaunchedEffect(model) { model.readSpringboard() }
        var replaceImage by rememberSaveable { mutableStateOf<Uri?>(null) }
        val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri != null) model.attachSpringboard(uri)
        }
        val pickReplacement = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            replaceImage = uri
        }
        val save = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
            if (uri != null) model.exportSpringboard(uri)
        }
        Header("Springboard", Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp))
        val ready = model.busy == null && model.springboardState != null
        if (model.springboardState == "ejected") {
            SheetAction("Replace image…", enabled = ready) { pickReplacement.launch(arrayOf("*/*")) }
        } else {
            SheetAction("Attach image…", enabled = ready && model.springboardState == "none") {
                pick.launch(arrayOf("*/*"))
            }
        }
        replaceImage?.let { uri ->
            AlertDialog(
                onDismissRequest = { replaceImage = null },
                title = { Text("Replace the Springboard module?") },
                text = { Text("This discards the ejected module and its mounted MMC images. Export them first to keep them.") },
                confirmButton = {
                    TextButton(onClick = {
                        replaceImage = null
                        model.attachSpringboard(uri, replace = true)
                    }, enabled = ready && model.springboardState == "ejected") { Text("Replace") }
                },
                dismissButton = { TextButton(onClick = { replaceImage = null }) { Text("Cancel") } },
            )
        }
        if (model.springboardState == "inserted") {
            SheetAction("Eject", enabled = ready) { model.changeSpringboard(false) }
        } else if (model.springboardState == "ejected") {
            SheetAction("Reinsert", enabled = ready) { model.changeSpringboard(true) }
        }
        if (model.springboardState == "inserted" || model.springboardState == "ejected") {
            SheetAction("Export image…", enabled = ready) { save.launch("springboard.img") }
        }
        model.springboardMmc?.let { (a, b) ->
            val inserted = model.springboardState == "inserted"
            MiniJamMmcRows(model, "A", a > 0, ready, inserted)
            MiniJamMmcRows(model, "B", b > 0, ready, inserted)
        }
        model.springboardGps?.let { gps ->
            if (model.springboardState == "inserted" && gps.source != null) {
                SpringboardGpsRows(gps, ready && !gps.changing)
            }
        }
        return
    }
    if (model.device.tungstenSlider && !model.device.cardSupported) {
        ConnItem("SD card", false, Device.HARDWARE_REASON) { }
        return
    }
    if (model.device.sibo) {
        SiboStorage(model)
        return
    }
    LaunchedEffect(Unit) {
        model.readCard()
        model.readGeofoxModem()
        model.readCfModem()
        model.readHpCards()
        model.readZaurusSdFamily()
        model.readCfNetworkCard()
        model.readUsbHost()
        if (model.device.zaurus) model.loadUsbCable()
    }
    if (model.device.psionSeries7Family) {
        LaunchedEffect(model) {
            while (true) {
                model.refreshWaveLan()
                model.refreshPsionPcCards()
                delay(1000)
            }
        }
    }
    model.psion?.let {
        PsionStorage(model, it)
        if (model.device.netPad || model.device.psionSeries7Family) CardSlotRows(model, 0)
        if (model.device.compactFlash) CardSlotRows(model, 1)
        return
    }
    if (model.device.id == "casio-be300") {
        CardSlotRows(model, 1)
        return
    }
    for (n in 0 until if (model.twoSlots) 2 else 1) key(n) { CardSlotRows(model, n) }
    if (model.device.zaurusTosa) TosaJacketRows(model)
    if (model.device.nokiaN8x0 || model.device.nokiaN900) {
        val maemo = if (model.device.nokiaN900) "Fremantle" else "Diablo"
        UnavailableRow("Files…", "Use ${maemo}’s File Manager.")
        UnavailableRow("Back up…", "Use ${maemo}’s Backup.")
        UnavailableRow("Restore…", "Use ${maemo}’s Backup.")
    }
    if (model.device.clieHhe || model.device.clieNx) model.device.reasonFor(Device.COMPACT_FLASH)?.let {
        UnavailableRow(model.device.compactFlashLabel, it)
    }
    if (model.device.cardSupported) {
        val context = LocalContext.current
        SheetAction("Cards…", R.drawable.ic_folder) {
            context.startActivity(android.content.Intent(context, com.rm.frond.HomeActivity::class.java).putExtra(com.rm.frond.HomeActivity.EXTRA_CARDS_ONLY, true))
        }
    }
    if (model.device.linkedCards && !model.device.memoryStick) {
        val savePortable = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
            if (uri != null) model.exportPortable(uri)
        }
        SheetAction("Export portable folder…", enabled = model.busy == null) { savePortable.launch("${model.device.label}.zip") }
    }
    if (model.device.zaurusCorgi || model.device.zaurusPoodle) {
        UnavailableRow("CF camera", "The CE-AG06 camera card is unavailable.")
        UnavailableRow("Intellisync", "Contacts and calendar sync are unavailable.")
        UnavailableRow("Back up…", "Use Backup/Restore in Qtopia.")
        UnavailableRow("Restore…", "Use Backup/Restore in Qtopia.")
    }
    if (model.device.zaurusUsbHost) {
        val pickUsb = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri != null) model.insertUsbDrive(uri)
        }
        Header("USB flash drive", Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
        when (model.zaurusUsbDriveAttached) {
            true -> {
                ListItem(headlineContent = { Text("Read-only") },
                    colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent))
                SheetAction("Eject USB drive", enabled = model.busy == null) { model.ejectUsbDrive() }
            }
            false -> when (if (model.device.zaurusTosa) ZaurusUsbMode.OFF else model.zaurusUsbCable) {
                ZaurusUsbMode.OFF -> SheetAction("Insert image…", enabled = model.busy == null) { pickUsb.launch(arrayOf("*/*")) }
                null -> SheetAction("Refresh USB cable", icon = Icons.Default.Refresh, enabled = model.busy == null) { model.loadUsbCable() }
                else -> ConnItem("Insert image…", false, "Disconnect the USB cable first") { }
            }
            null -> SheetAction("Try again", icon = Icons.Default.Refresh, enabled = model.busy == null) { model.readUsbHost() }
        }
    }
}

// Storage's Internal group: Files… and, on a Palm, Back up… and Restore… once the database list is there.
@Composable
private fun MagicCapApplications(model: RunningModel) {
    val helper = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.magicCapCommand("magiccap-helper", uri = uri)
    }
    val stage = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.magicCapCommand("magiccap-stage", uri = uri)
    }
    var delete by remember { mutableStateOf<Pair<Int, String>?>(null) }
    val enabled = model.busy == null
    val linked = enabled && model.magicCapPackage
    LaunchedEffect(Unit) { model.magicCapCommand("magiccap-package") }
    SheetAction("Insert Frond Link package…", enabled = enabled) { helper.launch(arrayOf("*/*")) }
    if (!model.magicCapPackage) Text("The rest needs the Frond Link package.", Modifier.padding(horizontal = 16.dp))
    SheetAction("Connect Frond Link", enabled = linked) { model.magicCapCommand("magiccap-connect") }
    SheetAction("Disconnect Frond Link", enabled = linked) { model.magicCapCommand("magiccap-disconnect") }
    SheetAction("List installed packages", enabled = linked) { model.magicCapCommand("magiccap-apps") }
    if (model.hasMagicCapPackageRemoval) model.magicCapInstalled.forEachIndexed { index, name ->
        SheetAction("Delete $name…", enabled = linked) { delete = index + 1 to name }
    }
    SheetAction("Insert package card…", enabled = enabled) { stage.launch(arrayOf("*/*")) }
    SheetAction("List card packages", enabled = linked) { model.magicCapCommand("magiccap-card-apps") }
    model.magicCapCardApps.forEachIndexed { index, name ->
        SheetAction("Install $name", enabled = linked) { model.magicCapCommand("magiccap-install", (index + 1).toString()) }
    }
    model.magicCapStatus?.let { Text(it, Modifier.padding(horizontal = 16.dp)) }
    delete?.let { (index, name) ->
        AlertDialog(onDismissRequest = { delete = null }, title = { Text("Delete $name?") },
            confirmButton = { TextButton(onClick = {
                delete = null
                model.magicCapCommand("magiccap-delete", index.toString())
            }) { Text("Delete") } },
            dismissButton = { TextButton(onClick = { delete = null }) { Text("Cancel") } })
    }
}

@Composable
private fun MagicCapStorage(model: RunningModel) {
    val card = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.magicCapCommand("magiccap-backup-card", uri = uri)
    }
    val backup = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri != null) model.magicCapCommand("magiccap-backup", uri = uri)
    }
    var exportSlot by remember { mutableIntStateOf(1) }
    val export = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri != null) model.magicCapCommand("magiccap-export-card$exportSlot", uri = uri)
    }
    var ejectSlot by remember { mutableIntStateOf(0) }
    val enabled = model.busy == null
    SheetAction("Insert SRAM image…", enabled = enabled) { card.launch(arrayOf("*/*")) }
    for (slot in 1..2) {
        SheetAction("Export card $slot…", enabled = enabled) {
            exportSlot = slot
            export.launch("Magic-Cap-card-$slot.img")
        }
        SheetAction("Eject card $slot…", enabled = enabled) { ejectSlot = slot }
    }
    SheetAction("Back up…", enabled = enabled && model.magicCapPackage) { backup.launch("Magic-Cap-backup.img") }
    if (!model.magicCapPackage) Text("Back up needs the Frond Link package.", Modifier.padding(horizontal = 16.dp))
    model.magicCapStatus?.let { Text(it, Modifier.padding(horizontal = 16.dp)) }
    if (ejectSlot != 0) {
        AlertDialog(onDismissRequest = { ejectSlot = 0 }, title = { Text("Eject card $ejectSlot?") },
            text = { Text("This discards the mounted copy. Export it first to keep it.") },
            confirmButton = { TextButton(onClick = {
                model.magicCapCommand("magiccap-eject", "$ejectSlot discard")
                ejectSlot = 0
            }) { Text("Eject") } },
            dismissButton = { TextButton(onClick = { ejectSlot = 0 }) { Text("Cancel") } })
    }
}

@Composable
private fun InternalRows(model: RunningModel, state: RunningBarState, actions: RunningBarActions) {
    if (model.device.os == "newton-os") {
        NewtonStorageRows(model, actions)
        return
    }

    if (model.hasMagicCapLink) { MagicCapStorage(model); return }
    // The X51v's Files… opens its sync settings; it has no guest backup.
    if (model.device.aximX51v) {
        Header("Internal", Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
        SheetAction("Files…", R.drawable.ic_folder) {
            actions.closeSheet()
            state.syncSettings = true
        }
        ConnItem("Back up…", false, "Guest backup is unavailable") { }
        ConnItem("Restore…", false, "Guest restore is unavailable") { }
        return
    }
    val rows = RunningSheets.internalRows(model.device)
    if (rows.isEmpty()) return
    Header("Internal", Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
    if (InternalRow.FILES in rows) SheetAction("Files…", R.drawable.ic_folder) { model.openInternal() }
    if (InternalRow.BACK_UP in rows && model.canBackUp) PalmBackupRows(model)
    model.phoneJobs?.let { phone ->
        SheetAction("Back up…", enabled = model.busy == null) {
            actions.closeSheet()
            phone.machine = state.syncMachine
            phone.backUp()
        }
        SheetAction("Restore…", enabled = model.busy == null) {
            actions.closeSheet()
            phone.machine = state.syncMachine
            phone.listBackups()
        }
    }
}

@Composable
private fun NewtonCardRow(model: RunningModel, slot: Int) {
    val title = if (model.device.newtonCardSlots.size > 1) "PC Card $slot" else "PC Card"
    val card = model.newtonCards[slot]
    var open by rememberSaveable { mutableStateOf(false) }
    var confirming by rememberSaveable { mutableStateOf<String?>(null) }
    var flashSize by rememberSaveable { mutableStateOf(false) }
    var importing by rememberSaveable { mutableStateOf<String?>(null) }
    var replace by rememberSaveable { mutableStateOf(false) }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val media = importing
        importing = null
        if (uri != null && media != null) model.importNewtonCard(slot, media, replace, uri)
    }
    val save = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri != null) model.exportNewtonCard(slot, uri)
    }
    fun insert(action: String) {
        open = false
        val media = action.substringAfter(' ')
        when {
            action.startsWith("import ") -> {
                importing = media
                pick.launch(arrayOf("*/*"))
            }
            action == "new flash" -> flashSize = true
            action.startsWith("new ") -> model.insertNewtonCard(slot, media, replace, 1 shl 20)
            else -> model.insertNewtonCard(slot, media, replace)
        }
    }
    fun choose(action: String) {
        replace = card?.storage == true
        if (replace) confirming = action else insert(action)
    }
    val description = when {
        card == null -> null
        card.media == "none" -> "Empty"
        card.inserted -> "Inserted: ${card.name}"
        else -> "Ejected: ${card.name}"
    }
    ConnItem(title, model.busy == null, description) {
        if (card == null) model.readNewtonCards()
        open = true
    }
    if (open) AlertDialog(
        onDismissRequest = { open = false },
        title = { Text(title) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                if (card == null) {
                    SheetAction("Read PC Card") { model.readNewtonCards() }
                } else {
                    val ready = model.busy == null
                    if (card.inserted) {
                        SheetAction("Eject", enabled = ready) {
                            open = false
                            model.newtonCardAction(slot, "eject")
                        }
                    } else if (card.media != "none") {
                        val reason = model.device.newtonCardReason(slot, card.media)
                        SheetAction("Reinsert", enabled = ready && reason == null, reason = reason) {
                            open = false
                            model.newtonCardAction(slot, "reinsert")
                        }
                    }
                    if (card.storage) {
                        SheetAction("Export image…", enabled = ready) {
                            open = false
                            save.launch("Newton card.img")
                        }
                        if (!card.inserted) {
                            SheetAction(if (card.locked) "Remove write protection" else "Write protect", enabled = ready) {
                                open = false
                                model.newtonCardAction(slot, "protect", if (card.locked) "unlocked" else "locked")
                            }
                        }
                    }
                    if (!card.inserted) {
                        for ((media, newTitle, importTitle) in listOf(
                            Triple("sram", "New SRAM card…", "Import SRAM card…"),
                            Triple("flash", "New linear flash card…", "Import linear flash card…"),
                            Triple("flash5v", "New 5 V linear flash card…", "Import 5 V linear flash card…"),
                        )) {
                            val reason = model.device.newtonCardReason(slot, media)
                            SheetAction(newTitle, enabled = ready && reason == null, reason = reason) { choose("new $media") }
                            SheetAction(importTitle, enabled = ready && reason == null, reason = reason) { choose("import $media") }
                        }
                        for ((media, label) in listOf("modem" to "Insert PC Card modem", "ethernet" to "Insert Ethernet card")) {
                            val reason = model.device.newtonCardReason(slot, media)
                            SheetAction(label, enabled = ready && reason == null, reason = reason) { choose("insert $media") }
                        }
                    }
                }
            }
        },
        confirmButton = { TextButton(onClick = { open = false }) { Text("Done") } },
    )
    confirming?.let { action ->
        DestructiveConfirm("Replace the saved PC Card?", "Export the current image first to keep a copy.", "Replace",
            { confirming = null }) {
            confirming = null
            insert(action)
        }
    }
    if (flashSize) AlertDialog(
        onDismissRequest = { flashSize = false },
        title = { Text("New linear flash card") },
        text = {
            Column {
                for (size in listOf(2, 4)) SheetAction("$size MiB") {
                    flashSize = false
                    model.insertNewtonCard(slot, "flash", replace, size shl 20)
                }
            }
        },
        confirmButton = { TextButton(onClick = { flashSize = false }) { Text("Cancel") } },
    )
}

@Composable
private fun NewtonGuestRow(model: RunningModel, title: String, action: String, onClick: () -> Unit) {
    val reason = model.device.newtonGuestReason(action)
    if (reason != null) UnavailableRow(title, reason)
    else SheetAction(title, enabled = model.busy == null, onClick = onClick)
}

@Composable
private fun NewtonStorageRows(model: RunningModel, actions: RunningBarActions) {
    Header("Internal", Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
    var action by rememberSaveable { mutableStateOf("backup") }
    var files by rememberSaveable { mutableStateOf(false) }
    var restoreFile by rememberSaveable { mutableStateOf<android.net.Uri?>(null) }
    val write = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri != null) { actions.closeSheet(); model.newtonDock(action, uri) }
    }
    val restore = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> restoreFile = uri }
    if (model.newtonDockBusy) {
        SheetAction("Cancel Newton Dock") { model.cancelFiles() }
        return
    }
    fun export(operation: String, name: String) {
        files = false
        action = operation
        write.launch(name)
    }
    NewtonGuestRow(model, "Files…", "files") { files = true }
    NewtonGuestRow(model, "Back up…", "backup") { export("backup", "Newton.newtonbackup") }
    NewtonGuestRow(model, "Restore…", "restore") { restore.launch(arrayOf("*/*")) }
    if (files) AlertDialog(
        onDismissRequest = { files = false },
        title = { Text("Files") },
        text = {
            Column {
                NewtonGuestRow(model, "Export Notes…", "notes") { export("notes", "Notes.txt") }
                NewtonGuestRow(model, "Export Names…", "names") { export("names", "Names.vcf") }
                NewtonGuestRow(model, "Export Dates…", "dates") { export("dates", "Dates.ics") }
            }
        },
        confirmButton = { TextButton(onClick = { files = false }) { Text("Close") } },
    )
    restoreFile?.let { uri ->
        AlertDialog(
            onDismissRequest = { restoreFile = null },
            title = { Text("Restore") },
            text = { Text("Replace the backed-up soups on the Newton?") },
            confirmButton = { TextButton(onClick = {
                restoreFile = null
                actions.closeSheet()
                model.newtonDock("restore", uri)
            }) { Text("Restore") } },
            dismissButton = { TextButton(onClick = { restoreFile = null }) { Text("Cancel") } },
        )
    }
}

// Palm Internal: Back up… into a new folder of a picked folder, Restore… from one. Restore asks before it
// replaces databases that are on the machine already.
@Composable
private fun PalmBackupRows(model: RunningModel) {
    val backup = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { tree ->
        if (tree != null) model.backUpDatabases(tree, java.text.SimpleDateFormat("yyyyMMdd-HHmmss", java.util.Locale.US).format(java.util.Date()))
    }
    val restore = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { tree ->
        if (tree != null) model.restoreDatabases(tree)
    }
    val free = model.busy == null
    SheetAction("Back up…", enabled = free) { backup.launch(null) }
    SheetAction("Restore…", enabled = free) { restore.launch(null) }
    model.restoreAsk?.let { ask ->
        val n = ask.present.size
        AlertDialog(
            onDismissRequest = { model.restoreAsk = null },
            title = { Text("Restore") },
            text = { Text("${if (n == 1) "1 of ${ask.files} databases is" else "$n of ${ask.files} databases are"} already on this machine. Replace ${if (n == 1) "it" else "them"} with the backup's?") },
            confirmButton = { TextButton(onClick = { model.restoreRun(ask, true) }) { Text("Replace", color = MaterialTheme.colorScheme.error) } },
            dismissButton = {
                Row {
                    TextButton(onClick = { model.restoreRun(ask, false) }) { Text("Skip") }
                    TextButton(onClick = { model.restoreAsk = null }) { Text("Cancel") }
                }
            },
        )
    }
}

@Composable
private fun TosaJacketRows(model: RunningModel) {
    LaunchedEffect(model) { model.readTosaJacket() }
    val attached = model.tosaJacketAttached
    val card = model.tosaJacketCard
    val ready = model.busy == null && attached != null && card != null
    var replacement by rememberSaveable { mutableStateOf<Uri?>(null) }
    var removal by rememberSaveable { mutableStateOf<String?>(null) }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            if (card == "ejected") replacement = uri else model.importTosaJacketCard(uri)
        }
    }
    val save = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri != null) model.exportTosaJacketCard(uri)
    }
    Header("Expansion jacket", Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
    MachineSwitchRow("Attached", attached == true, true, enabled = ready, onChange = { insert ->
        if (!insert && card == "inserted") removal = "jacket" else model.setTosaJacket(insert)
    })
    if (card == "inserted") {
        SheetAction("Eject jacket card", enabled = ready) { removal = "card" }
    } else {
        SheetAction("Import jacket CF image…", enabled = ready && attached == true) { pick.launch(arrayOf("*/*")) }
        if (card == "ejected") {
            SheetAction("Reinsert jacket card", enabled = ready && attached == true) { model.changeTosaJacketCard(true) }
            SheetAction("Export jacket CF image…", enabled = ready) { save.launch("Jacket CF.img") }
        }
    }
    removal?.let { part ->
        val jacket = part == "jacket"
        AlertDialog(onDismissRequest = { removal = null },
            title = { Text(if (jacket) "Detach jacket?" else "Eject jacket card?") },
            text = { Text("Unmount the jacket card in Qtopia first.") },
            confirmButton = { TextButton(onClick = {
                removal = null
                if (jacket) model.setTosaJacket(false) else model.changeTosaJacketCard(false)
            }) { Text(if (jacket) "Detach" else "Eject") } },
            dismissButton = { TextButton(onClick = { removal = null }) { Text("Cancel") } })
    }
    replacement?.let { uri ->
        AlertDialog(onDismissRequest = { replacement = null }, title = { Text("Replace the jacket card?") },
            text = { Text("Export the current CF image first to keep its files.") },
            confirmButton = { TextButton(onClick = {
                replacement = null
                model.importTosaJacketCard(uri)
            }) { Text("Replace") } },
            dismissButton = { TextButton(onClick = { replacement = null }) { Text("Cancel") } })
    }
}

private enum class SiboSsdType(val label: String, val id: String, val capacities: List<Int>) {
    RAM("RAM", "ram", listOf(128, 512, 1024, 2048)),
    FLASH_I("Flash I", "flash1", listOf(128, 256, 512, 1024, 2048)),
    FLASH_II("Flash II", "flash2", listOf(1024, 2048, 4096, 8192)),
}

@Composable
private fun SiboStorage(model: RunningModel) {
    LaunchedEffect(Unit) { model.siboStorage() }
    val siena = model.device.siena
    val state = model.siboSsd
    val ready = model.busy == null && !model.waitingForGdb
    var slot by remember { mutableStateOf<String?>(null) }
    var creating by remember { mutableStateOf(false) }
    if (state == null) {
        SheetAction(if (siena) "Read external SSD drive" else "Read SSD slots", enabled = ready) { model.siboStorage() }
    } else {
        SheetAction(if (state.open) "Close SSD door" else "Open SSD door", enabled = ready) {
            model.siboStorage("door", if (state.open) "closed" else "open")
        }
        val free = state.cards.filter { it != state.a && it != state.b }
        val slots = if (siena) listOf("A" to state.a) else listOf("A" to state.a, "B" to state.b)
        for ((letter, name) in slots) {
            val factory = letter == "A" && state.factorySpell
            val label = if (factory) "Acorn Spell (protected)" else name.ifEmpty { "Empty" }
            ConnItem(if (siena) "External SSD drive" else "Slot $letter", false, label) { }
            if (name.isEmpty()) {
                SheetAction("Insert SSD…", enabled = ready && state.open && free.isNotEmpty()) { slot = letter }
            } else if (!factory) {
                SheetAction("Eject $name", enabled = ready && state.open) { model.siboStorage("eject", letter) }
            }
        }
        slot?.let { letter ->
            AlertDialog(onDismissRequest = { slot = null }, title = { Text(if (siena) "Insert SSD in external drive" else "Insert SSD in slot $letter") },
                text = { Column(Modifier.verticalScroll(rememberScrollState())) {
                    for (name in free) SheetAction(name) {
                        slot = null
                        model.siboStorage("insert", "$letter $name")
                    }
                } },
                confirmButton = { TextButton(onClick = { slot = null }) { Text("Cancel") } })
        }
    }
    SheetAction("New SSD…", enabled = ready) { creating = true }
    if (creating) {
        var name by remember { mutableStateOf("") }
        var type by remember { mutableStateOf(SiboSsdType.RAM) }
        var capacity by remember { mutableStateOf(type.capacities.first()) }
        AlertDialog(onDismissRequest = { creating = false }, title = { Text("New SSD") },
            text = { Column(Modifier.verticalScroll(rememberScrollState())) {
                OutlinedTextField(name, { name = it }, label = { Text("Name") }, singleLine = true)
                Choice("Type", type, SiboSsdType.entries, { it.label }) {
                    type = it
                    capacity = it.capacities.first()
                }
                Choice("Size", capacity, type.capacities, { "$it KiB" }) { capacity = it }
            } },
            confirmButton = { TextButton(enabled = name.isNotBlank(), onClick = {
                creating = false
                model.siboStorage("create", "${type.id}:$capacity ${name.trim()}")
            }) { Text("Create") } },
            dismissButton = { TextButton(onClick = { creating = false }) { Text("Cancel") } })
    }
}

private fun cfWifiCard(device: Device) = if (device.clieNx73) "Sony PEGA-WL110 Wi-Fi" else "D-Link DCF-660W Wi-Fi"

// One card slot's rows: the card, a linked card the slot is empty for, Files…, Eject or Insert,
// Export image and a stick's write protection. Slot `n` 1 is the Zodiac's or the Dana's second SD slot.
@Composable
private fun CardSlotRows(model: RunningModel, n: Int) {
    var confirmEject by remember { mutableStateOf(false) }
    var confirmFiles by remember { mutableStateOf(false) }
    var confirmReplace by remember { mutableStateOf(false) }
    var creatingCf by remember { mutableStateOf(false) }
    val cf = model.device.compactFlash && n == 1
    val pcCard = model.device.psionSeries7Family && n == 0
    val separateCf = model.device.separateCompactFlash && n == 1
    val cfNetworkSlot = separateCf && model.device.cfNetwork
    val pickCf = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            if (pcCard) model.insertPsionPcCard(uri) else model.insertCompactFlash(uri)
        }
    }
    val pickImage = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.importImage(uri)
    }
    val saveImage = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri != null && model.selectSlot(n)) model.job("Copying", "Couldn't export the image", cancellable = true) {
            it.exportImage(uri)
            model.note = "Card image exported"
        }
    }
    val shown = model.shownOf(n)
    val state = model.stateOf(n)
    val device = model.device
    val stick = device.memoryStick && n == 0
    val rows = RunningSheets.cardRows(device, state, shown.linked != null, shown.linked != null && shown.linkedHolder == null, n, shown.oldPlace, shown.linkId != null)
    val heading = when {
        cf -> device.compactFlashLabel
        pcCard -> "PC Card"
        device.nokiaN900 -> if (n == 0) "microSD" else "Internal Storage"
        device.id == "nokia-n810" -> if (n == 0) "miniSD" else "Internal Storage"
        stick -> device.cardLabel
        model.twoSlots && !device.zaurus -> "Card ${n + 1}"
        else -> device.cardLabel
    }
    if (device.maemoInternalStorage && n == 1) {
        Header(heading, Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
        return
    }
    if (pcCard && model.psionAccessoryInserted) {
        Header(heading, Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp))
        val accessory = when {
            model.psionPcModem == "modem" -> "PC Card modem"
            model.netBookEthernet == "ethernet" -> "PC Card Ethernet"
            else -> "WaveLAN Wi-Fi"
        }
        ListItem(headlineContent = { Text(accessory) },
            colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent))
        SheetAction("Eject", R.drawable.ic_card_ejected, enabled = model.busy == null) {
            when {
                model.psionPcModem == "modem" -> model.changePsionPcModem(false)
                model.netBookEthernet == "ethernet" -> model.changeNetBookEthernet(false)
                else -> model.changeWaveLan(false)
            }
        }
        return
    }
    val cfModemSlot = n == RunningSheets.cfModemSlot(device)
    if (cfModemSlot && model.cfModem != "off") {
        Header("CompactFlash", Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
        if (model.cfModem == "modem") {
            SheetAction("Eject CompactFlash modem", R.drawable.ic_card_ejected, enabled = model.busy == null) {
                model.changeCfModem(false)
            }
        } else {
            SheetAction("Refresh CompactFlash", icon = Icons.Default.Refresh, enabled = model.busy == null) {
                model.readCfModem()
            }
        }
        return
    }
    if (cf && device.geofox && model.geofoxModem == "modem") {
        Header(heading, Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
        SheetAction("Eject PC Card modem", R.drawable.ic_card_ejected, enabled = model.busy == null) {
            model.changeGeofoxModem(false)
        }
        return
    }
    if (cf && device.id == "casio-be300") {
        val choices = listOf("ethernet" to "NE2000 Ethernet", "modem" to "modem", "camera" to "camera")
        val active = choices.firstOrNull { model.casioCommand(it.first, false) != null }
        if (active != null || model.casioCommand("storage", true) == null &&
            model.casioCommand("storage", false) == null) {
            Header(heading, Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
            if (active != null) {
                SheetAction("Eject ${active.second}", R.drawable.ic_card_ejected, enabled = model.busy == null) {
                    model.changeCasioCard(active.first, false)
                }
            } else {
                SheetAction("Refresh CF card", icon = Icons.Default.Refresh, enabled = model.busy == null) {
                    model.readCard()
                    model.readCfNetworkCard()
                }
            }
            return
        }
        for ((name, label) in choices) if (model.casioCommand(name, true) != null) {
            SheetAction("Insert $label", R.drawable.ic_card_in, enabled = model.busy == null) {
                model.changeCasioCard(name, true)
            }
        }
    }
    if (cfNetworkSlot) {
        val network = model.cfNetworkCard
        val mode = network?.substringBefore(' ')
        val adapter = when (mode) {
            "ne2000" -> "Socket Low Power Ethernet"
            "wifi" -> cfWifiCard(device)
            "ethernet" -> if (device.ipaq210) "CF Ethernet" else "Billionton BIL-10BT Ethernet"
            else -> null
        }
        if (!device.zaurus && network == null) {
            Header(heading, Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
            SheetAction("Refresh CF card", icon = Icons.Default.Refresh, enabled = model.busy == null) { model.readCfNetworkCard() }
            return
        }
        if (adapter != null) {
            Header(heading, Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
            ListItem(headlineContent = { Text(adapter) },
                colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent))
            if (network?.endsWith(" offline") == true) {
                SheetAction("Reconnect CF network card", enabled = model.busy == null) {
                    model.changeCfNetworkCard(network.substringBefore(' '))
                }
            }
            SheetAction("Eject network card", R.drawable.ic_card_ejected, enabled = model.busy == null) {
                model.changeCfNetworkCard("off")
            }
            return
        }
    }
    if (rows.isNotEmpty()) Header(heading, Modifier.padding(start = 16.dp, end = 16.dp, top = if (n == 0) 8.dp else 16.dp))
    if (cf && device.hp360lx) {
        val adapter = model.hpCfSocket == "pc-card"
        val slotFree = state == SdCard.State.EJECTED || state == SdCard.State.NONE
        MachineSwitchRow("Use PC Card adapter", adapter, true,
            enabled = model.busy == null && slotFree && model.hpCfSocket != null &&
                model.hpPcCard in listOf("off", "storage"), onChange = model::changeHpCfSocket)
    }
    for (row in rows) when (row) {
        CardRow.SLOT -> {
            val usable = !separateCf && RunningSheets.slotUsable(state, model.busy != null, shown.pending) && !shown.oldPlace
            ListItem(
                headlineContent = {
                    Text(if (state == SdCard.State.UNKNOWN) "Not known" else shown.name,
                        color = if (usable || state == SdCard.State.UNKNOWN || state == SdCard.State.PALM_WIFI) Color.Unspecified else Faded)
                },
                supportingContent = if (state == SdCard.State.EJECTED) ({ Text("Ejected") }) else null,
                leadingContent = {
                    Marker(if (RunningSheets.cardIcon(state, false) == RunningSheets.CardIcon.IN) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outlineVariant)
                },
                colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
                modifier = if (usable) Modifier.clickableRow { model.openPicker(n = n) } else Modifier,
            )
        }
        CardRow.LINKED -> ListItem(
            headlineContent = { Text(if (shown.linkedHolder == null) "${shown.linked} is free" else "${shown.linked} is in ${shown.linkedHolder}") },
            colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
        )
        CardRow.UNLINK -> SheetAction("Unlink") { model.unlink(n) }
        CardRow.INSERT_CARD -> SheetAction("Insert card…", R.drawable.ic_card_in, enabled = model.busy == null && !shown.pending) { model.openPicker(n = n) }
        CardRow.IMPORT_IMAGE -> SheetAction("Import image…", enabled = model.busy == null && !shown.pending) {
            if (model.selectSlot(n)) pickImage.launch(arrayOf("*/*"))
        }
        CardRow.INSERT_LINKED -> SheetAction("Insert", R.drawable.ic_card_in) { model.insertLinked(n) }
        CardRow.FILES -> SheetAction("Files…", R.drawable.ic_folder) {
            if (state == SdCard.State.INSERTED) confirmFiles = true else if (model.selectSlot(n)) model.openFiles()
        }
        CardRow.EJECT -> SheetAction("Eject", R.drawable.ic_card_ejected) { confirmEject = true }
        CardRow.INSERT -> SheetAction("Insert", R.drawable.ic_card_in) {
            if (model.selectSlot(n)) model.job("Inserting", "Couldn't insert the card") { it.reinsert() }
        }
        CardRow.CREATE_CF, CardRow.CREATE_PC_CARD ->
            SheetAction("New card…", enabled = model.busy == null) { creatingCf = true }
        CardRow.IMPORT_CF_IMAGE, CardRow.IMPORT_PC_CARD -> {
            val label = if (state == SdCard.State.NONE) "Import image…" else "Replace image…"
            SheetAction(label, enabled = model.busy == null) {
                if (state == SdCard.State.NONE) pickCf.launch(arrayOf("*/*")) else confirmReplace = true
            }
        }
        CardRow.EXPORT_IMAGE -> SheetAction(if (cf) "Export image…" else "Export image", R.drawable.ic_export) {
            // frond-68k exports a card file.
            val ext = if (device.runs68k) "frondsd" else "img"
            saveImage.launch(if (cf) "${device.compactFlashLabel}.$ext" else if (n != 0) "SD card 2.$ext" else if (model.memoryStickPro) "Memory Stick Pro.img" else if (stick) "Memory Stick.frondms" else "${device.cardLabel}.$ext")
        }
        CardRow.INSERT_PALM_WIFI -> SheetAction("Insert Palm Wi-Fi Card", R.drawable.ic_card_in) {
            if (model.selectSlot(n)) model.job("Inserting", "Couldn't insert the Palm Wi-Fi Card") { it.insertPalmWifi() }
        }
        CardRow.EJECT_PALM_WIFI -> SheetAction("Eject Palm Wi-Fi Card", R.drawable.ic_card_ejected) {
            if (model.selectSlot(n)) model.job("Ejecting", "Couldn't eject the Palm Wi-Fi Card") { it.ejectPalmWifi() }
        }
        CardRow.TRY_AGAIN -> SheetAction("Try again", icon = Icons.Default.Refresh) {
            model.refresh()
            if (cfNetworkSlot) model.readCfNetworkCard()
        }
        CardRow.WRITE_PROTECT -> {
            val on = model.protectionOf(n)
            val usable = on != null && model.busy == null && state == SdCard.State.EJECTED
            ListItem(
                headlineContent = { Text("Write protected") },
                leadingContent = { Icon(Icons.Default.Lock, contentDescription = null) },
                trailingContent = {
                    Switch(checked = on == true, enabled = usable, onCheckedChange = { value ->
                        if (model.selectSlot(n)) model.job("Changing protection", "Couldn't change write protection") { it.protect(value) }
                    })
                },
                colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
            )
        }
    }
    if (cfNetworkSlot && model.cfNetworkCard == null && state != SdCard.State.UNKNOWN) {
        SheetAction("Refresh CF card", icon = Icons.Default.Refresh) { model.readCfNetworkCard() }
    }
    if (cfNetworkSlot && model.cfNetworkCard == "off" && (state == SdCard.State.NONE || state == SdCard.State.EJECTED)) {
        if (device.ipaq210) {
            SheetAction("Insert Socket Low Power Ethernet", R.drawable.ic_card_in, enabled = model.busy == null) {
                model.changeCfNetworkCard("ne2000")
            }
        } else if (device.zaurus) {
            SheetAction("Insert Billionton BIL-10BT Ethernet", R.drawable.ic_card_in, enabled = model.busy == null) {
                model.changeCfNetworkCard("ethernet")
            }
        }
        if (!device.ipaq210) {
            SheetAction("Insert ${cfWifiCard(device)}", R.drawable.ic_card_in, enabled = model.busy == null) {
                model.changeCfNetworkCard("wifi")
            }
        }
    }
    if (cfModemSlot && RunningSheets.canInsertCfModem(state, model.cfModem)) {
        SheetAction("Insert CompactFlash modem", R.drawable.ic_card_in, enabled = model.busy == null) {
            model.changeCfModem(true)
        }
    }
    if (cf && device.geofox) {
        if (model.geofoxModem == null) {
            SheetAction("Refresh PC Card", icon = Icons.Default.Refresh) { model.readGeofoxModem() }
        } else if (state == SdCard.State.NONE || state == SdCard.State.EJECTED) {
            SheetAction("Insert PC Card modem", R.drawable.ic_card_in, enabled = model.busy == null) {
                model.changeGeofoxModem(true)
            }
        }
    }
    if (creatingCf) {
        AlertDialog(
            onDismissRequest = { creatingCf = false },
            title = { Text(if (device.geofox || pcCard) "New PC Card" else "New CompactFlash card") },
            text = {
                Column {
                    if (state == SdCard.State.EJECTED) Text("The current card image will be replaced.")
                    val sizes = if (pcCard) device.storageSlots.firstOrNull()?.families?.firstOrNull()?.sizes.orEmpty() else Device.SD_SIZES
                    sizes.forEach { size ->
                        TextButton(onClick = {
                            creatingCf = false
                            if (pcCard) model.createPsionPcCard(size) else model.createCompactFlash(size)
                        }) {
                            Text(Device.sizeLabel(size))
                        }
                    }
                }
            },
            confirmButton = {},
            dismissButton = { TextButton(onClick = { creatingCf = false }) { Text("Cancel") } },
        )
    }
    if (device.zaurus && !device.zaurusTosa && n == 0) {
        val mmc = model.zaurusMmc
        val canChange = mmc != null && model.busy == null &&
            (state == SdCard.State.NONE || state == SdCard.State.EJECTED)
        MachineSwitchRow("Use MMC", mmc == true, listStyle = true, enabled = canChange, onChange = model::changeZaurusSdFamily)
    }
    if (confirmReplace) AlertDialog(
        onDismissRequest = { confirmReplace = false },
        title = { Text(if (device.geofox || pcCard) "Replace the PC Card?" else "Replace the CompactFlash card?") },
        text = { Text("Export the current image first to keep its files.") },
        confirmButton = { TextButton(onClick = { confirmReplace = false; pickCf.launch(arrayOf("*/*")) }) { Text("Choose image") } },
        dismissButton = { TextButton(onClick = { confirmReplace = false }) { Text("Cancel") } },
    )
    if (confirmEject || confirmFiles) CardEjectDialog(model, confirmFiles, n) { confirmEject = false; confirmFiles = false }
}

@Composable
private fun DisplaySheet(model: RunningModel, state: RunningBarState, actions: RunningBarActions) {
    val device = model.device
    LaunchedEffect(Unit) {
        model.readMicrophone()
        model.readCamera()
        model.readZaurusHardware()
        model.readH4350BatteryDoor()
        model.readPsionCase()
        model.readTreoLid()
        model.readRitaFlip()
        model.readZaurusRemote()
    }
    val groups = RunningSheets.groups(device)
    val rows = RunningSheets.displayRows(device)
    // One list with a heading per group, so the sheet doesn't change height between tabs.
    for (group in groups) {
    Header(group.label, Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp))
    when (group) {
        RunningSheets.Group.DISPLAY -> {
            val sizeNote = model.settings.size.clampedNote(shownWindowScale.value, device.lowRes, wholeDensity(LocalDensity.current.density))
            MachineDisplayRows(device, model.settings, true, sizeNote) { model.changeSettings(it) }
            if (device.sibo) {
                val ready = model.busy == null && !model.waitingForGdb
                SheetAction(if (device.siena) "On/Clear" else "On/Esc", enabled = ready) { model.siboKey("on") }
                SheetAction("Off", enabled = ready) { model.siboKey("off") }
                if (device.workabout) {
                    SheetAction("Contrast", enabled = ready) { model.siboKey("contrast") }
                } else {
                    SheetAction("Decrease contrast", enabled = ready) { model.siboKey("contrast-down") }
                    SheetAction("Increase contrast", enabled = ready) { model.siboKey("contrast-up") }
                }
                if (device.workabout || device.id == "psion-3c" || device.id == "psion-3mx")
                    SheetAction("Backlight", enabled = ready) { model.siboKey("backlight") }
            }
            if (device.netPad) {
                SheetAction("On/Off", enabled = model.busy == null && !model.waitingForGdb) { model.pressNetPadPower() }
            }
            if (device.workabout || device.netPad) BarcodeRows(model)
            if (device.hp360lx) {
                val ready = model.busy == null && !model.waitingForGdb
                SheetAction("Backlight", enabled = ready) { model.pressHpPanelKey("backlight") }
                SheetAction("Decrease contrast", enabled = ready) { model.pressHpPanelKey("contrast-down") }
                SheetAction("Increase contrast", enabled = ready) { model.pressHpPanelKey("contrast-up") }
            }
            if (device.nokiaN8x0 || device.nokiaN900) {
                val ready = model.busy == null && !model.waitingForGdb
                val sensors = remember(device.id) { HostSensors.forDevice(device.id) }
                for (sensor in sensors) {
                    var editing by remember(model, sensor) { mutableStateOf(false) }
                    SheetAction(sensor.title + "…", enabled = ready) { editing = true }
                    if (editing) {
                        var value by remember { mutableStateOf("") }
                        val argument = if (sensor.command == "maemo-temperature")
                            HostSensors.temperatureArgument(value) else value
                        fun applyReading(reading: String) {
                            editing = false
                            model.setSensor(sensor.command, reading)
                        }
                        AlertDialog(
                            onDismissRequest = { editing = false },
                            title = { Text(sensor.title) },
                            text = {
                                if (sensor.command == "maemo-proximity") {
                                    Row {
                                        TextButton(enabled = ready, onClick = { applyReading("near") }) { Text("Near") }
                                        TextButton(enabled = ready, onClick = { applyReading("far") }) { Text("Far") }
                                    }
                                } else OutlinedTextField(value, { value = it }, singleLine = true,
                                    isError = value.isNotBlank() && argument.isEmpty())
                            },
                            confirmButton = {
                                if (sensor.command != "maemo-proximity")
                                    TextButton(enabled = ready && argument.isNotBlank(), onClick = { applyReading(argument) }) { Text("Set") }
                            },
                            dismissButton = { TextButton(onClick = { editing = false }) { Text("Cancel") } }
                        )
                    }
                }
                val switches = when {
                    device.nokiaN900 -> listOf("Camera cover open" to "maemo-camera-open")
                    device.id == "nokia-n800" -> listOf("Camera open" to "maemo-camera-open", "Turn camera" to "maemo-camera-turn")
                    else -> listOf("Keyboard lock" to "maemo-keyboard-lock")
                }
                LaunchedEffect(model) { switches.forEach { (_, command) -> model.readMaemoSwitch(command) } }
                for ((label, command) in switches) {
                    val on = model.maemoSwitch(command)
                    ConnItem(label, ready && on != null, on?.let { if (it) "On" else "Off" }) {
                        if (on != null) model.setMaemoSwitch(command, !on)
                    }
                }
            }
            if (DisplayRow.CAMERA in rows) {
                if (model.cameraAvailable) CameraRow(model)
                else if (!device.springboard) UnavailableRow("Camera")
            }
            if (device.rita) {
                val open = model.ritaFlip == "open"
                SheetAction(if (open) "Close flip" else "Open flip",
                    enabled = model.ritaFlip != null && model.busy == null) { model.changeRitaFlip(!open) }
            } else if (device.has(Device.LID)) {
                val open = model.treoLid == "open"
                SheetAction(if (open) "Close lid" else "Open lid",
                    enabled = model.treoLid != null && model.busy == null) { model.changeTreoLid(!open) }
            }
            if (DisplayRow.SWIVEL in rows) {
                SheetAction("Swivel screen", enabled = model.busy == null && !model.waitingForGdb) { model.swivelClieScreen() }
            }
            if (DisplayRow.PSION_CASE in rows) {
                val closed = model.psionCase == "closed"
                SheetAction(if (closed) "Open case" else "Close case",
                    enabled = model.psionCase != null && model.busy == null) { model.changePsionCase(closed) }
            }
            if (device.zaurus && !device.zaurusTosa && !device.zaurusPoodle) {
                for ((mode, title) in listOf("open" to "Open lid", "closed" to "Close lid", "folded" to "Fold to portrait")) {
                    SheetAction(title, enabled = model.zaurusLid != null && model.zaurusLid != mode && model.busy == null) {
                        model.changeZaurusLid(mode)
                    }
                }
            }
        }
        RunningSheets.Group.AUDIO -> {
            for (row in RunningSheets.audioRows(device)) when (row) {
                AudioRow.SOUND -> MachineSwitchRow("Sound", device.sound && state.sound, true, enabled = device.sound) { actions.toggleSound() }
                AudioRow.HEADPHONES -> if (device.zaurus && !device.zaurusTosa && !device.zaurusPoodle) ZaurusAudioJack(model) else {
                    MachineHeadphonesRow(model.settings, true) { model.changeSettings(it) }
                    if (device.collie) MachineSwitchRow("Wired remote in", false, true, enabled = false,
                        reason = Device.HARDWARE_REASON) {}
                }
                AudioRow.MICROPHONE -> MicrophoneRow(model)
                AudioRow.AUDIO_PREVIEW -> MachineAudioPreviewRow(device, model.settings, true, APPLIES_AT_NEXT_START) { model.changeSettings(it) }
                AudioRow.RUMBLE -> MachineRumbleRow(device, model.settings, true) { model.changeSettings(it) }
                AudioRow.RECORD_KEY -> MachineRecordKeyRow(model.settings, true) { model.changeSettings(it) }
            }
            PendingAudioRows(device)
        }
        RunningSheets.Group.GAME_CONTROLLER -> {
            val context = LocalContext.current
            SheetAction("Set controls") {
                state.controls = ControlsEditor(context, model.sessionId, model.name, device)
                actions.openSheet(Sheet.CONTROLS)
            }
        }
        RunningSheets.Group.BATTERY -> {
            MachineBatteryRows(model.settings, true, FrondActivity.running?.battery?.info ?: BatteryInfo(),
                externalPower = device.externalPower) { model.changeSettings(it) }
            if (device.zaurus && !device.zaurusTosa)
                MachineSwitchRow("Battery door locked", model.zaurusDoorLocked == true, true,
                    enabled = model.zaurusDoorLocked != null && model.busy == null, onChange = model::changeZaurusDoor)
            if (device.h4350)
                MachineSwitchRow("Battery door open", model.h4350BatteryDoorOpen == true, true,
                    enabled = model.h4350BatteryDoorOpen != null && model.busy == null, onChange = model::changeH4350BatteryDoor)
        }
        RunningSheets.Group.SPEED -> {
            MachineSpeedRow(device, model.settings, true) { model.changeSettings(it) }
            // The engine is chosen when the machine starts.
            if (device.engineChoice) ListItem(
                headlineContent = { Text("Engine") },
                supportingContent = { Text("${model.settings.engine.label}. Applies at next start") },
                modifier = Modifier.alpha(0.6f),
                colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
            )
        }
    }
    }
}

@Composable
private fun ZaurusAudioJack(model: RunningModel) {
    val remote = model.zaurusRemoteAttached
    val ready = remote != null && model.busy == null
    MachineSwitchRow("Headphones in", remote == false && model.settings.headphonesIn, true,
        enabled = ready, onChange = model::changeZaurusHeadphones)
    MachineSwitchRow("CE-RH2 remote in", remote == true, true,
        enabled = ready, onChange = model::changeZaurusRemote)
    if (remote == true) {
        for ((key, title) in listOf(
            "play" to "Play / pause", "stop" to "Stop", "previous" to "Previous", "next" to "Next",
            "volume-down" to "Volume down", "volume-up" to "Volume up", "mute" to "Mute",
        )) {
            SheetAction(title, enabled = ready) { model.tapZaurusRemote(key) }
        }
    }
}

// The controller keys for each Palm button. The session sends the next controller key to the editor while a button waits for one.
@Composable
private fun ControlsSheet(editor: ControlsEditor) {
    var confirming by androidx.compose.runtime.saveable.rememberSaveable { androidx.compose.runtime.mutableStateOf(false) }
    if (confirming) DestructiveConfirm("Reset the controls?", "The buttons go back to their defaults.", "Reset", { confirming = false }) { editor.reset() }
    TextButton({ confirming = true }, Modifier.padding(horizontal = 8.dp)) { Text("Reset to defaults") }
    Column(Modifier.padding(horizontal = 16.dp).padding(bottom = 16.dp)) { ControllerButtons(editor) }
}

@Composable
private fun PhoneControls(model: RunningModel) {
    LaunchedEffect(model) {
        while (true) {
            if (model.phonePowerTarget == null) model.refreshPhone()
            delay(1000)
        }
    }
    val phone = model.phone
    val enabled = phone != null && model.busy == null && !model.waitingForGdb
    val powerTarget = model.phonePowerTarget
    Header("Phone", Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp))
    MachineSwitchRow("Radio on", powerTarget ?: (phone?.powered == true), true,
        enabled = enabled && model.device.phoneRadioSwitch && powerTarget == null, onChange = model::changePhonePower)
    phone?.simInserted?.let { inserted ->
        MachineSwitchRow("SIM inserted", inserted, true,
            enabled = enabled && !phone.powered && powerTarget == null, onChange = model::changePhoneSim)
    }

    var changingSignal by remember { mutableStateOf<Float?>(null) }
    val liveSignal = changingSignal ?: phone?.signal?.toFloat()
    Column(Modifier.padding(horizontal = 16.dp)) {
        Row {
            Text("Signal", Modifier.weight(1f))
            if (liveSignal != null) Text(liveSignal.roundToInt().toString())
        }
        Slider(value = liveSignal ?: 0f, enabled = enabled, valueRange = 0f..31f, steps = 30,
            onValueChange = { changingSignal = it },
            onValueChangeFinished = {
                changingSignal?.roundToInt()?.let(model::changePhoneSignal)
                changingSignal = null
            })
    }
}

@Composable
private fun ConnectionsSheet(model: RunningModel, state: RunningBarState, actions: RunningBarActions) {
    DisposableEffect(Unit) {
        model.startBluetoothRefresh()
        model.loadUsbCable()
        model.readUsbHost()
        model.readCradle()
        model.readSyncPorts()
        model.readHpCards()
        onDispose { model.stopBluetoothRefresh() }
    }
    var choosing by remember { mutableStateOf<LinkKind?>(null) }
    val device = model.device
    if (device.phoneRadio) PhoneControls(model)
    if (device.nokiaGeos) {
        val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri != null) model.nokiaPcLink(uri)
        }
        val backup = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
            if (uri != null) { actions.closeSheet(); model.nokiaPcBackup(uri) }
        }
        SheetAction("Back up over PC Link…", enabled = model.busy == null) { backup.launch("Nokia.zip") }
        if (!device.nokiaGeosMmc) {
            var restoreFile by rememberSaveable { mutableStateOf<android.net.Uri?>(null) }
            val restore = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> restoreFile = uri }
            SheetAction("Restore over PC Link…", enabled = model.busy == null) { restore.launch(arrayOf("*/*")) }
            restoreFile?.let { uri ->
                AlertDialog(
                    onDismissRequest = { restoreFile = null },
                    title = { Text("Restore Nokia") },
                    text = { Text("Replace the selected data on the Nokia with data from this backup?") },
                    confirmButton = { TextButton(onClick = {
                        restoreFile = null
                        actions.closeSheet()
                        model.nokiaPcRestore(uri)
                    }) { Text("Restore") } },
                    dismissButton = { TextButton(onClick = { restoreFile = null }) { Text("Cancel") } },
                )
            }
        }
        SheetAction("Share a file over PC Link…", enabled = model.busy == null) { pick.launch(arrayOf("*/*")) }
        SheetAction("Disconnect PC Link file share", enabled = model.busy == null) { model.nokiaPcLink() }
    }
    if (state.syncProtocol != null) {
        SheetAction(if (device.os == "newton-os") "Sync settings…" else "Sync settings") {
            actions.closeSheet()
            state.syncSettings = true
        }
    }
    else if (device.os == "newton-os" && !device.newtonDock) UnavailableRow("Sync settings…", device.newtonDockReason)
    if (device.id == "motorola-marco")
        UnavailableRow("ARDIS radio", "The ARDIS radio is unavailable on this Newton.")
    if (device.id == "siemens-notephone")
        UnavailableRow("Telephone", "The telephone is unavailable on this Newton.")
    if (device.id == "newton-mp130")
        UnavailableRow("TV remote", "TV remote infrared is unavailable on this Newton.")
    val messagingSession = remember(device.id) { com.rm.frond.FrondActivity.running?.messagingSession() }
    if (messagingSession != null) SheetAction("Messages") {
        actions.closeSheet()
        com.rm.frond.FrondActivity.running?.showMessages()
    }
    val debuggerShown = model.debugger.phase != NetRelay.Phase.OFF || model.debugger.error != null
    // Prints waiting for a choice come first, one row each, so the prints notice's Show lands on them.
    val ready = model.printSources.filter { it.held != null }
    if (ready.isNotEmpty()) {
        Header("Prints", Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp))
        for (jobs in ready) HeldRow(jobs, ready.size > 1)
        Header("Connections", Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp))
    }
    for (row in RunningSheets.connectionRows(device, model.usb.phase, debuggerShown)) {
        when (row) {
            ConnRow.BEAM -> {
                if (device.clieHhe && !device.infrared) {
                    UnavailableRow("Infrared beaming")
                    continue
                }
                val usable = RunningSheets.beamUsable(device, model.keyboard)
                val reason = if (usable) null else device.reasonFor(Device.INFRARED) ?: if (model.keyboard == true) RunningMenu.KEYBOARD_ON else null
                ListItem(
                    headlineContent = { Text("Infrared beaming", color = if (usable) Color.Unspecified else Faded) },
                    supportingContent = {
                        val jobs = model.irPrinter
                        val beam = model.beam
                        val status = when {
                            beam.choice == InfraredChoice.PRINTER && jobs != null -> "Printer, ${jobs.bytes} bytes received"
                            device.irPcLink && beam.choice == InfraredChoice.PHONE && beam.error == null ->
                                if (beam.native.startsWith("phone direct")) "PC Link: linked" else "PC Link: ready"
                            else -> portText(beam, model.beamRelay)
                        }
                        Text(reason ?: status,
                            color = if (usable) Color.Unspecified else Faded)
                    },
                    colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
                    modifier = if (usable) Modifier.clickableRow { choosing = LinkKind.BEAM } else Modifier,
                )
            }
            ConnRow.BLUETOOTH -> when {
                device.clieHhe && model.radio == "unavailable" -> UnavailableRow("Bluetooth", Device.IMAGE_REASON)
                device.clieHhe && !device.bluetooth -> UnavailableRow("Bluetooth")
                else -> ConnItem("Bluetooth", device.bluetooth,
                    if (device.bluetooth) bluetoothText(model.bluetooth, model.radio) else device.reasonFor(Device.BLUETOOTH)) {
                    choosing = LinkKind.BLUETOOTH
                }
            }
            ConnRow.SERIAL -> {
                if (device.clieHhe && !device.serialPort) {
                    UnavailableRow("Serial port")
                    continue
                }
                val jobs = model.plpPrinter
                val text = when {
                    !device.serialPort -> device.reasonFor(Device.SERIAL)
                    model.serialSync -> "Sync Manager"
                    model.serial.choice == InfraredChoice.PLP_PRINTER && model.serial.error == null && jobs != null ->
                        RunningSheets.pcPrinterText(jobs.state)
                    model.serial.choice == InfraredChoice.PRINTER && model.serial.error == null && model.serialPrinterJobs != null ->
                        RunningSheets.serialPrinterText(model.serialPrinterJobs.state)
                    else -> portText(model.serial, model.serialRelay)
                }
                ConnItem("Serial port", Peripherals.port(device, Device.SERIAL, model.faxFitted) != null,
                    if (model.faxFitted) "3Fax is fitted" else text) { choosing = LinkKind.SERIAL }
                if (!device.serialPort)
                    device.localTalkReason?.let { UnavailableRow("LocalTalk over UDP", it) }
            }
            ConnRow.USB -> if (device.h4350) H4350UsbRow(device)
                else if (device.collie) UnavailableRow("USB cable")
                else if (device.clieHhe && !device.usb) UnavailableRow("USB HotSync")
                else if (device.usbNetwork) {
                    val state = when {
                        !device.usb -> device.reasonFor(Device.USB)
                        model.usbCable -> if (device.ipaq210) "ActiveSync cable" else "On"
                        device.ipaq210 && model.usb.mode != BeamMode.Off -> relayText(model.usb)
                        else -> "Off"
                    }
                    ConnItem(if (device.maemo || device.folds) "USB cable" else "USB", device.usb, state) { choosing = LinkKind.USB }
                }
                else ConnItem(if (device.jornada720) "USB serial" else if (device.jornada820) "USB" else "USB HotSync", device.usb,
                    if (device.usb) (if (model.usbSync) "Sync Manager" else relayText(model.usb)) else device.reasonFor(Device.USB)) { choosing = LinkKind.USB }
            ConnRow.ZAURUS_USB -> {
                val cable = model.zaurusUsbCable
                val drive = if (!device.zaurusUsbHost || device.zaurusTosa) false else model.zaurusUsbDriveAttached
                val ready = model.busy == null && !model.waitingForGdb
                when {
                    drive == true -> ConnItem("USB cable", false, "USB flash drive inserted") { }
                    drive == null || cable == null -> SheetAction("Refresh USB cable", icon = Icons.Default.Refresh, enabled = ready) {
                        if (device.zaurus) model.readUsbHost()
                        model.loadUsbCable()
                    }
                    else -> ConnItem("USB cable", ready, cable.label) { choosing = LinkKind.USB }
                }
            }
            ConnRow.USB_RETRY -> SheetAction("Connect again") { UsbLink.retry() }
            ConnRow.USB_HOST -> IpaqUsbDockRow(model)
            ConnRow.USB_PORT -> model.printer?.let { PrinterRow(it, device) } ?: ConnItem("USB port", false, null) { }
            ConnRow.WIFI_MODULE -> model.printer?.let { WifiModuleRow(it) } ?: ConnItem("Wi-Fi", false, null) { }
            ConnRow.DEBUGGER -> ConnItem("Debugger", true, debuggerText(model.debugger)) { }
            ConnRow.CRADLE -> MachineSwitchRow("Cradle attached", model.cradleAttached == true, true,
                enabled = model.cradleAttached != null && model.busy == null && !model.waitingForGdb,
                onChange = model::changeCradle)
            ConnRow.HOTSYNC -> SheetAction("HotSync", enabled = !model.outOfCradle) { actions.closeSheet(); model.hotSync() }
        }
    }
    if (device.hp360lx || device.jornada) {
        val adapter = device.hp360lx && model.hpCfSocket == "pc-card"
        val ready = model.busy == null && !model.waitingForGdb && (device.jornada || model.hpCfSocket != null)
        MachineSwitchRow("PC Card modem", model.hpPcCard == "modem", true,
            enabled = ready && !adapter && model.hpPcCard in listOf("off", "modem"),
            onChange = model::changeHpPcCard)
        MachineSwitchRow("PC Card Ethernet", model.hpPcCard == "ethernet", true,
            enabled = ready && !adapter && model.hpPcCard in listOf("off", "ethernet"),
            onChange = model::changeHpEthernet)
    }
    if (device.threeFax) {
        if (model.faxFitted) {
            val context = LocalContext.current
            SheetAction("3Fax pages") {
                actions.closeSheet()
                MessagingCentre.launch(context, faxes = true)
            }
        } else ConnItem("3Fax", false, "Choose a 3Fax ROM when adding the device.") { }
    }
    if (device.clieHhe) UnavailableRow("USB Data Import", Device.HARDWARE_REASON)
    device.reasonFor(Device.PHS)?.let { UnavailableRow("PHS card", it) }
    PendingPalmConnections(device)
    if (device.pendingUsb.isNotEmpty()) {
        ConnItem(device.pendingUsb, false, Device.HARDWARE_REASON) { }
    }
    val psionCardIdle = model.busy == null && !model.waitingForGdb
    val gsmIn = model.netPadGsmState in listOf("inserted", "connected")
    val waveLan = model.waveLanState
    val waveLanIn = waveLan == "inserted" || waveLan == "connected"
    val modemIn = model.psionPcModem == "modem"
    val ethernetIn = model.netBookEthernet == "ethernet"
    if (device.psionSeries7Family || device.netPad) {
        LaunchedEffect(model) {
            if (device.psionSeries7Family) model.readCard()
            while (true) {
                model.refreshWaveLan()
                model.refreshPsionPcCards()
                if (device.netPad) model.refreshNetPadGsm()
                delay(1000)
            }
        }
    }
    if (device.psionSeries7Family) {
        MachineSwitchRow("PC Card modem", modemIn, true,
            enabled = psionCardIdle && model.cardChange("modem", !modemIn) != null,
            onChange = model::changePsionPcModem)
    }
    if (device.netBook) {
        MachineSwitchRow("PC Card Ethernet", ethernetIn, true,
            enabled = psionCardIdle && model.cardChange("ethernet", !ethernetIn) != null,
            onChange = model::changeNetBookEthernet)
    }
    if (device.psionWaveLan) {
        MachineSwitchRow("WaveLAN Wi-Fi", waveLanIn, true,
            enabled = psionCardIdle && model.cardChange("wavelan", !waveLanIn) != null,
            note = if (waveLan == "connected") "Connected" else null,
            reason = if (gsmIn) "Eject the GSM card first." else null,
            onChange = model::changeWaveLan)
    } else if (device.series7) {
        ConnItem("WaveLAN Wi-Fi", false, Device.IMAGE_REASON) { }
    }
    if (device.netPad) {
        val gsm = model.netPadGsmState
        val inserted = gsm == "inserted" || gsm == "connected"
        MachineSwitchRow("GSM/GPRS", inserted, true,
            enabled = psionCardIdle && model.cardChange("gsm", !inserted) != null,
            note = if (gsm == "connected") "Connected" else null,
            reason = when {
                gsm == "unsupported" -> Device.IMAGE_REASON
                waveLanIn -> "Eject the WaveLAN card first."
                else -> null
            },
            onChange = model::changeNetPadGsm)
        ConnItem("Fast IR dock", false, Device.IMAGE_REASON) { }
    }
    choosing?.let { LinkChoiceDialog(it, model) { choosing = null } }
    if (device.nokiaE90) {
        UnavailableRow("Calls and messages")
        UnavailableRow("Sync")
        UnavailableRow("Wi-Fi")
        UnavailableRow("Internal GPS receiver")
    }
    if (device.nokiaN900) {
        UnavailableRow("Cellular calls and SMS", "Maemo runs without a SIM.")
        UnavailableRow("Internal GPS receiver")
        UnavailableRow("DSP video")
        UnavailableRow("TV-out")
    }
    if (device.rx5915) model.springboardGps?.let { gps ->
        SpringboardGpsRows(gps, model.busy == null && !model.waitingForGdb && !gps.changing, "Location", offChoice = true)
    }
    if (device.nokiaN8x0 || device.nokiaN900) {
        UnavailableRow("High-speed USB cable", "The virtual USB cable runs at full speed.")
        val ready = model.busy == null && !model.waitingForGdb
        if (device.id == "nokia-n810") {
            UnavailableRow("Internal GPS receiver", "Use Serial GPS for virtual fixes.")
            model.springboardGps?.let { gps -> SpringboardGpsRows(gps, ready && !gps.changing, "Serial GPS", "Host location") }
        } else {
            var choosingFrequency by remember { mutableStateOf(false) }
            var frequency by remember { mutableStateOf("98.8") }
            val hz = frequency.toDoubleOrNull()?.let { (it * 1_000_000).toInt() } ?: 0
            val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
                if (uri != null) model.setMaemoFm(hz, uri)
            }
            ConnItem("FM station audio…", ready, null) { choosingFrequency = true }
            ConnItem("Disconnect FM station", ready, null) { model.setMaemoFm(0, null) }
            UnavailableRow("Live FM receiver", "Choose a WAV as the FM station source.")
            if (choosingFrequency) AlertDialog(
                onDismissRequest = { choosingFrequency = false },
                title = { Text("FM station audio") },
                text = { OutlinedTextField(frequency, { frequency = it }, label = { Text("Frequency (MHz)") }, singleLine = true) },
                confirmButton = {
                    TextButton(onClick = {
                        choosingFrequency = false
                        pick.launch(arrayOf("audio/wav", "audio/x-wav"))
                    }, enabled = hz in 87_500_000..108_000_000) { Text("Choose WAV") }
                },
                dismissButton = { TextButton(onClick = { choosingFrequency = false }) { Text("Cancel") } },
            )
        }
    }

}

@Composable
private fun IpaqUsbDockRow(model: RunningModel) {
    val device = model.device
    val kind = model.ipaqUsbDock?.substringBefore(' ')
    val busy = model.busy != null || model.waitingForGdb
    val labels = mapOf("off" to "Off", "drive" to "USB flash drive", "keyboard" to "Keyboard",
        "mouse" to "Mouse", "printer" to "Printer")
    val options = Peripherals.dockChoices(device, kind).map { it to labels.getValue(it) }
    var picking by remember { mutableStateOf(false) }
    val image = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.insertUsbDrive(uri)
    }
    val print = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        if (uri != null) model.saveIpaqPrint(uri)
    }
    if (kind == "printer") LaunchedEffect(Unit) {
        while (true) {
            kotlinx.coroutines.delay(1000)
            if (model.busy == null) model.readUsbHost()
        }
    }
    val title = if (device.nokiaN8x0 || device.jornada820) "USB host" else "USB dock"
    ConnItem(title, device.runs(Device.USB_HOST) && !busy && kind != null,
        device.reasonFor(Device.USB_HOST) ?: options.firstOrNull { it.first == kind }?.second) { picking = true }
    if (kind == null && device.runs(Device.USB_HOST))
        SheetAction("Refresh $title", icon = Icons.Default.Refresh, enabled = !busy) { model.readUsbHost() }
    if (device.nokiaN8x0) ConnItem("USB printer", false, "The stock Diablo kernel has no USB printer driver.") {}
    if (model.ipaqPrintReady)
        SheetAction("Save print output…", enabled = !busy) { print.launch("print.prn") }
    if (picking && kind != null) {
        ConnectionChoiceDialog(title, kind, { picking = false },
            options) {
            picking = false
            if (it != kind) {
                if (it == "drive") image.launch(arrayOf("*/*"))
                else model.changeIpaqUsbDock(it)
            }
        }
    }
}

@Composable
private fun SheetAction(label: String, iconRes: Int? = null, icon: androidx.compose.ui.graphics.vector.ImageVector? = null, enabled: Boolean = true, reason: String? = null, onClick: () -> Unit) {
    ListItem(
        headlineContent = { Text(label) },
        supportingContent = if (!enabled && reason != null) ({ Text(reason) }) else null,
        leadingContent = when {
            iconRes != null -> ({ Icon(painterResource(iconRes), contentDescription = null) })
            icon != null -> ({ Icon(icon, contentDescription = null) })
            else -> null
        },
        colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
        modifier = if (enabled) Modifier.clickableRow(onClick = onClick) else Modifier.alpha(0.38f).semantics { disabled() },
    )
}

fun cardIconRes(icon: RunningSheets.CardIcon) = when (icon) {
    RunningSheets.CardIcon.IN -> R.drawable.ic_card_in
    RunningSheets.CardIcon.OUT -> R.drawable.ic_card_out
    RunningSheets.CardIcon.EJECTED -> R.drawable.ic_card_ejected
    RunningSheets.CardIcon.NONE -> R.drawable.ic_card_none
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun H4350UsbRow(device: Device) {
    val reason = device.reasonFor(Device.USB).orEmpty()
    TooltipBox(
        positionProvider = TooltipDefaults.rememberPlainTooltipPositionProvider(),
        tooltip = { PlainTooltip { Text(reason) } },
        state = rememberTooltipState(),
    ) {
        ConnItem("USB ActiveSync", false, reason) {}
    }
}

@Composable
private fun ConnItem(title: String, usable: Boolean, text: String?, onClick: () -> Unit) = ListItem(
    headlineContent = { Text(title, color = if (usable) Color.Unspecified else Faded) },
    supportingContent = text?.let { { Text(it, color = if (usable) Color.Unspecified else MaterialTheme.colorScheme.onSurfaceVariant) } },
    colors = androidx.compose.material3.ListItemDefaults.colors(containerColor = Color.Transparent),
    modifier = if (usable) Modifier.clickableRow(onClick = onClick) else Modifier,
)

