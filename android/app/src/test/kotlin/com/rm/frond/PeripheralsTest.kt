package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class PeripheralsTest {
    @Test fun sharedPorts() {
        val palm = requireNotNull(Device.byId("palm-tx"))
        assertEquals("keyboard-attach", Peripherals.keyboard(palm, true, true, false))
        assertNull(Peripherals.keyboard(palm, true, true, true))
        assertEquals("keyboard-attach", Peripherals.keyboard(palm, true, false, true))
        assertNull(Peripherals.port(palm, Device.INFRARED, true))
        assertEquals("irda-mode", Peripherals.port(palm, Device.INFRARED, false))
        assertNull(Peripherals.port(palm, Device.SERIAL, true))
        assertNull(Peripherals.usbHost(palm))
    }

    @Test fun radioSlot() {
        val pad = Device.entries.first { it.netPad }
        assertNull(Peripherals.card(pad.id, "gsm", true, "", "", "connected", "off", false))
        assertEquals("netpad-gsm-card", Peripherals.card(pad.id, "gsm", true, "", "", "off", "off", false))
    }

    @Test fun casioSlot() {
        fun card(name: String, modem: String = "out", network: String = "off", camera: String = "out",
                 busy: Boolean = false, known: Boolean = true, insert: Boolean = true) =
            Peripherals.card("casio-be300", name, insert, modem, network, "", "", busy, camera, known)
        assertEquals("cf-card", card("storage"))
        assertNull(card("storage", modem = "in"))
        assertNull(card("storage", network = "ne2000"))
        assertNull(card("storage", camera = "in"))
        for (name in listOf("ethernet", "camera", "modem")) {
            assertNull(card(name, busy = true))
            assertNull(card(name, known = false))
        }
        assertEquals("cf-network", card("ethernet", "", "ne2000", "", known = false, insert = false))
        assertEquals("cf-camera", card("camera"))
        assertEquals("cf-modem", card("modem"))
    }

    @Test fun usbDock() {
        val dock = requireNotNull(Device.byId("hp-ipaq-210"))
        assertEquals("ipaq-usb-host", Peripherals.usbHost(dock))
        assertEquals(listOf("off", "mouse"), Peripherals.dockChoices(dock, "mouse"))
        assertNull(Peripherals.usbHost(dock, "printer", null))
        assertNull(Peripherals.usbHost(dock, "printer", "mouse"))
        assertEquals("ipaq-usb-host", Peripherals.usbHost(dock, "off", "mouse"))
        val zaurus = requireNotNull(Device.byId("sharp-zaurus-sl-c1000"))
        assertNull(Peripherals.usbHost(zaurus, "drive", "off", true))
        assertEquals("zaurus-usb-host", Peripherals.usbHost(zaurus, "drive", "off"))
    }
}
