package com.rm.frond

import org.junit.Assert.*
import org.junit.Test

class ConnectionRouteTest {
    private val palm = requireNotNull(Device.byId("palm-tx"))

    @Test fun savedChoices() {
        for (choice in listOf("off", "link:test", "listen-local:5023", "modem", "ppp", "localtalk", "plp-printer"))
            assertEquals("serial-mode", ConnectionRoute.mode(palm, Device.SERIAL, choice))
        for (choice in listOf("off", "link:test", "listen-network:5030", "phone", "pty", "unix:/fixture"))
            assertEquals("irda-mode", ConnectionRoute.mode(palm, Device.INFRARED, choice))
        for (choice in listOf("radio", "link:test", "phone", "off"))
            assertEquals("bluetooth-mode", ConnectionRoute.mode(palm, Device.BLUETOOTH, choice))
        assertEquals("usb-mode", ConnectionRoute.mode(palm, Device.USB, "sync"))
        assertNull(ConnectionRoute.mode(palm, Device.INFRARED, "modem"))
        assertNull(ConnectionRoute.mode(palm, Device.SERIAL, "link:test", true))
    }

    @Test fun arguments() {
        for (mode in listOf("modem", "ppp", "sync", "keyboard", "plp-printer", "printer"))
            assertEquals(mode, ConnectionRoute.service(Device.SERIAL, mode))
        for (mode in listOf("phone", "sync", "printer", "pty", "unix:/fixture"))
            assertEquals(mode, ConnectionRoute.service(Device.INFRARED, mode))
        for (mode in listOf("off", "link:test", "listen-local:5023", "listen-network:5030", "unix:relative"))
            assertNull(ConnectionRoute.service(Device.INFRARED, mode))
    }

    @Test fun statusOmitsAddresses() {
        val status = CoreLink.Status("unix:/fixture", native = "unix:/fixture /fixture connected")
        assertFalse(status.text.contains("/fixture"))
        assertTrue(status.text.contains("connected"))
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
