/*
 * The app's own database, then files on each card. Everything is in one database and one folder on each card, and is
 * deleted after, or on the next start if a run was cut off. Only what was made here is ever deleted.
 */
#include "detail.h"
#include <VFSMgr.h>

#define RECORDS 50
#define SMALL_RECORD 64
#define PIECE 4096
#define BIG_PIECE 32768UL
#define MOST_BYTES (256 * 1024UL)
#define SMALL_FILES 20
#define CARD_SECONDS 90          /* no new test on a card that has taken this long */
#define cardFolder "/FrondBench"
#define FOLDERS 5
#define MARK "FrondBench made this folder and deletes it.\n"

/* ---- database ---- */

/* Databases this app may have made. It uses the first name no other app has taken. */
#define NAMES 4
static const Char *const dbNames[NAMES] = { tempName, tempName "-2", tempName "-3", tempName "-4" };
const Char *dbName;

/* The database of that name when its creator and type are the ones used here. */
static LocalID ownDatabase(const Char *name)
{
    UInt32 creator = 0, type = 0;
    LocalID id = DmFindDatabase(0, name);
    if (!id || DmDatabaseInfo(0, id, 0, 0, 0, 0, 0, 0, 0, 0, 0, &type, &creator)) return 0;
    return creator == appCreator && type == tempType ? id : 0;
}

static LocalID findOwn(void)
{
    return dbName ? ownDatabase(dbName) : 0;
}

void cleanDatabase(void)
{
    LocalID id = findOwn();
    if (id) DmDeleteDatabase(0, id);
}

void pickDatabase(void)
{
    Int16 i;
    const Char *free = 0;
    for (i = NAMES - 1; i >= 0; i--) {
        dbName = dbNames[i];
        cleanDatabase();
        if (!DmFindDatabase(0, dbName)) free = dbName;
    }
    dbName = free;
}

typedef struct {
    DmOpenRef db;
    void *big;                   /* a locked 4 KB record */
    const void *from;
    UInt32 bytes;
} Store;

static Boolean w_dmwrite(void *c, UInt32 n)
{
    Store *s = c;
    while (n--) if (DmWrite(s->big, 0, s->from, s->bytes)) return false;
    return true;
}

static Boolean w_dmset(void *c, UInt32 n)
{
    Store *s = c;
    while (n--) if (DmSet(s->big, 0, s->bytes, 0x55)) return false;
    return true;
}

static Boolean w_storeread(void *c, UInt32 n)
{
    c_read32(((Store *)c)->big, PIECE, n);
    return true;
}

static Boolean w_removeall(void *c, UInt32 n)
{
    DmOpenRef db = ((Store *)c)->db;
    (void)n;
    while (DmNumRecords(db) > 1) if (DmRemoveRecord(db, DmNumRecords(db) - 1)) return false;
    return true;
}

static Boolean w_newall(void *c, UInt32 n)
{
    DmOpenRef db = ((Store *)c)->db;
    Int16 i;
    (void)n;
    for (i = 0; i < RECORDS; i++) {
        UInt16 index = dmMaxRecordIndex;
        if (!DmNewRecord(db, &index, SMALL_RECORD)) return false;
        DmReleaseRecord(db, index, true);
    }
    return true;
}

static Boolean w_refill(void *c, UInt32 n)
{
    return w_removeall(c, n) && w_newall(c, n);
}

static Boolean w_query(void *c, UInt32 n)
{
    DmOpenRef db = ((Store *)c)->db;
    while (n--) {
        MemHandle h = DmQueryRecord(db, 1 + (UInt16)n % RECORDS);
        if (!h) return false;
        MemHandleLock(h);
        MemHandleUnlock(h);
    }
    return true;
}

static Boolean w_find(void *c, UInt32 n)
{
    (void)c;
    while (n--) if (!DmFindDatabase(0, dbName)) return false;
    return true;
}

static Boolean w_open(void *c, UInt32 n)
{
    LocalID id = findOwn();
    (void)c;
    while (n--) {
        DmOpenRef db = DmOpenDatabase(0, id, dmModeReadOnly);
        if (!db) return false;
        DmCloseDatabase(db);
    }
    return true;
}

static Boolean w_create(void *c, UInt32 n)
{
    (void)c;
    while (n--) {
        if (DmCreateDatabase(0, dbName, appCreator, tempType, false)) return false;
        cleanDatabase();
    }
    return true;
}

