package com.rm.frond

internal object MachineStore {
    init { System.loadLibrary("frondcard") }

    @JvmStatic external fun faxLimit(relative: String): Long
    @JvmStatic external fun geosLimit(device: String, relative: String, unsavedDuplicate: Boolean): Long
    @JvmStatic external fun geosFile(folder: String, device: String, relative: String, unsavedDuplicate: Boolean): Boolean
}
