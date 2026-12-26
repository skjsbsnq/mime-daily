/*
 * caches directory names for case-insensitive Windows path lookup. missing spellings and file creation
 * otherwise require full directory scans: 170 microseconds for 400 names, increasing with directory size.
 *
 * on Linux, drain inotify events before each lookup. the kernel queues a change before its modifying call
 * returns, so this includes changes by the guest and other host programs.
 *
 * without a watch, reuse names only while inode and timestamps match, after the directory has been unchanged
 * for 100 milliseconds. reread if it changes during listing, since host filesystem timestamps advance in
 * millisecond steps.
 */
#include "vmm.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/inotify.h>
#endif

#ifdef __APPLE__
#define ST_MTIME(st) ((st)->st_mtimespec)
#define ST_CTIME(st) ((st)->st_ctimespec)
#else
#define ST_MTIME(st) ((st)->st_mtim)
#define ST_CTIME(st) ((st)->st_ctim)
#endif

#define DIR_NAMES_SLOTS 512
#define DIR_NAMES_MAX_DIRECTORY 200000u /* names in one directory. */
#define DIR_NAMES_MAX_TOTAL 262144u     /* names in all (~15 MiB cap for bounded host RSS). */
#define DIR_NAMES_SETTLE_NS 100000000ll
#define DIR_ARENA_CHUNK 16384u
#define DIR_ID_BUCKETS 1024u
#define DIR_WD_BUCKETS 1024u
#define DIR_SLOT_NONE 0xFFFFu

typedef struct DirName {
    struct DirName *next;
    uint32_t hash;
    char name[];
} DirName;

typedef struct DirArena {
    struct DirArena *next;
    size_t used;
    size_t cap;
    char data[];
} DirArena;

typedef struct DirNames {
    char *path;
    dev_t dev;
    ino_t ino;
    struct timespec mtime, ctime; /* when there is no watch. */
    int watch;                    /* 0 when there is none, as inotify numbers its watches from 1. */
    DirName **table;
    DirArena *arena;
    uint32_t buckets, count, dead;
    uint64_t stamp; /* of the last use, the oldest slot is replaced. */
    uint16_t lru_prev, lru_next;
    uint16_t wd_prev, wd_next;
    bool in_id;
    bool in_wd;
    int wd_key;
} DirNames;

typedef struct DirIdEntry {
    dev_t dev;
    ino_t ino;
    uint16_t slot;
    uint8_t state; /* 0 = empty, 1 = live */
} DirIdEntry;

typedef struct DirWdEntry {
    int wd;
    uint16_t head;
    uint16_t count;
    uint8_t state; /* 0 = empty, 1 = live */
} DirWdEntry;

static DirNames g_slots[DIR_NAMES_SLOTS];
static DirIdEntry g_id_index[DIR_ID_BUCKETS];
static DirWdEntry g_wd_index[DIR_WD_BUCKETS];
static uint16_t g_lru_head = DIR_SLOT_NONE;
static uint16_t g_lru_tail = DIR_SLOT_NONE;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_clock;
static uint32_t g_total; /* names in all the slots. */
#ifdef __linux__
static int g_inotify = -2; /* -2 not made yet, -1 refused. */
#endif

static inline uint32_t id_bucket(dev_t dev, ino_t ino)
{
    uint64_t h = ((uint64_t)dev * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)ino * 0xC2B2AE3D27D4EB4Full);
    return (uint32_t)(h ^ (h >> 32)) & (DIR_ID_BUCKETS - 1);
}

static inline uint32_t wd_bucket(int wd)
{
    uint32_t h = (uint32_t)wd * 2654435761u;
    return (h ^ (h >> 16)) & (DIR_WD_BUCKETS - 1);
}

static uint16_t slot_index(const DirNames *d)
{
    return (uint16_t)(d - g_slots);
}

