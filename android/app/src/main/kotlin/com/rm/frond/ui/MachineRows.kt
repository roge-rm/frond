package com.rm.frond.ui

import android.hardware.camera2.CameraCharacteristics
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.PlainTooltip
import androidx.compose.material3.TooltipBox
import androidx.compose.material3.TooltipDefaults
import androidx.compose.material3.rememberTooltipState
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import com.rm.frond.CameraFrames
import com.rm.frond.DanaKeyboard
import com.rm.frond.DanaPointer
import com.rm.frond.DanaZoom
import com.rm.frond.isDana
import com.rm.frond.CpuSpeed
import com.rm.frond.Device
import com.rm.frond.Engine
import com.rm.frond.BarMode
import com.rm.frond.TouchControls
import com.rm.frond.BatteryInfo
import com.rm.frond.BatteryMode
import com.rm.frond.JogControls
import com.rm.frond.JogLandscape
import com.rm.frond.PsionModel
import com.rm.frond.MachineSettings
import com.rm.frond.MusicOutput
import com.rm.frond.ZodiacMidiChoice
import com.rm.frond.PhoneCamera
import com.rm.frond.RunningMenu
import com.rm.frond.RunningModel
import com.rm.frond.ScreenSize
import kotlin.math.roundToInt

// Per-machine settings rows shared by the Edit settings screen (form style) and the running menu (list style).
// note is a one-clause line under a row, used for "Applies at next start"; reason replaces it while the row is greyed.
const val APPLIES_AT_NEXT_START = "Applies at next start"

fun Device.isTg50() = id == "sony-clie-tg50"

@Composable
fun MachineSwitchRow(
    label: String, checked: Boolean, listStyle: Boolean, enabled: Boolean = true, note: String? = null,
    reason: String? = null, onChange: (Boolean) -> Unit,
) {
    if (!listStyle) {
        SwitchRow(label, checked, enabled, if (enabled) null else reason, onChange)
        return
    }
    val faded = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.38f)
    val line = if (enabled) note else reason
    ListItem(
        headlineContent = { Text(label, color = if (enabled) Color.Unspecified else faded) },
        supportingContent = if (line != null) ({ Text(line, color = MaterialTheme.colorScheme.onSurfaceVariant) }) else null,
        trailingContent = { Switch(checked = checked, enabled = enabled, onCheckedChange = onChange) },
        modifier = if (enabled) Modifier.clickableRow { onChange(!checked) } else Modifier,
    )
}