void runDatabase(void)
{
    Store s;
    MemHandle h;
    UInt16 index = 0;
    LocalID id;
    void *buffer;
    if (stopped) return;
    pickDatabase();
    if (!dbName) {
        skip("db", 1, "other apps have databases of that name");
        return;
    }
    test("db.create", 1, "call", 1, 0, w_create, 0, 0);
    if (stopped) return;
    if (DmCreateDatabase(0, dbName, appCreator, tempType, false) || !(id = findOwn())) {
        skip("db", 1, "can't make a database");
        return;
    }
    test("db.find", 1, "call", 1, 0, w_find, 0, 0);
    test("db.open", 1, "call", 1, 0, w_open, 0, 0);
    s.db = DmOpenDatabase(0, id, dmModeReadWrite);
    buffer = MemPtrNew(PIECE);
    h = s.db ? DmNewRecord(s.db, &index, PIECE) : 0;
    if (h && buffer) {
        MemSet(buffer, PIECE, 0x55);
        s.big = MemHandleLock(h);
        s.from = buffer;
        s.bytes = PIECE;
        test(onArm ? "pace.store.read32.4k" : "store.read32.4k", 1, "byte", PIECE, PIECE / 128 + 1, w_storeread, &s, 0);
        test("store.dmwrite.4k", 1, "byte", PIECE, 0, w_dmwrite, &s, 0);
        test("store.dmset.4k", 1, "byte", PIECE, 0, w_dmset, &s, 0);
        s.bytes = 32;
        test("store.dmwrite.32", 1, "call", 1, 0, w_dmwrite, &s, 0);
        MemHandleUnlock(h);
        DmReleaseRecord(s.db, index, true);
        testFixed("db.new.64", "record", RECORDS, w_removeall, w_newall, &s, 0);
        test("db.query.64", 1, "record", 1, 0, w_query, &s, 0);
        testFixed("db.remove.64", "record", RECORDS, w_refill, w_removeall, &s, 0);
    } else {
        skip("db.record", 1, "not enough free memory");
    }
    if (buffer) MemPtrFree(buffer);
    if (s.db) DmCloseDatabase(s.db);
    cleanDatabase();
}

/* ---- cards, in a code resource of their own ---- */

Card cards[maxCards];
Int16 cardCount;

/* The cards that can be written to. Built-in storage that other apps don't see is left alone. */
void findCards(void)
{
    UInt32 version, iterator = vfsIteratorStart;
    UInt16 volume;
    cardCount = 0;
    if (FtrGet(sysFileCVFSMgr, vfsFtrIDVersion, &version)) return;
    while (iterator != vfsIteratorStop && cardCount < maxCards) {
        VolumeInfoType v;
        if (VFSVolumeEnumerate(&volume, &iterator)) break;
        if (VFSVolumeInfo(volume, &v) || (v.attributes & (vfsVolumeAttrReadOnly | vfsVolumeAttrHidden))) continue;
        cards[cardCount].volume = volume;
        StrCopy(cards[cardCount].tag, "card");
        if (cardCount) StrPrintF(cards[cardCount].tag + 4, "%d", cardCount + 1);
        cardCount++;
    }
}

typedef struct {
    UInt16 volume;
    UInt32 bytes, piece;
    UInt8 *buffer;
} Files;

/* The folder in use and the names of the files in it. */
static Char folderPath[16], bigPath[32], markPath[32];

static IN_CARDS void useFolder(Int16 n)
{
    if (n) StrPrintF(folderPath, cardFolder "-%d", n + 1);
    else StrCopy(folderPath, cardFolder);
    StrPrintF(bigPath, "%s/fbtest.tmp", folderPath);
    StrPrintF(markPath, "%s/fbmark.tmp", folderPath);
}

static IN_CARDS void smallName(Int16 n, Char *path)
{
    StrPrintF(path, "%s/fb%d%d.tmp", folderPath, n / 10, n % 10);
}

static IN_CARDS Boolean exists(UInt16 volume, const Char *path)
{
    FileRef file;
    if (VFSFileOpen(volume, path, vfsModeRead, &file)) return false;
    VFSFileClose(file);
    return true;
}

/* Whether the folder in use is a folder with the mark in it that is put there when one is made here. */
static IN_CARDS Boolean ownFolder(UInt16 volume)
{
    FileRef file;
    UInt32 attributes = 0, done = 0;
    Char text[sizeof MARK + 1];
    Err error;
    if (VFSFileOpen(volume, folderPath, vfsModeRead, &file)) return false;
    error = VFSFileGetAttributes(file, &attributes);
    VFSFileClose(file);
    if (error || !(attributes & vfsFileAttrDirectory)) return false;
    if (VFSFileOpen(volume, markPath, vfsModeRead, &file)) return false;
    VFSFileRead(file, sizeof text, text, &done);
    VFSFileClose(file);
    return done == sizeof MARK - 1 && !MemCmp(text, MARK, sizeof MARK - 1);
}

