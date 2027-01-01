package com.rm.frond

// The caller keeps the current link and confirms a destructive command before sending it.
internal object MachineControl {
    init { System.loadLibrary("frondcard") }

    // Same order as frondControl::Action.
    enum class Action {
        Power, Reset, HardReset, HotSync, NetPadPower, Hold, Cradle, Flip, Case, Lid, BatteryDoor,
        Remote, Slider, ZaurusLid, ZaurusDoor, Battery, Screenshot, BatteryLaunch, BatterySet,
    }

    enum class Result { Ready, Unsupported, Invalid }
    data class Decision(val result: Result, val command: Command? = null)
    data class Command(val name: String, val argument: String, val destructive: Boolean)
    private external fun nativeRequest(id: String, action: Int, on: Boolean, value: String): String?
    external fun battery(mode: String, level: Int, charging: Boolean, host: Int, plugged: Boolean, canCharge: Boolean): String
    external fun externalPowerLabel(id: String): Boolean
    external fun batteryFlags(reply: String): Int
    external fun screenshotName(name: String, stamp: String): String?

    fun request(device: Device, action: Action, on: Boolean = false, value: String = "") =
        decide(device.id, action, on, value).command

    fun decide(id: String, action: Action, on: Boolean = false, value: String = ""): Decision {
        val encoded = nativeRequest(id, action.ordinal, on, value) ?: return Decision(Result.Unsupported)
        if (encoded.isEmpty()) return Decision(Result.Invalid)
        val end = encoded.indexOf('\n')
        val command = Command(encoded.substring(1, end), encoded.substring(end + 1), encoded[0] == '!')
        return Decision(Result.Ready, command)
    }
}