static void lru_unlink(uint16_t idx)
{
    DirNames *d = &g_slots[idx];
    if (d->lru_prev != DIR_SLOT_NONE)
        g_slots[d->lru_prev].lru_next = d->lru_next;
    else if (g_lru_head == idx)
        g_lru_head = d->lru_next;
    if (d->lru_next != DIR_SLOT_NONE)
        g_slots[d->lru_next].lru_prev = d->lru_prev;
    else if (g_lru_tail == idx)
        g_lru_tail = d->lru_prev;
    d->lru_prev = d->lru_next = DIR_SLOT_NONE;
}

static void lru_push_head(uint16_t idx)
{
    DirNames *d = &g_slots[idx];
    d->lru_prev = DIR_SLOT_NONE;
    d->lru_next = g_lru_head;
    if (g_lru_head != DIR_SLOT_NONE)
        g_slots[g_lru_head].lru_prev = idx;
    else
        g_lru_tail = idx;
    g_lru_head = idx;
}

static void lru_touch(uint16_t idx)
{
    if (g_lru_head == idx)
        return;
    lru_unlink(idx);
    lru_push_head(idx);
}

static void id_insert(uint16_t idx)
{
    DirNames *d = &g_slots[idx];
    uint32_t b = id_bucket(d->dev, d->ino);
    for (uint32_t step = 0; step < DIR_ID_BUCKETS; step++) {
        uint32_t pos = (b + step) & (DIR_ID_BUCKETS - 1);
        if (!g_id_index[pos].state) {
            g_id_index[pos] = (DirIdEntry){.dev = d->dev, .ino = d->ino, .slot = idx, .state = 1};
            d->in_id = true;
            return;
        }
    }
}

static void id_remove(uint16_t idx)
{
    DirNames *d = &g_slots[idx];
    if (!d->in_id)
        return;
    uint32_t b = id_bucket(d->dev, d->ino);
    for (uint32_t step = 0; step < DIR_ID_BUCKETS; step++) {
        uint32_t pos = (b + step) & (DIR_ID_BUCKETS - 1);
        if (!g_id_index[pos].state)
            break;
        if (g_id_index[pos].slot == idx) {
            /* backward-shift deletion to avoid tombstones. */
            uint32_t hole = pos;
            for (uint32_t next = (hole + 1) & (DIR_ID_BUCKETS - 1); g_id_index[next].state;
                 next = (next + 1) & (DIR_ID_BUCKETS - 1)) {
                uint32_t home = id_bucket(g_id_index[next].dev, g_id_index[next].ino);
                uint32_t dist_next = (next - home) & (DIR_ID_BUCKETS - 1);
                uint32_t dist_hole = (hole - home) & (DIR_ID_BUCKETS - 1);
                if (dist_hole < dist_next) {
                    g_id_index[hole] = g_id_index[next];
                    hole = next;
                }
            }
            g_id_index[hole].state = 0;
            d->in_id = false;
            return;
        }
    }
    d->in_id = false;
}

static DirNames *id_find(dev_t dev, ino_t ino, const char *dir)
{
    uint32_t b = id_bucket(dev, ino);
    for (uint32_t step = 0; step < DIR_ID_BUCKETS; step++) {
        uint32_t pos = (b + step) & (DIR_ID_BUCKETS - 1);
        if (!g_id_index[pos].state)
            return nullptr;
        if (g_id_index[pos].dev == dev && g_id_index[pos].ino == ino) {
            DirNames *d = &g_slots[g_id_index[pos].slot];
            if (d->path && !strcmp(d->path, dir))
                return d;
        }
    }
    return nullptr;
}

static DirWdEntry *wd_find_entry(int wd)
{
    if (wd <= 0)
        return nullptr;
    uint32_t b = wd_bucket(wd);
    for (uint32_t step = 0; step < DIR_WD_BUCKETS; step++) {
        uint32_t pos = (b + step) & (DIR_WD_BUCKETS - 1);
        if (!g_wd_index[pos].state)
            return nullptr;
        if (g_wd_index[pos].wd == wd)
            return &g_wd_index[pos];
    }
    return nullptr;
}

