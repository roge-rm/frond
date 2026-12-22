package com.rm.frond

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class InfraredChoiceTest {
    private val paired = listOf("aa11" to "Desk", "bb22" to "Laptop")

    @Test fun settingRoundTripsAndDefaultsOff() {
        assertEquals("off", MachineSettings().infrared)
        val s = MachineSettings(infrared = "link:aa11")
        assertEquals("link:aa11", s.json().getString("infrared"))
        assertEquals(s, MachineSettings.from(s.json()))
        // Settings saved before the key, and values Android can't use, are off. A PTY loads as saved for the
        // P-series and goes off on any other device (MachineSettingsTest).
        assertEquals("off", MachineSettings.from(JSONObject()).infrared)
        for (v in listOf("tcp:5030", "link:", "link:local", ""))
            assertEquals(v, "off", MachineSettings.from(JSONObject().put("infrared", v)).infrared)
        assertEquals("off", MachineSettings.from(JSONObject().put("infrared", "pty")).forDevice(Device.TX).infrared)
    }

    @Test fun choicesListConnectionsAndKeepAGoneOne() {
        assertEquals(listOf("off" to "Off", "link:aa11" to "Desk", "link:bb22" to "Laptop"), InfraredChoice.choices("off", paired))
        assertEquals(listOf("off" to "Off", "link:aa11" to "Desk", "link:bb22" to "Laptop", "link:cc33" to "Unknown connection"),
            InfraredChoice.choices("link:cc33", paired))
        assertEquals(listOf("off" to "Off"), InfraredChoice.choices("off", emptyList()))
    }

    @Test fun danasOfferTheMobilePhone() {
        for (id in listOf("alphasmart-dana", "alphasmart-dana-wireless")) {
            val dana = requireNotNull(Device.byId(id))
            assertTrue(id, dana.infrared && dana.irPhoneUsable)
            // The Connections sheet and Edit settings both list Mobile phone right after Off.
            val choices = InfraredChoice.infraredChoices("off", emptyList(), dana.irPhone)
            assertEquals(id, InfraredChoice.PHONE to "Mobile phone", choices[1])
        }
    }

    @Test fun jornada820KeepsPcLinkWithMobilePhoneGreyed() {
        val device = requireNotNull(Device.byId("hp-jornada-820"))
        assertTrue(device.irPcLink)
        assertFalse(device.irPhoneUsable)
        val choices = InfraredChoice.infraredChoices("phone", emptyList(), device.irPhone, pcLink = device.irPcLink)
        assertEquals("phone" to "PC Link", choices[1])
        assertEquals(InfraredChoice.PHONE_UNAVAILABLE to "Mobile phone", choices[2])
        assertEquals(mapOf(InfraredChoice.PHONE_UNAVAILABLE to Device.HARDWARE_REASON), InfraredChoice.greyedPhone(device))
        assertEquals("phone", InfraredChoice.normaliseInfrared("phone"))
    }

    @Test fun aGoneConnectionActsAsOff() {
        assertEquals("aa11", InfraredChoice.active("link:aa11", paired))
        assertNull(InfraredChoice.active("link:cc33", paired))
        assertNull(InfraredChoice.active("off", paired))
        assertEquals("cc33", InfraredChoice.linkId("link:cc33"))
        assertNull(InfraredChoice.linkId("link:local"))
    }

    @Test fun statusLine() {
        assertEquals("Off", CoreLink.Status().text)
        assertEquals("Off. Restored keyboard owns the infrared UART.",
            CoreLink.Status("link:aa11", error = "Restored keyboard owns the infrared UART.").text)
        assertEquals("Infrared: Unknown connection", CoreLink.Status("link:cc33").text)
        assertEquals("Infrared: connecting", CoreLink.Status("link:aa11", active = true).text)
        val joined = CoreLink.Status("link:aa11", active = true, ir = LinkWire.IrStatus("joined", "Desk", machine = "Palm TX"))
        assertEquals("Infrared: Desk, joined to Palm TX", joined.text)
        // Beaming over a connection keeps the keyboard off the port.
        assertTrue(joined.active)
        assertFalse(CoreLink.Status().active)
    }
}
