#ifndef FROND_POCKET_OUTLOOK_RECORD_H
#define FROND_POCKET_OUTLOOK_RECORD_H

// Pocket Outlook's own records, as replication sends them before Windows Mobile 5, against the profile's.

#include "PimRecord.h"
#include "Rra.h"

namespace frondSync {

// Replaces everything in the contact a Pocket Outlook record has a place for, as each one is sent whole.
void ApplyRraContact(const RraRecord& in, PimRecord& contact);

}  // namespace frondSync

#endif