static void wd_insert(uint16_t idx, int wd)
{
    if (wd <= 0)
        return;
    DirNames *d = &g_slots[idx];
    uint32_t b = wd_bucket(wd);
    DirWdEntry *we = nullptr;
    for (uint32_t step = 0; step < DIR_WD_BUCKETS; step++) {
        uint32_t pos = (b + step) & (DIR_WD_BUCKETS - 1);
        if (!g_wd_index[pos].state) {
            we = &g_wd_index[pos];
            we->wd = wd;
            we->head = DIR_SLOT_NONE;
            we->count = 0;
            we->state = 1;
            break;
        }
        if (g_wd_index[pos].wd == wd) {
            we = &g_wd_index[pos];
            break;
        }
    }
    if (!we)
        return;
    d->wd_prev = DIR_SLOT_NONE;
    d->wd_next = we->head;
    if (we->head != DIR_SLOT_NONE)
        g_slots[we->head].wd_prev = idx;
    we->head = idx;
    we->count++;
    d->in_wd = true;
    d->wd_key = wd;
}

static bool wd_remove(uint16_t idx)
{
    DirNames *d = &g_slots[idx];
    if (!d->in_wd)
        return false;
    int wd = d->wd_key;
    uint32_t b = wd_bucket(wd);
    uint32_t pos = 0;
    DirWdEntry *we = nullptr;
    for (uint32_t step = 0; step < DIR_WD_BUCKETS; step++) {
        pos = (b + step) & (DIR_WD_BUCKETS - 1);
        if (!g_wd_index[pos].state)
            break;
        if (g_wd_index[pos].wd == wd) {
            we = &g_wd_index[pos];
            break;
        }
    }
    bool shared = false;
    if (we) {
        if (d->wd_prev != DIR_SLOT_NONE)
            g_slots[d->wd_prev].wd_next = d->wd_next;
        else if (we->head == idx)
            we->head = d->wd_next;
        if (d->wd_next != DIR_SLOT_NONE)
            g_slots[d->wd_next].wd_prev = d->wd_prev;
        if (we->count > 0)
            we->count--;
        shared = we->count > 0;
        if (!we->count) {
            uint32_t hole = pos;
            for (uint32_t next = (hole + 1) & (DIR_WD_BUCKETS - 1); g_wd_index[next].state;
                 next = (next + 1) & (DIR_WD_BUCKETS - 1)) {
                uint32_t home = wd_bucket(g_wd_index[next].wd);
                uint32_t dist_next = (next - home) & (DIR_WD_BUCKETS - 1);
                uint32_t dist_hole = (hole - home) & (DIR_WD_BUCKETS - 1);
                if (dist_hole < dist_next) {
                    g_wd_index[hole] = g_wd_index[next];
                    hole = next;
                }
            }
            g_wd_index[hole].state = 0;
        }
    }
    d->wd_prev = d->wd_next = DIR_SLOT_NONE;
    d->in_wd = false;
    d->wd_key = 0;
    return shared;
}

/* uppercases UTF-16 units for Windows name comparisons: ASCII, Latin-1 and Cyrillic. */
static uint16_t upcase(uint16_t c)
{
    if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x430 && c <= 0x44F))
        return c - 0x20;
    if (c == 0xFF)
        return 0x178;
    if (c >= 0x450 && c <= 0x45F)
        return c - 0x50;
    return c;
}

bool mime_names_same(const char *a, const char *b)
{
    /* compare ASCII directly to avoid repeated UTF-16 conversion during scans. */
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (;; x++, y++) {
        if (*x >= 0x80 || *y >= 0x80)
            break;
        unsigned cx = *x >= 'a' && *x <= 'z' ? *x - 32u : *x, cy = *y >= 'a' && *y <= 'z' ? *y - 32u : *y;
        if (cx != cy)
            return false;
        if (!cx)
            return true;
    }
    uint16_t wa[256], wb[256];
    size_t na = mime_utf8_to_utf16(wa, MIME_ARRAY_COUNT(wa), a), nb = mime_utf8_to_utf16(wb, MIME_ARRAY_COUNT(wb), b);
    if (na != nb)
        return false;
    for (size_t i = 0; i < na; i++) {
        if (upcase(wa[i]) != upcase(wb[i]))
            return false;
    }
    return true;
}

