package com.rm.frond

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class SettingsFileTest {
    private val changed = MachineSettings(
        size = ScreenSize.WHOLE, smoothing = true, sound = false, engine = Engine.FAST, speed = CpuSpeed.X2,
        contrast = 70, contrastSet = true, barShown = false, barMode = BarMode.OWN_SPACE,
        batteryMode = BatteryMode.LEVEL, batteryLevel = 40, batteryCharging = false, showKeyboard = false,
        jogControls = JogControls.HIDDEN, serial = InfraredChoice.PPP,
    )

    @Test
    fun geosPhonePeer() {
        val on = MachineSettings(nokiaTestPhone = true)
        for (id in listOf("nokia-9000", "nokia-9000i", "nokia-9110", "nokia-9110i")) {
            val device = Device.byId(id)!!
            for (enabled in listOf(false, true)) {
                val entry = SettingsFile.machineEntry("Phone", id, on.copy(nokiaTestPhone = enabled), null)
                assertEquals(enabled, entry.getJSONObject("settings").get("nokiaTestPhone"))
                val target = on.copy(nokiaTestPhone = !enabled)
                assertEquals(enabled, SettingsFile.applyMachine(target, entry, device).nokiaTestPhone)
            }
            assertTrue(SettingsFile.applyMachine(on, JSONObject(), device).nokiaTestPhone)
            val bad = JSONObject().put("settings", JSONObject().put("nokiaTestPhone", "false"))
            assertTrue(SettingsFile.applyMachine(on, bad, device).nokiaTestPhone)
        }
        assertTrue("Phone peer: off to on" in SettingsFile.machineChanges(MachineSettings(), on))
        assertFalse(SettingsFile.machineEntry("Palm", Device.TX.id, on, null).getJSONObject("settings").has("nokiaTestPhone"))
        val phone = SettingsFile.machineEntry("Phone", "nokia-9110", on, null)
        assertFalse(SettingsFile.applyMachine(MachineSettings(), phone, Device.TX).nokiaTestPhone)
    }

    @Test
    fun autosaveSettings() {
        assertEquals(Autosave.OFF, Settings().autosave)
        for (mode in Autosave.entries) {
            val file = SettingsFile.appObject(Settings(autosave = mode))
            assertEquals(mode, SettingsFile.applyApp(Settings(), file).autosave)
        }
        val current = Settings(autosave = Autosave.FIVE)
        for (bad in listOf(null, -1, 5.5, "1", 60))
            assertEquals(current, SettingsFile.applyApp(current, JSONObject().put("autosaveMinutes", bad)))
    }

    @Test
    fun machineRoundTrip() {
        val map = ControllerMap.defaults(Device.TX).assign(PalmButton.APP2, android.view.KeyEvent.KEYCODE_BUTTON_B).encode()
        val text = SettingsFile.fileText(null, listOf(SettingsFile.machineEntry("Tungsten", Device.TX.id, changed, map)))
        val parsed = SettingsFile.parse(text)
        assertNull(parsed.error)
        val entry = parsed.machines.single()
        assertNull(SettingsFile.refuse(entry, Device.TX))
        val got = SettingsFile.applyMachine(MachineSettings.defaults(Device.TX), entry, Device.TX)
        assertEquals(SettingsFile.sharedMachine(changed).toString(), SettingsFile.sharedMachine(got).toString())
        assertEquals(ScreenSize.WHOLE, got.size)
        assertEquals(BarMode.OWN_SPACE, got.barMode)
        assertEquals(InfraredChoice.PPP, got.serial)
        assertEquals(map, SettingsFile.controllerMapOf(entry, Device.TX))
        assertTrue(SettingsFile.machineChanges(got, got).isEmpty())
        assertTrue(SettingsFile.machineChanges(MachineSettings.defaults(Device.TX), got).isNotEmpty())
    }

    @Test
    fun anotherDeviceIsRefused() {
        val entry = SettingsFile.machineEntry("Tungsten", Device.TX.id, changed, null)
        val why = SettingsFile.refuse(entry, Device.E2)
        assertNotNull(why)
        assertTrue(why!!, why.contains(Device.TX.label))
    }

    @Test
    fun hostSpecificChoicesAreNotExported() {
        val m = changed.copy(infrared = "link:abc", serial = "tcp:2000", soundFont = "/x/a.sf2", musicOutput = MusicOutput.SOUNDFONT,
            deviceEmulatorSettings = DeviceEmulatorSettings(image = "wm6", folder = "/home/me", ram = 128))
        val text = SettingsFile.fileText(null, listOf(SettingsFile.machineEntry("A", Device.TX.id, m, null)))
        for (leak in listOf("link:abc", "tcp:2000", "a.sf2", "/home/me", "wm6")) assertFalse(leak, text.contains(leak))
        val mde = changed.copy(deviceEmulatorSettings = DeviceEmulatorSettings(ram = 128, com1 = "unix:/run/x", com2 = "pty", com3 = "tcp:2000",
            infrared = "linked:2001:peer", cellular = "link:abc"))
        val shared = SettingsFile.sharedMachine(mde).getJSONObject("deviceEmulator")
        for (key in listOf("com1", "com2", "com3", "infrared", "cellular")) assertEquals(key, "off", shared.getString(key))
        assertEquals(128, shared.getInt("ram"))
    }

    @Test
    fun badFilesAreRefused() {
        assertNotNull(SettingsFile.parse("not json").error)
        assertNotNull(SettingsFile.parse("{\"hello\":1}").error)
        assertNotNull(SettingsFile.parse("{\"frondSettings\":99,\"app\":{\"resume\":true}}").error)
        assertNotNull(SettingsFile.parse("{\"frondSettings\":1}").error)
    }

    @Test
    fun clipboardConsentStaysLocal() {
        val tx = Settings(txClipboard = true)
        val classic = Settings(palmClipboard = true)
        val hp = Settings(h4350Clipboard = true)
        val dell = Settings(aximX51vClipboard = true)
        val hp210 = Settings(ipaq210Clipboard = true)
        for (device in Device.entries) {
            assertNull(Settings().clipboardArgument(device))
            assertEquals(device.id, if (device.id == "palm-tx") "--clipboard" else null, tx.clipboardArgument(device))
            assertEquals(device.id, if (device.runs68k) "--clipboard" else null, classic.clipboardArgument(device))
            assertEquals(device.id, if (device.id == "hp-ipaq-h4350") "--ce-clipboard" else null, hp.clipboardArgument(device))
            assertEquals(device.id, if (device.id == "dell-axim-x51v") "--ce-clipboard" else null, dell.clipboardArgument(device))
            assertEquals(device.id, if (device.id == "hp-ipaq-210") "--ce-clipboard" else null, hp210.clipboardArgument(device))
        }
        assertFalse(SettingsFile.applyApp(Settings(), JSONObject().put("h4350Clipboard", true)).h4350Clipboard)
        assertFalse(SettingsFile.applyApp(Settings(), JSONObject().put("aximX51vClipboard", true)).aximX51vClipboard)
        assertFalse(SettingsFile.applyApp(Settings(), JSONObject().put("ipaq210Clipboard", true)).ipaq210Clipboard)
        assertTrue(SettingsFile.applyApp(hp, JSONObject().put("h4350Clipboard", false)).h4350Clipboard)
        assertTrue(SettingsFile.applyApp(dell, JSONObject().put("aximX51vClipboard", false)).aximX51vClipboard)
        assertTrue(SettingsFile.applyApp(hp210, JSONObject().put("ipaq210Clipboard", false)).ipaq210Clipboard)
        assertFalse(SettingsFile.appObject(hp).has("h4350Clipboard"))
        assertFalse(SettingsFile.appObject(dell).has("aximX51vClipboard"))
        assertFalse(SettingsFile.appObject(hp210).has("ipaq210Clipboard"))
        assertFalse(SettingsFile.applyApp(Settings(), JSONObject().put("txClipboard", true)).txClipboard)
        assertTrue(SettingsFile.applyApp(tx, JSONObject().put("txClipboard", false)).txClipboard)
        assertFalse(SettingsFile.appObject(tx).has("txClipboard"))
        assertFalse(SettingsFile.applyApp(Settings(), JSONObject().put("palmClipboard", true)).palmClipboard)
        assertFalse(SettingsFile.appObject(Settings(palmClipboard = true)).has("palmClipboard"))
    }

    @Test
    fun appSettingsRoundTripAndUnknownKeys() {
        val before = Settings(resume = true, debuggerPort = 2159)
        val file = JSONObject("{\"resume\":false,\"allowUnsupportedRoms\":true,\"debugger\":true,\"debuggerPort\":2200,\"somethingNew\":5," +
            "\"android\":{\"immersive\":false}}")
        val after = SettingsFile.applyApp(before, file)
        assertFalse(after.resume)
        assertTrue(after.allowUnsupportedRoms)
        assertTrue(after.debugger)
        assertEquals(2200, after.debuggerPort)
        assertFalse(after.immersive)
        assertEquals(SettingsFile.appObject(after).toString(), SettingsFile.appObject(SettingsFile.applyApp(before, SettingsFile.appObject(after))).toString())
        assertTrue(SettingsFile.appChanges(after, SettingsFile.appObject(after)).isEmpty())
        assertEquals(2159, SettingsFile.applyApp(before, JSONObject("{\"debuggerPort\":99999}")).debuggerPort)
    }

    // The same file the desktop test reads.
    @Test
    fun sampleFromTheDesktopReadsHere() {
        val text = javaClass.getResource("/com/rm/frond/settings-export-sample.json")!!.readText()
        val parsed = SettingsFile.parse(text)
        assertNull(parsed.error)
        val entry = parsed.machines.single()
        assertEquals("Tungsten", entry.getString("name"))
        assertNull(SettingsFile.refuse(entry, Device.TX))
        val got = SettingsFile.applyMachine(MachineSettings.defaults(Device.TX), entry, Device.TX)
        assertTrue(got.smoothing)
        assertFalse(got.sound)
        assertEquals(Engine.FAST, got.engine)
        assertEquals(CpuSpeed.X2, got.speed)
        assertEquals(70, got.contrast)
        assertFalse(got.barShown)
        assertEquals(BatteryMode.LEVEL, got.batteryMode)
        assertEquals(40, got.batteryLevel)
        assertFalse(got.batteryCharging)
        assertEquals(ScreenSize.WHOLE, got.size)
        assertEquals(BarMode.OWN_SPACE, got.barMode)
        // The desktop part's map text is not Android's.
        assertNull(SettingsFile.controllerMapOf(entry, Device.TX))
        val app = SettingsFile.applyApp(Settings(resume = true), parsed.app)
        assertFalse(app.resume)
        assertEquals(2200, app.debuggerPort)
        assertFalse(app.immersive)
    }

    private fun canon(value: Any?): String = when (value) {
        is JSONObject -> value.keys().asSequence().sorted().joinToString(",", "{", "}") { "\"$it\":" + canon(value.get(it)) }
        else -> value.toString()
    }

    private fun resource(name: String) = javaClass.getResource("/com/rm/frond/$name")!!.readText()

    // The file this writes is committed for the desktop test to read; the desktop's file is read here. Either writer
    // changing its output fails the other side's test until the fixture is made again (FROND_WRITE_FIXTURES=<folder>).
    @Test
    fun writerMatchesFixtureAndReadsTheDesktops() {
        val entry = SettingsFile.machineEntry("Tungsten", Device.TX.id, changed, null)
        val written = SettingsFile.fileText(SettingsFile.appObject(Settings(resume = false, allowUnsupportedRoms = true, debugger = true, debuggerPort = 2200)), listOf(entry))
        System.getenv("FROND_WRITE_FIXTURES")?.let { java.io.File(it, "settings-from-android.json").writeText(written) }
        assertEquals(canon(JSONObject(resource("settings-from-android.json"))), canon(JSONObject(written)))
        val parsed = SettingsFile.parse(resource("settings-from-desktop.json"))
        assertNull(parsed.error)
        val got = SettingsFile.applyMachine(MachineSettings.defaults(Device.TX), parsed.machines.single(), Device.TX)
        assertEquals(canon(SettingsFile.sharedMachine(changed)), canon(SettingsFile.sharedMachine(got)))
        val app = SettingsFile.applyApp(Settings(resume = true), parsed.app)
        assertFalse(app.resume)
        assertEquals(2200, app.debuggerPort)
    }
}
