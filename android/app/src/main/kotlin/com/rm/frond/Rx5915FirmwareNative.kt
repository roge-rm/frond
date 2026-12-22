package com.rm.frond

internal object Rx5915FirmwareNative {
    init { System.loadLibrary("frondcard") }

    @JvmStatic external fun rejection(path: String, chosen: Boolean, automatic: Boolean): String?
}