@Composable
fun <T> MachineChoiceRow(
    label: String, value: T, options: List<T>, name: (T) -> String, listStyle: Boolean,
    describe: (T) -> String? = { null }, note: String? = null, onChange: (T) -> Unit,
) {
    if (!listStyle) {
        Choice(label, value, options, name, describe = describe, onChange = onChange)
        return
    }
    var open by remember { mutableStateOf(false) }
    Column(Modifier.fillMaxWidth()) {
        ListItem(
            headlineContent = { Text(label) },
            supportingContent = { Text(if (note == null) name(value) else "${name(value)}\n$note") },
            modifier = Modifier.clickableRow { open = true },
        )
        DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
            for (o in options) DropdownMenuItem(
                text = {
                    Column {
                        Text(name(o))
                        describe(o)?.let { Text(it, style = MaterialTheme.typography.bodySmall) }
                    }
                },
                onClick = { open = false; onChange(o) },
            )
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun UnavailableRow(title: String, reason: String = Device.HARDWARE_REASON) {
    TooltipBox(
        positionProvider = TooltipDefaults.rememberPlainTooltipPositionProvider(),
        tooltip = { PlainTooltip { Text(reason) } },
        state = rememberTooltipState(),
    ) {
        ListItem(
            headlineContent = { Text(title, color = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.38f)) },
            supportingContent = { Text(reason) },
        )
    }
}

@Composable
internal fun PendingAudioRows(device: Device) {
    if (!device.headphonesSupported) device.reasonFor(Device.HEADPHONES)?.let { UnavailableRow("Headphones", it) }
    device.reasonFor(Device.ATRAC)?.let { UnavailableRow("ATRAC/OpenMG", it) }
    device.reasonFor(Device.SMAF)?.let { UnavailableRow("SMF/SMAF", it) }
    device.reasonFor(Device.WIRED_REMOTE)?.let { UnavailableRow("Headphone remote", it) }
    if (device.nokiaE90) UnavailableRow("Vibration")
    device.reasonFor(Device.CALL_AUDIO)?.let { UnavailableRow("Call audio", it) }
}

// Display settings shared by the running sheet and the machine editor.
@Composable
fun MachineDisplayRows(
    device: Device, settings: MachineSettings, listStyle: Boolean, sizeNote: String? = null, onChange: (MachineSettings) -> Unit,
) {
    if (device.id == MachineSettings.PSION_REVO_PLUS) {
        MachineChoiceRow("Model", settings.psionModel, PsionModel.entries, { it.label }, listStyle) { onChange(settings.copy(psionModel = it)) }
    }
    if (device.isDana()) {
        MachineChoiceRow("Keyboard", settings.danaView.keyboard, DanaKeyboard.entries, { it.label }, listStyle) {
            onChange(settings.copy(danaView = settings.danaView.copy(keyboard = it)))
        }
        MachineChoiceRow("Screen zoom", settings.danaView.zoom, DanaZoom.entries, { it.label }, listStyle) {
            onChange(settings.copy(danaView = settings.danaView.copy(zoom = it)))
        }
        MachineChoiceRow("Screen pointer", settings.danaView.pointer, DanaPointer.entries, { it.label }, listStyle) {
            onChange(settings.copy(danaView = settings.danaView.copy(pointer = it)))
        }
    } else {
        MachineChoiceRow("Size", settings.size, ScreenSize.entries, { it.label }, listStyle, note = sizeNote) { onChange(settings.copy(size = it)) }
    }
    MachineSwitchRow("Smooth pixels", settings.smoothing, listStyle) { onChange(settings.copy(smoothing = it)) }
    if (!device.runs68k) MachineSwitchRow("Show CPU speed", settings.showMips, listStyle) { onChange(settings.copy(showMips = it)) }
    if (device.lcdContrast) MachineContrastRow(settings, listStyle, onChange)
    if (device.nokiaE90) {
        UnavailableRow("Camera")
        UnavailableRow("Indicator lights")
        UnavailableRow("microSD")
    }
    if (device.folds) device.reasonFor(Device.BACKLIGHT)?.let { UnavailableRow("Backlight", it) }
    MachineChoiceRow("Top bar", settings.barMode, BarMode.entries, { it.label }, listStyle) { onChange(settings.copy(barMode = it)) }
    val screenOnly = settings.screenOnly
    MachineSwitchRow("Screen only", screenOnly, listStyle) { onChange(settings.copy(screenOnly = it)) }
    MachineChoiceRow("Touch controls", settings.touchControls, listOf<TouchControls?>(null) + TouchControls.entries,
        { it?.label ?: "App setting" }, listStyle) { onChange(settings.copy(touchControls = it)) }
    if (device.keyboardChoice) {
        MachineSwitchRow(if (device.hasSlider) "Open slider" else "Show keyboard", settings.showKeyboard, listStyle,
            enabled = device.hasSlider || !screenOnly,
            reason = "Off while Screen only is on") {
            onChange(settings.copy(showKeyboard = it))
        }
    }
    if (device.jogControls) {
        val choices = device.jogChoices
        val current = settings.jogControls.takeIf { it in choices } ?: choices.first()
        MachineChoiceRow("Jog controls", current, choices, { it.label(device.jogBesideButtons) }, listStyle) {
            onChange(settings.copy(jogControls = it))
        }
    }
    if (device.jogControls && device.clieGamepad) {
        MachineChoiceRow("Jog in landscape", settings.jogLandscape, JogLandscape.entries, { it.label }, listStyle) {
            onChange(settings.copy(jogLandscape = it))
        }
    }
}

@Composable
fun MachineSoundRow(device: Device, settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    MachineSwitchRow("Sound", device.sound && settings.sound, listStyle, enabled = device.sound, reason = Device.HARDWARE_REASON) {
        onChange(settings.copy(sound = it))
    }
}

@Composable
fun MachineHeadphonesRow(settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    MachineSwitchRow("Headphones in", settings.headphonesIn, listStyle) {
        onChange(settings.copy(headphonesIn = it))
    }
}

// Low-latency audio. The firmware only picks the preview or the queue-only mode at start.
@Composable
fun MachineAudioPreviewRow(
    device: Device, settings: MachineSettings, listStyle: Boolean, note: String? = null,
    onChange: (MachineSettings) -> Unit,
) {
    val usable = device.lowLatencyAudio
    MachineSwitchRow("Low-latency audio", usable && settings.fastAudio, listStyle, usable, note, RunningMenu.NOT_ON_DEVICE) {
        onChange(settings.copy(fastAudio = it))
    }
}

@Composable
fun MachineRumbleRow(device: Device, settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    MachineSwitchRow(if (device.zodiac) "Rumble" else "Vibrate", settings.rumble, listStyle) {
        onChange(settings.copy(rumble = it))
    }
}

// The phone key held to record, for a device with a voice or record key.
@Composable
fun MachineRecordKeyRow(settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    MachineChoiceRow("Record key", settings.recordKey, com.rm.frond.RecordKey.entries, { it.label }, listStyle) { onChange(settings.copy(recordKey = it)) }
}

// Exact or Fast, for ARM devices.
@Composable
fun MachineEngineRow(settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    MachineChoiceRow("Engine", settings.engine, Engine.entries, { it.label }, listStyle, { it.line }) { onChange(settings.copy(engine = it)) }
}

// Zodiac only; the core uses it in Fast only, so it's greyed in Exact.
@Composable
fun MachineDirectStickRow(settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    MachineSwitchRow("Direct stick", settings.directStick, listStyle, enabled = settings.engine == Engine.FAST,
        reason = "Needs the Fast engine") {
        onChange(settings.copy(directStick = it))
    }
}

// X51v only; the core uses it in Fast only, so it's greyed in Exact.
@Composable
fun MachineHostGpu3dRow(settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    MachineSwitchRow("Host GPU 3D", settings.hostGpu3d, listStyle, enabled = settings.engine == Engine.FAST,
        reason = "Needs the Fast engine") {
        onChange(settings.copy(hostGpu3d = it))
    }
}

// Treo 180, 180g, 270 and 300: Blazer's web pages, and sites on this phone or the home network blocked.
@Composable
fun MachineWebPagesRows(settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    MachineSwitchRow("Web pages", settings.webPages, listStyle) { onChange(settings.copy(webPages = it)) }
    MachineSwitchRow("Block sites on this phone and home network", settings.webBlockLocal, listStyle, enabled = settings.webPages,
        reason = "Needs Web pages") {
        onChange(settings.copy(webBlockLocal = it))
    }
}

// The LCD contrast, 0 to 100. The change is saved when the slider is let go.
@Composable
fun MachineContrastRow(settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    var value by remember(settings.contrast) { mutableFloatStateOf(settings.contrast.toFloat()) }
    val slider = @Composable {
        Slider(
            value = value,
            onValueChange = { value = it },
            valueRange = 0f..100f,
            onValueChangeFinished = {
                val next = value.roundToInt()
                if (next != settings.contrast) onChange(settings.copy(contrast = next, contrastSet = true))
            },
        )
    }
    if (listStyle) {
        ListItem(headlineContent = { Text("Contrast: ${value.roundToInt()}") }, supportingContent = { slider() })
    } else {
        Column(Modifier.fillMaxWidth().padding(vertical = 8.dp)) {
            Text("Contrast: ${value.roundToInt()}", style = MaterialTheme.typography.bodyLarge)
            slider()
        }
    }
}

// The Battery setting: Maximum, Set level with a slider, or Host battery, and Charging for the first two. info is what
// the core said about the running machine: nothing changes until it answers, and an unavailable battery greys all of
// it; a machine that can't charge greys Charging, keeping the saved choice. Edit settings passes null.
@Composable
fun MachineBatteryRows(settings: MachineSettings, listStyle: Boolean, info: BatteryInfo?, externalPower: Boolean = false, chargingEmulated: Boolean = true, onChange: (MachineSettings) -> Unit) {
    val usable = info == null || (info.known && info.supported)
    val faded = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.38f)
    if (usable) {
        MachineChoiceRow("Battery", settings.batteryMode, BatteryMode.entries, { it.label }, listStyle) { onChange(settings.copy(batteryMode = it)) }
    } else {
        ListItem(headlineContent = { Text("Battery", color = faded) },
            supportingContent = { Text(settings.batteryMode.label, color = MaterialTheme.colorScheme.onSurfaceVariant) })
    }
    if (settings.batteryMode == BatteryMode.LEVEL) MachineBatteryLevelRow(settings, listStyle, usable, onChange)
    if (settings.batteryMode != BatteryMode.HOST) {
        MachineSwitchRow(if (externalPower) "External power" else "Charging", settings.batteryCharging, listStyle,
            usable && (info?.chargingSupported ?: chargingEmulated),
            reason = if (usable) Device.HARDWARE_REASON else null) {
            onChange(settings.copy(batteryCharging = it))
        }
    }
}