static IN_CARDS Boolean emptyFolder(UInt16 volume)
{
    FileRef folder;
    FileInfoType entry;
    UInt32 iterator = vfsIteratorStart;
    Char name[256];
    Err error = errNone;
    Boolean empty = true;
    if (VFSFileOpen(volume, folderPath, vfsModeRead, &folder)) return false;
    while (empty && !error && iterator != vfsIteratorStop) {
        entry.nameP = name;
        entry.nameBufLen = sizeof name;
        error = VFSDirEntryEnumerate(folder, &iterator, &entry);
        if (!error && StrCompare(name, ".") && StrCompare(name, "..")) empty = false;
    }
    VFSFileClose(folder);
    return empty && (!error || error == expErrEnumerationEmpty);
}

/* Deletes the test files by name, then the mark, and the folder when nothing else is in it. */
static IN_CARDS void cleanFolder(UInt16 volume)
{
    Char path[32];
    Int16 i;
    if (!ownFolder(volume)) return;
    VFSFileDelete(volume, bigPath);
    for (i = 0; i < SMALL_FILES; i++) {
        smallName(i, path);
        VFSFileDelete(volume, path);
    }
    VFSFileDelete(volume, markPath);
    if (emptyFolder(volume)) VFSFileDelete(volume, folderPath);
}

/* Makes a new folder under the first free name, and marks it. */
static IN_CARDS Boolean makeFolder(UInt16 volume)
{
    Int16 i;
    for (i = 0; i < FOLDERS; i++) {
        FileRef file;
        UInt32 done = 0;
        Err error;
        useFolder(i);
        if (exists(volume, folderPath)) continue;
        if (VFSDirCreate(volume, folderPath)) continue;
        if (!VFSFileOpen(volume, markPath, vfsModeWrite | vfsModeCreate, &file)) {
            error = VFSFileWrite(file, sizeof MARK - 1, MARK, &done);
            if (VFSFileClose(file) == errNone && !error && done == sizeof MARK - 1) return true;
            VFSFileDelete(volume, markPath);
        }
        VFSFileDelete(volume, folderPath);
        return false;
    }
    return false;
}

void cleanCards(void)
{
    Int16 i, n;
    for (i = 0; i < cardCount; i++)
        for (n = 0; n < FOLDERS; n++) {
            useFolder(n);
            cleanFolder(cards[i].volume);
        }
}

/* Before every test that writes over or deletes files, as the card can have been changed for another one. Not timed. */
static IN_CARDS Boolean w_own(void *c, UInt32 n)
{
    (void)n;
    return ownFolder(((Files *)c)->volume);
}

static IN_CARDS Boolean w_deletebig(void *c, UInt32 n)
{
    if (!w_own(c, n)) return false;
    VFSFileDelete(((Files *)c)->volume, bigPath);
    return true;
}

static IN_CARDS Boolean bigFile(Files *f, UInt16 mode)
{
    FileRef file;
    UInt32 at, done;
    Boolean ok = true;
    if (VFSFileOpen(f->volume, bigPath, mode, &file)) return false;
    for (at = 0; ok && at < f->bytes; at += f->piece) {
        done = 0;
        if (mode & vfsModeRead) VFSFileRead(file, f->piece, f->buffer, &done);
        else VFSFileWrite(file, f->piece, f->buffer, &done);
        ok = done == f->piece;
    }
    return VFSFileClose(file) == errNone && ok;
}

static IN_CARDS Boolean w_writebig(void *c, UInt32 n) { (void)n; return bigFile(c, vfsModeWrite | vfsModeCreate); }
static IN_CARDS Boolean w_rewrite(void *c, UInt32 n) { (void)n; return bigFile(c, vfsModeWrite); }
static IN_CARDS Boolean w_readbig(void *c, UInt32 n) { (void)n; return bigFile(c, vfsModeRead); }

static IN_CARDS Boolean w_smallfiles(Files *f, UInt16 mode)
{
    Int16 i;
    for (i = 0; i < SMALL_FILES; i++) {
        Char path[32];
        FileRef file;
        UInt32 done = 0;
        smallName(i, path);
        if (VFSFileOpen(f->volume, path, mode, &file)) return false;
        if (mode & vfsModeRead) VFSFileRead(file, 1024, f->buffer, &done);
        else VFSFileWrite(file, 1024, f->buffer, &done);
        if (VFSFileClose(file) || done != 1024) return false;
    }
    return true;
}

static IN_CARDS Boolean w_createsmall(void *c, UInt32 n) { (void)n; return w_smallfiles(c, vfsModeWrite | vfsModeCreate); }
static IN_CARDS Boolean w_opensmall(void *c, UInt32 n) { (void)n; return w_smallfiles(c, vfsModeRead); }

