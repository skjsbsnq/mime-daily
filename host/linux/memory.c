/*
 * watches the memory of the host and asks the guest to give pages back when it runs short. the guest already hands
 * free pages to the host as it frees them with MIME_HC_MEM_REPORT. this is for the memory it keeps because it is cheap to
 * keep: file windows the host maps into the process, pages in the processors' caches, the cache of the file system.
 *
 * the host is short when MemAvailable falls below a share of its memory or the kernel's own stall figures for memory
 * the pressure stall information say tasks wait for it. leaving a level takes a margin, so a host that sits on the line
 * does not make the guest trim twice a second.
 *   MIME_MEMORY_LOW_MB  MemAvailable under which the host is short, in megabytes; half of it is critical. for tests.
 *   MIME_MEMORY_LOW_FILE  a file holding that number, read every second, so a test can make the host short while it runs.
 *
 * the guest sees all of the host's memory, but a page it has not written yet costs the host nothing, so before it starts
 * on a host memory block it asks for it with MIME_HC_MEM_GRANT. a grant never takes MemAvailable below a floor left for
 * the desktop: past it the guest's allocations and commits fail as they would on a Windows machine out of memory, and
 * the host never has to kill for the guest. half of the usable swap counts too, the way windows counts its page file:
 * the guest's memory is plain process memory the kernel may swap out, and the half leaves room for a zram swap's own
 * pages and for the desktop's.
 */
#include "../rom.h"
#include "../vmm/vmm.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

uint64_t mime_window_file_size(MimeVm *vm); /* linux/vram.c */

#define POLL_MS 1000
#define QUIET_POLL_MS 3000
#define REPEAT_MS 4000 /* a host that stays short is asked again this often. */

typedef struct HostMemory {
    uint64_t total_mb, available_mb;
    double some, full; /* avg10 of the memory pressure, percent. */
} HostMemory;

static pthread_mutex_t g_grant_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_meminfo = -1;
static int g_psi_fd = -2;
static uint64_t g_floor;
static uint64_t g_cached_avail;
static uint64_t g_cached_swap;
static uint64_t g_cached_ms;

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/*
 * MemAvailable in bytes, and SwapFree when swap is asked for. the kernel works them out on each read, so they count
 * what the GPU driver and every other program took. g_grant_lock held.
 */
static uint64_t available_bytes_locked(uint64_t *swap, uint64_t *total_out, bool allow_cached)
{
    uint64_t now = now_ms();
    if (allow_cached && !total_out && g_cached_ms && now - g_cached_ms < 250) {
        if (swap)
            *swap = g_cached_swap;
        return g_cached_avail;
    }
    if (g_meminfo < 0)
        g_meminfo = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
    char text[2048];
    ssize_t n = g_meminfo >= 0 ? pread(g_meminfo, text, sizeof(text) - 1, 0) : -1;
    if (n <= 0)
        return 0;
    text[n] = 0;
    unsigned long long total = 0, avail = 0, free_swap = 0;
    const char *t = strstr(text, "MemTotal:");
    const char *a = strstr(text, "MemAvailable:");
    const char *f = strstr(text, "SwapFree:");
    if (t)
        sscanf(t, "MemTotal: %llu kB", &total);
    if (!a || sscanf(a, "MemAvailable: %llu kB", &avail) != 1)
        return 0;
    if (f)
        sscanf(f, "SwapFree: %llu kB", &free_swap);
    if (!g_floor && total)
        g_floor = MIME_MAX(640ull << 20, (uint64_t)total * 1024 / 100 * 6);
    g_cached_avail = (uint64_t)avail * 1024;
    g_cached_swap = (uint64_t)free_swap * 1024;
    g_cached_ms = now;
    if (swap)
        *swap = g_cached_swap;
    if (total_out)
        *total_out = (uint64_t)total * 1024;
    return g_cached_avail;
}

static bool read_host_and_publish(MimeVm *vm, HostMemory *m);

