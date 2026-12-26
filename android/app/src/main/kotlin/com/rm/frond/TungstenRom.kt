package com.rm.frond

import java.io.File

// The Tungsten T and T2 split ROMs and the Treo 600 updater, rebuilt into one flash image.
internal object TungstenRom {
    const val deviceId = "palm-tungsten-t"
    const val t2DeviceId = "palm-tungsten-t2"
    const val treo600DeviceId = "palm-treo-600"

    init {
        System.loadLibrary("frondcard")
    }

    enum class Split { UNKNOWN, TUNGSTEN_T, TUNGSTEN_T2, EARLY_T, TREO_600 }

    @JvmStatic private external fun identify(file: String): Int
    @JvmStatic private external fun convert(input: String, output: String): String

    fun identify(file: File): Split = Split.entries[identify(file.path)]

    fun preparePicked(file: File, device: Device?, offered: (String) -> Boolean): String? = when (identify(file)) {
        Split.UNKNOWN -> null
        Split.TUNGSTEN_T -> prepareStock(file, device, offered, deviceId, "Palm Tungsten T")
        Split.TUNGSTEN_T2 -> prepareStock(file, device, offered, t2DeviceId, "Palm Tungsten T2")
        Split.TREO_600 -> prepareStock(file, device, offered, treo600DeviceId, "Palm Treo 600")
        Split.EARLY_T -> "The early Tungsten T ROM is unsupported. Choose a later Tungsten T ROM."
    }

    private fun prepareStock(file: File, device: Device?, offered: (String) -> Boolean, id: String, label: String): String? =
        when {
            device != null && device.id != id -> "This is $label firmware. Choose $label."
            !offered(id) -> "The $label isn't supported yet. Choose another device."
            else -> {
                val rom = File(file.path + ".rom")
                try {
                    rom.delete()
                    convert(file.path, rom.path).takeIf { it.isNotEmpty() }
                        ?: if (rom.renameTo(file)) null else "Couldn't save the firmware."
                } finally {
                    rom.delete()
                }
            }
        }
}
