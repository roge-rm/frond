package com.rm.frond.ui

import android.widget.Toast
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Checkbox
import androidx.compose.material3.ListItem
import androidx.compose.material3.ListItemDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import com.rm.frond.PhoneJobs
import com.rm.frond.PhoneJobs.Question.Kind

// What a Sony Ericsson phone's install, backup and restore show over the machine.
@Composable
internal fun PhoneDialogs(phone: PhoneJobs, busy: Boolean, state: RunningBarState) {
    val colours = ListItemDefaults.colors(containerColor = Color.Transparent)
    state.syncMachine?.let { machine ->
        if (phone.needsProfile) SyncDeviceDialog(machine, onClose = { phone.needsProfile = false }, protocol = state.syncProtocol)
    }
    if (busy) phone.question?.let { question ->
        var choice by remember(question) { mutableStateOf(0) }
        var on by remember(question) { mutableStateOf(question.on) }
        val notice = question.kind == Kind.NOTICE
        val confirm = question.kind == Kind.CONFIRM
        AlertDialog(
            onDismissRequest = {},
            title = { Text("Install") },
            text = {
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    Text(question.text)
                    question.items.forEachIndexed { i, item ->
                        if (question.kind == Kind.CHOOSE) ListItem(
                            headlineContent = { Text(item) },
                            leadingContent = { RadioButton(selected = i == choice, onClick = null) },
                            modifier = Modifier.clickableRow { choice = i },
                            colors = colours,
                        ) else if (i < on.size) ListItem(
                            headlineContent = { Text(item) },
                            leadingContent = { Checkbox(checked = on[i], onCheckedChange = null) },
                            modifier = Modifier.clickableRow { on = on.mapIndexed { n, value -> if (n == i) !value else value } },
                            colors = colours,
                        )
                    }
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    phone.answer(when (question.kind) {
                        Kind.CHOOSE -> PhoneJobs.YES + choice
                        Kind.OPTIONS -> PhoneJobs.chosen(on)
                        else -> PhoneJobs.YES
                    })
                }) { Text(if (confirm) "Yes" else "OK") }
            },
            dismissButton = if (notice) null else ({
                TextButton(onClick = { phone.answer(PhoneJobs.NO) }) { Text(if (confirm) "No" else "Cancel") }
            }),
        )
    }
    var restoring by remember { mutableStateOf<String?>(null) }
    phone.backups?.let { names ->
        AlertDialog(
            onDismissRequest = { phone.backups = null },
            title = { Text("Restore") },
            text = {
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    for (name in names) ListItem(
                        headlineContent = { Text(name) },
                        modifier = Modifier.clickableRow { phone.backups = null; restoring = name },
                        colors = colours,
                    )
                }
            },
            confirmButton = { TextButton(onClick = { phone.backups = null }) { Text("Cancel") } },
        )
    }
    restoring?.let { name ->
        AlertDialog(
            onDismissRequest = { restoring = null },
            title = { Text("Restore $name?") },
            text = { Text("Everything on C: is replaced with the backup's, and its card files are put back.") },
            confirmButton = {
                TextButton(onClick = { restoring = null; phone.restore(name) }) { Text("Restore", color = MaterialTheme.colorScheme.error) }
            },
            dismissButton = { TextButton(onClick = { restoring = null }) { Text("Cancel") } },
        )
    }
    phone.alert?.let { (title, text) ->
        AlertDialog(onDismissRequest = { phone.alert = null }, title = { Text(title) }, text = { Text(text) },
            confirmButton = { TextButton(onClick = { phone.alert = null }) { Text("OK") } })
    }
    val context = LocalContext.current
    LaunchedEffect(phone.note) {
        phone.note?.let {
            Toast.makeText(context, it, Toast.LENGTH_LONG).show()
            phone.note = null
        }
    }
}