/*
 * a machine started in a cgroup with a memory limit, a systemd scope with MemoryMax= or MemoryHigh= for one, gets no
 * more than its limits leave: what each ancestor with a limit still has, its page cache counted as free since the
 * kernel drops that first. a margin stays for what the host process itself allocates in it.
 */
#define CGROUP_MARGIN (256ull << 20)

typedef struct CgroupLimit {
    int max, high, current, stat;
    int swap_max, swap_high, swap_current;
} CgroupLimit;

typedef struct CgroupLimits {
    size_t count;
    CgroupLimit levels[];
} CgroupLimits;

static CgroupLimits *g_limits;
static bool g_limits_checked;

typedef enum NumberKind {
    NUMBER_ABSENT,
    NUMBER_MAX,
    NUMBER_VALUE,
    NUMBER_ERROR,
} NumberKind;

static bool decimal(const char *text, size_t length, uint64_t *value)
{
    uint64_t n = 0;
    if (!length)
        return false;
    for (size_t i = 0; i < length; i++) {
        unsigned digit = (unsigned)(text[i] - '0');
        if (digit > 9 || n > (UINT64_MAX - digit) / 10)
            return false;
        n = n * 10 + digit;
    }
    *value = n;
    return true;
}

static NumberKind read_number(int fd, uint64_t *value)
{
    *value = UINT64_MAX;
    if (fd < 0)
        return fd == -1 ? NUMBER_ABSENT : NUMBER_ERROR;
    char text[32];
    ssize_t n = pread(fd, text, sizeof(text), 0);
    if (n <= 0 || n == sizeof(text))
        return NUMBER_ERROR;
    if (text[n - 1] == '\n')
        n--;
    if (n == 3 && !memcmp(text, "max", 3))
        return NUMBER_MAX;
    return decimal(text, (size_t)n, value) ? NUMBER_VALUE : NUMBER_ERROR;
}

/* memory.stat is longer than the sample. Only complete, exact lines count. */
static uint64_t read_file_cache(int fd, uint64_t *anon)
{
    char text[512];
    ssize_t n = fd >= 0 ? pread(fd, text, sizeof(text), 0) : -1;
    *anon = 0;
    if (n <= 0)
        return 0;
    uint64_t file = 0;
    const char *end = text + n;
    for (const char *line = text; line < end;) {
        const char *nl = memchr(line, '\n', (size_t)(end - line));
        if (!nl)
            break;
        if (nl - line > 5) {
            size_t length = (size_t)(nl - line) - 5;
            if (!memcmp(line, "anon ", 5))
                decimal(line + 5, length, anon);
            else if (!memcmp(line, "file ", 5))
                decimal(line + 5, length, &file);
        }
        line = nl + 1;
    }
    return file;
}

static void close_limits(CgroupLimits *limits)
{
    if (!limits)
        return;
    for (size_t i = 0; i < limits->count; i++) {
        const CgroupLimit *l = &limits->levels[i];
        int fds[] = {l->max, l->high, l->current, l->stat, l->swap_max, l->swap_high, l->swap_current};
        for (size_t j = 0; j < MIME_ARRAY_COUNT(fds); j++)
            if (fds[j] >= 0)
                close(fds[j]);
    }
    free(limits);
}

/* Only a missing file means no controller. Failed opens of known controls
 * must not look like an unlimited bound. */
static int open_control(int dir, const char *name, bool *exhausted)
{
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC);
    if (fd < 0 && exhausted && (errno == EMFILE || errno == ENFILE))
        *exhausted = true;
    return fd < 0 && errno != ENOENT ? -2 : fd;
}

