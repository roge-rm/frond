package com.rm.frond.ui

import android.net.Uri
import android.provider.OpenableColumns
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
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
import com.rm.frond.Firmware
import com.rm.frond.HomeModel
import com.rm.frond.TreoFirmware
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

// Picks a NOR and NAND image, or a 68k device's ROM, with the system file picker, finds the device from
// it like the desktop (or takes the chosen one), checks them and copies them in.
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun FirmwareScreen(model: HomeModel) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var nor by rememberSaveable { mutableStateOf<Uri?>(null) }
    // The file picked, kept so a device change can check it again.
    var norUri by rememberSaveable { mutableStateOf<Uri?>(null) }
    var nand by rememberSaveable { mutableStateOf<Uri?>(null) }
    // The device picked from the menu, or null to detect it from the firmware.
    // Kept as device ids so a rotation doesn't lose them.
    var chosenId by rememberSaveable { mutableStateOf(model.startAfterImport?.id) }
    var detectedId by rememberSaveable { mutableStateOf<String?>(null) }
    val chosen = chosenId?.let { Device.byId(it) }
    val detected = detectedId?.let { Device.byId(it) }
    var choosing by remember { mutableStateOf(false) }
    var error by remember { mutableStateOf<String?>(null) }
    var busy by remember { mutableStateOf(false) }
    // "Allow unsupported ROMs": a ROM the detection doesn't recognize is taken once a device is chosen, and the rx1950 takes
    // any NOR of HP's size and keeps the stored one.
    val anyFirmware = model.settings.allowUnsupportedRoms
    val device = chosen ?: detected
    var variant by remember { mutableStateOf(TreoFirmware.current(context)) }
    var choosingVariant by remember { mutableStateOf(false) }
    val installed = remember(device, busy) { if (device?.treo650 == true) TreoFirmware.installed(context) else emptyList() }

    // The copy stays across a rotation or other configuration change.
    DisposableEffect(Unit) { onDispose { if ((context as? android.app.Activity)?.isChangingConfigurations != true) Firmware.picked(context).delete() } }

    // Copies the NOR for `forDevice` (the Zodiac update is unpacked only for the Zodiac or when detecting), so
    // it runs again on the chosen file when the device changes.
    fun loadNor(uri: Uri, forDevice: Device?, any: Boolean = anyFirmware) {
        nor = null
        detectedId = null
        error = null
        busy = true
        scope.launch {
            val (failed, found) = withContext(Dispatchers.IO) {
                val e = Firmware.pick(context, uri, forDevice, any && (forDevice?.rx1950 == true || forDevice?.nandBoot == true))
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
        }
    }
    // A rotation can arrive while the copy runs; the file is read again.
    LaunchedEffect(Unit) { val uri = norUri; if (uri != null && nor == null) loadNor(uri, chosen) }
    val pickNor = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) { norUri = uri; loadNor(uri, chosen) }
    }
    fun changeDevice(d: Device?) {
        chosenId = d?.id
        val uri = norUri
        if (uri != null) loadNor(uri, d) else error = null
    }
    val pickNand = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) { nand = uri; error = null }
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

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Import firmware") },
                navigationIcon = {
                    IconButton(onClick = { model.closeFirmware() }) {
                        Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back")
                    }
                },
            )
        },
    ) { padding ->
        Column(Modifier.padding(padding).fillMaxSize().verticalScroll(rememberScrollState())) {
            val shown = when {
                chosen != null -> chosen!!.label
                detected != null -> "${detected!!.label}, from the firmware"
                else -> "Detect from the firmware"
            }
            ListItem(
                headlineContent = { Text("Device") },
                supportingContent = { Text(shown, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                trailingContent = {
                    Box {
                        TextButton(onClick = { choosing = true }, enabled = !busy) { Text("Change") }
                        DeviceMenu(choosing, { choosing = false }, "Detect from the firmware", { changeDevice(null) }, Device.shown.filterNot { it.zaurus }) { changeDevice(it) }
                    }
                },
            )
            ListItem(
                headlineContent = { Text(device?.firmwareLabel ?: "Firmware image") },
                supportingContent = { Text(name(nor) ?: "Not chosen", maxLines = 1, overflow = TextOverflow.Ellipsis) },
                trailingContent = { TextButton(onClick = { pickNor.launch(arrayOf("*/*")) }, enabled = !busy) { Text("Choose") } },
            )
            if (installed.isNotEmpty() && norUri == null) ListItem(
                headlineContent = { Text("Firmware variant") },
                supportingContent = { Text(variant?.label.orEmpty()) },
                trailingContent = {
                    Box {
                        TextButton(onClick = { choosingVariant = true }, enabled = !busy) { Text("Change") }
                        DropdownMenu(expanded = choosingVariant, onDismissRequest = { choosingVariant = false }) {
                            installed.forEach { item ->
                                DropdownMenuItem(text = { Text(item.label) }, onClick = {
                                    variant = item
                                    choosingVariant = false
                                })
                            }
                        }
                    }
                },
            )
            if (device?.hasSecondaryNand != false) ListItem(
                headlineContent = { Text(if (device?.rx1950 == true) "OS image (CEOS.nbf)" else if (device?.nandRequired == false) "NAND image (optional)" else "NAND image") },
                supportingContent = { Text(name(nand) ?: "Not chosen", maxLines = 1, overflow = TextOverflow.Ellipsis) },
                trailingContent = { TextButton(onClick = { pickNand.launch(arrayOf("*/*")) }, enabled = !busy) { Text("Choose") } },
            )
            error?.let {
                Text(it, color = MaterialTheme.colorScheme.error, modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp))
            }
            Button(
                enabled = !busy && device != null && (nor != null || (device.treo650 && norUri == null && variant in installed) || (anyFirmware && device.rx1950 && Firmware.primaryFirmware(context, device).isFile)) && (nand != null || !device.hasSecondaryNand || !device.nandRequired),
                shape = MaterialTheme.shapes.small,
                onClick = {
                    val d = device ?: return@Button
                    busy = true
                    error = null
                    scope.launch {
                        val (result, warning) = withContext(Dispatchers.IO) {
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
                        model.firmwareImported(d)
                        if (warning != null) model.notice = warning
                    }
                },
                modifier = Modifier.fillMaxWidth().padding(16.dp),
            ) { Text(if (busy) "Copying" else "Import") }
            if (busy) Progress()
        }
    }
}
