#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "UsbBusHost.h"

namespace frondSync {

// The Series 80 DKU-2 cable carries the PC Suite and SyncML services on separate CDC OBEX interfaces.
class NokiaObex {
   public:
    using Packet = std::vector<uint8_t>;
    enum class Service { sync, files };

    NokiaObex(UsbBusHost& host, std::function<UsbDevicePort()> port, std::function<void(bool)> step, Service service)
        : host(host), port(std::move(port)), step(std::move(step)),
          iface(service == Service::sync ? 7 : 9), endpoint(service == Service::sync ? 8 : 9),
          previousTrace(std::move(host.controlTrace)) {
        host.controlTrace = [this](const uint8_t* setup, const Packet& data, bool ok) {
            if (setup[0] == 0x01 && setup[1] == 11 && setup[4] == iface) selection = ok ? 1 : -1;
            if (previousTrace) previousTrace(setup, data, ok);
        };
    }
    ~NokiaObex() { host.controlTrace = std::move(previousTrace); }
    NokiaObex(const NokiaObex&) = delete;
    NokiaObex& operator=(const NokiaObex&) = delete;

    static constexpr bool Supports(uint16_t vendor, uint16_t product, Service service) {
        return vendor == 0x0421 && (product == 0x0415 ||
               (service == Service::sync && (product == 0x0453 || product == 0x0405)));
    }

    void Connect() {
        Wait([&] { return host.GetPhase() == UsbBusHost::Phase::running; });
        if (!Supports(host.Vendor(), host.Product(), iface == 7 ? Service::sync : Service::files))
            throw std::runtime_error("This USB device does not support the selected Nokia service.");
        Alternate(1);
        Packet request{0x80, 0, 0, 0x10, 0, 4, 0};
        constexpr std::string_view syncTarget = "SYNCML-SYNC";
        constexpr uint8_t fileTarget[] = {0xf9, 0xec, 0x7b, 0xc4, 0x95, 0x3c, 0x11, 0xd2,
                                          0x98, 0x4e, 0x52, 0x54, 0, 0xdc, 0x9e, 9};
        if (iface == 7) Header(request, 0x46, reinterpret_cast<const uint8_t*>(syncTarget.data()), syncTarget.size());
        else Header(request, 0x46, fileTarget, sizeof(fileTarget));
        const auto response = Exchange(std::move(request));
        Check(response, 0xa0);
        if (response.size() < 7)
            throw std::runtime_error("The phone sent a short OBEX Connect reply.");
        maxOut = Read16(response, 5);
        if (maxOut < 255) throw std::runtime_error("The phone's OBEX packet size is too small.");
        ForHeaders(response, 7, [&](uint8_t type, size_t off, size_t bytes) {
            if (type == 0xcb) connection.assign(response.begin() + off - 1, response.begin() + off + bytes);
        });
    }

    void Put(std::string_view type, const Packet& body, std::function<void()> transmitted = {}) {
        size_t offset = 0;
        do {
            Packet request = Request(0x02);
            if (offset == 0) Type(request, type);
            const size_t count = std::min(body.size() - offset, maxOut - request.size() - 3);
            const bool last = offset + count == body.size();
            request[0] = last ? 0x82 : 0x02;
            Header(request, last ? 0x49 : 0x48, count ? body.data() + offset : nullptr, count);
            const auto response = Exchange(std::move(request), false, last ? &transmitted : nullptr);
            Check(response, last ? 0xa0 : 0x90);
            offset += count;
        } while (offset < body.size());
    }

    Packet Get(std::string_view type = {}) {
        Packet out;
        for (unsigned part = 0; part < 8192; ++part) {
            Packet request = Request(0x83);
            if (!part && !type.empty()) Type(request, type);
            const auto response = Exchange(std::move(request));
            const bool last = response.front() == 0xa0;
            if (!last) Check(response, 0x90);
            ForHeaders(response, 3, [&](uint8_t code, size_t off, size_t bytes) {
                if (code != 0x48 && code != 0x49) return;
                if (bytes > (8u << 20) - out.size()) throw std::runtime_error("The OBEX object is too large.");
                out.insert(out.end(), response.begin() + off, response.begin() + off + bytes);
            });
            if (last) return out;
        }
        throw std::runtime_error("The phone sent too many OBEX packets.");
    }

