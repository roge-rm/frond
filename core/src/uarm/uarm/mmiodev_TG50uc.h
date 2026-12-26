//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _MMIO_TG50_UC_H_
#define _MMIO_TG50_UC_H_


#include <functional>
#include "pxa_GPIO.h"
#include "get_emu_time.h"
#include "mem.h"

struct TG50uc;


struct TG50uc* tg50ucInit(struct ArmMem *physMem, struct PxaGpio *gpio, int8_t gpioChangeIrqNo, const uint32_t *keyMap, int8_t gpioIoIrqNo = -1);
void tg50ucGpioSetInState(struct TG50uc* uc, unsigned port, unsigned pin, bool hi);
bool tg50ucGpioInState(const TG50uc*, unsigned port, unsigned pin);
bool tg50ucGpioState(const TG50uc*, unsigned port, unsigned pin);
void tg50ucSetKeyPressed(struct TG50uc* uc, uint32_t sdlKey, bool pressed);



// The NX73V, NX80V and NZ90's second row of app keys on the lid, strobed by A3. It takes the app keys
// while the lid is closed with the screen turned out (A10 and A11 low).
void tg50ucEnableTabletKeys(TG50uc *);
// The NZ90's registers at 0x1a0 to 0x1ff: 0x1a0 to 0x1b8 only keep their values, 0x1c0 and 0x1e0 are two battery
// gauge channels (clie_gauge.h), the second one empty.
void tg50ucEnableChargerRegisters(TG50uc *, GetEmuTime);
void tg50ucSetGaugeBattery(TG50uc *, unsigned percent, unsigned millivolts);
void tg50ucSetGaugeCharging(TG50uc *, bool externalPower, bool charging);
void tg50ucReset(TG50uc *);
void tg50ucSetSoundAccess(TG50uc*, void (*)(void*, uint32_t, bool, uint32_t&), void*);
void tg50ucRestoreSoundIrq(TG50uc*, bool high);
// Destroy only after the owning SoC can no longer dispatch its bus callbacks.
void tg50ucDestroy(TG50uc *);
template <typename T> void tg50ucSave(TG50uc *, T &);
template <typename T> bool tg50ucLoad(TG50uc *, T &, bool preserveInput = false);
void tg50ucRefreshIrq(TG50uc *);
bool tg50ucGpioIsOutput(const TG50uc *, unsigned port, unsigned pin);
void tg50ucSetOutputObserver(TG50uc *, const uint16_t masks[4], void (*)(void *), void *);
std::function<void()> tg50ucCaptureInput(TG50uc *);
#endif
