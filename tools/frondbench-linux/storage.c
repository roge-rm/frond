/*
 * Files on the built-in flash, the internal disk and each card. Everything is in one new FrondBench folder on each, with a
 * mark in it, and is deleted after, or on the next start if a run was cut off. A folder without the mark is left alone.
 */
#include "bench.h"

#define SMALL_FILES 50
#define BIG_PIECE 65536
#define SMALL_PIECE 4096
#define MOST_BYTES (2 * 1048576)
#define LEAST_BYTES (128 * 1024)
#define VOLUME_US 90000000     /* no new test on a storage that has taken this long */
#define HOLE_BYTES (64 * 1048576) /* more than the memory of these models */
#define FOLDERS 5
#define MARK "FrondBench made this folder and deletes it.\n"

Volume g_volumes[MAX_VOLUMES];
int g_volumeCount;
BOOL g_cardLost;

/* The kind of file system on a mount point, or FALSE when nothing is mounted there. */
static BOOL mounted(const char *point, char *type, int size)
{
    static char b[4096];
    const char *p = b;
    int n = length(point), i;
    read_file("/proc/mounts", b, sizeof b);
    while (*p) {
        while (*p && *p != ' ' && *p != '\n') p++;
        if (*p == ' ') p++;
        if (starts(p, point) && p[n] == ' ') {
            for (p += n + 1, i = 0; *p && *p != ' ' && *p != '\n' && i < size - 1; i++) type[i] = *p++;
            type[i] = 0;
            return TRUE;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return FALSE;
}

static void add_volume(const char *point, const char *folder, const char *tag)
{
    Volume *v = &g_volumes[g_volumeCount];
    Text t;
    if (g_volumeCount == MAX_VOLUMES || !mounted(point, v->type, sizeof v->type)) return;
    v->point = point;
    join(v->path, folder, "");
    text_begin(&t, v->tag, sizeof v->tag);
    add_text(&t, tag);
    g_volumeCount++;
}

/* A card's folder is a link to where the card is mounted on most models. */
static void add_card(const char *linked, const char *folder, const char *tag)
{
    char type[16];
    add_volume(mounted(linked, type, sizeof type) ? linked : folder, folder, tag);
}

/* The home folder on the flash, the part of the internal disk that holds documents, the SD card and the CF card. */
void find_volumes(void)
{
    const char *home = environment("HOME");
    g_volumeCount = 0;
    add_volume("/home", starts(home, "/home/") ? home : "/home/zaurus", "flash");
    add_volume("/hdd3", "/hdd3", "hdd");
    add_card("/usr/mnt.rom/card", "/mnt/card", "card");
    add_card("/usr/mnt.rom/cf", "/mnt/cf", "cf");
}

typedef struct {
    char folder[PATH_SIZE], big[PATH_SIZE], mark[PATH_SIZE], hole[PATH_SIZE];
    DWORD bytes, piece;
    BYTE *buffer;
    BOOL sync;
} Files;

/* The folder on the flash that has the empty file w_forget reads. */
static Files g_home;

static void small_name(const Files *f, int n, char *path)
{
    char name[] = "/fb00.tmp";
    name[3] = (char)('0' + n / 10);
    name[4] = (char)('0' + n % 10);
    join(path, f->folder, name);
}

/* FrondBench, FrondBench-2 and so on. */
static void set_folder(Files *f, const Volume *v, int n)
{
    char name[] = "/FrondBench-1";
    if (n) name[12] = (char)('1' + n);
    else name[11] = 0;
    join(f->folder, v->path, name);
    join(f->big, f->folder, "/fbtest.tmp");
    join(f->mark, f->folder, "/fbmark.tmp");
    join(f->hole, f->folder, "/fbhole.tmp");
}

/* Really a folder, so a link by that name is left alone. */
static BOOL is_folder(const char *path)
{
    Stat s;
    return sys_lstat(path, &s) >= 0 && (s.mode & 0170000) == 0040000;
}

/* Whether it's a folder with the mark in it that is put there when one is made here. */
static BOOL own_folder(const Files *f)
{
    char b[sizeof MARK + 1];
    long n;
    int fd;
    if (!is_folder(f->folder) || (fd = (int)sys_open(f->mark, O_RDONLY | O_NOFOLLOW, 0)) < 0) return FALSE;
    n = sys_read(fd, b, sizeof b - 1);
    sys_close(fd);
    if (n != sizeof MARK - 1) return FALSE;
    b[n] = 0;
    return same(b, MARK);
}

/* Removes this program's files, then the mark, and the folder if nothing else is in it. */
static void clean(const Files *f)
{
    char path[PATH_SIZE];
    int i;
    if (!own_folder(f)) return;
    sys_unlink(f->big);
    sys_unlink(f->hole);
    for (i = 0; i < SMALL_FILES; i++) {
        small_name(f, i, path);
        sys_unlink(path);
    }
    sys_unlink(f->mark);
    sys_rmdir(f->folder);
}

static void clean_volume(Files *f, const Volume *v)
{
    int n;
    for (n = 0; n < FOLDERS; n++) {
        set_folder(f, v, n);
        clean(f);
    }
}

void clean_volumes(void)
{
    static Files f;
    int i;
    for (i = 0; i < g_volumeCount; i++) clean_volume(&f, &g_volumes[i]);
}

/* Sets the first name nothing has yet. */
static BOOL free_folder(Files *f, const Volume *v)
{
    Stat s;
    int n;
    for (n = 0; n < FOLDERS; n++) {
        set_folder(f, v, n);
        if (sys_lstat(f->folder, &s) == -ENOENT) return TRUE;
    }
    return FALSE;
}

/* Reads or writes all of the bytes. */
static BOOL whole(int fd, BYTE *p, DWORD n, BOOL out)
{
    while (n) {
        long r = out ? sys_write(fd, p, n) : sys_read(fd, p, n);
        if (r == -EINTR) continue;
        if (r <= 0) return FALSE;
        p += r;
        n -= (DWORD)r;
    }
    return TRUE;
}

/* Makes the folder and marks it. FALSE when it can't, or when there is one by now. */
static BOOL make_folder(const Files *f)
{
    BOOL ok;
    int fd;
    if (sys_mkdir(f->folder, 0755) < 0) return FALSE;
    fd = (int)sys_open(f->mark, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd >= 0) {
        ok = whole(fd, (BYTE *)MARK, sizeof MARK - 1, TRUE) && sys_fsync(fd) >= 0;
        if (sys_close(fd) >= 0 && ok) return TRUE;
        sys_unlink(f->mark);
    }
    sys_rmdir(f->folder);
    return FALSE;
}

static BOOL sync_big(Files *f)
{
    int fd = (int)sys_open(f->big, O_WRONLY | O_NOFOLLOW, 0);
    BOOL ok;
    if (fd < 0) return FALSE;
    ok = sys_fsync(fd) >= 0;
    sys_close(fd);
    return ok;
}

/* Before every test that writes over or deletes files, as the card can have been changed for another one. */
static BOOL w_own(void *c, DWORD n)
{
    (void)n;
    return own_folder(c);
}

static BOOL w_delete_big(void *c, DWORD n)
{
    Files *f = c;
    if (!w_own(c, n)) return FALSE;
    sys_unlink(f->big);
    return TRUE;
}

static BOOL w_sync_big(void *c, DWORD n)
{
    return w_own(c, n) && sync_big(c);
}

static BOOL write_big(Files *f, int how)
{
    DWORD at;
    BOOL ok = TRUE;
    int fd = (int)sys_open(f->big, O_WRONLY | O_NOFOLLOW | how, 0644);
    if (fd < 0) return FALSE;
    for (at = 0; ok && at < f->bytes && !g_stop; at += f->piece) ok = whole(fd, f->buffer + at % BIG_PIECE, f->piece, TRUE);
    if (ok && f->sync) ok = sys_fsync(fd) >= 0;
    return sys_close(fd) >= 0 && ok;
}

static BOOL w_create_big(void *c, DWORD n)
{
    (void)n;
    return write_big(c, O_CREAT | O_EXCL);
}

static BOOL w_rewrite(void *c, DWORD n)
{
    (void)n;
    return write_big(c, 0);
}

static BOOL w_read(void *c, DWORD n)
{
    Files *f = c;
    DWORD at;
    BOOL ok = TRUE;
    int fd = (int)sys_open(f->big, O_RDONLY, 0);
    (void)n;
    if (fd < 0) return FALSE;
    for (at = 0; ok && at < f->bytes && !g_stop; at += f->piece) ok = whole(fd, f->buffer + BIG_PIECE, f->piece, FALSE);
    sys_close(fd);
    return ok;
}

/* How many pages of the big file the kernel has in memory, or -1. */
static int pages_kept(const Files *f)
{
    static BYTE pages[MOST_BYTES / 4096];
    int fd = (int)sys_open(f->big, O_RDONLY, 0), kept = -1;
    BYTE *p;
    if (fd < 0) return -1;
    p = sys_mmap(f->bytes, PROT_READ, MAP_SHARED, fd);
    sys_close(fd);
    if (FAILED(p)) return -1;
    if (sys_mincore(p, f->bytes, pages) >= 0) {
        DWORD i;
        for (i = 0, kept = 0; i < f->bytes / 4096; i++) kept += pages[i] & 1;
    }
    sys_munmap(p, f->bytes);
    return kept;
}

/* An empty file of HOLE_BYTES on the flash. Its system keeps the length only, so nothing is written for the rest. */
static void make_hole(const Files *f)
{
    int fd = (int)sys_open(f->hole, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd < 0) return;
    sys_ftruncate(fd, HOLE_BYTES);
    sys_close(fd);
}

/*
 * Gets the big file out of the kernel's cache, so that reading it reads the storage. This kernel has no call for that, so
 * the empty file is read until it has pushed the big one out. No memory is taken for it: the kernel drops those pages
 * again as soon as another program needs room.
 */
static BOOL w_forget(void *c, DWORD n)
{
    Files *f = c;
    int fd, pass, kept = pages_kept(f);
    (void)n;
    if (!kept) return TRUE;
    fd = (int)sys_open(g_home.hole, O_RDONLY | O_NOFOLLOW, 0);
    if (fd < 0) return FALSE;
    for (pass = 0; kept > 0 && !g_stop && pass < 3; pass++) {
        DWORD at;
        sys_rewind(fd);
        for (at = 0; kept > 0 && !g_stop && at < HOLE_BYTES; at += BIG_PIECE) {
            if (sys_read(fd, f->buffer + BIG_PIECE, BIG_PIECE) <= 0) break;
            if (!(at & 0x1fffff)) kept = pages_kept(f);
        }
        kept = pages_kept(f);
    }
    sys_close(fd);
    return kept == 0;
}

static BOOL w_create_small(void *c, DWORD n)
{
    Files *f = c;
    char path[PATH_SIZE];
    int i;
    (void)n;
    for (i = 0; i < SMALL_FILES && !g_stop; i++) {
        int fd;
        BOOL ok;
        small_name(f, i, path);
        fd = (int)sys_open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        if (fd < 0) return FALSE;
        ok = whole(fd, f->buffer, 1024, TRUE);
        if (f->sync) ok = ok && sys_fsync(fd) >= 0;
        sys_close(fd);
        if (!ok) return FALSE;
    }
    return TRUE;
}

static BOOL w_open_small(void *c, DWORD n)
{
    Files *f = c;
    char path[PATH_SIZE];
    int i;
    (void)n;
    for (i = 0; i < SMALL_FILES && !g_stop; i++) {
        int fd;
        BOOL ok;
        small_name(f, i, path);
        fd = (int)sys_open(path, O_RDONLY, 0);
        if (fd < 0) return FALSE;
        ok = whole(fd, f->buffer + BIG_PIECE, 1024, FALSE);
        sys_close(fd);
        if (!ok) return FALSE;
    }
    return TRUE;
}

static BOOL w_delete_small(void *c, DWORD n)
{
    Files *f = c;
    char path[PATH_SIZE];
    BOOL ok = TRUE;
    int i;
    (void)n;
    for (i = 0; i < SMALL_FILES; i++) {
        small_name(f, i, path);
        if (sys_unlink(path) < 0) ok = FALSE;
    }
    return ok;
}

static BOOL w_clear_small(void *c, DWORD n)
{
    if (!w_own(c, n)) return FALSE;
    w_delete_small(c, n);
    return TRUE;
}

static BOOL w_make_small(void *c, DWORD n)
{
    return w_clear_small(c, n) && w_create_small(c, n);
}

/* Bytes that don't squeeze, as the flash's file system compresses files. */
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
    text_begin(&t, b, sizeof b);
    add_text(&t, "disk.");
    add_text(&t, v->tag);
    add_text(&t, ".");
    add_text(&t, what);
    return b;
}

/* TRUE when the storage is still there and has time left. */
static BOOL usable(const Volume *v, const Files *f, U64 began)
{
    char type[16];
    if (g_stop) return FALSE;
    if (!own_folder(f) || !mounted(v->point, type, sizeof type)) {
        skip(named(v, "rest"), 1, "the storage is gone");
        if (v->tag[0] == 'c') g_cardLost = TRUE;
        return FALSE;
    }
    if (now_us() - began > VOLUME_US) {
        skip(named(v, "rest"), 1, "too slow to finish");
        return FALSE;
    }
    return TRUE;
}

static void run_volume(const Volume *v, BYTE *buffer)
{
    static const struct { const char *name; Work prepare, work; DWORD piece; BOOL sync; } big[] = {
        { "write.64k", w_delete_big, w_create_big, BIG_PIECE, TRUE },
        { "rewrite.64k", w_own, w_rewrite, BIG_PIECE, TRUE },
        { "read.64k", w_forget, w_read, BIG_PIECE, TRUE },
        { "write.4k", w_delete_big, w_create_big, SMALL_PIECE, TRUE },
        { "rewrite.4k", w_own, w_rewrite, SMALL_PIECE, TRUE },
        { "read.4k", w_forget, w_read, SMALL_PIECE, TRUE },
        { "read.cached.64k", NULL, w_read, BIG_PIECE, TRUE },
        { "rewrite.cached.64k", w_sync_big, w_rewrite, BIG_PIECE, FALSE },
    };
    static const struct { const char *name; Work prepare, work; BOOL sync; } small[] = {
        { "small.create", w_clear_small, w_create_small, FALSE },
        { "small.open", NULL, w_open_small, FALSE },
        { "small.delete", w_make_small, w_delete_small, FALSE },
        { "small.create.sync", w_clear_small, w_create_small, TRUE },
    };
    static Files f;
    StatFs s;
    U64 began = now_us(), room;
    char with[24];
    Text t;
    DWORD i;
    if (g_stop) return;
    f.buffer = buffer;
    if (sys_statfs(v->path, &s) < 0) {
        skip(named(v, "all"), 1, "the storage is gone");
        return;
    }
    clean_volume(&f, v);
    if (!free_folder(&f, v)) {
        skip(named(v, "all"), 1, "other folders have the names FrondBench to FrondBench-5");
        return;
    }
    room = (U64)(DWORD)s.available * (DWORD)s.block;
    info_begin(named(v, "storage"));
    add_text(&g_results, "total=");
    add_number(&g_results, (U64)(DWORD)s.blocks * (DWORD)s.block >> 10);
    add_text(&g_results, "K free=");
    add_number(&g_results, room >> 10);
    add_text(&g_results, "K system=");
    add_clean(&g_results, v->type);
    add_text(&g_results, " folder=");
    add_clean(&g_results, f.folder);
    line_end();
    /* An eighth of the free space at most. */
    f.bytes = MOST_BYTES;
    while (f.bytes > LEAST_BYTES && room / 8 < f.bytes) f.bytes /= 2;
    if (room / 8 < f.bytes) {
        skip(named(v, "all"), 1, "not enough free space");
        return;
    }
    text_begin(&t, with, sizeof with);
    if (f.bytes != MOST_BYTES) {
        add_text(&t, "file=");
        add_number(&t, f.bytes >> 10);
        add_text(&t, "K");
    }
    if (!make_folder(&f)) {
        skip(named(v, "all"), 1, "no new folder can be made on it");
        return;
    }
    /* Only a file system that can hold an empty file without writing it out. */
    if (starts(g_volumes[0].type, "jffs2")) {
        BOOL made = v == &g_volumes[0];
        if (made) memcpy(&g_home, &f, sizeof f);
        else made = free_folder(&g_home, &g_volumes[0]) && make_folder(&g_home);
        if (made) make_hole(&g_home);
    }
    for (i = 0; i < sizeof big / sizeof big[0] && usable(v, &f, began); i++) {
        f.piece = big[i].piece;
        f.sync = big[i].sync;
        if (big[i].prepare == w_forget && !w_forget(&f, 1)) {
            skip(named(v, big[i].name), 1, "can't get the file out of the system's cache");
            continue;
        }
        test_fixed(named(v, big[i].name), 1, "byte", f.bytes, big[i].prepare, big[i].work, &f, with[0] ? with : NULL);
    }
    w_delete_big(&f, 1);
    for (i = 0; i < sizeof small / sizeof small[0] && usable(v, &f, began); i++) {
        f.sync = small[i].sync;
        test_fixed(named(v, small[i].name), 1, "file", SMALL_FILES, small[i].prepare, small[i].work, &f, NULL);
    }
    clean(&f);
    clean(&g_home);
}

void run_storage(void)
{
    BYTE *buffer;
    BOOL card = FALSE;
    int i;
    if (g_stop) return;
    buffer = big_block(BIG_PIECE * 2);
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
    sys_munmap(buffer, BIG_PIECE * 2);
}
