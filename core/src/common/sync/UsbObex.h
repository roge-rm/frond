#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Finds a phone's OBEX services in its USB descriptors, for any maker and model. Plain data in and out.

namespace frondSync {

struct UsbObexService {
    uint8_t configuration;            // bConfigurationValue
    uint8_t interface;                // the CDC data interface to claim
    uint8_t alternate;                // has the bulk endpoints
    uint8_t outEndpoint, inEndpoint;  // bEndpointAddress
    uint16_t outPacketSize, inPacketSize;
    uint8_t name;                     // string descriptor with the service's name, 0 for none
};

// Takes a whole configuration descriptor with everything that follows it. Empty if it's cut short or malformed.
// Services without a bulk endpoint each way are left out.
inline std::vector<UsbObexService> FindUsbObexServices(const uint8_t* data, size_t size) {
    struct Control {
        uint8_t interface, name, data;
        bool paired;
    };
    std::vector<Control> controls;
    std::vector<UsbObexService> settings, found;  // settings are the CDC data ones with endpoints
    if (size < 9 || data[0] < 9 || data[1] != 2) return {};
    const size_t total = data[2] | data[3] << 8;
    if (total > size || total < data[0]) return {};
    enum { other, control, bulk } in = other;
    for (size_t at = data[0]; at < total; at += data[at]) {
        const uint8_t* d = data + at;
        if (total - at < 2 || d[0] < 2 || d[0] > total - at) return {};
        if (d[1] == 4) {
            if (d[0] < 9) return {};
            in = other;
            if (d[5] == 0x02 && d[6] == 0x0b && !d[3]) {
                controls.push_back({d[2], d[8], 0, false});
                in = control;
            } else if (d[5] == 0x0a) {
                settings.push_back({data[5], d[2], d[3], 0, 0, 0, 0, 0});
                in = bulk;
            }
        } else if (d[1] == 0x24 && in == control && d[0] >= 5 && d[2] == 6 && !controls.back().paired) {
            controls.back().data = d[4];  // the union descriptor
            controls.back().paired = true;
        } else if (d[1] == 5 && in == bulk) {
            if (d[0] < 7) return {};
            if ((d[3] & 3) != 2) continue;
            auto& s = settings.back();
            auto& endpoint = d[2] & 0x80 ? s.inEndpoint : s.outEndpoint;
            if (endpoint) continue;
            endpoint = d[2];
            (d[2] & 0x80 ? s.inPacketSize : s.outPacketSize) = (d[4] | d[5] << 8) & 0x7ff;
        }
    }
    for (const auto& c : controls)
        for (auto s : settings) {
            if (!c.paired || s.interface != c.data || !s.outPacketSize || !s.inPacketSize) continue;
            s.name = c.name;
            found.push_back(s);
            break;
        }
    return found;
}

}  // namespace frondSync
