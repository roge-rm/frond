package com.rm.frond

internal object P900FirmwareNative {
    init { System.loadLibrary("frondcard") }

    @JvmStatic external fun rejection(path: String): String?
}
