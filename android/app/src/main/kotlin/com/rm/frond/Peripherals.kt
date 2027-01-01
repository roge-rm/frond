package com.rm.frond

internal object Peripherals {
    init { System.loadLibrary("frondcard") }

    @JvmStatic private external fun change(device: String, port: String, choice: String,
                                          current: String, occupied: Boolean): String?

    @JvmStatic private external fun usbChoices(device: String, current: String, cable: Boolean): String
    @JvmStatic external fun card(device: String, name: String, insert: Boolean, modem: String, ethernet: String,
                                 waveLan: String, gsm: String, storageBusy: Boolean,
                                 camera: String = "", storageKnown: Boolean = false): String?

    fun dockChoices(device: Device, current: String?) =
        usbChoices(device.id, current.orEmpty(), false).split(' ').filter { it.isNotEmpty() }

    fun port(device: Device, port: String, occupied: Boolean) =
        change(device.id, port, "", "", occupied)

    fun usbHost(device: Device, choice: String = "", current: String? = null, cable: Boolean = false) =
        change(device.id, "usb-host", choice, current.orEmpty(), cable)

    fun keyboard(device: Device, infrared: Boolean, attach: Boolean, occupied: Boolean) =
        change(device.id, if (infrared) "infrared-keyboard" else "serial-keyboard",
            if (attach) "on" else "off", "", occupied)
}
