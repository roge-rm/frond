package com.rm.frond

import java.io.File

internal object NewtonFirmwareNative {
    init { System.loadLibrary("frondcard") }

    fun error(file: File, chosen: Boolean, allowOther: Boolean): String? = imageError(file.path, chosen, allowOther)

    fun otherFirmware(file: File): Boolean = imageOther(file.path)

    fun device(file: File): Device? = imageDevice(file.path)?.let { Device.byId(it) }

    @JvmStatic private external fun imageDevice(path: String): String?
    @JvmStatic private external fun imageError(path: String, chosen: Boolean, allowOther: Boolean): String?
    @JvmStatic private external fun imageOther(path: String): Boolean
}
