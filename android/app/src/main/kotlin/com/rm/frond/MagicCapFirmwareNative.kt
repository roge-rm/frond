package com.rm.frond

internal object MagicCapFirmwareNative {
    init { System.loadLibrary("frondcard") }

    @JvmStatic external fun deviceId(path: String): String?
    @JvmStatic external fun rejection(path: String, allowOtherFirmware: Boolean): String?
}