/* case-insensitive name hash. */
static uint32_t fold_hash(const char *name)
{
    uint32_t h = 2166136261u;
    const unsigned char *p = (const unsigned char *)name;
    for (; *p && *p < 0x80; p++)
        h = (h ^ (*p >= 'a' && *p <= 'z' ? *p - 32u : *p)) * 16777619u;
    if (*p) {
        uint16_t wide[256];
        size_t n = mime_utf8_to_utf16(wide, MIME_ARRAY_COUNT(wide), (const char *)p);
        for (size_t i = 0; i < n; i++)
            h = (h ^ upcase(wide[i])) * 16777619u;
    }
    return h;
}

static bool same_time(struct timespec a, struct timespec b)
{
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

/* requires a sufficiently old modification time before trusting an unwatched listing. */
static bool directory_settled(const struct stat *st)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    int64_t nanoseconds = (int64_t)now.tv_sec * 1000000000ll + now.tv_nsec;
    int64_t changed = MIME_MAX((int64_t)ST_MTIME(st).tv_sec * 1000000000ll + ST_MTIME(st).tv_nsec,
                               (int64_t)ST_CTIME(st).tv_sec * 1000000000ll + ST_CTIME(st).tv_nsec);
    return nanoseconds - changed > DIR_NAMES_SETTLE_NS;
}

static void *arena_alloc(DirNames *d, size_t bytes)
{
    size_t aligned = (bytes + 7u) & ~(size_t)7u;
    DirArena *a = d->arena;
    if (!a || a->cap - a->used < aligned) {
        size_t cap = aligned > DIR_ARENA_CHUNK ? aligned : DIR_ARENA_CHUNK;
        a = malloc(sizeof(*a) + cap);
        if (!a)
            return nullptr;
        a->next = d->arena;
        a->used = 0;
        a->cap = cap;
        d->arena = a;
    }
    void *p = a->data + a->used;
    a->used += aligned;
    return p;
}

static bool slot_add(DirNames *d, const char *name, bool live)
{
    size_t length = strlen(name);
    if (length > 255)
        return false;
    uint32_t hash = fold_hash(name);
    if (d->buckets) {
        for (DirName *n = d->table[hash & (d->buckets - 1)]; n; n = n->next) {
            if (n->hash == hash && !strcmp(n->name, name))
                return true;
        }
    }
    /* Scans can evict an older slot. Live updates must preserve the watch traversal. */
    if (d->count >= DIR_NAMES_MAX_DIRECTORY || (live && g_total >= DIR_NAMES_MAX_TOTAL))
        return false;
    if (!d->buckets || d->count >= d->buckets / 2) {
        uint32_t buckets = d->buckets ? d->buckets * 2 : 256;
        DirName **table = calloc(buckets, sizeof(*table));
        if (!table)
            return false;
        for (uint32_t b = 0; b < d->buckets; b++) {
            for (DirName *n = d->table[b]; n;) {
                DirName *next = n->next;
                n->next = table[n->hash & (buckets - 1)];
                table[n->hash & (buckets - 1)] = n;
                n = next;
            }
        }
        free(d->table);
        d->table = table;
        d->buckets = buckets;
    }
    DirName *n = arena_alloc(d, sizeof(*n) + length + 1);
    if (!n)
        return false;
    n->hash = hash;
    memcpy(n->name, name, length + 1);
    n->next = d->table[hash & (d->buckets - 1)];
    d->table[hash & (d->buckets - 1)] = n;
    d->count++;
    g_total++;
    return true;
}

