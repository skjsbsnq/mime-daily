/*
 * maps host files into the guest through MIME_HC_FS_MAP. mappings are read-only unless both the handle and
 * request allow shared writes, which remain coherent with the host page cache. reserve the window range once
 * and add large memory slots. map files over the reservation, then replace removed mappings with empty
 * memory. only touched pages are read; files are cached once. this avoids per-window memory slot changes,
 * which wait for all vCPUs and cost 1 to 2 ms.
 *
 * when a host file shrinks, touching removed pages causes SIGBUS or stalls a guest processor inside KVM_RUN.
 * inotify reports lost pages to the guest, which removes its mappings so programs get a Windows in-page
 * error. replace pages with zeros after acknowledgment or timeout to release stalled processors. a host
 * thread receiving SIGBUS replaces the page in its signal handler.
 */
#include "../vmm/vmm.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

uint64_t mime_window_file_size(MimeVm *vm); /* linux/vram.c */
bool mime_kvm_prefault(MimeVm *vm, uint64_t gpa, uint64_t size);
bool mime_kvm_prefault_vcpu(MimeVcpu *vcpu, uint64_t gpa, uint64_t size);

/* the range gets its memory slots in steps of this size, as windows are placed that far. */
#define WINDOW_CHUNK (2ull << 30)
_Static_assert((MIME_WINDOW_VRAM - MIME_WINDOW_BASE) % WINDOW_CHUNK == 0, "disjoint file and VRAM slots");

/* ------------------------------------------------------------------ files the host shortens. */

#define LOST_QUEUE 64
#define LOST_WAIT_MS 100 /* how long the guest has to take its mappings away before the pages are replaced. */
#define BUS_RING 256
#define WINDOW_PAGE ((uint64_t)MIME_PAGE_SIZE)

static struct {
    pthread_mutex_t lock;
    pthread_cond_t acked;
    struct {
        uint64_t serial, ipa, size, id;
    } queue[LOST_QUEUE];
    uint32_t head, tail;
    uint64_t next_serial, acked_serial;
    MimeVm *vm;
    int inotify, wake;
    bool started;
    uint8_t *base; /* the window range in this process, for the signal handler. */
    uint64_t file_bytes;
    uint32_t bus_tail;
    uint64_t bus_page[BUS_RING]; /* offsets of replaced pages in the range, plus one. */
    uint32_t bus_head;
} g_lost = {.lock = PTHREAD_MUTEX_INITIALIZER, .acked = PTHREAD_COND_INITIALIZER, .inotify = -1, .wake = -1};

#define WINDOW_LOCK_OF(vm) (&(vm)->window_lock)

/* finds the window covering ipa in sorted vm->windows; window_lock held. */
static MimeFileWindow *find_window_containing(MimeVm *vm, uint64_t ipa, uint32_t *index_out)
{
    uint32_t lo = 0, hi = vm->window_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (vm->windows[mid].ipa <= ipa)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return nullptr;
    uint32_t idx = lo - 1;
    MimeFileWindow *w = &vm->windows[idx];
    if (ipa >= w->ipa && ipa < w->ipa + w->size) {
        if (index_out)
            *index_out = idx;
        return w;
    }
    return nullptr;
}

