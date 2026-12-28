package com.rm.frond

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DeviceEmulatorSettingsTest {
    @Test fun onePickerEntry() {
        val entries = Device.shown.filter { it.deviceEmulator }
        assertEquals(listOf("Microsoft Device Emulator"), entries.map { it.label })
        val device = entries.single()
        assertEquals(Engine.FAST, device.defaultEngine)
        assertEquals(SyncProtocol.ACTIVE_SYNC, SyncProtocol.forDevice(device))
        assertTrue(SyncProtocol.startsFromBar(device))
    }

    @Test fun serialPortsAndRamAtLaunch() {
        val settings = DeviceEmulatorSettings(image = "wm6pro-qvga", ram = 128, network = "ne2000",
            com1 = "tcp:7000", com2 = "pty", com3 = "pty", infrared = "tcp:7002",
            cellular = "local", sync = "serial", audioRoute = 4)
        fun args(cold: Boolean, cellularAvailable: Boolean) = settings.arguments(cold, cellularAvailable)
            .chunked(2).associate { it[0] to it[1] }
        val cold = args(true, true)
        assertEquals("128", cold["--ram-size"])
        assertEquals("local", cold["--mde-cellular"])
        assertEquals("off", cold["--mde-sync"])
        assertEquals("off", cold["--mde-com1"])
        assertEquals("off", cold["--mde-com2"])
        assertEquals("off", cold["--mde-com3"])
        assertEquals("4", cold["--mde-audio-route"])
        val restored = args(false, false)
        assertFalse(restored.containsKey("--ram-size"))
        assertEquals("off", restored["--mde-cellular"])
        assertEquals("serial", restored["--mde-sync"])
        assertTrue(settings.radioEnabled(true))
        assertFalse(settings.radioEnabled(false))
    }

    @Test fun otherImageScreenAndKeys() {
        val settings = DeviceEmulatorSettings(image = "other-0123456789abcdef", screen = "480x640", edition = "smartphone")
        val cold = settings.arguments(true, false)
        assertTrue("--any-firmware" in cold)
        assertEquals("480x640", cold[cold.indexOf("--mde-screen") + 1])
        assertEquals("smartphone", cold[cold.indexOf("--mde-edition") + 1])
        // The session keeps them after the first start.
        val restored = settings.arguments(false, false)
        assertTrue("--any-firmware" in restored)
        assertFalse("--mde-screen" in restored || "--mde-edition" in restored)
        val defaults = DeviceEmulatorSettings(image = "other-0123456789abcdef", screen = "999x1").arguments(true, false)
        assertEquals("240x320", defaults[defaults.indexOf("--mde-screen") + 1])
        assertEquals("pocketpc", defaults[defaults.indexOf("--mde-edition") + 1])
        assertEquals(settings, DeviceEmulatorSettings.from(settings.json()))
        val known = DeviceEmulatorSettings(image = "wm6pro-qvga", screen = "480x640").arguments(true, false)
        assertFalse("--any-firmware" in known || "--mde-screen" in known)
    }

    @Test fun otherImageLookupAfterRestart() {
        val id = "other-0123456789abcdef"
        val folder = java.io.File("/images")
        val custom = DeviceEmulator.Image(id, "Windows CE 6.0 (other image 01234567)", false, ramMib = 64, custom = true)
        val cache = mutableMapOf<String, DeviceEmulator.Image>()
        var reads = 0
        val read = { file: java.io.File -> reads++; assertEquals(java.io.File(folder, "$id.bin"), file); custom }
        // A fresh process reads the installed file once, then keeps it.
        assertEquals(null, DeviceEmulator.lookupOther(id, null, cache, { null }, read))
        assertEquals(custom, DeviceEmulator.lookupOther(id, folder, cache, { null }, read))
        assertEquals(custom, DeviceEmulator.lookupOther(id, null, cache, { null }, read))
        assertEquals(1, reads)
        // A file that isn't that image doesn't count.
        assertEquals(null, DeviceEmulator.lookupOther(id, folder, mutableMapOf(), { null }, { custom.copy(id = "other-fedcba9876543210") }))
    }

    @Test fun otherImageWithAProfileNowRunsAsIt() {
        val id = "other-0123456789abcdef"
        val wm6 = DeviceEmulator.Image("wm6pro-qvga", "WM 6", cellular = true, storage = true, ramMib = 128)
        // By hash, with no file read.
        val known = DeviceEmulator.lookupOther(id, null, mutableMapOf(), { wm6 }, { error("read") })!!
        assertEquals(id, known.id)
        assertEquals("WM 6", known.label)
        assertFalse(known.custom)
        // From the file, as installed() finds it.
        assertEquals(wm6.copy(id = id), DeviceEmulator.otherImage(id, wm6))
        val cold = DeviceEmulatorSettings(image = id, screen = "480x640").arguments(true, false, custom = known.custom)
        assertFalse("--any-firmware" in cold || "--mde-screen" in cold || "--mde-edition" in cold)
    }

    @Test fun storageOnlyOnNewWm6Machines() {
        val wm6 = DeviceEmulator.Image("wm6pro-qvga", "WM 6", cellular = true, storage = true, ramMib = 128)
        val ppc = DeviceEmulator.Image("ppc2003se", "PPC", cellular = false, storage = false, ramMib = 64)
        val settings = DeviceEmulatorSettings(image = wm6.id, storage = 64)
        assertEquals(listOf(0, 64), settings.storageChoices(wm6))
        assertEquals(listOf(0, 64, 128), settings.copy(ram = 256).storageChoices(wm6))
        assertEquals(listOf(0), settings.copy(ram = 64).storageChoices(wm6))
        assertEquals(emptyList<Int>(), settings.storageChoices(ppc))
        // WM5 keeps 128 MiB of RAM free of a larger Storage.
        val wm5 = DeviceEmulator.Image("wm5-vga", "WM5", cellular = false, storage = true, ramMib = 128, storageReserveMib = 128)
        assertEquals(listOf(0), settings.storageChoices(wm5))
        assertEquals(listOf(0, 64, 128), settings.copy(ram = 256).storageChoices(wm5))
        assertEquals(64, settings.copy(ram = 256, storage = 128).copy(ram = 0).fitStorage(wm6).storage)
        assertEquals(0, settings.copy(ram = 64).fitStorage(wm6).storage)
        assertEquals(0, settings.fitStorage(ppc).storage)
        assertEquals(64, settings.copy(network = "ne2000").fitStorage(null).storage)
        assertEquals(128, settings.copy(ram = 256, storage = 128).fitStorage(wm6).storage)

        fun args(s: DeviceEmulatorSettings, cold: Boolean) = s.arguments(cold, false).chunked(2).associate { it[0] to it[1] }
        assertEquals("64", args(settings, true)["--mde-storage"])
        assertFalse(args(settings, false).containsKey("--mde-storage"))
        assertFalse(args(settings.copy(storage = 0), true).containsKey("--mde-storage"))

        val saved = DeviceEmulatorSettings.from(settings.copy(ram = 256, storage = 128).json())
        assertEquals(128, saved.storage)
        assertEquals(0, DeviceEmulatorSettings.from(settings.json().put("storage", 96)).storage)
        assertEquals(0, DeviceEmulatorSettings.from(org.json.JSONObject()).storage)
    }

    @Test fun serialChoicesRoundTrip() {
        assertEquals(MdePorts.Serial.Off, MdePorts.parseSerial("off"))
        assertEquals(MdePorts.Serial.Off, MdePorts.parseSerial(""))
        assertEquals(MdePorts.Serial.Wait(7000), MdePorts.parseSerial("tcp:7000"))
        assertEquals("tcp:65535", MdePorts.formatSerial(MdePorts.parseSerial("tcp:65535")))
        assertEquals("off", MdePorts.formatSerial(MdePorts.Serial.Off))
        assertEquals(MdePorts.Serial.Off, MdePorts.parseSerial("tcp:0"))
        assertEquals(MdePorts.Serial.Off, MdePorts.parseSerial("tcp:65536"))
    }

    @Test fun ptyAndUnixReadAsOff() {
        assertEquals(MdePorts.Serial.Off, MdePorts.parseSerial("pty"))
        assertEquals(MdePorts.Serial.Off, MdePorts.parseSerial("unix:/tmp/x"))
        assertEquals(MdePorts.Radio.Off, MdePorts.parseRadio("pty"))
    }

    @Test fun unshowablePortsPassAsOff() {
        val saved = DeviceEmulatorSettings(com1 = "unix:/tmp/x", com2 = "tcp:0", com3 = "tcp:7003",
            infrared = "pty", cellular = "tcp:abc")
        val args = saved.arguments(true, true).chunked(2).associate { it[0] to it[1] }
        assertEquals("off", args["--mde-com1"])
        assertEquals("off", args["--mde-com2"])
        assertEquals("tcp:7003", args["--mde-com3"])  // A pty on infrared is off, so COM3 stays as shown.
        assertEquals("off", args["--mde-infrared"])
        assertEquals("off", args["--mde-cellular"])
        assertFalse(saved.radioEnabled(true))
    }

    @Test fun loadNormalisesPorts() {
        val json = org.json.JSONObject().put("com1", "pty").put("com2", "tcp:abc").put("com3", "tcp:7003")
            .put("infrared", "unix:/x").put("cellular", "7010:7010")
        val loaded = DeviceEmulatorSettings.from(json)
        assertEquals("off", loaded.com1)
        assertEquals("off", loaded.com2)
        assertEquals("tcp:7003", loaded.com3)
        assertEquals("off", loaded.infrared)
        assertEquals("off", loaded.cellular)
        assertEquals("7010:7011", DeviceEmulatorSettings.from(json.put("cellular", " 7010:7011 ")).cellular)
        assertEquals(loaded, DeviceEmulatorSettings.from(loaded.json()))
    }

    @Test fun com1ActiveSyncFollowsTheSyncRow() {
        assertEquals(MdePorts.Serial.ActiveSync, MdePorts.parseCom1("tcp:7000", "serial"))
        assertEquals(MdePorts.Serial.Wait(7000), MdePorts.parseCom1("tcp:7000", "dma"))
        assertEquals("off" to "serial", MdePorts.withCom1(MdePorts.Serial.ActiveSync, "off"))
        assertEquals("tcp:7000" to "off", MdePorts.withCom1(MdePorts.Serial.Wait(7000), "serial"))
        assertEquals("off" to "dma", MdePorts.withCom1(MdePorts.Serial.Off, "dma"))
    }

    @Test fun linkedPortsDifferAndAreInRange() {
        assertEquals(MdePorts.Radio.Local, MdePorts.parseRadio("local"))
        assertEquals(MdePorts.Radio.Linked(7010, 7011), MdePorts.parseRadio("7010:7011"))
        assertEquals("7010:7011", MdePorts.formatRadio(MdePorts.Radio.Linked(7010, 7011)))
        assertEquals(MdePorts.Radio.Off, MdePorts.parseRadio("7010:7010"))
        assertEquals(MdePorts.Radio.Off, MdePorts.parseRadio("0:7010"))
        assertEquals(MdePorts.Radio.Off, MdePorts.parseRadio("7010:65536"))
        assertTrue(MdePorts.linkedValid(1, 65535))
        assertFalse(MdePorts.linkedValid(5, 5))
        assertFalse(MdePorts.linkedValid(null, 5))
    }

    @Test fun treeShareAndLabelRoundTrip() {
        val tree = "content://com.android.externalstorage.documents/tree/primary%3AWinMobile"
        val settings = DeviceEmulatorSettings(image = "wm6pro-qvga", folder = tree, folderLabel = "WinMobile")
        val back = DeviceEmulatorSettings.from(org.json.JSONObject(settings.json().toString()))
        assertEquals(tree, back.folder)
        assertEquals("WinMobile", back.folderLabel)
        assertTrue(back.treeShare)
        assertEquals(settings, back)
    }

    @Test fun oldPathIsKeptAndPassedOnlyWhenUsable() {
        val old = DeviceEmulatorSettings.from(org.json.JSONObject().put("folder", "/storage/emulated/0/WinMobile"))
        assertEquals("", old.folderLabel)
        assertFalse(old.treeShare)
        assertFalse(old.arguments(true, false, shareAvailable = false).contains("--mde-folder"))
        val args = old.arguments(true, false, shareAvailable = true)
        assertEquals("/storage/emulated/0/WinMobile", args[args.indexOf("--mde-folder") + 1])
    }

    @Test fun pathsOnSharedStorageNeedAPickedFolder() {
        val own = listOf(File("/storage/emulated/0/Android/data/com.rm.frond/files"), File("/data/user/0/com.rm.frond/files"))
        for (path in listOf("/storage/emulated/0/WinMobile", "/storage/emulated/0", "/storage/ABCD-1234/games", "/sdcard/WinMobile",
            "/mnt/sdcard/WinMobile", " /storage/emulated/0/Download/ ", "/storage/emulated/0/Android/data/com.rm.frond/files2",
            "/storage/emulated/0/Android/data/com.rm.frond/files/../../../../WinMobile"))
            assertFalse(path, ShareGrants.pathUsable(path, own))
        for (path in listOf("", " ", "/storage/emulated/0/Android/data/com.rm.frond/files/Device Emulator",
            "/storage/emulated/0/Android/data/com.rm.frond/files/Device Emulator/games/", "/data/user/0/com.rm.frond/files/Device Emulator"))
            assertTrue(path, ShareGrants.pathUsable(path, own))
    }

    @Test fun unavailableShareLeavesOutTheFolder() {
        val settings = DeviceEmulatorSettings(folder = "content://x/tree/a", folderLabel = "a")
        assertTrue(settings.arguments(true, false, shareAvailable = true).contains("--mde-folder"))
        assertFalse(settings.arguments(true, false, shareAvailable = false).contains("--mde-folder"))
        assertFalse(settings.arguments(false, false, shareAvailable = false).contains("--mde-folder"))
    }

    @Test fun grantsAreKeptOnlyWithReadAndWrite() {
        val held = listOf(ShareGrants.Grant("content://x/tree/a", true, true), ShareGrants.Grant("content://x/tree/b", true, false))
        assertTrue(ShareGrants.granted(held, "content://x/tree/a"))
        assertFalse(ShareGrants.granted(held, "content://x/tree/b"))
        assertFalse(ShareGrants.granted(held, "content://x/tree/c"))
    }

    @Test fun grantIsReleasedOnlyWhenNoMachineUsesIt() {
        val held = listOf("content://x/tree/a", "content://x/tree/b", "content://x/tree/c").map { ShareGrants.Grant(it, true, true) }
        // Two machines share a; b was replaced everywhere; c stays with one machine.
        assertEquals(listOf("content://x/tree/b"),
            ShareGrants.releasable(held, listOf("content://x/tree/a", "content://x/tree/a", "content://x/tree/c")))
        assertEquals(emptyList<String>(), ShareGrants.releasable(held, held.map { it.uri }))
        assertEquals(held.map { it.uri }, ShareGrants.releasable(held, emptyList()))
    }

    @Test fun buttonBar() {
        val phone = DeviceEmulatorSettings(image = "wm6pro-qvga")
        assertEquals("phone", phone.bar)
        assertFalse("--mde-bar" in phone.arguments(true, false))
        for (bar in listOf("numbered", "numbered-below")) {
            val settings = phone.copy(bar = bar)
            val args = settings.arguments(false, false).chunked(2).filter { it.size == 2 }.associate { it[0] to it[1] }
            assertEquals(bar, args["--mde-bar"])
            assertEquals(settings, DeviceEmulatorSettings.from(settings.json()))
        }
        assertEquals("phone", DeviceEmulatorSettings.from(org.json.JSONObject().put("bar", "square")).bar)
        assertEquals("phone", DeviceEmulatorSettings.from(org.json.JSONObject()).bar)
        assertEquals(listOf("Phone", "Four buttons", "Four buttons, soft keys below"),
            DeviceEmulatorSettings.BARS.map(DeviceEmulatorSettings::barLabel))
        // Pocket PC images take the choice, Smartphones don't; a custom image goes by its Keys.
        val pocketPc = DeviceEmulator.Image("wm6pro-qvga", "WM 6", true)
        assertTrue(phone.barChoice(pocketPc))
        assertFalse(phone.barChoice(pocketPc.copy(pocketPc = false)))
        assertTrue(phone.barChoice(null))
        val custom = pocketPc.copy(id = "other-0123456789abcdef", custom = true, pocketPc = true)
        assertTrue(phone.copy(edition = "pocketpc").barChoice(custom))
        assertFalse(phone.copy(edition = "smartphone").barChoice(custom))
    }
}
