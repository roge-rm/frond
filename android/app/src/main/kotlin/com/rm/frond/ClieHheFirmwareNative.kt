package com.rm.frond

import java.io.File

internal object ClieHheFirmwareNative {
    init { System.loadLibrary("frondcard") }

    data class Image(val device: Device, val supported: Boolean, val bluetooth: Boolean)

    // Also true for a model the app doesn't offer.
    fun recognised(file: File): Boolean = identify(file.path) != null

    fun inspect(file: File): Image? {
        val fields = identify(file.path)?.split('\t') ?: return null
        val device = Device.byId(fields[0]) ?: return null
        return Image(device, fields[1] == "1", fields[2] == "1")
    }

    @JvmStatic private external fun identify(path: String): String?
}
