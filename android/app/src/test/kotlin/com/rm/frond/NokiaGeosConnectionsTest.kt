package com.rm.frond

import org.junit.Assert.*
import com.rm.frond.MachineControl.Action
import org.junit.Test

class NokiaGeosConnectionsTest {
    @Test fun normalQueueForFreshAndSavedMachines() {
        val saved = MachineSettings.from(MachineSettings(fastAudio = true).json())
        assertTrue(saved.fastAudio)
        for (id in listOf("nokia-9000", "nokia-9000i", "nokia-9110", "nokia-9110i")) {
            val device = requireNotNull(Device.byId(id))
            assertTrue(id, device.hostAudio.speaker)
            assertEquals(id, id.startsWith("nokia-9110"), device.hostAudio.microphone)
            assertTrue(id, MachineRows.of(device).audioPreview)
            assertFalse(id, device.lowLatencyAudio)
            for (settings in listOf(MachineSettings(), saved)) {
                assertEquals(id, listOf("--audio-period", "1024"),
                    settings.audioArguments(device.lowLatencyAudio, 1024) { error("Unexpected firmware check") })
            }
        }
    }

    @Test fun communicatorLaunchProfile() {
        val phones = Device.entries.filter { it.nokiaGeos }
        assertEquals(setOf("nokia-9000", "nokia-9000i", "nokia-9110", "nokia-9110i"), phones.map { it.id }.toSet())
        for (device in phones) {
            assertTrue(device.coreDefaultsFast)
            assertEquals("geos-lid", device.lidCommand)
            assertEquals(listOf(NetworkMode.DISABLED, NetworkMode.INTERNET), device.networkModes)
            assertEquals(device.nokiaGeosMmc, device.microphone)
        }
        assertTrue(CommunicatorFirmwareNative.mmcImageFits(16384L))
        assertFalse(CommunicatorFirmwareNative.mmcImageFits(1L))
    }

    @Test fun routeByDeviceId() {
        for (id in listOf("nokia-9000", "nokia-9000i", "nokia-9110", "nokia-9110i")) {
            val device = requireNotNull(Device.byId(id))
            val flip = id.startsWith("sonyericsson-")
            val hardReset = false
            assertEquals(hardReset, device.hardResetWorks)
            assertEquals(hardReset, MachineControl.request(device, Action.HardReset)?.destructive == true)
            assertEquals("reset", MachineControl.request(device, Action.Reset)?.name)
            for (open in listOf(false, true)) {
                val action = if (flip) Action.Flip else Action.Lid
                val name = if (flip) "rita-flip" else "geos-lid"
                assertEquals(MachineControl.Command(name, if (open) "open" else "closed", false),
                    MachineControl.request(device, action, open))
                assertNull(MachineControl.request(device, if (flip) Action.Lid else Action.Flip, open))
            }
            assertEquals(if (flip) null else "irprinter", Printing.command(device, Printing.Source.Infrared))
            assertNull(Printing.command(device, Printing.Source.Infrared, infraredOn = false))
            assertNull(Printing.command(device, Printing.Source.Serial))
            assertEquals("irda-mode", ConnectionRoute.mode(device, Device.INFRARED, "link:local"))
            assertNull(ConnectionRoute.mode(device, Device.INFRARED, "link:local", true))
            assertNull(ConnectionRoute.mode(device, Device.SERIAL, "host:/private/tty"))
            assertEquals("serial-mode", ConnectionRoute.mode(device, Device.SERIAL, "tcp:5023"))
            assertNull(ConnectionRoute.mode(device, Device.USB, "on"))
            assertNull(ConnectionRoute.mode(device, Device.BLUETOOTH, "link:local"))
        }
    }
}
