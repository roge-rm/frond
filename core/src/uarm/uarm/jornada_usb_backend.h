#ifndef FROND_JORNADA_USB_BACKEND_H
#define FROND_JORNADA_USB_BACKEND_H

#include "UsbHostBridge.h"
#include "sa1110_wince_machine.h"

inline UsbHostBridge::Backend jornadaUsbBackend(Sa1110WinCeMachine& machine) {
    return {
        [&machine] { return machine.usbDevicePort(); },
        [&machine](bool attached) { machine.setUsbCable(attached); },
        [&machine] { return machine.usbCableAttached(); },
        [] { return false; },
        [&machine] { return machine.peripherals().sleeping(); },
        [&machine] { return machine.nanoseconds(); },
        [&machine] { machine.kickPeripheral(); },
        [&machine](const UsbHostHooks* hooks) { machine.setUsbHostHooks(hooks); },
        [] { return true; },
        {}, {}, {}, {}, UsbBusHost::Mode::ipaqSerial
    };
}

#endif
