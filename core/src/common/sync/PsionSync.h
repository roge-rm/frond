#ifndef FROND_SYNC_PSION_SYNC_H
#define FROND_SYNC_PSION_SYNC_H

// The Psion's Contacts and Agenda synced with the sync manager's profile over its link, as a HotSync does for
// a Palm: with the programs that have C: files open closed, C:\System\Data\Contacts.cdb and
// the document named in Agenda.ini (C:\Documents\Agenda by default) are read and merged with the profile
// in one transaction (EpocContactSync, EpocAgendaSync)
// and, when they changed, written back under another name and swapped in. If alarms changed, Agenda opens
// the document long enough to register them. An Agenda file Frond can't read is left as it is and the
// Contacts still sync. The Series 5 uses the same job for Agenda and identifies itself through RPCS.
//
// The profile's changes wait for Settle, which the caller runs once the whole job, programs started again
// included, has ended: Settle(true) keeps them, Settle(false) drops them. A job that fails or is cancelled
// loads the checkpoint, so the Psion and the profile go back together. Start runs on the link's callbacks,
// Settle after the link is gone. The status ends in Settle, or in the destructor when Settle never ran.

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "PimRules.h"
#include "PimSync.h"
#include "PsionBackup.h"

namespace frondSync {
struct SyncOptions;
}

namespace frondPlp {

class PsionPimSync {
   public:
    enum class AgendaAlarms { refresh, onOpen };
    explicit PsionPimSync(bool hasContacts = true, bool infrared = false,
                          AgendaAlarms agendaAlarms = AgendaAlarms::refresh);
    ~PsionPimSync();
    // What the merge came to, before anything is written.
    struct Plan {
        bool hasContacts{false}, hasAgenda{false};
        frondSync::PimSyncCounts contacts, agenda;
        bool writes{false};
        std::string token;  // stands for the Psion's files and the profile's records as the merge found them
        std::string note;
    };
    // Set before Start. Runs once after the merge; false ends the job with errCancelled and nothing written.
    std::function<bool(const Plan&)> review;
    // The caller's rules and answers, kept until the job has ended; null for none. Set before Start.
    frondSync::SyncJudge* judge{nullptr};
    // A plan's token. When it isn't the one the merge starts from nobody is asked anything, and review still runs, to
    // answer false. Before Start.
    std::optional<std::string> expected;
    // Only looks: the device's profile assignment stays as it is. Set with a review that answers false. Before Start.
    bool previewOnly{false};
    // A failure loads the state from before the sync, so nothing it did stays on the Psion. Before Start.
    bool checkpointed{false};
    // Root, profile and machine key for this sync, in place of the sync manager's. Before Start.
    void UseOptions(const frondSync::SyncOptions& options);
    void Start(Remote& remote, std::function<void(JobResult)> done);
    // For a caller that writes the old files back after a failure, around each one and before Settle: with false
    // when it starts, true once the file is as it was.
    void PuttingBack(const std::string& path, bool done);
    // Whether it failed as a file changed on the Psion while the judge's questions were open. Before Settle.
    bool ChangedMeanwhile() const;
    // False when the changes couldn't be kept (message says why): the caller then loads the checkpoint and
    // calls Settle(false).
    bool Settle(bool ok, std::string& message);

    struct Session;

   private:
    std::shared_ptr<Session> session;
    std::shared_ptr<const frondSync::SyncOptions> chosen;
    const bool hasContacts, infrared;
    const AgendaAlarms agendaAlarms;
    bool owns{false}, settled{false};
};

}  // namespace frondPlp

#endif
