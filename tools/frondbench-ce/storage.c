/*
 * Files on the built-in storage and each card. Everything is in one FrondBench folder on each and is deleted after,
 * or on the next start if a run was cut off. A folder without the mark made here is never used, cleaned or removed.
 */
#include "bench.h"

#define FOLDER L"\\FrondBench"
#define FOLDERS 5              /* FrondBench, FrondBench-2 and up when it's taken */
#define BIG_FILE L"\\fbtest.tmp"
#define MARK_FILE L"\\fbmark.tmp"
#define MARK "FrondBench made this folder and deletes it.\n"
#define SMALL_FILES 50
#define BIG_PIECE 65536
#define SMALL_PIECE 4096
#define MOST_BYTES (2 * 1048576)
#define LEAST_BYTES (256 * 1024)
#define VOLUME_MS 90000        /* no new test on a storage that has taken this long */

Volume g_volumes[MAX_VOLUMES];
int g_volumeCount;
BOOL g_cardLost;

static const struct { const WCHAR *part; } builtIn[] = {
    { L"file store" }, { L"filestore" }, { L"built-in" }, { L"builtin" }, { L"flash" }, { L"ipsm" }, { L"nand" },
    { L"internal" }, { L"persistent" },
};

static void add_volume(const WCHAR *path, const char *tag, int number)
{
    Volume *v = &g_volumes[g_volumeCount++];
    int i = 0;
    wide_copy(v->path, path, MAX_PATH);
    while (tag[i]) {
        v->tag[i] = tag[i];
        i++;
    }
    if (number > 1) v->tag[i++] = (char)('0' + number);
    v->tag[i] = 0;
}

/* The root, then every folder in it that is really a mounted storage. */
void find_volumes(void)
{
    WIN32_FIND_DATAW f;
    HANDLE h;
    int cards = 0, flash = 0;
    g_volumeCount = 0;
    add_volume(L"", "main", 1);
    h = FindFirstFileW(L"\\*", &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        WCHAR path[MAX_PATH];
        BOOL own = FALSE;
        int i;
        ULARGE_INTEGER free, total, all;
        if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !(f.dwFileAttributes & FILE_ATTRIBUTE_TEMPORARY)) continue;
        if (g_volumeCount == MAX_VOLUMES) break;
        wide_copy(path, L"\\", MAX_PATH);
        wide_add(path, f.cFileName, MAX_PATH);
        if (!GetDiskFreeSpaceExW(path, &free, &total, &all)) continue;
        for (i = 0; i < (int)(sizeof builtIn / sizeof builtIn[0]); i++) if (wide_has(path, builtIn[i].part)) own = TRUE;
        if (own) add_volume(path, "flash", ++flash);
        else add_volume(path, "card", ++cards);
    } while (FindNextFileW(h, &f));
    FindClose(h);
}

typedef struct {
    WCHAR folder[MAX_PATH], big[MAX_PATH], mark[MAX_PATH];
    DWORD bytes, piece, flags;
    BYTE *buffer;
} Files;

static void small_name(const Files *f, int n, WCHAR *path)
{
    WCHAR name[] = L"\\fb00.tmp";
    name[3] = (WCHAR)('0' + n / 10);
    name[4] = (WCHAR)('0' + n % 10);
    wide_copy(path, f->folder, MAX_PATH);
    wide_add(path, name, MAX_PATH);
}

static void set_folder(Files *f, const Volume *v, int number)
{
    WCHAR more[] = L"-2";
    more[1] = (WCHAR)('0' + number);
    wide_copy(f->folder, v->path, MAX_PATH);
    wide_add(f->folder, FOLDER, MAX_PATH);
    if (number > 1) wide_add(f->folder, more, MAX_PATH);
    wide_copy(f->big, f->folder, MAX_PATH);
    wide_add(f->big, BIG_FILE, MAX_PATH);
    wide_copy(f->mark, f->folder, MAX_PATH);
    wide_add(f->mark, MARK_FILE, MAX_PATH);
}

