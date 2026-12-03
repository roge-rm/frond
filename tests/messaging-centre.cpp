#include "radio/MessagingStore.h"
#include "radio/MmsService.h"
#include "radio/SmsPdu.h"
#include "sync/vendor/sqlite/sqlite3.h"

#include <algorithm>
#include <cassert>
#include <filesystem>
#include <iostream>
#ifndef _WIN32
#include <sys/stat.h>
#endif

using namespace frondRadio;

int main(int argc, char** argv) {
    assert(argc == 2 || argc == 3);
    const auto root = std::filesystem::path(argv[1]);
#ifndef _WIN32
    const mode_t permissions = umask(0);
    if (argc == 2) {
        const auto publicDirectory = root / "store";
        std::filesystem::create_directory(publicDirectory);
        assert(!MessagingStore::Open(publicDirectory.string()));
        const auto privateDirectory = root / "private-store";
        const auto testStore = MessagingStore::Open(privateDirectory.string());
        struct stat info {};
        assert(testStore && stat(privateDirectory.c_str(), &info) == 0 && (info.st_mode & 0777) == 0700);
        const auto alias = root / "alias";
        std::filesystem::create_directory_symlink(privateDirectory, alias);
        assert(!MessagingStore::Open(alias.string()));
        std::filesystem::remove(alias);
    }
#endif
    const auto store = MessagingStore::Open(root.string());
#ifndef _WIN32
    umask(permissions);
#endif
    assert(store);
    if (argc == 3) {
        const auto number = store->Register("willow", {true, true});
        assert(number == "+15550100001" && store->Acquire(number));
        const auto queued = store->Pending(number);
        assert(queued && ReadSmsText(queued->pdu)->text == "Across process restart");
        assert(store->Acknowledge(number, queued->id));
        assert(!store->Pending(number));
        assert(store->Messages(number).back().state == MessagingStore::State::Delivered);
        return 0;
    }
    const auto willow = store->Register("willow", {true, true});
    const auto copied = store->Register("willow-copy", {true, false});
    const auto sprint = store->Register("sprint", {});
    const auto centre = MessagingStore::centreNumber;
    assert(willow != copied && copied != sprint && !willow.empty());
    assert(store->Register("willow", {true, true}) == willow);
    assert(!store->SendText(sprint, "Wrong variant"));
    assert(store->SendText(willow, "Meet at 2:30 €"));
    assert(store->SendText(copied, "Available offline"));
    assert(store->Messages(willow).size() == 1 && store->Messages(copied).size() == 1);
    const auto queued = store->Messages(willow).front();
    assert(queued.state == MessagingStore::State::Queued);

    const std::vector<uint8_t> jpeg{0xff, 0xd8, 0x12, 0x34, 0xff, 0xd9};
    MmsService fromCentre(store);
    assert(!fromCentre.SendJpeg(centre, copied, "No pictures", jpeg));
    assert(fromCentre.SendJpeg(centre, willow, "Picture", jpeg));
    const auto transport = MessagingStore::Open(root.string());
    assert(transport && transport->Acquire(willow));
    assert(transport->Configure(willow, {true, true}));
    const auto competing = MessagingStore::Open(root.string());
    assert(competing && !competing->Acquire(willow) && competing->Acquire(copied));
    assert(!competing->Pending(willow));
    {
        const auto sms = transport->Pending(willow);
        assert(sms && queued.id == sms->id);
        const auto text = ReadSmsText(sms->pdu);
        assert(text && text->sender == centre && text->text == queued.text);
        assert(transport->Acknowledge(willow, sms->id));
        assert(!transport->Acknowledge(willow, sms->id));
    }
    const auto push = transport->Pending(willow);
    assert(push && push->kind == MessageKind::Mms && transport->Acknowledge(willow, push->id));
    assert(!transport->Pending(willow));
    MmsService toWillow(transport);
    const auto id = std::to_string(push->id);
    assert(toWillow.Get(copied, id).status == 404);
    assert(toWillow.Get(willow, id).status == 200);
    assert(store->Messages(willow).back().state == MessagingStore::State::Queued);
    toWillow.MarkRetrieved(willow, id);
    assert(store->Messages(willow).back().state == MessagingStore::State::Delivered);
    assert(store->Attachment(push->id) == jpeg);
    assert(store->Discard(push->id) && store->Attachment(push->id).empty());
    assert(toWillow.Get(willow, id).status == 404);

    auto reply = MakeSmsText(willow, "Reply {one}");
    assert(transport->Submit(centre, MessageKind::Sms, reply) == MessagingRouter::Result::Accepted);
    assert(store->Messages(willow).back().text == "Reply {one}");
    assert(transport->Submit(copied, MessageKind::Sms, reply) == MessagingRouter::Result::Accepted);
    const auto delivered = competing->Pending(copied);
    assert(delivered && competing->Acknowledge(copied, delivered->id));
    const auto forwarded = competing->Pending(copied);
    assert(forwarded && forwarded->pdu == reply && competing->Acknowledge(copied, forwarded->id));
    assert(!competing->Pending(copied));
    assert(toWillow.SendJpeg(willow, centre, "Reply with picture", jpeg));
    const auto deliveredMms = store->Messages(willow).back();
    assert(store->Attachment(deliveredMms.id) == jpeg);
    const auto encode = [&](const std::vector<uint8_t>& data) {
        return [&](std::string_view) { return MessagingStore::MmsPayload{reply, data, {}}; };
    };
    const auto txnId = transport->SubmitMms(willow, centre, "one", "First", encode(jpeg));
    assert(!txnId.empty());
    assert(store->Discard(std::stoull(txnId)));
    assert(transport->SubmitMms(willow, centre, "one", "First", encode(jpeg)) == txnId);
    assert(transport->SubmitMms(willow, centre, "one", "Second", encode(reply)).empty());

    assert(store->SendText(copied, "Try again later"));
    const auto retryId = store->Messages(copied).back().id;
    assert(store->Register("willow-copy", {}) == copied);
    assert(store->Messages(copied).back().state == MessagingStore::State::Failed);
    assert(!store->Retry(retryId));
    store->Register("willow-copy", {true, false});
    assert(store->Retry(retryId));
    assert(competing->Pending(copied)->id == retryId);

    assert(fromCentre.SendJpeg(centre, willow, "Old attachment", jpeg));
    sqlite3* db = nullptr;
    assert(sqlite3_open((root / "messages.sqlite").string().c_str(), &db) == SQLITE_OK);
    assert(sqlite3_exec(db, "UPDATE messages SET created=0 WHERE kind=1", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);
    assert(store->Messages(willow).back().state == MessagingStore::State::Expired);
    assert(store->Attachment(store->Messages(willow).back().id).empty());
    assert(!transport->Pending(willow));
    const auto history = store->Messages(willow);
    const auto expiredAttachment = std::find_if(history.begin(), history.end(),
        [&](const auto& row) { return row.id == deliveredMms.id; });
    assert(expiredAttachment != history.end() && expiredAttachment->state == MessagingStore::State::Delivered &&
           expiredAttachment->attachmentExpired && store->Attachment(deliveredMms.id).empty());

    const auto reopened = MessagingStore::Open(root.string());
    assert(reopened && reopened->Register("willow", {true, true}) == willow);
    assert(reopened->Messages(willow).front().id == queued.id);
    assert(reopened->Messages(willow).front().state == MessagingStore::State::Delivered);
    assert(store->SendText(willow, "Across process restart"));
    std::cout << "Messaging Centre persistence, routing, delivery and attachment checks passed\n";
}
