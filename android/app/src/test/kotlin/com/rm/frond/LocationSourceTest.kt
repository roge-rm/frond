package com.rm.frond

import org.junit.Assert.*
import org.junit.Test

class LocationSourceTest {
    @Test fun failedRefreshStillClearsHostFix() {
        val fix = HostFix()
        fix.selected(SpringboardLocation.Source.HOST)
        fix.selected(null)
        assertTrue(fix.pending)
        fix.cleared(false)
        assertTrue(fix.pending)
        fix.cleared(true)
        assertFalse(fix.pending)
        fix.selected(SpringboardLocation.Source.HOST)
        fix.selected(SpringboardLocation.Source.MANUAL)
        assertFalse(fix.pending)
    }

    @Test fun receiverCommands() {
        assertEquals("gps-location", LocationSource.command(LocationSource.Receiver.BuiltIn))
        assertEquals("springboard-location", LocationSource.command(LocationSource.Receiver.Springboard))
        assertEquals("maemo-location", LocationSource.command(LocationSource.Receiver.Serial))
    }

    @Test fun sampleLifetime() {
        assertEquals(15000L, LocationSource.remaining(0.0, 0.0, 20, 20))
        assertEquals(1L, LocationSource.remaining(90.0, -180.0, 20, 15019))
        assertEquals(0L, LocationSource.remaining(90.0, -180.0, 20, 15020))
        assertEquals(0L, LocationSource.remaining(0.0, 0.0, 11, 10))
        assertEquals(0L, LocationSource.remaining(Double.NaN, 0.0, 1, 1))
    }

    @Test fun hostOnlyWhenNeeded() {
        assertTrue(LocationSource.listen(true, true, true))
        assertFalse(LocationSource.listen(false, true, true))
        assertFalse(LocationSource.listen(true, false, true))
        assertFalse(LocationSource.listen(true, true, false))
    }

    @Test fun privateArguments() {
        assertEquals("unavailable", LocationSource.argument(true, ""))
        assertEquals("unavailable", LocationSource.argument(true, "91,0"))
        assertEquals("fix 0.0,0.0", LocationSource.argument(true, "0.0,0.0"))
        assertNull(LocationSource.argument(false, "1,2\n"))
        assertEquals("manual -1,2", LocationSource.argument(false, "-1,2"))
    }
}