/* Whether the folder has the mark in it. A card put in during the run can have a folder of the same name. */
static BOOL own_folder(const Files *f)
{
    char b[sizeof MARK + 1];
    DWORD got = 0, i;
    BOOL ok;
    HANDLE h = CreateFileW(f->mark, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    ok = ReadFile(h, b, sizeof b, &got, NULL) && got == sizeof MARK - 1;
    CloseHandle(h);
    for (i = 0; ok && i < got; i++) ok = b[i] == MARK[i];
    return ok;
}

/* Makes a new folder under the first free name, and marks it. */
static BOOL make_folder(Files *f, const Volume *v)
{
    int n;
    for (n = 1; n <= FOLDERS; n++) {
        DWORD done = 0;
        BOOL ok;
        HANDLE h;
        set_folder(f, v, n);
        if (!CreateDirectoryW(f->folder, NULL)) continue;
        h = CreateFileW(f->mark, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ok = WriteFile(h, MARK, sizeof MARK - 1, &done, NULL) && done == sizeof MARK - 1;
            if (CloseHandle(h) && ok) return TRUE;
            DeleteFileW(f->mark);
        }
        RemoveDirectoryW(f->folder);
        return FALSE;
    }
    return FALSE;
}

/* Removes this program's files, and the folder if nothing else is in it. */
static void clean(const Files *f)
{
    WCHAR path[MAX_PATH];
    int i;
    if (!own_folder(f)) return;
    DeleteFileW(f->big);
    for (i = 0; i < SMALL_FILES; i++) {
        small_name(f, i, path);
        DeleteFileW(path);
    }
    DeleteFileW(f->mark);
    RemoveDirectoryW(f->folder);
}

void clean_volumes(void)
{
    Files f;
    int i, n;
    for (i = 0; i < g_volumeCount; i++)
        for (n = 1; n <= FOLDERS; n++) {
            set_folder(&f, &g_volumes[i], n);
            clean(&f);
        }
}

static BOOL w_check(void *c, DWORD n)
{
    (void)n;
    return own_folder(c);
}

static BOOL w_delete_big(void *c, DWORD n)
{
    Files *f = c;
    if (!w_check(c, n)) return FALSE;
    DeleteFileW(f->big);
    return TRUE;
}

static BOOL write_big(Files *f, DWORD how)
{
    DWORD done, at;
    BOOL ok = TRUE;
    HANDLE h = CreateFileW(f->big, GENERIC_WRITE, 0, NULL, how, FILE_ATTRIBUTE_NORMAL | f->flags, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    for (at = 0; ok && at < f->bytes && !g_stop; at += f->piece)
        ok = WriteFile(h, f->buffer + at % BIG_PIECE, f->piece, &done, NULL) && done == f->piece;
    if (ok) FlushFileBuffers(h);
    return CloseHandle(h) && ok && !g_stop;
}

static BOOL w_create_big(void *c, DWORD n)
{
    (void)n;
    return write_big(c, CREATE_NEW);
}

static BOOL w_rewrite(void *c, DWORD n)
{
    (void)n;
    return write_big(c, OPEN_EXISTING);
}

static BOOL w_read(void *c, DWORD n)
{
    Files *f = c;
    DWORD done, at;
    BOOL ok = TRUE;
    HANDLE h = CreateFileW(f->big, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | f->flags, NULL);
    (void)n;
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    for (at = 0; ok && at < f->bytes && !g_stop; at += f->piece)
        ok = ReadFile(h, f->buffer + BIG_PIECE, f->piece, &done, NULL) && done == f->piece;
    CloseHandle(h);
    return ok && !g_stop;
}

static BOOL w_create_small(void *c, DWORD n)
{
    Files *f = c;
    WCHAR path[MAX_PATH];
    int i;
    (void)n;
    for (i = 0; i < SMALL_FILES && !g_stop; i++) {
        DWORD done;
        HANDLE h;
        BOOL ok;
        small_name(f, i, path);
        h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) return FALSE;
        ok = WriteFile(h, f->buffer, 1024, &done, NULL) && done == 1024;
        CloseHandle(h);
        if (!ok) return FALSE;
    }
    return !g_stop;
}

static BOOL w_open_small(void *c, DWORD n)
{
    Files *f = c;
    WCHAR path[MAX_PATH];
    int i;
    (void)n;
    for (i = 0; i < SMALL_FILES && !g_stop; i++) {
        DWORD done;
        HANDLE h;
        BOOL ok;
        small_name(f, i, path);
        h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) return FALSE;
        ok = ReadFile(h, f->buffer + BIG_PIECE, 1024, &done, NULL) && done == 1024;
        CloseHandle(h);
        if (!ok) return FALSE;
    }
    return !g_stop;
}

static BOOL w_delete_small(void *c, DWORD n)
{
    Files *f = c;
    WCHAR path[MAX_PATH];
    int i;
    (void)n;
    for (i = 0; i < SMALL_FILES; i++) {
        small_name(f, i, path);
        if (!DeleteFileW(path)) return FALSE;
    }
    return TRUE;
}

static BOOL w_clear_small(void *c, DWORD n)
{
    if (!w_check(c, n)) return FALSE;
    w_delete_small(c, n);
    return TRUE;
}

static BOOL w_make_small(void *c, DWORD n)
{
    return w_clear_small(c, n) && w_create_small(c, n);
}

/* Bytes that don't squeeze, as the built-in storage of some devices compresses files. */
static void fill_buffer(BYTE *p, DWORD n)
{
    DWORD i, x = 0x12345678;
    for (i = 0; i < n; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        p[i] = (BYTE)(x >> 11);
    }
}

static const char *named(const Volume *v, const char *what)
{
    static char b[48];
    Text t;
    t.text = b;
    t.size = sizeof b;
    t.used = 0;
    add_text(&t, "disk.");
    add_text(&t, v->tag);
    add_text(&t, ".");
    add_text(&t, what);
    return b;
}

static void kilobytes(const char *label, U64 bytes)
{
    add_text(&g_results, label);
    add_number(&g_results, bytes >> 10);
    add_text(&g_results, "K");
}

