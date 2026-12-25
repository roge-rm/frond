#ifndef FROND_RRA_H
#define FROND_RRA_H

// The replication protocol Pocket Outlook syncs with before Windows Mobile 5. After CeStartReplication the
// handheld connects to port 5678 twice: first for commands, then for the records. Everything is little endian.

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "PalmDb.h"
#include "SyncStream.h"

namespace frondSync {

// One property of a record. type has rraEmpty set when it's there with no value.
struct RraValue {
    uint16_t id{0}, type{0};
    Bytes data;  // as sent, a blob without its size
};
constexpr uint16_t rraEmpty = 0x400;

// Every property in the order it came, with what isn't understood, so it can be written back the same.
struct RraRecord {
    uint32_t reserved{0};  // the second word, 0
    std::vector<RraValue> values;
    Bytes rest;  // anything after the last property
};
bool DecodeRraRecord(const Bytes& data, RraRecord& out, std::string& error);
Bytes EncodeRraRecord(const RraRecord& record);
// The text of a value with no surrogate halves, or empty for another type.
std::string RraText(const RraValue& value);

// A record type the handheld syncs, such as Contact. The numbers differ between handhelds.
struct RraType {
    uint32_t id{0}, count{0}, bytes{0};
    std::string name, label;
};

struct RraObject {
    uint32_t id{0};
    Bytes data;
};

class RraClient {
   public:
    struct Waits {
        int answerMs{20000};  // for the handheld to say anything while it has something to answer
        int quietMs{3000};    // after the last list of records, when there are fewer than it said
    };
    // Every call throws std::runtime_error once a stream closes, or on anything malformed.
    RraClient(SyncStream& command, SyncStream& data, Waits waits);
    RraClient(SyncStream& command, SyncStream& data) : RraClient(command, data, Waits{}) {}

    std::vector<RraType> Types();
    // Asks for the records of these types, and waits for their lists. Only once, after Types.
    void Subscribe(const std::set<uint32_t>& wanted);
    // The records there are now, and those that changed since the handheld last had them marked as synced.
    const std::set<uint32_t>& Ids(uint32_t type) const;
    const std::set<uint32_t>& Changed(uint32_t type) const;
    // Reads these records. each gets them in the order they come. One the handheld no longer has is left out.
    // Nothing is marked as synced.
    void Read(uint32_t type, const std::vector<uint32_t>& ids, const std::function<void(RraObject)>& each);

    // The partner slot in use (1 or 2) and both slots' ids, once the handheld has said.
    struct Partners {
        uint32_t current{0}, ids[2]{};
    };
    const std::optional<Partners>& GetPartners() const { return partners; }

   private:
    struct Command {
        uint16_t code{0};
        Bytes data;
    };
    void Send(uint16_t code, const Bytes& data);
    // The next whole command, or nothing after waitMs.
    std::optional<Command> Next(int waitMs);
    Command Reply(uint16_t to);
    void Handle(const Command& command);
    void ReadData(uint8_t* out, size_t size);

    SyncStream &command, &data;
    const Waits waits;
    Bytes partial;
    std::vector<RraType> types;
    struct Listing {
        std::set<uint32_t> ids, changed;
        bool listed{false};
    };
    std::map<uint32_t, Listing> listings;
    std::optional<Partners> partners;
};

}  // namespace frondSync

#endif
