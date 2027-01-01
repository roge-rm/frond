package com.rm.frond.ui

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.MutableState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.rm.frond.Device
import com.rm.frond.DeviceEmulator
import com.rm.frond.Firmware
import com.rm.frond.HomeModel
import com.rm.frond.TreoFirmware
import com.rm.frond.RitaFirmware
import kotlinx.coroutines.CompletableDeferred
import com.rm.frond.stagedFirmwareDevices
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

// The firmware picks of Add machine and Import firmware: the device (detected from the firmware unless chosen),
// the firmware files, and the copy that stores them. Picks are kept as saved state so a rotation keeps them.
internal class FirmwareForm(
    private val model: HomeModel,
    private val context: Context,
    private val scope: CoroutineScope,
    private val norState: MutableState<Uri?>,
    private val norUriState: MutableState<Uri?>,
    private val languageState: MutableState<Uri?>,
    private val driveState: MutableState<Uri?>,
    private val nandState: MutableState<Uri?>,
    private val chosenIdState: MutableState<String?>,
    private val detectedIdState: MutableState<String?>,
    private val errorState: MutableState<String?>,
    private val suggestionIdState: MutableState<String?>,
) {
    // The file copied and checked, and the file picked (kept so a device change can check it again).
    var nor by norState
        private set
    var norUri by norUriState
        private set
    var nand by nandState
        private set
    var language by languageState
        private set
    var drive by driveState
        private set
    var replacing by mutableStateOf<CompletableDeferred<Boolean>?>(null)
        private set
    private var chosenId by chosenIdState
    private var detectedId by detectedIdState
    var error by errorState
    var busy by mutableStateOf(false)
        private set
    // A device the firmware looks like when another one is chosen, offered as a button.
    private var suggestionId by suggestionIdState
    val suggestion: Device? get() = suggestionId?.let { Device.byId(it) }
    var variant by mutableStateOf(TreoFirmware.current(context))
    // Called when the device the form resolves to changes, by choice or detection.
    var onDevice: (Device) -> Unit = {}

    val chosen: Device? get() = chosenId?.let { Device.byId(it) }
    val detected: Device? get() = detectedId?.let { Device.byId(it) }
    val device: Device? get() = chosen ?: detected
    // "Allow unsupported ROMs": a ROM the detection doesn't recognize is taken once a device is chosen, and the rx1950 takes
    // any NOR of HP's size and keeps the stored one.
    private val anyFirmware: Boolean get() = model.settings.allowUnsupportedRoms
    // These read the disk, so they're looked up again only when the device or the copy state changes.
    private var cacheKey: Pair<String?, Boolean>? = null
    private var cachedInstalled = emptyList<TreoFirmware.Variant>()
    private var cachedStoredNor = false
    private fun refresh() {
        val key = device?.id to busy
        if (key == cacheKey) return
        cacheKey = key
        val d = device
        cachedInstalled = if (d?.treo650 == true) TreoFirmware.installed(context) else emptyList()
        cachedStoredNor = d != null && Firmware.primaryFirmware(context, d).isFile
    }
    val installed: List<TreoFirmware.Variant> get() { refresh(); return cachedInstalled }
    // Something is picked that still has to be copied in.
    val hasPicks: Boolean get() = if (device?.splitFirmware == true) norUri != null || language != null || drive != null
        else norUri != null || nand != null || (device?.treo650 == true && installed.isNotEmpty())
    val canImport: Boolean get() {
        val d = device ?: return false
        if (d.splitFirmware) return !busy && hasPicks
        return !busy && (nor != null || (d.treo650 && norUri == null && variant in installed) ||
            (anyFirmware && d.rx1950 && run { refresh(); cachedStoredNor })) &&
            (nand != null || !d.hasSecondaryNand || !d.nandRequired)
    }

    fun name(uri: Uri?): String? = uri?.let {
        try {
            context.contentResolver.query(it, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
                if (c.moveToFirst()) c.getString(0) else null
            }
        } catch (e: Exception) {
            null
        } ?: it.lastPathSegment
    }

    // Copies the NOR for `forDevice` (the Zodiac update is unpacked only for the Zodiac or when detecting), so
    // it runs again on the chosen file when the device changes.
    fun loadNor(uri: Uri, forDevice: Device?) {
        nor = null
        detectedId = null
        error = null
        suggestionId = null
        busy = true
        scope.launch {
            val (failed, found) = withContext(Dispatchers.IO) {
                val e = Firmware.pick(context, uri, forDevice, anyFirmware)
                e to if (e == null) Firmware.detect(Firmware.picked(context)) else null
            }
            busy = false
            if (failed != null) {
                error = failed
                return@launch
            }
            nor = uri
            detectedId = found?.id
            if (found == null && forDevice == null) error = Firmware.NOT_DETECTED
            else if (forDevice == null && found != null) onDevice(found)
            else if (forDevice != null && found != null && found != forDevice) suggestionId = found.id
        }
    }

    fun pickedNor(uri: Uri) { norUri = uri; loadNor(uri, chosen) }
    fun pickedLanguage(uri: Uri) { language = uri; error = null }
    fun pickedDrive(uri: Uri) { drive = uri; error = null }
    fun pickedNand(uri: Uri) { nand = uri; error = null }

    // null detects the device from the firmware again.
    fun changeDevice(d: Device?) {
        chosenId = d?.id
        suggestionId = null
        val uri = norUri
        if (uri != null) loadNor(uri, d) else error = null
        if (d != null) onDevice(d)
    }

    // Copies the picks in and calls `done` with the device on success, and the Device Emulator image's id.
    fun import(done: (Device, String?) -> Unit) {
        val d = device ?: return
        busy = true
        error = null
        scope.launch {
            if (d.splitFirmware) {
                val result = RitaFirmware.import(context, d, listOf(norUri, language, drive), anyFirmware, ::name) {
                    val decision = CompletableDeferred<Boolean>()
                    replacing = decision
                    try { decision.await() } finally { replacing = null }
                }
                busy = false
                model.reload()
                if (result == null) {
                    if (Firmware.storedAnyFirmware(context, d)) model.notice = Firmware.UNSUPPORTED_WARNING
                    done(d, null)
                } else error = result.ifEmpty { null }
                return@launch
            }
            var image: String? = null
            val (result, warning) = withContext(Dispatchers.IO) {
                if (d.deviceEmulator && norUri != null) image = DeviceEmulator.identify(Firmware.picked(context), other = true)?.id
                val any = anyFirmware && d.rx1950
                val unsupported = Firmware.Unsupported(anyFirmware)
                val r = if (d.treo650 && norUri == null) {
                    variant?.let { TreoFirmware.select(context, it) } ?: "Import firmware first."
                } else Firmware.import(context, d, nand.takeIf { d.hasSecondaryNand }, anyFirmware, norUri != null, unsupported)
                r to if (r == null) (if (unsupported.used && !d.rx1950) Firmware.UNSUPPORTED_WARNING else Firmware.importWarning(context, d, any)) else null
            }
            busy = false
            model.reload()
            if (result != null) {
                error = result
                return@launch
            }
            if (warning != null) model.notice = warning
            done(d, image)
        }
    }
}