// The battery level, 0 to 100. The change is saved when the slider is let go.
@Composable
private fun MachineBatteryLevelRow(settings: MachineSettings, listStyle: Boolean, enabled: Boolean, onChange: (MachineSettings) -> Unit) {
    var value by remember(settings.batteryLevel) { mutableFloatStateOf(settings.batteryLevel.toFloat()) }
    val slider = @Composable {
        Slider(
            value = value,
            onValueChange = { value = it },
            valueRange = 0f..100f,
            enabled = enabled,
            onValueChangeFinished = {
                val next = value.roundToInt()
                if (next != settings.batteryLevel) onChange(settings.copy(batteryLevel = next))
            },
        )
    }
    if (listStyle) {
        ListItem(headlineContent = { Text("Level: ${value.roundToInt()}") }, supportingContent = { slider() })
    } else {
        Column(Modifier.fillMaxWidth().padding(vertical = 8.dp)) {
            Text("Level: ${value.roundToInt()}", style = MaterialTheme.typography.bodyLarge)
            slider()
        }
    }
}

// Original, a multiplier or Uncapped; 8x isn't offered on a 68k device.
@Composable
fun MachineSpeedRow(device: Device, settings: MachineSettings, listStyle: Boolean, onChange: (MachineSettings) -> Unit) {
    if (device.jornada) {
        ListItem(headlineContent = { Text("Speed") }, supportingContent = { Text(CpuSpeed.ORIGINAL.label) })
        return
    }
    val m68k = device.runs68k
    MachineChoiceRow("Speed", CpuSpeed.forCore(settings.speed, m68k), CpuSpeed.options(m68k), { it.label }, listStyle, { it.line }) {
        onChange(settings.copy(speed = it))
    }
}