    void Disconnect() {
        // The stock driver clears the IN FIFO shortly after queuing the disconnect reply.
        Check(Exchange(Request(0x81), true), 0xa0);
        Alternate(0);
    }

    void FinishSync() {
        try {
            Disconnect();
        } catch (const std::exception&) {
            // The profile transaction has already finished. Reset the cable before its next job.
            reusable = false;
        }
    }
    bool Reusable() const { return reusable; }

   private:
    UsbBusHost& host;
    const std::function<UsbDevicePort()> port;
    const std::function<void(bool)> step;
    const uint8_t iface, endpoint;
    decltype(host.controlTrace) previousTrace;
    int selection = 0;
    bool reusable = true;
    size_t maxOut = 1024;
    Packet connection;

    template <class Ready>
    void Wait(Ready ready, bool quick = false) {
        // The caller pumps the virtual bus while the phone responds.
        for (unsigned tries = 0; tries < 16000; ++tries) {
            if (ready()) return;
            if (host.GetPhase() == UsbBusHost::Phase::failed)
                throw std::runtime_error("The Nokia USB link stopped.");
            step(quick);
        }
        throw std::runtime_error("The Nokia stopped answering over USB.");
    }

    void Alternate(uint8_t value) {
        selection = 0;
        Wait([&] { return host.SelectAlternateSetting(iface, value); });
        Wait([&] { return selection != 0; });
        if (selection < 0) throw std::runtime_error("The phone refused the USB alternate setting.");
    }

    Packet Request(uint8_t opcode) const {
        Packet out{opcode, 0, 0};
        out.insert(out.end(), connection.begin(), connection.end());
        return out;
    }

    Packet Exchange(Packet request, bool quick = false, const std::function<void()>* transmitted = nullptr) {
        request[1] = request.size() >> 8;
        request[2] = request.size();
        size_t sent = 0;
        Wait([&] {
            const size_t count = std::min<size_t>(64, request.size() - sent);
            const auto result = port().EpOut(endpoint, request.data() + sent, count);
            if (result == UsbPacketResult::Stall) throw std::runtime_error("The phone stalled OBEX transmit.");
            if (result == UsbPacketResult::Ack) sent += count;
            return sent == request.size();
        }, quick);

        if (transmitted && *transmitted) (*transmitted)();
        Packet response;
        Wait([&] {
            std::array<uint8_t, 64> bytes;
            unsigned size = bytes.size();
            const auto result = port().EpIn(endpoint, bytes.data(), &size);
            if (result == UsbPacketResult::Stall) throw std::runtime_error("The phone stalled OBEX receive.");
            if (result == UsbPacketResult::Ack) response.insert(response.end(), bytes.begin(), bytes.begin() + size);
            return response.size() >= 3 && response.size() >= Read16(response, 1);
        }, quick);
        if (response.size() != Read16(response, 1)) throw std::runtime_error("Invalid OBEX packet length.");
        return response;
    }

    static unsigned Read16(const Packet& bytes, size_t off) {
        return unsigned(bytes[off]) << 8 | bytes[off + 1];
    }

    static void Check(const Packet& packet, uint8_t expected) {
        if (packet.front() != expected)
            throw std::runtime_error("The phone refused the OBEX request (status " + std::to_string(packet.front()) + ").");
    }

    static void Header(Packet& packet, uint8_t id, const uint8_t* bytes, size_t size) {
        const size_t total = size + 3;
        packet.insert(packet.end(), {id, uint8_t(total >> 8), uint8_t(total)});
        if (size) packet.insert(packet.end(), bytes, bytes + size);
    }

    static void Type(Packet& packet, std::string_view type) {
        Packet value(type.begin(), type.end());
        value.push_back(0);
        Header(packet, 0x42, value.data(), value.size());
    }

    template <class Visit>
    static void ForHeaders(const Packet& packet, size_t offset, Visit visit) {
        for (size_t off = offset; off < packet.size();) {
            const uint8_t id = packet[off];
            size_t prefix = 1, length = id >= 0xc0 ? 5 : 2;
            if (id < 0x80) {
                prefix = 3;
                if (packet.size() - off < prefix) throw std::runtime_error("Short OBEX header.");
                length = Read16(packet, off + 1);
            }
            if (length < prefix || length > packet.size() - off) throw std::runtime_error("Invalid OBEX header length.");
            visit(id, off + prefix, length - prefix);
            off += length;
        }
    }
};

}