#ifdef __linux__
static void slot_remove(DirNames *d, const char *name)
{
    if (!d->buckets)
        return;
    uint32_t hash = fold_hash(name);
    for (DirName **link = &d->table[hash & (d->buckets - 1)]; *link; link = &(*link)->next) {
        if ((*link)->hash == hash && !strcmp((*link)->name, name)) {
            DirName *gone = *link;
            *link = gone->next;
            d->count--;
            d->dead++;
            g_total--;
            return;
        }
    }
}

#endif

/* finds the directory entry matching the component without case. */
static bool slot_find(const DirNames *d, const char *component, char *spelling)
{
    if (!d->buckets)
        return false;
    uint32_t hash = fold_hash(component);
    for (DirName *n = d->table[hash & (d->buckets - 1)]; n; n = n->next) {
        if (n->hash == hash && mime_names_same(n->name, component)) {
            memcpy(spelling, n->name, strlen(n->name) + 1);
            return true;
        }
    }
    return false;
}

/* releases a slot and its watch unless another slot shares it. */
static void slot_free(DirNames *d)
{
    uint16_t idx = slot_index(d);
    bool shared = wd_remove(idx);
#ifdef __linux__
    if (d->watch > 0 && !shared)
        inotify_rm_watch(g_inotify, d->watch);
#else
    (void)shared;
#endif
    id_remove(idx);
    lru_unlink(idx);
    for (DirArena *a = d->arena; a;) {
        DirArena *next = a->next;
        free(a);
        a = next;
    }
    free(d->table);
    free(d->path);
    g_total -= d->count;
    memset(d, 0, sizeof(*d));
    d->lru_prev = d->lru_next = DIR_SLOT_NONE;
    d->wd_prev = d->wd_next = DIR_SLOT_NONE;
}

#ifdef __linux__
/* applies the changes the host's kernel has queued, with the lock held. */
static void drain(void)
{
    if (g_inotify < 0)
        return;
    char buffer[16384] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t n;
    while ((n = read(g_inotify, buffer, sizeof(buffer))) > 0) {
        for (char *at = buffer; at < buffer + n;) {
            struct inotify_event *e = (struct inotify_event *)at;
            at += sizeof(*e) + e->len;
            if (e->mask & IN_Q_OVERFLOW) {
                while (g_lru_head != DIR_SLOT_NONE) {
                    DirNames *d = &g_slots[g_lru_head];
                    d->watch = 0;
                    slot_free(d);
                }
                continue;
            }
            DirWdEntry *we = wd_find_entry(e->wd);
            if (!we)
                continue;
            uint16_t idx = we->head;
            while (idx != DIR_SLOT_NONE) {
                DirNames *d = &g_slots[idx];
                uint16_t next = d->wd_next;
                if (e->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT)) {
                    /* discard names and the ended watch when the directory is removed or moved. */
                    if (e->mask & IN_IGNORED)
                        d->watch = 0;
                    slot_free(d);
                } else if ((e->mask & (IN_CREATE | IN_MOVED_TO)) && e->len) {
                    if (!slot_add(d, e->name, true))
                        slot_free(d);
                } else if ((e->mask & (IN_DELETE | IN_MOVED_FROM)) && e->len) {
                    slot_remove(d, e->name);
                    if (d->dead > 1024 && d->dead > d->count)
                        slot_free(d);
                }
                idx = next;
            }
        }
    }
}
#endif

static DIR *open_directory(const char *path)
{
    int fd = -1;
#ifdef O_NOATIME
    fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOATIME);
#endif
    if (fd < 0)
        fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = fd < 0 ? nullptr : fdopendir(fd);
    if (fd >= 0 && !dir)
        close(fd);
    return dir;
}

