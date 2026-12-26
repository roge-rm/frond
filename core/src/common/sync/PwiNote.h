#ifndef FROND_PWI_NOTE_H
#define FROND_PWI_NOTE_H

#include <optional>
#include <string>
#include <string_view>

#include "PalmDb.h"

namespace frondSync {

struct PimRecord;

inline constexpr char noteFileField[] = "wm5-note-file";
inline constexpr char noteTextField[] = "wm5-note-text";
void DetachPwiMemo(PimRecord& memo);

// Reads the observed WM5 Notes default-font plain text format.
std::optional<std::string> ReadPwiNote(const Bytes& data);

// The typed text of a note with drawings in it, as Pocket PC 2003 keeps them. A drawing on a line of its own leaves an
// empty line, but for those at the end. Nothing when there's anything in it this doesn't know.
std::optional<std::string> ReadDrawnPwiNote(const Bytes& data);

// The same of a note's file, with whether typed text is all it has, tabs and blank lines included. Then a note written
// from the text has everything, and the text keeps the empty lines at its end.
struct TypedPwiNote {
    std::string text;
    bool plain{false};
};
std::optional<TypedPwiNote> ReadTypedPwiNote(const Bytes& data);

// Builds a default-font note from printable ASCII, Latin-1, the euro sign and line breaks, and tabs when asked to.
std::optional<Bytes> WritePwiNote(std::string_view text, bool tabs = false);

// Replaces a recognised note with new text, leaving it intact on failure.
bool ReplacePwiNoteText(Bytes& data, std::string_view text);

}  // namespace frondSync

#endif