// Microphone on or off. Turning it on asks for the permission first when it isn't granted.
@Composable
fun MicrophoneRow(model: RunningModel) {
    val context = androidx.compose.ui.platform.LocalContext.current
    val permission = androidx.activity.compose.rememberLauncherForActivityResult(
        androidx.activity.result.contract.ActivityResultContracts.RequestPermission(),
    ) { granted -> if (granted) model.changeMicrophone(true) else model.microphoneDenied() }
    val enable: (Boolean) -> Unit = { on ->
        if (!on) model.changeMicrophone(false)
        else if (androidx.core.content.ContextCompat.checkSelfPermission(context, android.Manifest.permission.RECORD_AUDIO) ==
            android.content.pm.PackageManager.PERMISSION_GRANTED) model.changeMicrophone(true)
        else permission.launch(android.Manifest.permission.RECORD_AUDIO)
    }
    val supported = model.device.microphone
    val checked = model.microphone == "on" || model.microphone == "pending"
    ListItem(
        headlineContent = { Text("Microphone", color = if (supported) Color.Unspecified else MaterialTheme.colorScheme.onSurface.copy(alpha = 0.38f)) },
        supportingContent = when {
            !supported -> (model.device.reasonFor(com.rm.frond.Device.MICROPHONE) ?: Device.HARDWARE_REASON).let { reason -> { Text(reason) } }
            model.microphone == "pending" -> ({ Text("Ready on return") })
            model.microphone.startsWith("off ") -> ({ Text(model.microphone.removePrefix("off ")) })
            else -> null
        },
        trailingContent = { Switch(checked = checked, enabled = supported, onCheckedChange = enable) },
        modifier = if (supported) Modifier.clickableRow { enable(!checked) } else Modifier,
    )
}

