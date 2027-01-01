#ifndef FROND_RRA_H
#define FROND_RRA_H

// The replication protocol Pocket Outlook syncs with before Windows Mobile 5. After CeStartReplication the
// handheld connects to port 5678 twice: first for commands, then for the records. Everything is little endian.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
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
// The data of a text value, or nothing for no text.
Bytes RraTextData(const std::string& utf8);

// A record type the handheld syncs, such as Contact. The numbers differ between handhelds.
struct RraType {
    uint32_t id{0}, count{0}, bytes{0};
    std::string name, label;
};

struct RraObject {
    uint32_t id{0};
    Bytes data;
    bool cut{false};  // it's too large to keep, and data only has the start
};

// The handheld answered one write or delete with an error.
struct RraRefused : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// It said nothing for as long as an answer may take. The connections can still work.
struct RraSilent : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class RraClient {
   public:
    struct Waits {
        int answerMs{20000};  // for the handheld to say anything while it has something to answer
        int quietMs{3000};    // after a list of records, when it doesn't end them
    };
    // Every call throws std::runtime_error once a stream closes, or on anything malformed.
    RraClient(SyncStream& command, SyncStream& data, Waits waits);
    RraClient(SyncStream& command, SyncStream& data) : RraClient(command, data, Waits{}) {}

    std::vector<RraType> Types();
    // What it said, or nothing before that.
    const std::vector<RraType>& KnownTypes() const { return types; }
    // Asks for the records of these types, and waits for their lists. Only once, after Types. A type can be late with
    // its list once another has one.
    void Subscribe(const std::set<uint32_t>& wanted);
    // Waits for the list of a late type. Throws RraSilent when it doesn't come, which leaves the others as they are.
    void Listed(uint32_t type);
    // The records there are now, with those written here, and those that changed since the handheld last had them marked as synced.
    const std::set<uint32_t>& Ids(uint32_t type) const;
    const std::set<uint32_t>& Changed(uint32_t type) const;
    // Those added or changed on the handheld since its lists.
    const std::set<uint32_t>& Fresh(uint32_t type) const;
    // From here on only for what changes next. Right before all of them are read again.
    void Seen(uint32_t type) { listings[type].fresh.clear(); }
    // Reads these records. each gets them in the order they come. One the handheld no longer has is left out.
    // Nothing is marked as synced.
    void Read(uint32_t type, const std::vector<uint32_t>& ids, const std::function<void(RraObject)>& each);
    // True when the handheld ended its lists of this type and they have as many records as it said before. Only
    // then is one that isn't in Ids gone.
    bool Complete(uint32_t type) const;
    // The rest needs a partnership of our own. Marks records as synced, so they aren't listed as changed again.
    // The handheld doesn't answer. Only for what is safely stored.
    void Mark(uint32_t type, const std::vector<uint32_t>& ids);
    // Adds a record (id 0) or replaces one, and waits until the handheld has it. Returns its id there. Throws
    // RraRefused when the handheld won't take it; it then closes the connection.
    uint32_t Write(uint32_t type, uint32_t id, const Bytes& record);
    // Whether the handheld has this record now. Once the connection is closed that's what it last said.
    bool Has(uint32_t type, uint32_t id);
    // Whether the handheld still answers, by asking for this record. After a refusal it can have closed the connection.
    bool Answers(uint32_t type, uint32_t id);
    // Also fine when the handheld doesn't have it any more.
    void Delete(uint32_t type, uint32_t id);
    // How large a record can be to write it: one piece. The handheld refuses the pieces librra makes of a larger one.
    static bool Fits(size_t size) { return size <= 0xfffc; }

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
    // Waits for the answer to a write or delete of id. Returns the handheld's own id for it.
    uint32_t Settled(uint32_t type, uint32_t id, int waitMs);

    SyncStream &command, &data;
    const Waits waits;
    Bytes partial;
    std::vector<RraType> types;
    struct Listing {
        std::set<uint32_t> ids, changed;
        std::set<uint32_t> fresh;  // changed or added since the lists
        // Its lists came, they have ended, a record changed in between, and they had every record.
        bool listed{false}, ended{false}, updated{false}, whole{false};
        uint32_t expected{0};  // from the list of types
    };
    struct Answer {
        uint32_t type{0}, id{0}, own{0}, error{0}, flags{0};
    };
    std::map<uint32_t, Listing> listings;
    std::optional<Partners> partners;
    std::optional<Answer> answer;  // the last to a write or delete
};

}  // namespace frondSync

#endif