static CgroupLimits *open_limits(bool *exhausted)
{
    char line[PATH_MAX + 4];
    FILE *f = fopen("/proc/self/cgroup", "re");
    if (!f) {
        if (exhausted && (errno == EMFILE || errno == ENFILE))
            *exhausted = true;
        return errno == ENOENT ? calloc(1, sizeof(CgroupLimits)) : nullptr;
    }
    char *group = nullptr;
    while (fgets(line, sizeof(line), f)) {
        char *nl = strchr(line, '\n');
        if (!nl) {
            fclose(f);
            return nullptr;
        }
        if (!strncmp(line, "0::", 3)) {
            *nl = 0;
            group = line + 3;
            break;
        }
    }
    bool failed = ferror(f);
    fclose(f);
    if (failed)
        return nullptr;
    if (!group)
        return calloc(1, sizeof(CgroupLimits)); /* no unified hierarchy */
    if (*group != '/' || strstr(group, "/../") || !strcmp(strrchr(group, '/'), "/.."))
        return nullptr;

    /* Size the set for the entire path, including unlimited levels that may
     * change later. Open RAM first so swap-only groups cannot consume its fds. */
    size_t depth = 0;
    for (const char *p = group; *p; p++)
        depth += *p == '/';
    CgroupLimits *limits = calloc(1, sizeof(*limits) + depth * sizeof(CgroupLimit));
    if (!limits)
        return nullptr;
    for (unsigned pass = 0; pass < 2; pass++) {
        char path[sizeof("/sys/fs/cgroup") + PATH_MAX];
        snprintf(path, sizeof(path), "/sys/fs/cgroup%s", group);
        for (size_t i = 0; i < depth; i++) {
            CgroupLimit *l = &limits->levels[i];
            int dir = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (dir < 0 && pass) {
                /* The RAM walk succeeded. A missing swap ancestor denies only
                 * swap credit, including if its directory could not be opened. */
                l->swap_max = -2;
                break;
            }
            if (dir < 0) {
                if (exhausted && (errno == EMFILE || errno == ENFILE))
                    *exhausted = true;
                close_limits(limits);
                return nullptr;
            }
            if (!pass) {
                *l = (CgroupLimit){-1, -1, -1, -1, -1, -1, -1};
                limits->count++;
                l->max = open_control(dir, "memory.max", exhausted);
                l->high = open_control(dir, "memory.high", exhausted);
                if (l->max >= 0 || l->high >= 0) {
                    l->current = open_control(dir, "memory.current", exhausted);
                    l->stat = open_control(dir, "memory.stat", exhausted);
                }
            } else {
                l->swap_max = open_control(dir, "memory.swap.max", nullptr);
                l->swap_high = open_control(dir, "memory.swap.high", nullptr);
                if (l->swap_max >= 0 || l->swap_high >= 0)
                    l->swap_current = open_control(dir, "memory.swap.current", nullptr);
            }
            close(dir);
            if (exhausted && *exhausted) {
                close_limits(limits);
                return nullptr;
            }
            *strrchr(path, '/') = 0;
        }
    }
    return limits;
}

static uint64_t sub(uint64_t a, uint64_t b)
{
    return a > b ? a - b : 0;
}

static uint64_t creditable_swap(uint64_t free_swap)
{
    for (size_t i = 0; i < g_limits->count && free_swap; i++) {
        const CgroupLimit *l = &g_limits->levels[i];
        uint64_t max, high, current;
        NumberKind hard = read_number(l->swap_max, &max), soft = read_number(l->swap_high, &high);
        if (hard == NUMBER_ERROR || soft == NUMBER_ERROR)
            return 0;
        if (hard != NUMBER_VALUE && soft != NUMBER_VALUE)
            continue;
        if (read_number(l->swap_current, &current) != NUMBER_VALUE)
            return 0;
        uint64_t left = sub(MIME_MIN(max, high), current);
        free_swap = MIME_MIN(free_swap, left);
    }
    return free_swap / 2;
}

