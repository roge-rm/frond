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
}
