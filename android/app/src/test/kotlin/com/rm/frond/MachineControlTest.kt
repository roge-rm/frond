package com.rm.frond

import com.rm.frond.MachineControl.Action
import com.rm.frond.MachineControl.Command
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class MachineControlTest {
    @Test fun realDeviceCommands() {
        for (d in Device.entries) {
            fun check(action: Action, offered: Boolean, name: String, yes: String = "", no: String = "", value: String = "") {
                for (on in listOf(false, true)) {
                    val expected = if (offered) Command(name, if (on) yes else no, action == Action.HardReset) else null
                    assertEquals("${d.id} $action", expected, MachineControl.request(d, action, on, value))
                }
            }
            val ms = if (d.zaurus) 2750 else if (d.hp360lx) 250 else 80
            val power = "0 key-down power\n$ms key-up power\n"
            check(Action.Power, true, "input-replay", power, power)
            check(Action.Reset, true, "reset")
            check(Action.HardReset, d.hardResetWorks, "hard-reset")
            check(Action.HotSync, d.hotSyncButton, "hotsync")
            check(Action.NetPadPower, d.netPad, "psion-power")
            check(Action.Hold, d.holdSupported, "hold", "on", "off")
            check(Action.Cradle, d.zodiac, "cradle", "attached", "detached")
            check(Action.Flip, d.rita, "rita-flip", "open", "closed")
            check(Action.Case, d.epoc && !d.geofox && !d.netPad, "psion-case", "open", "closed")
            check(Action.Lid, d.runs(Device.LID), if (d.nokiaGeos) "geos-lid" else if (d.nokiaS80) "fold" else "treo-lid", "open", "closed")
            check(Action.BatteryDoor, d.h4350, "ipaq-battery-door", "open", "closed")
            check(Action.Slider, d.hasSlider, "--slider", "open", "closed")
            check(Action.ZaurusDoor, d.zaurus && !d.zaurusTosa, "zaurus-battery-door", "locked", "unlocked")
            check(Action.Battery, true, "battery-state")
            assertEquals(d.id, d.collie || d.psionWithRecorder || d.osaris || d.geofox || d.hp360lx ||
                d.sibo || d.ipaq210 || d.jornada, d.externalPower)
            for (spec in listOf("max battery", "level 0 charging", "host 100 charging")) {
                check(Action.BatteryLaunch, true, "--battery", spec, spec, spec)
                check(Action.BatterySet, true, "battery", spec, spec, spec)
            }
            assertNull(MachineControl.request(d, Action.BatterySet, value = "max\ncharging"))
            val clamshell = d.zaurus && !d.zaurusTosa && !d.zaurusPoodle
            for (key in listOf("play", "stop", "previous", "next", "volume-down", "volume-up", "mute"))
                check(Action.Remote, clamshell, "zaurus-remote-key", "$key down", "$key up", key)
            for (mode in listOf("open", "closed", "folded"))
                check(Action.ZaurusLid, clamshell, "zaurus-lid", mode, mode, mode)
            val shot = "0 snapshot \"/a b/c\\\"d.png\"\n"
            check(Action.Screenshot, true, "input-replay", shot, shot, "/a b/c\"d.png")
        }
    }

    @Test fun casioControls() {
        val device = Device.entries.first { it.id == "casio-be300" }
        val expected = setOf(Action.Power, Action.Reset, Action.HardReset, Action.Battery,
            Action.BatteryLaunch, Action.BatterySet, Action.Screenshot)
        for (action in Action.entries) {
            val value = when (action) {
                Action.Screenshot -> "/capture.png"
                Action.BatteryLaunch, Action.BatterySet -> "max battery"
                else -> ""
            }
            val result = MachineControl.decide(device.id, action, value = value).result
            assertEquals(action.name, if (action in expected) MachineControl.Result.Ready else MachineControl.Result.Unsupported, result)
        }
        for (source in Printing.Source.entries) assertNull(Printing.command(device, source))
    }

    @Test fun invalidArguments() {
        val device = Device.entries.first { it.zaurusCorgi }
        assertEquals(MachineControl.Result.Unsupported, MachineControl.decide("missing", Action.HardReset).result)
        assertEquals(MachineControl.Result.Invalid, MachineControl.decide(device.id, Action.Remote, value = "bad").result)
        for (bad in listOf("..", "a\rb", "a\nb", "a\u0000b", "a/b", "a\\b")) {
            assertNull(MachineControl.screenshotName(bad, "1"))
            assertNull(MachineControl.screenshotName("test", bad))
            assertNull(MachineControl.request(device, Action.Remote, value = bad))
        }
        for (bad in listOf("a/b", "a\\b", "/x/a..b", "x\ny", "x\ry", "x\u0000y", "/foo/../file"))
            assertNull(MachineControl.request(device, Action.Screenshot, value = bad))
    }
}