static uint64_t cgroup_room(uint64_t swap)
{
    uint64_t room = UINT64_MAX;
    for (size_t i = 0; i < g_limits->count && room; i++) {
        const CgroupLimit *l = &g_limits->levels[i];
        if (l->max == -1 && l->high == -1)
            continue;
        uint64_t max, high, current, anon;
        NumberKind hard = read_number(l->max, &max), soft = read_number(l->high, &high);
        if (hard == NUMBER_ERROR || soft == NUMBER_ERROR)
            return 0;
        if (hard != NUMBER_VALUE && soft != NUMBER_VALUE)
            continue;
        if (read_number(l->current, &current) != NUMBER_VALUE)
            return 0;
        uint64_t used = sub(current, read_file_cache(l->stat, &anon));
        uint64_t capacity = MIME_MIN(max, high);
        /* Only pageable memory can reclaim anonymous pages at memory.high.
         * Keep half resident and never raise a hard maximum. */
        if (high < max && swap) {
            uint64_t reclaim = MIME_MIN(swap, anon / 2);
            capacity += MIME_MIN(reclaim, max - high);
        }
        uint64_t left = sub(sub(capacity, used), CGROUP_MARGIN);
        room = MIME_MIN(room, left);
    }
    return room;
}

/* g_grant_lock held. Cache only raw host samples. A failed ancestry walk
 * withholds new grants until the next monitor sample can resolve it. */
static uint64_t available_room(uint64_t avail, uint64_t free_swap, bool pageable)
{
    if (!g_limits_checked) {
        g_limits = open_limits(nullptr);
        g_limits_checked = true;
    }
    if (!g_limits)
        return 0;
    uint64_t swap = pageable ? creditable_swap(free_swap) : 0;
    uint64_t total = avail > UINT64_MAX - swap ? UINT64_MAX : avail + swap;
    uint64_t host = sub(total, g_floor), group = cgroup_room(swap);
    return MIME_MIN(host, group);
}

static uint64_t grantable_sample(MimeVm *vm, uint64_t avail, uint64_t free_swap)
{
    uint64_t room = available_room(avail, free_swap, true);
    uint64_t credit = __atomic_load_n(&vm->shared->memory_credit, __ATOMIC_ACQUIRE);
    return sub(room, credit);
}

static uint64_t grantable(MimeVm *vm, bool allow_cached)
{
    uint64_t swap = 0, avail = available_bytes_locked(&swap, nullptr, allow_cached);
    return grantable_sample(vm, avail, swap);
}

uint64_t mime_memory_grant(MimeVm *vm, uint64_t want)
{
    pthread_mutex_lock(&g_grant_lock);
    uint64_t can = grantable(vm, true);
    if (can < want || can - want < (256ull << 20))
        can = grantable(vm, false);
    uint64_t granted = MIME_MIN(want, can);
    __atomic_store_n(&vm->shared->memory_grantable, can - granted, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_grant_lock);
    return granted;
}

/* memory the GPU driver pins for the guest cannot be swapped out, so swap does not count here. */
uint64_t mime_memory_room(void)
{
    pthread_mutex_lock(&g_grant_lock);
    uint64_t avail = available_bytes_locked(nullptr, nullptr, true);
    if (sub(avail, g_floor) <= (512ull << 20))
        avail = available_bytes_locked(nullptr, nullptr, false);
    avail = available_room(avail, 0, false);
    pthread_mutex_unlock(&g_grant_lock);
    return avail;
}

void mime_memory_publish(MimeVm *vm)
{
    pthread_mutex_lock(&g_grant_lock);
    __atomic_store_n(&vm->shared->memory_grantable, grantable(vm, true), __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_grant_lock);
}

