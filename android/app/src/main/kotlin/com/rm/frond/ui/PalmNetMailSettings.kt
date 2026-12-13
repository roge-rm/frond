package com.rm.frond.ui

import android.widget.Toast
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import com.rm.frond.PalmNetMail
import com.rm.frond.PalmNetMailEndpoint
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

@Composable
internal fun PalmNetMailSettings(dismiss: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var account by remember(context) { mutableStateOf(PalmNetMail.load(context)) }
    var saving by remember { mutableStateOf(false) }
    AlertDialog(
        onDismissRequest = { if (!saving) dismiss() },
        title = { Text("Palm.Net mail") },
        text = {
            Column(Modifier.heightIn(max = 480.dp).verticalScroll(rememberScrollState())) {
                OutlinedTextField(
                    account.sender, { account = account.copy(sender = it.take(254)) },
                    label = { Text("Email address") },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Email),
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                Endpoint("IMAP", account.imap) { account = account.copy(imap = it) }
                Endpoint("SMTP", account.smtp) { account = account.copy(smtp = it) }
            }
        },
        confirmButton = {
            TextButton(
                enabled = !saving && account.imap.port in 1..65535 && account.smtp.port in 1..65535,
                onClick = {
                    saving = true
                    val saved = account
                    scope.launch {
                        if (withContext(Dispatchers.IO) { PalmNetMail.save(context, saved) }) dismiss()
                        else {
                            saving = false
                            Toast.makeText(context, "Couldn't save the mail account.", Toast.LENGTH_SHORT).show()
                        }
                    }
                },
            ) { Text("Save") }
        },
        dismissButton = { TextButton(onClick = dismiss, enabled = !saving) { Text("Cancel") } },
    )
}

@Composable
private fun Endpoint(title: String, endpoint: PalmNetMailEndpoint, change: (PalmNetMailEndpoint) -> Unit) {
    Text(title, style = MaterialTheme.typography.titleMedium, modifier = Modifier.padding(top = 12.dp))
    OutlinedTextField(
        endpoint.host, { change(endpoint.copy(host = it.take(253), password = "")) },
        label = { Text("Server") }, singleLine = true, modifier = Modifier.fillMaxWidth(),
    )
    OutlinedTextField(
        if (endpoint.port > 0) endpoint.port.toString() else "",
        { change(endpoint.copy(port = it.filter(Char::isDigit).take(5).toIntOrNull() ?: 0)) },
        label = { Text("Port") },
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number), singleLine = true,
        isError = endpoint.port !in 1..65535, modifier = Modifier.fillMaxWidth(),
    )
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text("Use STARTTLS", modifier = Modifier.weight(1f))
        Switch(endpoint.startTls, { change(endpoint.copy(startTls = it)) })
    }
    OutlinedTextField(
        endpoint.username, { change(endpoint.copy(username = it.take(1024), password = "")) },
        label = { Text("Username") }, singleLine = true, modifier = Modifier.fillMaxWidth(),
    )
    OutlinedTextField(
        endpoint.password, { change(endpoint.copy(password = it.take(1024))) },
        label = { Text("App password") }, visualTransformation = PasswordVisualTransformation(),
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password), singleLine = true,
        modifier = Modifier.fillMaxWidth(),
    )
}
