#ifndef FROND_AC97DEV_UCB1400_H
#define FROND_AC97DEV_UCB1400_H

#include <cstdint>
#include <functional>

#include "audio_input.h"
#include "pxa_AC97.h"
#include "pxa_GPIO.h"

// Philips UCB1400: AC97 stereo codec, ten IO pins, a 10-bit ADC and a resistive touch controller.
struct Ucb1400;
struct AudioQueue;

enum class Ucb1400Aux : uint8_t { ad0, ad1, ad2, ad3 };

// The codec's active-high interrupt drives irqPin.
Ucb1400* ucb1400Init(PxaAC97* ac97, PxaGpio* gpio, int8_t irqPin);
void ucb1400Destroy(Ucb1400* codec);

// Call once per 44.1 kHz period.
void ucb1400Periodic(Ucb1400* codec);
void ucb1400SetAudioQueue(Ucb1400* codec, AudioQueue* queue);

// ADC counts, 0 to 1023. The pen is up when either position is negative.
void ucb1400SetPen(Ucb1400* codec, int x, int y);
void ucb1400SetAux(Ucb1400* codec, Ucb1400Aux input, uint16_t count);
// While IO pin gate is driven high the input reads high, else low.
void ucb1400SetGatedAux(Ucb1400* codec, Ucb1400Aux input, unsigned gate, uint16_t low, uint16_t high);
void ucb1400SetIo(Ucb1400* codec, unsigned pin, bool high);
uint16_t ucb1400IoOutputs(const Ucb1400* codec);

// The microphone goes to the ADC. Its source isn't saved.
void ucb1400SetInputSource(Ucb1400* codec, const AudioInputSource* source);
void ucb1400FenceInput(Ucb1400* codec, bool fence);
AudioInputDemand ucb1400InputDemand(const Ucb1400* codec);
void ucb1400SetInputRoute(Ucb1400* codec, AudioInputRoute route);

std::function<void()> ucb1400CaptureInput(Ucb1400* codec);

template <typename T>
void ucb1400Save(Ucb1400* codec, T& savestate);
template <typename T>
void ucb1400Load(Ucb1400* codec, T& loader, bool preserveInput);

#endif
