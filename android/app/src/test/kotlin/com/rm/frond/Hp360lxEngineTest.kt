package com.rm.frond

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class Hp360lxEngineTest {
    private val hp get() = Device.byId(Device.HP360LX_ID)!!

    @Test fun hpHasNoEngineRowAndDefaultsToExact() {
        assertFalse(MachineRows.of(hp).engine)
        assertEquals(Engine.EXACT, hp.defaultEngine)
        assertFalse(hp.coreDefaultsFast)
        assertTrue(MachineRows.of(Device.TX).engine)
    }

    @Test fun hpLoadsASavedFastEngineAsExact() {
        val saved = MachineSettings(engine = Engine.FAST)
        assertEquals(Engine.EXACT, saved.forDevice(hp).engine)
        assertFalse(saved.forDevice(hp).arguments().contains("--engine"))
        assertEquals(Engine.FAST, saved.forDevice(Device.TX).engine)
    }

    // The Nokia 9300 isn't in the device list yet, so its cohort stands in.
    @Test fun nokiaS80DefaultsToFastAndNeedsAnExactOverride() {
        val nokia = Device.TX.copy(id = "nokia-9300", cohort = "nokia-s80-flash")
        assertTrue(nokia.engineChoice)
        assertTrue(nokia.coreDefaultsFast)
        assertEquals(Engine.FAST, nokia.defaultEngine)
    }

    @Test fun nokiaS80FoldsAndTurnsTheScreenWithItsLid() {
        val nokia = Device.TX.copy(id = "nokia-9300", cohort = "nokia-s80-flash")
        assertTrue(nokia.folds && nokia.turnsScreen)
        assertEquals("fold", nokia.lidCommand)
        assertFalse(Device.TX.folds || Device.TX.turnsScreen)
        assertEquals("treo-lid", Device.TX.lidCommand)
        assertTrue(Device.byId("tapwave-zodiac-2")!!.turnsScreen)
    }

    @Test fun armDevicesDefaultToFastAndAnOldSettingsFileFollowsThem() {
        for (id in listOf("palm-tx", "palm-zire-72", "palm-e2", "palm-e2-franken", "sony-clie-tg50", "tapwave-zodiac-2", "hp-ipaq-rx1950")) {
            val device = Device.byId(id)!!
            assertEquals(id, Engine.FAST, device.defaultEngine)
            val old = org.json.JSONObject("{\"smoothing\":true}")
            assertEquals(id, Engine.FAST, MachineSettings.from(old, MachineSettings.defaults(device)).engine)
            assertEquals(id, Engine.EXACT, MachineSettings.from(org.json.JSONObject("{\"engine\":\"exact\"}"), MachineSettings.defaults(device)).engine)
        }
        val t5 = Device.byId("palm-tungsten-t5")!!
        assertTrue(t5.coreDefaultsFast)
        assertEquals(Engine.FAST, t5.defaultEngine)
        val lifeDrive = Device.byId("palm-lifedrive")!!
        assertTrue(lifeDrive.coreDefaultsFast)
        assertEquals(Engine.FAST, lifeDrive.defaultEngine)
        assertEquals(Engine.EXACT, MachineSettings.from(org.json.JSONObject("{}"), MachineSettings.defaults(hp)).engine)
    }
}
