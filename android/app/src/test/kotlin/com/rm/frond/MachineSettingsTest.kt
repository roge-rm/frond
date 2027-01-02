package com.rm.frond

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

class MachineSettingsTest {
    @Test fun wifiSecurityFollowsTheRadio() {
        val wpa = setOf("palm-tx", "palm-lifedrive", "hp-ipaq-210", "hp-ipaq-rx5915", "hp-ipaq-rx1950",
            "hp-ipaq-h4350", "dell-axim-x51v", "nokia-770", "nokia-n800", "nokia-n810", "nokia-n900",
            "nokia-9300i", "nokia-9500", "nokia-e90", "sony-clie-th55", "sony-clie-vz90", "sony-clie-tj37")
        val legacy = setOf("palm-tungsten-c", "palm-zire-72", "palm-e2", "palm-e2-franken", "sony-clie-ux50",
            "sony-clie-nx73v", "sony-clie-nx80v", "psion-netbook", "psion-netpad", "alphasmart-dana",
            "alphasmart-dana-wireless", "sharp-zaurus-sl-c3000", "sharp-zaurus-sl-c1000", "sharp-zaurus-sl-c3100",
            "sharp-zaurus-sl-c3200", "sharp-zaurus-sl-b500", "sharp-zaurus-sl-c700", "sharp-zaurus-sl-c750",
            "sharp-zaurus-sl-c760", "sharp-zaurus-sl-c860", "sharp-zaurus-sl-6000l")
        val radios = wpa + legacy
        assertEquals(radios, Device.entries.filter { it.wifiSecurityModes.isNotEmpty() }.map { it.id }.toSet())
        for (device in Device.entries) {
            val expected = when (device.id) {
                in wpa -> WifiSecurity.entries
                in legacy -> listOf(WifiSecurity.OPEN, WifiSecurity.WEP)
                else -> emptyList()
            }
            assertEquals(device.id, expected, device.radioSecurityModes)
            val ids = RunningMenu.rows(device, RunningMenu.State()).map { it.id }
            assertEquals(device.id, device.id in radios && device.networkModes.isEmpty(), RunningMenu.Id.WIFI_SECURITY in ids)
            if (device.id !in radios) continue
            assertEquals(device.id, listOf("open", "wpa2", "wpa", "mixed", "wep"), device.wifiSecurityModes.map { it.id })
            for (mode in device.wifiSecurityModes) {
                val stock = mode == WifiSecurity.OPEN || device.id == "hp-ipaq-210" && mode.id in setOf("wpa", "wpa2")
                assertEquals(device.id, if (stock) mode.label else "Developer ${mode.label}", mode.labelFor(device))
            }
        }
    }

    @Test fun wifiSecuritySettingsAndLaunch() {
        assertFalse(MachineSettings().json().has("wifiSecurity"))
        assertEquals(WifiSecurity.OPEN, MachineSettings.from(MachineSettings().json().put("wifiSecurity", "unknown")).wifiSecurity)
        for (mode in WifiSecurity.entries) {
            val saved = MachineSettings.from(MachineSettings(wifiSecurity = mode).json())
            assertEquals(mode, saved.wifiSecurity)
            for (device in Device.entries) {
                val expected = if (device.wifiSecurityModes.isEmpty()) WifiSecurity.OPEN else mode
                assertEquals(device.id, expected, saved.forDevice(device).wifiSecurity)
                val args = if (expected == WifiSecurity.OPEN) emptyList() else listOf("--wifi-security", mode.id)
                assertEquals(device.id, args, mode.arguments(device))
                val entry = SettingsFile.machineEntry("Test", device.id, saved.copy(network = NetworkMode.WIRELESS), null)
                assertFalse(entry.toString().contains("FrondWifi"))
                val imported = SettingsFile.applyMachine(MachineSettings(), entry, device)
                assertEquals(device.id, expected, imported.wifiSecurity)
                if (device == Device.TX) assertEquals(NetworkMode.WIRELESS, imported.network)
            }
        }
    }

    @get:Rule val tmp = TemporaryFolder()

    private val legacy = MachineSettings(ScreenSize.WHOLE, smoothing = true, sound = false, fastAudio = true)

