package com.rm.frond

internal object P900FirmwareNative {
    init { System.loadLibrary("frondcard") }

    @JvmStatic external fun rejection(path: String, staged: Boolean, ritaChosen: Boolean): String?
    @JvmStatic external fun detectNokia(path: String): String?
    @JvmStatic external fun detect(path: String): String?
    @JvmStatic external fun validate(id: String, folder: String, any: Boolean): String?
}
