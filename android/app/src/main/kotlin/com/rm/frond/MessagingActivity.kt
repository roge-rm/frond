package com.rm.frond

import android.graphics.BitmapFactory
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.consumeWindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ListItem
import androidx.compose.material3.PrimaryTabRow
import androidx.compose.material3.Tab
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.unit.dp
import com.rm.frond.ui.FrondTheme
import java.text.DateFormat
import java.util.Date
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class MessagingActivity : ComponentActivity() {
    private var centreVisible by mutableStateOf(false)
    override fun onResume() {
        super.onResume()
        centreVisible = true
    }
    override fun onPause() {
        centreVisible = false
        super.onPause()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            FrondTheme { Centre(MessagingCentre.selected(intent), MessagingCentre.showFaxes(intent), ::finish) }
        }
    }

    @OptIn(ExperimentalMaterial3Api::class)
    @Composable
    private fun Centre(initial: String?, initialFaxes: Boolean, back: () -> Unit) {
        val scope = rememberCoroutineScope()
        var showFaxes by rememberSaveable { mutableStateOf(initialFaxes) }
        var recipients by remember { mutableStateOf(emptyList<MessagingCentre.Recipient>()) }
        var selected by rememberSaveable { mutableStateOf(initial.orEmpty()) }
        var messages by remember { mutableStateOf(emptyList<MessagingCentre.Message>()) }
        var draft by rememberSaveable { mutableStateOf("") }
        var picture by remember { mutableStateOf<ByteArray?>(null) }
        var choose by remember { mutableStateOf(false) }
        var busy by remember { mutableStateOf(false) }
        var error by remember { mutableStateOf<String?>(null) }
        var preview by remember { mutableStateOf<ImageBitmap?>(null) }
        var confirmDiscard by remember { mutableStateOf<Long?>(null) }
        val recipient = recipients.firstOrNull { it.id == selected }

        LaunchedEffect(Unit) {
            recipients = withContext(Dispatchers.IO) { MessagingCentre.recipients(applicationContext, initial) }
            if (selected.isEmpty()) selected = recipients.firstOrNull()?.id.orEmpty()
        }
        val incoming = remember(selected, showFaxes, centreVisible) { HostNotifications.Incoming() }
        var cue by remember(incoming) { mutableStateOf(0) }
        LaunchedEffect(cue) {
            if (cue != 0) {
                delay(2500)
                cue = 0
            }
        }
        suspend fun refresh(number: String) {
            val rows = withContext(Dispatchers.IO) { MessagingCentre.messages(applicationContext, number) }
            if (selected != recipient?.id || showFaxes || !centreVisible) return
            messages = rows
            if (incoming.refresh(number, rows)) cue++
        }
        LaunchedEffect(recipient?.number, incoming) {
            if (showFaxes || !centreVisible) return@LaunchedEffect
            val number = recipient?.number ?: return@LaunchedEffect
            messages = emptyList()
            while (true) {
                refresh(number)
                delay(1000)
            }
        }
        val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri != null) scope.launch {
                busy = true
                val bytes = withContext(Dispatchers.IO) {
                    runCatching {
                        contentResolver.openInputStream(uri)?.use { input ->
                            val buffer = ByteArray(MessagingCentre.maxAttachment + 1)
                            var size = 0
                            while (size < buffer.size) {
                                val count = input.read(buffer, size, buffer.size - size)
                                if (count <= 0) break
                                size += count
                            }
                            val result = buffer.copyOf(size)
                            result.takeIf { it.size in 4..MessagingCentre.maxAttachment &&
                                it[0] == 0xff.toByte() && it[1] == 0xd8.toByte() }
                        }
                    }.getOrNull()
                }
                if (bytes == null) error = "Choose a JPEG under 300 KB."
                else picture = bytes
                busy = false
            }
        }
        Scaffold(topBar = {
            TopAppBar(title = { Text("Messaging Centre") },
                navigationIcon = { IconButton(onClick = back) {
                    Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back")
                } })
        }) { padding ->
            Column(Modifier.fillMaxSize().padding(padding).consumeWindowInsets(padding).imePadding().padding(horizontal = 16.dp)) {
                PrimaryTabRow(selectedTabIndex = if (showFaxes) 1 else 0) {
                    Tab(selected = !showFaxes, onClick = { showFaxes = false }, text = { Text("Messages") })
                    Tab(selected = showFaxes, onClick = { showFaxes = true }, text = { Text("Faxes") })
                }
                if (showFaxes) {
                    Faxes()
                    return@Column
                }
                SelectionContainer {
                    Text(MessagingCentre.centreNumber, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                Box {
                    TextButton(onClick = { choose = true }, enabled = recipients.isNotEmpty() && !busy) {
                        Text(recipient?.let { "To · ${it.name} · ${it.number}" } ?: "To")
                    }
                    DropdownMenu(expanded = choose, onDismissRequest = { choose = false }) {
                        for (item in recipients) {
                            DropdownMenuItem(text = { Text("${item.name} · ${item.number}") }, onClick = {
                                selected = item.id
                                picture = null
                                error = null
                                choose = false
                            })
                        }
                    }
                }
                if (cue != 0) Text("New message")
                LazyColumn(Modifier.weight(1f).fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    items(messages, key = { it.id }) { row ->
                        fun name(number: String) = when (number) {
                            MessagingCentre.centreNumber -> "Messaging Centre"
                            else -> recipients.firstOrNull { it.number == number }?.name ?: number
                        }
                        Column {
                            Text("${name(row.sender)} → ${name(row.recipient)}", style = MaterialTheme.typography.titleSmall)
                            if (row.text.isNotEmpty()) Text(row.text)
                            if (row.attachmentExpired) Text("Attachment expired")
                            if (row.attachment) TextButton(onClick = {
                                scope.launch {
                                    preview = withContext(Dispatchers.IO) {
                                        MessagingCentre.attachment(applicationContext, row.id)?.let { bytes ->
                                            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                                            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
                                            if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return@let null
                                            val sample = generateSequence(1) { it * 2 }
                                                .first { maxOf(bounds.outWidth, bounds.outHeight) / it <= 1024 }
                                            BitmapFactory.decodeByteArray(bytes, 0, bytes.size,
                                                BitmapFactory.Options().apply { inSampleSize = sample })?.asImageBitmap()
                                        }
                                    }
                                    if (preview == null) error = "Couldn't open the attachment."
                                }
                            }) { Text("Open attachment") }
                            Row {
                                Text(MessagingCentre.status(row.state), Modifier.weight(1f), style = MaterialTheme.typography.bodySmall)
                                if (row.state == 2) TextButton(onClick = {
                                    scope.launch {
                                        val ok = withContext(Dispatchers.IO) { MessagingCentre.retry(applicationContext, row.id) }
                                        if (!ok) error = "Can't retry this message yet."
                                        recipient?.let { refresh(it.number) }
                                    }
                                }) { Text("Retry") }
                                if (row.state < 3) TextButton(onClick = { confirmDiscard = row.id }) { Text("Discard") }
                            }
                        }
                    }
                }
                error?.let { Text(it, color = MaterialTheme.colorScheme.error) }
                if (recipient != null && (recipient.sms || recipient.mms)) {
                    OutlinedTextField(draft, { draft = it }, label = { Text("Message") }, maxLines = 4,
                        enabled = !busy, modifier = Modifier.fillMaxWidth())
                    Row(Modifier.fillMaxWidth().padding(vertical = 8.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        if (recipient.mms) {
                            TextButton(onClick = { picker.launch(arrayOf("image/jpeg")) }, enabled = !busy) { Text("Attach") }
                            if (picture != null) TextButton(onClick = { picture = null }) { Text("Remove attachment") }
                        }
                        Button(enabled = !busy && (picture != null || recipient.sms && draft.isNotBlank()), onClick = {
                            scope.launch {
                                busy = true
                                error = null
                                val attached = picture
                                val body = draft
                                val sent = withContext(Dispatchers.IO) {
                                    MessagingCentre.send(applicationContext, recipient.number, body, attached)
                                }
                                if (sent) { draft = ""; picture = null; refresh(recipient.number) }
                                else error = "Couldn't queue the message. Check the length and try again."
                                busy = false
                            }
                        }) { Text("Send") }
                    }
                }
            }
        }
        preview?.let { bitmap ->
            AlertDialog(onDismissRequest = { preview = null }, title = { Text("Attachment") },
                text = { Image(bitmap, contentDescription = "Attachment", modifier = Modifier.fillMaxWidth().heightIn(max = 360.dp)) },
                confirmButton = { TextButton(onClick = { preview = null }) { Text("Close") } })
        }
        confirmDiscard?.let { id ->
            AlertDialog(onDismissRequest = { confirmDiscard = null }, title = { Text("Discard this message?") },
                dismissButton = { TextButton(onClick = { confirmDiscard = null }) { Text("Cancel") } },
                confirmButton = { TextButton(onClick = {
                    confirmDiscard = null
                    scope.launch {
                        val ok = withContext(Dispatchers.IO) { MessagingCentre.discard(applicationContext, id) }
                        if (!ok) error = "Couldn't discard the message."
                        recipient?.let { refresh(it.number) }
                    }
                }) { Text("Discard") } })
        }
    }

    @Composable
    private fun Faxes() {
        val scope = rememberCoroutineScope()
        var pages by remember { mutableStateOf<List<MessagingFaxes.Page>?>(null) }
        var machine by rememberSaveable { mutableStateOf<String?>(null) }
        var filename by rememberSaveable { mutableStateOf<String?>(null) }
        var saving by remember { mutableStateOf(false) }
        var error by remember { mutableStateOf<String?>(null) }
        LaunchedEffect(Unit) {
            while (true) {
                pages = withContext(Dispatchers.IO) { MessagingCentre.faxes(applicationContext) }
                delay(2000)
            }
        }
        val save = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("image/tiff")) { uri ->
            val id = machine
            val name = filename
            machine = null
            filename = null
            if (uri != null && id != null && name != null) scope.launch {
                saving = true
                error = null
                error = withContext(Dispatchers.IO) {
                    val document = ExportDocument(contentResolver, uri)
                    document.guard {
                        try {
                            val bytes = MessagingCentre.faxPage(applicationContext, id, name)
                                ?: return@guard "Couldn't save the fax."
                            document.stage(cacheDir) { it.write(bytes) }
                            null
                        } catch (e: Exception) {
                            if (e is ExportDamaged) throw e
                            "Couldn't save the fax."
                        }
                    }
                }
                saving = false
            }
        }

        error?.let { Text(it, color = MaterialTheme.colorScheme.error) }
        val rows = pages.orEmpty()
        if (pages?.isEmpty() == true) Text("No fax pages yet.", Modifier.padding(top = 16.dp))
        LazyColumn(Modifier.fillMaxWidth()) {
            items(rows, key = { "${it.machineId}/${it.name}" }) { page ->
                val date = remember(page.modified) {
                    DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT).format(Date(page.modified))
                }
                ListItem(
                    headlineContent = { Text(page.machineName) },
                    supportingContent = { Text("${page.name} · $date") },
                    trailingContent = {
                        TextButton(enabled = !saving && filename == null, onClick = {
                            error = null
                            machine = page.machineId
                            filename = page.name
                            save.launch(page.name)
                        }) { Text("Save TIFF…") }
                    }
                )
            }
        }
    }

}
