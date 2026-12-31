/*
 * Files on the built-in flash, the internal disk and each card. Everything is in one FrondBench folder on each and is
 * deleted after, or on the next start if a run was cut off. Only names made here are ever deleted.
 */
#include "bench.h"

#define SMALL_FILES 50
#define BIG_PIECE 65536
#define SMALL_PIECE 4096
#define MOST_BYTES (2 * 1048576)
#define LEAST_BYTES (128 * 1024)
#define VOLUME_US 90000000     /* no new test on a storage that has taken this long */
#define KEEP_FREE (12 * 1048576) /* memory always left to the system */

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
    char folder[PATH_SIZE], big[PATH_SIZE];
    DWORD bytes, piece;
    BYTE *buffer;
    BOOL sync;
} Files;

static void small_name(const Files *f, int n, char *path)
{
    char name[] = "/fb00.tmp";
    name[3] = (char)('0' + n / 10);
    name[4] = (char)('0' + n % 10);
    join(path, f->folder, name);
}

static void set_folder(Files *f, const Volume *v)
{
    join(f->folder, v->path, "/FrondBench");
    join(f->big, f->folder, "/fbtest.tmp");
}

/* Really a folder, so a link by that name is left alone. */
static BOOL is_folder(const char *path)
{
    Stat s;
    return sys_lstat(path, &s) >= 0 && (s.mode & 0170000) == 0040000;
}

/* Removes this program's files, and the folder if nothing else is in it. */
static void clean(const Files *f)
{
    char path[PATH_SIZE];
    int i;
    if (!is_folder(f->folder)) return;
    sys_unlink(f->big);
    for (i = 0; i < SMALL_FILES; i++) {
        small_name(f, i, path);
        sys_unlink(path);
    }
    sys_rmdir(f->folder);
}

void clean_volumes(void)
{
    static Files f;
    int i;
    for (i = 0; i < g_volumeCount; i++) {
        set_folder(&f, &g_volumes[i]);
        clean(&f);
    }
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

static BOOL sync_big(Files *f)
{
    int fd = (int)sys_open(f->big, O_WRONLY | O_NOFOLLOW, 0);
    BOOL ok;
    if (fd < 0) return FALSE;
    ok = sys_fsync(fd) >= 0;
    sys_close(fd);
    return ok;
}

static BOOL w_delete_big(void *c, DWORD n)
{
    Files *f = c;
    (void)n;
    sys_unlink(f->big);
    return TRUE;
}

static BOOL w_sync_big(void *c, DWORD n)
{
    (void)n;
    return sync_big(c);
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

/* Reads a file and does nothing with it. */
static void read_past(const Files *f, const char *path)
{
    int fd = (int)sys_open(path, O_RDONLY, 0);
    if (fd < 0) return;
    while (!g_stop && sys_read(fd, f->buffer + BIG_PIECE, BIG_PIECE) > 0) ;
    sys_close(fd);
}

/*
 * Gets the big file out of the kernel's cache, so that reading it reads the storage. This kernel has no call for that, so
 * most of the free memory is taken, always leaving some to the system, and then big files of the system's are read until
 * they have pushed it out of the rest.
 */
static BOOL w_forget(void *c, DWORD n)
{
    static const char *const others[] = { "lib/libejduet.so.1.1.1", "binlib/hancomsheet.so", "bin/netfront3", "etc/kanwadict" };
    Files *f = c;
    BYTE *taken[48];
    char path[PATH_SIZE];
    int count = 0, i, kept = pages_kept(f);
    (void)n;
    while (kept > 0 && !g_stop && count < 48 && memory_left() > KEEP_FREE + 1048576) {
        DWORD at;
        BYTE *p = big_block(1048576);
        if (!p) break;
        for (at = 0; at < 1048576; at += 4096) p[at] = 1;
        taken[count++] = p;
        kept = pages_kept(f);
    }
    for (i = 0; kept > 0 && !g_stop && i < 8; i++) {
        join(path, "/hdd1/usr/QtPalmtop.rom/", others[i % 4]);
        read_past(f, path);
        kept = pages_kept(f);
    }
    while (count) sys_munmap(taken[--count], 1048576);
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
    w_delete_small(c, n);
    return TRUE;
}

static BOOL w_make_small(void *c, DWORD n)
{
    w_clear_small(c, n);
    return w_create_small(c, n);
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
    if (!is_folder(f->folder) || !mounted(v->point, type, sizeof type)) {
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
        { "rewrite.64k", NULL, w_rewrite, BIG_PIECE, TRUE },
        { "read.64k", w_forget, w_read, BIG_PIECE, TRUE },
        { "write.4k", w_delete_big, w_create_big, SMALL_PIECE, TRUE },
        { "rewrite.4k", NULL, w_rewrite, SMALL_PIECE, TRUE },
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
    set_folder(&f, v);
    f.buffer = buffer;
    if (sys_statfs(v->path, &s) < 0) {
        skip(named(v, "all"), 1, "the storage is gone");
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
    clean(&f);
    sys_mkdir(f.folder, 0755);
    if (!is_folder(f.folder)) {
        skip(named(v, "all"), 1, "can't write to it");
        return;
    }
    for (i = 0; i < sizeof big / sizeof big[0] && usable(v, &f, began); i++) {
        f.piece = big[i].piece;
        f.sync = big[i].sync;
        if (big[i].prepare == w_forget && !w_forget(&f, 1)) {
            skip(named(v, big[i].name), 1, "the file stayed in the system's cache");
            continue;
        }
        test_fixed(named(v, big[i].name), 1, "byte", f.bytes, big[i].prepare, big[i].work, &f, with[0] ? with : NULL);
    }
    sys_unlink(f.big);
    for (i = 0; i < sizeof small / sizeof small[0] && usable(v, &f, began); i++) {
        f.sync = small[i].sync;
        test_fixed(named(v, small[i].name), 1, "file", SMALL_FILES, small[i].prepare, small[i].work, &f, NULL);
    }
    clean(&f);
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
