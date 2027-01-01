package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class PalmButtonsTest {
    @Test fun physicalHomeUsesTheDescriptorWithoutASilkscreenTap() {
        val key = (1 shl 30) or 63
        val physical = Device.E2.copy(homeKey = key, homeX = -1, homeY = -1, silkscreenHeight = 0)
        assertEquals(key, PalmButtons.sdlKey(PalmButton.HOME, physical))
        assertNull(PalmButtons.tapPoint(physical, PalmButton.HOME, PalmButtons.PORTRAIT))
        assertEquals(0, PalmButtons.sdlKey(PalmButton.HOME, Device.E2))
        assertEquals(PalmButtons.sdlKey(PalmButton.APP1), PalmButtons.sdlKey(PalmButton.APP1, physical))
    }

    @Test fun tungstenCHomeAndMenuAreKeys() {
        val c = checkNotNull(Device.byId("palm-tungsten-c"))
        assertEquals((1 shl 30) or 63, PalmButtons.sdlKey(PalmButton.HOME, c))
        assertEquals((1 shl 30) or 101, PalmButtons.sdlKey(PalmButton.MENU, c))
        for (button in listOf(PalmButton.HOME, PalmButton.MENU)) assertNull(PalmButtons.tapPoint(c, button, PalmButtons.PORTRAIT))
    }

    // Every button a machine lists is one a controller can be mapped to, and presses a key or taps the screen.
    // The Zodiac's go through ZodiacPad. The antenna and Hold are switches, not controller buttons.
    @Test fun everyListedButtonDoesSomething() {
        for (id in listOf("palm-treo-600", "palm-treo680", "palm-treo700p", "palm-treo755p", "palm-centro"))
            org.junit.Assert.assertTrue(id, Device.shown.any { it.id == id })
        for (device in Device.shown.filterNot { it.zodiac }) {
            assertEquals(device.id, emptyList<String>(), device.buttons.filter { PalmButton.byId(it) == null && it !in setOf("", "antenna", "hold") })
            for (button in PalmButton.listed(device))
                org.junit.Assert.assertTrue("${device.id} ${button.id}", PalmButtons.sdlKey(button, device) != 0 ||
                    PalmButtons.tapPoint(device, button, PalmButtons.PORTRAIT)?.let { it.first >= 0 && it.second >= 0 } == true)
        }
    }

    // Android's Back sends SDLK_HOME and Centre SDLK_SELECT.
    @Test fun rx5915AndNokiaBackAndCentre() {
        for (id in listOf("hp-ipaq-rx5915", "nokia-770", "nokia-n800", "nokia-n810")) {
            val device = checkNotNull(Device.byId(id))
            org.junit.Assert.assertTrue(id, PalmButton.listed(device).containsAll(listOf(PalmButton.BACK, PalmButton.CENTRE, PalmButton.HOME)))
            assertEquals((1 shl 30) or 74, PalmButtons.sdlKey(PalmButton.BACK, device))
            assertEquals((1 shl 30) or 119, PalmButtons.sdlKey(PalmButton.CENTRE, device))
        }
    }

    @Test fun treo650HomeAndMenuAreKeys() {
        val treo = checkNotNull(Device.byId("palm-treo650"))
        assertEquals((1 shl 30) or 63, PalmButtons.sdlKey(PalmButton.HOME, treo))
        assertEquals((1 shl 30) or 101, PalmButtons.sdlKey(PalmButton.MENU, treo))
    }

    @Test fun controllerDefaultsOnlyOfferTheDeviceButtons() {
        val device = Device.TX.copy(buttonsText = "up|down|home|power")
        val map = ControllerMap.defaults(device)
        org.junit.Assert.assertTrue(map.keys.values.all { it.id in device.buttons })
        assertEquals(PalmButton.HOME, map.keys[android.view.KeyEvent.KEYCODE_BUTTON_START])
    }

    @Test fun txMenuFollowsTheStatusBar() {
        assertEquals(54 to 466, PalmButtons.tapPoint(Device.TX, PalmButton.MENU, PalmButtons.PORTRAIT))
        assertEquals(266 to 14, PalmButtons.tapPoint(Device.TX, PalmButton.MENU, PalmButtons.REVERSE_LANDSCAPE))
        assertNull(PalmButtons.tapPoint(Device.TX, PalmButton.MENU, "landscape"))
        assertNull(PalmButtons.tapPoint(Device.TX, PalmButton.HOME, PalmButtons.PORTRAIT))
    }

    @Test fun tungstenT5MenuFollowsTheStatusBar() {
        val t5 = checkNotNull(Device.byId("palm-tungsten-t5"))
        assertEquals(88 to 466, PalmButtons.tapPoint(t5, PalmButton.MENU, PalmButtons.PORTRAIT))
        assertEquals(232 to 14, PalmButtons.tapPoint(t5, PalmButton.MENU, PalmButtons.REVERSE_LANDSCAPE))
        assertNull(PalmButtons.tapPoint(t5, PalmButton.MENU, "landscape"))
    }

    @Test fun lifeDriveMenuTurnsWithItsRotateButton() {
        val lifeDrive = checkNotNull(Device.byId("palm-lifedrive"))
        assertEquals(89 to 466, PalmButtons.tapPoint(lifeDrive, PalmButton.MENU, PalmButtons.PORTRAIT))
        assertEquals(231 to 14, PalmButtons.tapPoint(lifeDrive, PalmButton.MENU, PalmButtons.REVERSE_LANDSCAPE))
        assertEquals(0x4000003F, PalmButtons.sdlKey(PalmButton.ROTATE, lifeDrive))
        assertEquals(listOf(lifeDrive), Device.entries.filter { PalmButton.ROTATE in PalmButton.listed(it) })
    }

    @Test fun e3UsesItsGuestStatusBarWithoutAnExtraSilkscreen() {
        val e3 = Device.byId("palm-e2-franken")!!
        assertEquals(0, e3.silkscreenHeight)
        val oldPowerMapping = "97:power,96:centre"
        assertEquals(mapOf(96 to PalmButton.CENTRE), ControllerMap.decode(oldPowerMapping, e3).keys)
        org.junit.Assert.assertFalse(e3.rotatingStatusBar)
        for (orientation in listOf(PalmButtons.PORTRAIT, PalmButtons.REVERSE_LANDSCAPE)) {
            assertEquals(20 to 466, PalmButtons.tapPoint(e3, PalmButton.HOME, orientation))
            assertEquals(88 to 466, PalmButtons.tapPoint(e3, PalmButton.MENU, orientation))
        }
        assertEquals(0, PalmButtons.sdlKey(PalmButton.HOME, e3))
        assertEquals(PalmButtons.sdlKey(PalmButton.APP1, Device.E2), PalmButtons.sdlKey(PalmButton.APP1, e3))
    }

    @Test fun e2SilkscreenDoesNotMove() {
        assertEquals(27 to 405, PalmButtons.tapPoint(Device.E2, PalmButton.MENU, PalmButtons.REVERSE_LANDSCAPE))
        assertEquals(27 to 351, PalmButtons.tapPoint(Device.E2, PalmButton.HOME, PalmButtons.PORTRAIT))
    }

    // The middle of the ROM's Home and Menu areas, inside the 120 rows the digitizer reaches.
    @Test fun zireSilkscreenHomeAndMenu() {
        assertEquals(23 to 352, PalmButtons.tapPoint(Device.ZIRE72, PalmButton.HOME, PalmButtons.PORTRAIT))
        assertEquals(23 to 412, PalmButtons.tapPoint(Device.ZIRE72, PalmButton.MENU, PalmButtons.REVERSE_LANDSCAPE))
        assertNull(PalmButtons.tapPoint(Device.ZIRE72, PalmButton.VOICE, PalmButtons.PORTRAIT))
    }
}
