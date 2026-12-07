package com.rm.frond

internal object H4350FirmwareNative {
    init { System.loadLibrary("frondcard") }
    @JvmStatic external fun imageError(path: String): String
}
