#pragma once

#include <atomic>
#include <exception>
#include <utility>

#include "NokiaUsb.h"
#include "ObexClient.h"
#include "UsbBusHost.h"

namespace frondSync {

// An emulated Nokia's OBEX service on the virtual USB bus. step runs the guest for one short wait, or a very short
// one if its argument is true, and may throw to stop the job. Waits are limited by guest steps, so make the
// ObexClient with guestTimed.
class NokiaBusLink final : public ObexLink {
   public:
    static constexpr unsigned guestTimed = 0;

    NokiaBusLink(UsbBusHost& host, std::function<UsbDevicePort()> port, std::function<void(bool)> step, NokiaService service)
        : host(host), port(std::move(port)), step(std::move(step)), service(service),
          previousTrace(std::move(host.controlTrace)) {
        host.controlTrace = [this](const uint8_t* setup, const std::vector<uint8_t>& data, bool ok) {
            if (usb && setup[0] == 0x01 && setup[1] == 11 && setup[4] == usb->interface) selection = ok ? 1 : -1;
            if (previousTrace) previousTrace(setup, data, ok);
        };
    }
    ~NokiaBusLink() override { host.controlTrace = std::move(previousTrace); }
    NokiaBusLink(const NokiaBusLink&) = delete;
    NokiaBusLink& operator=(const NokiaBusLink&) = delete;

    Transfer Open(unsigned) override {
        quick = false;
        Transfer result;
        if (!Wait([&] { return host.GetPhase() == UsbBusHost::Phase::running; }, result)) return result;
        usb = FindNokiaUsbService(host.Vendor(), host.Product(), service);
        if (!usb) return {Status::failed, 0, "This USB device does not support the selected Nokia service."};
        return Alternate(usb->alternate);
    }

    Transfer Send(const uint8_t* data, size_t size, unsigned) override {
        receivePolls = 0;
        Transfer result;
        const bool sent = Wait([&] {
            const size_t count = std::min<size_t>(usb->outPacketSize, size - result.size);
            const auto answer = port().EpOut(usb->outEndpoint & 15, data + result.size, count);
            if (answer == UsbPacketResult::Stall) return Stalled(result, "The phone stalled OBEX transmit.");
            if (answer == UsbPacketResult::Ack) result.size += count;
            return result.size == size;
        }, result);
        // size runs to the end of the request.
        if (!sent || result.status != Status::done || !usb->zeroLengthPacket || size % usb->outPacketSize) return result;
        // The phone may have the whole request, so what step throws here waits for Receive.
        try {
            Wait([&] {
                const auto answer = port().EpOut(usb->outEndpoint & 15, data + size, 0);
                if (answer == UsbPacketResult::Stall) return Stalled(result, "The phone stalled OBEX transmit.");
                return answer == UsbPacketResult::Ack;
            }, result);
        } catch (...) {
            stopped = std::current_exception();
        }
        return result;
    }

    Transfer Receive(uint8_t* data, size_t capacity, unsigned) override {
        if (stopped) std::rethrow_exception(std::exchange(stopped, nullptr));
        Transfer result;
        // The guest runs between packets. One limit covers the whole reply, with its zero length packets.
        Wait([&] {
            unsigned size = std::min<size_t>(usb->inPacketSize, capacity);
            const auto answer = port().EpIn(usb->inEndpoint & 15, data, &size);
            if (answer == UsbPacketResult::Stall) return Stalled(result, "The phone stalled OBEX receive.");
            if (answer != UsbPacketResult::Ack) return false;
            result.size = size;
            return true;
        }, result, receivePolls);
        return result;
    }

    // The stock driver clears the IN FIFO shortly after queuing the disconnect reply.
    void Closing() override { quick = true; }

    Transfer Close(unsigned) override {
        quick = false;
        return Alternate(0);
    }

    void Cancel() override { cancelled = true; }

   private:
    UsbBusHost& host;
    const std::function<UsbDevicePort()> port;
    const std::function<void(bool)> step;
    const NokiaService service;
    decltype(host.controlTrace) previousTrace;
    const NokiaUsbService* usb = nullptr;
    int selection = 0;
    unsigned receivePolls = 0;
    bool quick = false;
    std::exception_ptr stopped;
    std::atomic<bool> cancelled{false};

    static bool Stalled(Transfer& result, const char* text) {
        result.status = Status::failed;
        result.error = text;
        return true;
    }

    // Polls until ready, running the guest between polls. False if it gave up, with the reason in result.
    template <class Ready>
    bool Wait(Ready ready, Transfer& result, unsigned& polls) {
        constexpr unsigned limit = 16000;
        for (;; ++polls) {
            if (polls) {
                if (host.GetPhase() == UsbBusHost::Phase::failed) {
                    result.status = Status::disconnected;
                    result.error = "The Nokia USB link stopped.";
                    return false;
                }
                step(quick);
            }
            if (cancelled) {
                result.status = Status::cancelled;
                return false;
            }
            if (polls >= limit) {
                result.status = Status::timeout;
                result.error = "The Nokia stopped answering over USB.";
                return false;
            }
            if (ready()) return ++polls, true;
        }
    }
    template <class Ready>
    bool Wait(Ready ready, Transfer& result) {
        unsigned polls = 0;
        return Wait(ready, result, polls);
    }

    Transfer Alternate(uint8_t value) {
        selection = 0;
        Transfer result;
        if (!Wait([&] { return host.SelectAlternateSetting(usb->interface, value); }, result) ||
            !Wait([&] { return selection != 0; }, result)) return result;
        if (selection < 0) return {Status::failed, 0, "The phone refused the USB alternate setting."};
        return result;
    }
};

}  // namespace frondSync
