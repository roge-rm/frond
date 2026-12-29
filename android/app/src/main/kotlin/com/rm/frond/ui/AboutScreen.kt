package com.rm.frond.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalUriHandler
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rm.frond.HomeModel
import com.rm.frond.LicenceEntry
import com.rm.frond.Licences

private const val SOURCE = "https://github.com/roge-rm/frond"

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AboutScreen(model: HomeModel) {
    val context = LocalContext.current
    val version = remember {
        runCatching { context.packageManager.getPackageInfo(context.packageName, 0).versionName }.getOrNull() ?: ""
    }
    val entries = remember { runCatching { Licences.entries(context) }.getOrDefault(emptyList()) }
    val uris = LocalUriHandler.current
    var keysOpen by remember { mutableStateOf(false) }
    if (keysOpen) {
        AlertDialog(
            onDismissRequest = { keysOpen = false },
            title = { Text("Hardware keyboard") },
            text = { Text(HARDWARE_KEYS) },
            confirmButton = { TextButton(onClick = { keysOpen = false }) { Text("OK") } },
        )
    }
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("About") },
                navigationIcon = {
                    IconButton(onClick = { model.aboutOpen = false }) {
                        Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back")
                    }
                },
            )
        },
    ) { padding ->
        Column(Modifier.padding(padding).fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp)) {
            Text("Frond $version", style = MaterialTheme.typography.titleLarge)
            Text("An emulator for classic handhelds.", Modifier.padding(top = 4.dp))
            Text("Copyright Frond, CloudpilotEmu and uARM authors.", Modifier.padding(top = 12.dp))
            Text("GPL-3.0-or-later, with no warranty.")
            TextButton(onClick = { uris.openUri(SOURCE) }) { Text("github.com/roge-rm/frond") }
            TextButton(onClick = { keysOpen = true }) { Text("Hardware keyboard…") }
            FrondBenchRows(enabled = false, onInstall = null)
            Header("Licences", Modifier.padding(top = 8.dp))
            Text("The source code of the libraries that come with Frond is in Frond-$version-library-sources.tar at " +
                "https://github.com/roge-rm/frond/releases", Modifier.padding(bottom = 8.dp))
            LicenceRow("GNU General Public License 3", "Frond", listOf(Licences.GPL))
            for (e in entries) LicenceRow(e.name, e.licence, e.files)
        }
    }
}

private const val HARDWARE_KEYS =
    "Arrow keys: five-way navigation\n" +
    "Enter: centre select\n" +
    "F1: Home\n" +
    "F2: Calendar\n" +
    "F3: Contacts\n" +
    "F4: Web\n" +
    "Escape: Power, on devices with a power key in the button bar, except the de-NVFS E2\n" +
    "On the Tungsten E2 and E3, F1 to F4 are Calendar, Contacts, Tasks and Note Pad.\n" +
    "On the Zire 72, F1 to F4 are Calendar, Contacts, Music and Camera, and F5 is the side voice button.\n" +
    "On the Tungsten C, the host keyboard types, Alt is the blue key, Alt+Shift is Find, F1 to F4 are Date Book, Contacts, VersaMail and Web, F6 is Home, the Menu key is Menu, and the number pad's Enter is centre select.\n" +
    "On the Tungsten T3, F1 to F4 are Calendar, Contacts, Tasks and Note Pad, and F5 is the voice button.\n" +
    "On the Tungsten T5, F1 to F4 are Home, Calendar, Contacts and Files.\n" +
    "On the LifeDrive, F1 to F4 are Home, Media, Files and Favorites, F5 is the voice button and F6 rotates the screen.\n" +
    "On the Zire 31, F1 and F2 are Calendar and Contacts.\n" +
    "On the Palm Z22, F1 and F2 are Calendar and Contacts.\n" +
    "On the Pilots, F1 to F4 are Date Book, Address, To Do and Memo Pad, and the up and down arrows scroll.\n" +
    "On the Sony CLIÉ TG50, F1 to F4 are Date Book, Address, To Do and Memo Pad, F5 is the voice button, F6 is Home, and left and right Alt are Blue and Red.\n" +
    "On the Sony CLIÉ T415, F1 to F4 are Date Book, Address, To Do and Memo Pad, Page Up and Page Down turn the Jog Dial, End presses it, and Home is the Jog Dial's Back.\n" +
    "On the Sony CLIÉ TJ25, TJ27, TJ35 and TJ37, F1 to F4 are Date Book, Address, To Do and Memo Pad, the left and right arrows are the arrow keys, Page Up and Page Down turn the Jog Dial, and End presses it.\n" +
    "On the Sony CLIÉ NX60, NX70V, NX73V, NX80V and NZ90, F1 to F4 are Date Book, Address, To Do and Memo Pad, F5 is the voice button, left and right Alt are Fn and Alt (the blue and red keys on the NX73V and NX80V), Page Up and Page Down turn the Jog Dial, End presses it, and Home is Back.\n" +
    "On the Tapwave Zodiac, the arrow keys push the stick, Enter and F10 press its centre, F1 to F4 are the Action buttons (bottom, right, left, top), F6 is Home, F7 is Function, and F8 and F9 are the left and right triggers.\n" +
    "On the HP iPAQ rx1950, F5 is the record button.\n" +
    "On the Psions, the host keyboard is the device's keyboard, by key position: Alt is Fn, F1 and the Menu key are Menu, Escape is Esc, and Backspace and Delete are Delete.\n" +
    "On the Series 5 and Series 5mx family, Insert, Home and Page Up are Record, Play and Stop.\n" +
    "On the Geofox One, the number pad is the device's number pad."

/** A name and licence that opens to the full notice. */
@Composable
private fun LicenceRow(name: String, licence: String, files: List<String>) {
    val context = LocalContext.current
    var open by remember { mutableStateOf(false) }
    HorizontalDivider()
    ListItem(
        headlineContent = { Text(name) },
        supportingContent = { Text(licence) },
        modifier = Modifier.clickable { open = !open },
    )
    if (open) {
        val text = remember(files) {
            runCatching { Licences.text(context, LicenceEntry(files, name, licence)) }.getOrDefault("Notice missing.")
        }
        SelectionContainer {
            Text(text, Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
                fontFamily = FontFamily.Monospace, fontSize = 11.sp, lineHeight = 14.sp)
        }
    }
}
