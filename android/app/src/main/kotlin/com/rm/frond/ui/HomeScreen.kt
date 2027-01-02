package com.rm.frond.ui

import android.net.Uri
import android.text.format.DateUtils
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.ListItemDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import kotlinx.coroutines.launch
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.focus.focusRequester
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rm.frond.ExportMessage
import com.rm.frond.CardChoice
import com.rm.frond.CardChoices
import com.rm.frond.Cards
import com.rm.frond.Device
import com.rm.frond.MachineBackup
import com.rm.frond.HomeModel
import com.rm.frond.NokiaGeosMmc
import com.rm.frond.Session
import com.rm.frond.SettingsTransfer
import com.rm.frond.Sessions

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun HomeScreen(model: HomeModel) {
    val context = LocalContext.current
    val snackbar = remember { SnackbarHostState() }
    var menu by remember { mutableStateOf(false) }
    var busy by model::copying
    // The dialogs keep the machine's id so they survive a rotation.
    var renamingId by rememberSaveable { mutableStateOf<String?>(null) }
    var deletingId by rememberSaveable { mutableStateOf<String?>(null) }
    var exporting by remember { mutableStateOf<Session?>(null) }
    var duplicatingId by rememberSaveable { mutableStateOf<String?>(null) }
    val renaming = model.sessions.firstOrNull { it.id == renamingId }
    val deleting = model.sessions.firstOrNull { it.id == deletingId }
    val duplicating = model.sessions.firstOrNull { it.id == duplicatingId }

    val importSession = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        val app = context.applicationContext
        model.runCopy("Couldn't import the machine", "Machine imported") { Sessions.import(app, uri) }
    }
    val exportSession = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        val s = exporting
        exporting = null
        if (uri == null || s == null) return@rememberLauncherForActivityResult
        val app = context.applicationContext
        model.runCopy("Couldn't export the machine", "Machine exported", reload = false) { Sessions.export(app, s, uri) }
    }
    // Settings export and import. The machine a row's export or import is for is kept while the file picker is open.
    val scope = rememberCoroutineScope()
    var askExport by remember { mutableStateOf(false) }
    var settingsForId by rememberSaveable { mutableStateOf<String?>(null) }
    var plan by remember { mutableStateOf<SettingsTransfer.Plan?>(null) }
    val app = context.applicationContext
    var mmcForId by rememberSaveable { mutableStateOf<String?>(null) }
    var mmcImage by rememberSaveable { mutableStateOf<String?>(null) }
    fun changeMmc(session: Session, image: Uri?, outgoing: Uri?) {
        model.runJob("Changing MMC", "Couldn't change the MMC", "MMC changed") { _, progress ->
            NokiaGeosMmc.change(app, session, image, outgoing, progress)
        }
    }
    val keepMmc = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        val session = model.sessions.firstOrNull { it.id == mmcForId }
        val image = mmcImage?.let(Uri::parse)
        mmcForId = null
        mmcImage = null
        if (uri != null && session != null) changeMmc(session, image, uri)
    }
    val chooseMmc = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val session = model.sessions.firstOrNull { it.id == mmcForId }
        if (session != null && uri != null && NokiaGeosMmc.hasCard(session)) {
            mmcImage = uri.toString()
            keepMmc.launch("mmc.img")
        } else {
            mmcForId = null
            if (session != null && uri != null) changeMmc(session, uri, null)
        }
    }
    val backup = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        if (uri != null) model.runJob("Backing up machines", "Machine backup", "Machines backed up", reload = false) { _, progress ->
            MachineBackup.save(app, uri, progress)
        }
    }
    val restore = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.runJob("Restoring machines", "Machine restore", "Machines restored") { _, progress ->
            MachineBackup.restore(app, uri, progress)
        }
    }
    fun fail(text: String) { model.alert = "Settings" to text }
    fun writeJob(done: String, work: () -> Unit) {
        scope.launch {
            val error = withContext(Dispatchers.IO) { try { work(); null } catch (e: ExportMessage) { e.message!! } catch (e: Exception) { "Couldn't write the settings." } }
            if (error != null) fail(error) else model.notice = done
        }
    }
    val exportAllFile = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        if (uri != null) writeJob("Settings exported") { SettingsTransfer.write(app, uri) { SettingsTransfer.allText(app) } }
    }
    val exportTree = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) writeJob("Settings exported") { SettingsTransfer.writeFolder(app, uri) }
    }
    val exportMachineFile = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        val s = model.sessions.firstOrNull { it.id == settingsForId }
        settingsForId = null
        if (uri != null && s != null) writeJob("Settings exported") { SettingsTransfer.write(app, uri) { SettingsTransfer.machineText(app, s) ?: throw java.io.IOException() } }
    }
    fun planFrom(uri: android.net.Uri, make: (String) -> Pair<String?, SettingsTransfer.Plan?>) {
        scope.launch {
            val result = withContext(Dispatchers.IO) {
                try { make(SettingsTransfer.read(app, uri)) } catch (e: Exception) { "Couldn't read that file." to null }
            }
            result.first?.let { fail(it); return@launch }
            val found = result.second ?: return@launch
            if (!found.changed) model.alert = "Import settings" to ("Nothing to change.\n\n" + found.lines.joinToString("\n")) else plan = found
        }
    }
    val importAllFile = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) planFrom(uri) { SettingsTransfer.planAll(app, it) }
    }
    val importMachineFile = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val s = model.sessions.firstOrNull { it.id == settingsForId }
        settingsForId = null
        if (uri != null && s != null) planFrom(uri) { SettingsTransfer.planMachine(app, s, it) }
    }
    // Cleared after the snackbar has shown: clearing it first would leave composition and cancel it.
    val notice = model.notice
    LaunchedEffect(notice) {
        if (notice == null) return@LaunchedEffect
        try {
            snackbar.showSnackbar(notice)
        } finally {
            if (model.notice == notice) model.notice = null
        }
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Frond") },
                actions = {
                    Box {
                        IconButton(onClick = { menu = true }) { Icon(Icons.Default.MoreVert, contentDescription = "More") }
                        DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                            DropdownMenuItem(text = { Text("Import machine…") }, onClick = {
                                menu = false
                                importSession.launch(arrayOf("*/*"))
                            })
                            DropdownMenuItem(text = { Text("Back up machines…") },
                                enabled = !busy && !model.running && model.sessions.any { it.saved && !it.old }, onClick = {
                                    menu = false
                                    backup.launch("Frond machines.zip")
                                })
                            DropdownMenuItem(text = { Text("Restore machines…") }, enabled = !busy && !model.running, onClick = {
                                menu = false
                                restore.launch(arrayOf("*/*"))
                            })
                            DropdownMenuItem(text = { Text("Export settings…") }, enabled = !busy && !model.running, onClick = {
                                menu = false
                                askExport = true
                            })
                            DropdownMenuItem(text = { Text("Import settings…") }, enabled = !busy && !model.running, onClick = {
                                menu = false
                                importAllFile.launch(arrayOf("*/*"))
                            })
                            DropdownMenuItem(text = { Text("Cards…") }, onClick = {
                                menu = false
                                model.openCards()
                            })
                            DropdownMenuItem(text = { Text("Paired Fronds…") }, onClick = {
                                menu = false
                                model.openConnections()
                            })
                            DropdownMenuItem(text = { Text("Messaging Centre…") }, onClick = {
                                menu = false
                                com.rm.frond.MessagingCentre.launch(context)
                            })
                            DropdownMenuItem(text = { Text("Sync Manager…") }, onClick = {
                                menu = false
                                model.syncManagerOpen = true
                            })
                            DropdownMenuItem(text = { Text("Firmware…") }, onClick = {
                                menu = false
                                model.openFirmware()
                            })
                            DropdownMenuItem(text = { Text("Settings…") }, onClick = {
                                menu = false
                                model.settingsOpen = true
                            })
                            DropdownMenuItem(text = { Text("About…") }, onClick = {
                                menu = false
                                model.aboutOpen = true
                            })
                        }
                    }
                },
            )
        },
        snackbarHost = { SnackbarHost(snackbar) },
        floatingActionButton = {
            ExtendedFloatingActionButton(
                text = { Text("Add machine") },
                icon = { Icon(Icons.Default.Add, contentDescription = null) },
                containerColor = MaterialTheme.colorScheme.primary,
                contentColor = MaterialTheme.colorScheme.onPrimary,
                onClick = { model.addMachine() },
            )
        },
    ) { padding ->
        LazyColumn(Modifier.padding(padding).fillMaxSize()) {
            item(key = "header") { Header("Machines", Modifier.padding(start = 16.dp, top = 8.dp)) }
            items(model.sessions, key = { it.id }) { s ->
                SessionRow(s, onMenu = { model.refreshRunning() }, editable = !busy && !model.running, onEdit = { model.edit(it) }, onOpen = { model.start(s) }, onRename = { renamingId = it.id }, onDuplicate = {
                    duplicatingId = it.id
                }, onDelete = { deletingId = it.id }, onExportSettings = {
                    settingsForId = it.id
                    exportMachineFile.launch(SettingsTransfer.fileName(it.name))
                }, onImportSettings = {
                    settingsForId = it.id
                    importMachineFile.launch(arrayOf("*/*"))
                }, onExport = {
                    exporting = it
                    exportSession.launch("${it.name}.zip")
                }, onMmc = { session, remove ->
                    mmcForId = session.id
                    mmcImage = null
                    if (remove) keepMmc.launch("mmc.img") else chooseMmc.launch(arrayOf("*/*"))
                })
            }
            if (model.sessions.isEmpty()) item(key = "empty") { EmptyNote("No machines yet. Tap Add machine to set one up.") }
            item { Spacer(Modifier.size(80.dp)) }
        }
    }

    CopyingDialog(model)
    if (askExport) {
        AlertDialog(
            onDismissRequest = { askExport = false },
            title = { Text("Export settings") },
            text = { Text("Put everything in one file, or make one file for the app and one for each machine?") },
            confirmButton = { TextButton(onClick = { askExport = false; exportAllFile.launch("Frond settings.json") }) { Text("One file") } },
            dismissButton = {
                Row {
                    TextButton(onClick = { askExport = false }) { Text("Cancel") }
                    TextButton(onClick = { askExport = false; exportTree.launch(null) }) { Text("Separate files") }
                }
            },
        )
    }
    plan?.let { p ->
        AlertDialog(
            onDismissRequest = { plan = null },
            title = { Text("These settings will change") },
            text = { Text(p.lines.joinToString("\n"), Modifier.verticalScroll(rememberScrollState())) },
            confirmButton = {
                TextButton(onClick = {
                    plan = null
                    scope.launch {
                        val failed = withContext(Dispatchers.IO) {
                            try { p.apply() } catch (e: Exception) { listOf("Couldn't save the settings.") }
                        }
                        model.reload()
                        if (failed.isEmpty()) model.notice = "Settings imported"
                        else model.alert = "Some settings weren't saved" to failed.joinToString("\n")
                    }
                }) { Text("Apply") }
            },
            dismissButton = { TextButton(onClick = { plan = null }) { Text("Cancel") } },
        )
    }
    model.alert?.let { (title, text) ->
        AlertDialog(
            onDismissRequest = { model.alert = null },
            title = { Text(title) },
            text = { Text(text) },
            confirmButton = { TextButton(onClick = { model.alert = null }) { Text("OK") } },
        )
    }
    renaming?.let { s ->
        // Starts with the whole name selected, so typing replaces it.
        var name by rememberSaveable(s.id, stateSaver = TextFieldValue.Saver) { mutableStateOf(TextFieldValue(s.name, TextRange(0, s.name.length))) }
        AlertDialog(
            onDismissRequest = { renamingId = null },
            title = { Text("Rename") },
            text = {
                val focus = remember { FocusRequester() }
                OutlinedTextField(name, { name = it }, singleLine = true, modifier = Modifier.fillMaxWidth().focusRequester(focus))
                LaunchedEffect(Unit) { focus.requestFocus() }
            },
            confirmButton = {
                TextButton(onClick = {
                    Sessions.rename(context, s, name.text)
                    renamingId = null
                    model.reload()
                }) { Text("Rename") }
            },
            dismissButton = { TextButton(onClick = { renamingId = null }) { Text("Cancel") } },
        )
    }
    duplicating?.let { s ->
        // A machine with a card asks what the copy gets (Link first); one without is copied at once.
        val choices = produceState<List<CardChoice>?>(null, s.id) {
            value = withContext(Dispatchers.IO) { CardChoices.duplicateChoices(Sessions.folder(context), s.folder) }
        }.value
        // The card's name and the name Copy would give its copy.
        val names = produceState<Pair<String, String>?>(null, s.id) {
            value = withContext(Dispatchers.IO) {
                val sessions = Sessions.folder(context)
                // Two cards: the copies' names aren't given.
                val all = CardChoices.cardNamesOf(sessions, s.folder)
                all.takeIf { it.isNotEmpty() }?.let { it.joinToString(" and ") to if (it.size > 1) "" else Cards.freeCardName(Cards.libraryFor(sessions), it[0]) }
            }
        }.value
        val duplicate: (CardChoice) -> Unit = { choice ->
            duplicatingId = null
            val app = context.applicationContext
            model.runCopy("Couldn't duplicate the machine", null, cancellable = true) { cancelled -> Sessions.duplicate(app, s, cancelled, choice) }
        }
        when {
            choices == null -> Unit
            choices.isEmpty() -> LaunchedEffect(s.id) { duplicate(CardChoice.COPY) }
            else -> ChoiceDialog("Duplicate ${s.name}", choices, { CardChoices.choiceLabel(it) }, "Duplicate",
                onDismiss = { duplicatingId = null }, note = {
                    CardChoices.duplicateClause(it, names?.first ?: "its card", names?.second ?: "a copy of its card", s.name)
                }, onChoose = duplicate)
        }
    }
    deleting?.let { s ->
        val clause = produceState<String?>(null, s.id) {
            value = withContext(Dispatchers.IO) { CardChoices.deleteClause(Sessions.folder(context), s.folder) }
        }.value
        AlertDialog(
            onDismissRequest = { deletingId = null },
            title = { Text("Delete ${s.name}?") },
            text = { Text("Its saved state and settings are deleted." + (clause?.let { " $it" } ?: "")) },
            confirmButton = {
                TextButton(colors = ButtonDefaults.textButtonColors(contentColor = MaterialTheme.colorScheme.error), onClick = {
                    deletingId = null
                    val app = context.applicationContext
                    // Its card goes back to Cards first, which can mean a copy.
                    model.runCopy("Couldn't delete the machine", null, cancellable = true) { cancelled -> Sessions.delete(app, s, cancelled) }
                }) { Text("Delete") }
            },
            dismissButton = { TextButton(onClick = { deletingId = null }) { Text("Cancel") } },
        )
    }

}

