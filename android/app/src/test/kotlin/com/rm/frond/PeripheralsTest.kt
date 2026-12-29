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
