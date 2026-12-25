#ifndef FROND_POCKET_OUTLOOK_RECORD_H
#define FROND_POCKET_OUTLOOK_RECORD_H

// Pocket Outlook's own records, as replication sends them before Windows Mobile 5, against the profile's.

#include "PimRecord.h"
#include "Rra.h"

namespace frondSync {

// Puts a Pocket Outlook record in the contact. Each one is sent whole, so what it leaves out is cleared. With had,
// the record as it was before, only what is different since then is put in.
void ApplyRraContact(const RraRecord& in, PimRecord& contact, const RraRecord* had = nullptr);
// Changes the properties whose text in the record differs from the contact's, and leaves every other as it is:
// those that aren't known, categories after the first, numbers the contact has no room for, and a note that
// can't be read as text. An empty record becomes a new one.
void EditRraContact(RraRecord& record, const PimRecord& contact);

// Every kind of record has these. The handheld sorts them, a contact here has one: the first in the record as it's
// kept with its link, where ShowRraCategory puts it.
std::vector<std::string> RraCategories(const RraRecord& record);
void ShowRraCategory(RraRecord& record, const std::string& category);

}  // namespace frondSync

#endif
