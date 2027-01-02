package com.rm.frond.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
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
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.rm.frond.CardFiles
import com.rm.frond.R
import com.rm.frond.RunningModel
import com.rm.frond.ZaurusPcLink

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun ZaurusPcLinkScreen(model: RunningModel) {
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) model.pcLink?.send(uri)
    }
    val save = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { uri ->
        model.pcLink?.finishSave(uri)
    }
    val pcLink = model.pcLink ?: return
    var newFolder by remember(pcLink) { mutableStateOf<String?>(null) }
    var deleteEntry by remember(pcLink) { mutableStateOf<ZaurusPcLink.Entry?>(null) }
    newFolder?.let { name ->
        AlertDialog(onDismissRequest = { newFolder = null }, title = { Text("New folder") },
            text = { OutlinedTextField(name, { newFolder = it }, label = { Text("Name") }, singleLine = true) },
            confirmButton = { TextButton(enabled = name.isNotBlank(), onClick = {
                newFolder = null
                pcLink.makeFolder(name)
            }) { Text("Create") } },
            dismissButton = { TextButton({ newFolder = null }) { Text("Cancel") } })
    }
    deleteEntry?.let { entry ->
        AlertDialog(onDismissRequest = { deleteEntry = null }, title = { Text("Delete ${entry.name}?") },
            confirmButton = { TextButton({
                deleteEntry = null
                pcLink.delete(entry)
            }) { Text("Delete") } },
            dismissButton = { TextButton({ deleteEntry = null }) { Text("Cancel") } })
    }
    pcLink.uploadClash?.let { name ->
        fun cancel() = pcLink.answerUpload(CardFiles.Clash.CANCEL)
        AlertDialog(
            onDismissRequest = ::cancel,
            title = { Text("$name is already here") },
            confirmButton = {
                Row {
                    if (pcLink.canReplace) TextButton(onClick = { pcLink.answerUpload(CardFiles.Clash.REPLACE) }) {
                        Text("Replace")
                    }
                    TextButton(onClick = { pcLink.answerUpload(CardFiles.Clash.KEEP_BOTH) }) { Text("Keep both") }
                }
            },
            dismissButton = { TextButton(onClick = ::cancel) { Text("Cancel") } },
        )
    }
    LaunchedEffect(pcLink.saveName) { pcLink.startSave()?.let { save.launch(it) } }
    Scaffold(
        modifier = Modifier.fillMaxSize().pointerInput(Unit) { detectTapGestures {} },
        topBar = {
            TopAppBar(
                title = { Text(if (pcLink.direct) "Files" else if (pcLink.phone) "Phone files" else "PC Link") },
                navigationIcon = {
                    if (pcLink.folder.isNotEmpty()) IconButton(pcLink::back, enabled = pcLink.idle) {
                        Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Parent folder")
                    }
                },
                actions = {
                    TextButton(enabled = pcLink.canSend, onClick = { pick.launch(arrayOf("*/*")) }) {
                        Text("Send file…")
                    }
                    IconButton(pcLink::refresh, enabled = pcLink.idle) {
                        Icon(Icons.Default.Refresh, contentDescription = "Refresh")
                    }
                    IconButton(pcLink::close, enabled = !pcLink.closing) {
                        Icon(Icons.Default.Close, contentDescription = "Close PC Link")
                    }
                },
            )
        },
    ) { padding ->
        Column(Modifier.padding(padding)) {
            Text(pcLink.pathLabel,
                style = MaterialTheme.typography.titleSmall,
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp))
            (if (pcLink.closing) "Disconnecting" else pcLink.operation)?.let { operation ->
                LinearProgressIndicator(Modifier.fillMaxWidth())
                Text(operation, modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp))
            }
            pcLink.error?.let {
                Text(it, color = MaterialTheme.colorScheme.error,
                    modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp))
            }
            if (pcLink.phone && pcLink.folder.isNotEmpty())
                TextButton({ newFolder = "" }, enabled = pcLink.canChange) { Text("New folder…") }
            val entries = pcLink.entries
            if (entries?.isEmpty() == true) EmptyNote(if (pcLink.choosingCard) "No cards are available." else "No files")
            if (entries != null) LazyColumn(Modifier.fillMaxSize()) {
                items(entries) { entry ->
                    PcLinkEntry(entry, pcLink) { deleteEntry = entry }
                }
            }
        }
    }
}

@Composable
private fun PcLinkEntry(entry: ZaurusPcLink.Entry, pcLink: ZaurusPcLink, delete: () -> Unit) {
    ListItem(
        headlineContent = { Text(pcLink.displayName(entry), maxLines = 1, overflow = TextOverflow.Ellipsis) },
        leadingContent = if (entry.directory) {
            { Icon(painterResource(R.drawable.ic_folder), contentDescription = null) }
        } else null,
        trailingContent = if (entry.directory && !pcLink.canDelete(entry)) null else {
            {
                Row {
                    if (!entry.directory) TextButton({ pcLink.receive(entry.name) }, enabled = pcLink.idle) {
                        Text("Save…")
                    }
                    if (pcLink.canDelete(entry)) TextButton(delete) { Text("Delete…") }
                }
            }
        },
        modifier = if (entry.directory) Modifier.clickable(enabled = pcLink.idle) {
            pcLink.openFolder(if (pcLink.folder.isEmpty()) entry.name else "${pcLink.folder}/${entry.name}")
        } else Modifier,
    )
}
