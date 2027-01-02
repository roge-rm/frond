package com.rm.frond.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ListItem
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.rm.frond.Device
import com.rm.frond.NetworkMode
import com.rm.frond.WifiSecurity
import com.rm.frond.RunningModel

// Dialogs the running bar's menu and sheets use.

// The job running now, with Cancel when it can be cancelled.
@Composable
fun BusyDialog(model: RunningModel) {
    model.busy?.let { label ->
        AlertDialog(onDismissRequest = {}, confirmButton = {
            if (model.canCancelFiles) TextButton(onClick = { model.cancelFiles() }, enabled = !model.cancellingFiles) {
                Text(if (model.cancellingFiles) "Cancelling" else "Cancel")
            }
        }, title = { Text(label) }, text = {
            val done = model.progress
            if (done == null) Progress()
            else androidx.compose.material3.LinearProgressIndicator(progress = { done },
                modifier = Modifier.fillMaxWidth().padding(vertical = 16.dp))
        })
    }
}

@Composable
fun AlertBox(model: RunningModel) {
    model.alert?.let { (title, text) ->
        AlertDialog(
            onDismissRequest = { model.alert = null },
            title = { Text(title) },
            text = { Text(text) },
            confirmButton = { TextButton(onClick = { model.alert = null }) { Text("OK") } },
        )
    }
}

@Composable
fun NetworkDialog(current: NetworkMode?, modes: List<NetworkMode>, onDismiss: () -> Unit,
                  security: WifiSecurity, device: Device, changeSecurity: (WifiSecurity) -> Unit, onChoose: (NetworkMode) -> Unit) {
    val choices = device.wifiSecurityModes
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(if (modes.isEmpty()) security.title else "Network") },
        text = {
            LazyColumn {
                items(modes) { mode ->
                    ListItem(
                        headlineContent = { Text(mode.label) },
                        leadingContent = { RadioButton(selected = mode == current, onClick = null) },
                        modifier = Modifier.clickableRow {
                            if (mode != current) onChoose(mode) else onDismiss()
                        },
                    )
                }
                if ((modes.isEmpty() || current == NetworkMode.WIRELESS) && choices.isNotEmpty()) {
                    if (modes.isNotEmpty()) item { Text(security.title) }
                    items(choices) { choice ->
                        if (choice == choices.firstOrNull { it.developerOnly(device) }) Text(WifiSecurity.DRIVER_WARNING)
                        ListItem(
                            headlineContent = { Text(choice.labelFor(device)) },
                            leadingContent = { RadioButton(selected = choice == security, onClick = null) },
                            modifier = Modifier.clickableRow {
                                if (choice != security) changeSecurity(choice) else onDismiss()
                            },
                        )
                    }
                }
            }
        },
        confirmButton = {},
        dismissButton = { TextButton(onClick = onDismiss) { Text("Cancel") } },
    )
}

@Composable
fun ResetDialog(device: Device, onDismiss: () -> Unit, onReset: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Reset the ${device.label} now?") },
        confirmButton = { TextButton(onClick = onReset) { Text("Reset") } },
        dismissButton = { TextButton(onClick = onDismiss) { Text("Cancel") } },
    )
}

@Composable
fun UpdateModeDialog(device: Device, onDismiss: () -> Unit, onStart: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Restart the ${device.label} in update mode now?") },
        confirmButton = { TextButton(onClick = onStart) { Text("Start") } },
        dismissButton = { TextButton(onClick = onDismiss) { Text("Cancel") } },
    )
}

@Composable
fun HardResetDialog(device: Device, onDismiss: () -> Unit, onHardReset: (saveFirst: Boolean) -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Hard reset") },
        text = {
            Text(when {
                device.a300 -> "Clear internal memory? SD and CF cards are kept."
                device.maemo -> "Restart from power off? Files and settings are kept."
                device.zaurusCorgi || device.zaurusPoodle -> "Reset the internal flash to factory settings? SD and CF cards are kept."
                device.h4350 -> "Clear programs, settings and files in RAM? iPAQ File Store and the SD card are kept."
                device.rx5915 -> "Erase programs, settings and files? iPAQ File Store and the SD card are kept."
                device.ipaq210 -> "Start a clean boot? Windows Mobile may erase installed programs and files."
                device.zaurusTosa -> "Erase the files and settings in Internal Flash?"
                else -> "Erase everything on the ${device.label}?"
            })
        },
        confirmButton = {
            Row {
                TextButton(onClick = { onHardReset(true) }) { Text("Save first") }
                TextButton(onClick = { onHardReset(false) }) { Text(if (device.maemo) "Restart" else if (device.ipaq210) "Clean boot" else "Erase") }
            }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text("Cancel") } },
    )
}