/* reuse the directory slot, then a free slot, then the least recently used slot. */
static DirNames *slot_for(const char *dir, dev_t dev, ino_t ino)
{
    DirNames *hit = id_find(dev, ino, dir);
    if (hit) {
        slot_free(hit);
        return hit;
    }
    for (int i = 0; i < DIR_NAMES_SLOTS; i++) {
        if (!g_slots[i].path) {
            g_slots[i].lru_prev = g_slots[i].lru_next = DIR_SLOT_NONE;
            g_slots[i].wd_prev = g_slots[i].wd_next = DIR_SLOT_NONE;
            return &g_slots[i];
        }
    }
    DirNames *pick = g_lru_tail != DIR_SLOT_NONE ? &g_slots[g_lru_tail] : &g_slots[0];
    if (pick->path)
        slot_free(pick);
    return pick;
}

/* the least recently used slot, other than keep. */
static DirNames *oldest_slot(const DirNames *keep)
{
    for (uint16_t idx = g_lru_tail; idx != DIR_SLOT_NONE; idx = g_slots[idx].lru_prev) {
        if (g_slots[idx].path && &g_slots[idx] != keep)
            return &g_slots[idx];
    }
    return nullptr;
}

bool mime_dir_spelling(const char *dir, const char *component, char *spelling, bool *known)
{
    *known = false;
    struct stat st;
    if (stat(dir, &st) != 0)
        return false;
    pthread_mutex_lock(&g_lock);
#ifdef __linux__
    if (g_inotify == -2) {
        g_inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (g_inotify < 0)
            g_inotify = -1;
    }
    drain();
#endif
    DirNames *hit = id_find(st.st_dev, st.st_ino, dir);
    if (hit) {
        if (hit->watch > 0 || (same_time(hit->mtime, ST_MTIME(&st)) && same_time(hit->ctime, ST_CTIME(&st)) && directory_settled(&st))) {
            hit->stamp = ++g_clock;
            lru_touch(slot_index(hit));
            bool found = slot_find(hit, component, spelling);
            pthread_mutex_unlock(&g_lock);
            *known = true;
            return found;
        }
    }

    /*
     * install the watch before reading an uncached directory, then apply queued changes over the listing.
     * duplicate additions and removals are harmless. hold the lock so no other thread drains events before
     * this slot exists.
     */
    DirNames *d = slot_for(dir, st.st_dev, st.st_ino);
    uint16_t idx = slot_index(d);
    d->path = strdup(dir);
    d->dev = st.st_dev;
    d->ino = st.st_ino;
    d->mtime = ST_MTIME(&st);
    d->ctime = ST_CTIME(&st);
    d->stamp = ++g_clock;
    id_insert(idx);
    lru_push_head(idx);
#ifdef __linux__
    if (g_inotify >= 0)
        d->watch = inotify_add_watch(g_inotify, dir, IN_ONLYDIR | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                                                          IN_DELETE_SELF | IN_MOVE_SELF);
    if (d->watch < 0)
        d->watch = 0;
    if (d->watch > 0)
        wd_insert(idx, d->watch);
#endif
    bool complete = d->path && (d->watch > 0 || directory_settled(&st));
    DIR *handle = complete ? open_directory(dir) : nullptr;
    complete = handle != nullptr;
    struct dirent *e;
    while (complete && (e = readdir(handle))) {
        if (!slot_add(d, e->d_name, false)) {
            complete = false;
            break;
        }
        while (g_total > DIR_NAMES_MAX_TOTAL) {
            DirNames *old = oldest_slot(d);
            if (!old) {
                complete = false;
                break;
            }
            slot_free(old);
        }
    }
    if (handle)
        closedir(handle);
    struct stat after;
    if (complete && d->watch <= 0 &&
        (stat(dir, &after) != 0 || after.st_ino != st.st_ino || !same_time(ST_MTIME(&after), ST_MTIME(&st)) ||
         !same_time(ST_CTIME(&after), ST_CTIME(&st))))
        complete = false;
    if (!complete) {
        slot_free(d);
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    *known = true;
    bool found = slot_find(d, component, spelling);
    pthread_mutex_unlock(&g_lock);
    return found;
}
