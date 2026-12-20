#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace MagicCap {

class Link {
   public:
    enum class Operation { ping, list, install, remove, backup, restore, readPim, writePim };
    enum class PimCollection : uint8_t {
        identity = 'D', contacts = 'C', calendar = 'E', tasks = 'T', memos = 'N',
    };
    constexpr static uint8_t mainMemory = 0;
    constexpr static uint8_t firstSlot = 1;
    constexpr static uint8_t secondSlot = 2;

    // For restore, ok means the guest accepted the request. Completion happens after a reset.
    struct Reply {
        bool ok{};
        std::vector<std::string> names;  // Guest single-byte name encoding.
        bool endOfCollection{};
        std::vector<std::vector<uint8_t>> fields;  // PIM text is UTF-16BE.
    };

    // Feed bytes from the UART and drain requests as the guest reads them.
    void receive(uint8_t byte);
    bool nextByte(uint8_t& byte);
    bool ready() const { return signOn == 4; }
    bool begin(Operation operation, uint8_t argument = 0);
    // Identity takes position zero. Other collections are one-based.
    bool beginReadPim(PimCollection collection, uint16_t position);
    struct DatebookFields {
        std::u16string title, place, notes;
        int32_t startDate{}, endDate{}, deadline{};
        uint32_t startTime{}, endTime{};
        bool specificTime{}, checked{};
    };

    // Typed Datebook writes retain unsupported data such as recurrence and alarms.
    bool beginWriteDatebook(PimCollection collection, uint32_t id, const DatebookFields& fields);
    // A zero ID creates a record. A title edit leaves the other guest fields in place.
    bool beginWritePimTitle(PimCollection collection, uint32_t id, std::u16string_view title);
    bool beginRemovePim(PimCollection collection, uint32_t id);
    std::optional<Reply> takeReply();
    void reset();

   private:
    enum class Phase {
        idle, header, count, nameLength, nameBytes,
        pimStatus, pimCount, pimLengthHigh, pimLengthLow, pimBytes,
    };

    bool canBegin() const;
    void start(Operation selected);
    void finish(bool ok);
    bool beginPimEdit(PimCollection collection, uint32_t id, std::u16string_view title);
    std::array<uint8_t, 4> request{};
    std::array<char, 4> prefix{};
    std::vector<uint8_t> requestBody;
    unsigned signOn{};
    unsigned sending{4};
    unsigned receiving{};
    unsigned namesLeft{};
    unsigned nameBytesLeft{};
    unsigned pimFieldsLeft{};
    unsigned pimSize{};
    unsigned pimBytesRead{};
    unsigned pimExpectedFields{};
    Operation operation{Operation::ping};
    Phase phase{Phase::idle};
    Reply building;
    std::optional<Reply> reply;
};

}  // namespace MagicCap
