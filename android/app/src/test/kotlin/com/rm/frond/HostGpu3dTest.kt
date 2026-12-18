package com.rm.frond

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class HostGpu3dTest {
    private val x51v = checkNotNull(Device.byId("dell-axim-x51v"))

    @Test fun onByDefaultAndOffGoesToTheCoreInFastOnly() {
        val fresh = MachineSettings.defaults(x51v)
        assertEquals(Engine.FAST, fresh.engine)
        assertTrue(fresh.hostGpu3d)
        assertEquals(emptyList<String>(), fresh.hostGpu3dArguments())
        val off = fresh.copy(hostGpu3d = false)
        assertEquals(listOf("--no-host-gpu-3d"), off.hostGpu3dArguments())
        assertEquals(emptyList<String>(), off.copy(engine = Engine.EXACT).hostGpu3dArguments())
    }

    @Test fun savedAndReadBack() {
        // Settings saved before it read as on; off is saved and read back, on isn't written.
        assertTrue(MachineSettings.from(JSONObject().put("engine", "fast")).hostGpu3d)
        assertFalse(MachineSettings().json().has("hostGpu3d"))
        val off = MachineSettings.defaults(x51v).copy(hostGpu3d = false)
        assertFalse(MachineSettings.from(JSONObject(off.json().toString())).hostGpu3d)
        val on = MachineSettings.defaults(x51v)
        assertTrue(MachineSettings.from(JSONObject(on.json().toString())).hostGpu3d)
    }

    @Test fun settingsFileRoundTrip() {
        for (value in listOf(false, true)) {
            val changed = MachineSettings.defaults(x51v).copy(hostGpu3d = value)
            val text = SettingsFile.fileText(null, listOf(SettingsFile.machineEntry("Axim", x51v.id, changed, null)))
            val parsed = SettingsFile.parse(text)
            assertNull(parsed.error)
            val got = SettingsFile.applyMachine(MachineSettings.defaults(x51v).copy(hostGpu3d = !value), parsed.machines.single(), x51v)
            assertEquals(value, got.hostGpu3d)
        }
    }
}
