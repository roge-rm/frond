#ifndef FROND_POCKET_OUTLOOK_NOTE_H
#define FROND_POCKET_OUTLOOK_NOTE_H

// The files of Pocket PC 2003's Notes against the profile's memos. Replication sends a note or a recording as its file
// attributes, its path from My Documents and the file, and calls that Ink.

#include <optional>
#include <string>

#include "PimRecord.h"
#include "Rra.h"

namespace frondSync {

// A note as a record of properties like the other kinds have, for its link: the path, the attributes, the typed text
// when there's any or nothing else in it, and the folder as the category. Anything more than text is kept as a checksum,
// as such a note is never written. unknown is set for a note with something that can't be read. Nothing when it isn't a file.
std::optional<RraRecord> ReadRraNote(const RraObject& object, bool& unknown);
// The object to write it as. Otherwise why says what it is about the note, after its name.
std::optional<Bytes> WriteRraNote(const RraRecord& note, std::string& why);

// The same as for the other kinds. A category that can't be a folder leaves the note in My Documents and stays here.
void ApplyRraNote(const RraRecord& in, PimRecord& memo, const RraRecord* had = nullptr);
void EditRraNote(RraRecord& note, const PimRecord& memo);
// Whether the memo's category asks for another folder than the note is in. One can be in a folder no new note gets.
bool RraNoteMoves(const RraRecord& note, const PimRecord& memo);

bool RraNoteHasText(const RraRecord& note);
// It has a drawing, a recording, formatting or something unknown, so it stays as it is on the handheld.
bool RraNoteIsKept(const RraRecord& note);
// Whether anything in a note like that is different.
bool RraNoteContentsDiffer(const RraRecord& a, const RraRecord& b);
// Takes the text of was, for one whose text can't be read any more.
void KeepRraNoteText(RraRecord& note, const RraRecord& was);
std::string RraNotePath(const RraRecord& note);
// Whether the path is in the folder that syncs as files.
bool RraNoteIsFile(const std::string& path);
// Whether it's one of the notes the Notes program lists, and not a recording, a template or one that syncs as a file.
bool RraNoteIsShown(const std::string& path);
// Its name in there, in small letters.
std::string RraNoteFile(const std::string& path);

// The path as it's compared: Windows CE takes capitals and small letters for the same.
std::string RraNoteKey(const std::string& path);
// Names the note after its first line. One that has a name keeps it, unless that was the first line of had. taken says
// whether another note has a path, as a key. With another, the name gets a number even so.
void NameRraNote(RraRecord& note, const RraRecord& had, const std::function<bool(const std::string&)>& taken, bool another);

}  // namespace frondSync

#endif