static bool read_host_and_publish(MimeVm *vm, HostMemory *m)
{
    /* Refresh membership and newly available controllers off the grant path. */
    bool exhausted = false;
    CgroupLimits *next = open_limits(&exhausted);
    if (exhausted) {
        /* The partial walk is closed. Keep the old RAM controls usable while
         * retrying, but deny swap credit until the replacement is published. */
        pthread_mutex_lock(&g_grant_lock);
        for (size_t i = 0; g_limits && i < g_limits->count; i++) {
            CgroupLimit *l = &g_limits->levels[i];
            int fds[] = {l->swap_max, l->swap_high, l->swap_current};
            l->swap_max = l->swap_high = l->swap_current = -2;
            for (size_t j = 0; j < MIME_ARRAY_COUNT(fds); j++)
                if (fds[j] >= 0)
                    close(fds[j]);
        }
        pthread_mutex_unlock(&g_grant_lock);
        next = open_limits(nullptr);
    }
    pthread_mutex_lock(&g_grant_lock);
    CgroupLimits *old = g_limits;
    g_limits = next;
    g_limits_checked = true;
    uint64_t swap = 0, total = 0;
    uint64_t avail = available_bytes_locked(&swap, &total, false);
    if (total) {
        uint64_t g = grantable_sample(vm, avail, swap);
        __atomic_store_n(&vm->shared->memory_grantable, g, __ATOMIC_RELEASE);
    }
    if (g_psi_fd == -2)
        g_psi_fd = open("/proc/pressure/memory", O_RDONLY | O_CLOEXEC);
    char psi[256];
    ssize_t pn = g_psi_fd >= 0 ? pread(g_psi_fd, psi, sizeof(psi) - 1, 0) : -1;
    pthread_mutex_unlock(&g_grant_lock);
    close_limits(old);
    if (!total)
        return false;
    m->total_mb = total >> 20;
    m->available_mb = avail >> 20;
    m->some = m->full = 0;
    if (pn > 0) {
        psi[pn] = 0;
        const char *s = strstr(psi, "some avg10=");
        const char *f = strstr(psi, "full avg10=");
        if (s)
            sscanf(s, "some avg10=%lf", &m->some);
        if (f)
            sscanf(f, "full avg10=%lf", &m->full);
    }
    return true;
}

static uint64_t resident_mb(void)
{
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f)
        return 0;
    unsigned long long size = 0, resident = 0;
    if (fscanf(f, "%llu %llu", &size, &resident) != 2)
        resident = 0;
    fclose(f);
    return resident * (uint64_t)sysconf(_SC_PAGESIZE) >> 20;
}

/*
 * file pages the guest touched stay mapped in this process. they are clean copies of the page cache, so dropping the
 * mappings costs the guest a minor fault for each page it reads again, and lets the kernel have the pages.
 */
static void drop_window_mappings(MimeVm *vm)
{
    pthread_mutex_lock(&vm->window_lock);
    if (vm->window_host)
        madvise(vm->window_host, mime_window_file_size(vm), MADV_DONTNEED);
    pthread_mutex_unlock(&vm->window_lock);
    size_t rom_bytes = mime_rom_size();
    if (rom_bytes)
        madvise((void *)mime_rom, MIME_ALIGN_UP(rom_bytes, (size_t)MIME_HOST_PAGE), MADV_DONTNEED);
}

/*
 * the stall figures lag, a burst of writeback shows in them, and a desktop that swaps a little always has some, so they
 * count only when MemAvailable is no longer plentiful and after they have been seen twice in a row.
 */
static uint32_t classify(uint32_t level, const HostMemory *m, uint64_t low_mb, uint64_t critical_mb, uint32_t *stalled)
{
    *stalled = m->some > 10.0 || m->full > 2.0 ? *stalled + 1 : 0;
    bool stall = *stalled >= 2;
    bool critical = m->available_mb < critical_mb || (stall && m->available_mb < m->total_mb / 5 && (m->full > 5.0 || m->some > 30.0));
    bool low = m->available_mb < low_mb || (stall && m->available_mb < m->total_mb * 3 / 10);
    if (level == MIME_MEMORY_NORMAL)
        return critical ? MIME_MEMORY_CRITICAL : low ? MIME_MEMORY_LOW : MIME_MEMORY_NORMAL;
    /* leaving needs a margin. */
    bool still_critical = critical || m->available_mb < critical_mb * 14 / 10;
    bool still_low = low || m->available_mb < low_mb * 14 / 10 || (m->some > 4.0 && m->available_mb < m->total_mb * 3 / 10);
    if (level == MIME_MEMORY_CRITICAL && still_critical)
        return MIME_MEMORY_CRITICAL;
    return still_low ? MIME_MEMORY_LOW : MIME_MEMORY_NORMAL;
}

