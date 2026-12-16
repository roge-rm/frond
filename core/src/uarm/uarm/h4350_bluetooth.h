#ifndef FROND_H4350_BLUETOOTH_H
#define FROND_H4350_BLUETOOTH_H

#include <deque>

#include "BluetoothBackend.h"
#include "get_emu_time.h"

struct PxaUart;

// The TI initialization script configures the radio. Standard HCI commands
// and data use the selected host controller.
class TiH4Bluetooth {
public:
    enum class Chip { brf6100, brf6150 };
    TiH4Bluetooth(PxaUart*, GetEmuTime, Chip);
    ~TiH4Bluetooth();

    void SetPower(bool on);
    void Suspend();
    void BeginCheckpoint();
    void EndCheckpoint(bool sleeping);
    bool SetBackend(const std::string& socket, std::string& error);
    std::string State() const;
    void SetAddress(const std::array<uint8_t, 6>& address) {
        if (address == std::array<uint8_t, 6>{}) backend.ClearAddress();
        else backend.SetAddress(address);
    }
    bool Address(std::array<uint8_t, 6>& address) const { return backend.Address(address); }

private:
    bool Active() const;
    void Poll();
    uint_fast16_t Read();
    void Write(uint_fast16_t);
    void Packet();
    void Complete(uint16_t opcode, uint8_t status);
    void Clear();

    PxaUart* uart;
    GetEmuTime clock;
    BluetoothBackend backend;
    const Chip chip;
    std::string socketPath, lastError;
    std::vector<uint8_t> packet;
    std::deque<uint8_t> replies;
    size_t expected{};
    uint64_t nextPoll{};
    unsigned checkpoints{};
    bool powered{}, blocked{};
    bool trace{};
};

#endif
