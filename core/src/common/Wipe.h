#ifndef FROND_WIPE_H
#define FROND_WIPE_H

#include <cstddef>
#include <cstdint>

// Zeroes memory that held a password. volatile keeps the compiler from leaving it out.
inline void Wipe(void* data, size_t size) {
    auto* bytes = static_cast<volatile uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) bytes[i] = 0;
}

#endif
