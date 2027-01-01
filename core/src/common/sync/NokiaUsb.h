#pragma once

#include <cstdint>

// Where Nokia phones keep their OBEX services on USB. Plain data, nothing here opens a device.
// On a real phone, check its descriptors against the table before claiming anything.

namespace frondSync {

enum class NokiaService { sync, files };

struct NokiaUsbService {
    uint16_t vendor, product;
    const char* model;
    NokiaService service;
    uint8_t configuration;            // bConfigurationValue
    uint8_t interface;                // the CDC data interface to claim
    uint8_t alternate;                // has the bulk endpoints, and 0 has none
    uint8_t outEndpoint, inEndpoint;  // bEndpointAddress
    uint16_t outPacketSize;           // wMaxPacketSize at full speed
    uint16_t inPacketSize;
    bool zeroLengthPacket;            // needed after a request that ends on a full OUT packet
};

// Only what has been seen working on the phone's stock software.
constexpr NokiaUsbService nokiaUsbServices[] = {
    {0x0421, 0x0415, "9300", NokiaService::sync, 1, 7, 1, 0x08, 0x88, 64, 64, true},
    {0x0421, 0x0415, "9300", NokiaService::files, 1, 9, 1, 0x09, 0x89, 64, 64, true},
    {0x0421, 0x0453, "9300i", NokiaService::sync, 1, 7, 1, 0x08, 0x88, 64, 64, true},
    {0x0421, 0x0405, "9500", NokiaService::sync, 1, 7, 1, 0x08, 0x88, 64, 64, true},
};

// nullptr for a phone or service that isn't listed.
constexpr const NokiaUsbService* FindNokiaUsbService(uint16_t vendor, uint16_t product, NokiaService service) {
    for (const auto& entry : nokiaUsbServices)
        if (entry.vendor == vendor && entry.product == product && entry.service == service) return &entry;
    return nullptr;
}

}  // namespace frondSync
