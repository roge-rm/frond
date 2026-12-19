package com.rm.frond.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import com.rm.frond.Device
import com.rm.frond.DevicePicker

// The device menu: Detect (when given), then the groups. A group shows its devices under a back row.
@Composable
fun DeviceMenu(
    expanded: Boolean,
    onDismiss: () -> Unit,
    detect: String? = null,
    onDetect: () -> Unit = {},
    devices: List<Device> = Device.shown,
    disabled: List<Device> = emptyList(),
    onPick: (Device) -> Unit,
) {
    var group by remember { mutableStateOf<String?>(null) }
    val groups = remember(devices, disabled) { DevicePicker.groups(devices + disabled) }
    DropdownMenu(expanded = expanded, onDismissRequest = { group = null; onDismiss() }) {
        val open = groups.firstOrNull { it.first == group }
        if (open == null) {
            if (detect != null) DropdownMenuItem(text = { Text(detect) }, onClick = { onDetect(); onDismiss() })
            for ((name, _) in groups) DropdownMenuItem(text = { Text(name) }, onClick = { group = name })
        } else {
            DropdownMenuItem(
                text = { Text(open.first) },
                leadingIcon = { Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back") },
                onClick = { group = null },
            )
            for (d in open.second) DropdownMenuItem(text = { Text(d.listLabel) }, enabled = d !in disabled, onClick = {
                group = null
                onPick(d)
                onDismiss()
            })
        }
    }
}