    private fun metadata(id: String, settings: MachineSettings? = null): File {
        val file = File(tmp.root, "$id.json")
        val json = JSONObject().put("name", id).put("device", Device.TX.id).put("created", 1L).put("used", 0L)
        settings?.let { json.put("settings", it.json()) }
        SessionMetadata.write(file, json)
        return file
    }

    private fun settings(file: File) = MachineSettings.from(SessionMetadata.read(file) { legacy }.optJSONObject("settings"))

    @Test fun pSeriesSettingsKeepSupportedBeaming() {
        val phone = checkNotNull(Device.byId("sonyericsson-p900"))
        val beaming = MachineSettings(infrared = "listen-local:5030", bluetooth = "link:peer")
        assertEquals("listen-local:5030", beaming.forDevice(phone).infrared)
        assertEquals("link:peer", beaming.forDevice(phone).bluetooth)
        for (mode in listOf(InfraredChoice.PTY, "unix:/data/local/tmp/frond-peer")) {
            assertEquals(mode, InfraredChoice.normaliseInfrared(mode))
            assertEquals(mode, beaming.copy(infrared = mode).forDevice(phone).infrared)
        }
        val legacy = beaming.copy(infrared = InfraredChoice.PRINTER, bluetooth = BluetoothChoice.PHONE).forDevice(phone)
        assertEquals(InfraredChoice.OFF, legacy.infrared)
        assertEquals(BluetoothChoice.OFF, legacy.bluetooth)
    }

    @Test fun pSeriesDirectInfraredSettingsLoadOffOnPalm() {
        val phone = checkNotNull(Device.byId("sonyericsson-p900"))
        for (mode in listOf(InfraredChoice.PTY, "unix:/data/local/tmp/frond-peer")) {
            val saved = MachineSettings(infrared = mode)
            assertEquals(InfraredChoice.OFF, saved.forDevice(phone, Device.TX).infrared)
            assertEquals(InfraredChoice.OFF, saved.forDevice(Device.TX).infrared)
        }
    }

    // A saved port or microphone the device doesn't have loads off; what it has stays.
    @Test fun absentPeripheralsLoadOff() {
        val saved = MachineSettings(infrared = "tcp:5030", serial = "pty", bluetooth = "socket:/x", microphone = true)
        val pilot = saved.forDevice(Device.byId("pilot-1000")!!)
        assertEquals(InfraredChoice.OFF, pilot.infrared)
        assertEquals(BluetoothChoice.OFF, pilot.bluetooth)
        assertFalse(pilot.microphone)
        assertEquals("pty", pilot.serial)
        assertEquals(InfraredChoice.OFF, saved.forDevice(Device.byId("alphasmart-dana")!!).serial)
        assertEquals(InfraredChoice.OFF, MachineSettings(serial = InfraredChoice.KEYBOARD).forDevice(Device.byId("palm-v")!!).serial)
        assertEquals(InfraredChoice.KEYBOARD, MachineSettings(serial = InfraredChoice.KEYBOARD).forDevice(Device.byId("palm-iiix")!!).serial)
        val tx = saved.forDevice(Device.TX)
        assertEquals("socket:/x", tx.bluetooth)
        assertFalse(tx.microphone)
    }

    @Test fun jornadaAlwaysUsesOriginalSpeed() {
        for (model in listOf("hp-jornada-720", "hp-jornada-728", "hp-jornada-820")) {
            val device = checkNotNull(Device.byId(model))
            for (speed in listOf(CpuSpeed.X2, CpuSpeed.UNCAPPED)) {
                val saved = MachineSettings.from(MachineSettings(speed = speed).json())
                assertEquals(CpuSpeed.ORIGINAL, saved.forDevice(device).speed)
            }
        }
        assertEquals(CpuSpeed.X2, MachineSettings(speed = CpuSpeed.X2).forDevice(Device.TX).speed)
    }

