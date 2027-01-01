#ifndef TC6393_H
#define TC6393_H

#include <cstddef>
#include <cstdint>

#include "reschedule.h"

struct ArmMem;
struct MemoryBuffer;
struct NAND;
struct Tc6393;

Tc6393* tc6393Init(ArmMem* mem, Reschedule reschedule, uint8_t* raw, size_t size,
                  const MemoryBuffer* pageBuffer, void (*irq)(void*, bool), void* context);
void tc6393Destroy(Tc6393* chip);
NAND* tc6393GetNand(Tc6393* chip);
void tc6393SetRegisterObserver(Tc6393* chip, void (*notify)(void*, unsigned, unsigned), void* context);
uint8_t tc6393Register8(const Tc6393* chip, unsigned offset);

enum class Tc6393Irq : uint8_t { nand = 0, mmc = 1, usb = 2, display = 4 };
void tc6393SetIrq(Tc6393* chip, Tc6393Irq source, bool raised);
void tc6393SetGpioInput(Tc6393* chip, unsigned pin, bool high);
bool tc6393GpioOutput(const Tc6393* chip, unsigned pin);

template <typename T>
void tc6393Save(Tc6393* chip, T& savestate);
template <typename T>
void tc6393Load(Tc6393* chip, T& loader);

#endif