// The camera's picture: the test pattern, a picture file or the phone's camera, which asks for the permission
// first when it isn't granted. Shown on devices with a camera.
@Composable
fun CameraRow(model: RunningModel) {
    val context = androidx.compose.ui.platform.LocalContext.current
    var choosing by remember { mutableStateOf(false) }
    val picker = androidx.activity.compose.rememberLauncherForActivityResult(
        androidx.activity.result.contract.ActivityResultContracts.GetContent(),
    ) { uri -> if (uri != null) model.chooseCamera(CameraFrames.Choice.PICTURE, uri) }
    val choices = remember(context) {
        CameraFrames.choices.filter { choice ->
            when (choice) {
                CameraFrames.Choice.PHONE -> PhoneCamera.available(
                    context, CameraCharacteristics.LENS_FACING_BACK)
                CameraFrames.Choice.FRONT -> PhoneCamera.available(
                    context, CameraCharacteristics.LENS_FACING_FRONT)
                else -> true
            }
        }
    }
    val choose: (CameraFrames.Choice) -> Unit = { choice ->
        choosing = false
        when (choice) {
            CameraFrames.Choice.PATTERN -> model.chooseCamera(choice)
            CameraFrames.Choice.PICTURE -> picker.launch("image/*")
            CameraFrames.Choice.PHONE, CameraFrames.Choice.FRONT -> model.chooseCamera(choice)
        }
    }
    ListItem(
        headlineContent = { Text("Camera") },
        supportingContent = { Text(CameraFrames.rowText(model.camera, model.cameraState)) },
        modifier = Modifier.clickableRow { choosing = true },
    )
    if (choosing) androidx.compose.material3.AlertDialog(
        onDismissRequest = { choosing = false },
        title = { Text("Camera") },
        text = {
            Column {
                for (c in choices) ListItem(
                    headlineContent = { Text(CameraFrames.choiceLabel(c)) },
                    leadingContent = { androidx.compose.material3.RadioButton(selected = c == model.camera, onClick = null) },
                    modifier = Modifier.clickableRow { choose(c) },
                )
            }
        },
        confirmButton = {},
        dismissButton = { androidx.compose.material3.TextButton(onClick = { choosing = false }) { Text("Cancel") } },
    )
}

// The Zodiac's Music output: the game's own sound, a SoundFont (picked with the file picker and copied into the app
// by onPickSoundFont) or a MIDI device from MidiManager. Edit settings only; it applies at the next start.
@Composable
fun MachineMusicRows(settings: MachineSettings, onChange: (MachineSettings) -> Unit, onPickSoundFont: (android.net.Uri) -> Unit) {
    val context = androidx.compose.ui.platform.LocalContext.current
    Choice("Music output", settings.musicOutput, MusicOutput.entries, { it.label }) { onChange(settings.copy(musicOutput = it)) }
    when (settings.musicOutput) {
        MusicOutput.FM -> Unit
        MusicOutput.SOUNDFONT -> {
            val picker = androidx.activity.compose.rememberLauncherForActivityResult(
                androidx.activity.result.contract.ActivityResultContracts.OpenDocument(),
            ) { uri -> if (uri != null) onPickSoundFont(uri) }
            PickField("SoundFont", settings.soundFont.takeIf { it.isNotEmpty() }?.let { java.io.File(it).name } ?: "None picked") {
                picker.launch(arrayOf("*/*"))
            }
        }
        MusicOutput.MIDI -> {
            val devices = remember { ZodiacMidiChoice.devices(context) }
            val names = devices.map { it.second }.distinct().let { found ->
                if (settings.midiDevice.isNotEmpty() && settings.midiDevice !in found) found + settings.midiDevice else found
            }
            val label: (String) -> String = { n ->
                when {
                    n.isEmpty() -> if (devices.isEmpty()) "No MIDI devices" else "None picked"
                    devices.none { it.second == n } -> "$n (not connected)"
                    else -> n
                }
            }
            Choice("MIDI device", settings.midiDevice, names.ifEmpty { listOf("") }, label) { onChange(settings.copy(midiDevice = it)) }
        }
    }
}

// A read-only field that runs onClick when tapped, like Choice without the menu.
@Composable
private fun PickField(label: String, value: String, onClick: () -> Unit) {
    androidx.compose.foundation.layout.Box(Modifier.fillMaxWidth().padding(vertical = 4.dp)) {
        androidx.compose.material3.OutlinedTextField(
            value = value,
            onValueChange = {},
            readOnly = true,
            label = { Text(label) },
            modifier = Modifier.fillMaxWidth(),
        )
        androidx.compose.foundation.layout.Box(Modifier.matchParentSize().clickableRow(onClick = onClick))
    }
}

@Composable
internal fun PendingPalmConnections(device: Device) {
    device.reasonFor(Device.MOBITEX)?.let { UnavailableRow("Mobitex radio", it) }
    device.reasonFor(Device.INFRARED_REMOTE)?.let { UnavailableRow("Infrared remote", it) }
    device.reasonFor(Device.COMPACT_FLASH_MODEM)?.let { UnavailableRow("CompactFlash modem", it) }
}
