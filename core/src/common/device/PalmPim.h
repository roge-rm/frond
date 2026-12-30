#ifndef FROND_PALM_PIM_H
#define FROND_PALM_PIM_H

// The organiser sync of a Palm session (PalmDevice.cpp), owned or borrowed. Every record is read first and compared
// with the links, so nothing depends on the handheld's dirty flags, which it clears when any desktop ends a sync. Only
// a caller that knows this profile was the last to sync can have it go by them, as HotSync.cpp does.

#include <functional>
#include <string>
#include <vector>

#include "../sync/Dlp.h"
#include "DeviceJobs.h"

namespace frondDevice {

// What it needs of the session, all on the session's thread.
struct PalmPimSession {
    frondSync::DlpClient& dlp;
    const frondSync::UserInfo& user;  // with the name as the handheld has it
    uint32_t maxRecordSize;
    bool borrowed;
    std::vector<PimKind> kinds;  // to give receipts for
    // What a call's answer means. changing: it was a write, so without an answer it may have been done.
    std::function<Error(int rc, const std::string& database, bool changing)> failed;
    // Between two calls: progress, a cancel, the deadline or a lost link.
    std::function<Error(Progress::Stage stage, const std::string& item, uint64_t done)> go;
    // The same after a question, and without an answer it waits a moment. It keeps the handheld on the line.
    std::function<Error(bool answered)> wait;
    std::function<Error(std::vector<frondSync::DbInfo>& list)> list;
    std::function<Error(const frondSync::DbInfo& about, frondSync::PalmDb& db)> read;
    std::function<void(uint8_t handle)> close;  // does nothing on a dead link
    std::function<void(bool on)> shield;     // a cancel waits while it's on
};

Result<JobReport> SyncPalmOrganiser(PalmPimSession& session, const SyncRequest& request, const JobControl& control,
                                    frondSync::SyncJudge judge, bool preview);

}  // namespace frondDevice

#endif