@Composable
internal fun rememberFirmwareForm(model: HomeModel, initial: Device? = null): FirmwareForm {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val nor = rememberSaveable { mutableStateOf<Uri?>(null) }
    val norUri = rememberSaveable { mutableStateOf<Uri?>(null) }
    val language = rememberSaveable { mutableStateOf<Uri?>(null) }
    val drive = rememberSaveable { mutableStateOf<Uri?>(null) }
    val nand = rememberSaveable { mutableStateOf<Uri?>(null) }
    // Kept as device ids so a rotation doesn't lose them.
    val chosen = rememberSaveable { mutableStateOf(initial?.id) }
    val detected = rememberSaveable { mutableStateOf<String?>(null) }
    val error = rememberSaveable { mutableStateOf<String?>(null) }
    val suggestion = rememberSaveable { mutableStateOf<String?>(null) }
    val form = remember { FirmwareForm(model, context, scope, nor, norUri, language, drive, nand, chosen, detected, error, suggestion) }
    // The copy stays across a rotation or other configuration change.
    DisposableEffect(Unit) { onDispose { if ((context as? android.app.Activity)?.isChangingConfigurations != true) Firmware.picked(context).delete() } }
    // A rotation can arrive while the copy runs; the file is read again.
    LaunchedEffect(Unit) { val uri = form.norUri; if (uri != null && form.nor == null) form.loadNor(uri, form.chosen) }
    return form
}