    // The network mode saves and loads, and only a mode the device offers is kept.
    @Test fun networkModeRoundTripsAndFollowsTheDevice() {
        val tx = Device.TX
        assertTrue(NetworkMode.INTERNET in tx.networkModes)
        val saved = MachineSettings(network = NetworkMode.INTERNET)
        assertEquals(NetworkMode.INTERNET, MachineSettings.from(saved.json()).network)
        assertFalse(MachineSettings().json().has("network"))
        assertEquals(NetworkMode.INTERNET, saved.forDevice(tx).network)
        val zire = Device.byId("palm-zire-72")!!
        assertEquals(listOf(NetworkMode.DISABLED, NetworkMode.WIRELESS), zire.networkModes)
        assertEquals(NetworkMode.DISABLED, saved.forDevice(zire).network)
        assertEquals(NetworkMode.WIRELESS, MachineSettings(network = NetworkMode.WIRELESS).forDevice(zire).network)
        val treo = Device.byId("treo-300")!!
        assertTrue(treo.networkModes.isEmpty())
        assertEquals(NetworkMode.DISABLED, saved.forDevice(treo).network)
        assertEquals(NetworkMode.DISABLED, MachineSettings.from(JSONObject().put("network", "nonsense")).network)
    }

    @Test fun series5RamDefaultsAndRoundTrips() {
        assertEquals(8, MachineSettings.from(JSONObject()).series5RamMib)
        val chosen = MachineSettings(series5RamMib = 4)
        assertEquals(4, MachineSettings.from(chosen.json()).series5RamMib)
        assertEquals(8, MachineSettings.from(JSONObject().put("series5RamMib", 16)).series5RamMib)
    }

    @Test fun independentControlVisibilityDefaultsAndRoundTrips() {
        // New machines put the jog controls left of the keyboard; settings from before the
        // choice keep them left of the screen.
        assertEquals(JogControls.KEYBOARD, MachineSettings().jogControls)
        val old = MachineSettings.from(
            legacy.json().apply { remove("showKeyboard"); remove("showJogControls"); remove("jogControls") },
            MachineSettings(showKeyboard = false, jogControls = JogControls.HIDDEN),
        )
        assertTrue(old.showKeyboard)
        assertEquals(JogControls.SCREEN, old.jogControls)
        for (shown in listOf(false, true)) {
            val switch = legacy.json().apply { remove("jogControls"); put("showJogControls", shown) }
            assertEquals(if (shown) JogControls.SCREEN else JogControls.HIDDEN, MachineSettings.from(switch).jogControls)
            switch.put("jogControls", "sideways")
            assertEquals(if (shown) JogControls.SCREEN else JogControls.HIDDEN, MachineSettings.from(switch).jogControls)
        }
        assertEquals(listOf("Hidden", "Left of screen", "Left of keyboard"), JogControls.entries.map { it.label })
        assertEquals(listOf("Hidden", "Left of screen", "Left of keyboard"), JogControls.entries.map { it.label(false) })
        // Without a keyboard the same saved choice puts them beside the silkscreen and buttons.
        assertEquals(listOf("Hidden", "Left of screen", "Beside the buttons"), JogControls.entries.map { it.label(true) })
        val first = metadata("visibility-first", legacy.copy(microphone = true))
        val second = metadata("visibility-second", legacy)
        for (keyboard in listOf(false, true)) for (jog in JogControls.entries) {
            val chosen = legacy.copy(microphone = true, showKeyboard = keyboard, jogControls = jog)
            SessionMetadata.update(first) { it.put("settings", chosen.json()) }
            val loaded = settings(first)
            assertEquals(chosen, loaded)
            assertEquals(legacy, settings(second))
            // Older Frond versions still read the switch.
            assertEquals(jog != JogControls.HIDDEN, chosen.json().getBoolean("showJogControls"))
            val arguments = loaded.arguments(tg50Controls = true)
            assertEquals(!keyboard, "--hide-keyboard" in arguments)
            assertEquals(jog.arg, arguments[arguments.indexOf("--jog-controls") + 1])
            assertFalse("--hide-jog-controls" in arguments)
            assertFalse("--hide-keyboard" in loaded.arguments())
            assertFalse("--jog-controls" in loaded.arguments())
            // A CLIE without a keyboard: the jog choice only.
            val clie = loaded.arguments(jogControls = true)
            assertFalse("--hide-keyboard" in clie)
            assertEquals(jog.arg, clie[clie.indexOf("--jog-controls") + 1])
        }
    }

