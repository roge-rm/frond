#ifndef FROND_SYNC_PIM_MERGE_H
#define FROND_SYNC_PIM_MERGE_H

// The merge of one kind between a device and a profile, for every family that can list all its records first.
// A record changed on both sides keeps the device's version in the profile record and the profile's as a new copy
// that goes to the device. A deletion on one side deletes on the other unless the other side changed it.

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
};

// The device's side. It may be a copy of its file, written later, or the device itself.
class PimBook {
   public:
    virtual ~PimBook() = default;
    // Adds (id 0) or changes one. newId is 0 when the device can't hold it, and hash is what it has after.
    virtual bool Put(uint32_t id, const PimRecord& record, uint32_t& newId, std::string& hash, std::string& error) = 0;
    virtual bool Remove(uint32_t id, std::string& error) = 0;
    // Copies what the device can hold of a record into one from the profile.
    virtual void Take(const PimRecord& from, PimRecord& to) const = 0;
    // Whether a linked record that isn't among the guests is still there: then both sides are left as they are.
    virtual bool Has(uint32_t) const { return false; }
};

// links are those of linkScope that still count. The caller holds the profile's transaction, if it wants one.
bool MergePim(SyncProfile& profile, PimKind kind, PimAction action, const std::string& linkScope,
              const std::map<uint32_t, PimLink>& links, const std::map<uint32_t, PimGuest>& guests, PimBook& book,
              SyncJudge& judge, PimSyncCounts& counts, std::string& error);

}  // namespace frondSync

#endif