static IN_CARDS Boolean w_deletesmall(void *c, UInt32 n)
{
    Int16 i;
    Boolean ok = true;
    (void)n;
    for (i = 0; i < SMALL_FILES; i++) {
        Char path[32];
        smallName(i, path);
        if (VFSFileDelete(((Files *)c)->volume, path)) ok = false;
    }
    return ok;
}

static IN_CARDS Boolean w_clearsmall(void *c, UInt32 n)
{
    if (!w_own(c, n)) return false;
    w_deletesmall(c, n);
    return true;
}

static IN_CARDS Boolean w_makesmall(void *c, UInt32 n)
{
    return w_clearsmall(c, n) && w_createsmall(c, n);
}

static IN_CARDS const Char *cardTest(const Card *card, const Char *what)
{
    static Char name[40];
    StrPrintF(name, "disk.%s.%s", card->tag, what);
    return name;
}

static Boolean cardOver;         /* no more tests on this card */

/* The card is there with the folder made on it, and has time left. */
static IN_CARDS Boolean usable(const Card *card, UInt32 began)
{
    UInt32 usedBytes, total;
    if (stopped || cardOver) return false;
    if (VFSVolumeSize(card->volume, &usedBytes, &total) || !ownFolder(card->volume)) {
        skip(cardTest(card, "rest"), 1, "the card is gone");
        cardOver = true;
        return false;
    }
    if (TimGetSeconds() - began > CARD_SECONDS) {
        skip(cardTest(card, "rest"), 1, "too slow to finish");
        cardOver = true;
        return false;
    }
    return true;
}

static IN_CARDS void runCard(const Card *card, UInt8 *buffer, UInt32 most)
{
    Files f;
    UInt32 usedBytes = 0, total = 0, began = TimGetSeconds();
    Char text[60];
    VolumeInfoType v;
    cardOver = false;
    if (VFSVolumeSize(card->volume, &usedBytes, &total) || VFSVolumeInfo(card->volume, &v)) {
        skip(cardTest(card, "all"), 1, "the card is gone");
        return;
    }
    StrPrintF(text, "total=%luK free=%luK type=%lx", total >> 10, (total - usedBytes) >> 10, v.mediaType);
    info(cardTest(card, "storage"), text);
    f.volume = card->volume;
    f.bytes = MOST_BYTES;
    f.buffer = buffer;
    if ((total - usedBytes) / 4 < MOST_BYTES) {
        skip(cardTest(card, "all"), 1, "not enough free space");
        return;
    }
    if (!makeFolder(card->volume)) {
        skip(cardTest(card, "all"), 1, "no new folder can be made on it");
        return;
    }
#define BIG(name, prepare, work, size) \
    if (most >= size && usable(card, began)) { \
        f.piece = size; \
        testFixed(cardTest(card, name), "byte", f.bytes, prepare, work, &f, "file=256K"); \
    }
    BIG("write.32k", w_deletebig, w_writebig, BIG_PIECE)
    BIG("rewrite.32k", w_own, w_rewrite, BIG_PIECE)
    BIG("read.32k", 0, w_readbig, BIG_PIECE)
    BIG("write.4k", w_deletebig, w_writebig, PIECE)
    BIG("rewrite.4k", w_own, w_rewrite, PIECE)
    BIG("read.4k", 0, w_readbig, PIECE)
    if (most < BIG_PIECE) skip(cardTest(card, "read.32k"), 1, "not enough free memory");
#define SMALL(name, prepare, work) \
    if (usable(card, began)) testFixed(cardTest(card, name), "file", SMALL_FILES, prepare, work, &f, "files=20");
    SMALL("small.create", w_clearsmall, w_createsmall)
    SMALL("small.open", 0, w_opensmall)
    SMALL("small.delete", w_makesmall, w_deletesmall)
    cleanFolder(card->volume);
}

void runCards(void)
{
    UInt8 *buffer;
    UInt32 most = BIG_PIECE, i, x = 0x12345678UL;
    if (stopped) return;
    if (!cardCount) {
        skip("disk.card.all", 1, "no card");
        return;
    }
    buffer = MemPtrNew(most);
    if (!buffer) buffer = MemPtrNew(most = PIECE);
    if (!buffer) {
        skip("disk.card.all", 1, "not enough free memory");
        return;
    }
    for (i = 0; i < most; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        buffer[i] = (UInt8)(x >> 11);
    }
    for (i = 0; i < (UInt32)cardCount; i++) runCard(&cards[i], buffer, most);
    MemPtrFree(buffer);
}