    @Test fun e3SessionMetadataPreservesTheDeviceAndSettings() {
        val e3 = Device.byId("palm-e2-franken")!!
        val chosen = MachineSettings(sound = true, fastAudio = true)
        val file = metadata("e3", chosen)
        SessionMetadata.update(file) { it.put("device", e3.id) }
        val loaded = SessionMetadata.read(file) { error("settings already saved") }
        assertEquals(e3, Device.byId(loaded.getString("device")))
        assertEquals(chosen, MachineSettings.from(loaded.getJSONObject("settings")))
        assertFalse("--no-sound" in chosen.arguments(soundSupported = e3.sound))
        val arguments = chosen.audioArguments(e3.lowLatencyAudio, 1024) {
            Firmware.fastAudioQualified(e3, null, File(tmp.root, "missing-nor"))
        }
        assertEquals(listOf("--low-latency-queue", "--audio-period", "1024"), arguments)
        assertFalse("--fast-audio" in arguments)
        assertEquals(ControllerMap.defaults(Device.E2), ControllerMap.defaults(e3))
    }

    @Test fun headphonesDefaultOutAndFollowTheMachine() {
        val old = metadata("without-headphones", legacy)
        val plugged = metadata("with-headphones", legacy.copy(headphonesIn = true))
        assertFalse(settings(old).headphonesIn)
        assertTrue(settings(plugged).headphonesIn)
        assertFalse("--headphones-in" in settings(old).arguments(headphonesSupported = true))
        assertTrue("--headphones-in" in settings(plugged).arguments(headphonesSupported = true))
        assertFalse("--headphones-in" in settings(plugged).arguments())
    }

    @Test fun unsupportedSoundMutesWithoutChangingTheSavedChoice() {
        val chosen = MachineSettings(sound = true)
        assertTrue("--no-sound" in chosen.arguments(soundSupported = false))
        assertFalse("--no-sound" in chosen.arguments(soundSupported = true))
        assertTrue(chosen.sound)
        assertTrue(MachineSettings.from(chosen.json()).sound)
        assertTrue("--no-sound" in chosen.copy(sound = false).arguments(soundSupported = true))
    }

    @Test fun oldMachineKeepsAllLegacyChoicesAfterReload() {
        val file = metadata("old")
        assertEquals(legacy, settings(file))
        val restarted = SessionMetadata.read(file) { error("migration should already be saved") }
        assertEquals(legacy, MachineSettings.from(restarted.getJSONObject("settings")))
        assertEquals("old", restarted.getString("name"))
    }

    @Test fun newMachineUsesDefaultsAndRoundTripsEveryPreference() {
        val file = metadata("new", MachineSettings())
        assertEquals(MachineSettings(), settings(file))
        SessionMetadata.update(file) { it.put("settings", legacy.json()) }
        assertEquals(legacy, settings(file))
    }

    @Test fun twoMachinesOfTheSameModelRemainIndependent() {
        val first = metadata("first")
        val second = metadata("second")
        assertEquals(legacy, settings(first))
        assertEquals(legacy, settings(second))
        val changed = MachineSettings(ScreenSize.FILL, sound = true)
        SessionMetadata.update(first) { it.put("settings", changed.json()) }
        assertEquals(changed, settings(first))
        assertEquals(legacy, settings(second))
    }

    @Test fun renameAndLaunchTimeKeepTheLatestLiveSound() {
        val file = metadata("machine", legacy)
        val stale = settings(file)
        SessionMetadata.update(file) { json ->
            val current = MachineSettings.from(json.getJSONObject("settings"))
            json.put("settings", current.copy(sound = true).json())
        }
        SessionMetadata.update(file) { it.put("name", "Renamed") }
        SessionMetadata.update(file) { it.put("used", 42L) }
        assertFalse(stale.sound)
        assertEquals(legacy.copy(sound = true), settings(file))
        val current = JSONObject(file.readText())
        assertEquals("Renamed", current.getString("name"))
        assertEquals(42L, current.getLong("used"))
        assertFalse(File(file.path + ".tmp").exists())
    }

    @Test fun unknownSizeUsesFallbackWithoutDroppingOtherPreferences() {
        val parsed = MachineSettings.from(JSONObject().put("size", "future").put("sound", false))
        assertEquals(ScreenSize.FIT, parsed.size)
        assertFalse(parsed.sound)
        assertFalse(parsed.fastAudio)
    }

    @Test fun deletedMachineCannotBeRecreatedByStaleUpdate() {
        val file = metadata("machine", legacy)
        assertTrue(file.delete())
        assertThrows(Exception::class.java) { SessionMetadata.update(file) { it.put("used", 2L) } }
        assertFalse(file.exists())
    }

