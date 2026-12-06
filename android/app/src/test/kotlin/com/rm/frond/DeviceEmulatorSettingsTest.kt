package com.rm.frond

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
        assertEquals("pty", cold["--mde-com2"])
        assertEquals("off", cold["--mde-com3"])
        assertEquals("4", cold["--mde-audio-route"])
        val restored = args(false, false)
        assertFalse(restored.containsKey("--ram-size"))
        assertEquals("off", restored["--mde-cellular"])
        assertEquals("serial", restored["--mde-sync"])
        assertTrue(settings.radioEnabled(true))
        assertFalse(settings.radioEnabled(false))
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

    @Test fun oldPathIsKeptAndPassed() {
        val old = DeviceEmulatorSettings.from(org.json.JSONObject().put("folder", "/storage/emulated/0/WinMobile"))
        assertEquals("", old.folderLabel)
        assertFalse(old.treeShare)
        val args = old.arguments(true, false, shareAvailable = false)
        assertEquals("/storage/emulated/0/WinMobile", args[args.indexOf("--mde-folder") + 1])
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
}
