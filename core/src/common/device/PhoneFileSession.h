#pragma once

#include <memory>

#include "DeviceSession.h"
#include "../sync/MRouterPhone.h"
#include "../sync/ObexClient.h"
#include "../sync/PhoneIdentity.h"

namespace frondDevice {

// Files and app installs on a phone, on a link the caller supplies. Two services:
//
// - The OBEX File Transfer service of a Nokia, over USB. Give it a client that isn't connected, on the files interface.
//   It lists, reads, writes, makes folders and removes. It can't rename and has no installer.
// - The file and install services of a Sony Ericsson P800, P900 or P910i over its cable. Give it a client that is
//   connected. It does all of it. Call Serve on the client while nothing else runs.
//
// Opening connects to the service and sees what it offers, which takes a moment. If that fails Usable is false and
// Opened says why. The client has to outlive the session and can't do anything else while a call runs. An OBEX client
// stays connected until the session ends, which may wait for the phone.
//
// Read-only unless opened with readWrite, and then no request that changes something reaches the link. Can().files and
// Can().installPackages are only on for what the phone answered to. A Sony Ericsson is only asked for its installer with
// readWrite, so Phone().can.installer stays unknown without that. Each Volume says what can be done there.
//
// A path is the volume's id, as "C:", and the folders under it. Names the phone can't have are refused.
//
// List: names that can't be read are left out, and the answer is then incomplete. So is a listing that's too long.
// Hidden files may be left out without a word, as the phone decides what it lists.
//
// Read: a file that turns out longer or shorter than the phone listed it ends with changed.
//
// Write with create refuses a name that's taken. The OBEX service doesn't list every file, so Write asks it for the file
// too if the name isn't listed. If there is one, or the phone won't say, both modes are refused.
//
// An upload that was stopped, or lost its phone, leaves the old file:
// - Sony Ericsson: it goes to System\Temp on the same drive as Frond-<number>.part and is renamed once all of it is
//   there. If the copy can't be removed the answer is incomplete with its path, and the next upload removes it.
// - OBEX has no rename, so it goes to the file's own name and the phone keeps the old one until the end. That's how the
//   Nokia 9300, 9300i and 9500 do it. After a stop the folder is listed to make sure. If the phone is gone by then the
//   answer is incomplete, as it couldn't be looked at.
// If the phone had everything and didn't confirm it, or broke off in the last step, the answer is uncertain.
//
// Remove refuses a folder with anything in it. The OBEX service deletes folders with their contents, also what it
// doesn't list. Its volumes say so with removesUnlisted, so the user can be asked first.
//
// Install: the phone's installer runs on the phone and its questions come here, to JobControl::prompt. Without that it's
// refused. Progress says waitingForUser for each one. Keep the phone alive with the client's Serve while the user
// thinks. Yes to the installer's first question lets it change the phone, and from there on Cancel only answers no to
// the next one, or lets it finish. Before that it ends right away. If the phone is lost after that yes, the answer is
// uncertain. It's the same if the installer stops once it has begun to work, as it doesn't say whether it took back what
// it had done. A P900 removes an app that's being replaced before its last question.
//
// Cancel takes effect at the next packet and keeps the connection, so go on after ClearCancel. A phone that doesn't
// answer holds it until the client's time limit, 12 s for a Sony Ericsson. Cancel the link itself to end it at once.
// Uploads that end well aren't read back, but OBEX ones are looked up in the folder's listing.
class PhoneFileSession final : public Session {
   public:
    PhoneFileSession(frondSync::ObexClient& client, Access access = Access::readOnly, const frondSync::PhoneIdentity& phone = {});
    PhoneFileSession(frondSync::MRouterClient& client, Access access = Access::readOnly, const frondSync::PhoneIdentity& phone = {});
    ~PhoneFileSession() override;

    // Why the service couldn't be used.
    const Error& Opened() const { return opened; }
    // What the session was made with, and what it learned about files and the installer.
    const frondSync::PhoneIdentity& Phone() const { return phone; }

    class Service;

   private:
    frondSync::PhoneIdentity phone;
    Error opened;
    std::unique_ptr<Service> service;

    void Describe();
    template <class T, class Work>
    Result<T> Job(const Path& about, Work work);

    void DoWake() override {}  // the jobs look at Cancelled
    Error DoIdle(int ms) override;
    Result<std::vector<Volume>> DoVolumes() override;
    Result<std::vector<Entry>> DoList(const Path& folder) override;
    Result<Entry> DoStat(const Path& path) override;
    Result<uint64_t> DoRead(const Path& file, const Sink& sink) override;
    Result<uint64_t> DoWrite(const Path& file, WriteMode mode, const Source& source) override;
    Error DoMakeFolder(const Path& folder) override;
    Error DoRename(const Path& from, const Path& to) override;
    Error DoRemove(const Path& path) override;
    Result<JobReport> DoInstall(const Package& package, const JobControl& control) override;
};

}  // namespace frondDevice
