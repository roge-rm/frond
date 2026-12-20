#include "TreoCarrier.h"

#include <cstring>
#include <string>
#include <string_view>

#include "EmCommon.h"
#include "EmMemory.h"
#include "EmSession.h"
#include "EmSystemState.h"
#include "ROMStubs.h"

namespace {

constexpr UInt32 gsmCreator = 'GSM!';

// The number "Wireless" dials on the Frond network 001-01. Any number reaches the network's
// dial-up PPP; this is the one the docs give for a service typed in by hand too.
constexpr std::string_view dataNumber = "5550100";

// The modem init for the call, the Wireless Modem connection's: autobauding, transparent. The
// ';' ends it, as MdmDial adds its own commands after it.
constexpr std::string_view modemInit = "AT+CBST=0,0,1;";

// MdmPatch's decryption of one carrier settings character: the key is the character decrypted
// before it (the field's last character for the first one), and the character moves down by it
// in the 94 printable characters from ' '. '~' stands for ',', which can't appear in a field.
char Decrypted(char c, char key) {
    int value = (c & 0xff) - 32;
    if (value == 94) value = 12;
    value -= key;
    if (value < 0) value = value % 94 + 94;
    return char(value + 32);
}

// The encrypted field for text with the given key, or empty when a character can't be encoded.
std::string Encrypted(std::string_view text, char key) {
    std::string out;
    char previous = key;
    for (char wanted : text) {
        for (int c = 33; c <= 126; c++) {
            if (c != ',' && Decrypted(char(c), previous) == wanted) {
                out.push_back(char(c));
                break;
            }
        }
        previous = wanted;
    }
    return out.size() == text.size() ? out + key : std::string();
}

// The encrypted field for text. Decryption keeps the length, so the key at the end comes out as
// one more character. A key that makes it a space is used when there is one (any text ending in
// a digit), so a dial string ends in a character the modem ignores; PPP takes any login.
std::string Encrypted(std::string_view text) {
    if (text.empty()) return {};
    std::string fallback;
    for (int key = 33; key < 126; key++) {
        if (key == ',') continue;
        std::string out = Encrypted(text, char(key));
        if (out.empty()) continue;
        if (Decrypted(char(key), text.back()) == ' ') return out;
        if (fallback.empty()) fallback = out;
    }
    return fallback;
}

// A RAM database by name, or 0. ROM ones have even local IDs.
LocalID RamDatabase(const char* name, UInt16& romVersion) {
    romVersion = 0;
    LocalID ram = 0;
    const UInt16 count = DmNumDatabases(0);
    for (UInt16 i = 0; i < count; i++) {
        const LocalID id = DmGetDatabase(0, i);
        char found[dmDBNameLength] = {};
        UInt16 version = 0;
        if (DmDatabaseInfo(0, id, found, nullptr, &version, nullptr, nullptr, nullptr, nullptr, nullptr,
                           nullptr, nullptr, nullptr) != errNone ||
            std::strncmp(found, name, dmDBNameLength) != 0)
            continue;
        if (id & 1)
            ram = id;
        else
            romVersion = version;
    }
    return ram;
}

// What a RAM carrier database holds.
enum class Carrier { missing, ours, theirs };

// The text of a RAM database's first record, up to its NUL. A database with no records counts as
// missing, so a half-made one from a stopped install is made again.
Carrier RamCarrier(const char* name, const std::string& ours, LocalID& id, UInt16& romVersion) {
    id = RamDatabase(name, romVersion);
    if (!id) return Carrier::missing;
    const emuptr db = DmOpenDatabase(0, id, dmModeReadOnly);
    if (!db) return Carrier::theirs;
    std::string text;
    LocalID chunk = 0;
    const bool any = DmNumRecords(db) > 0 && DmRecordInfo(db, 0, nullptr, nullptr, &chunk) == errNone && chunk;
    if (any) {
        const emuptr data = MemLocalIDToLockedPtr(chunk, 0);
        const UInt32 size = data ? MemPtrSize(data) : 0;
        for (UInt32 i = 0; i < size && i <= ours.size(); i++) {
            const char c = EmMemGet8(data + i);
            if (!c) break;
            text.push_back(c);
        }
        if (data) MemPtrUnlock(data);
    }
    DmCloseDatabase(db);
    if (!any) return Carrier::missing;
    return text == ours ? Carrier::ours : Carrier::theirs;
}

// Makes the RAM database with one record, a version above the ROM one so the GSM Library and
// MdmPatch open it (by type and creator, newest version). An empty one left by a stopped install
// goes first. On failure nothing is left behind. True when it made the database.
bool Install(const char* name, UInt32 type, const std::string& record, LocalID empty, UInt16 romVersion) {
    if (empty && DmDeleteDatabase(0, empty) != errNone) return false;
    if (DmCreateDatabase(0, name, gsmCreator, type, false) != errNone) return false;
    const LocalID id = DmFindDatabase(0, name);
    if (!(id & 1)) return false;
    UInt16 version = romVersion + 1;
    UInt16 attributes = dmHdrAttrBackup;
    DmSetDatabaseInfo(0, id, nullptr, &attributes, &version, nullptr, nullptr, nullptr, nullptr, nullptr,
                      nullptr, nullptr, nullptr);
    bool made = false;
    if (const emuptr db = DmOpenDatabase(0, id, dmModeReadWrite)) {
        UInt16 index = 0;
        if (const emuptr handle = DmNewRecord(db, &index, record.size() + 1)) {
            const emuptr data = MemHandleLock(handle);
            made = data && DmWrite(data, 0, record.c_str(), record.size() + 1) == errNone;
            if (data) MemHandleUnlock(handle);
            DmReleaseRecord(db, index, true);
        }
        DmCloseDatabase(db);
    }
    if (!made) DmDeleteDatabase(0, id);
    return made;
}

// Set when the records were just made: the Network panel still has to set up NetLib.
bool notifyNetworkPanel = false;

bool Treo180() {
    const auto id = gSession->GetDevice().GetIDString();
    return id == "Treo180" || id == "Treo180g";
}

}  // namespace