/* The VM broadcasts vcpu_cond on stop. Other broadcasts must neither trigger
 * an extra pressure sample nor postpone the current poll deadline. */
static bool wait_for_poll(MimeVm *vm, uint64_t poll_ms)
{
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += (time_t)(poll_ms / 1000);
    deadline.tv_nsec += (long)(poll_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_nsec -= 1000000000L;
        deadline.tv_sec++;
    }

    pthread_mutex_lock(&vm->lock);
    int err = 0;
    while (!vm->stopping && !err)
        err = pthread_cond_clockwait(&vm->vcpu_cond, &vm->lock, CLOCK_MONOTONIC, &deadline);
    bool poll = !vm->stopping && err == ETIMEDOUT;
    pthread_mutex_unlock(&vm->lock);
    if (err && err != ETIMEDOUT)
        mime_warn("memory monitor wait failed: %s", strerror(err));
    return poll;
}

void *mime_memory_monitor_main(void *arg)
{
    MimeVm *vm = arg;
    mime_set_thread_name("mime-memory");
    uint64_t env_override = 0;
    const char *env = getenv("MIME_MEMORY_LOW_MB");
    if (env && atoi(env) > 0)
        env_override = (uint64_t)atoi(env);
    const char *low_file = getenv("MIME_MEMORY_LOW_FILE");
    uint32_t level = MIME_MEMORY_NORMAL;
    uint32_t stalled = 0;
    uint64_t asked_ms = 0;
    uint64_t poll_ms = POLL_MS;
    while (wait_for_poll(vm, poll_ms)) {
        HostMemory m;
        if (!read_host_and_publish(vm, &m))
            continue;
        uint64_t low_override = env_override;
        if (low_file) {
            FILE *f = fopen(low_file, "r");
            int mb = 0;
            if (f && fscanf(f, "%d", &mb) == 1 && mb > 0)
                low_override = (uint64_t)mb;
            if (f)
                fclose(f);
        }
        uint64_t low_mb = low_override ? low_override : MIME_MAX(768, m.total_mb * 12 / 100);
        uint64_t critical_mb = low_override ? low_override / 2 : MIME_MAX(384, m.total_mb * 5 / 100);
        uint32_t want = classify(level, &m, low_mb, critical_mb, &stalled);
        poll_ms = (!low_file && want == MIME_MEMORY_NORMAL && level == MIME_MEMORY_NORMAL &&
                   m.available_mb > low_mb * 2 && m.some < 1.0)
                      ? QUIET_POLL_MS
                      : POLL_MS;
        uint64_t now = now_ms();
        bool changed = want != level;
        bool again = want != MIME_MEMORY_NORMAL && now - asked_ms >= REPEAT_MS;
        if (!changed && !again)
            continue;
        /* the guest has nothing to give while this process holds little, but its programs still hear about the level. */
        if (want != MIME_MEMORY_NORMAL && (changed || resident_mb() >= 256))
            drop_window_mappings(vm);
        if (changed)
            mime_info("memory: host %s, %llu of %llu MB available, pressure %.1f%%, process holds %llu MB",
                      want == MIME_MEMORY_CRITICAL ? "critically short" : want == MIME_MEMORY_LOW ? "short" : "has memory again",
                      (unsigned long long)m.available_mb, (unsigned long long)m.total_mb, m.some,
                      (unsigned long long)resident_mb());
        level = want;
        asked_ms = now;
        __atomic_store_n(&vm->shared->memory_pressure, level, __ATOMIC_RELEASE);
        __atomic_fetch_add(&vm->shared->memory_serial, 1, __ATOMIC_ACQ_REL);
        mime_vm_raise_irq(vm, MIME_IRQ_MEMORY);
    }
    return nullptr;
}
