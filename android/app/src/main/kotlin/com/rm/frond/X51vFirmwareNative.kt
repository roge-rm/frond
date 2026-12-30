package com.rm.frond

import java.io.File

internal object X51vFirmwareNative {
    init { System.loadLibrary("frondcard") }

    // The order matches x51vImage::Status.
    enum class Status { UNRELATED, INVALID, UPDATER, OTHER_FIRMWARE, ACCEPTED }

    fun inspect(file: File): Status = Status.entries[imageStatus(file.path)]

    @JvmStatic external fun isCandidate(path: String): Boolean
    @JvmStatic private external fun imageStatus(path: String): Int
}