    @Test fun concurrentMetadataChangesDoNotLoseUpdates() {
        val file = metadata("machine", legacy)
        val start = CountDownLatch(1)
        val pool = Executors.newFixedThreadPool(2)
        try {
            val jobs = (0..1).map {
                pool.submit {
                    start.await()
                    repeat(10) { SessionMetadata.update(file) { json -> json.put("used", json.getLong("used") + 1) } }
                }
            }
            start.countDown()
            jobs.forEach { it.get(10, TimeUnit.SECONDS) }
            assertEquals(20L, JSONObject(file.readText()).getLong("used"))
            assertEquals(legacy, settings(file))
        } finally {
            pool.shutdownNow()
        }
    }

    @Test fun engineDefaultsToExactAndRoundTrips() {
        assertEquals(Engine.EXACT, MachineSettings().engine)
        assertEquals(Engine.EXACT, settings(metadata("engine-old", legacy)).engine)
        assertFalse("--engine" in MachineSettings().arguments())
        val file = metadata("engine", legacy.copy(engine = Engine.FAST))
        val loaded = settings(file)
        assertEquals(Engine.FAST, loaded.engine)
        assertEquals("fast", loaded.json().getString("engine"))
        val arguments = loaded.arguments()
        assertEquals("fast", arguments[arguments.indexOf("--engine") + 1])
        assertEquals(listOf("Exact", "Fast"), Engine.entries.map { it.label })
    }

    @Test fun newZaurusUsesFastAndRespectsAnExplicitExactSelection() {
        val models = Device.entries.filter { it.zaurus }
        assertTrue(models.any { it.zaurusTosa })
        for (device in models) {
            val defaults = MachineSettings.defaults(device)
            assertEquals(device.id, Engine.FAST, defaults.engine)
            val args = defaults.arguments(headphonesSupported = true)
            assertEquals(device.id, "fast", args[args.indexOf("--engine") + 1])
            assertEquals(device.id, defaults.engine, MachineSettings.from(JSONObject(), defaults).engine)
            assertEquals(device.id, Engine.EXACT, MachineSettings.from(JSONObject().put("engine", "exact"), defaults).engine)
        }
    }

    @Test fun fixedSizesGoToTheCoreAsFixedScales() {
        assertEquals("fixed:1.5", ScreenSize.X1_5.arg())
        assertEquals("fixed:3", ScreenSize.X1_5.arg(lowRes = true))
        assertEquals("fixed:2", ScreenSize.X2.arg())
        assertEquals("fixed:4.5", ScreenSize.X1_5.arg(density = 3))
        assertEquals("fixed:12", ScreenSize.X2.arg(lowRes = true, density = 3))
        assertEquals(3, wholeDensity(2.6f)); assertEquals(1, wholeDensity(0.75f)); assertEquals(2, wholeDensity(2.25f))
        assertEquals("fit=fixed:3 smooth=off buttons=on", MachineSettings(ScreenSize.X3).displayArgument())
        assertEquals("fit=fixed:2 smooth=off buttons=on", MachineSettings(ScreenSize.X1).displayArgument(lowRes = true))
        assertEquals(listOf("--window-fit", "fixed:1.5"), MachineSettings(ScreenSize.X1_5).arguments().take(2))
        assertEquals("fit", ScreenSize.FIT.arg())
        assertEquals("whole", ScreenSize.WHOLE.arg())
        assertEquals("fill", ScreenSize.FILL.arg())
        assertEquals(listOf("Fit", "Whole steps", "1×", "1.5×", "2×", "3×", "Fill"), ScreenSize.entries.map { it.label })
        assertEquals(ScreenSize.X1_5, MachineSettings.from(JSONObject().put("size", "X1_5"), MachineSettings()).size)
    }

    @Test fun displayArgumentMatchesLaunchArguments() {
        assertEquals("fit=fit smooth=off buttons=on", MachineSettings().displayArgument())
        assertEquals("fit=whole smooth=on buttons=on", MachineSettings(ScreenSize.WHOLE, smoothing = true).displayArgument())
        assertEquals("fit=fill smooth=off keyboard=off jog=hidden buttons=on",
            MachineSettings(ScreenSize.FILL, showKeyboard = false, jogControls = JogControls.HIDDEN)
                .displayArgument(tg50Controls = true))
        assertEquals("fit=fit smooth=off keyboard=on jog=keyboard buttons=on", MachineSettings().displayArgument(tg50Controls = true))
        assertEquals("fit=fit smooth=off jog=screen buttons=on",
            MachineSettings(jogControls = JogControls.SCREEN).displayArgument(jogControls = true))
    }