// The Device row and the firmware rows. `zaurus` offers the Zaurus too, which takes its own files below.
@Composable
internal fun FirmwareRows(form: FirmwareForm, zaurus: Boolean, stored: Boolean) {
    var choosing by remember { mutableStateOf(false) }
    var choosingVariant by remember { mutableStateOf(false) }
    val pickNor = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> if (uri != null) form.pickedNor(uri) }
    val pickNand = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> if (uri != null) form.pickedNand(uri) }
    val pickLanguage = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> if (uri != null) form.pickedLanguage(uri) }
    val pickDrive = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> if (uri != null) form.pickedDrive(uri) }
    val chosen = form.chosen
    val detected = form.detected
    val device = form.device
    val showStored = stored && (device?.splitFirmware != true || !form.hasPicks)
    form.replacing?.let { decision ->
        androidx.compose.material3.AlertDialog(
            onDismissRequest = { decision.complete(false) },
            title = { Text("Replace firmware") },
            text = { Text("Replace the stored ${device?.label} firmware set?") },
            confirmButton = { TextButton(onClick = { decision.complete(true) }) { Text("Replace") } },
            dismissButton = { TextButton(onClick = { decision.complete(false) }) { Text("Cancel") } },
        )
    }
    Column {
        val shown = when {
            chosen != null -> chosen.label
            detected != null -> "${detected.label}, from the firmware"
            else -> "Detect from the firmware"
        }
        ListItem(
            headlineContent = { Text("Device") },
            supportingContent = { Text(shown, maxLines = 1, overflow = TextOverflow.Ellipsis) },
            trailingContent = {
                Box {
                    TextButton(onClick = { choosing = true }, enabled = !form.busy) { Text("Change") }
                    DeviceMenu(choosing, { choosing = false }, "Detect from the firmware", { form.changeDevice(null) },
                        Device.shown.filter { zaurus || !it.zaurus }, disabled = stagedFirmwareDevices) { form.changeDevice(it) }
                }
            },
        )
        if (device?.zaurus == true) return@Column
        ListItem(
            headlineContent = { Text(device?.firmwareLabel ?: "Firmware image") },
            supportingContent = {
                Text(form.name(form.nor) ?: if (showStored && form.device != null) "Already imported" else "Not chosen",
                    maxLines = 1, overflow = TextOverflow.Ellipsis)
            },
            trailingContent = { TextButton(onClick = { pickNor.launch(arrayOf("*/*")) }, enabled = !form.busy) { Text("Choose") } },
        )
        val installed = form.installed
        if (installed.isNotEmpty() && form.norUri == null) ListItem(
            headlineContent = { Text("Firmware variant") },
            supportingContent = { Text(form.variant?.label.orEmpty()) },
            trailingContent = {
                Box {
                    TextButton(onClick = { choosingVariant = true }, enabled = !form.busy) { Text("Change") }
                    DropdownMenu(expanded = choosingVariant, onDismissRequest = { choosingVariant = false }) {
                        installed.forEach { item ->
                            DropdownMenuItem(text = { Text(item.label) }, onClick = {
                                form.variant = item
                                choosingVariant = false
                            })
                        }
                    }
                }
            },
        )
        if (device?.splitFirmware == true) {
            for ((label, pick, launch) in listOf(
                Triple("Language pack", form.language, { pickLanguage.launch(arrayOf("*/*")) }),
                Triple(if (device.nokiaS80) "User disk" else "C: drive image", form.drive, { pickDrive.launch(arrayOf("*/*")) }),
            )) ListItem(
                headlineContent = { Text(label) },
                supportingContent = { Text(form.name(pick) ?: if (showStored) "Already imported" else "Not chosen", maxLines = 1, overflow = TextOverflow.Ellipsis) },
                trailingContent = { TextButton(onClick = launch, enabled = !form.busy) { Text("Choose") } },
            )
        } else if (device?.hasSecondaryNand != false) ListItem(
            headlineContent = { Text(if (device?.centro == true) "Treo 680 SD updater ZIP" else if (device?.rx1950 == true) "OS image (CEOS.nbf)" else if (device?.nandRequired == false) "NAND image (optional)" else "NAND image") },
            supportingContent = { Text(form.name(form.nand) ?: "Not chosen", maxLines = 1, overflow = TextOverflow.Ellipsis) },
            trailingContent = { TextButton(onClick = { pickNand.launch(arrayOf("*/*")) }, enabled = !form.busy) { Text("Choose") } },
        )
        form.suggestion?.let { other ->
            Text("This firmware looks like it is for the ${other.label}.", Modifier.padding(horizontal = 16.dp, vertical = 4.dp))
            TextButton(onClick = { form.changeDevice(other) }, modifier = Modifier.padding(horizontal = 8.dp)) { Text("Use ${other.label}") }
        }
        form.error?.let {
            Text(it, color = MaterialTheme.colorScheme.error, modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp))
        }
    }
}