/* replaces lost pages with writable zeros if the window still matches the notification. */
static void give_up(MimeVm *vm, uint64_t id, uint64_t ipa, uint64_t size)
{
    pthread_mutex_lock(WINDOW_LOCK_OF(vm));
    MimeFileWindow *w = find_window_containing(vm, ipa, nullptr);
    if (w && w->id == id && ipa + size <= w->ipa + w->size) {
        mmap(vm->window_host + (ipa - MIME_WINDOW_BASE), size, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    }
    pthread_mutex_unlock(WINDOW_LOCK_OF(vm));
}

/* reports lost pages, waits for acknowledgment or timeout, then replaces them. */
static void publish_lost(MimeVm *vm, uint64_t id, uint64_t ipa, uint64_t size)
{
    pthread_mutex_lock(&g_lost.lock);
    if (g_lost.tail - g_lost.head == LOST_QUEUE)
        g_lost.head++; /* the oldest notification timed out; its turn below will replace the pages. */
    uint64_t serial = ++g_lost.next_serial;
    uint32_t at = g_lost.tail++ % LOST_QUEUE;
    g_lost.queue[at].serial = serial;
    g_lost.queue[at].ipa = ipa;
    g_lost.queue[at].size = size;
    g_lost.queue[at].id = id;
    pthread_mutex_unlock(&g_lost.lock);
    mime_warn("a host program shortened a file the guest maps: 0x%llx bytes at window address 0x%llx are gone",
              (unsigned long long)size, (unsigned long long)ipa);
    mime_vm_raise_irq(vm, MIME_IRQ_WINDOW);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += LOST_WAIT_MS * 1000000l;
    until.tv_sec += until.tv_nsec / 1000000000l;
    until.tv_nsec %= 1000000000l;
    pthread_mutex_lock(&g_lost.lock);
    while (g_lost.acked_serial < serial && pthread_cond_timedwait(&g_lost.acked, &g_lost.lock, &until) == 0)
        ;
    pthread_mutex_unlock(&g_lost.lock);
    give_up(vm, id, ipa, size);
}

/* discard pending notifications for a removed window before its addresses are reused. */
static void cancel_lost(uint64_t id)
{
    pthread_mutex_lock(&g_lost.lock);
    for (uint32_t i = g_lost.head; i != g_lost.tail; i++)
        if (g_lost.queue[i % LOST_QUEUE].id == id)
            g_lost.queue[i % LOST_QUEUE].size = 0;
    pthread_mutex_unlock(&g_lost.lock);
}

/* the guest asks for the next range and says which one it dealt with. */
uint64_t mime_window_lost(MimeVm *vm, uint64_t pa)
{
    MimeWindowLost *io = mime_vm_phys(vm, pa, sizeof(*io));
    if (!io)
        return MIME_HC_STATUS_INVALID;
    pthread_mutex_lock(&g_lost.lock);
    if (io->acked > g_lost.acked_serial) {
        g_lost.acked_serial = io->acked;
        pthread_cond_broadcast(&g_lost.acked);
    }
    while (g_lost.head != g_lost.tail && (g_lost.queue[g_lost.head % LOST_QUEUE].serial <= g_lost.acked_serial ||
                                          !g_lost.queue[g_lost.head % LOST_QUEUE].size))
        g_lost.head++;
    io->serial = io->ipa = io->size = 0;
    if (g_lost.head != g_lost.tail) {
        io->serial = g_lost.queue[g_lost.head % LOST_QUEUE].serial;
        io->ipa = g_lost.queue[g_lost.head % LOST_QUEUE].ipa;
        io->size = g_lost.queue[g_lost.head % LOST_QUEUE].size;
    }
    pthread_mutex_unlock(&g_lost.lock);
    return MIME_HC_STATUS_OK;
}

/* checks sizes of files named by the event, or all files if none are named. */
static void check_windows(MimeVm *vm, const int *watches, int count)
{
    for (;;) {
        uint64_t ipa = 0, size = 0, id = 0;
        pthread_mutex_lock(WINDOW_LOCK_OF(vm));
        for (uint32_t i = 0; i < vm->window_count && !size; i++) {
            MimeFileWindow *w = &vm->windows[i];
            bool wanted = count == 0;
            for (int j = 0; j < count && !wanted; j++)
                wanted = watches[j] == w->watch;
            struct stat st;
            if (!wanted || w->fd < 0 || fstat(w->fd, &st) != 0)
                continue;
            uint64_t end = MIME_ALIGN_UP((uint64_t)st.st_size, WINDOW_PAGE);
            if (end < w->lost_from) {
                ipa = w->ipa + end;
                size = w->lost_from - end;
                id = w->id;
                w->lost_from = end;
            }
        }
        pthread_mutex_unlock(WINDOW_LOCK_OF(vm));
        if (!size)
            return;
        publish_lost(vm, id, ipa, size);
    }
}

static void *lost_main(void *arg)
{
    MimeVm *vm = arg;
    mime_set_thread_name("mime-fs-lost");
    struct pollfd fds[2] = {{.fd = g_lost.inotify, .events = POLLIN}, {.fd = g_lost.wake, .events = POLLIN}};
    for (;;) {
        if (poll(fds, 2, -1) < 0 && errno != EINTR)
            continue;
        if (fds[1].revents & POLLIN) {
            uint64_t count;
            if (read(g_lost.wake, &count, sizeof(count)) < 0)
                continue;
            for (;;) {
                uint32_t head = g_lost.bus_head;
                if (head == __atomic_load_n(&g_lost.bus_tail, __ATOMIC_ACQUIRE))
                    break;
                uint64_t page = __atomic_load_n(&g_lost.bus_page[head % BUS_RING], __ATOMIC_ACQUIRE);
                if (!page)
                    break;
                __atomic_store_n(&g_lost.bus_page[head % BUS_RING], 0, __ATOMIC_RELEASE);
                g_lost.bus_head++;
                uint64_t ipa = MIME_WINDOW_BASE + (page - 1), id = 0;
                pthread_mutex_lock(WINDOW_LOCK_OF(vm));
                MimeFileWindow *w = find_window_containing(vm, ipa, nullptr);
                if (w)
                    id = w->id;
                pthread_mutex_unlock(WINDOW_LOCK_OF(vm));
                /* the window is already gone; no notification is needed. */
                if (id)
                    publish_lost(vm, id, ipa, WINDOW_PAGE);
            }
        }
        if (fds[0].revents & POLLIN) {
            char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
            ssize_t n = read(g_lost.inotify, buffer, sizeof(buffer));
            int watches[32], count = 0;
            bool everything = false;
            for (ssize_t at = 0; at < n;) {
                const struct inotify_event *e = (const struct inotify_event *)(buffer + at);
                at += (ssize_t)(sizeof(*e) + e->len);
                if (e->wd < 0) {
                    everything = true;
                    continue;
                }
                bool known = false;
                for (int j = 0; j < count; j++)
                    known |= watches[j] == e->wd;
                if (known)
                    continue;
                if (count == 32)
                    everything = true;
                else
                    watches[count++] = e->wd;
            }
            if (n > 0)
                check_windows(vm, watches, everything ? 0 : count);
        }
    }
    return nullptr;
}

static void start_watching(MimeVm *vm)
{
    if (g_lost.started)
        return;
    g_lost.vm = vm;
    g_lost.inotify = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    g_lost.wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (g_lost.inotify < 0 || g_lost.wake < 0) {
        mime_warn("cannot watch the files of windows: %s", strerror(errno));
        return;
    }
    pthread_t thread;
    if (pthread_create(&thread, nullptr, lost_main, vm) != 0)
        return;
    pthread_detach(thread);
    g_lost.started = true;
}

/*
 * SIGBUS handler: replace the page with zeros so the thread can resume, then wake the watcher to notify the
 * guest.
 */
bool mime_window_bus_fault(void *address)
{
    uint8_t *base = __atomic_load_n(&g_lost.base, __ATOMIC_ACQUIRE);
    if (!base || (uintptr_t)address - (uintptr_t)base >= __atomic_load_n(&g_lost.file_bytes, __ATOMIC_RELAXED))
        return false;
    uint8_t *page = (uint8_t *)((uintptr_t)address & ~(uintptr_t)(WINDOW_PAGE - 1));
    if (mmap(page, WINDOW_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) ==
        MAP_FAILED)
        return false;
    if (g_lost.wake >= 0) {
        uint32_t at = __atomic_fetch_add(&g_lost.bus_tail, 1, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_lost.bus_page[at % BUS_RING], (uint64_t)(page - base) + 1, __ATOMIC_RELEASE);
        uint64_t one = 1;
        if (write(g_lost.wake, &one, sizeof(one)) < 0)
            return true;
    }
    return true;
}

bool mime_window_reserve(MimeVm *vm)
{
    if (vm->window_host)
        return true;
    if (!mime_window_file_size(vm))
        return false;
    /* mmap guarantees only page alignment. Placed mappings need the window alignment too. */
    uint8_t *host = mmap(nullptr, MIME_WINDOW_SIZE + MIME_WINDOW_ALIGN, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (host == MAP_FAILED)
        return false;
    size_t prefix = MIME_ALIGN_UP((uintptr_t)host, MIME_WINDOW_ALIGN) - (uintptr_t)host;
    if (prefix)
        munmap(host, prefix);
    vm->window_host = host + prefix;
    munmap(vm->window_host + MIME_WINDOW_SIZE, MIME_WINDOW_ALIGN - prefix);
    return true;
}

/* adds memory slots for each chunk up to `end` bytes. */
static bool register_to(MimeVm *vm, uint64_t end)
{
    while (vm->window_registered < end) {
        uint64_t at = vm->window_registered;
        /* slots allow writes; host mappings and guest page tables enforce access restrictions. */
        if (!mime_kvm_set_slot(vm, mime_kvm_alloc_slot(vm), MIME_WINDOW_BASE + at, WINDOW_CHUNK, vm->window_host + at, false))
            return false;
        vm->window_registered += WINDOW_CHUNK;
    }
    return true;
}

static void clear(MimeVm *vm, uint64_t ipa, uint64_t size)
{
    mmap(vm->window_host + (ipa - MIME_WINDOW_BASE), size, PROT_NONE,
         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
}

/* places a file at the first free window address, first fit. */
uint64_t mime_window_map(MimeVm *vm, int file, bool writable, uint64_t *ipa_out)
{
    struct stat st;
    if (fstat(file, &st) != 0 || st.st_size <= 0)
        return MIME_HC_STATUS_INVALID;
    if (vm->window_count == MIME_VMM_MAX_WINDOWS || !mime_window_reserve(vm))
        return MIME_HC_STATUS_NO_MEMORY;
    uint64_t file_bytes = mime_window_file_size(vm);
    __atomic_store_n(&g_lost.file_bytes, file_bytes, __ATOMIC_RELAXED);
    __atomic_store_n(&g_lost.base, vm->window_host, __ATOMIC_RELEASE);
    /* whole pages: the bytes of the last one past the end of the file read as zeros. */
    uint64_t size = MIME_ALIGN_UP((uint64_t)st.st_size, (uint64_t)MIME_PAGE_SIZE);
    uint64_t ipa = MIME_WINDOW_BASE;
    uint32_t at = 0;
    for (; at < vm->window_count; at++) {
        if (ipa + size <= vm->windows[at].ipa)
            break;
        ipa = vm->windows[at].ipa + MIME_ALIGN_UP(vm->windows[at].size, (uint64_t)MIME_WINDOW_ALIGN);
    }
    if (ipa + size > MIME_WINDOW_BASE + file_bytes)
        return MIME_HC_STATUS_NO_MEMORY;
    uint64_t end = MIME_ALIGN_UP(ipa + size - MIME_WINDOW_BASE, WINDOW_CHUNK);
    if (!register_to(vm, end))
        return MIME_HC_STATUS_NO_MEMORY;
    void *host = mmap(vm->window_host + (ipa - MIME_WINDOW_BASE), size, writable ? PROT_READ | PROT_WRITE : PROT_READ,
                      MAP_SHARED | MAP_FIXED, file, 0);
    if (host == MAP_FAILED)
        return errno == ENOMEM ? MIME_HC_STATUS_NO_MEMORY : errno == EACCES ? MIME_HC_STATUS_ACCESS_DENIED : MIME_HC_STATUS_IO_ERROR;
    if (size >= (16ull << 20))
        madvise(host, size, MADV_RANDOM);
    memmove(&vm->windows[at + 1], &vm->windows[at], (vm->window_count - at) * sizeof(MimeFileWindow));
    static uint64_t next_id;
    vm->windows[at] = (MimeFileWindow){ipa, size, ++next_id, -1, -1, size};
    start_watching(vm);
    if (g_lost.started) {
        /* the pages of a file that is shortened must not be touched unannounced, so it is watched from now on. */
        int fd = dup(file);
        if (fd >= 0) {
            char name[64];
            snprintf(name, sizeof(name), "/proc/self/fd/%d", fd);
            int watch = inotify_add_watch(g_lost.inotify, name, IN_MODIFY);
            vm->windows[at].fd = fd;
            vm->windows[at].watch = watch;
        }
    }
    vm->window_count++;
    *ipa_out = ipa;
    return MIME_HC_STATUS_OK;
}

static void unmap_at(MimeVm *vm, uint32_t at)
{
    MimeFileWindow *w = &vm->windows[at];
    cancel_lost(w->id);
    clear(vm, w->ipa, w->size);
    if (w->fd >= 0) {
        bool shared = false;
        for (uint32_t i = 0; i < vm->window_count; i++)
            shared |= i != at && vm->windows[i].watch == w->watch;
        if (!shared && w->watch >= 0)
            inotify_rm_watch(g_lost.inotify, w->watch);
        close(w->fd);
    }
    memmove(w, w + 1, (vm->window_count - at - 1) * sizeof(MimeFileWindow));
    vm->window_count--;
}

uint64_t mime_window_unmap(MimeVm *vm, uint64_t ipa)
{
    uint32_t idx;
    MimeFileWindow *w = find_window_containing(vm, ipa, &idx);
    if (w && w->ipa == ipa) {
        unmap_at(vm, idx);
        return MIME_HC_STATUS_OK;
    }
    return MIME_HC_STATUS_INVALID;
}

void mime_window_unmap_all(MimeVm *vm)
{
    while (vm->window_count)
        unmap_at(vm, vm->window_count - 1);
    __atomic_store_n(&g_lost.base, nullptr, __ATOMIC_RELEASE);
    mime_vram_destroy(vm);
}

/*
 * KVM normally maps file pages into guest tables on first read, one exit per page. a worker prefetches
 * requested windows in arrival order.
 */
#define WARM_QUEUE 64
static struct {
    MimeVm *vm;
    uint64_t ipa, size;
} g_warm[WARM_QUEUE];
static uint32_t g_warm_head, g_warm_tail;
static pthread_mutex_t g_warm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_warm_cond = PTHREAD_COND_INITIALIZER;
static bool g_warm_thread;

static void *warm_main(void *arg)
{
    mime_set_thread_name("mime-fs-warm");
    pthread_mutex_lock(&g_warm_lock);
    for (;;) {
        while (g_warm_head == g_warm_tail)
            pthread_cond_wait(&g_warm_cond, &g_warm_lock);
        uint32_t at = g_warm_head++ % WARM_QUEUE;
        MimeVm *vm = g_warm[at].vm;
        uint64_t ipa = g_warm[at].ipa, size = g_warm[at].size;
        pthread_mutex_unlock(&g_warm_lock);
        mime_kvm_prefault(vm, ipa, size);
        pthread_mutex_lock(&g_warm_lock);
    }
    return nullptr;
}

/* queues window prefetch; a full queue leaves the window to fault normally. */
void mime_window_warm(MimeVm *vm, uint64_t ipa)
{
    MimeFileWindow *w = find_window_containing(vm, ipa, nullptr);
    uint64_t size = (w && w->ipa == ipa) ? w->size : 0;
    if (size && size <= (64ull << 20))
        mime_window_prefault(vm, ipa, size);
}

void mime_window_prefault(MimeVm *vm, uint64_t ipa, uint64_t size)
{
    /* Complete VRAM work on the placing thread, before the device or VM can be torn down. */
    if (ipa >= MIME_WINDOW_BASE + mime_window_file_size(vm)) {
        mime_kvm_prefault(vm, ipa, size);
        return;
    }
    pthread_mutex_lock(&g_warm_lock);
    if (g_warm_tail - g_warm_head < WARM_QUEUE) {
        g_warm[g_warm_tail++ % WARM_QUEUE] = (typeof(g_warm[0])){vm, ipa, size};
        if (!g_warm_thread) {
            pthread_t thread;
            g_warm_thread = pthread_create(&thread, nullptr, warm_main, nullptr) == 0;
            if (g_warm_thread)
                pthread_detach(thread);
        }
        pthread_cond_signal(&g_warm_cond);
    }
    pthread_mutex_unlock(&g_warm_lock);
}

uint64_t mime_window_prefault_read(MimeVcpu *vcpu, uint64_t ipa, uint64_t size)
{
    const uint64_t limit = (512u << 10) + WINDOW_PAGE; /* maximum read plus alignment for an unaligned offset */
    MimeVm *vm = vcpu->vm;
    uint64_t begin = MIME_ALIGN_DOWN(ipa, WINDOW_PAGE);
    uint64_t end = 0;
    pthread_mutex_lock(WINDOW_LOCK_OF(vm));
    MimeFileWindow *w = find_window_containing(vm, ipa, nullptr);
    if (w) {
        uint64_t available = w->ipa + w->size - ipa;
        if (size > available)
            size = available;
        end = MIME_ALIGN_UP(ipa + size, WINDOW_PAGE);
        /* Bound work on the caller's vCPU, including reads of very large files. */
        if (end - begin > limit)
            end = begin + limit;
    }
    pthread_mutex_unlock(WINDOW_LOCK_OF(vm));
    if (!end)
        return MIME_HC_STATUS_INVALID;
    /* The guest holds a file-window reference. Ordinary faults handle any pages KVM could not map. */
    (void)madvise(vm->window_host + (begin - MIME_WINDOW_BASE), end - begin, MADV_WILLNEED);
    return mime_kvm_prefault_vcpu(vcpu, begin, end - begin) ? MIME_HC_STATUS_OK : MIME_HC_STATUS_UNSUPPORTED;
}

/* KVM maps windows at creation, so window faults need no lazy fill. */
bool mime_fs_lazy_fault(MimeVm *vm, uint64_t ipa)
{
    return false;
}