    @Test fun screenOnlyPersistsAndUsesTheBareDisplay() {
        val fiveMx = Device.byId("psion-5mx")!!
        val old = MachineSettings(showKeyboard = false)
        val screen = mergeSettingsChange(old, old, old.copy(screenOnly = true), fiveMx)
        val restored = settings(metadata("screen", screen))
        assertEquals(screen, restored)
        assertFalse(settings(metadata("old", old)).screenOnly)
        assertEquals(listOf("--window-fit", "fit", "--hide-keyboard", "--hide-buttons"),
            restored.arguments(tg50Controls = fiveMx.keyboardChoice, jogControls = fiveMx.jogControls))
        assertEquals("fit=fit smooth=off keyboard=off buttons=off",
            restored.displayArgument(tg50Controls = fiveMx.keyboardChoice, jogControls = fiveMx.jogControls))
        assertEquals("fit=fit smooth=off keyboard=off buttons=on",
            restored.copy(screenOnly = false).displayArgument(tg50Controls = fiveMx.keyboardChoice,
                jogControls = fiveMx.jogControls))
        assertTrue(restored.copy(screenOnly = false).displayArgument(touchHidden = true).endsWith("buttons=off"))
        assertTrue("--hide-buttons" in restored.arguments())
        assertTrue(restored.forDevice(fiveMx, Device.TX).screenOnly)
    }

    @Test fun launchArgumentsFollowThisMachineAfterReload() {
        val file = metadata("machine", legacy)
        assertEquals(listOf("--window-fit", "whole", "--smooth-lcd", "--no-sound"), settings(file).arguments())
        val other = metadata("other", MachineSettings(ScreenSize.FILL))
        assertEquals(listOf("--window-fit", "fill"), settings(other).arguments())
        val global = Settings(orientation = Orientation.LANDSCAPE, debugger = true, debuggerPort = 5555)
        val launch = settings(file).applyTo(global)
        assertEquals(Orientation.LANDSCAPE, launch.orientation)
        assertTrue(launch.debugger)
        assertEquals(5555, launch.debuggerPort)
        assertEquals(ScreenSize.WHOLE, launch.size)
        assertFalse(launch.sound)
    }

    @Test fun audioArgumentsAlwaysPassThePeriod() {
        var reads = 0
        val qualified = { reads++; true }
        val unqualified = { reads++; false }
        // Low latency off, or a device without it: the period only, and the NOR isn't read.
        assertEquals(listOf("--audio-period", "1024"), MachineSettings().audioArguments(true, 1024, qualified))
        assertEquals(listOf("--audio-period", "2048"), MachineSettings(fastAudio = true).audioArguments(false, 2048, qualified))
        assertEquals(0, reads)
        // Low latency on: the preview or the queue limits, sized by the same period.
        assertEquals(listOf("--fast-audio", "--audio-period", "1024"),
            MachineSettings(fastAudio = true).audioArguments(true, 1024, qualified))
        assertEquals(listOf("--low-latency-queue", "--audio-period", "1024"),
            MachineSettings(fastAudio = true).audioArguments(true, 1024, unqualified))
        assertEquals(2, reads)
    }

    @Test fun wifiModuleUsesTheFallbackWhenUnset() {
        assertFalse(MachineSettings.from(JSONObject(), MachineSettings(wifiModule = false)).wifiModule)
        assertTrue(MachineSettings.from(JSONObject().put("wifiModule", true), MachineSettings(wifiModule = false)).wifiModule)
        assertTrue(MachineSettings.from(JSONObject()).wifiModule)
    }

    @Test fun clampedSizeNote() {
        assertEquals("Shown at 1.33× to fit", ScreenSize.X2.clampedNote(1.333f))
        assertEquals("Shown at 2× to fit", ScreenSize.X3.clampedNote(12f, lowRes = true, density = 3))
        assertNull(ScreenSize.X2.clampedNote(0f))
        assertNull(ScreenSize.X2.clampedNote(1.999f))
        assertNull(ScreenSize.FIT.clampedNote(1.2f))
    }
}
