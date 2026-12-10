package com.rm.frond

internal object HandspringRom {
    init {
        System.loadLibrary("frondcard")
    }

    @JvmStatic external fun identify(path: String): String?
}
