#include "s3c2442_blocks.h"

void S3cSpiKeyboard::reset() {
    *this = {};
}

S3cAccess S3cSpiKeyboard::read(uint32_t offset, uint32_t& value, S3cIntc& intc) {
    switch (offset) {
        case 0x00: value = control; break;
        case 0x04: value = 1; break;  // Every transfer is ready immediately.
        case 0x08: value = pin; break;
        case 0x0c: value = prescaler; break;
        case 0x10: value = transmit; break;
        case 0x14:
            value = 0;
            if (transmit == 0xff && count) {
                value = queue[head];
                head = (head + 1) % queue.size();
                if (--count) intc.pulse(s3cIrq::eint1);
            }
            break;
        default: return S3cAccess::unknown;
    }
    return S3cAccess::ok;
}

S3cAccess S3cSpiKeyboard::write(uint32_t offset, uint32_t value) {
    switch (offset) {
        case 0x00: control = value; break;
        case 0x04: break;  // Read only.
        case 0x08: pin = value; break;
        case 0x0c: prescaler = value; break;
        case 0x10: transmit = uint8_t(value); break;
        case 0x14: break;  // Reads take the answer from the keyboard.
        default: return S3cAccess::unknown;
    }
    return S3cAccess::ok;
}

bool S3cSpiKeyboard::enqueue(const uint8_t* bytes, size_t size, S3cIntc& intc) {
    if ((control & 0x60) != 0x20 || !size || size > queue.size() - count) return false;
    // A whole scan sequence fits or the host can retry it once the guest has drained the queue.
    for (size_t i = 0; i < size; ++i) queue[(head + count++) % queue.size()] = bytes[i];
    intc.pulse(s3cIrq::eint1);
    return true;
}

S3cAccess S3cSpi::read(uint32_t offset, uint32_t& value, S3cSpiDevice& device) {
    switch (offset) {
        case 0x00: value = control; break;
        case 0x04: value = 1; break;
        case 0x08: value = pin; break;
        case 0x0c: value = prescaler; break;
        case 0x10: value = transmit; break;
        case 0x14:
            value = received;
            if (garbage()) received = device.exchange(0xff);
            break;
        default: return S3cAccess::unknown;
    }
    return S3cAccess::ok;
}

S3cAccess S3cSpi::write(uint32_t offset, uint32_t value, S3cSpiDevice& device) {
    switch (offset) {
        case 0x00: {
            if (!modelled(value)) return S3cAccess::unsupported;
            const bool was = garbage();
            control = uint8_t(value);
            if (garbage() && !was) received = device.exchange(0xff);
            break;
        }
        case 0x08: pin = uint8_t(value); break;
        case 0x0c: prescaler = uint8_t(value); break;
        case 0x10:
            transmit = uint8_t(value);
            if (clocked()) received = device.exchange(transmit);
            break;
        case 0x04: case 0x14: break;  // Read only.
        default: return S3cAccess::unknown;
    }
    return S3cAccess::ok;
}
