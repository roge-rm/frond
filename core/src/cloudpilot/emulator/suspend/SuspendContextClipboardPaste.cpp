#include "SuspendContextClipboardPaste.h"

#include "Miscellaneous.h"
#include "ROMStubs.h"
#include "sync/PimRecord.h"

SuspendContext::Kind SuspendContextClipboardPaste::GetKind() const { return Kind::clipboardPaste; }

void SuspendContextClipboardPaste::Cancel() { ResumeExecution(); }

void SuspendContextClipboardPaste::Resume(const string clipboardContent) {
    frondSync::Bytes bytes;
    if (frondSync::EncodePalmPimText(clipboardContent, bytes) && bytes.size() <= cbdMaxTextLength)
        ClipboardAddItem(clipboardText, bytes.empty() ? nullptr : bytes.data(), UInt16(bytes.size()));

    ResumeExecution();
}

bool SuspendContextClipboardPaste::RequiresStackAccess() { return false; }
