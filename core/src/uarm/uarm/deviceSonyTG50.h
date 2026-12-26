//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr
#ifndef FROND_DEVICE_SONY_TG50_H
#define FROND_DEVICE_SONY_TG50_H
#include <functional>
#include "device.h"
#include "device_type5.h"

#include "i2sdev_AK4534.h"
struct Tg50Board;
AudioInputDemand tg50BoardInputDemand(Tg50Board *);
// The camera on the NX70V, NX73V and NX80V. The calls do nothing on the other models.
bool tg50BoardHasCamera(const Tg50Board *);
void tg50BoardSetCameraSource(Tg50Board *, const CameraSource *);
void tg50BoardCameraSleepReset(Tg50Board *);
void tg50BoardSetInputSource(Tg50Board *, const AudioInputSource *);
void tg50BoardFenceInput(Tg50Board *, bool);
void tg50BoardDisarmInput(Tg50Board *);
constexpr uint32_t tg50PhysicalRamSize(int deviceType) {
    return deviceType == deviceTypeClieNX80V ? 32u << 20 : 16u << 20;
}
// The extra MiB and the mirror reproduce uARM's RAM-probe workaround.
constexpr uint32_t tg50RamBackingSize(int deviceType) { return tg50PhysicalRamSize(deviceType) + (1u << 20); }

// The type picks the board's version. The NX models and the NZ90 add a swivel lid, other hard keys and
// a CF slot. The NX73V, NX80V and NZ90 have a second set of app keys, and the NZ90 a USB host chip.
Tg50Board *tg50BoardSetup(SocPeriphs *, Keypad *,Reschedule,GetEmuTime,DeviceType5 type);
// The NX lid: closed, and the screen turned round on its hinge. No effect on the TG50.
void tg50BoardSetLid(Tg50Board *, bool closed, bool turned);
// NX only: the jack switch on uc A15, low with headphones in.
void tg50BoardSetHeadphones(Tg50Board *, bool in);
bool tg50BoardLidClosed(const Tg50Board *);
bool tg50BoardScreenTurned(const Tg50Board *);
// The guest scans the NX panel from the other end (uc A12 high).
bool tg50BoardPanelReversed(const Tg50Board *);
// The CF slot, null on the TG50.
class ClieNxCf* tg50BoardCf(const Tg50Board *);
class CsrBcspRadio;
CsrBcspRadio* tg50BoardBluetooth(Tg50Board *);
void tg50BoardTouch(Tg50Board *, int x, int y);
void tg50BoardKey(Tg50Board *, uint32_t key, bool down);
bool tg50BoardHoldSwitchOn(const Tg50Board *);
bool tg50BoardPanelEnabled(const Tg50Board *);
bool tg50BoardTaskRequired(Tg50Board*);
void tg50BoardPeriodic(Tg50Board *);
void tg50BoardReset(Tg50Board *, bool clearSram);
void tg50BoardBeginReset(Tg50Board *);
void tg50BoardEndReset(Tg50Board *);
std::function<void()> tg50BoardCaptureInput(Tg50Board *);
// Called on the stopped SoC's thread, removes all bus registrations before freeing.
void tg50BoardDestroy(Tg50Board *);
template <typename T> void tg50BoardSave(Tg50Board *, T &);
template <typename T> bool tg50BoardLoad(Tg50Board *, T &, bool preserveInput);
bool tg50BoardIrPowerEnabled(Tg50Board *);
void tg50BoardSetUsbCable(Tg50Board *, bool connected);
// The NZ90's ISP1362 device half, or an empty port.
UsbDevicePort tg50BoardUsbPort(Tg50Board *);
// AD7873 AUX in mV, the connector accessory's ID resistor.
void tg50BoardSetAccessoryAux(Tg50Board *, uint16_t mV);
// Nothing on the connector: AUX at full scale.
void tg50BoardSetConnectorEmpty(Tg50Board *);
// The AD7873 VBAT count (pxa_battery.h), 1720 (4200 mV) when full.
void tg50BoardSetBattery(Tg50Board *, uint16_t count, unsigned percent);
// The charger: uc A13 low is charging, A14 low with A2 low external power (DAL 0x24f88 and 0x22abc). A2 always
// reads low here, so external power pulls A14 low and a charge in progress A13; a full battery on the charger
// leaves A13 high (charge done).
void tg50BoardSetCharging(Tg50Board *, bool externalPower, bool charging);
// The AUX conversion result, 12 bits.
uint16_t tg50BoardAccessoryAuxCode(Tg50Board *);
bool tg50BoardUsbCableAttached(Tg50Board *);
bool tg50BoardUsbListening(Tg50Board *);
void tg50BoardSetTransportObserver(Tg50Board *, void (*)(void *), void *);
void tg50BoardAudioSleepReset(Tg50Board *);
void tg50BoardAudioAdvance(Tg50Board *, uint64_t ns);
void tg50BoardSetAudioQueue(Tg50Board *, AudioQueue *);
struct MemoryStickController;
MemoryStickController* tg50BoardMemoryStick(Tg50Board*);
#endif
