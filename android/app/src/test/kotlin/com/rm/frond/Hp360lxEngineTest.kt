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
}