@Composable
private fun SessionRow(
    s: Session,
    editable: Boolean,
    onMenu: () -> Unit,
    onEdit: (Session) -> Unit,
    onOpen: () -> Unit,
    onRename: (Session) -> Unit,
    onDuplicate: (Session) -> Unit,
    onDelete: (Session) -> Unit,
    onExport: (Session) -> Unit,
    onExportSettings: (Session) -> Unit,
    onImportSettings: (Session) -> Unit,
    onMmc: (Session, Boolean) -> Unit,
) {
    val context = LocalContext.current
    var menu by remember { mutableStateOf(false) }
    // The device is left out when the machine is still called that.
    val device = s.device?.label?.takeIf { it != s.name }
    val detail = if (s.old) {
        listOfNotNull(device, "Saved by an older Frond").joinToString(" · ")
    } else if (s.saved) {
        val at = DateUtils.formatDateTime(
            context, s.savedAt,
            DateUtils.FORMAT_SHOW_DATE or DateUtils.FORMAT_SHOW_TIME or DateUtils.FORMAT_ABBREV_MONTH,
        )
        listOfNotNull(device, "Saved $at", String.format(java.util.Locale.getDefault(), "%.1f MB", s.size / 1_000_000.0)).joinToString(" · ")
    } else listOfNotNull(device, "Not saved").joinToString(" · ")
    ListItem(
        headlineContent = { Text(s.name, maxLines = 1, overflow = TextOverflow.Ellipsis) },
        supportingContent = { Text(detail, maxLines = 1, overflow = TextOverflow.Ellipsis) },
        leadingContent = { Marker(if (s.saved && !s.old) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outlineVariant) },
        trailingContent = {
            Box {
                IconButton(onClick = { onMenu(); menu = true }) { Icon(Icons.Default.MoreVert, contentDescription = "More") }
                DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                    DropdownMenuItem(text = { Text("Edit settings…") }, enabled = editable && !s.old, onClick = { menu = false; onEdit(s) })
                    DropdownMenuItem(text = { Text("Rename…") }, enabled = !s.old, onClick = { menu = false; onRename(s) })
                    DropdownMenuItem(text = { Text("Duplicate") }, enabled = editable && !s.old, onClick = { menu = false; onDuplicate(s) })
                    DropdownMenuItem(text = { Text("Export…") }, enabled = s.saved && !s.old, onClick = { menu = false; onExport(s) })
                    DropdownMenuItem(text = { Text("Export settings…") }, enabled = editable && !s.old, onClick = { menu = false; onExportSettings(s) })
                    DropdownMenuItem(text = { Text("Import settings…") }, enabled = editable && !s.old, onClick = { menu = false; onImportSettings(s) })
                    if (s.saved && s.device?.nokiaGeosMmc == true) {
                        DropdownMenuItem(text = { Text("Change MMC…") }, enabled = editable && !s.old, onClick = {
                            menu = false
                            onMmc(s, false)
                        })
                        DropdownMenuItem(text = { Text("Remove MMC…") }, enabled = editable && !s.old && NokiaGeosMmc.hasCard(s), onClick = {
                            menu = false
                            onMmc(s, true)
                        })
                    }
                    DropdownMenuItem(text = { Text("Delete") }, onClick = { menu = false; onDelete(s) })
                }
            }
        },
        modifier = Modifier.clickableRow(onClick = onOpen, onLongClick = { if (!s.old) onRename(s) }),
    )
}

// A thin upright bar at the start of a row, like Whelk's group colour.
@Composable
fun Marker(colour: androidx.compose.ui.graphics.Color) {
    Box(Modifier.size(width = 4.dp, height = 40.dp).background(colour))
}

@Composable
fun Header(text: String, modifier: Modifier = Modifier) {
    Text(
        text.uppercase(),
        style = MaterialTheme.typography.labelLarge.copy(letterSpacing = 1.5.sp),
        color = MaterialTheme.colorScheme.primary,
        modifier = modifier.padding(vertical = 8.dp),
    )
}

@Composable
fun EmptyNote(text: String) {
    Text(
        text,
        style = MaterialTheme.typography.bodyMedium,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
        modifier = Modifier.padding(16.dp),
    )
}

@Composable
fun Progress() {
    Box(Modifier.fillMaxWidth().padding(8.dp), contentAlignment = Alignment.Center) {
        androidx.compose.material3.CircularProgressIndicator()
    }
}

@OptIn(ExperimentalFoundationApi::class)
fun Modifier.clickableRow(onLongClick: (() -> Unit)? = null, onClick: () -> Unit): Modifier =
    this.combinedClickable(onClick = onClick, onLongClick = onLongClick)
