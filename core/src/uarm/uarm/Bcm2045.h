#ifndef FROND_BCM2045_H
#define FROND_BCM2045_H

#include "BluetoothBackend.h"

#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

struct PxaUart;

class Bcm2045 {
public:
    using Address = std::array<uint8_t, 6>;

    Bcm2045() = default;
    explicit Bcm2045(bool palm) : palm(palm) {}
    void Attach(PxaUart* port);
    bool SetBackend(const std::string& endpoint, Address& address, std::string& error);
    std::string State() const;
    void Poll(bool power, uint64_t now);
    void StateReplaced(bool power, const Address& address);
    // The H4 stream each way, for a chip with another transport than a UART (Bcm2045Usb). Read gives 0x100 for no byte.
    uint_fast16_t Read();
    void Write(uint8_t byte);

private:
    enum class Firmware { rom, downloading, loaded };

    void ProcessFrame();
    void Complete(uint16_t opcode, uint8_t status);
    void Reply(uint16_t opcode, const uint8_t* params, size_t size);
    void ResetLink();
    void SetPower(bool power);
    bool EnsureController();

    BluetoothBackend backend;
    PxaUart* uart = nullptr;
    std::string path, failure;
    std::vector<uint8_t> frame;
    std::deque<uint8_t> replies;
    size_t frameSize = 0;
    Firmware firmware = Firmware::rom;
    unsigned patchRecords = 0, patchBytes = 0;
    uint64_t nextPoll = 0;
    bool powered = false, blocked = false, palm = false;
};

#endif
