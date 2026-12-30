package com.rm.frond.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.Button
import androidx.compose.material3.ListItem
import androidx.compose.material3.TextButton
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import com.rm.frond.Device
import com.rm.frond.Firmware
import com.rm.frond.RitaFirmware
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.rm.frond.HomeModel

// Picks a NOR and NAND image, or a 68k device's ROM, with the system file picker, finds the device from
// it like the desktop (or takes the chosen one), checks them and copies them in. Add machine has the same
// rows on its own screen.
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun FirmwareScreen(model: HomeModel) {
    val form = rememberFirmwareForm(model, model.startAfterImport)
    val context = LocalContext.current
    // Bumped after a remove so the list is read again.
    var changes by remember { mutableIntStateOf(0) }
    var removing by rememberSaveable { mutableStateOf<String?>(null) }
    var replacing by rememberSaveable { mutableStateOf(false) }
    val storedDevices = remember(changes, model.sessions) { Device.entries.filter { Firmware.ready(context, it) } }
    val toRemove = storedDevices.firstOrNull { it.id == removing }
    val picked = form.device
    val importIt = { form.import { d, _ -> model.firmwareImported(d) } }
    toRemove?.let { d ->
        val users = model.sessions.filter { it.device == d }.map { it.name }
        val text = "Saved machines still start. New machines of this device need the firmware again." +
            (if (d.treo650) " All the Treo 650 firmware variants are removed." else "") +
            (if (users.isNotEmpty()) "\n\nMachines of this device: ${users.joinToString(", ")}" else "")
        DestructiveConfirm("Remove the ${d.label} firmware?", text, "Remove", { removing = null }) {
            // Only the images go; the any-firmware mark and the Treo's variant choice stay for the machines added with them.
            val folder = Firmware.folder(context, d)
            if (d.splitFirmware) {
                form.error = RitaFirmware.remove(folder)
            } else folder.walkTopDown().maxDepth(2).filter { it.isFile && it.name.endsWith(".bin") }.forEach { it.delete() }
            changes++
            model.reload()
        }
    }
    if (replacing && picked != null) DestructiveConfirm("Replace firmware?", "The ${picked.label} firmware is already stored. Replace it with this file?", "Replace", { replacing = false }, importIt)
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
            FirmwareRows(form, zaurus = false, stored = false)
            Button(
                enabled = form.canImport,
                shape = MaterialTheme.shapes.small,
                onClick = { if (picked != null && form.norUri != null && replacesStored(context, picked)) replacing = true else importIt() },
                modifier = Modifier.fillMaxWidth().padding(16.dp),
            ) { Text(if (form.busy) "Copying" else "Import") }
            if (form.busy) Progress()
            Text("Stored firmware", Modifier.padding(start = 16.dp, top = 16.dp), style = MaterialTheme.typography.titleSmall)
            if (storedDevices.isEmpty()) Text("No firmware stored", Modifier.padding(16.dp), color = MaterialTheme.colorScheme.onSurfaceVariant)
            for (d in storedDevices) ListItem(
                headlineContent = { Text(d.label) },
                trailingContent = { TextButton(enabled = !form.busy, onClick = { removing = d.id }) { Text("Remove") } },
            )
        }
    }
}

// True when the picked file would replace different stored firmware. A Treo adds a variant and a Device Emulator
// image is stored by its own id, so neither asks.
private fun replacesStored(context: android.content.Context, device: Device): Boolean {
    if (device.splitFirmware || device.treo650 || device.deviceEmulator || !Firmware.ready(context, device)) return false
    val picked = Firmware.picked(context)
    val stored = Firmware.primaryFirmware(context, device)
    if (!picked.isFile || !stored.isFile || picked.length() != stored.length()) return picked.isFile
    val x = ByteArray(1 shl 20)
    val y = ByteArray(1 shl 20)
    picked.inputStream().use { a ->
        stored.inputStream().use { b ->
            while (true) {
                val n = a.readNBytes(x, 0, x.size)
                val m = b.readNBytes(y, 0, y.size)
                if (n != m || !java.util.Arrays.equals(x, 0, n, y, 0, n)) return true
                if (n < x.size) return false
            }
        }
    }
}