/* TRUE when the storage is still there and has time left. */
static BOOL usable(const Volume *v, const Files *f, DWORD began)
{
    if (g_stop) return FALSE;
    if (!own_folder(f)) {
        skip(named(v, "rest"), 1, "the storage is gone");
        if (v->path[0]) g_cardLost = TRUE;
        return FALSE;
    }
    if (GetTickCount() - began > VOLUME_MS) {
        skip(named(v, "rest"), 1, "too slow to finish");
        return FALSE;
    }
    return TRUE;
}

/* Some storages refuse unbuffered files. The big file is there from the test before. */
static BOOL opens_unbuffered(const Files *f)
{
    HANDLE h = CreateFileW(f->big, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | f->flags, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(h);
    return TRUE;
}

static void run_volume(const Volume *v, BYTE *buffer)
{
    static const struct { const char *name; Work prepare, work; DWORD piece; BOOL unbuffered; } big[] = {
        { "write.64k", w_delete_big, w_create_big, BIG_PIECE, FALSE },
        { "rewrite.64k", w_check, w_rewrite, BIG_PIECE, FALSE },
        { "read.64k", NULL, w_read, BIG_PIECE, FALSE },
        { "write.4k", w_delete_big, w_create_big, SMALL_PIECE, FALSE },
        { "rewrite.4k", w_check, w_rewrite, SMALL_PIECE, FALSE },
        { "read.4k", NULL, w_read, SMALL_PIECE, FALSE },
        { "write.direct.64k", w_delete_big, w_create_big, BIG_PIECE, TRUE },
        { "read.direct.64k", NULL, w_read, BIG_PIECE, TRUE },
        { "read.direct.4k", NULL, w_read, SMALL_PIECE, TRUE },
    };
    static const struct { const char *name; Work prepare, work; } small[] = {
        { "small.create", w_clear_small, w_create_small },
        { "small.open", NULL, w_open_small },
        { "small.delete", w_make_small, w_delete_small },
    };
    ULARGE_INTEGER free, total, all;
    Files f;
    char with[24];
    DWORD began = GetTickCount(), i;
    Text t;
    if (g_stop) return;
    memset(&f, 0, sizeof f);
    f.buffer = buffer;
    if (!GetDiskFreeSpaceExW(v->path[0] ? v->path : L"\\", &free, &total, &all)) {
        skip(named(v, "all"), 1, "the storage is gone");
        if (v->path[0]) g_cardLost = TRUE;
        return;
    }
    info_begin(named(v, "storage"));
    kilobytes("total=", total.QuadPart);
    kilobytes(" free=", free.QuadPart);
    line_end();
    /* An eighth of the free space at most. */
    f.bytes = MOST_BYTES;
    while (f.bytes > LEAST_BYTES && free.QuadPart / 8 < f.bytes) f.bytes /= 2;
    if (free.QuadPart / 8 < f.bytes) {
        skip(named(v, "all"), 1, "not enough free space");
        return;
    }
    with[0] = 0;
    t.text = with;
    t.size = sizeof with;
    t.used = 0;
    if (f.bytes != MOST_BYTES) {
        add_text(&t, "file=");
        add_number(&t, f.bytes >> 10);
        add_text(&t, "K");
    }
    if (!make_folder(&f, v)) {
        skip(named(v, "all"), 1, "no new folder can be made on it");
        return;
    }
    info_begin(named(v, "folder"));
    add_wide(&g_results, f.folder);
    line_end();
    for (i = 0; i < sizeof big / sizeof big[0] && usable(v, &f, began); i++) {
        f.piece = big[i].piece;
        f.flags = big[i].unbuffered ? FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH : 0;
        if (big[i].unbuffered && !opens_unbuffered(&f)) {
            skip(named(v, big[i].name), 1, "no unbuffered files on this storage");
            continue;
        }
        test_fixed(named(v, big[i].name), 1, "byte", f.bytes, big[i].prepare, big[i].work, &f, with[0] ? with : NULL);
    }
    w_delete_big(&f, 1);
    for (i = 0; i < sizeof small / sizeof small[0] && usable(v, &f, began); i++)
        test_fixed(named(v, small[i].name), 1, "file", SMALL_FILES, small[i].prepare, small[i].work, &f, NULL);
    clean(&f);
}

void run_storage(void)
{
    BYTE *buffer;
    BOOL card = FALSE;
    int i;
    if (g_stop) return;
    buffer = VirtualAlloc(NULL, BIG_PIECE * 2, MEM_COMMIT, PAGE_READWRITE);
    if (!buffer) {
        skip("disk", 1, "not enough free memory");
        return;
    }
    fill_buffer(buffer, BIG_PIECE);
    for (i = 0; i < g_volumeCount; i++) {
        run_volume(&g_volumes[i], buffer);
        if (g_volumes[i].tag[0] == 'c') card = TRUE;
        if (!g_stop) save_results();
    }
    if (!card) skip("disk.card.all", 1, "no card");
    VirtualFree(buffer, 0, MEM_RELEASE);
}
