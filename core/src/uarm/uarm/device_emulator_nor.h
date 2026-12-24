#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

class DeviceEmulatorNor {
   public:
    explicit DeviceEmulatorNor(uint32_t size);

    uint32_t size() const { return bytes.size(); }
    uint8_t* arrayData() { return bytes.data(); }
    bool load(uint32_t offset, const uint8_t* data, size_t size);
    bool read(uint32_t offset, unsigned size, void* data) const;
    bool write(uint32_t offset, unsigned size, const void* data);
    bool arrayMode() const;
    // The bytes the last write programmed or erased, empty when it changed none.
    uint32_t changedStart() const { return changedFrom; }
    uint32_t changedEnd() const { return changedTo; }
    void reset();

    // The command sequence alone, for a board that keeps the flash's bytes elsewhere.
    template <class T> void commandState(T& helper) {
        auto value = uint8_t(state);
        helper.Do8(value).Do32(failedOffset).Do8(failedStatus);
        state = State(value);
    }
    bool commandStateValid() const { return state <= State::programFailed && failedOffset < size(); }

    template <class A> void stateFields(A& a) {
        uint32_t capacity = size(), uniformSector = largeSector;
        a.Fixed32(capacity).Fixed32(uniformSector);
        for (uint32_t end : bootSectorEnds) a.Fixed32(end);
        a.DoEnum(state, uint32_t(State::programFailed) + 1).Do32(failedOffset).Do8(failedStatus);
        a.Require(state != State::programFailed ||
                      (failedOffset < capacity && (failedStatus == 0x20 || failedStatus == 0xa0)),
                  "NOR program status");
        a.DoBuffer(bytes.data(), bytes.size());
    }

   private:
    static constexpr uint32_t largeSector = 0x10000;
    static constexpr uint32_t bootSectorEnds[] = {0x4000, 0x6000, 0x8000, largeSector};
    enum class State {
        array, firstUnlock, secondUnlock, program, eraseFirstUnlock, eraseSecondUnlock, eraseConfirm,
        identify, queryByte, queryWord, programFailed,
    };

    bool contains(uint32_t offset, size_t length) const;
    uint8_t cfiByte(uint32_t address) const;
    void eraseSector(uint32_t offset);
    void erase(uint32_t start, uint32_t end);

    std::vector<uint8_t> bytes;
    State state = State::array;
    uint32_t failedOffset = 0;
    uint8_t failedStatus = 0;
    uint32_t changedFrom = 0, changedTo = 0;
};
