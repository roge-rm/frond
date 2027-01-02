#pragma once

// The whole of a Sony Ericsson P800, P900 or P910i backed up into its machine's profile over the PC link, and put
// back. The phone restarts into its own backup or restore mode for it, where its programs are closed. It
// restarts back out after, and shows its Power menu. Runs on the emulation thread and pumps the guest while it
// waits. A checkpoint from before a restore belongs to the caller.
//
// A backup is a zip in the profile's Phone backups folder with the files under C/ and D/ and backup.txt. That
// starts "frond-phone-backup 2 <model>" and has a line per drive ("v C"), folder ("d") and file ("f"), with tabs
// between the type, attributes in hex, modified time (microseconds since 0 AD), size and phone path. A file the phone
// wouldn't give has a line with "s" and its path, and a restore leaves it alone. Version 1 has no such lines, so a
// restore of one removes nothing it can't account for.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ConSvr.h"
#include "SyncStore.h"
#include "net/MRouterBackup.h"
#include "net/MRouterNetwork.h"

namespace frondSync {

// The phone's files as a backup uses them. Tests answer from memory.
class PhoneFiles {
   public:
    using Entry = frondNet::mRouterFiles::BackupEntry;
    virtual ~PhoneFiles() = default;
    // Everything on a drive, each folder before what is in it.
    virtual std::vector<Entry> List(char drive) = 0;
    // Calls write once per file with the phone's error (0 when it was read) and its contents.
    virtual void Read(const std::vector<Entry>& files,
                      const std::function<void(const Entry&, int32_t, const Bytes&)>& write) = 0;
    // These throw frondNet::mRouterFiles::GuestError when the phone refuses.
    virtual void Write(const std::string& path, const Bytes& data) = 0;
    virtual void MakeFolder(const std::string& path) = 0;
    virtual void Remove(const std::string& path, bool folder) = 0;
    virtual void SetAttributes(const std::string& path, uint32_t set, uint32_t clear) = 0;
    virtual void SetModified(const std::string& path, uint64_t time) = 0;
};

// Text for a progress line. Throws to stop the job.
using PhoneProgress = std::function<void(const std::string&)>;

// Reads the drives into a zip at path. The file only appears once all of it is written and checked. Files the
// phone won't give are left out and named in the summary it returns.
std::string SavePhoneBackup(PhoneFiles& phone, const std::string& drives, const std::string& model,
                            const std::string& path, const PhoneProgress& progress);
// Checks the whole backup, then makes the phone's C: the same as it and puts the card's files back over what is
// there. Files the backup had to leave out stay as they are. Drives not in drives are left out.
std::string LoadPhoneBackup(PhoneFiles& phone, const std::string& drives, const std::string& model,
                            const std::string& path, const PhoneProgress& progress);
// Throws when a backup is damaged or from another model.
void CheckPhoneBackup(const std::string& path, const std::string& model);

class PhoneBackup {
   public:
    struct Options {
        std::string model;  // "P900"
        bool card{false};   // a Memory Stick is in
    };
    // pump runs the guest for 5 ms, shows the text and throws to stop the job. run does the same without a chance to
    // stop. reset restarts the phone.
    PhoneBackup(frondNet::MRouterNetwork& network, Options options, std::function<void(const std::string&)> pump,
                std::function<void()> run, std::function<void()> reset)
        : network(network), options(std::move(options)), pump(std::move(pump)), run(std::move(run)),
          reset(std::move(reset)) {}

    std::string Backup();
    // The backups of this model in the profile, newest first.
    std::vector<std::string> List();
    // changing is called just before the phone goes into restore mode.
    std::string Restore(const std::string& name, const std::function<void()>& changing);

   private:
    class Remote;
    void Open(bool assign);
    void Step(const std::string& text);
    void WaitForLink(const std::string& text);
    std::string Drives();
    void SetMode(ConSvr::Mode mode, const std::function<void()>& step);
    void Enter(ConSvr::Mode mode, const std::string& text);
    void WaitForRestart(const std::function<void()>& step);
    void BackOut();

    frondNet::MRouterNetwork& network;
    const Options options;
    const std::function<void(const std::string&)> pump;
    const std::function<void()> run, reset;
    bool switched{false}, entered{false};  // the phone was asked to change mode, and did
    std::string stage;
    std::string key, folder;
    SyncLibrary library;
    ProfileSyncLock lock;
};

}  // namespace frondSync
