package com.rm.frond.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.text.style.TextOverflow
import com.rm.frond.Device
import com.rm.frond.DeviceEmulator
import com.rm.frond.HostAudio
import com.rm.frond.MdePorts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.ui.text.input.KeyboardType
import com.rm.frond.DocumentHost
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import androidx.compose.runtime.rememberCoroutineScope
import com.rm.frond.Firmware
import androidx.compose.material3.OutlinedTextField
import com.rm.frond.HomeModel
import com.rm.frond.HostFiles
import com.rm.frond.ShareGrants
import com.rm.frond.BluetoothChoice
import com.rm.frond.InfraredChoice
import com.rm.frond.NetworkMode
import com.rm.frond.WifiSecurity
import com.rm.frond.SyncProtocol
import com.rm.frond.supportsNetworkHotSync
import com.rm.frond.LinkStore
import com.rm.frond.MachineRows
import com.rm.frond.PsionProImages
import com.rm.frond.Sessions
import com.rm.frond.sessionFile
import com.rm.frond.ZaurusCf

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun MachineSettingsScreen(model: HomeModel) {
    val draft = model.machineDraft ?: return
    val context = LocalContext.current
    val editing = draft.sessionId != null
    var syncOpen by rememberSaveable { mutableStateOf(false) }
    val syncDevice by produceState(draft.device.copy(emateDiagnostics = editing && draft.device.id == "apple-emate300"),
        draft.sessionId, draft.device) {
        val id = draft.sessionId
        value = if (id != null && draft.device.id == "apple-emate300") withContext(Dispatchers.IO) {
            Firmware.runningDevice(draft.device, sessionFile(Sessions.machine(context, id)),
                Firmware.primaryFirmware(context, draft.device))
        } else draft.device
    }
    val syncId = draft.sessionId?.takeIf { SyncProtocol.forDevice(syncDevice) != null }
    if (syncOpen && syncId != null) SyncDeviceDialog(syncId, onClose = { syncOpen = false },
        protocol = SyncProtocol.forDevice(syncDevice), networkHotSync = draft.device.supportsNetworkHotSync(),
        hasContacts = draft.device.psionContacts, machineTransport = draft.device.deviceEmulator)
    val form = rememberFirmwareForm(model)
    // Adding: the settings follow once the device is chosen or found from the firmware.
    val known = editing || form.device != null
    form.onDevice = { model.chooseMachine(it) }
    val zSetup = known && !editing && draft.device.zaurus
    val psionBootSetup = known && !editing && draft.device.psionBootFiles
    val nokiaGeosSetup = known && !editing && draft.device.nokiaGeosMmc
    val ready = if (zSetup) draft.zaurus.ready(draft.device) else model.firmwareReady[draft.device] == true
    val th55Bluetooth by produceState<Boolean?>(null, draft.device.id, form.nor, form.busy, ready) {
        value = if (draft.device.id != "sony-clie-th55" || form.busy || editing) null else withContext(Dispatchers.IO) {
            val archive = if (form.nor != null) Firmware.picked(context) else Firmware.primaryFirmware(context, draft.device)
            Firmware.clieHheBluetooth(archive)
        }
    }
    val pickNand = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.chooseZaurusImages { it.copy(nand = uri.toString()) }
    }
    val pickCf = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.chooseZaurusImages { it.copy(cf = uri.toString()) }
    }
    val pickProm = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.chooseZaurusImages { it.copy(prom = uri.toString()) }
    }
    val pickHdd1 = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.chooseZaurusImages { it.copy(hdd1 = uri.toString()) }
    }
    val pickPsionBoot = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.choosePsionBoot { it.copy(uri = uri.toString()) }
    }
    val pickPsionCf = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.choosePsionBoot { it.copy(existingCf = uri.toString()) }
    }
    val pickNokiaGeosMmc = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.chooseNokiaGeosMmc(uri.toString())
    }
    val pickThreeLink = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.chooseSiboAccessories { it.copy(link = uri.toString(), fax = null) }
    }
    val pickThreeFax = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.chooseSiboAccessories { it.copy(fax = uri.toString(), link = null) }
    }
    val pickAcornSpell = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.chooseSiboAccessories { it.copy(spell = uri.toString()) }
    }
    if (zSetup || psionBootSetup || nokiaGeosSetup || known && !editing && draft.device.threeLinkRom) CopyingDialog(model)
    model.alert?.let { (title, text) ->
        AlertDialog(onDismissRequest = { model.alert = null }, title = { Text(title) }, text = { Text(text) },
            confirmButton = { TextButton(onClick = { model.alert = null }) { Text("OK") } })
    }
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(if (editing) "Edit settings" else "Add machine", maxLines = 1, overflow = TextOverflow.Ellipsis) },
                navigationIcon = {
                    TextButton(onClick = { model.cancelMachine() }) { Text("Cancel") }
                },
                actions = {
                    val canAdd = when {
                        editing -> true
                        !known -> false
                        zSetup -> ready
                        else -> (if (form.hasPicks) form.canImport else ready) && (!psionBootSetup || draft.psionBoot.uri != null)
                    }
                    TextButton(onClick = {
                        if (editing || zSetup || !form.hasPicks) model.saveMachine()
                        else form.import { _, image ->
                            // The image just added is the one the machine uses.
                            if (image != null) model.machineDraft?.let {
                                model.changeMachineSettings(it.settings.copy(deviceEmulatorSettings = it.settings.deviceEmulatorSettings.copy(image = image)))
                            }
                            model.saveMachine()
                        }
                    }, enabled = !model.copying && !model.running && !form.busy && canAdd) {
                        Text(if (editing) "Save" else "Add")
                    }
                },
            )
        },
    ) { padding ->
        Column(Modifier.padding(padding).fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp)) {
            if (!editing) FirmwareRows(form, zaurus = true, stored = ready)
            if (form.busy) Progress()
            if (known) {
                if (!editing && draft.device.threeLinkRom) {
                    val picks = draft.siboAccessories
                    SetupImagePicker("3-Link ROM (optional)", picks.link) { pickThreeLink.launch(arrayOf("*/*")) }
                    if (picks.link != null)
                        TextButton(onClick = { model.chooseSiboAccessories { it.copy(link = null) } }) { Text("Clear 3-Link ROM") }
                    if (draft.device.threeFax) {
                        SetupImagePicker("3Fax ROM (optional)", picks.fax) { pickThreeFax.launch(arrayOf("*/*")) }
                        if (picks.fax != null)
                            TextButton(onClick = { model.chooseSiboAccessories { it.copy(fax = null) } }) { Text("Clear 3Fax ROM") }
                    }
                    if (draft.device.acornSpell) {
                        SetupImagePicker("Acorn Spell SSD (optional)", picks.spell) { pickAcornSpell.launch(arrayOf("*/*")) }
                        if (picks.spell != null)
                            TextButton(onClick = { model.chooseSiboAccessories { it.copy(spell = null) } }) { Text("Clear Acorn Spell SSD") }
                    }
                }
                if (nokiaGeosSetup) {
                    SetupImagePicker("MMC image (optional)", draft.nokiaGeosMmcUri) { pickNokiaGeosMmc.launch(arrayOf("*/*")) }
                    if (draft.nokiaGeosMmcUri != null)
                        TextButton(onClick = { model.chooseNokiaGeosMmc(null) }) { Text("Clear MMC image") }
                }
                if (psionBootSetup) {
                    val pick = draft.psionBoot
                    Header("Boot images")
                    if (draft.device.netBook) {
                        SetupImagePicker("OS image (OS.IMG or ZIP)", pick.uri) { pickPsionBoot.launch(arrayOf("*/*")) }
                        SetupImagePicker("CompactFlash image (optional)", pick.existingCf) { pickPsionCf.launch(arrayOf("*/*")) }
                        if (pick.existingCf != null) TextButton(onClick = { model.choosePsionBoot { it.copy(existingCf = null) } }) {
                            Text("Clear CompactFlash image")
                        }
                    } else {
                        Choice("Boot source", pick.source, PsionProImages.Source.entries, { it.label }) { source ->
                            if (pick.source != source) model.choosePsionBoot { PsionProImages.Pick(source) }
                        }
                        SetupImagePicker(pick.source.inputLabel, pick.uri) { pickPsionBoot.launch(arrayOf("*/*")) }
                    }
                }
                if (zSetup) {
                    val picks = draft.zaurus
                    Header("Zaurus images")
                    SetupImagePicker("NAND backup", picks.nand) { pickNand.launch(arrayOf("*/*")) }
                    val device = draft.device
                    val c3000 = device.id == Device.ZAURUS_ID
                    val archive = if (c3000) "HDD1 archive" else "HDD1 or SYSPART archive"
                    if (device.zaurusHasInternalCf) {
                        Choice("Internal CF", picks.create, listOf(false, true),
                            { if (it) "Create from $archive" else "Import a CF image" }) { create ->
                            model.chooseZaurusImages { it.copy(create = create) }
                        }
                        if (picks.create) {
                            SetupImagePicker(archive, picks.hdd1) { pickHdd1.launch(arrayOf("*/*")) }
                            Choice("Size", picks.sizeGb, ZaurusCf.sizes(device.id).toList(), ZaurusCf::sizeName) { size ->
                                model.chooseZaurusImages { it.copy(sizeGb = size) }
                            }
                            val free = remember(picks.sizeGb) { com.rm.frond.Sessions.folder(context).usableSpace }
                            ZaurusCf.fillWarning(free, picks.sizeGb, device.id)?.let {
                                Text(it, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.error,
                                    modifier = Modifier.padding(horizontal = 16.dp))
                            }
                        } else {
                            SetupImagePicker("Existing CF image", picks.cf) { pickCf.launch(arrayOf("*/*")) }
                        }
                    }
                    if (!device.zaurusCorgi && !device.zaurusTosa && !device.zaurusPoodle) {
                        val fontOnly = c3000 && picks.create
                        val promLabel = when {
                            fontOnly -> "CS0 font source"
                            c3000 -> "CS0 boot PROM"
                            else -> "CS0 dump"
                        }
                        SetupImagePicker("$promLabel (optional)", picks.prom) { pickProm.launch(arrayOf("*/*")) }
                        if (picks.prom != null)
                            TextButton(onClick = { model.chooseZaurusImages { it.copy(prom = null) } }) {
                                Text(if (fontOnly) "Remove font source" else if (c3000) "Remove boot PROM" else "Remove CS0 dump")
                            }
                    }
                }
                if (draft.device.deviceEmulator) {
                    val settings = draft.settings.deviceEmulatorSettings
                    val images = remember(ready, draft, model.firmwareOpen) {
                        DeviceEmulator.installed(Firmware.folder(context, draft.device))
                    }
                    val savedImage = remember(draft.sessionId, settings.image) {
                        if (editing && settings.image.isEmpty())
                            draft.sessionId?.let { com.rm.frond.Sessions.read(context, it) }?.file
                                ?.takeIf { it.isFile }?.let { com.rm.frond.Sessions.deviceEmulatorImage(it, Firmware.folder(context, draft.device)) }
                        else null
                    }
                    val imageFolder = Firmware.folder(context, draft.device)
                    val image = DeviceEmulator.lookup(settings.image, imageFolder) ?: savedImage ?: images.firstOrNull().takeUnless { editing }
                    fun change(next: com.rm.frond.DeviceEmulatorSettings) {
                        val nextImage = DeviceEmulator.lookup(next.image, imageFolder) ?: image
                        model.changeMachineSettings(draft.settings.copy(deviceEmulatorSettings = next.copy(
                            image = next.image.ifEmpty { image?.id.orEmpty() }).fitStorage(nextImage)))
                    }
                    Header("Device Emulator")
                    if (!editing) {
                        if (image != null && images.isNotEmpty())
                            Choice("Image (OS, edition, screen)", image, images, { it.label }) {
                                change(settings.copy(image = it.id, cellular = if (it.cellular) settings.cellular else "off"))
                            }
                        Choice("RAM", settings.ram, listOf(0, 64, 128, 256), { if (it == 0) "Image default" else "$it MiB" }) {
                            change(settings.copy(ram = it))
                        }
                        if (image?.custom == true) {
                            val screens = com.rm.frond.DeviceEmulatorSettings.SCREENS
                            Choice("Screen", settings.screen.ifEmpty { screens[2] }, screens, { it.replace("x", " × ") }) {
                                change(settings.copy(screen = it))
                            }
                            val editions = mapOf("pocketpc" to "Pocket PC", "smartphone" to "Smartphone")
                            Choice("Keys", settings.edition.ifEmpty { "pocketpc" }, editions.keys.toList(), { editions.getValue(it) }) {
                                change(settings.copy(edition = it))
                            }
                        }
                        if (image?.storage == true) {
                            val fits = settings.storageChoices(image)
                            Choice("Storage", settings.storage, listOf(0) + com.rm.frond.DeviceEmulatorSettings.STORAGE_SIZES,
                                { if (it == 0) "32 MiB" else "$it MiB" }, { if (it in fits) null else "Needs ${it + 64} MiB of RAM" }) {
                                change(settings.copy(storage = it))
                            }
                            if (settings.ramMib(image) == 64)
                                Text(com.rm.frond.DeviceEmulatorSettings.LOW_STORAGE_WARNING, color = MaterialTheme.colorScheme.error,
                                    style = MaterialTheme.typography.bodySmall)
                        }
                    } else if (image != null) Text(image.label)
                    if (settings.barChoice(image)) {
                        val bars = com.rm.frond.DeviceEmulatorSettings.BARS
                        Choice("Button bar", settings.bar, bars, { com.rm.frond.DeviceEmulatorSettings.barLabel(it) }) {
                            change(settings.copy(bar = it))
                        }
                    }
                    val appFolder = java.io.File(context.getExternalFilesDir(null) ?: context.filesDir, "Device Emulator")
                    val tree = settings.treeShare
                    val shareAvailable by produceState(true, settings.folder) {
                        value = withContext(Dispatchers.IO) { ShareGrants.available(context, settings.folder) }
                    }
                    if (tree) {
                        OutlinedTextField(value = settings.folderLabel.ifEmpty { "Folder" }, onValueChange = {},
                            label = { Text("Folder share") }, modifier = Modifier.fillMaxWidth(), singleLine = true,
                            readOnly = true, supportingText = if (shareAvailable) null else ({ Text(ShareGrants.UNAVAILABLE) }))
                    } else {
                        OutlinedTextField(value = settings.folder, onValueChange = { change(settings.copy(folder = it, folderLabel = "")) },
                            label = { Text("Folder share") }, modifier = Modifier.fillMaxWidth(), singleLine = true)
                        if (!shareAvailable)
                            Text(ShareGrants.APP_FOLDER_WARNING, color = MaterialTheme.colorScheme.error,
                                style = MaterialTheme.typography.bodySmall)
                    }
                    val shared = if (tree || !shareAvailable) null else settings.folder.trim().takeIf { it.isNotEmpty() }?.let { java.io.File(it) }
                    val filesScope = rememberCoroutineScope()
                    var transferring by remember { mutableStateOf(false) }
                    val chooseFolder = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { picked ->
                        if (picked != null) {
                            if (ShareGrants.take(context, picked))
                                change(settings.copy(folder = picked.toString(), folderLabel = ShareGrants.label(context, picked)))
                            else model.alert = "Folder share" to "Android didn't keep access to that folder."
                        }
                    }
                    val importFiles = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris ->
                        if (shared != null && uris.isNotEmpty()) filesScope.launch {
                            transferring = true
                            val error = withContext(Dispatchers.IO) {
                                runCatching { DeviceEmulator.importFiles(context.contentResolver, shared, uris) }.exceptionOrNull()
                            }
                            transferring = false
                            if (error != null) model.alert = "Folder share" to (error.message ?: "Couldn't copy the files.")
                        }
                    }
                    val exportFiles = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { picked ->
                        if (shared != null && picked != null) filesScope.launch {
                            transferring = true
                            val error = withContext(Dispatchers.IO) {
                                runCatching { DeviceEmulator.exportFiles(shared, DocumentHost.root(context.contentResolver, picked)) }.exceptionOrNull()
                            }
                            transferring = false
                            if (error != null) model.alert = "Folder share" to (error.message ?: "Couldn't copy the files.")
                        }
                    }
                    Row {
                        TextButton(onClick = {
                            chooseFolder.launch(if (tree) null else ShareGrants.initialUri(settings.folder)?.let(android.net.Uri::parse))
                        }) { Text("Choose folder…") }
                        TextButton(onClick = {
                            if (appFolder.isDirectory || appFolder.mkdirs()) change(settings.copy(folder = appFolder.path, folderLabel = ""))
                        }, enabled = !transferring) { Text("Use app folder") }
                        if (settings.folder.isNotBlank())
                            TextButton(onClick = { change(settings.copy(folder = "", folderLabel = "")) }) { Text("Clear") }
                    }
                    if (shared != null) Row {
                        TextButton(onClick = { importFiles.launch(arrayOf("*/*")) }, enabled = !transferring) { Text("Import files") }
                        TextButton(onClick = { exportFiles.launch(null) }, enabled = !transferring) { Text("Export files") }
                    }
                    MachineSwitchRow("Speakerphone", settings.audioRoute and HostAudio.speakerphone() != 0, listStyle = false) {
                        change(settings.copy(audioRoute = if (it) HostAudio.speakerphone() else 0))
                    }
                    DeviceEmulatorPort("Bluetooth", "", DeviceEmulator.NO_BLUETOOTH) {}
                    DeviceEmulatorPort("MMS", "", DeviceEmulator.NO_MMS) {}
                    Header("Advanced", Modifier.padding(top = 16.dp))
                    val adapters = mapOf("off" to "Off", "cs8900" to "CS8900", "ne2000" to "NE2000")
                    Choice("Network adapter", settings.network, adapters.keys.toList(), { adapters.getValue(it) }) {
                        change(settings.copy(network = it))
                    }
                    val cellular = image?.cellular == true
                    val radio = settings.radioEnabled(cellular)
                    val sync = mapOf("off" to "Off", "dma" to "DMA", "serial" to "COM1")
                    Choice("ActiveSync", settings.sync, sync.keys.toList(), { sync.getValue(it) },
                        greyed = { if (it == "serial" && radio) "COM1 is used by the cellular radio" else null }) {
                        change(settings.copy(sync = it, com1 = if (it == "serial") "off" else settings.com1))
                    }
                    val irOn = MdePorts.parseSerial(settings.infrared) != MdePorts.Serial.Off
                    MdeSerialPort("COM1", MdePorts.parseCom1(settings.com1, settings.sync), 7000, true,
                        if (radio) "COM1 is used by the cellular radio" else null) {
                        val (com1, syncValue) = MdePorts.withCom1(it, settings.sync)
                        change(settings.copy(com1 = com1, sync = syncValue))
                    }
                    MdeSerialPort("COM2", MdePorts.parseSerial(settings.com2), 7001, false, null) {
                        change(settings.copy(com2 = MdePorts.formatSerial(it)))
                    }
                    MdeSerialPort("COM3", MdePorts.parseSerial(settings.com3), 7003, false,
                        if (irOn) "COM3 is used by infrared" else null) { change(settings.copy(com3 = MdePorts.formatSerial(it))) }
                    MdeSerialPort("Infrared", MdePorts.parseSerial(settings.infrared), 7002, false, null) {
                        change(settings.copy(infrared = MdePorts.formatSerial(it)))
                    }
                    MdeRadioPort(MdePorts.parseRadio(settings.cellular), if (cellular) null else DeviceEmulator.NO_RADIO) {
                        val value = MdePorts.formatRadio(it)
                        change(settings.copy(cellular = value, sync = if (value != "off" && settings.sync == "serial") "off" else settings.sync))
                    }
                }
                if (!editing && draft.device.sibo) {
                    Choice("RAM", draft.settings.siboRamKib, draft.device.siboRamSizes, {
                        if (it == 0) "Default" else "$it KiB"
                    }) { model.changeMachineSettings(draft.settings.copy(siboRamKib = it)) }
                }
                if (draft.device.workabout) {
                    val connector = draft.settings.workaboutSerialFor(draft.device)
                    val laserLabel = "LIF dock and integrated laser"
                    if (editing && connector == "laser") {
                        OutlinedTextField(
                            value = laserLabel,
                            onValueChange = {},
                            label = { Text("Serial connector") },
                            enabled = false,
                            modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp),
                        )
                    } else {
                        val connectors = buildMap {
                            put("", "Default")
                            put("dock", "LIF dock (C)")
                            put("a", "RS-232 (A)")
                            put("b", "Second expansion port")
                            if (!editing && draft.device.workaboutLaserOption) put("laser", laserLabel)
                        }
                        Choice("Serial connector", connector, connectors.keys.toList(), connectors::getValue) {
                            model.changeMachineSettings(draft.settings.copy(workaboutSerial = it))
                        }
                    }
                    Choice("Main battery", draft.settings.workaboutNicd, listOf(false, true), {
                        if (it) "NiCd pack" else "AA alkaline cells"
                    }) { model.changeMachineSettings(draft.settings.copy(workaboutNicd = it)) }
                }
                if (!editing && draft.device.siena) {
                    val languages = mapOf("" to "English (UK)", "us" to "English (US)", "swedish" to "Swedish", "spanish" to "Spanish")
                    Choice("Language", draft.settings.sienaLanguage, languages.keys.toList(), languages::getValue) {
                        model.changeMachineSettings(draft.settings.copy(sienaLanguage = it))
                    }
                }
                if (draft.device.rx5915) {
                    Choice("Language", draft.settings.romLanguage, listOf("", "english"), { if (it == "english") "English" else "Original" }) {
                        model.changeMachineSettings(draft.settings.copy(romLanguage = it))
                    }
                    if (editing) Text("A change takes effect at the next hard reset.", style = MaterialTheme.typography.bodySmall)
                }
                if (!editing && draft.device.psionSeries5) {
                    Choice("RAM", draft.settings.series5RamMib, listOf(4, 8), { "$it MiB" }) {
                        model.changeMachineSettings(draft.settings.copy(series5RamMib = it))
                    }
                }
                if (!editing && draft.device.osaris) {
                    Choice("RAM", draft.settings.osarisRamMib, listOf(4, 8, 16), { "$it MiB" }) {
                        model.changeMachineSettings(draft.settings.copy(osarisRamMib = it))
                    }
                }
                if (draft.device.geofox) {
                    if (!editing) {
                        Choice("RAM", draft.settings.geofoxRamMib, listOf(4, 16), { "$it MiB" }) {
                            model.changeMachineSettings(draft.settings.copy(geofoxRamMib = it))
                        }
                    }
                    Choice("Keyboard", draft.settings.geofoxKeyboard, listOf("", "uk", "us"),
                        { if (it.isEmpty()) "Automatic" else it.uppercase() }) {
                        model.changeMachineSettings(draft.settings.copy(geofoxKeyboard = it))
                    }
                }
                if (!editing && draft.device.psionRamSizes.isNotEmpty()) {
                    val sizes = draft.device.psionRamSizes
                    Choice("RAM", draft.settings.strongArmRamMib.takeIf { it in sizes } ?: 0, listOf(0) + sizes,
                        { if (it == 0) "Default" else "$it MiB" }) {
                        model.changeMachineSettings(draft.settings.copy(strongArmRamMib = it))
                    }
                }
                if (!editing && draft.device.netPad) {
                    Choice("Panel type", draft.settings.netPadPanel, listOf("reflective", "transflective"),
                        { it.replaceFirstChar(Char::uppercaseChar) }) {
                        model.changeMachineSettings(draft.settings.copy(netPadPanel = it))
                    }
                    Choice("Case orientation", draft.settings.netPadOrientation, listOf("landscape", "portrait"),
                        { it.replaceFirstChar(Char::uppercaseChar) }) {
                        model.changeMachineSettings(draft.settings.copy(netPadOrientation = it))
                    }
                }
                // A card for each slot of a two-slot machine.
                if (!editing && com.rm.frond.Cards.hasRemovableSlot(draft.device, 1)) {
                    Header("Cards")
                    for (n in 0 until 2) {
                        val choices = remember(draft.device, n) {
                            com.rm.frond.CardChoices.startCardChoices(com.rm.frond.Sessions.folder(context), draft.device, n)
                        }
                        val value = draft.cards[n].takeIf { id -> choices.any { it.first == id } } ?: ""
                        Choice("Card ${n + 1}", value, choices.map { it.first }, { v -> choices.first { it.first == v }.second }) {
                            model.chooseStartCard(n, it)
                        }
                    }
                }
                Header("Display", if (!editing && com.rm.frond.Cards.hasRemovableSlot(draft.device, 1)) Modifier.padding(top = 16.dp) else Modifier)
                MachineDisplayRows(draft.device, draft.settings, false) { model.changeMachineSettings(it) }
                val rows = MachineRows.of(draft.device)
                Header("Audio", Modifier.padding(top = 16.dp))
                MachineSoundRow(draft.device, draft.settings, false) { model.changeMachineSettings(it) }
                if (draft.device.headphonesSupported) MachineHeadphonesRow(draft.settings, false) { model.changeMachineSettings(it) }
                if (rows.audioPreview) {
                    MachineAudioPreviewRow(draft.device, draft.settings, false) { model.changeMachineSettings(it) }
                }
                if (draft.device.vibrateOutput) MachineRumbleRow(draft.device, draft.settings, false) { model.changeMachineSettings(it) }
                if (draft.device.voiceKey) MachineRecordKeyRow(draft.settings, false) { model.changeMachineSettings(it) }
                PendingAudioRows(draft.device)
                if (draft.device.zodiac) MachineMusicRows(draft.settings, { model.changeMachineSettings(it) }) { model.importSoundFont(it) }
                Header("Battery", Modifier.padding(top = 16.dp))
                MachineBatteryRows(draft.settings, false, null, externalPower = draft.device.externalPower, chargingEmulated = draft.device.chargingEmulated) {
                    model.changeMachineSettings(it)
                }
                if (rows.speed || rows.engine) Header("Speed", Modifier.padding(top = 16.dp))
                if (rows.speed) MachineSpeedRow(draft.device, draft.settings, false) { model.changeMachineSettings(it) }
                if (rows.engine) MachineEngineRow(draft.settings, false) { model.changeMachineSettings(it) }
                if (rows.engine && draft.device.zodiac) MachineDirectStickRow(draft.settings, false) { model.changeMachineSettings(it) }
                if (rows.engine && draft.device.aximX51v) MachineHostGpu3dRow(draft.settings, false) { model.changeMachineSettings(it) }
                if (draft.device.infrared || draft.device.serialPort || draft.device.bluetooth || draft.device.clieHhe || draft.device.rita ||
                    draft.device.networkModes.isNotEmpty() || draft.device.nokiaGeos || draft.device.separateWifiSecurity || draft.device.webPages)
                    Header("Connections", Modifier.padding(top = 16.dp))
                if (syncId != null) TextButton(onClick = { syncOpen = true }) { Text("Sync settings") }
                else if (editing && syncDevice.emateDiagnostics) UnavailableRow("Sync settings", syncDevice.newtonDockReason)
                if (draft.device.infrared) {
                    val choices = remember(draft.device, draft.settings.infrared, draft.settings.irSync) {
                        InfraredChoice.infraredChoices(draft.settings.infrared, LinkStore.choices(InfraredChoice.folder(context)), draft.device.irPhone,
                            sync = InfraredChoice.offerIrSync(draft.device, draft.settings), listenPort = com.rm.frond.IrRelay.defaultPort,
                            pcLink = draft.device.irPcLink, hostPorts = draft.device.rita)
                    }
                    val greyed = buildMap {
                        putAll(InfraredChoice.greyedPhone(draft.device))
                        draft.device.infraredPrinterGreyed?.let { put(InfraredChoice.PRINTER, it) }
                    }
                    val current = draft.settings.infrared.takeIf { value -> choices.any { it.first == value } && value !in greyed }
                        ?: InfraredChoice.OFF
                    Choice("Infrared beaming", current, choices.map { it.first }, { v -> choices.first { it.first == v }.second },
                        { v -> greyed[v] }) {
                        model.changeMachineSettings(draft.settings.copy(infrared = it))
                    }
                    MachineListenFields(current) { model.changeMachineSettings(draft.settings.copy(infrared = it)) }
                    if (current.startsWith(InfraredChoice.UNIX)) {
                        var path by remember(current) { mutableStateOf(current.removePrefix(InfraredChoice.UNIX)) }
                        OutlinedTextField(path, { text ->
                            path = text
                            InfraredChoice.unix(text)?.let { model.changeMachineSettings(draft.settings.copy(infrared = it)) }
                        }, label = { Text("Absolute socket path") }, singleLine = true,
                            isError = path.isNotEmpty() && InfraredChoice.unix(path) == null, modifier = Modifier.fillMaxWidth())
                    }
                }
                if (draft.device.bluetooth && th55Bluetooth == false) UnavailableRow("Bluetooth", Device.IMAGE_REASON)
                if (draft.device.bluetooth && th55Bluetooth != false) {
                    val choices = remember(draft.device, draft.settings.bluetooth) {
                        BluetoothChoice.choices(draft.settings.bluetooth, LinkStore.choices(InfraredChoice.folder(context)), phone = !draft.device.rita)
                    }
                    Choice("Bluetooth", draft.settings.forDevice(draft.device).bluetooth, choices.map { it.first }, { v -> choices.first { it.first == v }.second }) {
                        model.changeMachineSettings(draft.settings.copy(bluetooth = it))
                    }
                }
                val faxFitted = draft.device.threeFax && (draft.siboAccessories.fax != null ||
                    draft.sessionId?.let { com.rm.frond.SiboAccessories.faxFitted(com.rm.frond.Sessions.machine(context, it)) } == true)
                if (draft.device.serialPort && !faxFitted) {
                    val choices = remember(draft.device, draft.settings.serial) {
                        InfraredChoice.serialChoices(draft.settings.serial, LinkStore.choices(InfraredChoice.folder(context)),
                            draft.device.modem, SyncProtocol.serialHotSync(draft.device), ppp = draft.device.directPpp,
                            keyboard = draft.device.has(Device.SERIAL_KEYBOARD), listenPort = com.rm.frond.SerialRelay.defaultPort,
                            plpPrinter = draft.device.epoc, printer = draft.device.serialPrinter,
                            localTalk = draft.device.has(Device.LOCAL_TALK))
                            .map { (choice, label) -> choice to SyncProtocol.serialChoiceLabel(draft.device, choice, label) }
                    }
                    val keyboardGreyed = draft.device.reasonFor(Device.SERIAL_KEYBOARD)
                    val localTalkGreyed = draft.device.localTalkReason
                    val current = draft.settings.forDevice(draft.device).serial
                        .takeIf { value -> choices.any { it.first == value } } ?: InfraredChoice.OFF
                    Choice("Serial port", current, choices.map { it.first }, { v -> choices.first { it.first == v }.second },
                        { v -> when (v) {
                            InfraredChoice.KEYBOARD -> keyboardGreyed
                            InfraredChoice.LOCAL_TALK -> localTalkGreyed
                            else -> null
                        } }) {
                        model.changeMachineSettings(draft.settings.copy(serial = it))
                    }
                    MachineListenFields(current) { model.changeMachineSettings(draft.settings.copy(serial = it)) }
                }
                if (draft.device.networkModes.isNotEmpty()) {
                    val modes = draft.device.networkModes
                    Choice("Network", draft.settings.network.takeIf { it in modes } ?: NetworkMode.DISABLED, modes, { it.label }) {
                        model.changeMachineSettings(draft.settings.copy(network = it))
                    }
                }
                if (draft.device.nokiaGeos) {
                    Choice("Phone peer", draft.settings.nokiaTestPhone, listOf(false, true), { if (it) "Frond test phone" else "Off" }) {
                        model.changeMachineSettings(draft.settings.copy(nokiaTestPhone = it))
                    }
                }
                val securityModes = draft.device.wifiSecurityModes
                if (securityModes.isNotEmpty() && (draft.device.separateWifiSecurity || draft.settings.network == NetworkMode.WIRELESS)) {
                    val security = draft.settings.wifiSecurity.takeIf { it in securityModes } ?: WifiSecurity.OPEN
                    Choice(security.title, security, securityModes, { it.labelFor(draft.device) },
                        describe = { if (it.developerOnly(draft.device)) WifiSecurity.DRIVER_WARNING else null }) {
                        model.changeMachineSettings(draft.settings.copy(wifiSecurity = it))
                    }
                }
                if (draft.device.webPages) MachineWebPagesRows(draft.settings, false) { model.changeMachineSettings(it) }
                if (draft.device.clieHhe) {
                    draft.device.reasonFor(Device.INFRARED)?.let { UnavailableRow("Infrared beaming", it) }
                    draft.device.reasonFor(Device.SERIAL)?.let { UnavailableRow("Serial port", it) }
                    draft.device.localTalkReason?.let { UnavailableRow("LocalTalk over UDP", it) }
                    draft.device.reasonFor(Device.USB)?.let { UnavailableRow("USB HotSync", it) }
                    draft.device.reasonFor(Device.BLUETOOTH)?.let { UnavailableRow("Bluetooth", it) }
                    UnavailableRow("USB Data Import", Device.HARDWARE_REASON)
                    draft.device.reasonFor(Device.PHS)?.let { UnavailableRow("PHS card", it) }
                }
                if (draft.device.rita) {
                    draft.device.reasonFor(Device.INFRARED)?.let { UnavailableRow("Infrared beaming", it) }
                    draft.device.reasonFor(Device.BLUETOOTH)?.let { UnavailableRow("Bluetooth", it) }
                }
                PendingPalmConnections(draft.device)
            }
        }
    }
}

