package com.rm.frond

internal object CommunicatorFirmwareNative {
    init { System.loadLibrary("frondcard") }

    @JvmStatic external fun deviceId(path: String): String?
    @JvmStatic external fun mmcImageFits(bytes: Long): Boolean
    @JvmStatic external fun rejection(path: String, required: Boolean): String?
}
