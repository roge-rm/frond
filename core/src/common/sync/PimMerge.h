#ifndef FROND_SYNC_PIM_MERGE_H
#define FROND_SYNC_PIM_MERGE_H

// The merge of one kind between a device and a profile, for every family that can list all its records first.
// A record changed on both sides keeps the device's version in the profile record and the profile's as a new copy
// that goes to the device. A deletion on one side deletes on the other unless the other side changed it. A Palm record
// deleted with a copy kept on the computer is a guest whose record is archived: that copy stays, archived too.

#include <cstdint>
#include <map>
#include <string>

#include "PimRules.h"
#include "PimSync.h"
#include "SyncStore.h"

namespace frondSync {

struct PimGuest {
    PimRecord record;  // what the profile can hold of it
    std::string hash;  // of all of it, to see an edit on the device
    uint32_t id{0};    // for a book that takes more from it than the record
};

// The device's side. It may be a copy of its file, written later, or the device itself.
class PimBook {
   public:
    virtual ~PimBook() = default;
    // Adds (id 0) or changes one. newId is 0 when the device can't hold it, and hash is what it has after.
    virtual bool Put(uint32_t id, const PimRecord& record, uint32_t& newId, std::string& hash, std::string& error) = 0;
    virtual bool Remove(uint32_t id, std::string& error) = 0;
    // Whether the device won't let go of this record. Asked before Remove and after it.
    virtual bool Keeps(uint32_t) const { return false; }
    // Copies what the device can hold of a record into one from the profile.
    virtual void Take(const PimGuest& from, PimRecord& to) const = 0;
    // Whether an unlinked record of the profile's stays out of this device's sync.
    virtual bool Leaves(const PimRecord&) const { return false; }
    // Whether a linked record that isn't among the guests is still there: then both sides are left as they are.
    virtual bool Has(uint32_t) const { return false; }
    // Whether the device already has the record just as it would be sent, maybe in another category, when that says
    // more than comparing fields.
    virtual bool Same(const PimRecord&, const PimGuest&, bool /*anyCategory*/) const { return false; }
    // For a book that is the device itself: each step is then committed to the profile by itself, so the caller holds
    // no transaction.
    virtual bool Direct() const { return false; }
    // Before each write, on either side: throws when the device's record (0 for none) or the profile's (id 0 for none)
    // isn't as it was read.
    // A live sync can leave this record for the next pass if it changed before the write.
    struct RetryRecord {};
    virtual void Still(uint32_t, const PimRecord&) {}
    // In the step that saves the link of a record the device was given.
    virtual bool Linked(const PimRecord&, std::string&) { return true; }
};

// links are those of linkScope that still count. The caller holds the profile's transaction, if it wants one.
bool MergePim(SyncProfile& profile, PimKind kind, PimAction action, const std::string& linkScope,
              const std::map<uint32_t, PimLink>& links, const std::map<uint32_t, PimGuest>& guests, PimBook& book,
              SyncJudge& judge, PimSyncCounts& counts, std::string& error);

}  // namespace frondSync

#endif
