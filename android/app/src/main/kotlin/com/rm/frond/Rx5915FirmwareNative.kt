package com.rm.frond

internal object Rx5915FirmwareNative {
    init { System.loadLibrary("frondcard") }

    // Whether the file is an rx5915 ROM, by its headers or, with whole, all of it.
    @JvmStatic external fun accepted(path: String, whole: Boolean): Boolean

    // The message for an rx5915 file that isn't started, or null for anything else.
    @JvmStatic external fun rejection(path: String, chosen: Boolean, automatic: Boolean): String?
}