void InstallTreoCarrierRecords() {
    notifyNetworkPanel = false;
    // CarrierList: MCC, MNC, long and short name, data flag ('0' for none), unknown, then the
    // CarrierSettings names for home and roaming, each a first and a fallback.
    // CarrierSettings: name, label, then encrypted number, modem init, PPP user and password.
    // "Configure your Treo" installed these on a real 180; the ROM ships no settings at all.
    const std::string list = "001,01,Frond,Frond,-1,0,FROND,0,FROND,0,0,-1";
    const std::string settings = "FROND,Frond," + Encrypted(dataNumber) + "," + Encrypted(modemInit) + "," +
                                 Encrypted("frond") + "," + Encrypted("frond");
    LocalID listId = 0, settingsId = 0;
    UInt16 listRom = 0, settingsRom = 0;
    const auto haveList = RamCarrier("CarrierList", list, listId, listRom);
    const auto haveSettings = RamCarrier("CarrierSettings", settings, settingsId, settingsRom);
    // Only a matching pair: a list or settings of the user's own stay as they are, alone.
    if (haveList == Carrier::theirs || haveSettings == Carrier::theirs) return;
    bool madeList = false;
    if (haveList == Carrier::missing) {
        madeList = Install("CarrierList", 'CLIS', list, listId, listRom);
        if (!madeList) return;
    }
    bool madeSettings = false;
    if (haveSettings == Carrier::missing) {
        madeSettings = Install("CarrierSettings", 'CSET', settings, settingsId, settingsRom);
        if (!madeSettings) {
            if (madeList) DmDeleteDatabase(0, DmFindDatabase(0, "CarrierList"));
            return;
        }
    }
    notifyNetworkPanel = madeList || madeSettings;
}

void ResetTreoCarrierNotify() { notifyNetworkPanel = false; }

void NotifyTreoNetworkPanel() {
    if (!notifyNetworkPanel || gSession->IsNested() || !gSystemState.IsUIInitialized()) return;
    notifyNetworkPanel = false;
    if (!Treo180()) return;

    // The Network panel sets NetLib up for its current service only after a HotSync or a change
    // of service, so a fresh 180 has no interface until then. "Configure your Treo" ended in a
    // HotSync; this sends the notify HotSync would.
    const UInt16 count = DmNumDatabases(0);
    for (UInt16 i = 0; i < count; i++) {
        const LocalID id = DmGetDatabase(0, i);
        UInt32 type = 0, creator = 0;
        if (DmDatabaseInfo(0, id, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                           nullptr, &type, &creator) != errNone ||
            type != 'panl' || creator != 'netw')
            continue;
        UInt32 result = 0;
        SysAppLaunch(0, id, 0, sysAppLaunchCmdSyncNotify, 0, &result);
        return;
    }
}
