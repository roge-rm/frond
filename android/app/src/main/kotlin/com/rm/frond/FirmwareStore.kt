package com.rm.frond

internal object FirmwareStore {
    init { System.loadLibrary("frondcard") }

    @JvmStatic external fun ritaLimit(cohort: String): Long
    @JvmStatic external fun ritaActive(folder: String, cohort: String): String?
    @JvmStatic external fun ritaActivate(folder: String, name: String, cohort: String): Boolean
    @JvmStatic external fun ritaRemove(folder: String): Boolean

    @JvmStatic external fun be300(boot: String, nand: String): Boolean
    @JvmStatic external fun primary(id: String): String
    @JvmStatic external fun required(id: String): Boolean
    @JvmStatic external fun recover(targets: Array<String>): Boolean
    @JvmStatic external fun install(id: String, folder: String, keep: Boolean, nand: Boolean, marker: Boolean): Boolean
}
