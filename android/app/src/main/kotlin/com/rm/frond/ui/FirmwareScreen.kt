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
                onClick = { form.import { d, _ -> model.firmwareImported(d) } },
                modifier = Modifier.fillMaxWidth().padding(16.dp),
            ) { Text(if (form.busy) "Copying" else "Import") }
            if (form.busy) Progress()
        }
    }
}