@Composable
private fun SetupImagePicker(label: String, uri: String?, pick: () -> Unit) {
    val resolver = LocalContext.current.contentResolver
    val name = remember(resolver, uri) { uri?.let { HostFiles.displayName(resolver, android.net.Uri.parse(it)) } }
    TextButton(onClick = pick) {
        Text(if (name == null) label else "$label ($name)", maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

// The port and network switch under a Wait for a peer choice; a valid port saves at once.
@Composable
private fun MachineListenFields(current: String, onChange: (String) -> Unit) {
    val listen = com.rm.frond.InfraredChoice.listen(current) ?: return
    var portText by remember(current) { mutableStateOf(listen.port.toString()) }
    com.rm.frond.ui.ListenFields(portText, { text ->
        portText = text
        com.rm.frond.NetRelay.port(text)?.let { onChange(com.rm.frond.BeamMode.Listen(it, listen.allowNetwork).encode()) }
    }, com.rm.frond.NetRelay.port(portText) == null, listen.allowNetwork, { onChange(com.rm.frond.BeamMode.Listen(listen.port, it).encode()) })
}

private fun serialName(choice: MdePorts.Serial) = when (choice) {
    MdePorts.Serial.Off -> "Off"
    MdePorts.Serial.ActiveSync -> "ActiveSync"
    is MdePorts.Serial.Wait -> "Wait for a peer"
}

@Composable
private fun PortField(label: String, port: Int?, onText: (String) -> Unit, modifier: Modifier = Modifier) {
    OutlinedTextField(value = port?.toString() ?: "", onValueChange = onText, label = { Text(label) }, singleLine = true,
        isError = port == null, keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number), modifier = modifier)
}

// A list of choices; Wait for a peer shows a port field, and a valid port saves at once.
@Composable
private fun MdeSerialPort(label: String, current: MdePorts.Serial, defaultPort: Int, activeSync: Boolean, reason: String?,
                          onChange: (MdePorts.Serial) -> Unit) {
    val options = buildList<MdePorts.Serial> {
        add(MdePorts.Serial.Off)
        if (activeSync) add(MdePorts.Serial.ActiveSync)
        add(MdePorts.Serial.Wait((current as? MdePorts.Serial.Wait)?.port ?: defaultPort))
    }
    val shown = if (current is MdePorts.Serial.Wait) options.last() else current
    Choice(label, shown, options, ::serialName,
        greyed = { if (reason != null && it != MdePorts.Serial.Off) reason else null }) { onChange(it) }
    if (current is MdePorts.Serial.Wait) {
        var text by remember(current.port) { mutableStateOf(current.port.toString()) }
        PortField("$label port", MdePorts.port(text), { text = it; MdePorts.port(it)?.let { p -> onChange(MdePorts.Serial.Wait(p)) } },
            Modifier.fillMaxWidth())
    }
}

@Composable
private fun MdeRadioPort(current: MdePorts.Radio, reason: String?, onChange: (MdePorts.Radio) -> Unit) {
    val names = listOf("Off", "Local", "Linked")
    val index = when (current) { MdePorts.Radio.Off -> 0; MdePorts.Radio.Local -> 1; is MdePorts.Radio.Linked -> 2 }
    Choice("Cellular radio", names[index], names, { it },
        greyed = { if (reason != null && it != "Off") reason else null }) {
        onChange(when (it) {
            "Local" -> MdePorts.Radio.Local
            "Linked" -> MdePorts.Radio.Linked(7010, 7011)
            else -> MdePorts.Radio.Off
        })
    }
    if (current is MdePorts.Radio.Linked) {
        var local by remember(current.local) { mutableStateOf(current.local.toString()) }
        var peer by remember(current.peer) { mutableStateOf(current.peer.toString()) }
        fun save() {
            val l = MdePorts.port(local)
            val p = MdePorts.port(peer)
            if (MdePorts.linkedValid(l, p)) onChange(MdePorts.Radio.Linked(l!!, p!!))
        }
        val bad = !MdePorts.linkedValid(MdePorts.port(local), MdePorts.port(peer))
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedTextField(value = local, onValueChange = { local = it; save() }, label = { Text("Local port") },
                singleLine = true, isError = bad, keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                modifier = Modifier.weight(1f))
            OutlinedTextField(value = peer, onValueChange = { peer = it; save() }, label = { Text("Peer port") },
                singleLine = true, isError = bad, keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                modifier = Modifier.weight(1f))
        }
    }
}

// Bluetooth and MMS: greyed out with the reason.
@Composable
private fun DeviceEmulatorPort(label: String, value: String, reason: String? = null, onChange: (String) -> Unit) {
    OutlinedTextField(value = value, onValueChange = onChange, label = { Text(label) },
        enabled = reason == null, singleLine = true, modifier = Modifier.fillMaxWidth(),
        supportingText = if (reason != null) { { Text(reason) } } else null)
}
