package com.rm.frond

import org.junit.Assert.*
import org.junit.Test

class ConnectionRouteTest {
    private val palm = requireNotNull(Device.byId("palm-tx"))

    @Test fun offeredChoices() {
        val paired = listOf("test" to "Test")
        val serial = InfraredChoice.serialChoices("link:old", paired, modem = true, sync = true,
            ppp = true, keyboard = true, listenPort = 5023, plpPrinter = true, printer = true, localTalk = true)
        val infrared = InfraredChoice.infraredChoices("unix:/fixture", paired, phone = true,
            sync = true, listenPort = 5030, hostPorts = true)
        val pcLink = InfraredChoice.infraredChoices("listen-network:5030", paired, phone = false,
            pcLink = true, listenPort = 5030)
        for ((choice, _) in serial) {
            assertEquals(choice, InfraredChoice.normaliseSerial(choice))
            assertEquals("serial-mode", ConnectionRoute.mode(palm, Device.SERIAL, choice))
        }
        for ((choice, _) in infrared + pcLink) {
            if (choice == InfraredChoice.PHONE_UNAVAILABLE) {
                assertNull(ConnectionRoute.mode(palm, Device.INFRARED, choice))
                continue
            }
            assertEquals(choice, InfraredChoice.normaliseInfrared(choice))
            assertEquals("irda-mode", ConnectionRoute.mode(palm, Device.INFRARED, choice))
        }
        for ((choice, _) in BluetoothChoice.choices("link:old", paired)) {
            assertEquals(choice, BluetoothChoice.normalise(choice))
            assertEquals("bluetooth-mode", ConnectionRoute.mode(palm, Device.BLUETOOTH, choice))
        }
        val zaurus = requireNotNull(Device.byId("sharp-zaurus-sl-c1000"))
        for ((choice, _) in RunningSheets.ZaurusUsbMode.choices()) {
            assertEquals(choice, RunningSheets.ZaurusUsbMode.fromState(choice)?.arg)
            assertEquals("usb-mode", ConnectionRoute.mode(zaurus, Device.USB, choice))
        }
        for (mode in listOf("on", "off", "sync"))
            assertEquals("usb-mode", ConnectionRoute.mode(palm, Device.USB, mode))
        assertNull(ConnectionRoute.mode(palm, Device.INFRARED, "modem"))
        assertNull(ConnectionRoute.mode(palm, Device.SERIAL, "link:test", true))
    }

    @Test fun savedRelayModes() {
        for (choice in listOf("listen:5034", "listen-local:5034", "listen-network:5034", "connect:localhost:5034")) {
            val mode = requireNotNull(BeamMode.decode(choice))
            assertEquals("usb-mode", ConnectionRoute.mode(palm, Device.USB, choice))
            assertEquals("usb-mode", ConnectionRoute.mode(palm, Device.USB, mode.encode()))
        }
        for (choice in listOf("listen:5023", "connect:localhost:5023", "tcp:5023", "link:local")) {
            assertEquals("off", InfraredChoice.normaliseSerial(choice))
            assertEquals("off", InfraredChoice.normaliseInfrared(choice))
        }
    }

    @Test fun arguments() {
        for (mode in listOf("modem", "ppp", "sync", "keyboard", "plp-printer", "printer"))
            assertEquals(mode, ConnectionRoute.service(Device.SERIAL, mode))
        for (mode in listOf("phone", "sync", "printer", "pty", "unix:/fixture"))
            assertEquals(mode, ConnectionRoute.service(Device.INFRARED, mode))
        for (mode in listOf("off", "link:test", "listen-local:5023", "listen-network:5030", "unix:relative"))
            assertNull(ConnectionRoute.service(Device.INFRARED, mode))
    }

    @Test fun directStatus() {
        val reply = "pty /dev/pts/7 connected"
        assertEquals("Infrared: $reply", CoreLink.Status("pty", native = reply).text)
        val unix = "unix:/fixture /fixture waiting"
        assertEquals("Infrared: $unix", CoreLink.Status("unix:/fixture", native = unix).text)
    }

    @Test fun lateCallback() {
        val first = ConnectionRoute.claim("ir")
        assertTrue(first != 0L)
        assertEquals(0L, ConnectionRoute.claim("ir"))
        ConnectionRoute.release("ir", first)
        val next = ConnectionRoute.claim("ir")
        try {
            ConnectionRoute.release("ir", first)
            assertFalse(ConnectionRoute.current("ir", first))
            assertTrue(ConnectionRoute.current("ir", next))
        } finally {
            ConnectionRoute.release("ir", next)
        }
    }
}
